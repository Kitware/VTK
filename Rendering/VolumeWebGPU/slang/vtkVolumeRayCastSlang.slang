// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// The Slang counterpart of VolumeRayCast.wgsl. A pass of one volume that SlangKit's marchVolume
// can draw goes through it; any other pass follows the WGSL march, built from the same SlangKit
// pieces. VTK_RENDER_TO_IMAGE picks the second fragment output: the first hit depth for
// vtkGPUVolumeRayCastMapper's RenderToImage, the selection ids otherwise. The pipeline constants
// keep the WGSL names and are set by their ids.
//
// H is the IVolumeShaderHooks type that a volume's vtkWebGPUShaderProperty selects, and the hook
// block holds its fields. Both marches call it at the same points of a sample, and the light pass
// at the end of this file asks it what casts a shadow.

import slangkit_volume;

type_param H : IVolumeShaderHooks;
typealias Default_IVolumeShaderHooks = DefaultVolumeShaderHooks;

// The intensity projections step over the cells that cannot move the value a ray is sure to
// reach. A clip() can take away the samples that value was counted on, so a program that is
// compiled for a selected type visits every cell.
#ifdef VTK_VOLUME_HOOKS_SELECTED
static const bool HOOKS_SELECTED = true;
#else
static const bool HOOKS_SELECTED = false;
#endif

static const uint MAX_VOLUMES = 12u;
static const uint MAX_LIGHTS = 6u;
static const uint MAX_CLIP_PLANES = 6u;
static const uint MAX_ISO_VALUES = 16u;
static const uint MAX_COMPONENTS = 4u;
static const uint MAX_BOUND_CELLS = 1024u;

static const uint PAGE_RESIDENT = 1u;

static const uint FLAG_JITTER = 1u;
static const uint FLAG_ADAPTIVE = 2u;
static const uint FLAG_SKIP_EMPTY = 4u;
static const uint FLAG_FULL_SCREEN = 8u;
static const uint FLAG_HAS_DEPTH = 16u;
static const uint FLAG_DEFAULT_LIGHTING = 32u;
static const uint FLAG_TWO_SIDED_LIGHTING = 64u;
static const uint FLAG_PER_VOLUME_BLEND = 128u;
static const uint FLAG_CLAMP_DEPTH_TO_BACKFACE = 256u;
static const uint FLAG_SCATTERING = 512u;
// The only light is the camera's and is followed all the way, so what gets to a sample from it is
// what the ray has left when it gets there.
static const uint FLAG_SCATTER_ALONG_RAY = 1024u;

static const uint VOLUME_FLAG_SHADE = 1u;
static const uint VOLUME_FLAG_GRADIENT_OPACITY = 2u;
static const uint VOLUME_FLAG_CROPPING = 4u;
static const uint VOLUME_FLAG_NORMAL_FROM_OPACITY = 8u;
static const uint VOLUME_FLAG_INDEPENDENT_COMPONENTS = 16u;
static const uint VOLUME_FLAG_MASKED = 32u;
static const uint VOLUME_FLAG_MASK_HIDES_NEIGHBOURS = 64u;
static const uint VOLUME_FLAG_CELL_DATA = 128u;
static const uint VOLUME_FLAG_TRANSFER_2D = 256u;
static const uint VOLUME_FLAG_TRANSFER_2D_Y_AXIS_ARRAY = 512u;
static const uint VOLUME_FLAG_NEAREST = 1024u;
static const uint VOLUME_FLAG_LABEL_MAP = 2048u;

static const uint BLEND_COMPOSITE = 0u;
static const uint BLEND_MAXIMUM_INTENSITY = 1u;
static const uint BLEND_MINIMUM_INTENSITY = 2u;
static const uint BLEND_AVERAGE_INTENSITY = 3u;
static const uint BLEND_ADDITIVE = 4u;
static const uint BLEND_ISOSURFACE = 5u;
static const uint BLEND_SLICE = 6u;

static const float FAR_AWAY = 3.4e38f;
static const float ID_OPACITY_THRESHOLD = 3.f / 255.f;

static const uint NO_RANGES = 0xffffffffu;

static const uint POOL_BYTE = 0u;
static const uint POOL_FLOAT = 1u;
static const uint POOL_BYTE_RGBA = 2u;
static const uint POOL_FLOAT_RGBA = 3u;
static const uint POOL_PER_VOLUME = 4u;
static const uint POOL_SHORT = 5u;

struct Light
{
    float3 ambient;
    float  cone_angle;
    float3 diffuse;
    float  exponent;
    float3 specular;
    uint   positional;
    float3 direction;
    float  padding0;
    float3 position;
    float  padding1;
    float3 attenuation;
    float  padding2;
};

// Where the light volume keeps what one light has gone through, as in the WGSL.
struct LightVolume
{
    float4x4 world_to_light;
    float4x4 light_to_world;
    float3   origin;
    float    radial;
    float2   depth_range;
    float    slice_length;
    // Not zero for a light in among the volumes, whose slab begins short of what it goes through.
    float    among;
};

struct GlobalUniforms
{
    float4x4 view_projection;
    float4x4 inv_view_projection;
    float3   bbox_min;
    float    jitter_scale;
    float3   bbox_max;
    float    empty_threshold;
    float3   camera_position;
    uint     num_volumes;
    float4   viewport;
    uint     num_lights;
    uint     flags;
    uint     blend_mode;
    uint     max_steps;
    float    min_step_factor;
    float    max_step_factor;
    float    average_range_minimum;
    float    average_range_maximum;
    float3   pool_slot_grid;
    float    pool_slot_size;
    uint     num_iso_values;
    float    label_rows;
    float    final_color_scale;
    float    final_color_bias;
    float4   iso_values[MAX_ISO_VALUES];
    Light    lights[MAX_LIGHTS];
    // The least of the way to a sample that the march follows itself: one sample distance.
    float    near_light_least;
    // The furthest any volume of the pass reaches, which is what the light volume holds.
    float    scattering_reach;
    float    light_volume_slices;
    float    light_volume_step;
    LightVolume light_volumes[MAX_LIGHTS];
};

struct VolumeParams
{
    float4x4 volume_matrix;
    float4x4 inv_volume_matrix;
    float3   dims;
    float    base_step;
    float3   spacing;
    float    brick_size;
    float3   page_dims;
    float    cell_size;
    float3   cell_dims;
    float    opacity_unit_distance;
    float3   cropping_lower;
    float    ambient;
    float3   cropping_upper;
    float    diffuse;
    float4   value_scale;
    float4   value_bias;
    float4   scalar_range_min;
    float4   scalar_range_scale;
    float4   gradient_opacity_min;
    float4   gradient_opacity_scale;
    float4   component_weights;
    float4   slice_plane;
    uint     page_offset;
    uint     cell_offset;
    uint     cropping_flags;
    uint     flags;
    uint     clip_plane_count;
    uint     pool_kind;
    uint     num_components;
    float    specular;
    float    specular_power;
    uint     primary_component;
    uint     blend_mode;
    float    mask_blend_factor;
    uint     prop_id;
    uint     range_offset;
    float    scattering_anisotropy;
    // Half of the VolumetricScatteringBlending of the volume's mapper, and how far back towards a
    // light what lies in the way still shadows a sample of this volume.
    float    scattering_blend;
    float    scattering_reach;
    float    padding3;
    float    padding4;
    float    padding5;
    float4   clip_planes[MAX_CLIP_PLANES];
};

struct VolumeTable
{
    VolumeParams entries[MAX_VOLUMES];
};

struct Page
{
    uint slot;
    uint flags;
};

[vk::binding(0, 0)] ConstantBuffer<GlobalUniforms> globals;
[vk::binding(1, 0)] ConstantBuffer<VolumeTable>    volumes;
[vk::binding(2, 0)] StructuredBuffer<Page>         pages;
[vk::binding(3, 0)] Texture2DArray<float4>         color_transfer_functions;
// The scalar opacity in the red channel and the gradient opacity in the green one.
[vk::binding(4, 0)] Texture2DArray<float4>         opacity_transfer_functions;
[vk::binding(6, 0)] SamplerState                   transfer_function_sampler;
[vk::binding(7, 0)] DepthTexture2D                 opaque_depth;
[vk::binding(8, 0)] Texture3D<float4>              pool_byte;
[vk::binding(9, 0)] Texture3D<float4>              pool_float;
[vk::binding(10, 0)] StructuredBuffer<float2>      cells;
[vk::binding(11, 0)] Texture3D<float4>             pool_byte_rgba;
[vk::binding(12, 0)] Texture3D<float4>             pool_float_rgba;
[vk::binding(13, 0)] Texture3D<float4>             pool_mask;
[vk::binding(14, 0)] Texture2DArray<float4>        transfer_2d;
[vk::binding(15, 0)] Texture2DArray<float4>        label_transfer;
[vk::binding(16, 0)] StructuredBuffer<float2>      cell_ranges;
[vk::binding(17, 0)] Texture3D<float4>             pool_short;
// How much of each light reaches every point its rays go through, four lights to a slab.
// The light pass writes it through one binding and the march reads it through the other.
[vk::binding(5, 0)] Texture3D<float4>              light_volume;
[vk::binding(18, 0)] [format("rgba16f")] WTexture3D<float4> light_store;

[vk::binding(32, 1)] ConstantBuffer<VolumeHookBlock<H>> hookBlock;

[vk::constant_id(0)] const uint VOLUME_COUNT = 1u;
[vk::constant_id(1)] const uint BLEND_MODE = 0u;
[vk::constant_id(2)] const uint PASS_FEATURES = 0xffffffffu;
[vk::constant_id(3)] const uint VOLUME_FEATURES = 0xffffffffu;
[vk::constant_id(4)] const uint COMPONENT_LIMIT = 4u;
[vk::constant_id(5)] const uint POOL_KIND = 4u;
[vk::constant_id(6)] const uint WHOLE_VOLUME = 0u;

// The feature constants are tested first, on their own, so that a feature no volume uses makes
// the test a constant false and the code it guards drops out of the pipeline, as in the WGSL.
bool passHas(uint feature)
{
    return (PASS_FEATURES & feature) != 0u && (globals.flags & PASS_FEATURES & feature) != 0u;
}

bool volumeHas(uint flags, uint feature)
{
    return (VOLUME_FEATURES & feature) != 0u && (flags & VOLUME_FEATURES & feature) != 0u;
}

uint componentCount(uint components)
{
    return COMPONENT_LIMIT == 1u ? 1u : components;
}

//------------------------------------------------------------------------------
// Vertex stage
//------------------------------------------------------------------------------

static const float2 kFullScreen[6] = { float2(-1.f, -1.f), float2(1.f, -1.f), float2(1.f, 1.f),
                                       float2(-1.f, -1.f), float2(1.f, 1.f), float2(-1.f, 1.f) };

