// ImGui's vertex shader: the texture array preview replaces its pipeline for an image
cbuffer Projection : register(b0) {
    float4x4 ProjectionMatrix;
};

struct PSInput {
    float4 pos : SV_POSITION;
    float4 col : COLOR0;
    float2 uv : TEXCOORD0;
};

PSInput main(float2 pos : POSITION, float4 col : COLOR0, float2 uv : TEXCOORD0) {
    PSInput output;
    output.pos = mul(ProjectionMatrix, float4(pos, 0.f, 1.f));
    output.col = col;
    output.uv = uv;
    return output;
}
