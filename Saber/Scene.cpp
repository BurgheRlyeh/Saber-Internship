#include "Scene.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>

#include "Buffer.h"
#include "Camera.h"
#include "IndexRange.h"
#include "LightSource.h"
#include "CommandList.h"
#include "ComputeObject.h"
#include "DepthBuffer.h"
#include "DescriptorHeapManager.h"
#include "Device.h"
#include "DeviceContext.h"
#include "DirectionalLight.h"
#include "MaterialManager.h"
#include "PointLight.h"
#include "SpotLight.h"
#include "RenderObject.h"
#include "RenderSubsystem.h"
#include "Texture.h"
#include "TextureResource.h"

namespace {
    // The storage is the CPU copy: an element equal to it isn't written, and the updater
    // uploads only the span of the ones that were
    template <typename T>
    void UpdateIfChanged(Buffer<T>& buffer, size_t id, const T& data) {
        if (id < buffer.GetStorageDataSize() && !std::memcmp(&buffer.GetStorageData()[id], &data, sizeof(T))) {
            return;
        }
        buffer.UpdateAt(id, data);
    }
}

Scene::Scene(
    const std::wstring& name,
    std::shared_ptr<DeviceContext> pDeviceContext,
    std::shared_ptr<HiDepthBuffer> pDepthBuffer,
    std::shared_ptr<GBuffer> pGBuffer
) : m_name(name),
m_pDepthBuffer(pDepthBuffer),
m_pGBuffer(pGBuffer)
{
    for (size_t i{}; i < static_cast<size_t>(RenderSubsystemType::Count); ++i) {
        m_pRenderSubsystems[i] = std::make_shared<RenderSubsystem<ConstMesh4IndirectCommand>>(
            m_name + L"/RenderSubsystem" + std::to_wstring(i + 1)
        );
    }

    m_pCameraCB = std::make_shared<Buffer<CameraBuffer>>(
        m_name + L"/CameraCb",
        pDeviceContext,
        1,
        GPUResource::AllocationDesc{},
        GPUResource::ResourceDesc{
            CD3DX12_RESOURCE_DESC::Buffer(0),
            D3D12_RESOURCE_STATE_GENERIC_READ
        },
        EnumFlags<ResourceView>{ ResourceView::None }
    );
    m_pCameraCB->CreateStorage<WholeBufferStorage<CameraBuffer>>();
    m_pCameraCB->CreateUpdater<WholeBufferUpdater<CameraBuffer>>();

    m_pCullingCameraCB = std::make_shared<Buffer<CameraBuffer>>(
        m_name + L"/CullingCameraCB",
        pDeviceContext,
        1,
        GPUResource::AllocationDesc{},
        GPUResource::ResourceDesc{
            CD3DX12_RESOURCE_DESC::Buffer(0),
            D3D12_RESOURCE_STATE_GENERIC_READ
        },
        EnumFlags<ResourceView>{ ResourceView::None }
    );
    m_pCullingCameraCB->CreateStorage<WholeBufferStorage<CameraBuffer>>();
    m_pCullingCameraCB->CreateUpdater<WholeBufferUpdater<CameraBuffer>>();

    m_pCounterResetter = pDeviceContext->GetCounterResetter();
    assert(m_pCounterResetter);

    static_assert(sizeof(SceneCullingStats) <= DeviceContext::CounterResetterSize);
    m_pCullingStats = std::make_shared<GPUResource>(
        m_name + L"/CullingStats",
        pDeviceContext->GetDevice(),
        GPUResource::AllocationDesc{ D3D12_HEAP_TYPE_DEFAULT },
        GPUResource::ResourceDesc{
            .resDesc{ CD3DX12_RESOURCE_DESC::Buffer(
                sizeof(SceneCullingStats),
                D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS
            ) },
            .resInitState{ D3D12_RESOURCE_STATE_UNORDERED_ACCESS }
        }
    );
    m_pCullingStatsReadback = std::make_unique<ReadbackBuffer<SceneCullingStats>>(
        m_name + L"/CullingStatsReadback",
        pDeviceContext->GetDevice(),
        CullingStatsSlots
    );

    m_pDebugCamera = std::make_shared<FlyCamera>();
    m_pDebugCamera->GetSettings().speed = 20.f;

    m_lightBuffer.SetAmbientLight({ .5f, .5f, .5f }, 1.f);
    m_pLightCB = std::make_shared<Buffer<LightBuffer>>(
        m_name + L"/LightCB",
        pDeviceContext,
        1,
        GPUResource::AllocationDesc{},
        GPUResource::ResourceDesc{
            CD3DX12_RESOURCE_DESC::Buffer(0),
            D3D12_RESOURCE_STATE_GENERIC_READ
        },
        EnumFlags<ResourceView>{ ResourceView::None }
    );
    m_pLightCB->CreateStorage<WholeBufferStorage<LightBuffer>>();
    m_pLightCB->CreateUpdater<WholeBufferUpdater<LightBuffer>>();
    m_pLightCB->UpdateAll(&m_lightBuffer, 1);

    // Initial capacity, the buffer grows when the scene needs more
    constexpr size_t LightsCapacity{ 16 };
    m_pLightsBuffer = std::make_shared<Buffer<LightDesc>>(
        m_name + L"/LightsBuffer",
        pDeviceContext,
        LightsCapacity,
        GPUResource::AllocationDesc{},
        GPUResource::ResourceDesc{
            CD3DX12_RESOURCE_DESC::Buffer(0),
            D3D12_RESOURCE_STATE_GENERIC_READ
        },
        EnumFlags<ResourceView>{ ResourceView::None }
    );
    m_pLightsBuffer->CreateStorage<VectorBufferStorage<LightDesc>>();
    m_pLightsBuffer->CreateUpdater<RangeBufferUpdater<LightDesc>>();

    constexpr size_t ShadowViewsCapacity{ 16 };

    m_pShadowViewsBuffer = std::make_shared<Buffer<ShadowViewDesc>>(
        m_name + L"/ShadowViewsBuffer",
        pDeviceContext,
        ShadowViewsCapacity,
        GPUResource::AllocationDesc{},
        GPUResource::ResourceDesc{
            CD3DX12_RESOURCE_DESC::Buffer(0),
            D3D12_RESOURCE_STATE_GENERIC_READ
        },
        EnumFlags<ResourceView>{ ResourceView::None }
    );
    m_pShadowViewsBuffer->CreateStorage<VectorBufferStorage<ShadowViewDesc>>();
    m_pShadowViewsBuffer->CreateUpdater<RangeBufferUpdater<ShadowViewDesc>>();

    m_pShadowViewCB = std::make_shared<Buffer<ShadowViewCB>>(
        m_name + L"/ShadowViewCB",
        pDeviceContext,
        ShadowViewsCapacity,
        GPUResource::AllocationDesc{},
        GPUResource::ResourceDesc{
            CD3DX12_RESOURCE_DESC::Buffer(0),
            D3D12_RESOURCE_STATE_GENERIC_READ
        },
        EnumFlags<ResourceView>{ ResourceView::None }
    );
    m_pShadowViewCB->CreateStorage<VectorBufferStorage<ShadowViewCB>>();
    m_pShadowViewCB->CreateUpdater<RangeBufferUpdater<ShadowViewCB>>();

    m_pShadowViewIds = std::make_shared<GrowingRangeAllocator>(ShadowViewsCapacity);

    m_pTargetTexture = std::make_shared<Texture>(
        m_name + L"/TargetTexture",
        pDeviceContext,
        CD3DX12_RESOURCE_DESC::Tex2D(
            DXGI_FORMAT_R8G8B8A8_UNORM,
            pGBuffer->GetWidth(), pGBuffer->GetHeight(), 1, 0, 1, 0,
            D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS
        ),
        1
    );
}