static const float3 kCube[36] = {
    float3(0, 0, 0), float3(0, 1, 0), float3(1, 1, 0), float3(0, 0, 0), float3(1, 1, 0),
    float3(1, 0, 0), float3(0, 0, 1), float3(1, 0, 1), float3(1, 1, 1), float3(0, 0, 1),
    float3(1, 1, 1), float3(0, 1, 1), float3(0, 0, 0), float3(0, 0, 1), float3(0, 1, 1),
    float3(0, 0, 0), float3(0, 1, 1), float3(0, 1, 0), float3(1, 0, 0), float3(1, 1, 0),
    float3(1, 1, 1), float3(1, 0, 0), float3(1, 1, 1), float3(1, 0, 1), float3(0, 0, 0),
    float3(1, 0, 0), float3(1, 0, 1), float3(0, 0, 0), float3(1, 0, 1), float3(0, 0, 1),
    float3(0, 1, 0), float3(0, 1, 1), float3(1, 1, 1), float3(0, 1, 0), float3(1, 1, 1),
    float3(1, 1, 0)
};

[shader("vertex")]
float4 vertexMain(uint vertex_id : SV_VertexID) : SV_Position
{
    if ((globals.flags & FLAG_FULL_SCREEN) != 0u)
        return float4(kFullScreen[vertex_id], 0.f, 1.f);
    float3 world = lerp(globals.bbox_min, globals.bbox_max, kCube[vertex_id]);
    return mul(globals.view_projection, float4(world, 1.f));
}

//------------------------------------------------------------------------------
// Volume sampling
//------------------------------------------------------------------------------

VolumeGrid gridOf(uint volume_index)
{
    VolumeGrid g = VolumeGrid();
    g.dims       = volumes.entries[volume_index].dims;
    g.spacing    = volumes.entries[volume_index].spacing;
    g.cellData   = volumeHas(volumes.entries[volume_index].flags, VOLUME_FLAG_CELL_DATA);
    return g;
}

float3 voxelOf(uint volume_index, float3 tex_coord)
{
    return gridOf(volume_index).voxelOf(tex_coord);
}

int3 brickOf(uint volume_index, float3 voxel)
{
    if (WHOLE_VOLUME != 0u)
        return int3(0);
    return int3(floor(voxel / volumes.entries[volume_index].brick_size));
}

Page pageAt(uint volume_index, int3 brick)
{
    if (WHOLE_VOLUME != 0u)
    {
        Page whole = { 0u, PAGE_RESIDENT };
        return whole;
    }
    int3 dims    = int3(volumes.entries[volume_index].page_dims);
    int3 clamped = clamp(brick, int3(0), dims - int3(1));
    return pages[volumes.entries[volume_index].page_offset +
                 uint(clamped.z * dims.y * dims.x + clamped.y * dims.x + clamped.x)];
}

int3 slotOrigin(uint slot)
{
    uint3 cell = uint3(slot & 1023u, (slot >> 10u) & 1023u, slot >> 20u);
    return int3(cell) * int(globals.pool_slot_size);
}

float4 samplePool(uint kind, float3 uv)
{
    switch (POOL_KIND != POOL_PER_VOLUME ? POOL_KIND : kind)
    {
    case 0u:
        return float4(pool_byte.SampleLevel(transfer_function_sampler, uv, 0.f).r, 0.f, 0.f, 0.f);
    case 2u:
        return pool_byte_rgba.SampleLevel(transfer_function_sampler, uv, 0.f);
    case 3u:
        return pool_float_rgba.SampleLevel(transfer_function_sampler, uv, 0.f);
    case 5u:
    {
        float2 bytes = pool_short.SampleLevel(transfer_function_sampler, uv, 0.f).rg;
        return float4(dot(bytes, float2(255.f, 65280.f)), 0.f, 0.f, 0.f);
    }
    default:
        return float4(pool_float.SampleLevel(transfer_function_sampler, uv, 0.f).r, 0.f, 0.f, 0.f);
    }
}

float3 poolCoordinate(uint volume_index, float3 voxel, int3 brick, Page page)
{
    bool nearest = volumeHas(volumes.entries[volume_index].flags, VOLUME_FLAG_NEAREST);
    if (WHOLE_VOLUME != 0u)
        return ((nearest ? round(voxel) : voxel) + float3(0.5f)) / volumes.entries[volume_index].dims;

    float3 origin = float3(slotOrigin(page.slot) + int3(1));
    float3 local  = voxel - float3(brick) * volumes.entries[volume_index].brick_size;
    if (nearest)
        local = round(local);
    float3 pool_size = globals.pool_slot_grid * globals.pool_slot_size;
    return (origin + local + float3(0.5f)) / pool_size;
}

float4 sampleBrick(uint volume_index, float3 voxel, int3 brick, Page page)
{
    float3 uv = poolCoordinate(volume_index, voxel, brick, page);
    return samplePool(volumes.entries[volume_index].pool_kind, uv) *
               volumes.entries[volume_index].value_scale +
           volumes.entries[volume_index].value_bias;
}

float4 sampleVector(uint volume_index, float3 tex_coord)
{
    float3 voxel = voxelOf(volume_index, tex_coord);
    int3   brick = brickOf(volume_index, voxel);
    Page   page  = pageAt(volume_index, brick);
    if ((page.flags & PAGE_RESIDENT) == 0u)
        return float4(0.f);
    return sampleBrick(volume_index, voxel, brick, page);
}

float4 sampleBeside(uint volume_index, float3 tex_coord, int3 brick, Page page)
{
    float3 voxel = voxelOf(volume_index, tex_coord);
    float  size  = volumes.entries[volume_index].brick_size;
    float3 local = voxel - float3(brick) * size;
    if ((page.flags & PAGE_RESIDENT) != 0u && all(local >= float3(-1.f)) && all(local < float3(size)))
        return sampleBrick(volume_index, voxel, brick, page);
    return sampleVector(volume_index, tex_coord);
}

bool masked(uint volume_index, float3 tex_coord)
{
    if (!volumeHas(volumes.entries[volume_index].flags, VOLUME_FLAG_MASKED))
        return false;
    float3 voxel = voxelOf(volume_index, tex_coord);
    int3   brick = brickOf(volume_index, voxel);
    Page   page  = pageAt(volume_index, brick);
    if ((page.flags & PAGE_RESIDENT) == 0u)
        return true;
    int3   origin = slotOrigin(page.slot) + int3(1);
    float3 local  = voxel - float3(brick) * volumes.entries[volume_index].brick_size;

    if (!volumeHas(volumes.entries[volume_index].flags, VOLUME_FLAG_MASK_HIDES_NEIGHBOURS))
        return pool_mask.Load(int4(origin + int3(round(local)), 0)).r > 0.f;

    int3  i0     = origin + int3(floor(local));
    int3  i1     = i0 + int3(1);
    float hidden = 0.f;
    for (int corner = 0; corner < 8; corner++)
    {
        int3 coord = int3((corner & 1) != 0 ? i1.x : i0.x, (corner & 2) != 0 ? i1.y : i0.y,
                          (corner & 4) != 0 ? i1.z : i0.z);
        hidden = max(hidden, pool_mask.Load(int4(coord, 0)).r);
    }
    return hidden > 0.f;
}

uint labelAt(uint volume_index, float3 tex_coord)
{
    float3 voxel = voxelOf(volume_index, tex_coord);
    int3   brick = brickOf(volume_index, voxel);
    Page   page  = pageAt(volume_index, brick);
    if ((page.flags & PAGE_RESIDENT) == 0u)
        return 0u;
    int3   origin  = slotOrigin(page.slot) + int3(1);
    float3 local   = voxel - float3(brick) * volumes.entries[volume_index].brick_size;
    int3   nearest = origin + int3(round(local));
    return uint(round(pool_mask.Load(int4(nearest, 0)).g * 255.f));
}

float4 labelTransferAt(uint volume_index, uint label, float normalized)
{
    float y = (float(label) + 0.5f) / globals.label_rows;
    return label_transfer.SampleLevel(transfer_function_sampler,
                                      float3(clamp(normalized, 0.f, 1.f), y, float(volume_index)), 0.f);
}

uint croppingRegion(uint volume_index, float3 tex_coord)
{
    int region = 1;
    int scale  = 1;
    for (int axis = 0; axis < 3; axis++)
    {
        float position   = tex_coord[axis];
        float lower      = volumes.entries[volume_index].cropping_lower[axis];
        float upper      = volumes.entries[volume_index].cropping_upper[axis];
        int   coordinate = 3;
        if (position < lower)
            coordinate = 1;
        else if (position < upper)
            coordinate = 2;
        region += (coordinate - 1) * scale;
        scale *= 3;
    }
    return uint(region);
}

bool cropped(uint volume_index, float3 tex_coord)
{
    if (!volumeHas(volumes.entries[volume_index].flags, VOLUME_FLAG_CROPPING))
        return false;
    uint region = croppingRegion(volume_index, tex_coord);
    return ((volumes.entries[volume_index].cropping_flags >> (region - 1u)) & 1u) == 0u;
}

float transferLayer(uint volume_index, uint component)
{
    return float(volume_index * MAX_COMPONENTS + component);
}

float normalizeComponent(uint volume_index, uint component, float value)
{
    return clamp((value - volumes.entries[volume_index].scalar_range_min[component]) *
                     volumes.entries[volume_index].scalar_range_scale[component],
                 0.f, 1.f);
}

float opacityOf(uint volume_index, uint component, float normalized)
{
    return opacity_transfer_functions
        .SampleLevel(transfer_function_sampler,
                     float3(normalized, 0.5f, transferLayer(volume_index, component)), 0.f)
        .r;
}

float4 transfer2DAt(uint volume_index, uint component, float x, float y)
{
    return transfer_2d.SampleLevel(transfer_function_sampler,
                                   float3(clamp(x, 0.f, 1.f), clamp(y, 0.f, 1.f),
                                          transferLayer(volume_index, component)),
                                   0.f);
}

float3 colorOf(uint volume_index, uint component, float normalized)
{
    return color_transfer_functions
        .SampleLevel(transfer_function_sampler,
                     float3(normalized, 0.5f, transferLayer(volume_index, component)), 0.f)
        .rgb;
}

float gradientOpacityAt(uint volume_index, uint component, float magnitude)
{
    float position = clamp((magnitude - volumes.entries[volume_index].gradient_opacity_min[component]) *
                               volumes.entries[volume_index].gradient_opacity_scale[component],
                           0.f, 1.f);
    return opacity_transfer_functions
        .SampleLevel(transfer_function_sampler,
                     float3(position, 0.5f, transferLayer(volume_index, component)), 0.f)
        .g;
}

