// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// The atoms and bonds of a molecule as ray-cast impostors.
//
// An atom is one instance of a four-vertex strip and a bond cylinder is one instance of a
// six-vertex strip. The vertex stage reads the atoms and bonds from storage buffers and places a
// proxy that covers the sphere or cylinder on screen. The fragment stage intersects the view ray
// of the pixel with the sphere or cylinder and shades the hit with SlangKit's surface driver, so
// a vtkWebGPUShaderProperty can replace the material, the lighting model and the hooks.

import slangkit_core;
import slangkit_intersect;
import slangkit_surface;

type_param M : IMaterial;
type_param L : ILightingModel;
type_param N : INormalModifier;
type_param O : ISurfaceOutput;
type_param V : IVertexModifier;
type_param H : IShaderHooks;
typealias Default_IMaterial       = HostDrivenMaterial;
typealias Default_ILightingModel  = PhongLighting;
typealias Default_INormalModifier = GeometricNormal;
typealias Default_ISurfaceOutput  = StandardOutput;
typealias Default_IVertexModifier = IdentityVertex;
typealias Default_IShaderHooks    = DefaultHooks;

// The renderer's scene bind group, as vtkPolyDataSurfaceSlang.slang declares it.
struct SceneTransform
{
    float4   viewport;
    float4x4 view;
    float4x4 projection;
    float3x3 normal;
    float4x4 inverted_projection;
    uint     flags;
};

static const uint VTK_LIGHT_TYPE_HEADLIGHT = 1u;

struct SceneLight
{
    uint   light_type;
    uint   positional;
    float  cone_angle;
    float  exponent;
    float3 color;
    float3 direction_vc;
    float3 position_vc;
    float3 attenuation;
};

SceneLight loadSceneLight(ByteAddressBuffer lights, uint i)
{
    uint       base = 16u + 80u * i;
    SceneLight l;
    l.light_type   = lights.Load(base + 0u);
    l.positional   = lights.Load(base + 4u);
    l.cone_angle   = asfloat(lights.Load(base + 8u));
    l.exponent     = asfloat(lights.Load(base + 12u));
    l.color        = asfloat(lights.Load3(base + 16u));
    l.direction_vc = asfloat(lights.Load3(base + 32u));
    l.position_vc  = asfloat(lights.Load3(base + 48u));
    l.attenuation  = asfloat(lights.Load3(base + 64u));
    return l;
}

// What changes without the molecule changing: the actor and the mapper's settings.
// vtkWebGPUMoleculeMapperInternals::Block is the same bytes.
struct MoleculeBlock
{
    float4x4 model;       // model coordinates to world coordinates
    float4x4 world_model; // and back
    float4   atom_color;  // of every atom, unless atoms take scalar colors
    float4   bond_color;  // of every bond, unless bonds take the colors of atoms or their own
    float4   specular;    // rgb = specular color, a = specular power
    float4   material;    // x = ambient, y = diffuse, z = specular intensity, w = opacity
    float4   surface;     // x = metallic, y = roughness
    float4   sizes;       // x = scale of an atom's radius, y = bond radius, both in world
                          // coordinates, z = distance between the cylinders of one bond, in
                          // model coordinates
    uint4    options;     // x = flags, y = number of atoms, z = id of the prop
};

static const uint kLighting         = 1u;
static const uint kAtomScalarColors = 2u;
static const uint kBondColorShift   = 2u;
static const uint kBondColorMask    = 3u;
static const uint kBondSingleColor  = 0u;
static const uint kBondAtomColors   = 1u;
static const uint kBondOwnColors    = 2u;
static const uint kTrimBonds        = 16u;
static const uint kCullFront        = 32u;
static const uint kCullBack         = 64u;
static const uint kShadeBothSides   = 128u;

struct AtomAttributes
{
    float radius; // before the scale; not positive for an atom that is not drawn
    uint  color;  // RGBA, red in the low byte
};

struct BondCylinder
{
    uint begin; // atom
    uint end;   // atom
    uint bond;
    uint slot;  // bits 0-7: which of the bond's cylinders, bits 8-15: how many it has
};

[vk::binding(0, 0)] ConstantBuffer<SceneTransform> scene_transform;
[vk::binding(1, 0)] ByteAddressBuffer              scene_lights;
#ifdef VTK_SHADOWS
// The shadow maps of the renderer, as vtkPolyDataSurfaceSlang.slang declares them and looks
// them up. See wgsl/SceneShadows.wgsl.
struct SceneShadow
{
    float4x4 view_to_shadow;
    int      layer;
    float    attenuation;
    float    texel_size;
    float    depth_bias;
    float    texel_world_size;
    uint     perspective;
    uint     translucent;
    float    padding;
};
// One entry per light of scene_lights, for the first 64 lights (vtkWebGPUShadowMaps).
struct SceneShadows
{
    SceneShadow values[64];
};
[vk::binding(11, 0)] ConstantBuffer<SceneShadows> scene_shadows;
[vk::binding(12, 0)] DepthTexture2DArray           scene_shadow_maps;
[vk::binding(13, 0)] SamplerComparisonState        scene_shadow_sampler;
[vk::binding(14, 0)] DepthTexture2DArray           scene_translucent_shadow_maps;
[vk::binding(15, 0)] Texture2DArray<float4>        scene_shadow_transmittance;
[vk::binding(16, 0)] SamplerState                  scene_shadow_transmittance_sampler;

