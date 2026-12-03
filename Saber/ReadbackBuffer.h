#pragma once

#include "Headers.h"

#include <mutex>
#include <type_traits>

#include "CommandList.h"
#include "FencedQueue.h"
#include "GPUResource.h"

class Device;

// Readback of a value of a fixed type
template <typename T>
	requires std::is_trivially_copyable_v<T>
class ReadbackBuffer : public FrameFencedQueue<size_t> {

	// Readback buffer with a T per slot
	std::shared_ptr<GPUResource> m_pResource{};

	size_t m_slotCount{};
	size_t m_currSlot{};

	T m_latest{};
	mutable std::mutex m_latestMutex{};

public:
	// slotCount has to be at least the number of frames in flight
	ReadbackBuffer(
		const std::wstring& name,
		std::shared_ptr<Device> pDevice,
		size_t slotCount
	) {
		assert(slotCount > 0);
		m_slotCount = slotCount;

		m_pResource = std::make_shared<GPUResource>(
			name,
			pDevice,
			GPUResource::AllocationDesc{ D3D12_HEAP_TYPE_READBACK },
			GPUResource::ResourceDesc{
				CD3DX12_RESOURCE_DESC::Buffer(slotCount * sizeof(T)),
				// "Conversely, committed resources created in READBACK heaps
				// must start in and cannot change from the COPY_DEST state"
				D3D12_RESOURCE_STATE_COPY_DEST
			}
		);
	}

	// Records a copy of a T from the GPU
	void Copy(
		std::shared_ptr<CommandList> pCommandList,
		const std::shared_ptr<GPUResource>& pSource,
		uint64_t sourceOffset = 0
	) {
		pSource->ResourceTransition(pCommandList, D3D12_RESOURCE_STATE_COPY_SOURCE);
		pCommandList->GetD3D12CommandList()->CopyBufferRegion(
			m_pResource->GetD3D12Resource().Get(),
			m_currSlot * sizeof(T),
			pSource->GetD3D12Resource().Get(),
			sourceOffset,
			sizeof(T)
		);
	}

	T GetLatest() const {
		std::scoped_lock<std::mutex> lock(m_latestMutex);
		return m_latest;
	}

protected:
	// Hands out the slot of the frame being recorded and moves on to the next one
	size_t ProduceForPush() override {
		size_t slot{ m_currSlot };
		m_currSlot = (m_currSlot + 1) % m_slotCount;
		return slot;
	}

	// Copies the value of a slot whose frame has passed its fence into m_latest
	void BeforePop(const size_t& slot) override {
		T* pData{};
		ThrowIfFailed(m_pResource->GetD3D12Resource()->Map(
			0,
			&CD3DX12_RANGE(slot * sizeof(T), (slot + 1) * sizeof(T)),
			reinterpret_cast<void**>(&pData)
		));

		{
			std::scoped_lock<std::mutex> lock(m_latestMutex);
			m_latest = pData[slot];	// resource mapped without offset
		}

		const D3D12_RANGE writtenRange{};	// nothing written by the CPU
		m_pResource->GetD3D12Resource()->Unmap(0, &writtenRange);
	}
};