float gradientOpacityOf(uint volume_index, uint component, float3 gradient, float3 spacing)
{
    if (!volumeHas(volumes.entries[volume_index].flags, VOLUME_FLAG_GRADIENT_OPACITY))
        return 1.f;
    return gradientOpacityAt(volume_index, component, gradientMagnitude(gradient, spacing));
}

float sampleOpacity(uint volume_index, float3 tex_coord, int3 brick, Page page)
{
    uint  component = volumes.entries[volume_index].primary_component;
    float scalar    = sampleBeside(volume_index, tex_coord, brick, page)[component];
    return opacityOf(volume_index, component, normalizeComponent(volume_index, component, scalar));
}

float3 computeOpacityGradient(uint volume_index, float3 tex_coord, int3 brick, Page page)
{
    float3 step = gridOf(volume_index).sampleStep();
    float  xp   = sampleOpacity(volume_index, tex_coord + float3(step.x, 0.f, 0.f), brick, page);
    float  xm   = sampleOpacity(volume_index, tex_coord - float3(step.x, 0.f, 0.f), brick, page);
    float  yp   = sampleOpacity(volume_index, tex_coord + float3(0.f, step.y, 0.f), brick, page);
    float  ym   = sampleOpacity(volume_index, tex_coord - float3(0.f, step.y, 0.f), brick, page);
    float  zp   = sampleOpacity(volume_index, tex_coord + float3(0.f, 0.f, step.z), brick, page);
    float  zm   = sampleOpacity(volume_index, tex_coord - float3(0.f, 0.f, step.z), brick, page);
    return float3(xp - xm, yp - ym, zp - zm);
}

float scalarBeside(uint volume_index, float3 tex_coord, int3 brick, Page page)
{
    return sampleBeside(volume_index, tex_coord, brick, page)[volumes.entries[volume_index].primary_component];
}

float3 computeGradient(uint volume_index, float3 tex_coord, int3 brick, Page page)
{
    float3 dims  = volumes.entries[volume_index].dims;
    float  size  = volumes.entries[volume_index].brick_size;
    float3 voxel = voxelOf(volume_index, tex_coord);
    float3 local = voxel - float3(brick) * size;
    if (!volumeHas(volumes.entries[volume_index].flags, VOLUME_FLAG_NEAREST) &&
        (page.flags & PAGE_RESIDENT) != 0u && all(local >= float3(0.f)) &&
        all(local < float3(size - 1.f)) && all(voxel >= float3(1.f)) &&
        all(voxel <= dims - float3(2.f)))
    {
        float3 uv        = poolCoordinate(volume_index, voxel, brick, page);
        float3 texel     = 1.f / (WHOLE_VOLUME != 0u ? dims : globals.pool_slot_grid * globals.pool_slot_size);
        uint   kind      = volumes.entries[volume_index].pool_kind;
        uint   component = volumes.entries[volume_index].primary_component;
        float3 dx        = float3(texel.x, 0.f, 0.f);
        float3 dy        = float3(0.f, texel.y, 0.f);
        float3 dz        = float3(0.f, 0.f, texel.z);
        return float3(samplePool(kind, uv + dx)[component] - samplePool(kind, uv - dx)[component],
                      samplePool(kind, uv + dy)[component] - samplePool(kind, uv - dy)[component],
                      samplePool(kind, uv + dz)[component] - samplePool(kind, uv - dz)[component]) *
               volumes.entries[volume_index].value_scale[component];
    }

    float3 step = gridOf(volume_index).sampleStep();
    float  xp   = scalarBeside(volume_index, tex_coord + float3(step.x, 0.f, 0.f), brick, page);
    float  xm   = scalarBeside(volume_index, tex_coord - float3(step.x, 0.f, 0.f), brick, page);
    float  yp   = scalarBeside(volume_index, tex_coord + float3(0.f, step.y, 0.f), brick, page);
    float  ym   = scalarBeside(volume_index, tex_coord - float3(0.f, step.y, 0.f), brick, page);
    float  zp   = scalarBeside(volume_index, tex_coord + float3(0.f, 0.f, step.z), brick, page);
    float  zm   = scalarBeside(volume_index, tex_coord - float3(0.f, 0.f, step.z), brick, page);
    return float3(xp - xm, yp - ym, zp - zm);
}

Page pageOf(uint volume_index, float3 tex_coord)
{
    return pageAt(volume_index, brickOf(volume_index, voxelOf(volume_index, tex_coord)));
}

uint cellIndexOf(uint volume_index, float3 voxel)
{
    float  size = volumes.entries[volume_index].cell_size;
    float3 dims = volumes.entries[volume_index].cell_dims;
    float3 cell = clamp(floor(voxel / size), float3(0.f), dims - float3(1.f));
    return uint(cell.z * dims.y * dims.x + cell.y * dims.x + cell.x);
}

float2 cellAt(uint volume_index, float3 voxel)
{
    return cells[volumes.entries[volume_index].cell_offset + cellIndexOf(volume_index, voxel)];
}

float2 cellRangeAt(uint volume_index, float3 voxel)
{
    uint offset = volumes.entries[volume_index].range_offset;
    if (offset == NO_RANGES)
        return float2(1.f, 0.f);
    return cell_ranges[offset + cellIndexOf(volume_index, voxel)];
}

bool volumeCellCanMove(uint volume_index, float3 voxel, float value, float bound)
{
    float2 range = cellRangeAt(volume_index, voxel);
    if (range.x > range.y)
        return true;
    uint component = volumes.entries[volume_index].primary_component;
    if (BLEND_MODE == BLEND_MAXIMUM_INTENSITY)
    {
        float greatest = normalizeComponent(volume_index, component, range.y);
        return greatest > value && greatest >= bound;
    }
    float least = normalizeComponent(volume_index, component, range.x);
    return least < value && least <= bound;
}

float volumeBlockExit(uint volume_index, float3 origin, float3 direction, float t, float size)
{
    return blockExit(gridOf(volume_index), origin, direction, t, size);
}

float volumeProjectionBound(uint volume_index, float3 origin, float3 direction, float t_from,
                            float t_to, float reach, float start)
{
    float bound = start;
    uint  flags = volumes.entries[volume_index].flags;
    if (volumes.entries[volume_index].range_offset == NO_RANGES ||
        volumeHas(flags, VOLUME_FLAG_MASKED | VOLUME_FLAG_CROPPING | VOLUME_FLAG_CELL_DATA))
        return bound;
    float cell_size = volumes.entries[volume_index].cell_size;
    if (WHOLE_VOLUME == 0u && fmod(volumes.entries[volume_index].brick_size, cell_size) != 0.f)
        return bound;
    float t = t_from;
    for (uint visited = 0u; visited < MAX_BOUND_CELLS && t < t_to; visited++)
    {
        float exit = min(t + volumeBlockExit(volume_index, origin, direction, t, cell_size), t_to);
        if (exit - t >= reach)
        {
            float3 voxel   = voxelOf(volume_index, origin + 0.5f * (t + exit) * direction);
            float2 range   = cell_ranges[volumes.entries[volume_index].range_offset +
                                       cellIndexOf(volume_index, voxel)];
            bool   maximum = BLEND_MODE == BLEND_MAXIMUM_INTENSITY;
            float  reached = normalizeComponent(volume_index, volumes.entries[volume_index].primary_component,
                                                maximum ? range.x : range.y);
            if (range.x <= range.y && ((maximum && reached > bound) || (!maximum && reached < bound)))
            {
                Page page = pageAt(volume_index, brickOf(volume_index, voxel));
                if ((page.flags & PAGE_RESIDENT) != 0u)
                    bound = reached;
            }
        }
        t = exit + max(1.0e-6f, abs(exit) * 1.0e-5f);
    }
    return bound;
}

//------------------------------------------------------------------------------
// Shading
//------------------------------------------------------------------------------

VolumeLight volumeLight(Light light)
{
    VolumeLight l = VolumeLight();
    l.ambient     = light.ambient;
    l.coneAngle   = light.cone_angle;
    l.diffuse     = light.diffuse;
    l.exponent    = light.exponent;
    l.specular    = light.specular;
    l.positional  = light.positional != 0u;
    l.direction   = light.direction;
    l.position    = light.position;
    l.attenuation = light.attenuation;
    return l;
}

// The surface model, in which the gradient stands in for the normal of a surface.
float3 shadeSurface(uint volume_index, float3 color, float3 tex_coord, float3 gradient)
{
    VolumeMaterial m = VolumeMaterial();
    m.ambient        = volumes.entries[volume_index].ambient;
    m.diffuse        = volumes.entries[volume_index].diffuse;
    m.specular       = volumes.entries[volume_index].specular;
    m.specularPower  = volumes.entries[volume_index].specular_power;
    if (length(gradient) < 1.0e-6f)
        return m.ambient * color;

    bool   two_sided = passHas(FLAG_TWO_SIDED_LIGHTING);
    float3 extent    = max(volumes.entries[volume_index].dims - float3(1.f), float3(1.f));
    float3 normal    = gradientNormal(volumes.entries[volume_index].inv_volume_matrix, gradient, extent);
    float3 world     = mul(volumes.entries[volume_index].volume_matrix, float4(tex_coord, 1.f)).xyz;
    float3 view      = normalize(globals.camera_position - world);

    if (passHas(FLAG_DEFAULT_LIGHTING))
        return shadeHeadlight(m, color, normal, view, volumeLight(globals.lights[0]), two_sided);

    LightSums sums = LightSums();
    for (uint i = 0u; i < globals.num_lights; i++)
        accumulateLight(sums, volumeLight(globals.lights[i]), normal, view, world, m.specularPower,
                        two_sided);
    return shadeLights(m, color, sums);
}

static const uint  LIGHTS_PER_SLAB = 4u;
static const uint  SCATTERING_OCTAVES = 4u;
// What the strengths of that many add up to, 1 + 1/2 + 1/4 + 1/8. Adding them up in the loop and
// dividing by the sum is the same, but Slang folds that division while it still takes the sum for
// the zero it starts as, which a host that traps floating point exceptions does not survive.
static const float SCATTERING_STRENGTHS = 1.875f;
static const float SPENT_OPTICAL_DEPTH = 60.f;
// The last slice and a half of the way to a sample is closer to it than the light volume can
// tell apart, so it is gone over again for the sample itself, in this many steps.
static const uint  NEAR_LIGHT_SAMPLES = 3u;
static const float NEAR_LIGHT_SLICES = 1.5f;
static const float SPENT_LIGHT = 0.002f;
// A light in among the volumes has some of them beside it and behind it, where its light volume
// does not look. The rest of the way to a sample there is gone over in this many steps.
static const uint  FAR_LIGHT_SAMPLES = 8u;
// What lightReaching answers where the light volume of a light does not look.
static const float LIGHT_NOT_FOLLOWED = -1.f;

