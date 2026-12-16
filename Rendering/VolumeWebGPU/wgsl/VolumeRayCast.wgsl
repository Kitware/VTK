// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// Ray casts any number of vtkImageData volumes in a single pass.
//
// Rays carry a world space parameter shared by every volume, so overlapping inputs composite
// correctly. No volume is bound on its own: each is cut into bricks, resident bricks share one
// pool texture, and a page table says which slot holds which. Bricks that are absent or empty
// are stepped over, so a volume larger than device memory, or one arriving in partitions, draws
// as a single volume.

const MAX_VOLUMES: u32 = 12u;
const MAX_LIGHTS: u32 = 6u;
const MAX_CLIP_PLANES: u32 = 6u;
const MAX_ISO_VALUES: u32 = 16u;
const MAX_COMPONENTS: u32 = 4u;
// How many acceleration cells a ray is walked through to bound an intensity projection.
const MAX_BOUND_CELLS: u32 = 1024u;

// Page.flags
const PAGE_RESIDENT: u32 = 1u;

// GlobalUniforms.flags
const FLAG_JITTER: u32 = 1u;
const FLAG_ADAPTIVE: u32 = 2u;
const FLAG_SKIP_EMPTY: u32 = 4u;
const FLAG_FULL_SCREEN: u32 = 8u;
const FLAG_HAS_DEPTH: u32 = 16u;
const FLAG_DEFAULT_LIGHTING: u32 = 32u;
const FLAG_TWO_SIDED_LIGHTING: u32 = 64u;
const FLAG_PER_VOLUME_BLEND: u32 = 128u;
const FLAG_CLAMP_DEPTH_TO_BACKFACE: u32 = 256u;
const FLAG_SCATTERING: u32 = 512u;
// The only light is the camera's and is followed all the way, so what gets to a sample from it is
// what the ray has left when it gets there.
const FLAG_SCATTER_ALONG_RAY: u32 = 1024u;

// VolumeParams.flags
const VOLUME_FLAG_SHADE: u32 = 1u;
const VOLUME_FLAG_GRADIENT_OPACITY: u32 = 2u;
const VOLUME_FLAG_CROPPING: u32 = 4u;
const VOLUME_FLAG_NORMAL_FROM_OPACITY: u32 = 8u;
const VOLUME_FLAG_INDEPENDENT_COMPONENTS: u32 = 16u;
const VOLUME_FLAG_MASKED: u32 = 32u;
const VOLUME_FLAG_MASK_HIDES_NEIGHBOURS: u32 = 64u;
const VOLUME_FLAG_CELL_DATA: u32 = 128u;
const VOLUME_FLAG_TRANSFER_2D: u32 = 256u;
const VOLUME_FLAG_TRANSFER_2D_Y_AXIS_ARRAY: u32 = 512u;
const VOLUME_FLAG_NEAREST: u32 = 1024u;
const VOLUME_FLAG_LABEL_MAP: u32 = 2048u;

// GlobalUniforms.blend_mode, matching vtkVolumeMapper::BlendModes
const BLEND_COMPOSITE: u32 = 0u;
const BLEND_MAXIMUM_INTENSITY: u32 = 1u;
const BLEND_MINIMUM_INTENSITY: u32 = 2u;
const BLEND_AVERAGE_INTENSITY: u32 = 3u;
const BLEND_ADDITIVE: u32 = 4u;
const BLEND_ISOSURFACE: u32 = 5u;
const BLEND_SLICE: u32 = 6u;

const FAR_AWAY: f32 = 3.4e38;

// Opacity a ray must reach before it is worth naming in the selection ids. Matches the threshold
// vtkVolumeShaderComposer uses for the same purpose.
const ID_OPACITY_THRESHOLD: f32 = 3.0 / 255.0;

// One light of the renderer, in world space. `direction` points from the light towards what it
// lights; the positional fields are ignored unless `positional` is set.
struct Light {
  ambient: vec3<f32>,
  cone_angle: f32,
  diffuse: vec3<f32>,
  exponent: f32,
  specular: vec3<f32>,
  positional: u32,
  direction: vec3<f32>,
  padding0: f32,
  position: vec3<f32>,
  padding1: f32,
  attenuation: vec3<f32>,
  padding2: f32,
}

// Where the light volume keeps what one light has gone through. A point of the world is put into
// the light's own space, where the rays of the light are the lines along which only the third
// coordinate changes: that is a shear for rays that are parallel and a perspective from where
// they start for rays that spread out.
struct LightVolume {
  // l = world_to_light * (world, 1); the coordinate is then (l.xy / l.w, l.z).
  world_to_light: mat4x4<f32>,
  light_to_world: mat4x4<f32>,
  // Where the rays start when they spread out.
  origin: vec3<f32>,
  // Not zero when the rays spread out.
  radial: f32,
  // How far from where the rays start the slab begins and ends, which l.w runs between. Both
  // are one for rays that are parallel.
  depth_range: vec2<f32>,
  // How much of the world one slice of the slab is, along the axis of the light.
  slice_length: f32,
  // Not zero when the slab begins short of what the light goes through, which is a light in among
  // the volumes: that one is followed from just in front of it.
  among: f32,
}

struct GlobalUniforms {
  view_projection: mat4x4<f32>,
  inv_view_projection: mat4x4<f32>,
  // World space bounds of the union of all the volumes, used as proxy geometry.
  bbox_min: vec3<f32>,
  jitter_scale: f32,
  bbox_max: vec3<f32>,
  empty_threshold: f32,
  camera_position: vec3<f32>,
  num_volumes: u32,
  // origin x, origin y, width, height, in framebuffer pixels
  viewport: vec4<f32>,
  num_lights: u32,
  flags: u32,
  blend_mode: u32,
  max_steps: u32,
  min_step_factor: f32,
  max_step_factor: f32,
  // Window the average intensity mode restricts itself to, in data units.
  average_range_minimum: f32,
  average_range_maximum: f32,
  // Slots per axis in the brick pool, and how many voxels wide one slot is (brick plus apron).
  pool_slot_grid: vec3<f32>,
  pool_slot_size: f32,
  num_iso_values: u32,
  // Rows the label map transfer function table has, one per label.
  label_rows: f32,
  // Window and level over the finished colour, as the scale and bias that apply them.
  final_color_scale: f32,
  final_color_bias: f32,
  // Iso values of the primary volume, in data units and in order. Only x of each entry carries
  // a value; WGSL pads an array of scalars out to this anyway.
  iso_values: array<vec4<f32>, MAX_ISO_VALUES>,
  lights: array<Light, MAX_LIGHTS>,
  // The least of the way to a sample that the march follows itself: the reach of a
  // GlobalIlluminationReach of zero, which is one sample distance.
  near_light_least: f32,
  // How far back towards a light what lies in the way still shadows a sample, in the world: the
  // furthest any volume of the pass reaches, which is what the light volume holds.
  scattering_reach: f32,
  // Slices each slab of the light volume has along its third axis.
  light_volume_slices: f32,
  // The most of the world one sample of the light pass may span.
  light_volume_step: f32,
  light_volumes: array<LightVolume, MAX_LIGHTS>,
}

struct VolumeParams {
  // texture space [0,1]^3 to world space, and back
  volume_matrix: mat4x4<f32>,
  inv_volume_matrix: mat4x4<f32>,
  dims: vec3<f32>,
  base_step: f32,
  spacing: vec3<f32>,
  brick_size: f32,
  page_dims: vec3<f32>,
  cell_size: f32,
  cell_dims: vec3<f32>,
  opacity_unit_distance: f32,
  // The cropping planes, in texture coordinates.
  cropping_lower: vec3<f32>,
  ambient: f32,
  cropping_upper: vec3<f32>,
  diffuse: f32,
  // Anything a volume can have one of per component is a four vector, because vtkVolumeProperty
  // carries up to four sets of transfer functions and the shader picks between them.
  value_scale: vec4<f32>,
  value_bias: vec4<f32>,
  scalar_range_min: vec4<f32>,
  scalar_range_scale: vec4<f32>,
  gradient_opacity_min: vec4<f32>,
  gradient_opacity_scale: vec4<f32>,
  component_weights: vec4<f32>,
  // Plane the slice blend mode cuts along, in world space.
  slice_plane: vec4<f32>,
  // Where this volume's pages and acceleration cells start in the shared tables.
  page_offset: u32,
  cell_offset: u32,
  // One bit per cropping region, in the order vtkVolumeMapper numbers them.
  cropping_flags: u32,
  flags: u32,
  // Clipping planes belong to the mapper that owns this input, so every input carries its own.
  clip_plane_count: u32,
  // Which pool this volume's bricks live in, matching the POOL_ constants.
  pool_kind: u32,
  num_components: u32,
  specular: f32,
  specular_power: f32,
  // The component the intensity modes, the iso surfaces and the acceleration structure read.
  primary_component: u32,
  blend_mode: u32,
  // How far a labelled voxel goes from the volume's own transfer functions to its label's.
  mask_blend_factor: f32,
  // The prop this volume belongs to, as hardware selection numbers them.
  prop_id: u32,
  // Where the scalar extremes of this volume's acceleration cells start, for the component the
  // intensity modes read, or NO_RANGES when nothing is known of them.
  range_offset: u32,
  // vtkVolumeProperty's ScatteringAnisotropy: which way light is thrown on from a sample, from
  // straight back at minus one to straight on at one.
  scattering_anisotropy: f32,
  // Half of the VolumetricScatteringBlending of the volume's mapper, as the OpenGL mapper hands
  // it to its shader. Zero leaves the volume to the surface model alone.
  scattering_blend: f32,
  // How far back towards a light what lies in the way still shadows a sample of this volume, in
  // the world. The light volume holds the furthest reach of the pass, so a volume that reaches
  // less far and still further than the march follows gets the furthest one.
  scattering_reach: f32,
  padding3: f32,
  padding4: f32,
  padding5: f32,
  clip_planes: array<vec4<f32>, MAX_CLIP_PLANES>,
}

// VolumeParams.range_offset
const NO_RANGES: u32 = 0xffffffffu;

// VolumeParams.pool_kind
const POOL_BYTE: u32 = 0u;
const POOL_FLOAT: u32 = 1u;
const POOL_BYTE_RGBA: u32 = 2u;
const POOL_FLOAT_RGBA: u32 = 3u;
// POOL_KIND of a pass whose volumes do not agree on one.
const POOL_PER_VOLUME: u32 = 4u;
const POOL_SHORT: u32 = 5u;

// One entry per brick of every volume. Bricks that are resident say where in the pool's grid of
// slots they sit, ten bits an axis; the rest are stepped over until they arrive.
struct Page {
  slot: u32,
  flags: u32,
}

@group(0) @binding(0) var<uniform> globals: GlobalUniforms;
@group(0) @binding(1) var<uniform> volumes: array<VolumeParams, MAX_VOLUMES>;
@group(0) @binding(2) var<storage, read> pages: array<Page>;
@group(0) @binding(3) var color_transfer_functions: texture_2d_array<f32>;
// The scalar opacity in the red channel and the gradient opacity in the green one, each over the
// range of its own.
@group(0) @binding(4) var opacity_transfer_functions: texture_2d_array<f32>;
// Linear and clamped, shared by the transfer functions and by the brick pools.
@group(0) @binding(6) var transfer_function_sampler: sampler;
@group(0) @binding(7) var opaque_depth: texture_depth_2d;
@group(0) @binding(8) var pool_byte: texture_3d<f32>;
@group(0) @binding(9) var pool_float: texture_3d<f32>;
@group(0) @binding(11) var pool_byte_rgba: texture_3d<f32>;
@group(0) @binding(12) var pool_float_rgba: texture_3d<f32>;
// Sixteen bit integers as their two bytes, the low one first.
@group(0) @binding(17) var pool_short: texture_3d<f32>;
// One byte per voxel, non zero where the voxel is not to be drawn.
@group(0) @binding(13) var pool_mask: texture_3d<f32>;
// Colour and opacity together, indexed by where the sample sits in the data range along x and by
// the gradient magnitude, or a second array, along y.
@group(0) @binding(14) var transfer_2d: texture_2d_array<f32>;
// One row per label of a label map, one layer per volume.
@group(0) @binding(15) var label_transfer: texture_2d_array<f32>;
// Per acceleration cell: x is the largest opacity the transfer functions map it to, y how much it
// varies, in [0,1]. Cells are finer than pool bricks: emptiness is a finer question than residency.
@group(0) @binding(10) var<storage, read> cells: array<vec2<f32>>;
// Per acceleration cell: the least and the greatest scalar in it. A cell nobody has read yet has
// the first above the second.
@group(0) @binding(16) var<storage, read> cell_ranges: array<vec2<f32>>;
// How much of each light reaches every point its rays go through: what is left of a ray once
// everything in its way, no further back than the reach, has taken its share. A slab of the
// texture holds four lights, one to a channel. The light pass at the end of this file fills it
// and the march reads it, each through a binding of its own because no pass may read a texture
// that it writes.
@group(0) @binding(5) var light_volume: texture_3d<f32>;
@group(0) @binding(18) var light_store: texture_storage_3d<rgba16float, write>;