void Scene::Resize(
    std::shared_ptr<Device> pDevice,
    uint64_t width, uint32_t height
) {
    m_pTargetTexture->Resize(pDevice, width, height);
    UpdateCamerasAspectRatio(static_cast<float>(width) / height);
}

void Scene::InitializeRenderSubsystems(
    std::shared_ptr<DeviceContext> pDeviceContext,
    std::shared_ptr<ComputeObject> pIndirectUpdater
) const {
    for (size_t i{}; i < static_cast<size_t>(RenderSubsystemType::Count); ++i) {
        RenderSubsystemType type{ FromId<RenderSubsystemType>(i) };
        m_pRenderSubsystems[i]->InitializeIndirectCommandBuffer(
            pDeviceContext,
            type & RenderSubsystemType::Dynamic ? pIndirectUpdater : nullptr
        );
        m_pRenderSubsystems[i]->InitializeModelBuffer(
            pDeviceContext,
            nullptr
        );
    }
}

/* scene readiness */
void Scene::SetSceneReadiness(bool value) {
    m_isSceneReady.store(value);
}
bool Scene::IsSceneReady() {
    return m_isSceneReady.load();
}

/* depth buffer */
void Scene::SetDepthBuffer(std::shared_ptr<HiDepthBuffer> pDepthBuffer) {
    m_pDepthBuffer = pDepthBuffer;
}
std::shared_ptr<HiDepthBuffer> Scene::GetDepthBuffer() {
    return m_pDepthBuffer;
}

/* g-buffer */
void Scene::SetGBuffer(std::shared_ptr<GBuffer> pGBuffer) {
    m_pGBuffer = pGBuffer;
}
std::shared_ptr<GBuffer> Scene::GetGBuffer() {
    return m_pGBuffer;
}

void Scene::Update(
    std::shared_ptr<DeviceContext> pDeviceContext,
    std::shared_ptr<CommandList> pCommandList,
    float deltaTime
) {
    UpdateCamera(deltaTime);
    UpdateCameraBuffer(pDeviceContext, pCommandList);
    UpdateLightBuffer(pDeviceContext, pCommandList);
    UpdateRenderSubsystems(pDeviceContext, pCommandList);
}

void Scene::UpdateRenderSubsystems(
    std::shared_ptr<DeviceContext> pDeviceContext,
    std::shared_ptr<CommandList> pCommandList
) {
    for (const auto& pRenderSubsystem : m_pRenderSubsystems) {
        if (pRenderSubsystem && pRenderSubsystem->IsUpdatePending()) {
            pRenderSubsystem->PerformUpdate(pDeviceContext, pCommandList);
        }
    }
}

void Scene::BeforeFrameJob(std::shared_ptr<CommandList> pCommandList) {
    ResetCullingStats(pCommandList);

    m_pDepthBuffer->Clear(pCommandList);
    if (m_pGBuffer) {
        m_pGBuffer->ChangeState(pCommandList, D3D12_RESOURCE_STATE_RENDER_TARGET);
        m_pGBuffer->Clear(pCommandList);
    }
}

void Scene::AddCamera(const std::shared_ptr<Camera>&& pCamera) {
    std::unique_lock<std::mutex> lock(m_camerasMutex);
    m_pCameras.push_back(pCamera);
    lock.unlock();
}

void Scene::UpdateCamerasAspectRatio(float aspectRatio) {
    std::scoped_lock<std::mutex> lock(m_camerasMutex);
    for (auto& camera : m_pCameras) {
        camera->SetAspectRatio(aspectRatio);
    }
    m_pDebugCamera->SetAspectRatio(aspectRatio);
}

