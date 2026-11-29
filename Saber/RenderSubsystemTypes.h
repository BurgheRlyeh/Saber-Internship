#pragma once

#include "Headers.h"

#include "EnumHelpers.h"

enum class RenderSubsystemType : size_t {
    Default     = 0 << 0,
    Dynamic     = 1 << 0,
    AlphaKill   = 1 << 1,
    Count       = 1 << 2,

    Invalid     = static_cast<size_t>(-1)
};
ENABLE_ENUM_FLAGS(RenderSubsystemType);

// Index of an object in its subsystem's buffers
using RenderObjectIdType = size_t;
inline constexpr RenderObjectIdType InvalidRenderObjectId{ static_cast<RenderObjectIdType>(-1) };

// Addresses an object in the scene: its subsystem and its id there
struct RenderObjectHandle {
    EnumFlags<RenderSubsystemType> type{ RenderSubsystemType::Invalid };
    RenderObjectIdType id{ InvalidRenderObjectId };

    bool IsValid() const {
        return ToId(type) != ToId(RenderSubsystemType::Invalid) && id != InvalidRenderObjectId;
    }
};
