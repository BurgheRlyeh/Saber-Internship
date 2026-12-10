#pragma once

#include "Headers.h"

#include <array>
#include <map>
#include <mutex>

#include "DynamicUploadRingBuffer.h"
#include "IndirectCommand.h"
#include "LightBuffer.h"
#include "CameraBuffer.h"
#include "CullingParams.h"
#include "ReadbackBuffer.h"
#include "RenderSubsystemTypes.h"

template <typename T>
class Buffer;
class Camera;
class CommandList;
class FlyCamera;
class ComputeObject;
class DepthBuffer;
class DescriptorHeap;
class Device;
class DeviceContext;
class GBuffer;
class GrowingRangeAllocator;
class HiDepthBuffer;
class LightSource;
class LightShadow;
class MaterialManager;
class RenderObject;
class ShadowMapArray;
template <IndirectCommandConcept IndirectCommand>
class RenderSubsystem;
class Texture;

class Scene {
public:
    struct CullingSettings {
        bool twoPassCulling{ true };
        bool frustumCulling{ true };
        bool occlusionCulling{ true };
        BoundingVolumeType boundingVolume{ BoundingVolumeType::AABB };
    };

    // What both culling passes counted, one block per subsystem
    struct SceneCullingStats {
        CullingStats perSubsystem[static_cast<size_t>(RenderSubsystemType::Count)]{};
    };

private:
    std::wstring m_name{};

    std::shared_ptr<Buffer<CameraBuffer>> m_pCameraCB{};
    std::mutex m_cameraBufferMutex{};

    // Always follows the current camera, not debug one
    std::shared_ptr<Buffer<CameraBuffer>> m_pCullingCameraCB{};
    std::shared_ptr<GPUResource> m_pCounterResetter{};

    std::vector<std::shared_ptr<LightSource>> m_pLights{};

    LightBuffer m_lightBuffer{};
    std::shared_ptr<Buffer<LightBuffer>> m_pLightCB{};
    std::mutex m_lightBufferMutex{};

    // Lights and its shadows data. Both grows with the scene
    std::shared_ptr<Buffer<LightDesc>> m_pLightsBuffer{};
    std::shared_ptr<Buffer<ShadowViewDesc>> m_pShadowViewsBuffer{};

    // One element per shadow view, 256-aligned so each one binds as a root CBV
    struct alignas(D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT) ShadowViewCB {
        CameraBuffer camera;
    };
    // The lighting pass reads the buffer as a CameraBuffer structured buffer: the strides match
    static_assert(sizeof(ShadowViewCB) == sizeof(CameraBuffer));
    std::shared_ptr<Buffer<ShadowViewCB>> m_pShadowViewCB{};

    // A shadow keeps its range of views in the view and camera buffers while it lives.
    // Elements are written only when they change
    std::shared_ptr<GrowingRangeAllocator> m_pShadowViewIds{};

    std::map<UINT, std::shared_ptr<ShadowMapArray>> m_pShadowMapArrays{};

    // This frame's shadows, the ones RenderShadowMaps renders, and their distinct arrays.
    // Rebuilt with the light buffer every frame, under its mutex
    std::vector<std::shared_ptr<LightShadow>> m_pShadows{};
    std::vector<std::shared_ptr<DepthBuffer>> m_shadowMaps{};

    std::array<
        std::shared_ptr<RenderSubsystem<ConstMesh4IndirectCommand>>,
        static_cast<size_t>(RenderSubsystemType::Count)
    > m_pRenderSubsystems{};

    std::vector<std::shared_ptr<Camera>> m_pCameras{};
    std::mutex m_camerasMutex{};
    std::atomic<bool> m_isUpdateCamera{};
    std::shared_ptr<FlyCamera> m_pDebugCamera{};
    std::atomic<bool> m_isDebugCameraActive{};
    size_t m_currCameraId{};

    std::atomic<bool> m_isSceneReady{};

    std::shared_ptr<Texture> m_pTargetTexture{};
    std::shared_ptr<HiDepthBuffer> m_pDepthBuffer{};
    std::shared_ptr<GBuffer> m_pGBuffer{};

    // Written by the culling passes, copied out once per frame,
    // read back a few frames later
    static constexpr size_t CullingStatsSlots{ 8 };
    CullingSettings m_cullingSettings{};
    std::shared_ptr<GPUResource> m_pCullingStats{};
    std::unique_ptr<ReadbackBuffer<SceneCullingStats>> m_pCullingStatsReadback{};

    std::shared_ptr<ComputeObject> m_pOcclusionCulling{};
    std::shared_ptr<ComputeObject> m_pDeferredShadingComputeObject{};

    std::shared_ptr<RenderObject> m_pPostProcessing{};

public:
    Scene() = delete;
    Scene(
        const std::wstring& name,
        std::shared_ptr<DeviceContext> pDeviceContext,
        std::shared_ptr<HiDepthBuffer> m_pDepthBuffer,
        std::shared_ptr<GBuffer> m_pGBuffer
    );

    void Resize(
        std::shared_ptr<Device> pDevice,
        uint64_t width,
        uint32_t height
    );

    void InitializeRenderSubsystems(
        std::shared_ptr<DeviceContext> pDeviceContext,
        std::shared_ptr<ComputeObject> pIndirectUpdater
    ) const;

    void SetSceneReadiness(bool value);
    bool IsSceneReady();