// What the pass draws, fixed when the pipeline is built so that the compiler can leave out what
// the scene does not use. Deciding these per sample from the uniforms costs several times the
// march itself.
// How many volumes the pass draws.
override VOLUME_COUNT: u32 = 1u;
// GlobalUniforms.blend_mode
override BLEND_MODE: u32 = 0u;
// Every GlobalUniforms.flags bit the pass may set.
override PASS_FEATURES: u32 = 0xffffffffu;
// Every VolumeParams.flags bit any volume sets.
override VOLUME_FEATURES: u32 = 0xffffffffu;
// The most components any volume has.
override COMPONENT_LIMIT: u32 = 4u;
// The pool every volume of the pass keeps its bricks in, when they all keep them in the same
// one, which saves choosing between the pools at every sample.
override POOL_KIND: u32 = 4u;
// Whether the pass is one volume kept as a texture of its own, bound where the pool of its kind
// would be. Such a volume is all there and is read where its voxels are, with no page to ask.
override WHOLE_VOLUME: u32 = 0u;

// The feature constants are tested first, on their own, so that a feature no volume uses makes
// the test a constant false and the code it guards drops out of the pipeline. Masked together
// with the runtime flags only, the test cannot be folded and the code is kept: a GPU driver
// compiles it quickly, but a software adapter such as SwiftShader compiles all of it before it
// draws, which can take longer than the drawing itself.
fn passHas(feature: u32) -> bool {
  return (PASS_FEATURES & feature) != 0u && (globals.flags & PASS_FEATURES & feature) != 0u;
}

fn volumeHas(flags: u32, feature: u32) -> bool {
  return (VOLUME_FEATURES & feature) != 0u && (flags & VOLUME_FEATURES & feature) != 0u;
}

fn componentCount(components: u32) -> u32 {
  return select(components, 1u, COMPONENT_LIMIT == 1u);
}

//------------------------------------------------------------------------------
// Vertex stage
//------------------------------------------------------------------------------

@vertex
fn vertexMain(@builtin(vertex_index) vertex_id: u32) -> @builtin(position) vec4<f32> {
  if ((globals.flags & FLAG_FULL_SCREEN) != 0u) {
    // Two triangles covering the clip volume, for when the near plane cuts the proxy box and its
    // back faces no longer cover every pixel. A quad rather than an oversized triangle, whose
    // hypotenuse would run through a viewport corner and leave a wedge unrayed. Wound like the box.
    var corners = array<vec2<f32>, 6>(
      vec2<f32>(-1.0, -1.0), vec2<f32>(1.0, -1.0), vec2<f32>(1.0, 1.0),
      vec2<f32>(-1.0, -1.0), vec2<f32>(1.0, 1.0), vec2<f32>(-1.0, 1.0));
    return vec4<f32>(corners[vertex_id], 0.0, 1.0);
  }

  // Unit cube corners wound counter clockwise as seen from outside. The framebuffer flips y, so
  // those faces read as back facing and are the ones culling keeps.
  var cube = array<vec3<f32>, 36>(
    vec3<f32>(0, 0, 0), vec3<f32>(0, 1, 0), vec3<f32>(1, 1, 0),
    vec3<f32>(0, 0, 0), vec3<f32>(1, 1, 0), vec3<f32>(1, 0, 0),
    vec3<f32>(0, 0, 1), vec3<f32>(1, 0, 1), vec3<f32>(1, 1, 1),
    vec3<f32>(0, 0, 1), vec3<f32>(1, 1, 1), vec3<f32>(0, 1, 1),
    vec3<f32>(0, 0, 0), vec3<f32>(0, 0, 1), vec3<f32>(0, 1, 1),
    vec3<f32>(0, 0, 0), vec3<f32>(0, 1, 1), vec3<f32>(0, 1, 0),
    vec3<f32>(1, 0, 0), vec3<f32>(1, 1, 0), vec3<f32>(1, 1, 1),
    vec3<f32>(1, 0, 0), vec3<f32>(1, 1, 1), vec3<f32>(1, 0, 1),
    vec3<f32>(0, 0, 0), vec3<f32>(1, 0, 0), vec3<f32>(1, 0, 1),
    vec3<f32>(0, 0, 0), vec3<f32>(1, 0, 1), vec3<f32>(0, 0, 1),
    vec3<f32>(0, 1, 0), vec3<f32>(0, 1, 1), vec3<f32>(1, 1, 1),
    vec3<f32>(0, 1, 0), vec3<f32>(1, 1, 1), vec3<f32>(1, 1, 0));

  let world = mix(globals.bbox_min, globals.bbox_max, cube[vertex_id]);
  return globals.view_projection * vec4<f32>(world, 1.0);
}

//------------------------------------------------------------------------------
// Volume sampling
//------------------------------------------------------------------------------

// Where a texture coordinate lands, in samples. Point samples sit on the volume edges so the
// texture runs centre to centre; cell samples sit half a cell in and the outer half cell repeats.
fn voxelOf(volume_index: u32, tex_coord: vec3<f32>) -> vec3<f32> {
  let params = &volumes[volume_index];
  let clamped = clamp(tex_coord, vec3<f32>(0.0), vec3<f32>(1.0));
  if (volumeHas(params.flags, VOLUME_FLAG_CELL_DATA)) {
    return clamp(clamped * params.dims - vec3<f32>(0.5), vec3<f32>(0.0),
                 max(params.dims - vec3<f32>(1.0), vec3<f32>(0.0)));
  }
  return clamped * max(params.dims - vec3<f32>(1.0), vec3<f32>(1.0));
}

// The brick of its volume a voxel falls in.
fn brickOf(volume_index: u32, voxel: vec3<f32>) -> vec3<i32> {
  if (WHOLE_VOLUME != 0u) {
    return vec3<i32>(0);
  }
  return vec3<i32>(floor(voxel / volumes[volume_index].brick_size));
}

fn pageAt(volume_index: u32, brick: vec3<i32>) -> Page {
  if (WHOLE_VOLUME != 0u) {
    return Page(0u, PAGE_RESIDENT);
  }
  let params = &volumes[volume_index];
  let dims = vec3<i32>(params.page_dims);
  let clamped = clamp(brick, vec3<i32>(0), dims - vec3<i32>(1));
  return pages[params.page_offset +
    u32(clamped.z * dims.y * dims.x + clamped.y * dims.x + clamped.x)];
}

// Where in the pool the first voxel of a slot's apron sits.
fn slotOrigin(slot: u32) -> vec3<i32> {
  let cell = vec3<u32>(slot & 1023u, (slot >> 10u) & 1023u, slot >> 20u);
  return vec3<i32>(cell) * i32(globals.pool_slot_size);
}

// One filtered fetch from whichever pool the volume's bricks live in. VTK requires
// Float32Filterable, so every pool format filters in hardware.
fn samplePool(kind: u32, uv: vec3<f32>) -> vec4<f32> {
  switch select(kind, POOL_KIND, POOL_KIND != POOL_PER_VOLUME) {
    case 0u: {
      return vec4<f32>(textureSampleLevel(pool_byte, transfer_function_sampler, uv, 0.0).r, 0.0, 0.0, 0.0);
    }
    case 2u: { return textureSampleLevel(pool_byte_rgba, transfer_function_sampler, uv, 0.0); }
    case 3u: { return textureSampleLevel(pool_float_rgba, transfer_function_sampler, uv, 0.0); }
    case 5u: {
      // Each byte is filtered on its own and the two are put together after, which gives what
      // filtering the whole integers would have: the filter is a weighted sum.
      let bytes = textureSampleLevel(pool_short, transfer_function_sampler, uv, 0.0).rg;
      return vec4<f32>(dot(bytes, vec2<f32>(255.0, 65280.0)), 0.0, 0.0, 0.0);
    }
    default: {
      return vec4<f32>(textureSampleLevel(pool_float, transfer_function_sampler, uv, 0.0).r, 0.0, 0.0, 0.0);
    }
  }
}

// The eight texels the filter reaches always land in one slot: a brick's apron carries its
// neighbours' voxels. One page lookup serves the interpolation, so a brick boundary is not a seam.
fn sampleVector(volume_index: u32, tex_coord: vec3<f32>) -> vec4<f32> {
  let voxel = voxelOf(volume_index, tex_coord);
  let brick = brickOf(volume_index, voxel);
  let page = pageAt(volume_index, brick);
  if ((page.flags & PAGE_RESIDENT) == 0u) {
    return vec4<f32>(0.0);
  }
  return sampleBrick(volume_index, voxel, brick, page);
}

// The same, for a caller that has already found the resident page a voxel falls in.
fn sampleBrick(volume_index: u32, voxel: vec3<f32>, brick: vec3<i32>, page: Page) -> vec4<f32> {
  let params = &volumes[volume_index];
  let uv = poolCoordinate(volume_index, voxel, brick, page);
  return samplePool(params.pool_kind, uv) * params.value_scale + params.value_bias;
}

// Where in the pool a voxel of a resident brick is read from.
fn poolCoordinate(volume_index: u32, voxel: vec3<f32>, brick: vec3<i32>, page: Page) -> vec3<f32> {
  let params = &volumes[volume_index];
  if (WHOLE_VOLUME != 0u) {
    // The texture is the volume, a texel to a voxel.
    return (select(voxel, round(voxel), volumeHas(params.flags, VOLUME_FLAG_NEAREST)) +
            vec3<f32>(0.5)) / params.dims;
  }

  // The apron takes up the first voxel of the slot, so the brick itself starts one in, and a
  // texel is sampled at its middle.
  let origin = vec3<f32>(slotOrigin(page.slot) + vec3<i32>(1));
  var local = voxel - vec3<f32>(brick) * params.brick_size;
  if (volumeHas(params.flags, VOLUME_FLAG_NEAREST)) {
    // Land on a texel centre: the filter still runs, with all weight on one texel. A local
    // coordinate of the brick size lands on the apron, which holds the true nearest neighbour.
    local = round(local);
  }
  let pool_size = globals.pool_slot_grid * globals.pool_slot_size;
  return (origin + local + vec3<f32>(0.5)) / pool_size;
}

// A sample beside one whose page is known. A voxel away is usually still within reach of the same
// slot, whose apron holds the neighbours' voxels, so the page table is not asked again; when it
// is not, the sample is looked up like any other.
fn sampleBeside(volume_index: u32, tex_coord: vec3<f32>, brick: vec3<i32>,
                page: Page) -> vec4<f32> {
  let voxel = voxelOf(volume_index, tex_coord);
  let size = volumes[volume_index].brick_size;
  let local = voxel - vec3<f32>(brick) * size;
  if ((page.flags & PAGE_RESIDENT) != 0u && all(local >= vec3<f32>(-1.0)) &&
      all(local < vec3<f32>(size))) {
    return sampleBrick(volume_index, voxel, brick, page);
  }
  return sampleVector(volume_index, tex_coord);
}