// What the march knows of the ray a sample is on: the way it goes, away from the eye, and how
// much of it is left when it gets to the sample.
struct Ray
{
    float3 direction;
    float  seen;
};

// How much of the way to a sample from the given light the march follows itself, before a reach
// or the light cuts it short. The light pass leaves that much out of what it stores.
float nearLight(uint index)
{
    return max(NEAR_LIGHT_SLICES * globals.light_volumes[index].slice_length, globals.near_light_least);
}

// How much of the given light reaches a point of the world, from none of it to all of it.
float lightReaching(uint index, float3 world)
{
    float4 l = mul(globals.light_volumes[index].world_to_light, float4(world, 1.f));
    if (l.w <= 0.f)
        return LIGHT_NOT_FOLLOWED;
    float2 uv = l.xy / l.w;
    if (any(uv < float2(0.f)) || any(uv > float2(1.f)))
        return LIGHT_NOT_FOLLOWED;
    uint width, height, depth;
    light_volume.GetDimensions(width, height, depth);
    float slices = globals.light_volume_slices;
    float at     = l.z * slices;
    // Nearer the light than its slab begins. Nothing is there to stand in the way, unless the light
    // is in among the volumes.
    if (at <= 0.f && globals.light_volumes[index].among != 0.f)
        return LIGHT_NOT_FOLLOWED;
    float slice    = clamp(at, 0.5f, slices - 0.5f);
    float slab     = float(index / LIGHTS_PER_SLAB);
    float reaching = light_volume
        .SampleLevel(transfer_function_sampler, float3(uv, (slab * slices + slice) / float(depth)), 0.f)
        [index % LIGHTS_PER_SLAB];
    // The first slice holds what gets to the middle of it, and all of the light gets to where the
    // slab begins.
    return lerp(1.f, reaching, clamp(2.f * at, 0.f, 1.f));
}

// The volumetric model, blended with the surface model's `lit` as vtkVolumeShaderComposer has it.
// `hooked` is the sample as the types of a shader property see it, whose scatter() has a say in
// how much of each light the sample turns towards the eye. The volume is not taken from it: the
// types have had it to write to.
float3 scatter(uint volume_index, VolumeSample hooked, float3 lit, float3 color, float3 world, float steepness,
               float opacity, Ray ray)
{
    // Towards the eye, the way the ray came. A vector to the camera would turn with the sample
    // under a parallel projection, whose rays all go one way.
    float3 view      = -ray.direction;
    float3 scattered = float3(0.f);
    for (uint i = 0u; i < globals.num_lights; i++)
    {
        Light  light = globals.lights[i];
        // The way the light is going when it reaches the sample, and how far off it starts.
        float3 away  = light.direction;
        float  room  = FAR_AWAY;
        if (globals.light_volumes[i].radial != 0.f)
        {
            float3 from_origin = world - globals.light_volumes[i].origin;
            room               = length(from_origin);
            away               = from_origin / max(room, 1.0e-9f);
        }
        float attenuation = 1.f;
        if (light.positional != 0u)
        {
            float3 offset = world - light.position;
            float  far    = length(offset);
            attenuation   = 1.f / max(light.attenuation.x + light.attenuation.y * far +
                                          light.attenuation.z * far * far,
                                      1.0e-9f);
            if (light.cone_angle <= 90.f)
            {
                float cone_dot = dot(offset / max(far, 1.0e-9f), light.direction);
                attenuation    = cone_dot >= cos(radians(light.cone_angle))
                                     ? attenuation * pow(max(cone_dot, 0.f), light.exponent)
                                     : 0.f;
            }
        }

        // A sample does not shadow itself. vtkVolumeShaderComposer takes its first sample of what
        // stands in the way a step towards the light and has it stand for a step, so what counts
        // begins half a step off. The last of the way from there is followed here, and the light
        // volume says how much gets that far. Nothing counts from further off than the volume
        // reaches, or from the other side of the light.
        float first   = 0.5f * volumes.entries[volume_index].base_step;
        float slice   = globals.light_volumes[i].slice_length;
        float limit   = max(min(volumes.entries[volume_index].scattering_reach, room - first), 0.f);
        float near    = min(nearLight(i), limit);
        float through = 1.f;
        if (passHas(FLAG_SCATTER_ALONG_RAY))
        {
            // The light has come the way the ray has, through the samples the ray took before this one.
            through = ray.seen;
        }
        else
        {
            // There is no light volume when no reach ends beyond what is followed here.
            if (limit > near && globals.light_volume_slices > 0.f)
            {
                through = lightReaching(i, world - away * (first + near + 0.5f * slice));
                if (through == LIGHT_NOT_FOLLOWED)
                {
                    float span  = (limit - near) / float(FAR_LIGHT_SAMPLES);
                    float depth = 0.f;
                    for (uint j = 0u; j < FAR_LIGHT_SAMPLES; j++)
                        depth += opticalDepthAt(world - away * (first + near + (float(j) + 0.5f) * span), span);
                    through = exp(-depth);
                }
            }
            if (through > SPENT_LIGHT && near > 0.f)
            {
                // As many samples as it takes to have one every half a slice.
                uint  samples = clamp(uint(ceil(2.f * near / slice)), 1u, NEAR_LIGHT_SAMPLES);
                float span    = near / float(samples);
                float depth   = 0.f;
                for (uint j = 0u; j < samples; j++)
                    depth += opticalDepthAt(world - away * (first + (float(j) + 0.5f) * span), span);
                through *= exp(-depth);
            }
        }
        // SlangKit has Henyey and Greenstein's phase function, out of one rather than out of four
        // pi, and hands what it makes of each octave to scatter() with how much of the light gets
        // to the sample.
        float reaching = 0.f;
        float share    = 1.f;
        for (uint octave = 0u; octave < SCATTERING_OCTAVES; octave++)
        {
            VolumeScatter turned = volumeScatter(hooked, i, -away, view,
                                                 volumes.entries[volume_index].scattering_anisotropy * share);
            turned.order         = octave;
            turned.transmittance = through;
            reaching += share * scatterLight(hookBlock.hooks, turned);
            share *= 0.5f;
            through = sqrt(through);
        }
        scattered += (reaching / SCATTERING_STRENGTHS) * attenuation * volumes.entries[volume_index].diffuse *
                     light.diffuse * color;
        scattered += volumes.entries[volume_index].ambient * light.ambient;
    }

    float blend   = volumes.entries[volume_index].scattering_blend;
    float surface = exp(-2.f * blend * steepness * opacity);
    float share   = blend < 0.5f ? 2.f * blend * surface : 2.f * (1.f - blend) * surface + 2.f * blend - 1.f;
    return lerp(lit, scattered, clamp(share, 0.f, 1.f));
}

// What the lights make of a sample, which is `hooked` as the types of a shader property see it.
// `opacity` is the sample's own, which the volumetric model weighs the surface model by, and `ray`
// is what the march knows of the ray the sample is on.
float3 shadeSample(uint volume_index, VolumeSample hooked, float3 color, float3 tex_coord, float3 gradient,
                   float opacity, Ray ray)
{
    float3 lit = shadeSurface(volume_index, color, tex_coord, gradient);
    // The volumetric model is each mapper's own to ask for.
    if (!passHas(FLAG_SCATTERING) || volumes.entries[volume_index].scattering_blend <= 0.f)
        return lit;
    float3 world = mul(volumes.entries[volume_index].volume_matrix, float4(tex_coord, 1.f)).xyz;
    float3 slope = gradient / volumes.entries[volume_index].spacing;
    if (!volumeHas(volumes.entries[volume_index].flags, VOLUME_FLAG_NORMAL_FROM_OPACITY))
        slope *= volumes.entries[volume_index].scalar_range_scale[volumes.entries[volume_index].primary_component];
    return scatter(volume_index, hooked, lit, color, world, length(slope), opacity, ray);
}

//------------------------------------------------------------------------------
// Ray setup
//------------------------------------------------------------------------------

float2 applyClippingPlanes(uint volume_index, float3 origin, float3 direction, float2 range)
{
    float2 clipped = range;
    uint   count   = volumes.entries[volume_index].clip_plane_count;
    for (uint i = 0u; i < count; i++)
        clipped = clipToPlane(volumes.entries[volume_index].clip_planes[i], origin, direction, clipped);
    return clipped;
}

float isoValue(int index)
{
    if (index <= 0)
        return -FAR_AWAY;
    if (index > int(globals.num_iso_values))
        return FAR_AWAY;
    return globals.iso_values[index - 1].x;
}

int findIsoInterval(float value)
{
    int index = 0;
    for (uint i = 0u; i < globals.num_iso_values; i++)
    {
        if (value >= globals.iso_values[i].x)
            index = int(i) + 1;
    }
    return index;
}

//------------------------------------------------------------------------------
// Shader hooks
//------------------------------------------------------------------------------

VolumeSample hookSample(uint volume_index, float3 tex_coord, float t, float step)
{
    VolumeSample s = VolumeSample();
    s.volume       = volume_index;
    s.texCoord     = tex_coord;
    s.position     = mul(volumes.entries[volume_index].volume_matrix, float4(tex_coord, 1.f)).xyz;
    s.t            = t;
    s.step         = step;
    s.component    = volumes.entries[volume_index].primary_component;
    return s;
}

float hookOpacity(inout VolumeSample s, uint component, float normalized, float opacity)
{
    s.component  = component;
    s.normalized = normalized;
    s.opacity    = opacity;
    hookBlock.hooks.opacity(s);
    return s.opacity;
}

float4 classify(VolumeSample s, float normalized, Ray ray)
{
    uint volume_index = s.volume;
    uint component    = volumes.entries[volume_index].primary_component;
    uint flags        = volumes.entries[volume_index].flags;
    float value       = clamp(normalized, 0.f, 1.f);
    float opacity     = hookOpacity(s, component, value, opacityOf(volume_index, component, value));
    s.color           = colorOf(volume_index, component, value);
    if (opacity > 0.f)
    {
        bool   shades = volumeHas(flags, VOLUME_FLAG_SHADE);
        float3 normal = float3(0.f);
        if (shades)
        {
            int3 brick = int3(floor(voxelOf(volume_index, s.texCoord) / volumes.entries[volume_index].brick_size));
            Page page  = pageAt(volume_index, brick);
            if (volumeHas(flags, VOLUME_FLAG_NORMAL_FROM_OPACITY))
            {
                normal = computeOpacityGradient(volume_index, s.texCoord, brick, page);
            }
            else
            {
                s.gradient = computeGradient(volume_index, s.texCoord, brick, page);
                normal     = s.gradient;
            }
        }
        hookBlock.hooks.color(s);
        if (shades)
            s.color = shadeSample(volume_index, s, s.color, s.texCoord, normal, opacity, ray);
        hookBlock.hooks.lit(s);
    }
    return float4(s.color, opacity);
}

