#pragma once

#include "ComputeObject.h"
#include "CullingParams.h"
#include "DeviceContext.h"
#include "EnumHelpers.h"

// Two-pass occlusion culling
class OcclusionCulling {
public:
    enum class RootParam : UINT {
        CameraCB,
        CullingCB,
        ModelBuffers,
        SourceCommands,
        CulledCommands,
        CulledCommandsCount,
        Visibility,
        Stats,
        HiZBuffer,

        Count
    };

    static std::shared_ptr<ComputeObject> CreateConstMesh4Culling(
        std::shared_ptr<DeviceContext> pDeviceContext
    ) {
        return Create(pDeviceContext, L"OcclusionCullingConstMesh4.cso");
    }

private:
    static std::shared_ptr<ComputeObject> Create(
        std::shared_ptr<DeviceContext> pDeviceContext,
        const std::wstring& filename
    ) {
        std::shared_ptr<ComputeObject> pComputeObj{ std::make_shared<ComputeObject>() };
        pComputeObj->InitMaterial(
            pDeviceContext,
            ComputeObject::RootSignatureData{
                CreateRootSignatureBlob(),
                L"OcclusionCullingRootSignature"
            },
            ComputeObject::ComputeShaderData{ filename }
        );

        return pComputeObj;
    }

    static Microsoft::WRL::ComPtr<D3DBlob> CreateRootSignatureBlob() {
        static_assert(sizeof(CullingParams) % sizeof(uint32_t) == 0);

        uint32_t srCbv{}, srSrv{}, srUav{};
        CD3DX12_ROOT_PARAMETER1 rootParameters[ToId(RootParam::Count)]{};

        rootParameters[ToId(RootParam::CameraCB)].InitAsConstantBufferView(srCbv++);
        rootParameters[ToId(RootParam::CullingCB)].InitAsConstants(
            sizeof(CullingParams) / sizeof(uint32_t),
            srCbv++
        );

        rootParameters[ToId(RootParam::ModelBuffers)].InitAsShaderResourceView(srSrv++);
        rootParameters[ToId(RootParam::SourceCommands)].InitAsShaderResourceView(srSrv++);

        rootParameters[ToId(RootParam::CulledCommands)].InitAsUnorderedAccessView(srUav++);
        rootParameters[ToId(RootParam::CulledCommandsCount)].InitAsUnorderedAccessView(srUav++);
        rootParameters[ToId(RootParam::Visibility)].InitAsUnorderedAccessView(srUav++);
        rootParameters[ToId(RootParam::Stats)].InitAsUnorderedAccessView(srUav++);

        CD3DX12_DESCRIPTOR_RANGE1 rangeSrvHzb[1]{};
        rangeSrvHzb[0].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, srSrv++);
        rootParameters[ToId(RootParam::HiZBuffer)].InitAsDescriptorTable(
            _countof(rangeSrvHzb),
            rangeSrvHzb
        );

        CD3DX12_VERSIONED_ROOT_SIGNATURE_DESC rootSignatureDescription;
        rootSignatureDescription.Init_1_1(_countof(rootParameters), rootParameters);

        Microsoft::WRL::ComPtr<D3DBlob> rootSignatureBlob, errorBlob;
        HRESULT hr{ D3DX12SerializeVersionedRootSignature(
            &rootSignatureDescription,
            D3D_ROOT_SIGNATURE_VERSION_1_1,
            &rootSignatureBlob,
            &errorBlob
        ) };
        if (FAILED(hr) && errorBlob) {
            OutputDebugStringA(static_cast<char*>(errorBlob->GetBufferPointer()));
        }
        ThrowIfFailed(hr);

        return rootSignatureBlob;
    }
};