// Whether a sample reads voxels it may not. A binary mask cuts exactly where it says, so only the
// nearest voxel counts; ghosted and blanked voxels take anything interpolating through them too.
fn masked(volume_index: u32, tex_coord: vec3<f32>) -> bool {
  let params = &volumes[volume_index];
  if (!volumeHas(params.flags, VOLUME_FLAG_MASKED)) {
    return false;
  }
  let voxel = voxelOf(volume_index, tex_coord);

  let brick = brickOf(volume_index, voxel);
  let page = pageAt(volume_index, brick);
  if ((page.flags & PAGE_RESIDENT) == 0u) {
    return true;
  }
  let origin = slotOrigin(page.slot) + vec3<i32>(1);
  let local = voxel - vec3<f32>(brick) * params.brick_size;

  if (!volumeHas(params.flags, VOLUME_FLAG_MASK_HIDES_NEIGHBOURS)) {
    let nearest = origin + vec3<i32>(round(local));
    return textureLoad(pool_mask, nearest, 0).r > 0.0;
  }

  let i0 = origin + vec3<i32>(floor(local));
  let i1 = i0 + vec3<i32>(1);
  var hidden = 0.0;
  for (var corner = 0; corner < 8; corner++) {
    let coord = vec3<i32>(select(i0.x, i1.x, (corner & 1) != 0),
                          select(i0.y, i1.y, (corner & 2) != 0),
                          select(i0.z, i1.z, (corner & 4) != 0));
    hidden = max(hidden, textureLoad(pool_mask, coord, 0).r);
  }
  return hidden > 0.0;
}

// The label a voxel carries, in the second channel of the mask pool. A label is a name rather
// than a quantity, so only the nearest voxel is asked.
fn labelAt(volume_index: u32, tex_coord: vec3<f32>) -> u32 {
  let params = &volumes[volume_index];
  let voxel = voxelOf(volume_index, tex_coord);
  let brick = brickOf(volume_index, voxel);
  let page = pageAt(volume_index, brick);
  if ((page.flags & PAGE_RESIDENT) == 0u) {
    return 0u;
  }
  let origin = slotOrigin(page.slot) + vec3<i32>(1);
  let local = voxel - vec3<f32>(brick) * params.brick_size;
  let nearest = origin + vec3<i32>(round(local));
  return u32(round(textureLoad(pool_mask, nearest, 0).g * 255.0));
}

// Colour and opacity a label asks a sample to be drawn with. Rows are indexed by the label
// itself, so labels may be as sparse as they like.
fn labelTransferAt(volume_index: u32, label: u32, normalized: f32) -> vec4<f32> {
  let y = (f32(label) + 0.5) / globals.label_rows;
  return textureSampleLevel(label_transfer, transfer_function_sampler,
    vec2<f32>(clamp(normalized, 0.0, 1.0), y), i32(volume_index), 0.0);
}

fn sampleScalar(volume_index: u32, tex_coord: vec3<f32>) -> f32 {
  return sampleVector(volume_index, tex_coord)[volumes[volume_index].primary_component];
}

// Which of the twenty seven cropping regions a point falls in, numbered the way
// vtkVolumeMapper numbers them, or zero when the volume is not cropped.
fn croppingRegion(volume_index: u32, tex_coord: vec3<f32>) -> u32 {
  let params = &volumes[volume_index];
  var region = 1;
  var scale = 1;
  for (var axis = 0; axis < 3; axis++) {
    let position = tex_coord[axis];
    let lower = params.cropping_lower[axis];
    let upper = params.cropping_upper[axis];
    var coordinate = 3;
    if (position < lower) {
      coordinate = 1;
    } else if (position < upper) {
      coordinate = 2;
    }
    region += (coordinate - 1) * scale;
    scale *= 3;
  }
  return u32(region);
}

// Whether a point is in a region the mapper was told to leave out.
fn cropped(volume_index: u32, tex_coord: vec3<f32>) -> bool {
  let params = &volumes[volume_index];
  if (!volumeHas(params.flags, VOLUME_FLAG_CROPPING)) {
    return false;
  }
  let region = croppingRegion(volume_index, tex_coord);
  return ((params.cropping_flags >> (region - 1u)) & 1u) == 0u;
}

// Where component `component` of volume `volume_index` keeps its tabulated transfer functions.
fn transferLayer(volume_index: u32, component: u32) -> i32 {
  return i32(volume_index * MAX_COMPONENTS + component);
}

// A component's value put into the [0,1] its own transfer functions were tabulated over.
fn normalizeComponent(volume_index: u32, component: u32, value: f32) -> f32 {
  let params = &volumes[volume_index];
  return clamp(
    (value - params.scalar_range_min[component]) * params.scalar_range_scale[component], 0.0, 1.0);
}

fn opacityOf(volume_index: u32, component: u32, normalized: f32) -> f32 {
  return textureSampleLevel(opacity_transfer_functions, transfer_function_sampler,
    vec2<f32>(normalized, 0.5), transferLayer(volume_index, component), 0.0).r;
}

fn transfer2DAt(volume_index: u32, component: u32, x: f32, y: f32) -> vec4<f32> {
  return textureSampleLevel(transfer_2d, transfer_function_sampler,
    vec2<f32>(clamp(x, 0.0, 1.0), clamp(y, 0.0, 1.0)), transferLayer(volume_index, component),
    0.0);
}

fn colorOf(volume_index: u32, component: u32, normalized: f32) -> vec3<f32> {
  return textureSampleLevel(color_transfer_functions, transfer_function_sampler,
    vec2<f32>(normalized, 0.5), transferLayer(volume_index, component), 0.0).rgb;
}

// Transfer functions give opacity over one unit distance, so correct for the step actually taken.
// The OpenGL mapper bakes this into its tables, so it lands before components blend, not after.
fn correctOpacity(opacity: f32, step: f32, unit_distance: f32) -> f32 {
  return 1.0 - pow(1.0 - min(opacity, 0.9999), step / unit_distance);
}

// What the gradient opacity function of one component makes of a gradient. One when the volume
// has no gradient opacity, so it can always be multiplied in.
fn gradientOpacityOf(volume_index: u32, component: u32, gradient: vec3<f32>,
                     spacing: vec3<f32>) -> f32 {
  let params = &volumes[volume_index];
  if (!volumeHas(params.flags, VOLUME_FLAG_GRADIENT_OPACITY)) {
    return 1.0;
  }
  // vtkVolumeShaderComposer measures the gradient against the aspect of the voxel rather than
  // its size, then against a quarter of the data range, and that is what the table is indexed by.
  let average = (spacing.x + spacing.y + spacing.z) / 3.0;
  let aspect = spacing * 2.0 / average;
  let physical = length(gradient / aspect);
  let position = clamp((physical - params.gradient_opacity_min[component]) *
    params.gradient_opacity_scale[component], 0.0, 1.0);
  return textureSampleLevel(opacity_transfer_functions, transfer_function_sampler,
    vec2<f32>(position, 0.5), transferLayer(volume_index, component), 0.0).g;
}

// What the scalar opacity function makes of a point beside the given page, before any gradient
// opacity is applied.
fn sampleOpacity(volume_index: u32, tex_coord: vec3<f32>, brick: vec3<i32>, page: Page) -> f32 {
  let component = volumes[volume_index].primary_component;
  let scalar = sampleBeside(volume_index, tex_coord, brick, page)[component];
  return opacityOf(volume_index, component, normalizeComponent(volume_index, component, scalar));
}

// Central differences of opacity rather than of the scalar, as
// vtkVolumeMapper::ComputeNormalFromOpacity asks: surfaces follow what the transfer function shows.
// The brick and page are the ones the point itself falls in.
fn computeOpacityGradient(volume_index: u32, tex_coord: vec3<f32>, brick: vec3<i32>,
                          page: Page) -> vec3<f32> {
  let params = &volumes[volume_index];
  let step = 1.0 / select(max(params.dims - vec3<f32>(1.0), vec3<f32>(1.0)), params.dims,
    volumeHas(params.flags, VOLUME_FLAG_CELL_DATA));
  let xp = sampleOpacity(volume_index, tex_coord + vec3<f32>(step.x, 0.0, 0.0), brick, page);
  let xm = sampleOpacity(volume_index, tex_coord - vec3<f32>(step.x, 0.0, 0.0), brick, page);
  let yp = sampleOpacity(volume_index, tex_coord + vec3<f32>(0.0, step.y, 0.0), brick, page);
  let ym = sampleOpacity(volume_index, tex_coord - vec3<f32>(0.0, step.y, 0.0), brick, page);
  let zp = sampleOpacity(volume_index, tex_coord + vec3<f32>(0.0, 0.0, step.z), brick, page);
  let zm = sampleOpacity(volume_index, tex_coord - vec3<f32>(0.0, 0.0, step.z), brick, page);
  return vec3<f32>(xp - xm, yp - ym, zp - zm);
}

fn scalarBeside(volume_index: u32, tex_coord: vec3<f32>, brick: vec3<i32>, page: Page) -> f32 {
  let component = volumes[volume_index].primary_component;
  return sampleBeside(volume_index, tex_coord, brick, page)[component];
}

// Central differences, returned in texture space. Divide component wise by twice the spacing to
// get the gradient with respect to world distance. The brick and page are the ones the point
// itself falls in.
fn computeGradient(volume_index: u32, tex_coord: vec3<f32>, brick: vec3<i32>,
                   page: Page) -> vec3<f32> {
  let params = &volumes[volume_index];

  // Away from the faces of the brick and of the volume, the six neighbours are one texel either
  // side of the point in the slot it is read from, and nothing has to be worked out per sample.
  let voxel = voxelOf(volume_index, tex_coord);
  let local = voxel - vec3<f32>(brick) * params.brick_size;
  // Not for nearest neighbour sampling, where each neighbour rounds to a voxel on its own.
  if (!volumeHas(params.flags, VOLUME_FLAG_NEAREST) &&
      (page.flags & PAGE_RESIDENT) != 0u && all(local >= vec3<f32>(0.0)) &&
      all(local < vec3<f32>(params.brick_size - 1.0)) && all(voxel >= vec3<f32>(1.0)) &&
      all(voxel <= params.dims - vec3<f32>(2.0))) {
    let uv = poolCoordinate(volume_index, voxel, brick, page);
    let texel = 1.0 / select(globals.pool_slot_grid * globals.pool_slot_size, params.dims,
      WHOLE_VOLUME != 0u);
    let kind = params.pool_kind;
    let component = params.primary_component;
    let dx = vec3<f32>(texel.x, 0.0, 0.0);
    let dy = vec3<f32>(0.0, texel.y, 0.0);
    let dz = vec3<f32>(0.0, 0.0, texel.z);
    // A difference, so the bias that turns a stored value into a data value cancels.
    return vec3<f32>(
      samplePool(kind, uv + dx)[component] - samplePool(kind, uv - dx)[component],
      samplePool(kind, uv + dy)[component] - samplePool(kind, uv - dy)[component],
      samplePool(kind, uv + dz)[component] - samplePool(kind, uv - dz)[component]) *
      params.value_scale[component];
  }

  let step = 1.0 / select(max(params.dims - vec3<f32>(1.0), vec3<f32>(1.0)), params.dims,
    volumeHas(params.flags, VOLUME_FLAG_CELL_DATA));
  let xp = scalarBeside(volume_index, tex_coord + vec3<f32>(step.x, 0.0, 0.0), brick, page);
  let xm = scalarBeside(volume_index, tex_coord - vec3<f32>(step.x, 0.0, 0.0), brick, page);
  let yp = scalarBeside(volume_index, tex_coord + vec3<f32>(0.0, step.y, 0.0), brick, page);
  let ym = scalarBeside(volume_index, tex_coord - vec3<f32>(0.0, step.y, 0.0), brick, page);
  let zp = scalarBeside(volume_index, tex_coord + vec3<f32>(0.0, 0.0, step.z), brick, page);
  let zm = scalarBeside(volume_index, tex_coord - vec3<f32>(0.0, 0.0, step.z), brick, page);
  return vec3<f32>(xp - xm, yp - ym, zp - zm);
}

