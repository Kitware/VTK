// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

import slangkit_surface;

type_param M : IMaterial;
type_param N : INormalModifier;
type_param O : ISurfaceOutput;
type_param V : IVertexModifier;
type_param H : IShaderHooks;
typealias Default_IMaterial       = HostDrivenMaterial;
typealias Default_INormalModifier = GeometricNormal;
typealias Default_ISurfaceOutput  = StandardOutput;
typealias Default_IVertexModifier = IdentityVertex;
typealias Default_IShaderHooks    = DefaultHooks;

struct SceneTransform
{
    float4   viewport;
    float4x4 view;
    float4x4 projection;
    float3x3 normal;
    float4x4 inverted_projection;
    uint     flags;
};

struct ActorTransform
{
    float4x4 world;
    float3x3 normal;
    float4x4 texture_coordinate;
};

struct ActorRenderOptions
{
    float point_size;
    float line_width;
    float edge_width;
    uint  flags;
    uint  flags_2;
    float coin_polygon_factor;
    float coin_polygon_offset;
    float coin_line_factor;
    float coin_line_offset;
    float coin_point_offset;
};

struct ActorColorOptions
{
    float3 ambient_color;
    float3 diffuse_color;
    float3 specular_color;
    float3 edge_color;
    float3 vertex_color;
    float  ambient_intensity;
    float  diffuse_intensity;
    float  specular_intensity;
    float  specular_power;
    float  opacity;
    uint   interpolation_type;
    uint   id;
};

struct Actor
{
    ActorTransform     transform;
    ActorRenderOptions render_options;
    ActorColorOptions  color_options;
};

struct LabelUniforms2D
{
    int2   atlas_dims;
    int2   vp_dims;
    int2   win_dims;
    int2   anchor_center;
    int2   display_offset;
    int2   _padding0;
    float4 vp;
    float4 nvp;
    float4 background_colors[VTK_LABEL_MAX_TEXT_PROPERTIES];
    int4   frame_widths[VTK_LABEL_MAX_TEXT_PROPERTIES / 4];
    int4   max_glyph_heights[VTK_LABEL_MAX_TEXT_PROPERTIES / 4];
    int4   descenders[VTK_LABEL_MAX_TEXT_PROPERTIES / 4];
};

[vk::binding(0, 0)] ConstantBuffer<SceneTransform> scene_transform;
[vk::binding(0, 1)] StructuredBuffer<Actor>        actor_buffer;
[vk::binding(16, 1)] ConstantBuffer<Shading<M, PhongLighting, N, O, V>> shading;
[vk::binding(32, 1)] ConstantBuffer<HookBlock<H>>  hookBlock;

[vk::binding(0, 2)] StructuredBuffer<float> point_coordinates;
[vk::binding(VTK_LABEL_ATLAS_BINDING, 2)] Texture2D<float4> atlas_texture;
[vk::binding(VTK_LABEL_ATLAS_BINDING + 1, 2)] SamplerState atlas_sampler;
[vk::binding(VTK_LABEL_ATLAS_BINDING + 2, 2)] ConstantBuffer<LabelUniforms2D> label_uniforms;

#ifdef VTK_HOMOGENEOUS_CELL_SIZE
[vk::binding(1, 3)] ConstantBuffer<uint> cell_id_offset;
#else
[vk::binding(1, 3)] StructuredBuffer<uint> cell_ids;
#endif

static const float2 kQuadCorners[6] = { float2(0.f, 0.f), float2(1.f, 0.f), float2(1.f, 1.f),
                                        float2(0.f, 0.f), float2(1.f, 1.f), float2(0.f, 1.f) };

struct LabelInstance
{
    [[vk::location(0)]] float4 glyph_extents : LABEL_GLYPH_EXTENTS;
    [[vk::location(1)]] float2 coff_propid   : LABEL_OFFSET_PROPERTY;
    [[vk::location(2)]] float3 frame_colors  : LABEL_FRAME_COLORS;
};

