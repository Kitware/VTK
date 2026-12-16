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

struct Mapper2DState
{
    float4x4 wcvc_matrix;
    float4   color;
    float    point_size;
    float    line_width;
    uint     flags;
    uint     prop_id;
};

struct AttributeArrayDescriptor
{
    uint start;
    uint num_tuples;
    uint num_components;
};

struct MeshAttributes
{
    AttributeArrayDescriptor positions;
    AttributeArrayDescriptor uvs;
    AttributeArrayDescriptor colors;
};

[vk::binding(0, 0)] StructuredBuffer<Mapper2DState>  state_buffer;
[vk::binding(1, 0)] StructuredBuffer<MeshAttributes> mesh_attributes;
[vk::binding(2, 0)] StructuredBuffer<float>          mesh_data;
#ifdef VTK_2D_TEXTURE
[vk::binding(3, 0)] SamplerState      texture_sampler;
[vk::binding(4, 0)] Texture2D<float4> texture_data;
#endif

[vk::binding(0, 1)] StructuredBuffer<uint> connectivity;
#ifdef VTK_HOMOGENEOUS_CELL_SIZE
[vk::binding(2, 1)] ConstantBuffer<uint> cell_id_offset;
#else
[vk::binding(1, 1)] StructuredBuffer<uint> cell_ids;
#endif

[vk::binding(16, 2)] ConstantBuffer<Shading<M, PhongLighting, N, O, V>> shading;
[vk::binding(32, 2)] ConstantBuffer<HookBlock<H>> hookBlock;

#if defined(VTK_2D_POINTS)
static const float2 kPointQuad[4] = { float2(-1.f, -1.f), float2(1.f, -1.f), float2(-1.f, 1.f),
                                      float2(1.f, 1.f) };
#elif defined(VTK_2D_LINES)
static const float2 kLineQuad[4] = { float2(0.f, -0.5f), float2(1.f, -0.5f), float2(0.f, 0.5f),
                                     float2(1.f, 0.5f) };
#endif

struct VertexOutput
{
    float4               position : SV_Position;
    float4               color    : VTK_COLOR;
    float2               uv       : VTK_UV;
    nointerpolation uint cell_id  : CELL_ID;
    nointerpolation uint prop_id  : PROP_ID;
};

float4 vertexColor(Mapper2DState state, MeshAttributes attributes, uint point_id, uint cell_id)
{
    uint index = 0u;
    if (((state.flags >> VTK_2D_USE_POINT_COLOR_BIT) & 0x1u) == 1u)
        index = point_id;
    else if (((state.flags >> VTK_2D_USE_CELL_COLOR_BIT) & 0x1u) == 1u)
        index = cell_id;
    else
        return state.color;
    uint start = attributes.colors.start + 4u * index;
    return float4(mesh_data[start], mesh_data[start + 1u], mesh_data[start + 2u],
                  mesh_data[start + 3u]);
}

float4 vertexCoordinates(MeshAttributes attributes, uint point_id)
{
    uint start = attributes.positions.start + 3u * point_id;
    return float4(mesh_data[start], mesh_data[start + 1u], mesh_data[start + 2u], 1.f);
}

float2 vertexUVs(MeshAttributes attributes, uint point_id)
{
    uint start = attributes.uvs.start + 2u * point_id;
    return float2(mesh_data[start], mesh_data[start + 1u]);
}

