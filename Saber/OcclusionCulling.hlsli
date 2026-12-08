#ifndef OCCLUSION_CULLING_HLSLI
#define OCCLUSION_CULLING_HLSLI

#include "BoundingVolumes.h"
#include "CameraBuffer.h"
#include "CullingParams.h"
#include "IndirectCommand.h"
#include "ModelBuffer.h"

#define OCCLUSION_CULLING_GATHER_STATS

ConstantBuffer<CameraBuffer> CameraCB : register(b0);
ConstantBuffer<CullingParams> CullingCB : register(b1);

StructuredBuffer<ModelBuffer> ModelBuffers : register(t0);

// Unculled indirect draw commands
StructuredBuffer<CommandType> SourceCommands : register(t1);

// Hierarchical depth built from the first pass
Texture2D<float> HiZBuffer : register(t2);

// Selected indirect draw commands packed from index 0
RWStructuredBuffer<CommandType> CulledCommands : register(u0);

// Number of commands written to CulledCommands by this pass
RWStructuredBuffer<uint> CulledCommandsCount : register(u1);

// Per-object visibility from the previous frame, overwritten in the second pass
RWStructuredBuffer<uint> Visibility : register(u2);

#if defined(OCCLUSION_CULLING_GATHER_STATS)
RWStructuredBuffer<CullingStats> Stats : register(u3);
#endif

struct ComputeShaderInput {
    uint3 GroupID : SV_GroupID;
    uint3 GroupThreadID : SV_GroupThreadID;
    uint3 DispatchThreadID : SV_DispatchThreadID;
    uint GroupIndex : SV_GroupIndex;
};

// Footprint of a bounding volume on screen and its closest depth (max value in reverse Z)
struct ScreenBounds {
    float2 uvMin;
    float2 uvMax;
    float nearestDepth;
};

float ViewDepthToNdc(float viewZ, matrix projMatrix) {
    return (projMatrix[2][2] * viewZ + projMatrix[2][3]) / -viewZ;
}

float2 NdcToUv(float2 ndc) {
    ndc.y *= -1.0f;
    return 0.5f * ndc + 0.5f;
}

bool IsAabbInFrustum(AABB aabb, float4 planes[6]) {
    for (uint i = 0; i < 6; ++i) {
        float4 plane = planes[i];

        // Choose the corner with the largest signed distance to the plane
        float3 corner = float3(
            plane.x < 0.f ? aabb.bbMin.x : aabb.bbMax.x,
            plane.y < 0.f ? aabb.bbMin.y : aabb.bbMax.y,
            plane.z < 0.f ? aabb.bbMin.z : aabb.bbMax.z
        );
        if (dot(float4(corner, 1.f), plane) < 0.f) {
            return false;
        }
    }

    return true;
}

bool IsSphereInFrustum(BoundingSphere sphere, float4 planes[6]) {
    for (uint i = 0; i < 6; ++i) {
        float4 plane = planes[i];
        if (dot(float4(sphere.centerRadius.xyz, 1.f), plane) + sphere.centerRadius.w < 0.f) {
            return false;
        }
    }

    return true;
}

AABB GetWorldAabb(ModelBuffer model, out float3 corners[8]) {
    corners[0] = mul(model.modelMatrix, float4(model.aabb.bbMin.xyz, 1.f)).xyz;

    float3 bbMin = corners[0];
    float3 bbMax = corners[0];

    for (uint i = 1; i < 8; ++i) {
        float3 corner = float3(
            (i & 1) ? model.aabb.bbMax.x : model.aabb.bbMin.x,
            (i & 2) ? model.aabb.bbMax.y : model.aabb.bbMin.y,
            (i & 4) ? model.aabb.bbMax.z : model.aabb.bbMin.z
        );
        corners[i] = mul(model.modelMatrix, float4(corner, 1.f)).xyz;

        bbMin = min(bbMin, corners[i]);
        bbMax = max(bbMax, corners[i]);
    }

    AABB result;
    result.bbMin = float4(bbMin, 0.f);
    result.bbMax = float4(bbMax, 0.f);
    return result;
}