// The page the given point falls in.
fn pageOf(volume_index: u32, tex_coord: vec3<f32>) -> Page {
  let params = &volumes[volume_index];
  let voxel = voxelOf(volume_index, tex_coord);
  return pageAt(volume_index, brickOf(volume_index, voxel));
}

// Which of its volume's acceleration cells the given voxel falls in.
fn cellIndexOf(volume_index: u32, voxel: vec3<f32>) -> u32 {
  let params = &volumes[volume_index];
  let cell = clamp(floor(voxel / params.cell_size), vec3<f32>(0.0),
                   params.cell_dims - vec3<f32>(1.0));
  return u32(cell.z * params.cell_dims.y * params.cell_dims.x +
             cell.y * params.cell_dims.x + cell.x);
}

// What the transfer functions make of the acceleration cell the given voxel falls in.
fn cellAt(volume_index: u32, voxel: vec3<f32>) -> vec2<f32> {
  return cells[volumes[volume_index].cell_offset + cellIndexOf(volume_index, voxel)];
}

// Whether the cell the given voxel falls in holds a scalar beyond \a value, the greatest a
// maximum intensity projection has met so far or the least a minimum one has, and one that is
// not short of \a bound, which the projection is known to reach somewhere along the ray. A sample
// is never outside the extremes of the voxels it is interpolated from, so a cell that does not
// can be stepped over without changing what the ray finds.
fn cellCanMove(volume_index: u32, voxel: vec3<f32>, value: f32, bound: f32) -> bool {
  let params = &volumes[volume_index];
  if (params.range_offset == NO_RANGES) {
    return true;
  }
  let range = cell_ranges[params.range_offset + cellIndexOf(volume_index, voxel)];
  if (range.x > range.y) {
    return true;
  }
  if (BLEND_MODE == BLEND_MAXIMUM_INTENSITY) {
    let greatest = normalizeComponent(volume_index, params.primary_component, range.y);
    return greatest > value && greatest >= bound;
  }
  let least = normalizeComponent(volume_index, params.primary_component, range.x);
  return least < value && least <= bound;
}

// A scalar the projection of a volume along a ray is sure to reach between \a t_from and
// \a t_to: every sample is at least the least voxel of the cell it falls in, and a cell the ray
// spends \a reach in has a sample taken in it. Walks the cells rather than the samples, which
// are several times as many.
fn projectionBound(volume_index: u32, origin: vec3<f32>, direction: vec3<f32>, t_from: f32,
                   t_to: f32, reach: f32, start: f32) -> f32 {
  let params = &volumes[volume_index];
  var bound = start;
  // What hides samples could hide the one counted on, and cell samples sit half a voxel off the
  // blocks the ray is walked through.
  if (params.range_offset == NO_RANGES ||
      volumeHas(params.flags,
        VOLUME_FLAG_MASKED | VOLUME_FLAG_CROPPING | VOLUME_FLAG_CELL_DATA)) {
    return bound;
  }
  // A cell that lies across bricks may have only some of them there, and the sample counted on
  // could fall in one that is not. Only cells that sit whole in one brick are asked.
  if (WHOLE_VOLUME == 0u && params.brick_size % params.cell_size != 0.0) {
    return bound;
  }
  var t = t_from;
  for (var visited = 0u; visited < MAX_BOUND_CELLS && t < t_to; visited++) {
    let exit = min(t + blockExit(volume_index, origin, direction, t, params.cell_size), t_to);
    if (exit - t >= reach) {
      // Asked in the middle, clear of the faces where a rounding could name a neighbour.
      let voxel = voxelOf(volume_index, origin + 0.5 * (t + exit) * direction);
      let range = cell_ranges[params.range_offset + cellIndexOf(volume_index, voxel)];
      let maximum = BLEND_MODE == BLEND_MAXIMUM_INTENSITY;
      let reached = normalizeComponent(volume_index, params.primary_component,
        select(range.y, range.x, maximum));
      // Few cells improve on what is already known, and only those are worth asking whether
      // the brick the sample would come from has arrived.
      if (range.x <= range.y && ((maximum && reached > bound) || (!maximum && reached < bound))) {
        let page = pageAt(volume_index, brickOf(volume_index, voxel));
        if ((page.flags & PAGE_RESIDENT) != 0u) {
          bound = reached;
        }
      }
    }
    t = exit + max(1.0e-6, abs(exit) * 1.0e-5);
  }
  return bound;
}

// Distance, along the ray, from the current point to where it leaves the block of \a size voxels
// a side that it is in. Used for both the pool's bricks and the finer acceleration cells.
fn blockExit(volume_index: u32, origin: vec3<f32>, direction: vec3<f32>, t: f32,
             size: f32) -> f32 {
  let params = &volumes[volume_index];
  // Blocks are counted in samples, as voxelOf counts them, and the samples of cell data sit half
  // a cell in. Measured from anywhere else, the block left would not be the one that was asked
  // about.
  let cell_data = volumeHas(params.flags, VOLUME_FLAG_CELL_DATA);
  let extent = select(max(params.dims - vec3<f32>(1.0), vec3<f32>(1.0)), params.dims, cell_data);
  let shift = select(vec3<f32>(0.0), vec3<f32>(0.5), cell_data);
  let voxel = (origin + t * direction) * extent - shift;
  let block = floor(voxel / size);

  let lower = (block * size + shift) / extent;
  let upper = ((block + vec3<f32>(1.0)) * size + shift) / extent;

  let inverse = 1.0 / direction;
  let t0 = (lower - origin) * inverse;
  let t1 = (upper - origin) * inverse;
  let t_max = max(t0, t1);
  return max(min(min(t_max.x, t_max.y), t_max.z) - t, 0.0);
}

//------------------------------------------------------------------------------
// Shading
//------------------------------------------------------------------------------

// The lights a slab of the light volume holds, one to a channel.
const LIGHTS_PER_SLAB: u32 = 4u;
// How many times over light is taken to have been scattered on its way to a sample. Each time it
// is taken to have gone through half as much, to be half as strong and to have half as much of a
// direction left, which stands in for the light that reaches a sample by way of its surroundings.
const SCATTERING_OCTAVES: u32 = 4u;
// What the strengths of that many add up to, 1 + 1/2 + 1/4 + 1/8, so that light with nothing in
// its way is as bright as if it were scattered once.
const SCATTERING_STRENGTHS: f32 = 1.875;
// The optical depth past which a ray of a light is as good as spent.
const SPENT_OPTICAL_DEPTH: f32 = 60.0;
// What stands right in front of a sample is closer to it than the light volume can tell apart, so
// the last slice and a half of the way to a sample is gone over again for the sample itself, in
// this many steps.
const NEAR_LIGHT_SAMPLES: u32 = 3u;
const NEAR_LIGHT_SLICES: f32 = 1.5;
// A light in among the volumes has some of them beside it and behind it, where its light volume
// does not look. The rest of the way to a sample there is gone over in this many steps.
const FAR_LIGHT_SAMPLES: u32 = 8u;
// The share of a light below which what is right in front of a sample is not worth asking about.
const SPENT_LIGHT: f32 = 0.002;

// What lightReaching answers where the light volume of a light does not look.
const LIGHT_NOT_FOLLOWED: f32 = -1.0;

// What the march knows of the ray a sample is on.
struct Ray {
  // The way it goes, away from the eye.
  direction: vec3<f32>,
  // How much of it is left when it gets to the sample.
  seen: f32,
}

// How much of the way to a sample from the given light the march follows itself, before a reach
// or the light cuts it short. The light pass leaves that much out of what it stores.
fn nearLight(index: u32) -> f32 {
  return max(NEAR_LIGHT_SLICES * globals.light_volumes[index].slice_length,
    globals.near_light_least);
}

// Henyey and Greenstein's phase function, out of one rather than out of four pi so that light
// thrown evenly every way is the light itself, as it is in vtkVolumeShaderComposer.
fn phaseFunction(anisotropy: f32, cos_angle: f32) -> f32 {
  let squared = anisotropy * anisotropy;
  let d = max(1.0 + squared - 2.0 * anisotropy * cos_angle, 1.0e-6);
  return (1.0 - squared) / (d * sqrt(d));
}

// How much of the given light reaches a point of the world, from none of it to all of it. All of
// it, as far as is known, for a point the light volume does not hold. What is kept is the share
// that gets through and not how much stood in the way, so that filtering it is taking the mean of
// what reaches the points around, as a shadow map is filtered.
fn lightReaching(index: u32, world: vec3<f32>) -> f32 {
  let l = globals.light_volumes[index].world_to_light * vec4<f32>(world, 1.0);
  if (l.w <= 0.0) {
    return LIGHT_NOT_FOLLOWED;
  }
  let uv = l.xy / l.w;
  if (any(uv < vec2<f32>(0.0)) || any(uv > vec2<f32>(1.0))) {
    return LIGHT_NOT_FOLLOWED;
  }
  let slices = globals.light_volume_slices;
  let at = l.z * slices;
  // Nearer the light than its slab begins. Nothing is there to stand in the way, unless the light
  // is in among the volumes.
  if (at <= 0.0 && globals.light_volumes[index].among != 0.0) {
    return LIGHT_NOT_FOLLOWED;
  }
  // Kept to the slab of the light, so that it is not filtered into the next one.
  let slice = clamp(at, 0.5, slices - 0.5);
  let slab = f32(index / LIGHTS_PER_SLAB);
  let depth = f32(textureDimensions(light_volume).z);
  let reaching = textureSampleLevel(light_volume, transfer_function_sampler,
    vec3<f32>(uv, (slab * slices + slice) / depth), 0.0)[index % LIGHTS_PER_SLAB];
  // The first slice holds what gets to the middle of it, and all of the light gets to where the
  // slab begins. Without this a face that the light meets first would be taken to stand behind
  // half a slice of itself.
  return mix(1.0, reaching, clamp(2.0 * at, 0.0, 1.0));
}