struct VertexOutput
{
    float4               position    : SV_Position;
    float4               color       : VTK_COLOR;
    float2               uv          : VTK_UV;
    float2               lut_uv      : VTK_LUT_UV;
    float4               position_VC : POSITION_VC;
    nointerpolation uint cell_id     : CELL_ID;
    nointerpolation uint prop_id     : PROP_ID;
};

int componentOf(int4 values[VTK_LABEL_MAX_TEXT_PROPERTIES / 4], uint index)
{
    return values[index / 4u][index % 4u];
}

[shader("vertex")]
VertexOutput vertexMain(uint vertex_id : SV_VertexID, uint instance_id : SV_InstanceID,
                        LabelInstance label)
{
    VertexOutput output = VertexOutput();
    Actor        actor  = actor_buffer[0];
    float4x4 model_view_projection =
        mul(scene_transform.projection, mul(scene_transform.view, actor.transform.world));

    uint layer  = vertex_id / 6u;
    uint corner = vertex_id % 6u;
#ifdef VTK_HOMOGENEOUS_CELL_SIZE
    uint cell_id = instance_id + cell_id_offset;
#else
    uint cell_id = cell_ids[instance_id];
#endif

    float4 vertex_MC = float4(point_coordinates[3u * instance_id],
                              point_coordinates[3u * instance_id + 1u],
                              point_coordinates[3u * instance_id + 2u], 1.f);
    VertexSample v = VertexSample();
    v.position    = vertex_MC.xyz;
    v.color       = float4(label.frame_colors, 1.f);
    v.pointId     = instance_id;
    v.cellId      = cell_id;
    v.primitiveId = instance_id;
    v.modelToClip = model_view_projection;
    VertexContext vc;
    shadeVertex(shading, hookBlock.hooks, v, vc);

    float4 clip       = mul(model_view_projection, vc.positionMC);
    float2 resolution = scene_transform.viewport.zw;
    float2 anchor     = resolution * (0.5f * clip.xy / clip.w + 0.5f);

    int4 glyph_ext   = int4(label.glyph_extents + float4(0.5f));
    uint propid      = uint(label.coff_propid.y);
    int  frame_width = componentOf(label_uniforms.frame_widths, propid);
    int  descender   = componentOf(label_uniforms.descenders, propid);
    int  bg_height   = componentOf(label_uniforms.max_glyph_heights, propid);
    int  atlas_pad   = 5;
    int  glyph_w     = glyph_ext[1] - glyph_ext[0] + 1 - 2 * atlas_pad;
    int  glyph_h     = glyph_ext[3] - glyph_ext[2] + 1 - 2 * atlas_pad;

    float  aw     = float(label_uniforms.atlas_dims[0]);
    float  ah     = float(label_uniforms.atlas_dims[1]);
    float2 tc_min = float2(float(glyph_ext[0] + atlas_pad) / aw, float(glyph_ext[2] + atlas_pad) / ah);
    float2 tc_max =
        float2(float(glyph_ext[1] + 1 - atlas_pad) / aw, float(glyph_ext[3] + 1 - atlas_pad) / ah);

    anchor.x += round(label.coff_propid.x);
    int acenter_x = 0;
    int acenter_y = 0;
    if (label_uniforms.anchor_center[0] < 0)
        acenter_x = frame_width + 1 + descender;
    else if (label_uniforms.anchor_center[0] > 0)
        acenter_x = -(frame_width + 1 + descender);
    if (label_uniforms.anchor_center[1] < 0)
        acenter_y = frame_width;
    else if (label_uniforms.anchor_center[1] == 0)
        acenter_y = -(descender + glyph_h) / 2;
    else
        acenter_y = -(frame_width + descender + glyph_h);
    anchor = floor(anchor + float2(float(acenter_x), float(acenter_y)));
    anchor += float2(float(label_uniforms.display_offset[0]), float(label_uniforms.display_offset[1]));

    float2 bl0 = anchor;
    float2 tr0 = anchor + float2(float(glyph_w), float(glyph_h));
    float2 bl1 = float2(anchor.x - 1.f - float(descender), anchor.y);
    float2 tr1 = float2(anchor.x + float(glyph_w + descender), anchor.y + float(bg_height + descender));
    float2 bl2 = bl1 - float2(float(frame_width));
    float2 tr2 = tr1 + float2(float(frame_width));

    float2 quad_bl;
    float2 quad_tr;
    if (layer == 0u) {
        quad_bl = bl0;
        quad_tr = tr0;
    } else if (layer == 1u) {
        quad_bl = bl1;
        quad_tr = tr1;
    } else if (frame_width == 0) {
        quad_bl = bl0;
        quad_tr = bl0;
    } else {
        quad_bl = bl2;
        quad_tr = tr2;
    }
    float2 screen_pos = quad_bl + (quad_tr - quad_bl) * kQuadCorners[corner];
    output.position =
        float4(clip.w * ((2.f * screen_pos) / resolution - 1.f), clip.z, clip.w);
    output.position = projectVertex(hookBlock.hooks, vc, output.position);

    output.position_VC = mul(scene_transform.inverted_projection, output.position);
    output.cell_id     = cell_id;
    output.prop_id     = actor.color_options.id;
    output.color       = float4(vc.color.rgb, float(layer));
    output.lut_uv      = float2(float(propid), 0.f);
    output.uv          = tc_min + (tc_max - tc_min) * kQuadCorners[corner];
    return output;
}