BoundingSphere GetWorldSphere(ModelBuffer model) {
    float3 center = mul(model.modelMatrix, float4(model.boundingSphere.centerRadius.xyz, 1.f)).xyz;

    float3 scale = float3(
        length(mul(model.modelMatrix, float4(1.f, 0.f, 0.f, 0.f)).xyz),
        length(mul(model.modelMatrix, float4(0.f, 1.f, 0.f, 0.f)).xyz),
        length(mul(model.modelMatrix, float4(0.f, 0.f, 1.f, 0.f)).xyz)
    );
    float radius = model.boundingSphere.centerRadius.w * max(scale.x, max(scale.y, scale.z));

    BoundingSphere result;
    result.centerRadius = float4(center, radius);
    return result;
}

bool TryGetAabbScreenBounds(float3 corners[8], matrix viewProjMatrix, out ScreenBounds bounds) {
    bounds.uvMin = float2(1.f, 1.f);
    bounds.uvMax = float2(0.f, 0.f);
    bounds.nearestDepth = 0.f;

    for (uint i = 0; i < 8; ++i) {
        float4 clip = mul(viewProjMatrix, float4(corners[i], 1.f));
        if (clip.w <= 0.f) {
            // Corner is behind the camera, cannot compute screen bounds
            return false;
        }

        float2 uv = NdcToUv(clip.xy / clip.w);
        bounds.uvMin = min(bounds.uvMin, uv);
        bounds.uvMax = max(bounds.uvMax, uv);

        bounds.nearestDepth = max(bounds.nearestDepth, clip.z / clip.w);
    }

    return true;
}

// Projects a world space sphere to its 2D screen bounds
// Based on "2D Polyhedral Bounds of a Clipped, Perspective-Projected 3D Sphere"
// by Michael Mara and Morgan McGuire: https://jcgt.org/published/0002/02/05/
bool TryGetSphereScreenBounds(
    BoundingSphere sphere,
    matrix viewMatrix,
    matrix projMatrix,
    float nearPlane,
    out ScreenBounds bounds
) {
    bounds.uvMin = float2(0.f, 0.f);
    bounds.uvMax = float2(1.f, 1.f);
    bounds.nearestDepth = 0.f;

    float radius = sphere.centerRadius.w;
    float3 viewCenter = mul(viewMatrix, float4(sphere.centerRadius.xyz, 1.f)).xyz;
    if (-viewCenter.z < radius + nearPlane) {
        return false;
    }

    float p00 = projMatrix[0][0];
    float p11 = projMatrix[1][1];

    float2 centerXZ = -viewCenter.xz;
    float2 tangentX = float2(sqrt(dot(centerXZ, centerXZ) - radius * radius), radius);
    float2 minX = float2(
        tangentX.x * centerXZ.x - tangentX.y * centerXZ.y,
        tangentX.y * centerXZ.x + tangentX.x * centerXZ.y
    );
    float2 maxX = float2(
        tangentX.x * centerXZ.x + tangentX.y * centerXZ.y,
        -tangentX.y * centerXZ.x + tangentX.x * centerXZ.y
    );

    float2 centerYZ = -viewCenter.yz;
    float2 tangentY = float2(sqrt(dot(centerYZ, centerYZ) - radius * radius), radius);
    float2 minY = float2(
        tangentY.x * centerYZ.x - tangentY.y * centerYZ.y,
        tangentY.y * centerYZ.x + tangentY.x * centerYZ.y
    );
    float2 maxY = float2(
        tangentY.x * centerYZ.x + tangentY.y * centerYZ.y,
        -tangentY.y * centerYZ.x + tangentY.x * centerYZ.y
    );

    float2 ndcX = float2(-minX.x / minX.y, -maxX.x / maxX.y) * p00;
    float2 ndcY = float2(-minY.x / minY.y, -maxY.x / maxY.y) * p11;

    float2 uv0 = NdcToUv(float2(ndcX.x, ndcY.x));
    float2 uv1 = NdcToUv(float2(ndcX.y, ndcY.y));

    bounds.uvMin = min(uv0, uv1);
    bounds.uvMax = max(uv0, uv1);
    bounds.nearestDepth = ViewDepthToNdc(viewCenter.z + radius, projMatrix);

    return true;
}

