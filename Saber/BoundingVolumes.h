#ifndef BOUNDING_VOLUMES_H
#define BOUNDING_VOLUMES_H

#ifdef __cplusplus
#include <limits>
#endif  // __cplusplus

#include "HlslTypesDef.h"

struct AABB {
    float4 bbMin;
    float4 bbMax;

#ifdef __cplusplus
    AABB()
        : bbMin{
            std::numeric_limits<float>::max(),
            std::numeric_limits<float>::max(),
            std::numeric_limits<float>::max(),
            0.f
        }
        , bbMax{
            std::numeric_limits<float>::lowest(),
            std::numeric_limits<float>::lowest(),
            std::numeric_limits<float>::lowest(),
            0.f
        }
    {}
    AABB(const float4& bbMin, const float4& bbMax)
        : bbMin{ bbMin }
        , bbMax{ bbMax }
    {}
#endif  // __cplusplus
};

struct BoundingSphere {
    float4 centerRadius;  // xyz - center, w - radius

#ifdef __cplusplus
    BoundingSphere()
        : centerRadius{ 0.f, 0.f, 0.f, 0.f }
    {}
    BoundingSphere(const float4& centerRadius)
        : centerRadius{ centerRadius }
    {}
#endif  // __cplusplus
};

#include "HlslTypesUndef.h"

#endif  // BOUNDING_VOLUMES_H