float4 finalColor(float3 color, float alpha)
{
    return float4(color * globals.final_color_scale + float3(globals.final_color_bias * alpha), alpha);
}

//------------------------------------------------------------------------------
// The first volume, as SlangKit's ray march sees it
//------------------------------------------------------------------------------

struct BrickCursor
{
    float3 voxel;
    int3   brick;
    Page   page;
};

struct FirstVolumeSampler : IVolumeSampler
{
    typealias Cursor = BrickCursor;

    VolumeGrid grid() { return gridOf(0u); }

    override float blockSize() { return WHOLE_VOLUME != 0u ? 0.f : volumes.entries[0].brick_size; }

    BrickCursor locate(float3 tex_coord)
    {
        BrickCursor c;
        c.voxel = voxelOf(0u, tex_coord);
        c.brick = brickOf(0u, c.voxel);
        c.page  = pageAt(0u, c.brick);
        return c;
    }

    override bool present(BrickCursor c) { return (c.page.flags & PAGE_RESIDENT) != 0u; }

    float4 sample(BrickCursor c) { return sampleBrick(0u, c.voxel, c.brick, c.page); }

    override float4 sampleNear(BrickCursor c, float3 tex_coord)
    {
        return sampleBeside(0u, tex_coord, c.brick, c.page);
    }

    override float3 gradient(BrickCursor c, float3 tex_coord, uint component)
    {
        return computeGradient(0u, tex_coord, c.brick, c.page);
    }
};

struct FirstVolumeTransfer : ITransferFunction
{
    float normalize(uint component, float value) { return normalizeComponent(0u, component, value); }

    float opacity(uint component, float normalized) { return opacityOf(0u, component, normalized); }

    float3 color(uint component, float normalized) { return colorOf(0u, component, normalized); }

    override bool hasGradientOpacity()
    {
        return volumeHas(volumes.entries[0].flags, VOLUME_FLAG_GRADIENT_OPACITY);
    }

    override float gradientOpacity(uint component, float magnitude)
    {
        return gradientOpacityAt(0u, component, magnitude);
    }
};

struct FirstVolumeCells : IMacrocells
{
    float cellSize() { return volumes.entries[0].cell_size; }

    float2 cell(float3 voxel) { return cellAt(0u, voxel); }

    float2 range(float3 voxel) { return cellRangeAt(0u, voxel); }
};

struct FirstVolumeHooks : IVolumeHooks
{
    override bool hides()
    {
        return volumeHas(volumes.entries[0].flags, VOLUME_FLAG_MASKED | VOLUME_FLAG_CROPPING);
    }

    override bool hidden(float3 tex_coord) { return cropped(0u, tex_coord) || masked(0u, tex_coord); }

    override bool shades() { return volumeHas(volumes.entries[0].flags, VOLUME_FLAG_SHADE); }

    // Without how much the ray has been through, which marchVolume() does not hand its shading,
    // so a pass that scatters does not go through it.
    override float3 shade(float3 color, float3 tex_coord, float3 gradient)
    {
        return shadeSurface(0u, color, tex_coord, gradient);
    }

    override uint isoValueCount() { return globals.num_iso_values; }

    override float isoValue(uint i) { return globals.iso_values[i].x; }
};

bool marchesAsOne()
{
    uint flags = volumes.entries[0].flags;
    return VOLUME_COUNT == 1u && BLEND_MODE != BLEND_SLICE && !passHas(FLAG_PER_VOLUME_BLEND) &&
           !passHas(FLAG_SCATTERING) && componentCount(volumes.entries[0].num_components) == 1u &&
           volumeHas(flags, VOLUME_FLAG_INDEPENDENT_COMPONENTS) &&
           !volumeHas(flags, VOLUME_FLAG_TRANSFER_2D | VOLUME_FLAG_LABEL_MAP);
}

//------------------------------------------------------------------------------
// Fragment stage
//------------------------------------------------------------------------------

struct RayState
{
    float3 color;
    float  alpha;
    float  value;
    uint   value_volume;
    float  count;
};

struct FragmentOutput
{
    float4 color : SV_Target0;
#ifdef VTK_RENDER_TO_IMAGE
    float4 first_hit_depth : SV_Target1;
#else
    uint4 ids : SV_Target1;
#endif
};

float firstHitDepth(float3 near_point, float3 direction, float t, bool hit)
{
    if (!hit)
        return 1.f;
    float4 clip = mul(globals.view_projection, float4(near_point + t * direction, 1.f));
    return clamp(clip.z / clip.w, 0.f, 1.f);
}

uint4 selectionIds(uint volume_index, float3 tex_coord, bool hit)
{
    if (!hit)
        return uint4(0u);
    float3 dims   = max(volumes.entries[volume_index].dims, float3(1.f));
    uint3  voxel  = uint3(clamp(voxelOf(volume_index, tex_coord), float3(0.f), dims - float3(1.f)));
    uint3  extent = uint3(dims);
    uint   cell   = voxel.z * extent.y * extent.x + voxel.y * extent.x + voxel.x;
    return uint4(cell + 1u, volumes.entries[volume_index].prop_id + 1u, 1u, 1u);
}

void writeSecondOutput(inout FragmentOutput output, float3 near_point, float3 ray_direction,
                       uint seen_volume, float3 seen_coord, float seen_t, bool seen_any,
                       uint id_volume, float3 id_coord, bool id_found)
{
#ifdef VTK_RENDER_TO_IMAGE
    output.first_hit_depth =
        float4(firstHitDepth(near_point, ray_direction, seen_t, seen_any), 0.f, 0.f, 1.f);
#else
    output.ids = selectionIds(id_found ? id_volume : seen_volume, id_found ? id_coord : seen_coord,
                              id_found || seen_any);
#endif
}

