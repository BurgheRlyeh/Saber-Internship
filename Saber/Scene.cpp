#include "Scene.h"

#include <algorithm>
#include <cstring>
#include <functional>

#include "Buffer.h"
#include "Camera.h"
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

    m_pShadowViewCB = std::make_shared<Buffer<ShadowViewCB>>(
        m_name + L"/ShadowViewCB",
        pDeviceContext,
        SHADOW_VIEWS_MAX_COUNT,
        GPUResource::AllocationDesc{},
        GPUResource::ResourceDesc{
            CD3DX12_RESOURCE_DESC::Buffer(0),
            D3D12_RESOURCE_STATE_GENERIC_READ
        },
        EnumFlags<ResourceView>{ ResourceView::None }
    );
    m_pShadowViewCB->CreateStorage<VectorBufferStorage<ShadowViewCB>>();
    m_pShadowViewCB->CreateUpdater<WholeBufferUpdater<ShadowViewCB>>();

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
}

bool Scene::MoveCamera(float forwardCoef, float rightCoef) {
    std::scoped_lock<std::mutex> lock(m_camerasMutex);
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
    DynamicCamera* pDynamicCamera{ dynamic_cast<DynamicCamera*>(m_pCameras.at(m_currCameraId).get()) };
    if (!pDynamicCamera) {
        return false;
    }

    pDynamicCamera->Rotate(deltaTheta, deltaPhi);
    m_isUpdateCamera.store(true);
    return true;
}

