#ifndef CULLING_PARAMS_H
#define CULLING_PARAMS_H

#ifdef __cplusplus
#include "EnumHelpers.h"
#endif

#include "HlslTypesDef.h"

#define CULLING_GROUP_SIZE 128

enum class CullingFlags : uint {
    None       = 0,
    Frustum    = 1 << 0,
    Occlusion  = 1 << 1,
    // Tests everything, draws what the first pass has not
    // and update the visibility for the next frame
    SecondPass = 1 << 2
};

enum class BoundingVolumeType : uint {
    AABB,
    Sphere,

    Count
};

// Filled by both passes, one block per render subsystem.
// The second pass tests every object, so its numbers describe the whole frame
struct CullingStats {
    // Indexed by pass
    uint drawn[2];
    uint frustumCulled[2];

    uint occlusionCulledSecondPass;
    uint visible;

    uint _padding0;
    uint _padding1;
};

struct CullingParams {
    uint objectCount;
    CullingFlags flags;
    BoundingVolumeType boundingVolume;
    uint hzbSize;
};

#include "HlslTypesUndef.h"

#ifdef __cplusplus
ENABLE_ENUM_FLAGS(CullingFlags);
#endif

#endif  // CULLING_PARAMS_H
