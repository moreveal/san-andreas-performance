
struct VertexInput
{
    float3 position : POSITION0;
    float4 index : BLENDINDICES0;
    float4 color : COLOR0;
    float2 uv : TEXCOORD0;
};
struct VertexOutput
{
    float4 position : POSITION0;
    float4 color : COLOR0;
    float4 specular : COLOR1;
    float4 uv : TEXCOORD0;
    float fog : FOG;
};

float4 blades[160] : register(c0);
float4 fogParameters : register(c160);

VertexOutput main(VertexInput input)
{
    const int index = (int)input.index.x * 5;
    const float4 c0 = blades[index];
    const float4 c1 = blades[index + 1];
    const float4 c2 = blades[index + 2];
    const float4 c3 = blades[index + 3];
    const float4 eye = blades[index + 4];
    const float3 p = input.position;

    VertexOutput output;
    output.position = mad(p.z, c2, mad(p.y, c1, p.x * c0)) + c3;
    output.color = input.color;
    output.specular = float4(0, 0, 0, 0);
    output.uv = float4(input.uv, 0, 1);

    const float depth = abs(mad(p.z, eye.z, mad(p.y, eye.y, p.x * eye.x)) + eye.w);
    const float mode = fogParameters.w;
    if (mode > 2.5)
        output.fog = saturate((fogParameters.x - depth) * fogParameters.y);
    else if (mode > 0.5)
    {
        const float density = depth * fogParameters.z;
        const float falloff = mode > 1.5 ? density * density : density;
        output.fog = exp(-falloff);
    }
    else
        output.fog = 1.0;
    return output;
}
