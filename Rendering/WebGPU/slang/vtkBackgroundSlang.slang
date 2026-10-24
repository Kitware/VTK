// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#ifdef VTK_BACKGROUND_QUAD
// Gradient and textured backgrounds share the viewport-sized quad and tile coordinates.
struct BackgroundOptions
{
    float4 stopColor0;
    float4 stopColor1;
    float4 tcoordScaleOffset;
    uint   flags;
};

[vk::binding(0, 0)] ConstantBuffer<BackgroundOptions> background;

#ifdef VTK_BACKGROUND_TEXTURE
[vk::binding(1, 0)] Texture2D<float4> backgroundTexture;
#ifdef VTK_BACKGROUND_TEXTURE_FILTERABLE
[vk::binding(2, 0)] SamplerState backgroundSampler;
#endif
#endif

static const uint kGradientVertical = 0x1u;
static const uint kGradientHorizontal = 0x2u;
static const uint kGradientRadialFarthestSide = 0x4u;
static const uint kGradientModeMask = 0xfu;
static const uint kDitherBit = 4u;
static const uint kPremultipliedAlphaBit = 5u;

static const float kDitheringGranularity = 0.001960784313725f;

float generateRandom(float2 st)
{
    return frac(sin(dot(st, float2(12.9898f, 78.233f))) * 43758.5453123f);
}
#endif

static const float2 kCorners[4] = { float2(-1.f, -1.f), float2(-1.f, 1.f), float2(1.f, -1.f),
                                    float2(1.f, 1.f) };

struct VertexOutput
{
    float4 position : SV_Position;
#ifdef VTK_BACKGROUND_QUAD
    float2 tcoord : TCOORD;
#endif
};

[shader("vertex")]
VertexOutput vertexMain(uint vertex_id : SV_VertexID)
{
    VertexOutput output;
    output.position = float4(kCorners[vertex_id], 1.f, 1.f);
#ifdef VTK_BACKGROUND_QUAD
    output.tcoord = kCorners[vertex_id] * 0.5f + 0.5f;
#endif
    return output;
}

struct FragmentOutput
{
    float4 color : SV_Target0;
    uint4  ids   : SV_Target1;
};

[shader("fragment")]
FragmentOutput fragmentMain(VertexOutput input)
{
    FragmentOutput output;
#ifdef VTK_BACKGROUND_QUAD
    float2 tcoord =
        input.tcoord * background.tcoordScaleOffset.xy + background.tcoordScaleOffset.zw;
#ifdef VTK_BACKGROUND_TEXTURE
#ifdef VTK_BACKGROUND_TEXTURE_FILTERABLE
    float4 color = backgroundTexture.Sample(backgroundSampler, tcoord);
#else
    // Float32 textures without float32-filterable use nearest-neighbor sampling.
    uint width, height;
    backgroundTexture.GetDimensions(width, height);
    int2 size = int2(int(width), int(height));
    int2 pixel = clamp(int2(tcoord * float2(size)), int2(0), size - 1);
    float4 color = backgroundTexture.Load(int3(pixel, 0));
#endif
    // Match a textured overlay over the renderer's solid background, including alpha.
    bool premultiplied = ((background.flags >> kPremultipliedAlphaBit) & 0x1u) != 0u;
    float3 rgb = premultiplied ? color.rgb : color.rgb * color.a;
    output.color = float4(rgb + background.stopColor0.rgb * (1.f - color.a),
        color.a + background.stopColor0.a * (1.f - color.a));
#else
    uint  mode  = background.flags & kGradientModeMask;
    float value = 0.f;
    if (mode == kGradientVertical)
        value = tcoord.y;
    else if (mode == kGradientHorizontal)
        value = tcoord.x;
    else if (mode == kGradientRadialFarthestSide)
        value = clamp(length(tcoord - float2(0.5f, 0.5f)) * 2.f, 0.f, 1.f);
    else
        value = length(tcoord - float2(0.5f, 0.5f)) * sqrt(2.f);

    float3 rgb = lerp(background.stopColor0.rgb, background.stopColor1.rgb, value);
    if (((background.flags >> kDitherBit) & 0x1u) != 0u)
        rgb += float3(lerp(-kDitheringGranularity, kDitheringGranularity, generateRandom(tcoord)));
    output.color = float4(rgb, background.stopColor0.a);
#endif
#else
    output.color = float4(1.f, 1.f, 1.f, 1.f);
#endif
    output.ids = uint4(0u);
    return output;
}