float sceneShadowCompare(DepthTexture2DArray maps, float2 base_uv, float u, float v,
    SceneShadow shadow, float depth)
{
    return maps.SampleCmpLevelZero(scene_shadow_sampler,
        float3(base_uv + float2(u, v) * shadow.texel_size, float(shadow.layer)), depth);
}

// Texture coordinates and depth of a position in the shadow map of a light. Returns false when
// the map does not cover it.
bool sceneShadowCoordinates(SceneShadow shadow, float3 position_vc, float3 normal_vc,
    float3 light_direction_vc, out float3 shadow_coord)
{
    shadow_coord   = float3(0.f);
    float distance = mul(shadow.view_to_shadow, float4(position_vc, 1.f)).w;
    if (distance <= 0.f)
        return false;
    float texel = shadow.texel_world_size;
    float bias  = shadow.depth_bias;
    if (shadow.perspective != 0u) {
        texel *= distance;
        bias /= distance;
    }
    float  cosine          = clamp(dot(normal_vc, light_direction_vc), 0.f, 1.f);
    float  sine            = sqrt(1.f - cosine * cosine);
    float3 offset_position = position_vc + normal_vc * (texel * (1.f + 2.f * sine));
    float4 coordinates     = mul(shadow.view_to_shadow, float4(offset_position, 1.f));
    float3 projected       = coordinates.xyz / coordinates.w;
    if (any(projected.xy < float2(0.f)) || any(projected.xy > float2(1.f)))
        return false;
    shadow_coord = float3(projected.xy, clamp(projected.z - bias, 0.f, 1.f));
    return true;
}

// Fraction of a 5x5 tent of texels around coordinates that are not nearer to the light than their
// depth, in nine comparisons, each of which filters four texels.
float sceneShadowFilter(DepthTexture2DArray maps, SceneShadow shadow, float3 shadow_coord)
{
    float  depth   = shadow_coord.z;
    float2 uv      = shadow_coord.xy / shadow.texel_size;
    float2 base_uv = floor(uv + float2(0.5f));
    float  s       = uv.x + 0.5f - base_uv.x;
    float  t       = uv.y + 0.5f - base_uv.y;
    base_uv        = (base_uv - float2(0.5f)) * shadow.texel_size;
    float uw0 = 4.f - 3.f * s;
    float uw1 = 7.f;
    float uw2 = 1.f + 3.f * s;
    float u0  = (3.f - 2.f * s) / uw0 - 2.f;
    float u1  = (3.f + s) / uw1;
    float u2  = s / uw2 + 2.f;
    float vw0 = 4.f - 3.f * t;
    float vw1 = 7.f;
    float vw2 = 1.f + 3.f * t;
    float v0  = (3.f - 2.f * t) / vw0 - 2.f;
    float v1  = (3.f + t) / vw1;
    float v2  = t / vw2 + 2.f;
    float sum = uw0 * vw0 * sceneShadowCompare(maps, base_uv, u0, v0, shadow, depth);
    sum += uw1 * vw0 * sceneShadowCompare(maps, base_uv, u1, v0, shadow, depth);
    sum += uw2 * vw0 * sceneShadowCompare(maps, base_uv, u2, v0, shadow, depth);
    sum += uw0 * vw1 * sceneShadowCompare(maps, base_uv, u0, v1, shadow, depth);
    sum += uw1 * vw1 * sceneShadowCompare(maps, base_uv, u1, v1, shadow, depth);
    sum += uw2 * vw1 * sceneShadowCompare(maps, base_uv, u2, v1, shadow, depth);
    sum += uw0 * vw2 * sceneShadowCompare(maps, base_uv, u0, v2, shadow, depth);
    sum += uw1 * vw2 * sceneShadowCompare(maps, base_uv, u1, v2, shadow, depth);
    sum += uw2 * vw2 * sceneShadowCompare(maps, base_uv, u2, v2, shadow, depth);
    return sum / 144.f;
}

// Texture coordinates and depth of a position in the shadow map of a light, and the fraction of
// the light that reaches it. Returns false when the light has no shadow map there.
bool sceneShadowVisibility(uint light_id, float3 position_vc, float3 normal_vc,
    float3 light_direction_vc, out float3 shadow_coord, out float visibility)
{
    shadow_coord = float3(0.f);
    visibility   = 1.f;
    if (light_id >= 64u)
        return false;
    SceneShadow shadow = scene_shadows.values[light_id];
    if (shadow.layer < 0 ||
        !sceneShadowCoordinates(shadow, position_vc, normal_vc, light_direction_vc, shadow_coord))
        return false;
    float sum  = sceneShadowFilter(scene_shadow_maps, shadow, shadow_coord);
    visibility = 1.f - shadow.attenuation + shadow.attenuation * sum;
    return true;
}

