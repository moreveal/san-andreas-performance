sampler2D LayerColor : register(s0);
sampler2D LayerDepth : register(s1);

struct Output
{
    float4 color : COLOR;
    float depth : DEPTH;
};

Output main(float2 uv : TEXCOORD0)
{
    Output pixel;
    pixel.depth = tex2D(LayerDepth, uv).r;
    clip(pixel.depth < 1.0 ? 1.0 : -1.0);
    pixel.color = tex2D(LayerColor, uv);
    return pixel;
}
