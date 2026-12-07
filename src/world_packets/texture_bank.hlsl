sampler2D t0 : register(s0);
sampler2D t1 : register(s1);
sampler2D t2 : register(s2);
sampler2D t3 : register(s3);
sampler2D t4 : register(s4);
sampler2D t5 : register(s5);
sampler2D t6 : register(s6);
sampler2D t7 : register(s7);

float4 main(float4 color : COLOR0, float2 uv : TEXCOORD0, float slot : TEXCOORD1) : COLOR
{
    // Shader model 3 uses fixed sampler registers. Slot 8 is untextured.
    float4 firstPair = slot < 0.5 ? tex2D(t0, uv) : tex2D(t1, uv);
    float4 secondPair = slot < 2.5 ? tex2D(t2, uv) : tex2D(t3, uv);
    float4 thirdPair = slot < 4.5 ? tex2D(t4, uv) : tex2D(t5, uv);
    float4 fourthPair = slot < 6.5 ? tex2D(t6, uv) : tex2D(t7, uv);
    float4 sampled = slot < 3.5 ? (slot < 1.5 ? firstPair : secondPair)
                               : (slot < 5.5 ? thirdPair : fourthPair);
    return slot >= 7.5 ? color : color * sampled;
}