// What the translucent props in front of a position let through of a light, once
// vtkLight::ShadowAttenuation is applied. See sceneShadowColor() in wgsl/SceneShadows.wgsl.
float3 sceneShadowTranslucency(uint light_id, float3 position_vc, float3 normal_vc,
    float3 light_direction_vc)
{
    if (light_id >= 64u)
        return float3(1.f);
    SceneShadow shadow = scene_shadows.values[light_id];
    float3      shadow_coord;
    if (shadow.layer < 0 || shadow.translucent == 0u ||
        !sceneShadowCoordinates(shadow, position_vc, normal_vc, light_direction_vc, shadow_coord))
        return float3(1.f);
    float3 transmittance = scene_shadow_transmittance.SampleLevel(scene_shadow_transmittance_sampler,
        float3(shadow_coord.xy, float(shadow.layer)), 0.f).rgb;
    float  in_front = sceneShadowFilter(scene_translucent_shadow_maps, shadow, shadow_coord);
    float3 filtered = lerp(transmittance, float3(1.f), in_front);
    return float3(1.f - shadow.attenuation) + shadow.attenuation * filtered;
}
#endif
#ifdef VTK_DEEP_FRAMEBUFFER
struct FragmentNode
{
    uint  color;
    float depth;
    uint  cellId;
    uint  propId;
    uint  compositeId;
    uint  processId;
    uint  next;
};
[vk::binding(2, 0)] RWStructuredBuffer<Atomic<uint>> abufferHeads;
[vk::binding(3, 0)] RWStructuredBuffer<FragmentNode> abufferNodes;
[vk::binding(4, 0)] RWStructuredBuffer<Atomic<uint>> abufferCounter;
#endif
[vk::binding(0, 1)] ConstantBuffer<MoleculeBlock>      molecule;
[vk::binding(1, 1)] StructuredBuffer<float>            atom_positions;
[vk::binding(2, 1)] StructuredBuffer<AtomAttributes>   atom_attributes;
[vk::binding(3, 1)] StructuredBuffer<BondCylinder>     bond_cylinders;
[vk::binding(4, 1)] StructuredBuffer<uint>             bond_colors;
[vk::binding(16, 1)] ConstantBuffer<Shading<M, L, N, O, V>> shading;
[vk::binding(32, 1)] ConstantBuffer<HookBlock<H>> hookBlock;

bool isParallel() { return (scene_transform.flags & 0x1u) == 1u; }

// The scene bind group has the view of the camera of the renderer in a frame, and that of a
// light while the renderer draws its shadow map. The molecule is placed in the world, and each
// of them sees it from where it is.
float4x4 modelView() { return mul(scene_transform.view, molecule.model); }

// How long a length of the world is in the view, taken as the same in every direction: one,
// unless the camera has a model transform that scales. The radii follow it.
float viewScale()
{
    float4x4 view = scene_transform.view;
    return pow(abs(determinant(float3x3(view[0].xyz, view[1].xyz, view[2].xyz))), 1.f / 3.f);
}

// A point of the view in the coordinates of the molecule. The normal matrix of the scene is the
// transpose of the inverse of its view.
float3 modelPosition(float3 positionVC)
{
    float3 origin = mul(scene_transform.view, float4(0.f, 0.f, 0.f, 1.f)).xyz;
    float3 world  = mul(positionVC - origin, scene_transform.normal);
    return mul(molecule.world_model, float4(world, 1.f)).xyz;
}
bool hasFlag(uint flag) { return (molecule.options.x & flag) != 0u; }
uint bondColorMode() { return (molecule.options.x >> kBondColorShift) & kBondColorMask; }

float4 unpackColor(uint c)
{
    return float4(float(c & 0xFFu), float((c >> 8u) & 0xFFu), float((c >> 16u) & 0xFFu),
                  float(c >> 24u)) / 255.f;
}

float3 atomPosition(uint atom)
{
    return float3(atom_positions[3u * atom], atom_positions[3u * atom + 1u],
                  atom_positions[3u * atom + 2u]);
}

// An atom is a point of the molecule to the vertex modifier and to the vertex and position
// hooks. Bonds run their two atoms through here too, so a hook that moves or recolors atoms
// takes the bonds along.
struct AtomPoint
{
    float3 model; // where the vertex modifier and the vertex hook leave it
    float3 view;  // where the position hook leaves it
    float4 color;
    bool   shown; // not when the position hook sends it to where there is nothing to draw
};

// The color an atom has before the vertex modifier and the hooks see it.
float4 atomColor(AtomAttributes attributes)
{
    return hasFlag(kAtomScalarColors) ? unpackColor(attributes.color) : molecule.atom_color;
}