// TODO: investigate a min reduction sampler
bool IsOccluded(ScreenBounds bounds, Texture2D<float> hizBuffer, uint hzbSize) {
    float2 uvMin = saturate(bounds.uvMin);
    float2 uvMax = saturate(bounds.uvMax);

    float2 sizeInTexels = (uvMax - uvMin) * hzbSize;
    float maxInTexels = max(sizeInTexels.x, sizeInTexels.y);

    int mip = (int)floor(log2(max(maxInTexels, 1.f)));
    mip = clamp(mip, 0, (int)log2(hzbSize));

    int mipSize = max(1, (int)hzbSize >> mip);
    int2 texelMin = clamp((int2)(uvMin * mipSize), 0, mipSize - 1);
    int2 texelMax = clamp((int2)(uvMax * mipSize), 0, mipSize - 1);

    float occluderDepth = min(
        min(hizBuffer.Load(int3(texelMin.x, texelMin.y, mip)),
            hizBuffer.Load(int3(texelMax.x, texelMin.y, mip))),
        min(hizBuffer.Load(int3(texelMin.x, texelMax.y, mip)),
            hizBuffer.Load(int3(texelMax.x, texelMax.y, mip)))
    );

    return occluderDepth >= bounds.nearestDepth;
}

// Culls one object for the current pass and appends passed commands to CulledCommands.
void CullObjects(ComputeShaderInput IN) {
    uint index = IN.DispatchThreadID.x;
    if (index >= CullingCB.objectCount) {
        return;
    }

    bool isFirstPass = ((uint)CullingCB.flags & (uint)CullingFlags::SecondPass) == 0;
    bool wasVisible = Visibility[index] != 0;

    // The first pass redraws whatever the previous frame ended up with
    bool visible = !isFirstPass || wasVisible;

    ModelBuffer model = ModelBuffers[SourceCommands[index].rootConstant.x];

    bool useAabb = CullingCB.boundingVolume == BoundingVolumeType::AABB;

    float3 corners[8];
    AABB worldAabb = (AABB)0;
    BoundingSphere worldSphere = (BoundingSphere)0;

    if (useAabb) {
        worldAabb = GetWorldAabb(model, corners);
    }
    else {
        worldSphere = GetWorldSphere(model);
    }

    bool useFrustum = ((uint)CullingCB.flags & (uint)CullingFlags::Frustum) != 0;
    if (visible && useFrustum) {
        visible = useAabb
            ? IsAabbInFrustum(worldAabb, CameraCB.viewFrustumPlanes)
            : IsSphereInFrustum(worldSphere, CameraCB.viewFrustumPlanes);

#if defined(OCCLUSION_CULLING_GATHER_STATS)
        if (!visible) {
            InterlockedAdd(Stats[0].frustumCulled[isFirstPass ? 0 : 1], 1);
        }
#endif
    }

    // Only the second pass has a pyramid to test against, the first one fills it
    bool useOcclusion = ((uint)CullingCB.flags & (uint)CullingFlags::Occlusion) != 0;
    if (visible && !isFirstPass && useOcclusion) {
        ScreenBounds bounds;
        bool hasBounds = useAabb
            ? TryGetAabbScreenBounds(corners, CameraCB.viewProjMatrix, bounds)
            : TryGetSphereScreenBounds(
                worldSphere,
                CameraCB.viewMatrix,
                CameraCB.projMatrix,
                CameraCB.nearFar.x,
                bounds
            );

        if (hasBounds && IsOccluded(bounds, HiZBuffer, CullingCB.hzbSize)) {
            visible = false;
#if defined(OCCLUSION_CULLING_GATHER_STATS)
            InterlockedAdd(Stats[0].occlusionCulledSecondPass, 1);
#endif
        }
    }

    // The second pass only adds what the first one has not drawn yet
    bool draw = isFirstPass ? visible : visible && !wasVisible;
    if (draw) {
        uint commandId;
        InterlockedAdd(CulledCommandsCount[0], 1, commandId);
        CulledCommands[commandId] = SourceCommands[index];
        
#if defined(OCCLUSION_CULLING_GATHER_STATS)
        InterlockedAdd(Stats[0].drawn[isFirstPass ? 0 : 1], 1);
#endif
    }

    if (!isFirstPass) {
        Visibility[index] = visible ? 1 : 0;
        
#if defined(OCCLUSION_CULLING_GATHER_STATS)
        if (visible) {
            InterlockedAdd(Stats[0].visible, 1);
        }
#endif
    }
}

#endif  // OCCLUSION_CULLING_HLSLI
