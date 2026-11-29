#include "LightShadow.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <string>

#include "imgui.h"

#include "CommandList.h"
#include "DepthBuffer.h"
#include "DeviceContext.h"
#include "LightSource.h"
#include "TextureResource.h"
#include "UIContext.h"

UINT ShadowMapRegion::GetSize() const {
	assert(pMap);
	return size ? size : static_cast<UINT>(pMap->GetDesc().Width);
}

ShadowMapArray::ShadowMapArray(
	const std::wstring& name,
	std::shared_ptr<DeviceContext> pDeviceContext,
	UINT resolution,
	UINT16 sliceCount
) : m_pMap(std::make_shared<DepthBuffer>(
		name,
		pDeviceContext,
		resolution,
		resolution,
		DXGI_FORMAT_D32_FLOAT,
		D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL,
		sliceCount,
		true	// the lighting pass reads it as an array whatever the slice count
	)),
	m_pSlices(std::make_shared<GrowingRangeAllocator>(sliceCount))
{}

void ShadowMapArray::Update(
	std::shared_ptr<DeviceContext> pDeviceContext,
	std::shared_ptr<CommandList> pCommandList
) {
	const size_t sliceCount{ m_pSlices->GetCapacity() };
	if (sliceCount == m_pMap->GetArraySize()) {
		return;
	}
	assert(sliceCount <= D3D12_REQ_TEXTURE2D_ARRAY_AXIS_DIMENSION);

	// Frames in flight may still render into the old texture or sample it
	pCommandList->KeepAlive(m_pMap->GetTexture());
	const D3D12_RESOURCE_DESC desc{ m_pMap->GetDesc() };
	m_pMap->Resize(pDeviceContext->GetDevice(), desc.Width, desc.Height, static_cast<UINT16>(sliceCount));
}

LightShadow::LightShadow(UINT16 viewCount)
	: m_viewCount(viewCount)
{
	assert(viewCount > 0);
}

void LightShadow::AcquireMap(const std::shared_ptr<ShadowMapArray>& pArray) {
	if (m_map.pMap == pArray->GetMap()) {
		return;
	}

	m_pSlices.reset();
	m_pSlices = pArray->AllocateSlices(m_viewCount);
	m_map = ShadowMapRegion{
		.pMap{ pArray->GetMap() },
		.firstSlice{ static_cast<UINT>(m_pSlices->GetFirst()) }
	};
}

void LightShadow::AcquireViewIds(const std::shared_ptr<GrowingRangeAllocator>& pAllocator) {
	if (!m_pViewIds) {
		m_pViewIds = pAllocator->Allocate(m_viewCount);
	}
}

D3D12_VIEWPORT LightShadow::GetViewport() const {
	const UINT regionSize{ m_map.GetSize() };
	return {
		static_cast<float>(m_map.x), static_cast<float>(m_map.y),
		static_cast<float>(regionSize), static_cast<float>(regionSize),
		0.f, 1.f
	};
}

D3D12_RECT LightShadow::GetScissorRect() const {
	const UINT regionSize{ m_map.GetSize() };
	return {
		static_cast<LONG>(m_map.x), static_cast<LONG>(m_map.y),
		static_cast<LONG>(m_map.x + regionSize), static_cast<LONG>(m_map.y + regionSize)
	};
}