// The volumetric model: a sample is lit by what reaches it through the volumes, whichever way
// they face, and throws that on towards the eye. The surface model's `lit` is kept where the
// sample looks like a surface, which is where the gradient is steep and the sample opaque, and
// the mapper's VolumetricScatteringBlending says how readily it gives way.
fn scatter(volume_index: u32, lit: vec3<f32>, color: vec3<f32>, world: vec3<f32>,
           steepness: f32, opacity: f32, ray: Ray) -> vec3<f32> {
  let params = &volumes[volume_index];
  // Towards the eye, the way the ray came. A vector to the camera would turn with the sample
  // under a parallel projection, whose rays all go one way.
  let view = -ray.direction;
  var scattered = vec3<f32>(0.0);
  for (var i = 0u; i < globals.num_lights; i++) {
    let light = globals.lights[i];
    // The way the light is going when it reaches the sample, and how far off it starts.
    var away = light.direction;
    var room = FAR_AWAY;
    if (globals.light_volumes[i].radial != 0.0) {
      let from_origin = world - globals.light_volumes[i].origin;
      room = length(from_origin);
      away = from_origin / max(room, 1.0e-9);
    }
    var attenuation = 1.0;
    if (light.positional != 0u) {
      let offset = world - light.position;
      let distance = length(offset);
      attenuation = 1.0 / max(light.attenuation.x + light.attenuation.y * distance +
        light.attenuation.z * distance * distance, 1.0e-9);
      if (light.cone_angle <= 90.0) {
        let cone_dot = dot(offset / max(distance, 1.0e-9), light.direction);
        attenuation = select(0.0, attenuation * pow(max(cone_dot, 0.0), light.exponent),
          cone_dot >= cos(radians(light.cone_angle)));
      }
    }

    // A sample does not shadow itself. vtkVolumeShaderComposer takes its first sample of what
    // stands in the way a step towards the light and has it stand for a step, so what counts
    // begins half a step off. From there the last of the way is followed here, and the light
    // volume says how much gets that far. It is asked half a slice further off, to keep what it
    // mixes in from the slices either side clear of what is followed here. Nothing counts from
    // further off than the volume reaches, or from the other side of the light.
    let first = 0.5 * params.base_step;
    let slice = globals.light_volumes[i].slice_length;
    let limit = max(min(params.scattering_reach, room - first), 0.0);
    let near = min(nearLight(i), limit);
    var through = 1.0;
    if (passHas(FLAG_SCATTER_ALONG_RAY)) {
      // The light has come the way the ray has, through the samples the ray took before this one.
      through = ray.seen;
    } else {
      // There is no light volume when no reach ends beyond what is followed here.
      if (limit > near && globals.light_volume_slices > 0.0) {
        through = lightReaching(i, world - away * (first + near + 0.5 * slice));
        if (through == LIGHT_NOT_FOLLOWED) {
          let span = (limit - near) / f32(FAR_LIGHT_SAMPLES);
          var depth = 0.0;
          for (var j = 0u; j < FAR_LIGHT_SAMPLES; j++) {
            depth += opticalDepthAt(world - away * (first + near + (f32(j) + 0.5) * span), span);
          }
          through = exp(-depth);
        }
      }
      if (through > SPENT_LIGHT && near > 0.0) {
        // As many samples as it takes to have one every half a slice.
        let samples = clamp(u32(ceil(2.0 * near / slice)), 1u, NEAR_LIGHT_SAMPLES);
        let span = near / f32(samples);
        var depth = 0.0;
        for (var j = 0u; j < samples; j++) {
          depth += opticalDepthAt(world - away * (first + (f32(j) + 0.5) * span), span);
        }
        through *= exp(-depth);
      }
    }
    // The angle the light is turned through to reach the eye.
    let cos_angle = dot(away, view);
    var reaching = 0.0;
    var share = 1.0;
    for (var octave = 0u; octave < SCATTERING_OCTAVES; octave++) {
      reaching += share * through * phaseFunction(params.scattering_anisotropy * share, cos_angle);
      share *= 0.5;
      // Going through half as much leaves the square root of what going through all of it does.
      through = sqrt(through);
    }
    scattered += (reaching / SCATTERING_STRENGTHS) * attenuation * params.diffuse * light.diffuse * color;
    scattered += params.ambient * light.ambient;
  }

  // vtkVolumeShaderComposer's blend, in which the first half of the range brings the volumetric
  // model in where there is no surface and the second half brings it in everywhere.
  let blend = params.scattering_blend;
  let surface = exp(-2.0 * blend * steepness * opacity);
  let share = select(2.0 * (1.0 - blend) * surface + 2.0 * blend - 1.0, 2.0 * blend * surface,
    blend < 0.5);
  return mix(lit, scattered, clamp(share, 0.0, 1.0));
}

// What the lights make of a sample. `opacity` is the sample's own, which the volumetric model
// weighs the surface model by, and `ray` is what the march knows of the ray the sample is on.
fn shade(volume_index: u32, color: vec3<f32>, tex_coord: vec3<f32>, gradient: vec3<f32>,
         opacity: f32, ray: Ray) -> vec3<f32> {
  let lit = shadeSurface(volume_index, color, tex_coord, gradient);
  let params = &volumes[volume_index];
  // The volumetric model is each mapper's own to ask for.
  if (!passHas(FLAG_SCATTERING) || params.scattering_blend <= 0.0) {
    return lit;
  }
  let world = (params.volume_matrix * vec4<f32>(tex_coord, 1.0)).xyz;
  // How steep the sample is: the difference vtkVolumeShaderComposer takes across two voxels, as
  // a share of the range of the scalars, over the spacing. The opacity is its own range.
  var slope = gradient / params.spacing;
  if (!volumeHas(params.flags, VOLUME_FLAG_NORMAL_FROM_OPACITY)) {
    slope *= params.scalar_range_scale[params.primary_component];
  }
  return scatter(volume_index, lit, color, world, length(slope), opacity, ray);
}

// The surface model, in which the gradient stands in for the normal of a surface.
// Follows vtkVolumeShaderComposer, whose two formulations disagree on sign conventions, so both
// are written out. `normal` is the gradient, pointing into the volume; a light's `direction`
// points from the light. Two sided lighting, on by default, lets a surface be lit either way.
fn shadeSurface(volume_index: u32, color: vec3<f32>, tex_coord: vec3<f32>,
                gradient: vec3<f32>) -> vec3<f32> {
  let params = &volumes[volume_index];
  let magnitude = length(gradient);
  if (magnitude < 1.0e-6) {
    // No direction to shade along. The ambient term still applies, as it does in OpenGL, where
    // a degenerate gradient becomes a zero normal rather than an unlit sample.
    return params.ambient * color;
  }

  let two_sided = passHas(FLAG_TWO_SIDED_LIGHTING);
  // computeGradient steps one voxel at a time, so it returns a difference per voxel. Scaling by
  // the voxel count restores the space the inverse transpose expects, for anisotropic volumes.
  let extent = max(params.dims - vec3<f32>(1.0), vec3<f32>(1.0));
  let normal =
    normalize((transpose(params.inv_volume_matrix) * vec4<f32>(gradient * extent, 0.0)).xyz);
  let world = (params.volume_matrix * vec4<f32>(tex_coord, 1.0)).xyz;
  // Towards the camera.
  let view = normalize(globals.camera_position - world);

  var lit: vec3<f32>;

  if (passHas(FLAG_DEFAULT_LIGHTING)) {
    // One head light at full intensity. The light's own ambient colour is left out and the
    // ambient term is tinted with the voxel colour instead.
    let light = globals.lights[0];
    let to_light = -light.direction;
    var n_dot_l = dot(normal, to_light);
    let reflected = normalize(2.0 * n_dot_l * normal - to_light);
    let v_dot_r = dot(reflected, view);
    if (n_dot_l < 0.0 && two_sided) {
      n_dot_l = -n_dot_l;
    }
    var diffuse = vec3<f32>(0.0);
    var specular = vec3<f32>(0.0);
    if (n_dot_l > 0.0) {
      diffuse = n_dot_l * params.diffuse * light.diffuse * color;
      specular = pow(max(v_dot_r, 0.0), params.specular_power) * params.specular * light.specular;
    }
    lit = params.ambient * color + diffuse + specular;
  } else {
    var ambient_sum = vec3<f32>(0.0);
    var diffuse_sum = vec3<f32>(0.0);
    var specular_sum = vec3<f32>(0.0);

    for (var i = 0u; i < globals.num_lights; i++) {
      let light = globals.lights[i];
      var attenuation = 1.0;
      // Away from the light, which is what this formulation takes the dot products against.
      var away = light.direction;

      if (light.positional != 0u) {
        let offset = world - light.position;
        let distance = length(offset);
        away = select(light.direction, offset / distance, distance > 1.0e-9);
        attenuation = 1.0 / max(light.attenuation.x + light.attenuation.y * distance +
          light.attenuation.z * distance * distance, 1.0e-9);
        // Per the OpenGL convention a spot light is one whose cone is 90 degrees or less.
        if (light.cone_angle <= 90.0) {
          let cone_dot = dot(away, light.direction);
          if (cone_dot >= cos(radians(light.cone_angle))) {
            attenuation = attenuation * pow(cone_dot, light.exponent);
          } else {
            attenuation = 0.0;
          }
        }
      }

      var n_dot_l = dot(normal, away);
      if (n_dot_l < 0.0 && two_sided) {
        n_dot_l = -n_dot_l;
      }
      if (n_dot_l > 0.0) {
        diffuse_sum += max(0.0, attenuation * n_dot_l) * light.diffuse;
        let reflected = normalize(2.0 * n_dot_l * normal - away);
        var r_dot_v = dot(-view, reflected);
        if (r_dot_v < 0.0 && two_sided) {
          r_dot_v = -r_dot_v;
        }
        if (r_dot_v > 0.0) {
          specular_sum += attenuation * pow(r_dot_v, params.specular_power) * light.specular;
        }
      }
      ambient_sum += light.ambient;
    }

    lit = params.ambient * ambient_sum + params.diffuse * diffuse_sum * color +
      params.specular * specular_sum;
  }

  return lit;
}

//------------------------------------------------------------------------------
// Ray setup
//------------------------------------------------------------------------------

fn unproject(ndc: vec2<f32>, depth: f32) -> vec3<f32> {
  let point = globals.inv_view_projection * vec4<f32>(ndc, depth, 1.0);
  return point.xyz / point.w;
}

fn intersectUnitBox(origin: vec3<f32>, direction: vec3<f32>) -> vec2<f32> {
  let inverse = 1.0 / direction;
  let t0 = (vec3<f32>(0.0) - origin) * inverse;
  let t1 = (vec3<f32>(1.0) - origin) * inverse;
  let t_min = min(t0, t1);
  let t_max = max(t0, t1);
  return vec2<f32>(max(max(t_min.x, t_min.y), t_min.z),
                   min(min(t_max.x, t_max.y), t_max.z));
}

// Clip the ray against the clipping planes of one input, in world space.
fn applyClippingPlanes(volume_index: u32, origin: vec3<f32>, direction: vec3<f32>,
                       range: vec2<f32>) -> vec2<f32> {
  var clipped = range;
  let count = volumes[volume_index].clip_plane_count;
  for (var i = 0u; i < count; i++) {
    let plane = volumes[volume_index].clip_planes[i];
    // Keep the half space where dot(normal, point) + offset >= 0.
    let denominator = dot(plane.xyz, direction);
    let numerator = dot(plane.xyz, origin) + plane.w;
    if (abs(denominator) < 1.0e-9) {
      if (numerator < 0.0) {
        return vec2<f32>(1.0, 0.0);
      }
    } else {
      let hit = -numerator / denominator;
      if (denominator > 0.0) {
        clipped.x = max(clipped.x, hit);
      } else {
        clipped.y = min(clipped.y, hit);
      }
    }
  }
  return clipped;
}

// The iso values, with an open interval either side so the march can walk off both ends.
fn isoValue(index: i32) -> f32 {
  if (index <= 0) {
    return -FAR_AWAY;
  }
  if (index > i32(globals.num_iso_values)) {
    return FAR_AWAY;
  }
  return globals.iso_values[index - 1].x;
}

// The interval a value falls in, counting from one.
fn findIsoInterval(value: f32) -> i32 {
  var index = 0;
  for (var i = 0u; i < globals.num_iso_values; i++) {
    if (value >= globals.iso_values[i].x) {
      index = i32(i) + 1;
    }
  }
  return index;
}

// Colour of one volume at a normalized scalar, shaded if the property asks for it.
fn classify(volume_index: u32, normalized: f32, tex_coord: vec3<f32>, ray: Ray) -> vec4<f32> {
  let params = &volumes[volume_index];
  let component = params.primary_component;
  let value = clamp(normalized, 0.0, 1.0);
  let opacity = opacityOf(volume_index, component, value);
  var color = colorOf(volume_index, component, value);
  if (volumeHas(params.flags, VOLUME_FLAG_SHADE) && opacity > 0.0) {
    let brick = vec3<i32>(floor(voxelOf(volume_index, tex_coord) / params.brick_size));
    let page = pageAt(volume_index, brick);
    var gradient = computeGradient(volume_index, tex_coord, brick, page);
    if (volumeHas(params.flags, VOLUME_FLAG_NORMAL_FROM_OPACITY)) {
      gradient = computeOpacityGradient(volume_index, tex_coord, brick, page);
    }
    color = shade(volume_index, color, tex_coord, gradient, opacity, ray);
  }
  return vec4<f32>(color, opacity);
}

// Window and level over the finished picture. The colour is premultiplied, so the bias has to be
// weighed by the alpha it was multiplied through by.
fn finalColor(color: vec3<f32>, alpha: f32) -> vec4<f32> {
  return vec4<f32>(
    color * globals.final_color_scale + vec3<f32>(globals.final_color_bias * alpha), alpha);
}

fn hash(p: vec2<f32>) -> f32 {
  var p3 = fract(vec3<f32>(p.x, p.y, p.x) * 0.1031);
  p3 += dot(p3, p3.yzx + 33.33);
  return fract((p3.x + p3.y) * p3.z);
}