AtomPoint atomPoint(float4x4 modelToView, uint atom, float4 color)
{
    VertexSample v = VertexSample();
    v.position    = atomPosition(atom);
    v.color       = color;
    v.pointId     = atom;
    v.cellId      = atom;
    v.primitiveId = atom;
    v.modelToClip = mul(scene_transform.projection, modelToView);
    VertexContext context;
    v = shadeVertex(shading, hookBlock.hooks, v, context);

    // The position hook moves the point after it is projected. The atom is drawn around the
    // point of the view that projects to where the hook leaves it, with the radius it has in
    // the view. Only what the hook adds is brought back from clip coordinates, so an atom that
    // no hook moves stays exactly where it is.
    float4 view  = mul(modelToView, float4(v.position, 1.f));
    float4 clip  = mul(scene_transform.projection, view);
    float4 moved = projectVertex(hookBlock.hooks, context, clip);
    view += mul(scene_transform.inverted_projection, moved - clip);

    AtomPoint point;
    point.model = v.position;
    point.shown = view.w > 1e-6f;
    point.view  = view.xyz / (point.shown ? view.w : 1.f);
    point.color = v.color;
    return point;
}

// From a point towards where the view rays come from, all in view coordinates. The rays of a
// perspective camera meet in its eye, which a view shear moves away from the origin. Those of
// a parallel camera run side by side, along the z axis unless the view is sheared, and the
// direction is of length one. Either is what the projection sends the depth axis back to.
float3 towardsEye(float3 positionVC)
{
    float4 eye = mul(scene_transform.inverted_projection, float4(0.f, 0.f, 1.f, 0.f));
    if (isParallel())
        return -normalize(eye.xyz);
    return eye.xyz / eye.w - positionVC;
}

static const float2 kCorners[4] = { float2(-1.f, -1.f), float2(1.f, -1.f), float2(-1.f, 1.f),
                                    float2(1.f, 1.f) };

// No triangle: every vertex of the strip in one place outside the clip volume.
static const float4 kCulled = float4(0.f, 0.f, -1.f, 1.f);

// The fragment stage writes the depth of what the ray hits, so the depth of a proxy only decides
// where it is clipped. Half way between the clip planes it is clipped where it passes behind the
// eye and nowhere else, and the ray decides what the near and far planes cut.
float4 proxyPosition(float3 positionVC)
{
    float4 clip = mul(scene_transform.projection, float4(positionVC, 1.f));
    return float4(clip.xy, 0.5f * clip.w, clip.w);
}

// A sixteenth of a pixel at a point, in the units of the view. Every proxy is that much larger
// than what it covers: the rasterizer snaps vertices to a grid of subpixels and leaves out a
// pixel whose center is on an edge, and in a parallel projection the edges of an exact proxy lie
// on the outline of a cylinder. More would cost fragments where atoms are a pixel or two wide.
float proxyMargin(float3 positionVC)
{
    float4 clip = mul(scene_transform.projection, float4(positionVC, 1.f));
    return 0.125f * abs(clip.w) /
           max(abs(scene_transform.projection[1][1]) * scene_transform.viewport.w, 1e-20f);
}

// The eye is in or next to what is drawn: every pixel may see it.
float4 viewportProxy(uint vertex_id)
{
    return float4(kCorners[min(vertex_id, 3u)], 0.5f, 1.f);
}

// A square around the outline of a sphere, across the rays that reach it. With a parallel
// camera the outline is a great circle. With a perspective camera it is the circle where the
// cone from the eye touches the sphere. That circle is nearer than the center and smaller than
// the sphere, and a square in its plane covers the sphere exactly, however wide the view angle
// is.
float4 sphereProxy(float3 center, float radius, uint vertex_id)
{
    float2 corner = kCorners[vertex_id];
    float  pad    = proxyMargin(center);
    float3 toEye  = towardsEye(center);
    float  d2     = dot(toEye, toEye);
    float  r2     = radius * radius;
    float  k      = 0.f;
    if (!isParallel()) {
        if (d2 <= 1.02f * r2)
            return viewportProxy(vertex_id);
        k = r2 / d2;
    }
    float3 axis = -toEye * rsqrt(d2);
    float3 u    = normalize(cross(axis, abs(axis.y) < 0.99f ? float3(0.f, 1.f, 0.f)
                                                           : float3(1.f, 0.f, 0.f)));
    float3 v    = cross(axis, u);
    float  rim  = radius * sqrt(1.f - k);
    return proxyPosition(center + k * toEye + (rim + pad) * (corner.x * u + corner.y * v));
}