bool Scene::ZoomCamera(float delta) {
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

void Scene::AddObject(
    const EnumFlags<RenderSubsystemType> type,
    std::shared_ptr<RenderObject> pObject
) const {
    m_pRenderSubsystems[ToId(type)]->Add(pObject);
}
void Scene::RenderObjects(
    const EnumFlags<RenderSubsystemType> type,
    std::shared_ptr<DeviceContext> pDeviceContext,
    std::shared_ptr<CommandList> pCommandList,
    D3D12_VIEWPORT viewport,
    D3D12_RECT scissorRect
) {
    if (std::scoped_lock<std::mutex> lock(m_camerasMutex); !m_isSceneReady.load() || m_pCameras.empty())
        return;

    m_pCameraCB->GetResource()->ResourceTransition(
        pCommandList,
        D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER
    );

    auto commandListPrepare = [&] {
        auto pD3D12CommandList{ pCommandList->GetD3D12CommandList() };
        pD3D12CommandList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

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
        pD3D12CommandList->SetDescriptorHeaps(1, pDeviceContext->GetDescriptorHeap(DescRangeType::Srv)->GetD3D12DescriptorHeap().GetAddressOf());
        if (type & RenderSubsystemType::AlphaKill) {
            const auto& pMaterialManager{ pDeviceContext->GetMaterialManager() };
            pD3D12CommandList->SetGraphicsRootDescriptorTable(3, pMaterialManager->GetMaterialCbvRange()->GetGpuHandle());
            pD3D12CommandList->SetGraphicsRootDescriptorTable(4, pMaterialManager->GetMaterialSrvRange()->GetGpuHandle());
        }
        };

    std::scoped_lock<std::mutex> cameraBufferLock(m_cameraBufferMutex);
    m_pRenderSubsystems[ToId(type)]->Render(
        pCommandList,
        commandListPrepare
    );
}

void Scene::ClearShadowMaps(std::shared_ptr<CommandList> pCommandList) {
    std::scoped_lock<std::mutex> lightBufferLock(m_lightBufferMutex);

    // Whole maps, so a region of an atlas no light renders this frame stays empty
    for (const auto& pMap : m_shadowMaps) {
        pMap->Clear(pCommandList);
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
    if (m_shadowViews.empty()) {
        return;
    }

    m_pShadowViewCB->GetResource()->ResourceTransition(
        pCommandList,
        D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER
    );

    const D3D12_GPU_VIRTUAL_ADDRESS viewCBAddress{
        m_pShadowViewCB->GetResource()->GetD3D12Resource()->GetGPUVirtualAddress()
    };

    for (size_t viewId{}; viewId < m_shadowViews.size(); ++viewId) {
        const ShadowRenderView& view{ m_shadowViews[viewId] };
        const D3D12_CPU_DESCRIPTOR_HANDLE dsv{ view.pMap->GetDsvCpuDescHandle(view.slice) };

        auto commandListPrepare = [&] {
            auto pD3D12CommandList{ pCommandList->GetD3D12CommandList() };
            pD3D12CommandList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

            pD3D12CommandList->RSSetViewports(1, &view.viewport);
            pD3D12CommandList->RSSetScissorRects(1, &view.scissorRect);

            // Depth only. The pipeline state still declares the G-buffer targets and
            // runs its pixel shader; writes to unbound targets are dropped
            pD3D12CommandList->OMSetRenderTargets(0, nullptr, FALSE, &dsv);

            pD3D12CommandList->SetGraphicsRootConstantBufferView(
                0,
                viewCBAddress + viewId * sizeof(ShadowViewCB)
            );
            pD3D12CommandList->SetDescriptorHeaps(1, pDeviceContext->GetDescriptorHeap(DescRangeType::Srv)->GetD3D12DescriptorHeap().GetAddressOf());
            if (type & RenderSubsystemType::AlphaKill) {
                const auto& pMaterialManager{ pDeviceContext->GetMaterialManager() };
                pD3D12CommandList->SetGraphicsRootDescriptorTable(3, pMaterialManager->GetMaterialCbvRange()->GetGpuHandle());
                pD3D12CommandList->SetGraphicsRootDescriptorTable(4, pMaterialManager->GetMaterialSrvRange()->GetGpuHandle());
            }
        };

        m_pRenderSubsystems[ToId(type)]->Render(pCommandList, commandListPrepare);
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
    m_pLightsBuffer->GetResource()->ResourceTransition(
        pCommandListCompute,
        D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE
    );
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

    std::shared_ptr<Camera> pCamera{ m_pCameras.at(m_currCameraId) };
    DirectX::XMFLOAT3 cameraPosition{ pCamera->GetPosition() };

    std::unique_lock<std::mutex> cameraBufferLock(m_cameraBufferMutex);

    CameraBuffer sceneBuffer{ *m_pCameraCB->GetStorageData() };
    sceneBuffer.viewProjMatrix = pCamera->GetViewProjectionMatrix();
    sceneBuffer.invViewProjMatrix = DirectX::XMMatrixInverse(nullptr, sceneBuffer.viewProjMatrix);
    sceneBuffer.cameraPosition = { cameraPosition.x, cameraPosition.y, cameraPosition.z, 0.f };
    const Camera::Settings& cameraSettings{ pCamera->GetSettings() };
    sceneBuffer.nearFar = { cameraSettings.nearPlane, cameraSettings.farPlane, 0.f, 0.f };

    camerasMutexLock.unlock();

    m_pCameraCB->UpdateAll(&sceneBuffer, 1);
    cameraBufferLock.unlock();

    m_pCameraCB->PerformUpdate(pDeviceContext, pCommandList);
}

void Scene::UpdateLightBuffer(
    std::shared_ptr<DeviceContext> pDeviceContext,
    std::shared_ptr<CommandList> pCommandList
) {
    std::scoped_lock<std::mutex> lock(m_lightBufferMutex);

    m_shadowMaps.clear();
    m_shadowViews.clear();
    std::vector<ShadowViewCB> viewCBs{};

    m_lightBuffer.lightsCount.x = static_cast<uint32_t>(m_pLights.size());
    for (size_t lightId{}; lightId < m_pLights.size(); ++lightId) {
        LightSource& light{ *m_pLights[lightId] };
        LightDesc lightDesc{ light.GetLightDesc() };

        if (std::shared_ptr<LightShadow> pShadow{ light.GetShadow() }) {
            if (!pShadow->GetMap().IsValid()) {
                pShadow->CreateMap(
                    pDeviceContext,
                    m_name + L"/Light" + std::to_wstring(lightId) + L"/ShadowMap"
                );
            }
            pShadow->Update(pDeviceContext, pCommandList);
            AddShadowViews(light, *pShadow, viewCBs);
        }

        UpdateIfChanged(*m_pLightsBuffer, lightId, lightDesc);
    }

    m_pLightsBuffer->PerformUpdate(pDeviceContext, pCommandList);

    if (!viewCBs.empty()) {
        m_pShadowViewCB->UpdateAll(viewCBs.data(), viewCBs.size());
        m_pShadowViewCB->PerformUpdate(pDeviceContext, pCommandList);
    }

    m_pLightCB->UpdateAll(&m_lightBuffer, 1);
    m_pLightCB->PerformUpdate(pDeviceContext, pCommandList);
}

void Scene::AddShadowViews(
    const LightSource& light,
    const LightShadow& shadow,
    std::vector<ShadowViewCB>& viewCBs
) {
    const ShadowMapRegion& region{ shadow.GetMap() };
    if (!region.IsValid()) {
        return;
    }

    const size_t viewCount{ shadow.GetViewCount() };
    if (m_shadowViews.size() + viewCount > SHADOW_VIEWS_MAX_COUNT) {
        return;
    }

    // Lights sharing an atlas share its map
    if (std::find(m_shadowMaps.begin(), m_shadowMaps.end(), region.pMap) == m_shadowMaps.end()) {
        m_shadowMaps.push_back(region.pMap);
    }

    const D3D12_VIEWPORT viewport{ shadow.GetViewport() };
    const D3D12_RECT scissorRect{ shadow.GetScissorRect() };

    for (size_t viewId{}; viewId < viewCount; ++viewId) {
        const StaticCamera camera{ light.GetShadowCamera(shadow, viewId) };

        ShadowViewCB viewCB{};
        viewCB.camera.Update(camera);
        viewCBs.push_back(viewCB);

        m_shadowViews.push_back(ShadowRenderView{
            .pMap{ region.pMap },
            .slice{ shadow.GetSlice(viewId) },
            .viewport{ viewport },
            .scissorRect{ scissorRect }
        });
    }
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
}