bool Scene::MoveCamera(float forwardCoef, float rightCoef) {
    std::scoped_lock<std::mutex> lock(m_camerasMutex);
    if (m_isDebugCameraActive.load()) {
        m_pDebugCamera->Move(forwardCoef, rightCoef, 0.f);
        return true;
    }

    DynamicCamera* pDynamicCamera{ dynamic_cast<DynamicCamera*>(m_pCameras.at(m_currCameraId).get()) };
    if (!pDynamicCamera) {
        return false;
    }

    pDynamicCamera->Move(forwardCoef, rightCoef, 0.f);

    m_isUpdateCamera.store(true);
    return true;
}

bool Scene::RotateCamera(float deltaTheta, float deltaPhi) {
    std::scoped_lock<std::mutex> lock(m_camerasMutex);
    if (m_isDebugCameraActive.load()) {
        m_pDebugCamera->Rotate(deltaTheta, deltaPhi);
        return true;
    }

    DynamicCamera* pDynamicCamera{ dynamic_cast<DynamicCamera*>(m_pCameras.at(m_currCameraId).get()) };
    if (!pDynamicCamera) {
        return false;
    }

    pDynamicCamera->Rotate(deltaTheta, deltaPhi);
    m_isUpdateCamera.store(true);
    return true;
}

bool Scene::ZoomCamera(float delta) {
    // A fly camera has nothing to zoom
    if (m_isDebugCameraActive.load()) {
        return false;
    }

    std::scoped_lock<std::mutex> lock(m_camerasMutex);
    OrbitCamera* pOrbitCamera{ dynamic_cast<OrbitCamera*>(m_pCameras.at(m_currCameraId).get()) };
    if (!pOrbitCamera) {
        return false;
    }

    pOrbitCamera->Zoom(delta);
    m_isUpdateCamera.store(true);
    return true;
}

bool Scene::SetCurrentCamera(size_t cameraId) {
    if (std::unique_lock<std::mutex> lock(m_camerasMutex); m_pCameras.size() <= cameraId)
        return false;

    m_currCameraId = cameraId;
    return true;
}

void Scene::NextCamera() {
    std::unique_lock<std::mutex> lock(m_camerasMutex);
    if (!m_pCameras.empty()) {
        lock.unlock();
        SetCurrentCamera((m_currCameraId + 1) % m_pCameras.size());
    }
}

void Scene::SwitchCameraProjection() {
    std::unique_lock<std::mutex> lock(m_camerasMutex);
    ProjectionType& projectionType{ m_pCameras.at(m_currCameraId)->GetSettings().projectionType };
    projectionType = static_cast<ProjectionType>(!static_cast<size_t>(projectionType));
}

void Scene::SwitchDebugCamera() {
    std::scoped_lock<std::mutex> lock(m_camerasMutex);

    const bool isActive{ !m_isDebugCameraActive.load() };
    m_isDebugCameraActive.store(isActive);
    if (!isActive || m_pCameras.empty()) {
        return;
    }

    // Looks where the current camera does, from a step behind it: the view stays the same
    // scene, and the step back shows the switch happened
    constexpr float StepBack{ 3.f };

    const Camera& camera{ *m_pCameras.at(m_currCameraId) };
    DirectX::XMFLOAT3 direction{ camera.GetViewDirection() };
    const DirectX::XMVECTOR directionVec{ DirectX::XMVector3Normalize(DirectX::XMLoadFloat3(&direction)) };
    DirectX::XMStoreFloat3(&direction, directionVec);

    const DirectX::XMFLOAT3 cameraPosition{ camera.GetPosition() };
    FlyCamera::Settings& settings{ m_pDebugCamera->GetSettings() };
    DirectX::XMStoreFloat3(&settings.position, DirectX::XMVectorSubtract(
        DirectX::XMLoadFloat3(&cameraPosition),
        DirectX::XMVectorScale(directionVec, StepBack)
    ));
    settings.yaw = std::atan2f(direction.x, direction.z);
    settings.pitch = std::asinf(std::clamp(direction.y, -1.f, 1.f));
}

bool Scene::IsDebugCameraActive() const {
    return m_isDebugCameraActive.load();
}

void Scene::SetAmbientLight(
    const DirectX::XMFLOAT3& color,
    const float& power
) {
    std::scoped_lock<std::mutex> lock(m_lightBufferMutex);
    m_lightBuffer.SetAmbientLight(color, power);
}
bool Scene::AddLight(const std::shared_ptr<LightSource>& pLight) {
    if (!pLight) {
        return false;
    }

    std::scoped_lock<std::mutex> lock(m_lightBufferMutex);
    m_pLights.push_back(pLight);
    return true;
}

size_t Scene::GetLightCount() {
    std::scoped_lock<std::mutex> lock(m_lightBufferMutex);
    return m_pLights.size();
}

std::shared_ptr<LightSource> Scene::GetLight(size_t lightId) {
    std::scoped_lock<std::mutex> lock(m_lightBufferMutex);
    return lightId < m_pLights.size() ? m_pLights[lightId] : nullptr;
}

RenderObjectHandle Scene::AddObject(
    const EnumFlags<RenderSubsystemType> type,
    std::shared_ptr<RenderObject> pObject
) const {
    const RenderObjectIdType id{ m_pRenderSubsystems[ToId(type)]->Add(pObject) };
    if (id == InvalidRenderObjectId) {
        return {};
    }
    return RenderObjectHandle{ type, id };
}

void Scene::UpdateObjectMatrix(RenderObjectHandle handle, const DirectX::XMMATRIX& modelMatrix) const {
    assert(handle.IsValid());
    m_pRenderSubsystems[ToId(handle.type)]->UpdateModelMatrix(handle.id, modelMatrix);
}

void Scene::SetOcclusionCullingComputeObject(std::shared_ptr<ComputeObject> pOcclusionCulling) {
    m_pOcclusionCulling = pOcclusionCulling;
}