// Two faces of the box around a cylinder. With one side of the box turned to the eye, the eye
// sees at most that side and one end, and what it sees of them covers the cylinder exactly. The
// strip is the side followed by the end. A perspective camera beside the box does not see the
// end, and one off the end may not see the side. The face it does not see lies behind the one
// it does and would shade the same pixels again, so its vertices are folded onto the edge that
// the two faces share.
float4 cylinderProxy(float3 p0, float3 p1, float radius, uint vertex_id)
{
    float3 span   = p1 - p0;
    float  extent = length(span);
    if (extent <= 0.f || radius <= 0.f)
        return kCulled;
    float3 axis   = span / extent;
    float3 middle = 0.5f * (p0 + p1);
    bool   parallel = isParallel();
    float3 toEye  = towardsEye(middle);
    float3 u      = cross(axis, toEye);
    if (dot(u, u) <= 1e-10f * dot(toEye, toEye))
        // Seen end on: any side will do.
        u = cross(axis, abs(axis.x) < 0.9f ? float3(1.f, 0.f, 0.f) : float3(0.f, 1.f, 0.f));
    u = normalize(u);
    float3 w    = cross(u, axis); // across the axis, towards the eye
    float  half = 0.5f * extent;
    float  along = dot(toEye, axis);
    float  pad  = proxyMargin(middle);
    bool   side = true;
    bool   cap  = true;
    if (!parallel) {
        float across = dot(toEye, w);
        if (abs(along) <= 1.02f * half + pad && across <= 1.02f * radius + pad)
            return viewportProxy(vertex_id);
        side = across > radius + pad;
        cap  = abs(along) > half + pad;
    }
    float end = along >= 0.f ? 1.f : -1.f;
    float a   = (vertex_id < 2u && side ? -end : end) * (half + pad);
    float b   = (vertex_id & 1u) != 0u ? radius + pad : -radius - pad;
    float c   = vertex_id < 4u || !cap ? radius + pad : -radius - pad;
    return proxyPosition(middle + a * axis + b * u + c * w);
}

struct AtomVertexOutput
{
    float4                 position : SV_Position;
    nointerpolation float4 sphere   : ATOM_SPHERE; // xyz = center in view coordinates, w = radius
    nointerpolation float4 color    : ATOM_COLOR;
    nointerpolation uint   atom     : ATOM_ID;
};

[shader("vertex")]
AtomVertexOutput atomVertex(uint vertex_id : SV_VertexID, uint instance_id : SV_InstanceID)
{
    AtomVertexOutput output     = AtomVertexOutput();
    AtomAttributes   attributes = atom_attributes[instance_id];
    AtomPoint atom = atomPoint(modelView(), instance_id, atomColor(attributes));
    float3 center = atom.view;
    float  radius = atom.shown ? attributes.radius * molecule.sizes.x * viewScale() : 0.f;
    output.sphere   = float4(center, radius);
    output.color    = atom.color;
    output.atom     = instance_id;
    output.position = radius > 0.f ? sphereProxy(center, radius, vertex_id) : kCulled;
    return output;
}

struct BondVertexOutput
{
    float4                 position    : SV_Position;
    nointerpolation float4 start       : BOND_START; // xyz = view coordinates, w = radius
    nointerpolation float4 end         : BOND_END;   // xyz = view coordinates, w = where along
                                                     // the cylinder the color changes
    nointerpolation float4 start_color : BOND_START_COLOR;
    nointerpolation float4 end_color   : BOND_END_COLOR;
    nointerpolation uint   bond        : BOND_ID;
};

// Whether a sphere is closed where the eye sees it. The near plane cuts open a sphere that
// reaches it, which is also the case of the eye inside one, and what is inside then shows.
bool closedSphere(float3 center, float radius)
{
    float4 clip = mul(scene_transform.projection,
                      float4(center.xy, center.z + radius, 1.f));
    return clip.w > 0.f && clip.z >= 0.f && clip.z <= clip.w;
}

// How much of a bond is inside the sphere of the atom at its end, measured from the foot of the
// atom's center on the cylinder's axis. `apart` is how far the center is from that axis. Nothing
// is hidden inside a sphere that the near plane opens.
float hiddenLength(float3 atomCenter, float atomRadius, float bondRadius, float apart)
{
    float reach = apart + bondRadius;
    float inside = atomRadius * atomRadius - reach * reach;
    return atomRadius > 0.f && inside > 0.f && closedSphere(atomCenter, atomRadius)
        ? 0.95f * sqrt(inside) : 0.f;
}