//------------------------------------------------------------------------------
// Fragment stage
//------------------------------------------------------------------------------

struct RayState {
  color: vec3<f32>,
  alpha: f32,
  // Running scalar and its volume, used by the intensity blend modes.
  value: f32,
  value_volume: u32,
  count: f32,
}

struct FragmentOutput {
  @location(0) color: vec4<f32>,
//VTK::FragmentOutput::SecondDef
}

// Window space depth of the sample at ray parameter \a t, which is a distance from the near plane
// along the ray. A ray that showed nothing reports the far plane, as the OpenGL mapper does.
fn firstHitDepth(near_point: vec3<f32>, direction: vec3<f32>, t: f32, hit: bool) -> f32 {
  if (!hit) {
    return 1.0;
  }
  let clip = globals.view_projection * vec4<f32>(near_point + t * direction, 1.0);
  return clamp(clip.z / clip.w, 0.0, 1.0);
}

// The ids for a sample of \a volume_index at \a tex_coord. A ray that showed nothing writes zeros,
// which leaves whatever the geometry behind it had already claimed.
fn selectionIds(volume_index: u32, tex_coord: vec3<f32>, hit: bool) -> vec4<u32> {
  if (!hit) {
    return vec4<u32>(0u);
  }
  let params = &volumes[volume_index];
  let dims = max(params.dims, vec3<f32>(1.0));
  let voxel = vec3<u32>(clamp(voxelOf(volume_index, tex_coord), vec3<f32>(0.0),
    dims - vec3<f32>(1.0)));
  let extent = vec3<u32>(dims);
  let cell = voxel.z * extent.y * extent.x + voxel.y * extent.x + voxel.x;
  return vec4<u32>(cell + 1u, params.prop_id + 1u, 1u, 1u);
}

