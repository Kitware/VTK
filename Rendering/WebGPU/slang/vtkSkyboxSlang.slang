// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#define VTK_SKYBOX_CUBE          0
#define VTK_SKYBOX_SPHERE        1
#define VTK_SKYBOX_FLOOR         2
#define VTK_SKYBOX_STEREO_SPHERE 3

struct SkyboxUniforms
{
    float4 camera_pos;
    float4 floor_plane;
    float4 floor_right;
    float4 floor_front;
    float2 floor_tcoord_scale;
    float  left_eye;
    float  projection_mode;
    float4 rotation_col0;
    float4 rotation_col1;
    float4 rotation_col2;
};

struct MatrixColumns
{
    float4 col0;
    float4 col1;
    float4 col2;
    float4 col3;
};

[vk::binding(0, 0)] ConstantBuffer<SkyboxUniforms> uniforms;
[vk::binding(1, 0)] SamplerState skybox_sampler;
#if VTK_SKYBOX_PROJECTION == VTK_SKYBOX_CUBE
[vk::binding(2, 0)] TextureCube<float4> skybox_texture;
#else
[vk::binding(2, 0)] Texture2D<float4> skybox_texture;
#endif
[vk::binding(0, 1)] ConstantBuffer<MatrixColumns> inv_mcdc;

static const float2 kCorners[4] = { float2(-1.f, -1.f), float2(1.f, -1.f), float2(-1.f, 1.f),
                                    float2(1.f, 1.f) };
static const float  kPi = 3.14159265358979323846f;

struct VertexOutput
{
    float4 position   : SV_Position;
    float3 tex_coords : TEX_COORDS;
};

[shader("vertex")]
VertexOutput vertexMain(uint vertex_id : SV_VertexID)
{
    VertexOutput output;
    float4 clip_pos = float4(kCorners[vertex_id], 1.f, 1.f);
    output.position = clip_pos;
    float4 world_pos =
        mul(clip_pos, float4x4(inv_mcdc.col0, inv_mcdc.col1, inv_mcdc.col2, inv_mcdc.col3));
    output.tex_coords = world_pos.xyz / world_pos.w;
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
    float3   dir_i = normalize(input.tex_coords - uniforms.camera_pos.xyz);
    float3x3 rot   = float3x3(uniforms.rotation_col0.xyz, uniforms.rotation_col1.xyz,
                              uniforms.rotation_col2.xyz);
    float3   dir_v = mul(dir_i, rot);
    float4   color;
#if VTK_SKYBOX_PROJECTION == VTK_SKYBOX_CUBE
    dir_v.z = -dir_v.z;
    color   = skybox_texture.SampleLevel(skybox_sampler, dir_v, 0.f);
#elif VTK_SKYBOX_PROJECTION == VTK_SKYBOX_FLOOR
    float den = dot(uniforms.floor_plane.xyz, dir_v);
    if (abs(den) < 0.0001f)
        discard;
    float3 p0   = -1.f * uniforms.floor_plane.w * uniforms.floor_plane.xyz;
    float3 p0l0 = p0 - uniforms.camera_pos.xyz;
    float  t    = dot(p0l0, uniforms.floor_plane.xyz) / den;
    if (t < 0.f)
        discard;
    float3 pos = dir_v * t - p0l0;
    float  u   = dot(uniforms.floor_right.xyz, pos) / uniforms.floor_tcoord_scale.x;
    float  v   = dot(uniforms.floor_front.xyz, pos) / uniforms.floor_tcoord_scale.y;
    color      = skybox_texture.Sample(skybox_sampler, float2(u, v));
#else
    float phi_x = length(float2(dir_v.x, dir_v.z));
    float u     = 0.5f * atan2(dir_v.z, dir_v.x) / kPi + 0.5f;
#if VTK_SKYBOX_PROJECTION == VTK_SKYBOX_STEREO_SPHERE
    float v = 0.5f * atan2(dir_v.y, phi_x) / kPi + 0.25f + 0.5f * uniforms.left_eye;
#else
    float v = atan2(dir_v.y, phi_x) / kPi + 0.5f;
#endif
    color = skybox_texture.SampleLevel(skybox_sampler, float2(u, v), 0.f);
#endif

#ifdef VTK_SKYBOX_GAMMA_CORRECT
    output.color = float4(pow(color.rgb, float3(0.45454545454545453f)), color.a);
#else
    output.color = color;
#endif

#if VTK_SKYBOX_PROJECTION == VTK_SKYBOX_FLOOR
    float3 fade_dir = normalize(input.tex_coords - uniforms.camera_pos.xyz);
    float  fade     = clamp(fade_dir.y * 5.f, 0.f, 1.f);
    output.color    = float4(output.color.rgb, output.color.a * fade);
#endif
    output.ids = uint4(0u);
    return output;
}