[shader("vertex")]
BondVertexOutput bondVertex(uint vertex_id : SV_VertexID, uint instance_id : SV_InstanceID)
{
    BondVertexOutput output   = BondVertexOutput();
    BondCylinder     cylinder = bond_cylinders[instance_id];
    AtomAttributes   begin    = atom_attributes[cylinder.begin];
    AtomAttributes   end      = atom_attributes[cylinder.end];
    uint             mode     = bondColorMode();
    float4 single = mode == kBondOwnColors ? unpackColor(bond_colors[cylinder.bond])
                                           : molecule.bond_color;
    // A bond ends where its atoms are drawn. A modifier or a hook may go by the color of an
    // atom to move it, so each atom is given to them here as atomVertex() gives it to them. The
    // color of the bond, which may be another, goes through them by itself.
    float4x4  modelToView = modelView();
    AtomPoint a = atomPoint(modelToView, cylinder.begin, atomColor(begin));
    AtomPoint b = atomPoint(modelToView, cylinder.end, atomColor(end));
    float4 colorA = atomPoint(modelToView, cylinder.begin,
        mode == kBondAtomColors ? unpackColor(begin.color) : single).color;
    float4 colorB = atomPoint(modelToView, cylinder.end,
        mode == kBondAtomColors ? unpackColor(end.color) : single).color;

    // The cylinders of a double or triple bond lie side by side across the bond, in a plane that
    // holds the z axis of the molecule.
    float3 c0    = a.view;
    float3 c1    = b.view;
    float3 p0    = c0;
    float3 p1    = c1;
    uint   count = (cylinder.slot >> 8u) & 0xFFu;
    if (count > 1u) {
        float3 along = b.model - a.model;
        float3 side  = cross(along, float3(0.f, 0.f, 1.f));
        if (dot(side, side) <= 1e-10f * dot(along, along))
            side = cross(along, float3(1.f, 0.f, 0.f));
        float3 offset = normalize(side) * molecule.sizes.z *
            (float(cylinder.slot & 0xFFu) - 0.5f * float(count - 1u));
        float3 offsetVC = mul(modelToView, float4(offset, 0.f)).xyz;
        p0 += offsetVC;
        p1 += offsetVC;
    }

    float  scale  = viewScale();
    float  radius = a.shown && b.shown ? molecule.sizes.y * scale : 0.f;
    float  extent = distance(p0, p1);
    float  split  = 0.5f;
    if (hasFlag(kTrimBonds) && extent > 0.f) {
        // What is inside the two atoms is never seen, so it is not drawn. Fragments write their
        // own depth, which rules out the early depth test that would have discarded them.
        float3 axis  = (p1 - p0) / extent;
        float  atoms = molecule.sizes.x * scale;
        float  t0    = hiddenLength(c0, begin.radius * atoms, radius, distance(p0, c0));
        float  t1    = hiddenLength(c1, end.radius * atoms, radius, distance(p1, c1));
        if (t0 + t1 >= extent)
            radius = 0.f;
        else {
            split = (0.5f * extent - t0) / (extent - t0 - t1);
            p1    = p0 + (extent - t1) * axis;
            p0    = p0 + t0 * axis;
        }
    }
    output.start       = float4(p0, radius);
    output.end         = float4(p1, split);
    output.start_color = colorA;
    output.end_color   = colorB;
    output.bond        = cylinder.bond;
    output.position    = cylinderProxy(p0, p1, radius, vertex_id);
    return output;
}

struct MoleculeSurface : ISurfaceSource
{
    float4 color;
    uint   id;
    float3 towards; // the direction of the ray that hit the surface

    void colors(inout FragmentContext f)
    {
        f.ambientColor  = color.rgb;
        f.diffuseColor  = color.rgb;
        f.opacity       = color.a;
        f.specularColor = molecule.specular.rgb;
        f.specularPower = molecule.specular.a;
    }

    SurfaceSample sample(FragmentContext f)
    {
        SurfaceSample s = surfaceSample(f);
        s.userData             = uint4(id, molecule.options.z, 0u, 0u);
        s.camera.shadingToClip = scene_transform.projection;
        s.camera.parallel      = isParallel();
        // Back along the ray, which a view shear turns away from the origin of the view.
        s.viewDir              = -towards;
        s.host.ambientColor  = molecule.material.x * f.ambientColor;
        s.host.baseColor     = molecule.material.y * f.diffuseColor;
        s.host.specularColor = molecule.material.z * f.specularColor;
        s.host.opacity       = molecule.material.w * f.opacity;
        s.host.metallic      = molecule.surface.x;
        s.host.roughness     = molecule.surface.y;
        return s;
    }

    uint lightCount(SurfaceSample s) { return hasFlag(kLighting) ? scene_lights.Load(0u) : 0u; }

    LightSample light(uint i, SurfaceSample s)
    {
        SceneLight  sl    = loadSceneLight(scene_lights, i);
        LightSample light = LightSample();
        light.irradiance  = PI * sl.color;
        if (sl.light_type == VTK_LIGHT_TYPE_HEADLIGHT) {
            light.direction = float3(0.f, 0.f, 1.f);
        } else if (sl.positional == 0u) {
            light.direction = -normalize(sl.direction_vc);
        } else {
            float3 lvec = normalize(sl.position_vc - s.position);
            light.direction = lvec;
            if (sl.cone_angle < 90.f) {
                float spot_cos = dot(-lvec, normalize(sl.direction_vc));
                light.irradiance = spot_cos > cos(radians(sl.cone_angle))
                    ? PI * sl.color * pow(spot_cos, sl.exponent)
                    : float3(0.f);
            }
        }
#ifdef VTK_SHADOWS
        // The translucent props tint the light, which the shadow() hook does not see: its
        // visibility is a fraction.
        light.irradiance *= sceneShadowTranslucency(i, s.position, s.normal, light.direction);
#endif
        return light;
    }

#ifdef VTK_SHADOWS
    // The shadow() hook runs on the returned context, before the lighting model sees the light.
    override ShadowContext shadow(uint i, SurfaceSample s, LightSample light)
    {
        ShadowContext c = shadowContext(i, s, light);
        c.mapped = sceneShadowVisibility(i, s.position, s.normal, light.direction, c.shadowCoord,
            c.visibility);
        return c;
    }
#endif