struct LabelSurface : ISurfaceSource
{
    uint   layer;
    uint   propid;
    float3 frameColor;
    float2 uv;

    void colors(inout FragmentContext f)
    {
        if (layer == 0u) {
            float4 texel = atlas_texture.SampleLevel(atlas_sampler, uv, 0.f);
            if (texel.a < 0.01f)
                discard;
            f.ambientColor = texel.rgb;
            f.opacity      = texel.a;
        } else if (layer == 1u) {
            float4 background = label_uniforms.background_colors[propid];
            if (background.a < 0.01f)
                discard;
            f.ambientColor = background.rgb;
            f.opacity      = background.a;
        } else {
            f.ambientColor = frameColor;
            f.opacity      = 1.f;
        }
        f.diffuseColor = float3(0.f);
    }

    SurfaceSample sample(FragmentContext f) { return surfaceSample(f); }

    uint lightCount(SurfaceSample s) { return 0u; }

    LightSample light(uint i, SurfaceSample s) { return LightSample(); }

    float3 ambientRadiance(SurfaceSample s) { return float3(0.f); }

    override float depth(FragmentContext f, SurfaceSample s)
    {
        if (layer == 1u)
            return f.depth + 0.000032f;
        if (layer == 2u)
            return f.depth + 0.000064f;
        return f.depth;
    }

    override void reject() { discard; }
};

struct FragmentOutput
{
    float4 color : SV_Target0;
    uint4  ids   : SV_Target1;
    float  depth : SV_Depth;
};

[shader("fragment")]
FragmentOutput fragmentMain(VertexOutput vertex)
{
    FragmentContext f = FragmentContext();
    f.positionVC = vertex.position_VC;
    f.uv         = vertex.uv;
    f.fragCoord  = vertex.position;
    f.depth      = vertex.position.z;
    f.cellId     = vertex.cell_id;
    f.ids        = uint4(vertex.cell_id + 1u, vertex.prop_id + 1u, 1u, 1u);

    LabelSurface source;
    source.layer      = uint(round(vertex.color.a));
    source.propid     = uint(round(vertex.lut_uv.x));
    source.frameColor = vertex.color.rgb;
    source.uv         = vertex.uv;
    shadeSurface(shading, hookBlock.hooks, source, f);

    FragmentOutput output;
    output.color = f.color;
    output.ids   = f.ids;
    output.depth = f.depth;
    return output;
}