@fragment
fn fragmentMain(@builtin(position) frag_coord: vec4<f32>) -> FragmentOutput {
  // Where the ray first had enough opacity to be worth naming, which is what the OpenGL mapper
  // reports too. Anything fainter leaves the ids alone.
  var id_volume = 0u;
  var id_coord = vec3<f32>(0.0);
  var id_t = 0.0;
  var id_found = false;
  var seen_volume = 0u;
  var seen_coord = vec3<f32>(0.0);
  var seen_t = 0.0;
  var seen_any = false;
  let viewport = globals.viewport;
  let ndc = vec2<f32>((frag_coord.x - viewport.x) / viewport.z * 2.0 - 1.0,
                      1.0 - (frag_coord.y - viewport.y) / viewport.w * 2.0);

  let near_point = unproject(ndc, 0.0);
  let far_point = unproject(ndc, 1.0);
  let ray_direction = normalize(far_point - near_point);

  // Stop at the opaque geometry that was rasterized before this pass.
  var t_limit = distance(near_point, far_point);
  if (passHas(FLAG_HAS_DEPTH)) {
    let depth = textureLoad(opaque_depth, vec2<i32>(frag_coord.xy), 0);
    if (depth < 1.0) {
      t_limit = min(t_limit, dot(unproject(ndc, depth) - near_point, ray_direction));
    }
  }
  if (t_limit <= 0.0) {
    discard;
  }

  var t_near_of = array<f32, MAX_VOLUMES>();
  var t_far_of = array<f32, MAX_VOLUMES>();
  var origin_of = array<vec3<f32>, MAX_VOLUMES>();
  var direction_of = array<vec3<f32>, MAX_VOLUMES>();

  var t_first = FAR_AWAY;
  var t_last = 0.0;

  for (var i = 0u; i < VOLUME_COUNT; i++) {
    let params = &volumes[i];
    let origin = (params.inv_volume_matrix * vec4<f32>(near_point, 1.0)).xyz;
    let direction = (params.inv_volume_matrix * vec4<f32>(ray_direction, 0.0)).xyz;
    origin_of[i] = origin;
    direction_of[i] = direction;

    var span = intersectUnitBox(origin, direction);
    span = applyClippingPlanes(i, near_point, ray_direction, span);
    span.x = max(span.x, 0.0);
    span.y = min(span.y, t_limit);

    if (span.x < span.y) {
      t_near_of[i] = span.x;
      t_far_of[i] = span.y;
      t_first = min(t_first, span.x);
      t_last = max(t_last, span.y);
    } else {
      t_near_of[i] = FAR_AWAY;
      t_far_of[i] = 0.0;
    }
  }

  if (t_first >= t_last) {
    discard;
  }

  // A slice is not a march. Each volume contributes the single sample where the ray meets its
  // slice plane, and the samples are composited from the nearest one back.
  if (BLEND_MODE == BLEND_SLICE) {
    var taken = array<u32, MAX_VOLUMES>();
    var slice_color = vec3<f32>(0.0);
    var slice_alpha = 0.0;

    for (var pass_index = 0u; pass_index < VOLUME_COUNT; pass_index++) {
      var nearest = FAR_AWAY;
      var chosen = VOLUME_COUNT;
      for (var i = 0u; i < VOLUME_COUNT; i++) {
        if (taken[i] != 0u) {
          continue;
        }
        let plane = volumes[i].slice_plane;
        let denominator = dot(plane.xyz, ray_direction);
        if (abs(denominator) < 1.0e-9) {
          continue;
        }
        let hit = -(dot(plane.xyz, near_point) + plane.w) / denominator;
        if (hit < t_near_of[i] || hit > t_far_of[i] || hit >= nearest) {
          continue;
        }
        nearest = hit;
        chosen = i;
      }
      if (chosen >= VOLUME_COUNT) {
        break;
      }
      taken[chosen] = 1u;

      let tex_coord = origin_of[chosen] + nearest * direction_of[chosen];
      if ((pageOf(chosen, tex_coord).flags & PAGE_RESIDENT) == 0u ||
          cropped(chosen, tex_coord) || masked(chosen, tex_coord)) {
        continue;
      }
      let params = &volumes[chosen];
      let scalar = sampleScalar(chosen, tex_coord);
      let normalized = normalizeComponent(chosen, params.primary_component, scalar);
      let sample = classify(chosen, normalized, tex_coord, Ray(ray_direction, 1.0 - slice_alpha));
      let remaining = 1.0 - slice_alpha;
      slice_color += remaining * sample.a * sample.rgb;
      slice_alpha += remaining * sample.a;
      if (!seen_any) {
        seen_volume = chosen;
        seen_coord = tex_coord;
        seen_t = nearest;
        seen_any = true;
      }
      if (!id_found && slice_alpha > ID_OPACITY_THRESHOLD) {
        id_volume = chosen;
        id_coord = tex_coord;
        id_t = nearest;
        id_found = true;
      }
    }

    if (slice_alpha <= 0.0) {
      discard;
    }
    var out: FragmentOutput;
    out.color = finalColor(min(slice_color, vec3<f32>(1.0)), min(slice_alpha, 1.0));
//VTK::FragmentOutput::SecondWrite
    return out;
  }

  var state: RayState;
  state.color = vec3<f32>(0.0);
  state.alpha = 0.0;
  state.value = select(-FAR_AWAY, FAR_AWAY, BLEND_MODE == BLEND_MINIMUM_INTENSITY);
  state.value_volume = 0u;
  state.count = 0.0;

  let adaptive = passHas(FLAG_ADAPTIVE);
  let compositing = BLEND_MODE == BLEND_COMPOSITE;
  let skip_empty = compositing && passHas(FLAG_SKIP_EMPTY);
  // The same permission, for the two projections that keep one scalar of the whole ray.
  let skip_settled = !adaptive && passHas(FLAG_SKIP_EMPTY) && !passHas(FLAG_PER_VOLUME_BLEND) &&
    (BLEND_MODE == BLEND_MAXIMUM_INTENSITY || BLEND_MODE == BLEND_MINIMUM_INTENSITY);
  let isosurface = BLEND_MODE == BLEND_ISOSURFACE;

  // Which interval between iso values each volume was last seen in, so that a crossing can be
  // recognised when it happens.
  var iso_interval = array<i32, MAX_VOLUMES>();
  var iso_seen = array<u32, MAX_VOLUMES>();

  // However finely the volumes ask to be sampled, the ray has a fixed step budget. Spread it
  // over the whole span; stopping part way shows as speckle between neighbouring rays.
  let coarsest = (t_last - t_first) / f32(max(globals.max_steps, 2u) - 1u);

  var t = t_first;
  if (passHas(FLAG_JITTER)) {
    t += hash(frag_coord.xy) * globals.jitter_scale;
  }

  // What the projection is sure to reach, found before the march so that it can step over
  // whatever falls short of it from the start rather than from where the ray happens to meet it.
  var bound = state.value;
  if (skip_settled) {
    // No step is longer than this, so a cell the ray spends twice as long in holds a sample
    // that is well inside it.
    var widest = coarsest;
    for (var i = 0u; i < VOLUME_COUNT; i++) {
      widest = max(widest, volumes[i].base_step);
    }
    for (var i = 0u; i < VOLUME_COUNT; i++) {
      bound = projectionBound(i, origin_of[i], direction_of[i], max(t_first, t_near_of[i]),
        min(t_last, t_far_of[i]), 2.0 * widest, bound);
    }
  }

  // The page each volume has the current point in, found once a step and used by both loops
  // below. A volume the point is outside of is left without one.
  var voxel_of = array<vec3<f32>, MAX_VOLUMES>();
  var brick_of = array<vec3<i32>, MAX_VOLUMES>();
  var page_of = array<Page, MAX_VOLUMES>();

  var steps = 0u;
  while (t < t_last && steps < globals.max_steps) {
    steps++;

    // Which volumes contain this point, how finely they want to be sampled, and where the ray
    // could be advanced to if none of them has anything to contribute here.
    var step = FAR_AWAY;
    var skip_to = FAR_AWAY;
    // The step of a volume that is stepped over where its samples are meant to stay evenly
    // spaced, so that the ray lands where it would have had it taken every step on the way.
    var pace = FAR_AWAY;
    var occupied = false;
    var any_active = false;

    for (var i = 0u; i < VOLUME_COUNT; i++) {
      page_of[i].flags = 0u;
      if (t < t_near_of[i]) {
        skip_to = min(skip_to, t_near_of[i]);
        continue;
      }
      if (t >= t_far_of[i]) {
        continue;
      }
      any_active = true;

      let params = &volumes[i];
      let tex_coord = origin_of[i] + t * direction_of[i];

      let voxel = voxelOf(i, tex_coord);
      let brick = brickOf(i, voxel);
      let page = pageAt(i, brick);
      voxel_of[i] = voxel;
      brick_of[i] = brick;
      page_of[i] = page;
      if ((page.flags & PAGE_RESIDENT) == 0u) {
        // The brick has not been brought in. Step over it rather than reading whatever the pool
        // happens to hold; it will be there once the mapper has had a chance to fetch it.
        skip_to = min(skip_to,
          t + blockExit(i, origin_of[i], direction_of[i], t, params.brick_size));
        if (!adaptive) {
          // The samples beyond it stay where they were going to be, as past an empty cell.
          pace = min(pace, params.base_step);
        }
        continue;
      }
      if (adaptive || skip_empty) {
        let cell = cellAt(i, voxel);
        if (skip_empty && cell.x <= globals.empty_threshold) {
          skip_to = min(skip_to,
            t + blockExit(i, origin_of[i], direction_of[i], t, params.cell_size));
          if (!adaptive) {
            // Asked for one sample distance, so the samples stay where they were going to be.
            pace = min(pace, params.base_step);
          }
          continue;
        }
        occupied = true;
        step = min(step, params.base_step * select(1.0,
          mix(globals.max_step_factor, globals.min_step_factor, cell.y), adaptive));
      } else if (skip_settled && !cellCanMove(i, voxel, state.value, bound)) {
        skip_to = min(skip_to,
          t + blockExit(i, origin_of[i], direction_of[i], t, params.cell_size));
        pace = min(pace, params.base_step);
        continue;
      } else {
        occupied = true;
        step = min(step, params.base_step);
      }
    }

    // A volume that is stepped over here still has samples due further on, and they are where
    // its own step puts them only if the ray goes on taking steps no longer than that.
    step = max(min(step, pace), coarsest);

    if (!occupied) {
      if (!any_active && skip_to >= FAR_AWAY) {
        break;
      }
      if (pace < FAR_AWAY && skip_to < FAR_AWAY) {
        // Nothing here that matters. Take as many whole steps as it is to where something might.
        pace = max(pace, coarsest);
        t += pace * max(1.0, ceil((skip_to - t) / pace));
        continue;
      }
      // Nothing here. Jump to wherever something starts, but never stand still.
      t = max(skip_to, t + max(1.0e-6, abs(t) * 1.0e-5));
      continue;
    }

    // Blend the volumes covering this point as media sharing it: opacities multiply and colours
    // are averaged by contribution, so the result does not depend on input connection order.
    var weighted_color = vec3<f32>(0.0);
    var weight_sum = 0.0;
    var transmittance = 1.0;
    var step_opacity = 0.0;
    var step_volume = 0u;
    var step_coord = vec3<f32>(0.0);

    for (var i = 0u; i < VOLUME_COUNT; i++) {
      if ((page_of[i].flags & PAGE_RESIDENT) == 0u) {
        continue;
      }

      let params = &volumes[i];
      let tex_coord = origin_of[i] + t * direction_of[i];
      if (cropped(i, tex_coord) || masked(i, tex_coord)) {
        continue;
      }
      let values = sampleBrick(i, voxel_of[i], brick_of[i], page_of[i]);
      let primary = params.primary_component;
      let scalar = values[primary];
      let normalized = normalizeComponent(i, primary, scalar);

      if (isosurface) {
        // Compared in data units, unclamped: a surface may sit outside the transfer function
        // range, and clamping would collapse it onto an end and lose the crossing order.
        if (iso_seen[i] == 0u) {
          iso_interval[i] = findIsoInterval(scalar);
          iso_seen[i] = 1u;
          continue;
        }
        var crossing = 0.0;
        var crossed = false;
        var interval = clamp(iso_interval[i], 0, i32(globals.num_iso_values));
        if (scalar < isoValue(interval)) {
          crossing = isoValue(interval);
          interval -= 1;
          crossed = true;
        }
        if (scalar > isoValue(interval + 1)) {
          crossing = isoValue(interval + 1);
          interval += 1;
          crossed = true;
        }
        iso_interval[i] = interval;
        if (crossed) {
          let sample = classify(i, normalizeComponent(i, primary, crossing), tex_coord,
            Ray(ray_direction, 1.0 - state.alpha));
          let remaining = 1.0 - state.alpha;
          state.color += remaining * sample.a * sample.rgb;
          state.alpha += remaining * sample.a;
        }
        continue;
      }

      if (!compositing) {
        // Determine which blend mode to use for this volume
        let per_volume_blend = passHas(FLAG_PER_VOLUME_BLEND);
        let volume_blend_mode = select(BLEND_MODE, params.blend_mode, per_volume_blend);

        // The intensity modes work on the scalar rather than on a composited color.
        if (volume_blend_mode == BLEND_MAXIMUM_INTENSITY) {
          if (normalized > state.value) { state.value = normalized; state.value_volume = i; }
        } else if (volume_blend_mode == BLEND_MINIMUM_INTENSITY) {
          if (normalized < state.value) { state.value = normalized; state.value_volume = i; }
        } else {
          if (volume_blend_mode == BLEND_AVERAGE_INTENSITY &&
              (scalar < globals.average_range_minimum ||
               scalar > globals.average_range_maximum)) {
            continue;
          }
          if (state.count == 0.0) { state.value = 0.0; }
          // Independent components each contribute through their own transfer functions,
          // weighed against one another. Summing per sample needs no state.
          if (volumeHas(params.flags, VOLUME_FLAG_INDEPENDENT_COMPONENTS) &&
              componentCount(params.num_components) > 1u) {
            var sum = 0.0;
            for (var c = 0u; c < componentCount(params.num_components); c++) {
              let value = normalizeComponent(i, c, values[c]);
              sum += opacityOf(i, c, value) * value * params.component_weights[c];
            }
            state.value += sum;
          } else {
            state.value += opacityOf(i, primary, normalized) * normalized;
          }
          state.count += 1.0;
        }
        continue;
      }

      // The gradient is measured on the component the acceleration structure follows, which is
      // also the one that carries the surfaces worth shading.
      var gradient = vec3<f32>(0.0);
      var shading_gradient = vec3<f32>(0.0);
      let wants_gradient = volumeHas(params.flags, VOLUME_FLAG_SHADE | VOLUME_FLAG_GRADIENT_OPACITY);
      // A gradient is six more samples, and a sample that shows nothing has no use for one.
      // Where a single opacity lookup settles that, the gradient waits for it.
      let gradient_can_wait =
        !volumeHas(params.flags, VOLUME_FLAG_TRANSFER_2D | VOLUME_FLAG_LABEL_MAP) &&
        (!volumeHas(params.flags, VOLUME_FLAG_INDEPENDENT_COMPONENTS) ||
         componentCount(params.num_components) == 1u);
      if (wants_gradient && !gradient_can_wait) {
        gradient = computeGradient(i, tex_coord, brick_of[i], page_of[i]);
        shading_gradient = gradient;
        if (volumeHas(params.flags, VOLUME_FLAG_NORMAL_FROM_OPACITY)) {
          shading_gradient = computeOpacityGradient(i, tex_coord, brick_of[i], page_of[i]);
        }
      }

      var color = vec3<f32>(0.0);
      var opacity = 0.0;

      if (volumeHas(params.flags, VOLUME_FLAG_TRANSFER_2D)) {
        // One function gives colour and opacity together. Its second axis is the gradient
        // magnitude unless the mapper named an array to use instead.
        var y = 0.0;
        if (volumeHas(params.flags, VOLUME_FLAG_TRANSFER_2D_Y_AXIS_ARRAY)) {
          y = normalizeComponent(i, 1u, values[1]);
        } else {
          let average = (params.spacing.x + params.spacing.y + params.spacing.z) / 3.0;
          let magnitude = length(gradient / (params.spacing * 2.0 / average));
          y = (magnitude - params.gradient_opacity_min[primary]) *
            params.gradient_opacity_scale[primary];
        }
        // Taken as it is, per sample: the OpenGL mapper does not correct a two dimensional
        // transfer function for the sample distance, as it does the one dimensional ones.
        let sample = transfer2DAt(i, primary, normalized, y);
        color = sample.rgb;
        opacity = sample.a;
      } else if (!volumeHas(params.flags, VOLUME_FLAG_INDEPENDENT_COMPONENTS)) {
        // Dependent components describe one colour: the last carries opacity, the rest are
        // colour channels. Two means the first is a scalar to colour, four means the first
        // three are the colour. Each component's tables cover its own data range.
        let last = componentCount(params.num_components) - 1u;
        opacity = opacityOf(i, last, normalizeComponent(i, last, values[last]));
        if (componentCount(params.num_components) == 2u) {
          color = colorOf(i, 0u, normalizeComponent(i, 0u, values[0]));
        } else {
          color = vec3<f32>(normalizeComponent(i, 0u, values[0]),
                            normalizeComponent(i, 1u, values[1]),
                            normalizeComponent(i, 2u, values[2]));
        }
        if (opacity > 0.0) {
          if (wants_gradient) {
            gradient = computeGradient(i, tex_coord, brick_of[i], page_of[i]);
            shading_gradient = gradient;
            if (volumeHas(params.flags, VOLUME_FLAG_NORMAL_FROM_OPACITY)) {
              shading_gradient = computeOpacityGradient(i, tex_coord, brick_of[i], page_of[i]);
            }
          }
          // The step correction belongs to the scalar opacity alone: the OpenGL mapper bakes it
          // into that table and leaves the gradient opacity table untouched.
          opacity = correctOpacity(opacity, step, params.opacity_unit_distance) *
            gradientOpacityOf(i, last, gradient, params.spacing);
        }
      } else if (componentCount(params.num_components) == 1u) {
        opacity = opacityOf(i, 0u, normalized);
        color = colorOf(i, 0u, normalized);
        if (opacity > 0.0) {
          if (wants_gradient) {
            gradient = computeGradient(i, tex_coord, brick_of[i], page_of[i]);
            shading_gradient = gradient;
            if (volumeHas(params.flags, VOLUME_FLAG_NORMAL_FROM_OPACITY)) {
              shading_gradient = computeOpacityGradient(i, tex_coord, brick_of[i], page_of[i]);
            }
          }
          opacity = correctOpacity(opacity, step, params.opacity_unit_distance) *
            gradientOpacityOf(i, 0u, gradient, params.spacing);
        }
      } else {
        // Independent components each carry their own transfer functions and are weighed
        // against one another, following vtkVolumeShaderComposer.
        var weighted = vec3<f32>(0.0);
        var total = 0.0;
        var alphas = vec4<f32>(0.0);
        for (var c = 0u; c < componentCount(params.num_components); c++) {
          let value = normalizeComponent(i, c, values[c]);
          var component_opacity = opacityOf(i, c, value);
          if (component_opacity > 0.0) {
            component_opacity =
              correctOpacity(component_opacity, step, params.opacity_unit_distance) *
              gradientOpacityOf(i, c, gradient, params.spacing);
          }
          alphas[c] = component_opacity;
          total += component_opacity * params.component_weights[c];
        }
        if (total > 0.0) {
          for (var c = 0u; c < componentCount(params.num_components); c++) {
            if (params.component_weights[c] <= 0.0) {
              continue;
            }
            let value = normalizeComponent(i, c, values[c]);
            weighted += colorOf(i, c, value) * alphas[c] * params.component_weights[c];
            opacity += alphas[c] * alphas[c] / total;
          }
          // The weighted sum above is premultiplied by the component opacities, so undo that to
          // get a colour the rest of the march can treat like any other.
          color = weighted / max(opacity, 1.0e-6);
        }
      }

      // A label map names transfer functions per label; mask_blend_factor says how far to go
      // towards them. Label zero is the unlabelled one and keeps the volume's own.
      if (volumeHas(params.flags, VOLUME_FLAG_LABEL_MAP)) {
        let label = labelAt(i, tex_coord);
        if (label > 0u) {
          let labelled = labelTransferAt(i, label, normalized);
          var label_opacity = labelled.a;
          if (label_opacity > 0.0) {
            label_opacity = correctOpacity(label_opacity, step, params.opacity_unit_distance) *
              gradientOpacityOf(i, primary, gradient, params.spacing);
          }
          color = mix(color, labelled.rgb, params.mask_blend_factor);
          opacity = mix(opacity, label_opacity, params.mask_blend_factor);
        }
      }

      if (opacity <= 0.0) {
        continue;
      }
      opacity = clamp(opacity, 0.0, 1.0);

      var sample_color = color;
      if (volumeHas(params.flags, VOLUME_FLAG_SHADE)) {
        sample_color = shade(i, color, tex_coord, shading_gradient, opacity,
          Ray(ray_direction, 1.0 - state.alpha));
      }

      if (!seen_any) {
        seen_volume = i;
        seen_coord = tex_coord;
        seen_t = t;
        seen_any = true;
      }
      if (opacity > step_opacity) {
        step_opacity = opacity;
        step_volume = i;
        step_coord = tex_coord;
      }

      weighted_color += opacity * sample_color;
      weight_sum += opacity;
      transmittance *= 1.0 - opacity;
    }

    if (weight_sum > 0.0) {
      let alpha = 1.0 - transmittance;
      let remaining = 1.0 - state.alpha;
      state.color += remaining * alpha * (weighted_color / weight_sum);
      state.alpha += remaining * alpha;
      if (!id_found && state.alpha > ID_OPACITY_THRESHOLD) {
        id_volume = step_volume;
        id_coord = step_coord;
        id_t = t;
        id_found = true;
      }
      if (state.alpha >= 0.99) {
        break;
      }
    }

    t += step;
  }

  if (!compositing && !isosurface) {
    if (BLEND_MODE == BLEND_MAXIMUM_INTENSITY ||
        BLEND_MODE == BLEND_MINIMUM_INTENSITY) {
      if (state.value <= -FAR_AWAY || state.value >= FAR_AWAY) {
        discard;
      }
      let index = state.value_volume;
      if (!id_found) {
        id_volume = index;
        id_coord = select(seen_coord, id_coord, id_found);
        id_found = seen_any;
      }
      let component = volumes[index].primary_component;
      let value = clamp(state.value, 0.0, 1.0);
      let alpha = opacityOf(index, component, value);
      state.color = colorOf(index, component, value) * alpha;
      state.alpha = alpha;
    } else {
      // The summed and averaged modes report intensity, not color, and cover the proxy opaquely.
      if (state.count == 0.0) {
        discard;
      }
      if (BLEND_MODE == BLEND_AVERAGE_INTENSITY) {
        state.value /= state.count;
      }
      state.color = vec3<f32>(clamp(state.value, 0.0, 1.0));
      state.alpha = 1.0;
    }
  } else {
    state.color = min(state.color, vec3<f32>(1.0));
    state.alpha = min(state.alpha, 1.0);
  }

  // A ray that showed nothing reports the far plane, unless the volume asked for the depth of the
  // face where the ray leaves it instead. That has to be settled before the fragment is thrown
  // away, or the depth it was asked for would never be written.
  if (!seen_any && passHas(FLAG_CLAMP_DEPTH_TO_BACKFACE) && t_last > 0.0) {
    seen_t = t_last;
    seen_any = true;
  }

  if (state.alpha <= 0.0 && !seen_any) {
    discard;
  }

  var out: FragmentOutput;
  out.color = finalColor(state.color, state.alpha);
//VTK::FragmentOutput::SecondWrite
  return out;
}

