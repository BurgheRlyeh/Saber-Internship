// One slice of a texture array in an ImGui image. One channel formats, depth among them,
// come out red
cbuffer Preview : register(b1) {
    uint Slice;
};

SamplerState Sampler : register(s0);
Texture2DArray<float4> Texture : register(t0);

float4 main(float4 pos : SV_POSITION, float4 col : COLOR0, float2 uv : TEXCOORD0) : SV_Target {
    return col * Texture.Sample(Sampler, float3(uv, Slice));
}