[shader("fragment")]
FragmentOutput fragmentMain(float4 frag_coord : SV_Position)
{
    // From version 3 marchVolume() finds an isosurface only between samples that clip() keeps, and
    // its revision 1 has the scatter() hook. The coordinator asks the same of the module when this
    // program fails to compile.
    static_assert(kVolumeInterfaceVersion == 3 && kVolumeInterfaceRevision >= 1,
                  "written for slangkit_volume 3.1");
    uint   id_volume   = 0u;
    float3 id_coord    = float3(0.f);
    float  id_t        = 0.f;
    bool   id_found    = false;
    uint   seen_volume = 0u;
    float3 seen_coord  = float3(0.f);
    float  seen_t      = 0.f;
    bool   seen_any    = false;
    float4 viewport    = globals.viewport;
    float2 ndc = float2((frag_coord.x - viewport.x) / viewport.z * 2.f - 1.f,
                        1.f - (frag_coord.y - viewport.y) / viewport.w * 2.f);

    float3 near_point    = unproject(globals.inv_view_projection, ndc, 0.f);
    float3 far_point     = unproject(globals.inv_view_projection, ndc, 1.f);
    float3 ray_direction = normalize(far_point - near_point);

    float t_limit = distance(near_point, far_point);
    if (passHas(FLAG_HAS_DEPTH))
    {
        float depth = opaque_depth.Load(int3(int2(frag_coord.xy), 0));
        if (depth < 1.f)
            t_limit = min(t_limit, dot(unproject(globals.inv_view_projection, ndc, depth) - near_point,
                                       ray_direction));
    }
    if (t_limit <= 0.f)
        discard;

    float  t_near_of[MAX_VOLUMES];
    float  t_far_of[MAX_VOLUMES];
    float3 origin_of[MAX_VOLUMES];
    float3 direction_of[MAX_VOLUMES];
    uint   taken[MAX_VOLUMES];
    int    iso_interval[MAX_VOLUMES];
    uint   iso_seen[MAX_VOLUMES];
    float3 voxel_of[MAX_VOLUMES];
    int3   brick_of[MAX_VOLUMES];
    Page   page_of[MAX_VOLUMES];
    for (uint i = 0u; i < MAX_VOLUMES; i++)
    {
        t_near_of[i]    = 0.f;
        t_far_of[i]     = 0.f;
        origin_of[i]    = float3(0.f);
        direction_of[i] = float3(0.f);
        taken[i]        = 0u;
        iso_interval[i] = 0;
        iso_seen[i]     = 0u;
        voxel_of[i]     = float3(0.f);
        brick_of[i]     = int3(0);
        page_of[i].slot  = 0u;
        page_of[i].flags = 0u;
    }

    float t_first = FAR_AWAY;
    float t_last  = 0.f;

    for (uint i = 0u; i < VOLUME_COUNT; i++)
    {
        float3 origin    = mul(volumes.entries[i].inv_volume_matrix, float4(near_point, 1.f)).xyz;
        float3 direction = mul(volumes.entries[i].inv_volume_matrix, float4(ray_direction, 0.f)).xyz;
        origin_of[i]     = origin;
        direction_of[i]  = direction;

        float2 span = intersectUnitBox(origin, direction);
        span        = applyClippingPlanes(i, near_point, ray_direction, span);
        span.x      = max(span.x, 0.f);
        span.y      = min(span.y, t_limit);

        if (span.x < span.y)
        {
            t_near_of[i] = span.x;
            t_far_of[i]  = span.y;
            t_first      = min(t_first, span.x);
            t_last       = max(t_last, span.y);
        }
        else
        {
            t_near_of[i] = FAR_AWAY;
            t_far_of[i]  = 0.f;
        }
    }

    if (t_first >= t_last)
        discard;

    FragmentOutput output;

    if (BLEND_MODE == BLEND_SLICE)
    {
        float3 slice_color = float3(0.f);
        float  slice_alpha = 0.f;

        for (uint pass_index = 0u; pass_index < VOLUME_COUNT; pass_index++)
        {
            float nearest = FAR_AWAY;
            uint  chosen  = VOLUME_COUNT;
            for (uint i = 0u; i < VOLUME_COUNT; i++)
            {
                if (taken[i] != 0u)
                    continue;
                float4 plane       = volumes.entries[i].slice_plane;
                float  denominator = dot(plane.xyz, ray_direction);
                if (abs(denominator) < 1.0e-9f)
                    continue;
                float hit = -(dot(plane.xyz, near_point) + plane.w) / denominator;
                if (hit < t_near_of[i] || hit > t_far_of[i] || hit >= nearest)
                    continue;
                nearest = hit;
                chosen  = i;
            }
            if (chosen >= VOLUME_COUNT)
                break;
            taken[chosen] = 1u;

            float3 tex_coord = origin_of[chosen] + nearest * direction_of[chosen];
            if ((pageOf(chosen, tex_coord).flags & PAGE_RESIDENT) == 0u || cropped(chosen, tex_coord) ||
                masked(chosen, tex_coord))
                continue;
            VolumeSample hooked = hookSample(chosen, tex_coord, nearest, 0.f);
            if (!hookBlock.hooks.clip(hooked))
                continue;
            hooked.values     = sampleVector(chosen, tex_coord);
            float  scalar     = hooked.values[volumes.entries[chosen].primary_component];
            float  normalized = normalizeComponent(chosen, volumes.entries[chosen].primary_component, scalar);
            float4 s          = classify(hooked, normalized, Ray(ray_direction, 1.f - slice_alpha));
            compositeFrontToBack(slice_color, slice_alpha, s.rgb, s.a);
            if (!seen_any)
            {
                seen_volume = chosen;
                seen_coord  = tex_coord;
                seen_t      = nearest;
                seen_any    = true;
            }
            if (!id_found && slice_alpha > ID_OPACITY_THRESHOLD)
            {
                id_volume = chosen;
                id_coord  = tex_coord;
                id_t      = nearest;
                id_found  = true;
            }
        }

        if (slice_alpha <= 0.f)
            discard;
        VolumeResult slice    = VolumeResult();
        slice.color           = float4(min(slice_color, float3(1.f)), min(slice_alpha, 1.f));
        slice.covered         = true;
        slice.hit             = seen_any;
        slice.tHit            = seen_t;
        slice.texCoordHit     = seen_coord;
        slice.visible         = id_found;
        slice.tVisible        = id_t;
        slice.texCoordVisible = id_coord;
        hookBlock.hooks.output(slice);
        output.color = finalColor(slice.color.rgb, slice.color.a);
        writeSecondOutput(output, near_point, ray_direction, seen_volume, seen_coord, seen_t, seen_any,
                          id_volume, id_coord, id_found);
        return output;
    }

    RayState state;
    state.color        = float3(0.f);
    state.alpha        = 0.f;
    state.value        = BLEND_MODE == BLEND_MINIMUM_INTENSITY ? FAR_AWAY : -FAR_AWAY;
    state.value_volume = 0u;
    state.count        = 0.f;

    bool  adaptive     = passHas(FLAG_ADAPTIVE);
    bool  compositing  = BLEND_MODE == BLEND_COMPOSITE;
    bool  skip_empty   = compositing && passHas(FLAG_SKIP_EMPTY);
    bool  skip_settled = !adaptive && passHas(FLAG_SKIP_EMPTY) && !passHas(FLAG_PER_VOLUME_BLEND) &&
                        !HOOKS_SELECTED &&
                        (BLEND_MODE == BLEND_MAXIMUM_INTENSITY || BLEND_MODE == BLEND_MINIMUM_INTENSITY);
    bool  isosurface   = BLEND_MODE == BLEND_ISOSURFACE;
    float jitter       = passHas(FLAG_JITTER) ? jitterHash(frag_coord.xy) * globals.jitter_scale : 0.f;

    if (marchesAsOne())
    {
        uint        flags = volumes.entries[0].flags;
        VolumeRay   ray   = VolumeRay();
        ray.origin        = origin_of[0];
        ray.direction     = direction_of[0];
        ray.tNear         = t_near_of[0];
        ray.tFar          = t_far_of[0];
        VolumeMarch m     = VolumeMarch();
        m.blendMode       = BLEND_MODE;
        m.component       = volumes.entries[0].primary_component;
        m.baseStep        = volumes.entries[0].base_step;
        m.unitDistance    = volumes.entries[0].opacity_unit_distance;
        m.maxOpacity      = 0.9999f;
        m.maxSteps        = globals.max_steps;
        m.jitter          = jitter;
        m.adaptive        = adaptive;
        m.minStepFactor   = globals.min_step_factor;
        m.maxStepFactor   = globals.max_step_factor;
        m.skipEmpty       = passHas(FLAG_SKIP_EMPTY) && (compositing || !HOOKS_SELECTED);
        m.emptyThreshold  = globals.empty_threshold;
        m.normalFromOpacity = volumeHas(flags, VOLUME_FLAG_NORMAL_FROM_OPACITY);
        m.averageMinimum  = globals.average_range_minimum;
        m.averageMaximum  = globals.average_range_maximum;
        m.textureToWorld  = volumes.entries[0].volume_matrix;
        VolumeResult r = marchVolume(FirstVolumeSampler(), FirstVolumeTransfer(), FirstVolumeCells(),
                                     FirstVolumeHooks(), hookBlock.hooks, ray, m);
        seen_any    = r.hit;
        seen_t      = r.tHit;
        seen_coord  = r.texCoordHit;
        id_found    = r.visible;
        id_t        = r.tVisible;
        id_coord    = r.texCoordVisible;
        state.color = r.color.rgb;
        state.alpha = r.color.a;
        if (!compositing && !isosurface && !r.covered)
            discard;
    }
    else
    {
        float coarsest = (t_last - t_first) / float(max(globals.max_steps, 2u) - 1u);
        float t        = t_first + jitter;

        float bound = state.value;
        if (skip_settled)
        {
            float widest = coarsest;
            for (uint i = 0u; i < VOLUME_COUNT; i++)
                widest = max(widest, volumes.entries[i].base_step);
            for (uint i = 0u; i < VOLUME_COUNT; i++)
                bound = volumeProjectionBound(i, origin_of[i], direction_of[i], max(t_first, t_near_of[i]),
                                              min(t_last, t_far_of[i]), 2.f * widest, bound);
        }

        uint steps = 0u;
        while (t < t_last && steps < globals.max_steps)
        {
            steps++;

            float step      = FAR_AWAY;
            float skip_to   = FAR_AWAY;
            float pace      = FAR_AWAY;
            bool  occupied  = false;
            bool  any_active = false;

            for (uint i = 0u; i < VOLUME_COUNT; i++)
            {
                page_of[i].flags = 0u;
                if (t < t_near_of[i])
                {
                    skip_to = min(skip_to, t_near_of[i]);
                    continue;
                }
                if (t >= t_far_of[i])
                    continue;
                any_active = true;

                float3 tex_coord = origin_of[i] + t * direction_of[i];
                float3 voxel     = voxelOf(i, tex_coord);
                int3   brick     = brickOf(i, voxel);
                Page   page      = pageAt(i, brick);
                voxel_of[i]      = voxel;
                brick_of[i]      = brick;
                page_of[i]       = page;
                if ((page.flags & PAGE_RESIDENT) == 0u)
                {
                    skip_to = min(skip_to, t + volumeBlockExit(i, origin_of[i], direction_of[i], t,
                                                               volumes.entries[i].brick_size));
                    if (!adaptive)
                        pace = min(pace, volumes.entries[i].base_step);
                    continue;
                }
                if (adaptive || skip_empty)
                {
                    float2 cell = cellAt(i, voxel);
                    if (skip_empty && cell.x <= globals.empty_threshold)
                    {
                        // A hook does not see the cell when another volume keeps the ray from
                        // skipping, as it does not when the ray skips it. The default types
                        // still sample it there, as the WGSL ray caster does.
                        if (HOOKS_SELECTED)
                            page_of[i].flags = 0u;
                        skip_to = min(skip_to, t + volumeBlockExit(i, origin_of[i], direction_of[i], t,
                                                                   volumes.entries[i].cell_size));
                        if (!adaptive)
                            pace = min(pace, volumes.entries[i].base_step);
                        continue;
                    }
                    occupied = true;
                    step     = min(step, adaptive ? adaptiveStep(volumes.entries[i].base_step, cell.y,
                                                                 globals.min_step_factor,
                                                                 globals.max_step_factor)
                                                  : volumes.entries[i].base_step);
                }
                else if (skip_settled && !volumeCellCanMove(i, voxel, state.value, bound))
                {
                    skip_to = min(skip_to, t + volumeBlockExit(i, origin_of[i], direction_of[i], t,
                                                               volumes.entries[i].cell_size));
                    pace = min(pace, volumes.entries[i].base_step);
                    continue;
                }
                else
                {
                    occupied = true;
                    step     = min(step, volumes.entries[i].base_step);
                }
            }

            step = max(min(step, pace), coarsest);

            if (!occupied)
            {
                if (!any_active && skip_to >= FAR_AWAY)
                    break;
                if (pace < FAR_AWAY && skip_to < FAR_AWAY)
                {
                    t = advancePast(t, skip_to, pace, coarsest);
                    continue;
                }
                t = advancePast(t, skip_to, FAR_AWAY, coarsest);
                continue;
            }

            float3 weighted_color = float3(0.f);
            float  weight_sum     = 0.f;
            float  transmittance  = 1.f;
            float  step_opacity   = 0.f;
            uint   step_volume    = 0u;
            float3 step_coord     = float3(0.f);

            for (uint i = 0u; i < VOLUME_COUNT; i++)
            {
                if ((page_of[i].flags & PAGE_RESIDENT) == 0u)
                    continue;

                float3 tex_coord = origin_of[i] + t * direction_of[i];
                if (cropped(i, tex_coord) || masked(i, tex_coord))
                    continue;
                VolumeSample hooked = hookSample(i, tex_coord, t, step);
                if (!hookBlock.hooks.clip(hooked))
                {
                    // An isosurface is found between two samples that are both kept.
                    iso_seen[i] = 0u;
                    continue;
                }
                uint   flags      = volumes.entries[i].flags;
                uint   components = componentCount(volumes.entries[i].num_components);
                float4 values     = sampleBrick(i, voxel_of[i], brick_of[i], page_of[i]);
                uint   primary    = volumes.entries[i].primary_component;
                float  scalar     = values[primary];
                float  normalized = normalizeComponent(i, primary, scalar);
                hooked.values     = values;
                hooked.normalized = normalized;

                if (isosurface)
                {
                    if (iso_seen[i] == 0u)
                    {
                        iso_interval[i] = findIsoInterval(scalar);
                        iso_seen[i]     = 1u;
                        continue;
                    }
                    float crossing = 0.f;
                    bool  crossed  = false;
                    int   interval = clamp(iso_interval[i], 0, int(globals.num_iso_values));
                    if (scalar < isoValue(interval))
                    {
                        crossing = isoValue(interval);
                        interval -= 1;
                        crossed = true;
                    }
                    if (scalar > isoValue(interval + 1))
                    {
                        crossing = isoValue(interval + 1);
                        interval += 1;
                        crossed = true;
                    }
                    iso_interval[i] = interval;
                    if (crossed)
                    {
                        float4 s = classify(hooked, normalizeComponent(i, primary, crossing),
                                            Ray(ray_direction, 1.f - state.alpha));
                        compositeFrontToBack(state.color, state.alpha, s.rgb, s.a);
                    }
                    continue;
                }

                if (!compositing)
                {
                    uint volume_blend_mode =
                        passHas(FLAG_PER_VOLUME_BLEND) ? volumes.entries[i].blend_mode : BLEND_MODE;
                    if (volume_blend_mode == BLEND_MAXIMUM_INTENSITY)
                    {
                        if (normalized > state.value)
                        {
                            state.value        = normalized;
                            state.value_volume = i;
                        }
                    }
                    else if (volume_blend_mode == BLEND_MINIMUM_INTENSITY)
                    {
                        if (normalized < state.value)
                        {
                            state.value        = normalized;
                            state.value_volume = i;
                        }
                    }
                    else
                    {
                        if (volume_blend_mode == BLEND_AVERAGE_INTENSITY &&
                            (scalar < globals.average_range_minimum ||
                             scalar > globals.average_range_maximum))
                            continue;
                        if (state.count == 0.f)
                            state.value = 0.f;
                        if (volumeHas(flags, VOLUME_FLAG_INDEPENDENT_COMPONENTS) && components > 1u)
                        {
                            float sum = 0.f;
                            for (uint c = 0u; c < components; c++)
                            {
                                float value = normalizeComponent(i, c, values[c]);
                                sum += opacityOf(i, c, value) * value * volumes.entries[i].component_weights[c];
                            }
                            state.value += sum;
                        }
                        else
                        {
                            state.value += opacityOf(i, primary, normalized) * normalized;
                        }
                        state.count += 1.f;
                    }
                    continue;
                }

                float3 gradient         = float3(0.f);
                float3 shading_gradient = float3(0.f);
                bool   wants_gradient   = volumeHas(flags, VOLUME_FLAG_SHADE | VOLUME_FLAG_GRADIENT_OPACITY);
                bool   gradient_can_wait =
                    !volumeHas(flags, VOLUME_FLAG_TRANSFER_2D | VOLUME_FLAG_LABEL_MAP) &&
                    (!volumeHas(flags, VOLUME_FLAG_INDEPENDENT_COMPONENTS) || components == 1u);
                if (wants_gradient && !gradient_can_wait)
                {
                    gradient         = computeGradient(i, tex_coord, brick_of[i], page_of[i]);
                    shading_gradient = gradient;
                    if (volumeHas(flags, VOLUME_FLAG_NORMAL_FROM_OPACITY))
                        shading_gradient = computeOpacityGradient(i, tex_coord, brick_of[i], page_of[i]);
                }

                float3 color   = float3(0.f);
                float  opacity = 0.f;
                float  unit    = volumes.entries[i].opacity_unit_distance;
                float3 spacing = volumes.entries[i].spacing;

                if (volumeHas(flags, VOLUME_FLAG_TRANSFER_2D))
                {
                    float y = 0.f;
                    if (volumeHas(flags, VOLUME_FLAG_TRANSFER_2D_Y_AXIS_ARRAY))
                        y = normalizeComponent(i, 1u, values[1]);
                    else
                        y = (gradientMagnitude(gradient, spacing) - volumes.entries[i].gradient_opacity_min[primary]) *
                            volumes.entries[i].gradient_opacity_scale[primary];
                    float4 s = transfer2DAt(i, primary, normalized, y);
                    color    = s.rgb;
                    opacity  = hookOpacity(hooked, primary, normalized, s.a);
                }
                else if (!volumeHas(flags, VOLUME_FLAG_INDEPENDENT_COMPONENTS))
                {
                    uint  last       = components - 1u;
                    float last_value = normalizeComponent(i, last, values[last]);
                    opacity = hookOpacity(hooked, last, last_value, opacityOf(i, last, last_value));
                    if (components == 2u)
                        color = colorOf(i, 0u, normalizeComponent(i, 0u, values[0]));
                    else
                        color = float3(normalizeComponent(i, 0u, values[0]), normalizeComponent(i, 1u, values[1]),
                                       normalizeComponent(i, 2u, values[2]));
                    if (opacity > 0.f)
                    {
                        if (wants_gradient)
                        {
                            gradient         = computeGradient(i, tex_coord, brick_of[i], page_of[i]);
                            shading_gradient = gradient;
                            if (volumeHas(flags, VOLUME_FLAG_NORMAL_FROM_OPACITY))
                                shading_gradient = computeOpacityGradient(i, tex_coord, brick_of[i], page_of[i]);
                        }
                        opacity = correctOpacity(opacity, step, unit, 0.9999f) *
                                  gradientOpacityOf(i, last, gradient, spacing);
                    }
                }
                else if (components == 1u)
                {
                    opacity = hookOpacity(hooked, 0u, normalized, opacityOf(i, 0u, normalized));
                    color   = colorOf(i, 0u, normalized);
                    if (opacity > 0.f)
                    {
                        if (wants_gradient)
                        {
                            gradient         = computeGradient(i, tex_coord, brick_of[i], page_of[i]);
                            shading_gradient = gradient;
                            if (volumeHas(flags, VOLUME_FLAG_NORMAL_FROM_OPACITY))
                                shading_gradient = computeOpacityGradient(i, tex_coord, brick_of[i], page_of[i]);
                        }
                        opacity = correctOpacity(opacity, step, unit, 0.9999f) *
                                  gradientOpacityOf(i, 0u, gradient, spacing);
                    }
                }
                else
                {
                    float3 weighted = float3(0.f);
                    float  total    = 0.f;
                    float4 alphas   = float4(0.f);
                    for (uint c = 0u; c < components; c++)
                    {
                        float value             = normalizeComponent(i, c, values[c]);
                        float component_opacity = hookOpacity(hooked, c, value, opacityOf(i, c, value));
                        if (component_opacity > 0.f)
                            component_opacity = correctOpacity(component_opacity, step, unit, 0.9999f) *
                                                gradientOpacityOf(i, c, gradient, spacing);
                        alphas[c] = component_opacity;
                        total += component_opacity * volumes.entries[i].component_weights[c];
                    }
                    if (total > 0.f)
                    {
                        for (uint c = 0u; c < components; c++)
                        {
                            float weight = volumes.entries[i].component_weights[c];
                            if (weight <= 0.f)
                                continue;
                            float value = normalizeComponent(i, c, values[c]);
                            weighted += colorOf(i, c, value) * alphas[c] * weight;
                            opacity += alphas[c] * alphas[c] / total;
                        }
                        color = weighted / max(opacity, 1.0e-6f);
                    }
                }

                if (volumeHas(flags, VOLUME_FLAG_LABEL_MAP))
                {
                    uint label = labelAt(i, tex_coord);
                    if (label > 0u)
                    {
                        float4 labelled      = labelTransferAt(i, label, normalized);
                        float  label_opacity = labelled.a;
                        if (label_opacity > 0.f)
                            label_opacity = correctOpacity(label_opacity, step, unit, 0.9999f) *
                                            gradientOpacityOf(i, primary, gradient, spacing);
                        color   = lerp(color, labelled.rgb, volumes.entries[i].mask_blend_factor);
                        opacity = lerp(opacity, label_opacity, volumes.entries[i].mask_blend_factor);
                    }
                }

                if (opacity <= 0.f)
                    continue;
                opacity = clamp(opacity, 0.f, 1.f);

                hooked.component  = primary;
                hooked.normalized = normalized;
                hooked.gradient   = gradient;
                hooked.color      = color;
                hooked.opacity    = opacity;
                hookBlock.hooks.color(hooked);
                if (volumeHas(flags, VOLUME_FLAG_SHADE))
                    hooked.color = shadeSample(i, hooked, hooked.color, tex_coord, shading_gradient, opacity,
                                               Ray(ray_direction, 1.f - state.alpha));
                hookBlock.hooks.lit(hooked);
                float3 sample_color = hooked.color;

                if (!seen_any)
                {
                    seen_volume = i;
                    seen_coord  = tex_coord;
                    seen_t      = t;
                    seen_any    = true;
                }
                if (opacity > step_opacity)
                {
                    step_opacity = opacity;
                    step_volume  = i;
                    step_coord   = tex_coord;
                }

                weighted_color += opacity * sample_color;
                weight_sum += opacity;
                transmittance *= 1.f - opacity;
            }

            if (weight_sum > 0.f)
            {
                compositeFrontToBack(state.color, state.alpha, weighted_color / weight_sum,
                                     1.f - transmittance);
                if (!id_found && state.alpha > ID_OPACITY_THRESHOLD)
                {
                    id_volume = step_volume;
                    id_coord  = step_coord;
                    id_t      = t;
                    id_found  = true;
                }
                if (state.alpha >= 0.99f)
                    break;
            }

            t += step;
        }

        if (!compositing && !isosurface)
        {
            if (BLEND_MODE == BLEND_MAXIMUM_INTENSITY || BLEND_MODE == BLEND_MINIMUM_INTENSITY)
            {
                if (state.value <= -FAR_AWAY || state.value >= FAR_AWAY)
                    discard;
                uint index = state.value_volume;
                if (!id_found)
                {
                    id_volume = index;
                    id_coord  = seen_coord;
                    id_found  = seen_any;
                }
                uint  component = volumes.entries[index].primary_component;
                float value     = clamp(state.value, 0.f, 1.f);
                float alpha     = opacityOf(index, component, value);
                state.color     = colorOf(index, component, value) * alpha;
                state.alpha     = alpha;
            }
            else
            {
                if (state.count == 0.f)
                    discard;
                if (BLEND_MODE == BLEND_AVERAGE_INTENSITY)
                    state.value /= state.count;
                state.color = float3(clamp(state.value, 0.f, 1.f));
                state.alpha = 1.f;
            }
        }
        else
        {
            state.color = min(state.color, float3(1.f));
            state.alpha = min(state.alpha, 1.f);
        }

        // A projection that gets here kept a value. Compositing and isosurfaces cover a ray once a
        // sample shows on it, as marchVolume() has it.
        VolumeResult r    = VolumeResult();
        r.color           = float4(state.color, state.alpha);
        r.covered         = (!compositing && !isosurface) || state.alpha > 0.f || seen_any;
        r.hit             = seen_any;
        r.tHit            = seen_t;
        r.texCoordHit     = seen_coord;
        r.visible         = id_found;
        r.tVisible        = id_t;
        r.texCoordVisible = id_coord;
        if (r.covered)
            hookBlock.hooks.output(r);
        state.color = r.color.rgb;
        state.alpha = r.color.a;
    }

    if (!seen_any && passHas(FLAG_CLAMP_DEPTH_TO_BACKFACE) && t_last > 0.f)
    {
        seen_t   = t_last;
        seen_any = true;
    }

    if (state.alpha <= 0.f && !seen_any)
        discard;

    output.color = finalColor(state.color, state.alpha);
    writeSecondOutput(output, near_point, ray_direction, seen_volume, seen_coord, seen_t, seen_any,
                      id_volume, id_coord, id_found);
    return output;
}