    float3 ambientRadiance(SurfaceSample s) { return float3(1.f); }

    // A hit that a hook or an output type turns down is not discarded here: the ray has another
    // hit, which may be kept. shadeHit() says which hits are.
};

struct FragmentOutput
{
    float4 color : SV_Target0;
    uint4  ids   : SV_Target1;
    float  depth : SV_Depth;
};

// The view ray of a pixel, from the near plane to the far plane, moved up to what it is cast at.
// The intersections subtract squares of distances from the ray's origin, and a bond is a few
// thousandths of the distance to the eye across in a large molecule.
Ray pixelRay(float4 fragCoord, float3 center, float reach)
{
    float2 pixel = fragCoord.xy - scene_transform.viewport.xy;
    Ray    ray   = unprojectRay(scene_transform.inverted_projection,
                                pixelToNdc(pixel, scene_transform.viewport.zw));
    float advance = max(dot(center - ray.origin, ray.direction) - 2.f * reach, 0.f);
    ray.origin += advance * ray.direction;
    ray.tMax   -= advance;
    return ray;
}

// Shade the point where a ray hit an atom or a bond. `towards` is the direction from the eye
// to the point. `drawn` comes back false when a clip hook or an output type turns the hit down.
// A translucent fragment is appended to the A-buffer of the renderer when it is still `drawn`,
// so a pixel may shade several points of the same atom or bond.
//
// A hook may sample a texture, which WGSL allows in uniform control flow only: not under a
// condition that differs from one pixel to the next. So a hit that may not be drawn is shaded
// all the same, and it is `drawn` that says whether it counts.
FragmentOutput shadeHit(float4 fragCoord, float3 position, float3 normal, float3 towards,
                        float4 color, uint id, inout bool drawn)
{
    float4 clip = mul(scene_transform.projection, float4(position, 1.f));

    FragmentContext f = FragmentContext();
    f.positionVC  = float4(position, 1.f);
    f.positionMC  = modelPosition(position);
    f.modelToClip = mul(scene_transform.projection, modelView());
    f.viewport    = scene_transform.viewport.zw;
    f.depth       = clip.z / clip.w;
    f.fragCoord   = float4(fragCoord.xy, f.depth, fragCoord.w);
    f.primitiveId = id;
    f.cellId      = id;
    // The inside of a sphere or cylinder is seen through a translucent near side, and where the
    // near plane cuts it open. It is lit as the back of a surface is.
    f.frontFacing = dot(normal, towards) <= 0.f;
    f.normalVC    = f.frontFacing ? normal : -normal;
    f.ids         = uint4(id + 1u, molecule.options.z + 1u, 1u, 1u);

    MoleculeSurface source = { color, id, towards };
    bool kept = shadeSurface(shading, hookBlock.hooks, source, f);
    drawn = drawn && kept;

    FragmentOutput output;
    output.color = f.color;
    output.ids   = f.ids;
    output.depth = f.depth;
#ifdef VTK_DEEP_FRAMEBUFFER
    // As vtkPolyDataSurfaceSlang.slang appends a translucent fragment to the A-buffer.
    uint2 coord = uint2(fragCoord.xy);
    uint  width = abufferCounter[2].load();
    uint  pixel = coord.x + coord.y * width;
    uint  headCount, headStride;
    abufferHeads.GetDimensions(headCount, headStride);
    if (drawn && coord.x < width && pixel < headCount) {
        uint node = abufferCounter[0].add(1u);
        // vtkWebGPUDeepFramebuffer::FragmentPoolOverflow: the counter wrapped.
        if (node == 0xFFFFFFFFu)
            abufferCounter[1].or(2u);
        uint nodeCount, nodeStride;
        abufferNodes.GetDimensions(nodeCount, nodeStride);
        if (node < nodeCount) {
            uint previous = abufferHeads[pixel].exchange(node);
            abufferNodes[node].color       = packUnorm4x8(output.color);
            abufferNodes[node].depth       = output.depth;
            abufferNodes[node].cellId      = output.ids.x;
            abufferNodes[node].propId      = output.ids.y;
            abufferNodes[node].compositeId = output.ids.z;
            abufferNodes[node].processId   = output.ids.w;
            abufferNodes[node].next        = previous;
        }
    }
#endif
    return output;
}

// The same ray cast back from beyond what it went into: its first hit is the far side.
Ray backwards(Ray ray, float3 center, float reach)
{
    float beyond = min(dot(center - ray.origin, ray.direction) + 2.f * reach, ray.tMax);
    Ray   back   = Ray();
    back.origin    = ray.at(beyond);
    back.direction = -ray.direction;
    back.tMax      = beyond;
    return back;
}

