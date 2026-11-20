#ifndef SHADOW_MAPPING_HLSLI
#define SHADOW_MAPPING_HLSLI

#include "LightBuffer.h"

// Places a point in the view. Returns false when it falls outside, which leaves the
// caller to treat it as lit: nothing was recorded there to occlude it
bool ProjectIntoShadowView(matrix viewProj, float3 worldPos, out float3 uvz) {
    uvz = float3(0.f, 0.f, 0.f);

    float4 clip = mul(viewProj, float4(worldPos, 1.f));
    if (clip.w <= 0.f) {
        return false;
    }

    float3 ndc = clip.xyz / clip.w;
    uvz = float3(ndc.xy * float2(.5f, -.5f) + .5f, ndc.z);
    
    return all(saturate(uvz.xy) == uvz.xy) && uvz.z > 0.f;
}

// Point lights render six faces in the order +X, -X, +Y, -Y, +Z, -Z
uint CubeFace(float3 fromLight) {
    float3 a = abs(fromLight);
    if (a.x >= a.y && a.x >= a.z) {
        return fromLight.x < 0.f ? 1 : 0;
    }
    if (a.y >= a.z) {
        return fromLight.y < 0.f ? 3 : 2;
    }
    return fromLight.z < 0.f ? 5 : 4;
}

float SampleShadowPCF(
    Texture2DArray<float> shadowMap,
    SamplerComparisonState shadowSampler,
    ShadowViewDesc view,
    float3 uvz
) {
    float2 regionScale = view.regionScaleOffset.xy;
    float2 regionOffset = view.regionScaleOffset.zw;
    float texelSize = view.params.x;
    int pcfRadius = (int)view.params.w;
    int mapSlice = view.map.y;

    float2 uv = regionOffset + uvz.xy * regionScale;
    float2 regionMin = regionOffset + 0.5f * texelSize;
    float2 regionMax = regionOffset + regionScale - 0.5f * texelSize;

    // The comparison sampler filters 2x2 per tap and neighbouring taps overlap,
    // so (2r + 1) taps per axis reach (2r + 2) texels: radius 1 covers 4x4
    float visibility = 0.f;
    for (int y = -pcfRadius; y <= pcfRadius; ++y) {
        for (int x = -pcfRadius; x <= pcfRadius; ++x) {
            float2 tapUv = clamp(uv + float2(x, y) * texelSize, regionMin, regionMax);
            visibility += shadowMap.SampleCmpLevelZero(
                shadowSampler,
                float3(tapUv, mapSlice),
                uvz.z
            );
        }
    }

    float tapCount = (2 * pcfRadius + 1) * (2 * pcfRadius + 1);
    return visibility / tapCount;
}

// The view a point falls into: the light's only one, or a cube face for a point light
uint SelectShadowView(LightDesc light, float3 worldPos) {
    uint viewId = light.shadow.x;
    if (light.shadow.y == 6) {
        viewId += CubeFace(worldPos - light.position.xyz);
    }
    return viewId;
}

// The surface point pushed off itself before the lookup
float3 ShadowLookupPosition(LightDesc light, ShadowViewDesc view, float3 worldPos, float3 geometryNormal) {
    float depthBias = view.params.y;
    float normalOffset = view.params.z;
    
    float3 toLight = light.position.xyz - worldPos * light.position.w;
    float lightDist = length(toLight);
    float3 lightDir = toLight / lightDist;

    // Across one texel the recorded depth changes by the texel size times the
    // tangent of the angle to the light, so both offsets scale with it.
    // Capped because the tangent runs away at the terminator
    float NdotL = saturate(dot(geometryNormal, lightDir));
    float sinAngle = sqrt(saturate(1.f - NdotL * NdotL));
    float slope = 1.f + min(sinAngle / max(NdotL, .05f), 4.f);

    float scale = slope * lightDist;
    return worldPos
        + scale * normalOffset * geometryNormal
        + scale * depthBias * lightDir;
}

#endif  // SHADOW_MAPPING_HLSLI
