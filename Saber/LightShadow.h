#pragma once

#include "Headers.h"

#include <DirectXMath.h>

#include "CameraBuffer.h"
#include "IndexRange.h"
#include "LightBuffer.h"

class CommandList;
class DepthBuffer;
class DeviceContext;
class LightSource;

// The part of a depth buffer a light renders its shadow into
struct ShadowMapRegion {
	std::shared_ptr<DepthBuffer> pMap{};
	UINT firstSlice{};

	UINT x{};
	UINT y{};
	UINT size{};

	bool IsValid() const { return pMap != nullptr; }
	UINT GetSize() const;
};

// Shadow maps of one resolution, a slice per view. Grows by whole slices as shadows need more
class ShadowMapArray {
	std::shared_ptr<DepthBuffer> m_pMap{};
	std::shared_ptr<GrowingRangeAllocator> m_pSlices{};

public:
	ShadowMapArray(
		const std::wstring& name,
		std::shared_ptr<DeviceContext> pDeviceContext,
		UINT resolution,
		UINT16 sliceCount
	);

	const std::shared_ptr<DepthBuffer>& GetMap() const { return m_pMap; }

	std::unique_ptr<IdRange> AllocateSlices(size_t count) { return m_pSlices->Allocate(count); }

	// Once per frame, after the slices are handed out: the texture follows their count
	void Update(
		std::shared_ptr<DeviceContext> pDeviceContext,
		std::shared_ptr<CommandList> pCommandList
	);
};

class LightShadow {
public:
	struct Settings {
		UINT resolution{ 1024 };
		float nearPlane{ .1f };

		// In texels of the map
		float depthBias{ 2.f };
		float normalOffset{ 1.5f };
		int pcfRadius{ 1 };
	};

	explicit LightShadow(UINT16 viewCount);
	virtual ~LightShadow() = default;

	Settings& GetSettings() { return m_settings; }
	const Settings& GetSettings() const { return m_settings; }

	UINT16 GetViewCount() const { return m_viewCount; }

	void AcquireMap(const std::shared_ptr<ShadowMapArray>& pArray);

	const ShadowMapRegion& GetMap() const { return m_map; }

	// Where its views live in the scene's view buffers
	void AcquireViewIds(const std::shared_ptr<GrowingRangeAllocator>& pAllocator);
	const IdRange* GetViewIds() const { return m_pViewIds.get(); }

	// Every view renders into the map's region, each into its own slice. Needs a map
	D3D12_VIEWPORT GetViewport() const;
	D3D12_RECT GetScissorRect() const;
	UINT GetSlice(size_t viewId) const { return m_map.firstSlice + static_cast<UINT>(viewId); }

	// The view as the light places it: its camera, and the rest for the lighting pass. Needs a map
	void ComputeView(
		const LightSource& light,
		size_t viewId,
		CameraBuffer& camera,
		ShadowViewDesc& desc
	) const;

private:
	UINT16 m_viewCount{};
	Settings m_settings{};

	std::unique_ptr<IdRange> m_pSlices{};	// in the ShadowMapArray
	ShadowMapRegion m_map{};

	std::unique_ptr<IdRange> m_pViewIds{};	// in the scene's buffers
};

// The sun's shadow box: which part of the world its map covers
class DirectionalShadow : public LightShadow {
public:
	struct Box {
		DirectX::XMFLOAT3 poi{};
		float distance{ 50.f };		// from the poi back towards the light
		float extent{ 30.f };		// side of the square, world units
		float depth{ 100.f };		// far plane
	};

	DirectionalShadow() : LightShadow(1) {}

	Box& GetBox() { return m_box; }
	const Box& GetBox() const { return m_box; }

private:
	Box m_box{};
};

// UI: settings, the sun's box and a preview of the map
bool DrawSettings(LightShadow& shadow);