// Which of the two sides of an atom or a bond a pixel draws. The first hit of the ray is the
// near side, which is turned to the eye, or the inside where the near plane cuts the surface
// open. A far side lies beyond a near side only. It shows through a translucent near side, and
// in place of one that the property culls or that a type of the shader property turns down.
struct Sides
{
    bool near;
    bool far;
};

Sides sidesDrawn(float3 normal, float3 direction)
{
    bool  front = dot(normal, direction) <= 0.f;
    Sides sides;
    sides.near = !hasFlag(front ? kCullFront : kCullBack);
    sides.far  = front && !hasFlag(kCullBack);
#ifndef VTK_DEEP_FRAMEBUFFER
    // An opaque pixel shows one side: the far one where there is no near one, which only the
    // types of a shader property decide where the property does not cull it.
    sides.far = sides.far && (!sides.near || hasFlag(kShadeBothSides));
#endif
    return sides;
}

// What a pixel shades of two hits of which at least one is drawn: both sides into the A-buffer
// of a translucent actor, or the one side that an opaque actor shows. Each hit is kept or
// turned down by itself.
FragmentOutput shadeSides(float4 fragCoord, Sides sides, float3 direction, float3 nearPosition,
                          float3 nearNormal, float4 nearColor, float3 farPosition,
                          float3 farNormal, float4 farColor, uint id)
{
    if (!sides.far) {
        farPosition = nearPosition;
        farNormal   = nearNormal;
        farColor    = nearColor;
    }
#ifdef VTK_DEEP_FRAMEBUFFER
    // The A-buffer is all that a translucent fragment writes to.
    FragmentOutput output =
        shadeHit(fragCoord, nearPosition, nearNormal, direction, nearColor, id, sides.near);
    // A flag of the uniform block is the same for every pixel.
    if (!hasFlag(kCullBack))
        shadeHit(fragCoord, farPosition, farNormal, direction, farColor, id, sides.far);
    return output;
#else
    if (!hasFlag(kShadeBothSides)) {
        // Nothing turns a hit down, and one of the two is drawn.
        if (!sides.near) {
            nearPosition = farPosition;
            nearNormal   = farNormal;
            nearColor    = farColor;
        }
        bool drawn = true;
        return shadeHit(fragCoord, nearPosition, nearNormal, direction, nearColor, id, drawn);
    }
    FragmentOutput near =
        shadeHit(fragCoord, nearPosition, nearNormal, direction, nearColor, id, sides.near);
    FragmentOutput far =
        shadeHit(fragCoord, farPosition, farNormal, direction, farColor, id, sides.far);
    if (sides.near)
        return near;
    if (!sides.far)
        discard;
    return far;
#endif
}

[shader("fragment")]
FragmentOutput atomFragment(AtomVertexOutput vertex)
{
    float3 center = vertex.sphere.xyz;
    float  radius = vertex.sphere.w;
    Ray ray = pixelRay(vertex.position, center, radius);
    Hit hit = Hit();
    if (!intersectSphere(ray, center, radius, hit))
        discard;
    Sides sides = sidesDrawn(hit.normal, ray.direction);
    Ray   back  = backwards(ray, center, radius);
    Hit   far   = Hit();
    if (sides.far)
        sides.far = intersectSphere(back, center, radius, far) &&
                    back.tMax - far.t > hit.t + 1e-3f * radius;
    if (!sides.near && !sides.far)
        discard;
    return shadeSides(vertex.position, sides, ray.direction, ray.at(hit.t), hit.normal,
                      vertex.color, back.at(far.t), far.normal, vertex.color, vertex.atom);
}

[shader("fragment")]
FragmentOutput bondFragment(BondVertexOutput vertex)
{
    float3 p0     = vertex.start.xyz;
    float3 p1     = vertex.end.xyz;
    float  radius = vertex.start.w;
    float3 center = 0.5f * (p0 + p1);
    float  reach  = 0.5f * distance(p0, p1) + radius;
    uint   id     = molecule.options.y + vertex.bond;
    Ray ray = pixelRay(vertex.position, center, reach);
    Hit hit = Hit();
    if (!intersectCappedCone(ray, p0, radius, p1, radius, kCapStart | kCapEnd, hit))
        discard;
    Sides sides = sidesDrawn(hit.normal, ray.direction);
    Ray   back  = backwards(ray, center, reach);
    Hit   far   = Hit();
    if (sides.far)
        sides.far = intersectCappedCone(back, p0, radius, p1, radius, kCapStart | kCapEnd, far) &&
                    back.tMax - far.t > hit.t + 1e-3f * radius;
    if (!sides.near && !sides.far)
        discard;
    return shadeSides(vertex.position, sides, ray.direction, ray.at(hit.t), hit.normal,
                      hit.u < vertex.end.w ? vertex.start_color : vertex.end_color,
                      back.at(far.t), far.normal,
                      far.u < vertex.end.w ? vertex.start_color : vertex.end_color, id);
}