//------------------------------------------------------------------------------
// Light pass
//------------------------------------------------------------------------------

// Fills the light volume, which the march reads for all but the last of the way to a sample. The
// rest it follows itself, through opticalDepthAt() below.
//
// An invocation is one column of a slab, which is one ray of each of the
// slab's lights, followed from where it enters the slab to where it leaves while what is left of
// it is written down slice by slice. Everything is read the way the march reads it, so that what
// the march would not draw casts no shadow either.

// The most samples the light pass takes of one slice of the light volume.
const MAX_LIGHT_SAMPLES: u32 = 4u;

// Where in the world a coordinate of the given light's slab is.
fn lightVolumePoint(index: u32, uv: vec2<f32>, w: f32) -> vec3<f32> {
  let range = globals.light_volumes[index].depth_range;
  let depth = mix(range.x, range.y, w);
  return (globals.light_volumes[index].light_to_world * vec4<f32>(uv * depth, w, depth)).xyz;
}

// The opacity one volume gives a sample that spans `span` of the world, as the march works it
// out for a sample of its own, without the colour.
fn shadowOpacity(i: u32, tex_coord: vec3<f32>, voxel: vec3<f32>, brick: vec3<i32>, page: Page,
                 span: f32) -> f32 {
  let params = &volumes[i];
  let primary = params.primary_component;
  let components = componentCount(params.num_components);
  let values = sampleBrick(i, voxel, brick, page);
  let normalized = normalizeComponent(i, primary, values[primary]);
  let unit = params.opacity_unit_distance;
  let spacing = params.spacing;

  let own_axis = volumeHas(params.flags, VOLUME_FLAG_TRANSFER_2D) &&
    !volumeHas(params.flags, VOLUME_FLAG_TRANSFER_2D_Y_AXIS_ARRAY);
  var gradient = vec3<f32>(0.0);
  if (volumeHas(params.flags, VOLUME_FLAG_GRADIENT_OPACITY) || own_axis) {
    gradient = computeGradient(i, tex_coord, brick, page);
  }

  var opacity = 0.0;
  if (volumeHas(params.flags, VOLUME_FLAG_TRANSFER_2D)) {
    var y = 0.0;
    if (volumeHas(params.flags, VOLUME_FLAG_TRANSFER_2D_Y_AXIS_ARRAY)) {
      y = normalizeComponent(i, 1u, values[1]);
    } else {
      let average = (spacing.x + spacing.y + spacing.z) / 3.0;
      let magnitude = length(gradient / (spacing * 2.0 / average));
      y = (magnitude - params.gradient_opacity_min[primary]) *
        params.gradient_opacity_scale[primary];
    }
    // The march takes this opacity as that of one of its own samples, whatever their distance.
    opacity = correctOpacity(transfer2DAt(i, primary, normalized, y).a, span, params.base_step);
  } else if (!volumeHas(params.flags, VOLUME_FLAG_INDEPENDENT_COMPONENTS)) {
    let last = components - 1u;
    opacity = correctOpacity(opacityOf(i, last, normalizeComponent(i, last, values[last])), span,
      unit) * gradientOpacityOf(i, last, gradient, spacing);
  } else if (components == 1u) {
    opacity = correctOpacity(opacityOf(i, 0u, normalized), span, unit) *
      gradientOpacityOf(i, 0u, gradient, spacing);
  } else {
    var total = 0.0;
    var alphas = vec4<f32>(0.0);
    for (var c = 0u; c < components; c++) {
      alphas[c] = correctOpacity(opacityOf(i, c, normalizeComponent(i, c, values[c])), span,
        unit) * gradientOpacityOf(i, c, gradient, spacing);
      total += alphas[c] * params.component_weights[c];
    }
    if (total > 0.0) {
      for (var c = 0u; c < components; c++) {
        if (params.component_weights[c] > 0.0) {
          opacity += alphas[c] * alphas[c] / total;
        }
      }
    }
  }

  if (volumeHas(params.flags, VOLUME_FLAG_LABEL_MAP)) {
    let label = labelAt(i, tex_coord);
    if (label > 0u) {
      let label_opacity = correctOpacity(labelTransferAt(i, label, normalized).a, span, unit) *
        gradientOpacityOf(i, primary, gradient, spacing);
      opacity = mix(opacity, label_opacity, params.mask_blend_factor);
    }
  }
  return clamp(opacity, 0.0, 1.0);
}

// The optical depth of `span` of the world at a point: what the volumes there take out of a ray
// of light that goes that far through them.
fn opticalDepthAt(world: vec3<f32>, span: f32) -> f32 {
  var depth = 0.0;
  for (var i = 0u; i < VOLUME_COUNT; i++) {
    let params = &volumes[i];
    // Only what is composited has an opacity that is a share of the light it lets through.
    if (select(BLEND_MODE, params.blend_mode, passHas(FLAG_PER_VOLUME_BLEND)) != BLEND_COMPOSITE) {
      continue;
    }
    let tex_coord = (params.inv_volume_matrix * vec4<f32>(world, 1.0)).xyz;
    if (any(tex_coord < vec3<f32>(0.0)) || any(tex_coord > vec3<f32>(1.0))) {
      continue;
    }
    var kept = true;
    for (var plane = 0u; plane < params.clip_plane_count; plane++) {
      kept = kept && dot(params.clip_planes[plane].xyz, world) + params.clip_planes[plane].w >= 0.0;
    }
    if (!kept || cropped(i, tex_coord) || masked(i, tex_coord)) {
      continue;
    }
    let voxel = voxelOf(i, tex_coord);
    let brick = brickOf(i, voxel);
    let page = pageAt(i, brick);
    // A brick that is not there yet, or a cell the march steps over.
    if ((page.flags & PAGE_RESIDENT) == 0u ||
        (passHas(FLAG_SKIP_EMPTY) && cellAt(i, voxel).x <= globals.empty_threshold)) {
      continue;
    }
    depth -= log(1.0 - min(shadowOpacity(i, tex_coord, voxel, brick, page, span), 0.9999));
  }
  return depth;
}

// The optical depth of one slice of the given light's slab, along the ray of the column at `uv`.
// A column stands for every ray that goes through its texel, not for the one down its middle, so
// its samples are taken in turn from four places about the texel. What only covers a part of the
// texel then casts a part of a shadow, where it would otherwise cast all of one or none.
fn sliceDepth(index: u32, uv: vec2<f32>, slice: f32) -> f32 {
  var places = array<vec2<f32>, 4>(vec2<f32>(-0.375, -0.125), vec2<f32>(0.125, -0.375),
    vec2<f32>(0.375, 0.125), vec2<f32>(-0.125, 0.375));
  let texel = 1.0 / vec2<f32>(textureDimensions(light_store).xy);
  let slices = globals.light_volume_slices;
  let span = distance(lightVolumePoint(index, uv, slice / slices),
    lightVolumePoint(index, uv, (slice + 1.0) / slices));
  let samples = clamp(u32(ceil(span / globals.light_volume_step)), 1u, MAX_LIGHT_SAMPLES);
  var within = 0.0;
  for (var j = 0u; j < samples; j++) {
    let place = uv + places[(u32(slice) * samples + j) % 4u] * texel;
    within += opticalDepthAt(
      lightVolumePoint(index, place, (slice + (f32(j) + 0.5) / f32(samples)) / slices),
      span / f32(samples));
  }
  return within;
}

@compute @workgroup_size(8, 8, 1)
fn lightMain(@builtin(global_invocation_id) id: vec3<u32>) {
  let size = textureDimensions(light_store);
  if (id.x >= size.x || id.y >= size.y) {
    return;
  }
  let slices = u32(globals.light_volume_slices);
  let uv = (vec2<f32>(id.xy) + 0.5) / vec2<f32>(size.xy);
  let first_light = id.z * LIGHTS_PER_SLAB;

  // How many slices of each ray the reach is, less the last of it that the march follows itself.
  var window = vec4<f32>(0.0);
  // The slice the reach begins in, counted from the slice a ray is at, and how far into it. They
  // are worked out once: a sum that is rounded again for every slice may step over a whole number
  // and leave a slice out of what is left behind for good.
  var leaves = vec4<i32>(0);
  var partly = vec4<f32>(0.0);
  for (var channel = 0u; channel < LIGHTS_PER_SLAB; channel++) {
    let light = first_light + channel;
    if (light < globals.num_lights) {
      let ray = distance(lightVolumePoint(light, uv, 0.0), lightVolumePoint(light, uv, 1.0));
      let near = min(nearLight(light), globals.scattering_reach);
      window[channel] = (globals.scattering_reach - near) * f32(slices) / max(ray, 1.0e-12);
      let begins = max(0.5 - window[channel], -f32(slices) - 1.0);
      leaves[channel] = i32(floor(begins));
      partly[channel] = begins - floor(begins);
    }
  }

  // What each ray has gone through before the slice it is at, and before the slice the reach
  // begins in.
  var ahead = vec4<f32>(0.0);
  var behind = vec4<f32>(0.0);
  for (var slice = 0u; slice < slices; slice++) {
    var stored = vec4<f32>(0.0);
    for (var channel = 0u; channel < LIGHTS_PER_SLAB; channel++) {
      let light = first_light + channel;
      if (light >= globals.num_lights) {
        break;
      }
      // A ray the reach covers the whole of only ever gains, so it is left alone once spent.
      var within = 0.0;
      if (window[channel] < f32(slices) || ahead[channel] < SPENT_OPTICAL_DEPTH) {
        within = sliceDepth(light, uv, f32(slice));
      }
      // A slice holds what gets through to its middle from as far back as the reach. That begins
      // part of the way through a slice the ray left earlier, which is gone through again to find
      // out how much of it to leave out.
      var before = 0.0;
      let leaving = i32(slice) + leaves[channel];
      // From the very start of the ray on, so that the first slice is left behind as well.
      if (leaving >= 0) {
        let left = sliceDepth(light, uv, f32(leaving));
        before = behind[channel] + partly[channel] * left;
        behind[channel] += left;
      }
      stored[channel] = exp(-max(ahead[channel] + 0.5 * within - before, 0.0));
      ahead[channel] += within;
    }
    textureStore(light_store, vec3<u32>(id.xy, id.z * slices + slice), stored);
  }
}