//------------------------------------------------------------------------------
// Light pass
//------------------------------------------------------------------------------

// Fills the light volume, as in the WGSL, and follows the last of the way to a sample for the
// march through opticalDepthAt(). What casts a shadow is what the march would draw, so
// the selected hooks are asked the same two questions of every sample: clip() whether it is
// there and opacity() how much it takes. Their sample is the one the march would hand them at
// that point, but for its step, which is the light pass's own.

static const uint MAX_LIGHT_SAMPLES = 4u;

float3 lightVolumePoint(uint index, float2 uv, float w)
{
    float2 range = globals.light_volumes[index].depth_range;
    float  depth = lerp(range.x, range.y, w);
    return mul(globals.light_volumes[index].light_to_world, float4(uv * depth, w, depth)).xyz;
}

// How far along the ray of the camera that goes through it a point of the world is.
float viewDistance(float3 world)
{
    float4 clip = mul(globals.view_projection, float4(world, 1.f));
    if (clip.w <= 0.f)
        return 0.f;
    return distance(unproject(globals.inv_view_projection, clip.xy / clip.w, 0.f), world);
}

// The opacity one volume gives a sample that spans `span` of the world, as the march works it
// out for a sample of its own, without the colour.
float shadowOpacity(inout VolumeSample hooked, uint i, float3 voxel, int3 brick, Page page, float span)
{
    uint   flags      = volumes.entries[i].flags;
    uint   primary    = volumes.entries[i].primary_component;
    uint   components = componentCount(volumes.entries[i].num_components);
    float3 tex_coord  = hooked.texCoord;
    float4 values     = sampleBrick(i, voxel, brick, page);
    float  normalized = normalizeComponent(i, primary, values[primary]);
    float  unit       = volumes.entries[i].opacity_unit_distance;
    float3 spacing    = volumes.entries[i].spacing;
    hooked.values     = values;
    hooked.normalized = normalized;

    bool own_axis = volumeHas(flags, VOLUME_FLAG_TRANSFER_2D) &&
                    !volumeHas(flags, VOLUME_FLAG_TRANSFER_2D_Y_AXIS_ARRAY);
    float3 gradient = float3(0.f);
    // The march hands opacity() a sample whose gradient is not filled in yet, and so does this.
    if (volumeHas(flags, VOLUME_FLAG_GRADIENT_OPACITY) || own_axis)
        gradient = computeGradient(i, tex_coord, brick, page);

    float opacity = 0.f;
    if (volumeHas(flags, VOLUME_FLAG_TRANSFER_2D))
    {
        float y = 0.f;
        if (volumeHas(flags, VOLUME_FLAG_TRANSFER_2D_Y_AXIS_ARRAY))
            y = normalizeComponent(i, 1u, values[1]);
        else
            y = (gradientMagnitude(gradient, spacing) - volumes.entries[i].gradient_opacity_min[primary]) *
                volumes.entries[i].gradient_opacity_scale[primary];
        // The march takes this opacity as that of one of its own samples, whatever their distance.
        opacity = correctOpacity(hookOpacity(hooked, primary, normalized, transfer2DAt(i, primary, normalized, y).a),
                                 span, volumes.entries[i].base_step, 0.9999f);
    }
    else if (!volumeHas(flags, VOLUME_FLAG_INDEPENDENT_COMPONENTS))
    {
        uint  last       = components - 1u;
        float last_value = normalizeComponent(i, last, values[last]);
        opacity = correctOpacity(hookOpacity(hooked, last, last_value, opacityOf(i, last, last_value)), span,
                                 unit, 0.9999f) *
                  gradientOpacityOf(i, last, gradient, spacing);
    }
    else if (components == 1u)
    {
        opacity = correctOpacity(hookOpacity(hooked, 0u, normalized, opacityOf(i, 0u, normalized)), span, unit,
                                 0.9999f) *
                  gradientOpacityOf(i, 0u, gradient, spacing);
    }
    else
    {
        float  total  = 0.f;
        float4 alphas = float4(0.f);
        for (uint c = 0u; c < components; c++)
        {
            float value = normalizeComponent(i, c, values[c]);
            alphas[c]   = correctOpacity(hookOpacity(hooked, c, value, opacityOf(i, c, value)), span, unit,
                                         0.9999f) *
                        gradientOpacityOf(i, c, gradient, spacing);
            total += alphas[c] * volumes.entries[i].component_weights[c];
        }
        if (total > 0.f)
        {
            for (uint c = 0u; c < components; c++)
            {
                if (volumes.entries[i].component_weights[c] > 0.f)
                    opacity += alphas[c] * alphas[c] / total;
            }
        }
    }

    if (volumeHas(flags, VOLUME_FLAG_LABEL_MAP))
    {
        uint label = labelAt(i, tex_coord);
        if (label > 0u)
        {
            float label_opacity = correctOpacity(labelTransferAt(i, label, normalized).a, span, unit, 0.9999f) *
                                  gradientOpacityOf(i, primary, gradient, spacing);
            opacity = lerp(opacity, label_opacity, volumes.entries[i].mask_blend_factor);
        }
    }
    return clamp(opacity, 0.f, 1.f);
}

