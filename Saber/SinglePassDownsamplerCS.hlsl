cbuffer SpdCB : register(b0)
{
    uint mips;
    uint numWorkGroups;
    uint2 workGroupOffset;
    float2 invInputSize;
    float2 padding;
}

Texture2D<float> DepthBuffer : register(t0);

struct SpdGlobalAtomicBuffer
{
    uint counter[6];
};
RWStructuredBuffer<SpdGlobalAtomicBuffer> SpdGlobalAtomicCounterBuffer : register(u0);

globallycoherent RWTexture2D<float> TextureMip6 : register(u1);
RWTexture2D<float> TextureMips[] : register(u2);

SamplerState s_LinearClamp : register(s0);

groupshared uint spdCounter;
groupshared float4 spdIntermediate[16][16];

// Computes texel uv of mip 0 from the depth buffer, stores it and hands it to SPD.
// SPD loads every texel of mip 0 exactly once, each group its own 64x64 tile, so mip 0
// is written here in full, without a separate pass and a barrier before SPD
float4 SpdLoadSourceImage(int2 uv, uint slice)
{
    uint2 depthSize;
    DepthBuffer.GetDimensions(depthSize.x, depthSize.y);
    
    uint hzbSize, hzbHeight;
    TextureMips[0].GetDimensions(hzbSize, hzbHeight);

    // The depth texels the mip 0 texel overlaps
    uint2 first = uint2(uv) * depthSize / hzbSize;
    uint2 last = min(((uint2(uv) + 1) * depthSize - 1) / hzbSize, depthSize - 1);

    float depth = min(
        min(DepthBuffer.Load(int3(first.x, first.y, 0)), DepthBuffer.Load(int3(last.x, first.y, 0))),
        min(DepthBuffer.Load(int3(first.x, last.y, 0)), DepthBuffer.Load(int3(last.x, last.y, 0)))
    );
    TextureMips[0][uv] = depth;

    return float4(depth, 0.f, 0.f, 0.f);
}

// Loads from separately bound MIP level 6 resource with the [globallycoherent] tag
// for a given UV and slice. This function is only used by the last active thread group.
float4 SpdLoad(int2 uv, uint slice)
{
    return float4(TextureMip6.Load(int3(uv, slice)), 0, 0, 0);
}

// Stores the output to the MIP levels. SPD counts the mips it writes from 0, which is
// mip 1 of the pyramid. If mip value is 5, the output needs to be stored to the
// separately bound MIP level 6 resource with the [globallycoherent] tag.
void SpdStore(int2 uv, float4 value, uint mip, uint slice)
{
    if (mip == 5)
        TextureMip6[uv] = value.x;
    TextureMips[mip + 1][uv] = value.x;
}

// Increments the global atomic counter. We have one counter per slice.
// The atomic add returns the previous value, which needs to be stored
// to shared memory, since only thread 0 calls the atomic add. This way,
// the previous value is accessible by all threads in the thread group and can
// be used by each thread to determine whether they should terminate or continue.
void SpdIncreaseAtomicCounter(uint slice)
{
    InterlockedAdd(SpdGlobalAtomicCounterBuffer[0].counter[slice], 1, spdCounter);
}

// Reads the value of the global atomic counter that was stored in shared memory.
uint SpdGetAtomicCounter()
{
    return spdCounter;
}

// Resets the global atomic counter for the given slice back to 0.
void SpdResetAtomicCounter(uint slice)
{
    SpdGlobalAtomicCounterBuffer[0].counter[slice] = 0;
}

// The 2×2 -> 1 reduction kernel that is user specified.
// Common reduction functions are min, max or the average.
float4 SpdReduce4(float4 v0, float4 v1, float4 v2, float4 v3)
{
    return min(min(v0, v1), min(v2, v3));
}

// Loads from the group shared buffer.
float4 SpdLoadIntermediate(uint x, uint y)
{
    return spdIntermediate[x][y];
}

// Stores to the group shared buffer.
void SpdStoreIntermediate(uint x, uint y, float4 value)
{
    spdIntermediate[x][y] = value;
}

#define FFX_GPU
#define FFX_HLSL
#include "ffx_core.h"
#include "spd/ffx_spd.h"

struct ComputeShaderInput
{
    uint3 GroupID : SV_GroupID; // 3D index of the thread group in the dispatch.
    uint3 GroupThreadID : SV_GroupThreadID; // 3D index of local thread ID in a thread group.
    uint3 DispatchThreadID : SV_DispatchThreadID; // 3D index of global thread ID in the dispatch.
    uint GroupIndex : SV_GroupIndex; // Flattened local index of the thread within a thread group.
};
[numthreads(256, 1, 1)]
void main(ComputeShaderInput IN)
{
    SpdDownsample(IN.GroupID.xy, IN.GroupIndex, mips, numWorkGroups, IN.GroupID.z, workGroupOffset);
}