[shader("vertex")]
VertexOutput vertexMain(uint vertex_id : SV_VertexID, uint instance_id : SV_InstanceID)
{
    VertexOutput   output     = VertexOutput();
    Mapper2DState  state      = state_buffer[0];
    MeshAttributes attributes = mesh_attributes[0];

#if defined(VTK_2D_POINTS)
    uint pull_vertex_id = instance_id;
    uint primitive_id   = pull_vertex_id;
#elif defined(VTK_2D_LINES)
    uint pull_vertex_id = instance_id;
    uint primitive_id   = pull_vertex_id >> 1u;
#else
    uint pull_vertex_id = vertex_id;
    uint primitive_id   = pull_vertex_id / 3u;
#endif
#ifdef VTK_HOMOGENEOUS_CELL_SIZE
    uint cell_id = primitive_id + cell_id_offset;
#else
    uint cell_id = cell_ids[primitive_id];
#endif

#if defined(VTK_2D_POINTS)
    uint   point_id   = connectivity[pull_vertex_id];
    float4 vertex_wc  = vertexCoordinates(attributes, point_id);
    float  point_size = state.point_size < 1.f ? 1.f : state.point_size;
    vertex_wc = float4(vertex_wc.xy + 0.5f * point_size * kPointQuad[vertex_id], vertex_wc.zw);
#elif defined(VTK_2D_LINES)
    float  width       = state.line_width < 1.f ? 1.f : state.line_width;
    float2 local       = kLineQuad[vertex_id];
    uint   p0_point_id = connectivity[2u * instance_id];
    uint   p1_point_id = connectivity[2u * instance_id + 1u];
    uint   point_id    = uint(lerp(float(p0_point_id), float(p1_point_id), local.x));
    float4 p0_wc       = vertexCoordinates(attributes, p0_point_id);
    float4 p1_wc       = vertexCoordinates(attributes, p1_point_id);
    // Widen the line perpendicular to its direction. A segment without a length has no direction;
    // treat it as a horizontal one.
    float2 segment   = p1_wc.xy - p0_wc.xy;
    float  span      = length(segment);
    float2 x_basis   = span > 0.f ? segment / span : float2(1.f, 0.f);
    float2 y_basis   = float2(-x_basis.y, x_basis.x);
    float4 vertex_wc = lerp(p0_wc, p1_wc, local.x);
    vertex_wc        = float4(vertex_wc.xy + local.y * width * y_basis, vertex_wc.zw);
#else
    uint   point_id  = connectivity[pull_vertex_id];
    float4 vertex_wc = vertexCoordinates(attributes, point_id);
#endif

    VertexSample v = VertexSample();
    v.position    = vertex_wc.xyz;
    v.color       = vertexColor(state, attributes, point_id, cell_id);
    v.uv          = vertexUVs(attributes, point_id);
    v.pointId     = point_id;
    v.cellId      = cell_id;
    v.primitiveId = primitive_id;
    v.modelToClip = state.wcvc_matrix;
    VertexContext vc;
    shadeVertex(shading, hookBlock.hooks, v, vc);

    output.position = projectVertex(hookBlock.hooks, vc, mul(state.wcvc_matrix, vc.positionMC));
    output.color    = vc.color;
    output.uv       = vc.uv;
    output.cell_id  = cell_id;
    output.prop_id  = state.prop_id;
    return output;
}

struct Surface2D : ISurfaceSource
{
    float4 color;

    void colors(inout FragmentContext f)
    {
        f.ambientColor = color.rgb;
        f.diffuseColor = color.rgb;
        f.opacity      = color.a;
    }

    SurfaceSample sample(FragmentContext f)
    {
        SurfaceSample s     = surfaceSample(f);
        s.host.ambientColor = float3(0.f);
        return s;
    }

    uint lightCount(SurfaceSample s) { return 0u; }

    LightSample light(uint i, SurfaceSample s) { return LightSample(); }

    float3 ambientRadiance(SurfaceSample s) { return float3(0.f); }

    override void reject() { discard; }
};

struct FragmentOutput
{
    float4 color : SV_Target0;
    uint4  ids   : SV_Target1;
};

[shader("fragment")]
FragmentOutput fragmentMain(VertexOutput input)
{
    float4 color = input.color;
#ifdef VTK_2D_TEXTURE
    color = color * texture_data.Sample(texture_sampler, input.uv);
#endif
    FragmentContext f = FragmentContext();
    f.uv        = input.uv;
    f.fragCoord = input.position;
    f.depth     = input.position.z;
    f.cellId    = input.cell_id;
    f.ids       = uint4(input.cell_id + 1u, input.prop_id + 1u, 1u, 1u);
    Surface2D source;
    source.color = color;
    shadeSurface(shading, hookBlock.hooks, source, f);

    FragmentOutput output;
    output.color = f.color;
    output.ids   = f.ids;
    return output;
}