// The optical depth of `span` of the world at a point: what the volumes there take out of a ray
// of light that goes that far through them.
float opticalDepthAt(float3 world, float span)
{
    float depth = 0.f;
    for (uint i = 0u; i < VOLUME_COUNT; i++)
    {
        // Only what is composited has an opacity that is a share of the light it lets through.
        uint blend = passHas(FLAG_PER_VOLUME_BLEND) ? volumes.entries[i].blend_mode : BLEND_MODE;
        if (blend != BLEND_COMPOSITE)
            continue;
        float3 tex_coord = mul(volumes.entries[i].inv_volume_matrix, float4(world, 1.f)).xyz;
        if (any(tex_coord < float3(0.f)) || any(tex_coord > float3(1.f)))
            continue;
        bool kept = true;
        for (uint plane = 0u; plane < volumes.entries[i].clip_plane_count; plane++)
        {
            float4 clip_plane = volumes.entries[i].clip_planes[plane];
            kept = kept && dot(clip_plane.xyz, world) + clip_plane.w >= 0.f;
        }
        if (!kept || cropped(i, tex_coord) || masked(i, tex_coord))
            continue;
        float3 voxel = voxelOf(i, tex_coord);
        int3   brick = brickOf(i, voxel);
        Page   page  = pageAt(i, brick);
        // A brick that is not there yet, or a cell the march steps over.
        if ((page.flags & PAGE_RESIDENT) == 0u ||
            (passHas(FLAG_SKIP_EMPTY) && cellAt(i, voxel).x <= globals.empty_threshold))
            continue;
        VolumeSample hooked = hookSample(i, tex_coord, HOOKS_SELECTED ? viewDistance(world) : 0.f, span);
        if (!hookBlock.hooks.clip(hooked))
            continue;
        depth -= log(1.f - min(shadowOpacity(hooked, i, voxel, brick, page, span), 0.9999f));
    }
    return depth;
}

// The optical depth of one slice of the given light's slab, along the ray at `uv`.
float sliceDepth(uint index, float2 uv, float slice)
{
    // A column stands for every ray through its texel, so its samples are taken in turn from four
    // places about the texel, and what covers a part of the texel casts a part of a shadow.
    static const float2 places[4] = { float2(-0.375f, -0.125f), float2(0.125f, -0.375f),
                                      float2(0.375f, 0.125f), float2(-0.125f, 0.375f) };
    uint width, height, depth;
    light_store.GetDimensions(width, height, depth);
    float2 texel   = 1.f / float2(float(width), float(height));
    float  slices  = globals.light_volume_slices;
    float  span    = distance(lightVolumePoint(index, uv, slice / slices),
                              lightVolumePoint(index, uv, (slice + 1.f) / slices));
    uint   samples = clamp(uint(ceil(span / globals.light_volume_step)), 1u, MAX_LIGHT_SAMPLES);
    float  within  = 0.f;
    for (uint j = 0u; j < samples; j++)
    {
        float2 place = uv + places[(uint(slice) * samples + j) % 4u] * texel;
        within += opticalDepthAt(
            lightVolumePoint(index, place, (slice + (float(j) + 0.5f) / float(samples)) / slices),
            span / float(samples));
    }
    return within;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void lightMain(uint3 id : SV_DispatchThreadID)
{
    uint width, height, depth;
    light_store.GetDimensions(width, height, depth);
    if (id.x >= width || id.y >= height)
        return;
    uint   slices      = uint(globals.light_volume_slices);
    float2 uv          = (float2(id.xy) + 0.5f) / float2(float(width), float(height));
    uint   first_light = id.z * LIGHTS_PER_SLAB;

    // How many slices of each ray the reach is.
    float4 window = float4(0.f);
    // The slice the reach begins in, counted from the slice a ray is at, and how far into it,
    // worked out once so that no slice is stepped over by rounding.
    int4   leaves = int4(0);
    float4 partly = float4(0.f);
    for (uint channel = 0u; channel < LIGHTS_PER_SLAB; channel++)
    {
        uint light = first_light + channel;
        if (light < globals.num_lights)
        {
            // Less the last of the reach, which the march follows itself.
            float ray       = distance(lightVolumePoint(light, uv, 0.f), lightVolumePoint(light, uv, 1.f));
            float near      = min(nearLight(light), globals.scattering_reach);
            window[channel] = (globals.scattering_reach - near) * float(slices) / max(ray, 1.0e-12f);
            float begins    = max(0.5f - window[channel], -float(slices) - 1.f);
            leaves[channel] = int(floor(begins));
            partly[channel] = begins - floor(begins);
        }
    }

    // What each ray has gone through before the slice it is at, and before the slice the reach
    // begins in.
    float4 ahead  = float4(0.f);
    float4 behind = float4(0.f);
    for (uint slice = 0u; slice < slices; slice++)
    {
        float4 stored = float4(0.f);
        for (uint channel = 0u; channel < LIGHTS_PER_SLAB; channel++)
        {
            uint light = first_light + channel;
            if (light >= globals.num_lights)
                break;
            // A ray the reach covers the whole of only ever gains, so it is left alone once spent.
            float within = 0.f;
            if (window[channel] < float(slices) || ahead[channel] < SPENT_OPTICAL_DEPTH)
                within = sliceDepth(light, uv, float(slice));
            // A slice holds what gets through to its middle from as far back as the reach.
            float before  = 0.f;
            int   leaving = int(slice) + leaves[channel];
            // From the very start of the ray on, so that the first slice is left behind as well.
            if (leaving >= 0)
            {
                float left = sliceDepth(light, uv, float(leaving));
                before     = behind[channel] + partly[channel] * left;
                behind[channel] += left;
            }
            stored[channel] = exp(-max(ahead[channel] + 0.5f * within - before, 0.f));
            ahead[channel] += within;
        }
        light_store.Store(uint3(id.xy, id.z * slices + slice), stored);
    }
}
