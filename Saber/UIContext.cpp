#include "UIContext.h"

#include "CommandList.h"
#include "CommandQueue.h"
#include "DescriptorHeapManager.h"
#include "DescriptorHeapRange.h"
#include "DeviceContext.h"
#include "Device.h"
#include "Resources.h"

#include "imgui.h"
#include "backends/imgui_impl_win32.h"
#include "backends/imgui_impl_dx12.h"

#include <mutex>

// The window thread feeds input events while the render thread builds the frame,
// and ImGui's context is not thread-safe. Recursive: SetCapture/ReleaseCapture in
// the Win32 handler send WM_CAPTURECHANGED straight back into WndProc
namespace {
    std::recursive_mutex g_imGuiMutex{};
}

// ImGui DX12 backend wants C-style callbacks to allocate/free SRVs.
namespace {
    DescRange* g_pImGuiSrvRange{};

    void ImGuiSrvAlloc(
        ImGui_ImplDX12_InitInfo*,
        D3D12_CPU_DESCRIPTOR_HANDLE* outCpu,
        D3D12_GPU_DESCRIPTOR_HANDLE* outGpu
    ) {
        assert(g_pImGuiSrvRange);
        const size_t id{ g_pImGuiSrvRange->Allocate() };
        *outCpu = g_pImGuiSrvRange->GetCpuHandle(id);
        *outGpu = g_pImGuiSrvRange->GetGpuHandle(id);
    }

    void ImGuiSrvFree(
        ImGui_ImplDX12_InitInfo*,
        D3D12_CPU_DESCRIPTOR_HANDLE cpu,
        D3D12_GPU_DESCRIPTOR_HANDLE /*gpu*/
    ) {
        assert(g_pImGuiSrvRange);
        g_pImGuiSrvRange->Free(cpu);
    }
}

// Texture array previews: the backend draws the image quad with this pipeline instead of its
// own. The root signature keeps the backend's layout, [0] the projection and [1] the texture
// table, so the backend binds the image's view into [1] itself; [2] is the slice
namespace {
    struct TextureArrayPreviewPipeline {
        Microsoft::WRL::ComPtr<ID3D12RootSignature> pRootSignature{};
        Microsoft::WRL::ComPtr<ID3D12PipelineState> pPipelineState{};
    };
    TextureArrayPreviewPipeline g_textureArrayPreview{};