    void SetDepthBuffer(std::shared_ptr<HiDepthBuffer> pDepthBuffer);
    std::shared_ptr<HiDepthBuffer> GetDepthBuffer();

    std::shared_ptr<GBuffer> GetGBuffer();
    void SetGBuffer(std::shared_ptr<GBuffer> pGBuffer);

    void Update(
        std::shared_ptr<DeviceContext> pDeviceContext,
        std::shared_ptr<CommandList> pCommandList,
        float deltaTime
    );
    void BeforeFrameJob(std::shared_ptr<CommandList> pCommandList);

    void AddCamera(const std::shared_ptr<Camera>&& pCamera);
    void UpdateCamerasAspectRatio(float aspectRatio);
    bool MoveCamera(float forwardCoef, float rightCoef);
    bool RotateCamera(float deltaTheta, float deltaPhi);
    bool ZoomCamera(float delta);
    bool SetCurrentCamera(size_t cameraId);
    void NextCamera();
    void SwitchCameraProjection();
    void SwitchDebugCamera();
    bool IsDebugCameraActive() const;

    void SetAmbientLight(
        const DirectX::XMFLOAT3& color,
        const float& power = 1.f
    );
    bool AddLight(const std::shared_ptr<LightSource>& pLight);

    size_t GetLightCount();
    std::shared_ptr<LightSource> GetLight(size_t lightId);

    // An invalid handle when the subsystem is full
    RenderObjectHandle AddObject(
        const EnumFlags<RenderSubsystemType> type,
        std::shared_ptr<RenderObject> pObject
    ) const;
    void UpdateObjectMatrix(RenderObjectHandle handle, const DirectX::XMMATRIX& modelMatrix) const;
    void RenderObjects(
        const EnumFlags<RenderSubsystemType> type,
        std::shared_ptr<DeviceContext> pDeviceContext,
        std::shared_ptr<CommandList> pCommandListDirect,
        D3D12_VIEWPORT viewport,
        D3D12_RECT scissorRect,
        bool secondPass = false
    );

    void SetOcclusionCullingComputeObject(std::shared_ptr<ComputeObject> pOcclusionCulling);

    void ResetCullingStats(std::shared_ptr<CommandList> pCommandList);
    void CopyCullingStatsForReadback(std::shared_ptr<CommandList> pCommandList);
    void FinishFrame(uint64_t fenceValue, uint64_t completedFenceValue);

    void CullObjects(
        const EnumFlags<RenderSubsystemType> type,
        std::shared_ptr<DeviceContext> pDeviceContext,
        std::shared_ptr<CommandList> pCommandList,
        bool secondPass
    );

    // Once a frame, before the maps are rendered
    void ClearShadowMaps(std::shared_ptr<CommandList> pCommandList);
    // Depth of one subsystem's objects into every shadow view, ahead of the lighting pass
    void RenderShadowMaps(
        const EnumFlags<RenderSubsystemType> type,
        std::shared_ptr<DeviceContext> pDeviceContext,
        std::shared_ptr<CommandList> pCommandList
    );

    void SetDeferredShadingComputeObject(std::shared_ptr<ComputeObject> pDeferredShadingCO);
    void RunDeferredShading(
        std::shared_ptr<CommandList> pCommandListCompute,
        std::shared_ptr<DescriptorHeap> pResDescHeapManager,
        std::shared_ptr<MaterialManager> pMaterialManager,
        UINT width,
        UINT height
    );

    void SetPostProcessing(std::shared_ptr<RenderObject> pPostProcessing);
    void RenderPostProcessing(
        std::shared_ptr<CommandList> pCommandListDirect,
        std::shared_ptr<DescriptorHeap> pResDescHeapManager,
        D3D12_VIEWPORT viewport,
        D3D12_RECT scissorRect,
        D3D12_CPU_DESCRIPTOR_HANDLE renderTargetView
    );

private:
    bool UpdateCamera(float deltaTime);

    void UpdateCameraBuffer(
        std::shared_ptr<DeviceContext> pDeviceContext,
        std::shared_ptr<CommandList> pCommandList
    );
    void UpdateRenderSubsystems(
        std::shared_ptr<DeviceContext> pDeviceContext,
        std::shared_ptr<CommandList> pCommandList
    );
    void UpdateLightBuffer(
        std::shared_ptr<DeviceContext> pDeviceContext,
        std::shared_ptr<CommandList> pCommandList
    );

    const std::shared_ptr<ShadowMapArray>& GetShadowMapArray(
        std::shared_ptr<DeviceContext> pDeviceContext,
        UINT resolution,
        UINT16 sliceCount
    );

    // What every draw of the subsystem shares, after its Bind: topology, the descriptor heap
    // and the material tables of the alpha-killed ones
    void SetSubsystemState(
        const EnumFlags<RenderSubsystemType> type,
        std::shared_ptr<DeviceContext> pDeviceContext,
        std::shared_ptr<CommandList> pCommandList
    ) const;

    // Writes the shadow's views into its range of the view buffers
    void AddShadowViews(
        const LightSource& light,
        const std::shared_ptr<LightShadow>& pShadow,
        LightDesc& lightDesc
    );

public:
    void DrawSettingsUI();

private:
    void DrawCullingStatsUI();
};

// UI
bool DrawSettings(Scene::CullingSettings& settings);