void Scene::ResetCullingStats(std::shared_ptr<CommandList> pCommandList) {
    if (!m_pCullingStats) {
        return;
    }

    m_pCullingStats->ResourceTransition(pCommandList, D3D12_RESOURCE_STATE_COPY_DEST);
    m_pCullingStats->ResetRange(pCommandList, *m_pCounterResetter, 0, sizeof(SceneCullingStats));
    pCommandList->KeepAlive(m_pCounterResetter);
    m_pCullingStats->ResourceTransition(pCommandList, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
}

void Scene::CopyCullingStatsForReadback(std::shared_ptr<CommandList> pCommandList) {
    if (!m_pCullingStats || !m_pCullingStatsReadback) {
        return;
    }

    m_pCullingStatsReadback->Copy(pCommandList, m_pCullingStats);
}

void Scene::FinishFrame(uint64_t fenceValue, uint64_t completedFenceValue) {
    if (m_pCullingStatsReadback) {
        m_pCullingStatsReadback->FinishFrame(fenceValue, completedFenceValue);
    }
}

void Scene::CullObjects(
    const EnumFlags<RenderSubsystemType> type,
    std::shared_ptr<DeviceContext> pDeviceContext,
    std::shared_ptr<CommandList> pCommandList,
    bool secondPass
) {
    if (!m_isSceneReady.load() || !m_pOcclusionCulling || !m_cullingSettings.twoPassCulling)
        return;

    if (std::scoped_lock<std::mutex> lock(m_camerasMutex); m_pCameras.empty())
        return;

    // Used only in the second pass, but bound anyway
    m_pDepthBuffer->TransitionHiZForReading(pCommandList);
    m_pCullingCameraCB->GetResource()->ResourceTransition(
        pCommandList,
        D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER
    );
    m_pCullingStats->ResourceTransition(
        pCommandList,
        D3D12_RESOURCE_STATE_UNORDERED_ACCESS
    );

    EnumFlags<CullingFlags> flags{ CullingFlags::None };
    if (m_cullingSettings.frustumCulling) {
        flags |= CullingFlags::Frustum;
    }
    if (m_cullingSettings.occlusionCulling) {
        flags |= CullingFlags::Occlusion;
    }
    if (secondPass) {
        flags |= CullingFlags::SecondPass;
    }

    const CullingParams params{
		.objectCount{},     // sets by the render subsystem
        .flags{ static_cast<CullingFlags>(flags) },
        .boundingVolume{ m_cullingSettings.boundingVolume },
        .hzbSize{ m_pDepthBuffer->GetHzbSize() }
    };

    std::scoped_lock<std::mutex> cameraBufferLock(m_cameraBufferMutex);
    m_pRenderSubsystems[ToId(type)]->Cull(
        pCommandList,
        m_pOcclusionCulling,
        pDeviceContext->GetDescriptorHeap(DescRangeType::Srv)->GetD3D12DescriptorHeap(),
        m_pDepthBuffer->GetSrvGpuDescHandleWithMips(),
        m_pCullingCameraCB->GetResource()->GetD3D12Resource()->GetGPUVirtualAddress(),
        m_pCullingStats->GetD3D12Resource()->GetGPUVirtualAddress()
            + ToId(type) * sizeof(CullingStats),
        params
    );
}

void Scene::RenderObjects(
    const EnumFlags<RenderSubsystemType> type,
    std::shared_ptr<DeviceContext> pDeviceContext,
    std::shared_ptr<CommandList> pCommandList,
    D3D12_VIEWPORT viewport,
    D3D12_RECT scissorRect,
    bool secondPass
) {
    if (std::scoped_lock<std::mutex> lock(m_camerasMutex); !m_isSceneReady.load() || m_pCameras.empty())
        return;

    // With one pass (or no culling pipeline) there is nothing left for a second pass to draw
    const bool drawCulledCommands{ m_pOcclusionCulling && m_cullingSettings.twoPassCulling };
    if (secondPass && !drawCulledCommands) {
        return;
    }

    m_pCameraCB->GetResource()->ResourceTransition(
        pCommandList,
        D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER
    );

    std::scoped_lock<std::mutex> cameraBufferLock(m_cameraBufferMutex);
    const auto& pSubsystem{ m_pRenderSubsystems[ToId(type)] };
    if (!pSubsystem->Bind(pCommandList)) {
        return;
    }
    SetSubsystemState(type, pDeviceContext, pCommandList);

    auto pD3D12CommandList{ pCommandList->GetD3D12CommandList() };
    pD3D12CommandList->RSSetViewports(1, &viewport);
    pD3D12CommandList->RSSetScissorRects(1, &scissorRect);

    std::shared_ptr<Texture> rts{ m_pGBuffer ? m_pGBuffer : m_pTargetTexture };
    std::vector<D3D12_CPU_DESCRIPTOR_HANDLE> rtvs{ rts->GetRtvs() };
    pD3D12CommandList->OMSetRenderTargets(
        static_cast<UINT>(rtvs.size()),
        rtvs.data(),
        FALSE,
        &m_pDepthBuffer->GetDsvCpuDescHandle()
    );

    pD3D12CommandList->SetGraphicsRootConstantBufferView(
        0,
        m_pCameraCB->GetResource()->GetD3D12Resource()->GetGPUVirtualAddress()
    );

    pSubsystem->Render(pCommandList, drawCulledCommands);
}

void Scene::ClearShadowMaps(std::shared_ptr<CommandList> pCommandList) {
    std::scoped_lock<std::mutex> lightBufferLock(m_lightBufferMutex);

    // Only the slices rendered this frame
    for (const auto& pShadow : m_pShadows) {
        for (size_t viewIndex{}; viewIndex < pShadow->GetViewCount(); ++viewIndex) {
            pShadow->GetMap().pMap->ClearSlice(pCommandList, pShadow->GetSlice(viewIndex));
        }
    }
}

void Scene::RenderShadowMaps(
    const EnumFlags<RenderSubsystemType> type,
    std::shared_ptr<DeviceContext> pDeviceContext,
    std::shared_ptr<CommandList> pCommandList
) {
    if (std::scoped_lock<std::mutex> lock(m_camerasMutex); !m_isSceneReady.load() || m_pCameras.empty())
        return;

    std::scoped_lock<std::mutex> lightBufferLock(m_lightBufferMutex);
    if (m_pShadows.empty()) {
        return;
    }

    m_pShadowViewCB->GetResource()->ResourceTransition(
        pCommandList,
        D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER
    );

    const auto& pSubsystem{ m_pRenderSubsystems[ToId(type)] };
    if (!pSubsystem->Bind(pCommandList)) {
        return;
    }
    SetSubsystemState(type, pDeviceContext, pCommandList);

    const D3D12_GPU_VIRTUAL_ADDRESS viewCBAddress{
        m_pShadowViewCB->GetResource()->GetD3D12Resource()->GetGPUVirtualAddress()
    };

    // Only what differs between the views, the rest stays
    auto pD3D12CommandList{ pCommandList->GetD3D12CommandList() };
    for (const auto& pShadow : m_pShadows) {
        const D3D12_VIEWPORT viewport{ pShadow->GetViewport() };
        const D3D12_RECT scissorRect{ pShadow->GetScissorRect() };
        pD3D12CommandList->RSSetViewports(1, &viewport);
        pD3D12CommandList->RSSetScissorRects(1, &scissorRect);

        const IdRange& viewIds{ *pShadow->GetViewIds() };
        for (size_t viewIndex{}; viewIndex < viewIds.GetSize(); ++viewIndex) {
            // Depth only. The pipeline state still declares the G-buffer targets and
            // runs its pixel shader; writes to unbound targets are dropped
            const D3D12_CPU_DESCRIPTOR_HANDLE dsv{
                pShadow->GetMap().pMap->GetDsvCpuDescHandle(pShadow->GetSlice(viewIndex))
            };
            pD3D12CommandList->OMSetRenderTargets(0, nullptr, FALSE, &dsv);

            const size_t viewId{ viewIds.GetFirst() + viewIndex };
            pD3D12CommandList->SetGraphicsRootConstantBufferView(
                0,
                viewCBAddress + viewId * sizeof(ShadowViewCB)
            );

            pSubsystem->Render(pCommandList);
        }
    }
}

void Scene::SetSubsystemState(
    const EnumFlags<RenderSubsystemType> type,
    std::shared_ptr<DeviceContext> pDeviceContext,
    std::shared_ptr<CommandList> pCommandList
) const {
    auto pD3D12CommandList{ pCommandList->GetD3D12CommandList() };
    pD3D12CommandList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    pD3D12CommandList->SetDescriptorHeaps(
        1,
        pDeviceContext->GetDescriptorHeap(DescRangeType::Srv)->GetD3D12DescriptorHeap().GetAddressOf()
    );

    if (type & RenderSubsystemType::AlphaKill) {
        const auto& pMaterialManager{ pDeviceContext->GetMaterialManager() };
        pD3D12CommandList->SetGraphicsRootDescriptorTable(3, pMaterialManager->GetMaterialCbvRange()->GetGpuHandle());
        pD3D12CommandList->SetGraphicsRootDescriptorTable(4, pMaterialManager->GetMaterialSrvRange()->GetGpuHandle());
    }
}

void Scene::SetDeferredShadingComputeObject(std::shared_ptr<ComputeObject> pDeferredShadingCO) {
    m_pDeferredShadingComputeObject = pDeferredShadingCO;
}

void Scene::RunDeferredShading(
    std::shared_ptr<CommandList> pCommandListCompute,
    std::shared_ptr<DescriptorHeap> pResDescHeapManager,
    std::shared_ptr<MaterialManager> pMaterialManager,
    UINT width,
    UINT height
) {
    if (!m_pDeferredShadingComputeObject) {
        return;
    }

    m_pGBuffer->ChangeState(pCommandListCompute, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    m_pTargetTexture->ChangeState(pCommandListCompute, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

    m_pCameraCB->GetResource()->ResourceTransition(
        pCommandListCompute,
        D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER
    );

    // Filled in Update, at the start of the frame
    std::scoped_lock<std::mutex> lightCBMutex(m_lightBufferMutex);
    m_pLightCB->GetResource()->ResourceTransition(
        pCommandListCompute,
        D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER
    );
    // Root SRVs here, the camera buffer is bound as root CBVs by the depth pass before
    for (const std::shared_ptr<GPUResource>& pStructured : std::initializer_list<std::shared_ptr<GPUResource>>{
        m_pLightsBuffer->GetResource(),
        m_pShadowViewsBuffer->GetResource(),
        m_pShadowViewCB->GetResource()
    }) {
        pStructured->ResourceTransition(
            pCommandListCompute,
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE
        );
    }
    // All shader stages: the UI previews single-slice maps from a pixel shader
    for (const auto& pMap : m_shadowMaps) {
        pMap->GetTexture()->ResourceTransition(
            pCommandListCompute,
            D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE
        );
    }

    constexpr int block_size{ 8 };
    m_pDeferredShadingComputeObject->Dispatch(
        pCommandListCompute,
        { (width + block_size - 1) / block_size, (height + block_size - 1) / block_size, 1 },
        [&](std::shared_ptr<CommandList> pCommandListCompute, UINT& rootParamId) {
            auto pD3D12CommandList{ pCommandListCompute->GetD3D12CommandList() };
            pD3D12CommandList->SetComputeRootConstantBufferView(
                rootParamId++,
                m_pCameraCB->GetResource()->GetD3D12Resource()->GetGPUVirtualAddress()
            );
            pD3D12CommandList->SetComputeRootConstantBufferView(
                rootParamId++,
                m_pLightCB->GetResource()->GetD3D12Resource()->GetGPUVirtualAddress()
            );
            pD3D12CommandList->SetDescriptorHeaps(1, pResDescHeapManager->GetD3D12DescriptorHeap().GetAddressOf());
            pD3D12CommandList->SetComputeRootDescriptorTable(rootParamId++, m_pGBuffer->GetSrvDescHandle());
            pD3D12CommandList->SetComputeRootDescriptorTable(rootParamId++, m_pTargetTexture->GetUavDescHandle());
            pD3D12CommandList->SetComputeRootDescriptorTable(rootParamId++, m_pDepthBuffer->GetSrvGpuDescHandle());
            pD3D12CommandList->SetComputeRootDescriptorTable(rootParamId++, pMaterialManager->GetMaterialCbvRange()->GetGpuHandle());
            pD3D12CommandList->SetComputeRootDescriptorTable(rootParamId++, pMaterialManager->GetMaterialSrvRange()->GetGpuHandle());
            pD3D12CommandList->SetComputeRootShaderResourceView(
                rootParamId++,
                m_pLightsBuffer->GetResource()->GetD3D12Resource()->GetGPUVirtualAddress()
            );
            pD3D12CommandList->SetComputeRootShaderResourceView(
                rootParamId++,
                m_pShadowViewsBuffer->GetResource()->GetD3D12Resource()->GetGPUVirtualAddress()
            );
            pD3D12CommandList->SetComputeRootShaderResourceView(
                rootParamId++,
                m_pShadowViewCB->GetResource()->GetD3D12Resource()->GetGPUVirtualAddress()
            );
            pD3D12CommandList->SetComputeRootDescriptorTable(
                rootParamId++,
                pResDescHeapManager->GetD3D12DescriptorHeap()->GetGPUDescriptorHandleForHeapStart()
            );
        }
    );
}

void Scene::SetPostProcessing(std::shared_ptr<RenderObject> pPostProcessing) {
    m_pPostProcessing = pPostProcessing;
}

void Scene::RenderPostProcessing(
    std::shared_ptr<CommandList> pCommandList,
    std::shared_ptr<DescriptorHeap> pResDescHeapManager,
    D3D12_VIEWPORT viewport,
    D3D12_RECT scissorRect,
    D3D12_CPU_DESCRIPTOR_HANDLE renderTargetView
) {
    if (!m_pPostProcessing) {
        return;
    }

    m_pTargetTexture->ChangeState(pCommandList, D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);

    // prepare command list
    UINT rootParameterIndex{};
    {
        auto pD3D12CommandList{ pCommandList->GetD3D12CommandList() };

        m_pPostProcessing->SetPipelineStateAndRootSignature(pCommandList);

        pD3D12CommandList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

        pD3D12CommandList->RSSetViewports(1, &viewport);
        pD3D12CommandList->RSSetScissorRects(1, &scissorRect);

        pD3D12CommandList->OMSetRenderTargets(1, &renderTargetView, TRUE, nullptr);

        pD3D12CommandList->SetDescriptorHeaps(1, pResDescHeapManager->GetD3D12DescriptorHeap().GetAddressOf());
        pD3D12CommandList->SetGraphicsRootDescriptorTable(
            rootParameterIndex++,
            m_pTargetTexture->GetSrvDescHandle()
        );
    }

    m_pPostProcessing->Render(pCommandList, rootParameterIndex);
}

bool Scene::UpdateCamera(float deltaTime) {
    std::scoped_lock<std::mutex> lock(m_camerasMutex);

    // Every frame, not only after an input: a fly camera coasts to a stop
    if (m_isDebugCameraActive.load()) {
        m_pDebugCamera->Update(deltaTime);
        return true;
    }

    if (!m_isUpdateCamera.load()) {
        return false;
    }

    DynamicCamera* pDynamicCamera{ dynamic_cast<DynamicCamera*>(m_pCameras.at(m_currCameraId).get()) };
    if (!pDynamicCamera) {
        return false;
    }

    pDynamicCamera->Update(deltaTime);
    return true;
}

void Scene::UpdateCameraBuffer(
    std::shared_ptr<DeviceContext> pDeviceContext,
    std::shared_ptr<CommandList> pCommandList
) {
    std::unique_lock<std::mutex> camerasMutexLock(m_camerasMutex);
    if (m_pCameras.empty()) {
        return;
    }

    // The one place that follows the debug camera
    std::shared_ptr<Camera> pCamera{
        m_isDebugCameraActive.load()
            ? std::static_pointer_cast<Camera>(m_pDebugCamera)
            : m_pCameras.at(m_currCameraId)
    };
    // Culling keeps to the current camera
    std::shared_ptr<Camera> pCullingCamera{ m_pCameras.at(m_currCameraId) };

    std::unique_lock<std::mutex> cameraBufferLock(m_cameraBufferMutex);

    CameraBuffer sceneBuffer{ *m_pCameraCB->GetStorageData() };
    sceneBuffer.Update(pCamera);

    CameraBuffer cullingCameraBuffer{ *m_pCullingCameraCB->GetStorageData() };
    cullingCameraBuffer.Update(pCullingCamera);

    camerasMutexLock.unlock();

    m_pCameraCB->UpdateAll(&sceneBuffer, 1);
    m_pCullingCameraCB->UpdateAll(&cullingCameraBuffer, 1);
    cameraBufferLock.unlock();

    m_pCameraCB->PerformUpdate(pDeviceContext, pCommandList);
    m_pCullingCameraCB->PerformUpdate(pDeviceContext, pCommandList);

    m_pCameraCB->GetResource()->ResourceTransition(
        pCommandList,
        D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER
    );
    m_pCullingCameraCB->GetResource()->ResourceTransition(
        pCommandList,
        D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER
    );
}

void Scene::UpdateLightBuffer(
    std::shared_ptr<DeviceContext> pDeviceContext,
    std::shared_ptr<CommandList> pCommandList
) {
    std::scoped_lock<std::mutex> lock(m_lightBufferMutex);

    m_pShadows.clear();
    m_shadowMaps.clear();

    // Slices first: an array grows to fit them and its view moves in the heap with it,
    // which the views written below refer to
    for (const auto& pLight : m_pLights) {
        if (std::shared_ptr<LightShadow> pShadow{ pLight->GetShadow() }) {
            pShadow->AcquireMap(GetShadowMapArray(
                pDeviceContext,
                pShadow->GetSettings().resolution,
                pShadow->GetViewCount()
            ));
            pShadow->AcquireViewIds(m_pShadowViewIds);
        }
    }
    for (const auto& [resolution, pArray] : m_pShadowMapArrays) {
        pArray->Update(pDeviceContext, pCommandList);
    }

    m_lightBuffer.lightsCount.x = static_cast<uint32_t>(m_pLights.size());
    for (size_t lightId{}; lightId < m_pLights.size(); ++lightId) {
        const LightSource& light{ *m_pLights[lightId] };
        LightDesc lightDesc{ light.GetLightDesc() };

        if (std::shared_ptr<LightShadow> pShadow{ m_pLights[lightId]->GetShadow() }) {
            AddShadowViews(light, pShadow, lightDesc);
        }

        UpdateIfChanged(*m_pLightsBuffer, lightId, lightDesc);
    }

    m_pLightsBuffer->PerformUpdate(pDeviceContext, pCommandList);
    m_pShadowViewsBuffer->PerformUpdate(pDeviceContext, pCommandList);
    m_pShadowViewCB->PerformUpdate(pDeviceContext, pCommandList);

    m_pLightCB->UpdateAll(&m_lightBuffer, 1);
    m_pLightCB->PerformUpdate(pDeviceContext, pCommandList);
}

const std::shared_ptr<ShadowMapArray>& Scene::GetShadowMapArray(
    std::shared_ptr<DeviceContext> pDeviceContext,
    UINT resolution,
    UINT16 sliceCount
) {
    std::shared_ptr<ShadowMapArray>& pArray{ m_pShadowMapArrays[resolution] };
    if (!pArray) {
        pArray = std::make_shared<ShadowMapArray>(
            m_name + L"/ShadowMaps" + std::to_wstring(resolution),
            pDeviceContext,
            resolution,
            sliceCount
        );
    }
    return pArray;
}

void Scene::AddShadowViews(
    const LightSource& light,
    const std::shared_ptr<LightShadow>& pShadow,
    LightDesc& lightDesc
) {
    const std::shared_ptr<DepthBuffer>& pMap{ pShadow->GetMap().pMap };

    // Shadows of one resolution share its array
    if (std::find(m_shadowMaps.begin(), m_shadowMaps.end(), pMap) == m_shadowMaps.end()) {
        m_shadowMaps.push_back(pMap);
    }

    const IdRange& viewIds{ *pShadow->GetViewIds() };
    lightDesc.shadow = {
        static_cast<uint32_t>(viewIds.GetFirst()),
        static_cast<uint32_t>(viewIds.GetSize()),
        0, 0
    };

    // Same index in the view and camera buffers
    for (size_t viewIndex{}; viewIndex < viewIds.GetSize(); ++viewIndex) {
        ShadowViewCB viewCB{};
        ShadowViewDesc viewDesc{};
        pShadow->ComputeView(light, viewIndex, viewCB.camera, viewDesc);

        const size_t viewId{ viewIds.GetFirst() + viewIndex };
        UpdateIfChanged(*m_pShadowViewsBuffer, viewId, viewDesc);
        UpdateIfChanged(*m_pShadowViewCB, viewId, viewCB);
    }

    m_pShadows.push_back(pShadow);
}

// UI

#include "imgui.h"

void Scene::DrawSettingsUI() {
	// Camera settings
    {
        std::scoped_lock<std::mutex> lock(m_camerasMutex);
        if (m_pCameras.empty()) {
            return;
        }
        DrawSettings(*m_pCameras.at(m_currCameraId));
    }

    // Debug camera
    {
        if (ImGui::Begin("Debug Camera")) {
            bool isActive{ m_isDebugCameraActive.load() };
            if (ImGui::Checkbox("Fly around (F)", &isActive)) {
                SwitchDebugCamera();
            }

            if (m_isDebugCameraActive.load()) {
                ImGui::TextUnformatted("Shadows and culling follow the current camera");
                if (ImGui::Button("Snap to current camera")) {
                    // Switching on starts there: off and on again
                    SwitchDebugCamera();
                    SwitchDebugCamera();
                }

                std::scoped_lock<std::mutex> lock(m_camerasMutex);
                DrawSettings(m_pDebugCamera->GetSettings());
            }
        }
        ImGui::End();
    }

	// Light settings
    {
        std::scoped_lock<std::mutex> lock(m_lightBufferMutex);

        if (ImGui::Begin("Lights")) {
            DrawSettings(m_lightBuffer);

            ImGui::SeparatorText("Sources");
            ImGui::Text("Count: %zu", m_pLights.size());

            if (ImGui::Button("+")) {
                m_pLights.push_back(std::make_shared<PointLight>());
            }
            ImGui::SameLine();
            if (ImGui::Button("-") && !m_pLights.empty()) {
                m_pLights.pop_back();
            }

            for (size_t lightId{}; lightId < m_pLights.size(); ++lightId) {
                ImGui::PushID(static_cast<int>(lightId));
                if (ImGui::TreeNode("source", "%s %zu", LightTypeName(m_pLights[lightId]->GetType()), lightId)) {
                    int lightType{ static_cast<int>(m_pLights[lightId]->GetType()) };
                    if (ImGui::Combo("Type", &lightType, "Point\0Directional\0Spot\0")) {
                        switch (static_cast<LightType>(lightType)) {
                        case LightType::Point:
                            m_pLights[lightId] = std::make_shared<PointLight>();
                            break;
                        case LightType::Directional:
                            m_pLights[lightId] = std::make_shared<DirectionalLight>();
                            break;
                        case LightType::Spot:
                            m_pLights[lightId] = std::make_shared<SpotLight>();
                            break;
                        }
                    }

                    DrawSettings(*m_pLights[lightId]);
                    ImGui::TreePop();
                }
                ImGui::PopID();
            }
        }
        ImGui::End();
    }

    // Culling
    {
        if (ImGui::Begin("Culling")) {
            DrawSettings(m_cullingSettings);
            DrawCullingStatsUI();
        }
        ImGui::End();
    }
}

void Scene::DrawCullingStatsUI() {
    // The order follows the flags: Default, Dynamic, AlphaKill, AlphaKill | Dynamic
    static constexpr const char* SubsystemNames[]{
        "Static", "Dynamic", "Static alpha", "Dynamic alpha"
    };
    constexpr size_t SubsystemCount{ static_cast<size_t>(RenderSubsystemType::Count) };
    static_assert(_countof(SubsystemNames) == SubsystemCount);

    ImGui::SeparatorText("Counts");

    if (!m_cullingSettings.twoPassCulling) {
        ImGui::TextUnformatted("Two pass culling is off, nothing is counted");
        return;
    }

    // Read back without stalling the GPU, so these describe a frame that has
    // already been presented
    const SceneCullingStats stats{ m_pCullingStatsReadback->GetLatest() };

    CullingStats total{};
    size_t totalObjects{};

    constexpr ImGuiTableFlags TableFlags{
        ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit
    };
    if (ImGui::BeginTable("CullingStats", 8, TableFlags)) {
        ImGui::TableSetupColumn("Subsystem");
        ImGui::TableSetupColumn("Objects");
        ImGui::TableSetupColumn("Drawn 1");
        ImGui::TableSetupColumn("Frustum 1");
        ImGui::TableSetupColumn("Drawn 2");
        ImGui::TableSetupColumn("Frustum 2");
        ImGui::TableSetupColumn("Occluded");
        ImGui::TableSetupColumn("Visible");
        ImGui::TableHeadersRow();

        auto drawRow = [](const char* name, size_t objects, const CullingStats& row) {
            ImGui::TableNextRow();

            ImGui::TableNextColumn();
            ImGui::TextUnformatted(name);

            ImGui::TableNextColumn();
            ImGui::Text("%zu", objects);

            const uint32_t values[]{
                row.drawn[0],
                row.frustumCulled[0],
                row.drawn[1],
                row.frustumCulled[1],
                row.occlusionCulledSecondPass,
                row.visible
            };
            for (const uint32_t value : values) {
                ImGui::TableNextColumn();
                ImGui::Text("%u", value);
            }
        };

        for (size_t i{}; i < SubsystemCount; ++i) {
            const CullingStats& row{ stats.perSubsystem[i] };
            const size_t objects{
                m_pRenderSubsystems[i] ? m_pRenderSubsystems[i]->GetObjectsCount() : 0
            };

            drawRow(SubsystemNames[i], objects, row);

            totalObjects += objects;
            total.drawn[0] += row.drawn[0];
            total.frustumCulled[0] += row.frustumCulled[0];
            total.drawn[1] += row.drawn[1];
            total.frustumCulled[1] += row.frustumCulled[1];
            total.occlusionCulledSecondPass += row.occlusionCulledSecondPass;
            total.visible += row.visible;
        }

        drawRow("Total", totalObjects, total);

        ImGui::EndTable();
    }

    // Everything the first pass redrew and the second pass then found hidden was
    // work spent on nothing, which is what the algorithm is judged by
    const uint32_t drawn{ total.drawn[0] + total.drawn[1] };
    ImGui::Text("Drawn %u, of them wasted %u", drawn, drawn - std::min(drawn, total.visible));

    // The second pass tests every object, so its numbers describe the whole frame:
    // the first pass only redraws what the previous frame left visible
    ImGui::TextUnformatted("Drawn 1 is what the previous frame saw, drawn 2 what appeared");
    ImGui::Text("Depth pyramid: %u x %u", m_pDepthBuffer->GetHzbSize(), m_pDepthBuffer->GetHzbSize());
}

bool DrawSettings(Scene::CullingSettings& settings) {
    bool isChanged{};

    // Off draws everything in a single pass, which is the reference picture
    isChanged |= ImGui::Checkbox("Two pass culling", &settings.twoPassCulling);

    ImGui::BeginDisabled(!settings.twoPassCulling);
    isChanged |= ImGui::Checkbox("Frustum culling", &settings.frustumCulling);
    isChanged |= ImGui::Checkbox("Occlusion culling", &settings.occlusionCulling);

    // Sphere is what the article tests, box survives non-uniform scale
    int volume{ static_cast<int>(settings.boundingVolume) };
    if (ImGui::Combo("Bounding volume", &volume, "AABB\0Sphere\0")) {
        settings.boundingVolume = static_cast<BoundingVolumeType>(volume);
        isChanged = true;
    }
    ImGui::EndDisabled();

    return isChanged;
}