void LightShadow::ComputeView(
	const LightSource& light,
	size_t viewId,
	CameraBuffer& camera,
	ShadowViewDesc& desc
) const {
	assert(m_map.IsValid() && viewId < m_viewCount);

	const float mapTexel{ 1.f / m_map.pMap->GetDesc().Width };
	const UINT regionSize{ m_map.GetSize() };

	const StaticCamera shadowCamera{ light.GetShadowCamera(*this, viewId) };
	const Camera::Settings& cameraSettings{ shadowCamera.GetSettings() };

	// World size of one texel: anywhere in an orthographic view, at distance 1 in a
	// perspective one. The shader multiplies by the distance to the light
	const float worldTexel{
		cameraSettings.projectionType == ProjectionType::Orthographic
			? cameraSettings.orthographicViewWidth / regionSize
			: 2.f * std::tanf(DirectX::XMConvertToRadians(cameraSettings.fov) * .5f) / regionSize
	};

	camera.Update(shadowCamera);
	desc = ShadowViewDesc{
		.regionScaleOffset{
			regionSize * mapTexel, regionSize * mapTexel,
			m_map.x * mapTexel, m_map.y * mapTexel
		},
		.params{
			mapTexel,
			m_settings.depthBias * worldTexel,
			m_settings.normalOffset * worldTexel,
			static_cast<float>(m_settings.pcfRadius)
		},
		// The array's view moves in the heap when it grows: the desc changes and is rewritten
		.map{ m_map.pMap->GetSrvHeapIndex(), GetSlice(viewId), 0, 0 }
	};
}

bool DrawSettings(LightShadow& shadow) {
	bool isChanged{};
	LightShadow::Settings& settings{ shadow.GetSettings() };

	// Powers of two: each resolution in use has an array of its own
	int resolutionLog2{ static_cast<int>(std::bit_width(settings.resolution)) - 1 };
	if (ImGui::SliderInt("Resolution", &resolutionLog2, 7, 12, std::to_string(1 << resolutionLog2).c_str())) {
		settings.resolution = 1u << resolutionLog2;
		isChanged = true;
	}

	isChanged |= ImGui::SliderFloat("Near plane", &settings.nearPlane, .01f, 10.f, "%.2f");

	if (auto* pDirectional{ dynamic_cast<DirectionalShadow*>(&shadow) }) {
		DirectionalShadow::Box& box{ pDirectional->GetBox() };
		isChanged |= ImGui::DragFloat3("Box poi", &box.poi.x, 0.1f, -100.f, 100.f);
		isChanged |= ImGui::SliderFloat("Box distance", &box.distance, 1.f, 200.f);
		isChanged |= ImGui::SliderFloat("Box extent", &box.extent, 1.f, 200.f);
		isChanged |= ImGui::SliderFloat("Box depth", &box.depth, 1.f, 400.f);
	}

	isChanged |= ImGui::SliderFloat("Depth bias, texels", &settings.depthBias, 0.f, 8.f, "%.2f");
	isChanged |= ImGui::SliderFloat("Normal offset, texels", &settings.normalOffset, 0.f, 4.f, "%.2f");

	// Each step costs (2r + 1)^2 comparisons, and the sampler filters 2x2 per tap
	isChanged |= ImGui::SliderInt("PCF radius", &settings.pcfRadius, 0, 4);

	const ShadowMapRegion& region{ shadow.GetMap() };
	if (!region.IsValid()) {
		ImGui::TextUnformatted("No map yet");
		return isChanged;
	}

	const D3D12_RESOURCE_DESC mapDesc{ region.pMap->GetDesc() };
	ImGui::Text(
		"Slices %u-%u of %u, %llu x %u",
		region.firstSlice, region.firstSlice + shadow.GetViewCount() - 1,
		mapDesc.DepthOrArraySize, mapDesc.Width, mapDesc.Height
	);

	// Which view to preview: ImGui keeps it per window and light, the shadow needn't
	ImGuiStorage* pStorage{ ImGui::GetStateStorage() };
	const ImGuiID previewViewId{ ImGui::GetID("##PreviewViewState") };
	int previewView{ std::min(pStorage->GetInt(previewViewId), shadow.GetViewCount() - 1) };
	if (shadow.GetViewCount() > 1) {
		ImGui::SliderInt("Preview view", &previewView, 0, shadow.GetViewCount() - 1);
	}
	pStorage->SetInt(previewViewId, previewView);

	constexpr float PreviewSize{ 256.f };
	ImGuiTextureArrayImage(
		region.pMap->GetSrvGpuDescHandle(),
		shadow.GetSlice(static_cast<size_t>(previewView)),
		ImVec2{ PreviewSize, PreviewSize }
	);

	return isChanged;
}