    void CreateTextureArrayPreviewPipeline(const std::shared_ptr<DeviceContext>& pDeviceContext, DXGI_FORMAT rtvFormat) {
        const Microsoft::WRL::ComPtr<D3D12Device> pDevice{ pDeviceContext->GetDevice()->GetD3D12Device() };

        const CD3DX12_DESCRIPTOR_RANGE srvRange{ D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0 };

        CD3DX12_ROOT_PARAMETER rootParameters[3]{};
        rootParameters[0].InitAsConstants(16, 0, 0, D3D12_SHADER_VISIBILITY_VERTEX);
        rootParameters[1].InitAsDescriptorTable(1, &srvRange, D3D12_SHADER_VISIBILITY_PIXEL);
        rootParameters[2].InitAsConstants(1, 1, 0, D3D12_SHADER_VISIBILITY_PIXEL);

        const CD3DX12_STATIC_SAMPLER_DESC sampler{ 0, D3D12_FILTER_MIN_MAG_MIP_POINT };

        const CD3DX12_ROOT_SIGNATURE_DESC rootSignatureDesc{
            _countof(rootParameters), rootParameters,
            1, &sampler,
            D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT
        };
        Microsoft::WRL::ComPtr<ID3DBlob> pRootSignatureBlob{};
        ThrowIfFailed(D3D12SerializeRootSignature(&rootSignatureDesc, D3D_ROOT_SIGNATURE_VERSION_1, &pRootSignatureBlob, nullptr));
        ThrowIfFailed(pDevice->CreateRootSignature(
            0,
            pRootSignatureBlob->GetBufferPointer(),
            pRootSignatureBlob->GetBufferSize(),
            IID_PPV_ARGS(&g_textureArrayPreview.pRootSignature)
        ));

        const Microsoft::WRL::ComPtr<D3DBlob> pVertexShader{
            pDeviceContext->GetShaderAtlas()->Assign(L"TextureArrayPreviewVS.cso")->pShaderBlob
        };
        const Microsoft::WRL::ComPtr<D3DBlob> pPixelShader{
            pDeviceContext->GetShaderAtlas()->Assign(L"TextureArrayPreviewPS.cso")->pShaderBlob
        };

        // The backend's vertex layout. Opaque: no blending
        const D3D12_INPUT_ELEMENT_DESC inputLayout[]{
            { "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(ImDrawVert, pos), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
            { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(ImDrawVert, uv), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
            { "COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, offsetof(ImDrawVert, col), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        };

        D3D12_GRAPHICS_PIPELINE_STATE_DESC psoDesc{
            .pRootSignature{ g_textureArrayPreview.pRootSignature.Get() },
            .VS{ pVertexShader->GetBufferPointer(), pVertexShader->GetBufferSize() },
            .PS{ pPixelShader->GetBufferPointer(), pPixelShader->GetBufferSize() },
            .BlendState{ CD3DX12_BLEND_DESC(D3D12_DEFAULT) },
            .SampleMask{ UINT_MAX },
            .RasterizerState{ CD3DX12_RASTERIZER_DESC(D3D12_DEFAULT) },
            .DepthStencilState{},
            .InputLayout{ inputLayout, _countof(inputLayout) },
            .PrimitiveTopologyType{ D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE },
            .NumRenderTargets{ 1 },
            .SampleDesc{ 1, 0 }
        };
        psoDesc.RTVFormats[0] = rtvFormat;
        psoDesc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;

        ThrowIfFailed(pDevice->CreateGraphicsPipelineState(&psoDesc, IID_PPV_ARGS(&g_textureArrayPreview.pPipelineState)));
    }

    void SetTextureArrayPreviewState(const ImDrawList*, const ImDrawCmd* pCmd) {
        const auto* pState{ static_cast<const ImGui_ImplDX12_RenderState*>(ImGui::GetPlatformIO().Renderer_RenderState) };
        ID3D12GraphicsCommandList* pCommandList{ pState->CommandList };

        pCommandList->SetPipelineState(g_textureArrayPreview.pPipelineState.Get());
        pCommandList->SetGraphicsRootSignature(g_textureArrayPreview.pRootSignature.Get());

        // The root signature change dropped the backend's projection: the same one again
        const ImDrawData* pDrawData{ ImGui::GetDrawData() };
        const float l{ pDrawData->DisplayPos.x };
        const float r{ pDrawData->DisplayPos.x + pDrawData->DisplaySize.x };
        const float t{ pDrawData->DisplayPos.y };
        const float b{ pDrawData->DisplayPos.y + pDrawData->DisplaySize.y };
        const float projection[4][4]{
            { 2.f / (r - l),     0.f,               0.f, 0.f },
            { 0.f,               2.f / (t - b),     0.f, 0.f },
            { 0.f,               0.f,               .5f, 0.f },
            { (r + l) / (l - r), (t + b) / (b - t), .5f, 1.f },
        };
        pCommandList->SetGraphicsRoot32BitConstants(0, 16, projection, 0);
        pCommandList->SetGraphicsRoot32BitConstants(2, 1, pCmd->UserCallbackData, 0);
    }
}

void ImGuiTextureArrayImage(D3D12_GPU_DESCRIPTOR_HANDLE srv, UINT slice, const ImVec2& size) {
    ImDrawList* pDrawList{ ImGui::GetWindowDrawList() };
    pDrawList->AddCallback(SetTextureArrayPreviewState, &slice, sizeof(slice));	// the data is copied
    ImGui::Image(static_cast<ImTextureID>(srv.ptr), size);
    pDrawList->AddCallback(ImGui::GetPlatformIO().DrawCallback_ResetRenderState, nullptr);
}

UIContext::UIContext(
    HWND hWnd,
    std::shared_ptr<DeviceContext> pDeviceContext,
    DXGI_FORMAT rtvFormat,
    uint32_t numFramesInFlight,
    size_t srvPoolSize
) {
    pDeviceContext = pDeviceContext;

    m_pSrvRange = pDeviceContext->AllocateDescRange<PoolIndexRange>(
        L"ImGui", DescRangeType::Srv, srvPoolSize
    );
    g_pImGuiSrvRange = m_pSrvRange.get();

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();

    ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    ImGui::StyleColorsDark();

    ImGui_ImplWin32_Init(hWnd);

    ImGui_ImplDX12_InitInfo init{};
    init.Device = pDeviceContext->GetDevice()->GetD3D12Device().Get();
    init.CommandQueue = pDeviceContext->GetCommandQueue()->GetD3D12CommandQueue().Get();
    init.NumFramesInFlight = static_cast<int>(numFramesInFlight);
    init.RTVFormat = rtvFormat;
    init.DSVFormat = DXGI_FORMAT_UNKNOWN;
    init.SrvDescriptorHeap = pDeviceContext
        ->GetDescriptorHeap(DescRangeType::Srv)
        ->GetD3D12DescriptorHeap().Get();
    init.SrvDescriptorAllocFn = &ImGuiSrvAlloc;
    init.SrvDescriptorFreeFn = &ImGuiSrvFree;
    ImGui_ImplDX12_Init(&init);

    CreateTextureArrayPreviewPipeline(pDeviceContext, rtvFormat);
}

UIContext::~UIContext() {
    std::scoped_lock<std::recursive_mutex> lock(g_imGuiMutex);

    g_textureArrayPreview = {};
    ImGui_ImplDX12_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();

    m_panels.clear();
    g_pImGuiSrvRange = nullptr;
    m_pSrvRange.reset();
}

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

LRESULT UIContext::WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    std::scoped_lock<std::recursive_mutex> lock(g_imGuiMutex);
    if (!ImGui::GetCurrentContext())
        return 0;
    return ImGui_ImplWin32_WndProcHandler(hWnd, msg, wParam, lParam);
}

bool UIContext::WantCaptureMouse() {
    std::scoped_lock<std::recursive_mutex> lock(g_imGuiMutex);
    return ImGui::GetCurrentContext() && ImGui::GetIO().WantCaptureMouse;
}
bool UIContext::WantCaptureKeyboard() {
    std::scoped_lock<std::recursive_mutex> lock(g_imGuiMutex);
    return ImGui::GetCurrentContext() && ImGui::GetIO().WantCaptureKeyboard;
}

void UIContext::RegisterPanel(PanelFn fn) {
    m_panels.emplace_back(std::move(fn));
}

void UIContext::Render(
    std::shared_ptr<CommandList> pCommandList,
    std::shared_ptr<DeviceContext> pDeviceContext
) {
    if (!m_isVisible)
        return;

    std::scoped_lock<std::recursive_mutex> lock(g_imGuiMutex);

    ImGui_ImplDX12_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();

    for (auto& fn : m_panels) {
        fn();
    }

    ImGui::Render();

    pCommandList->PixBeginEvent(L"ImGui");
    auto pD3D12CommandList{ pCommandList->GetD3D12CommandList() };

    const Microsoft::WRL::ComPtr<D3D12DescriptorHeap> pSrvHeap{
        pDeviceContext->GetDescriptorHeap(DescRangeType::Srv)->GetD3D12DescriptorHeap()
    };
    pD3D12CommandList->SetDescriptorHeaps(1, pSrvHeap.GetAddressOf());

    ImGui_ImplDX12_RenderDrawData(ImGui::GetDrawData(), pD3D12CommandList.Get());

    pCommandList->PixEndEvent();
}
