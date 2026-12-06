// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// Slices a 3D image on the GPU for vtkWebGPUImageResliceMapper.
//
// The geometry is the polygon that the slice plane (or slab) cuts from the image, in the two
// dimensional coordinate system of the slice. Each fragment turns its slice coordinates into a
// continuous voxel index, reads the voxels around it with textureLoad, and interpolates them
// here. Nothing is filtered by the hardware, so integer formats keep their exact values and no
// optional device feature is needed.
//
// VTK_VOLUME_SAMPLE_TYPE is replaced by f32, i32 or u32 to match the format of the texture.

const MAX_POLYGON_POINTS: u32 = 32u;
const POLYGON_TRIANGLES: u32 = 30u;

// The slab loop needs a bound that is known when the shader is compiled.
const MAX_SLAB_SAMPLES: u32 = 4096u;
// One more than the base 2 logarithm of MAX_SLAB_SAMPLES.
const SLAB_CASCADE_LEVELS: u32 = 13u;

const INTERPOLATION_NEAREST: u32 = 0u;
const INTERPOLATION_LINEAR: u32 = 1u;
const INTERPOLATION_CUBIC: u32 = 2u;

const SLAB_MIN: u32 = 0u;
const SLAB_MAX: u32 = 1u;
const SLAB_MEAN: u32 = 2u;
const SLAB_SUM: u32 = 3u;

const COLOR_SHIFT_SCALE: u32 = 0u;
const COLOR_TABLE_COMPONENT: u32 = 1u;
const COLOR_TABLE_MAGNITUDE: u32 = 2u;

// Fill the slice plane around the image, and the parts of a slab with no samples.
const FLAG_BACKGROUND: u32 = 1u;
const FLAG_CHECKERBOARD: u32 = 2u;
// Draw an opaque color under the image.
const FLAG_BACKING: u32 = 4u;
// Draw the image itself. A vtkImageStack turns this off for its matte pass.
const FLAG_IMAGE: u32 = 8u;
// The lookup table holds samples to interpolate between instead of one color per bin.
const FLAG_INTERPOLATED_TABLE: u32 = 16u;
// The background around the image is as transparent as the image, as when the reslice filter
// of the superclass writes it. Otherwise it is an opaque polygon.
const FLAG_BACKGROUND_FROM_RESLICE: u32 = 32u;

const MAX_CLIPPING_PLANES: u32 = 6u;

const REGION_IMAGE: u32 = 0u;
const REGION_BACKGROUND: u32 = 1u;

struct ResliceUniforms
{
  // Slice coordinates (x, y, 0, 1) to clip coordinates.
  slice_to_clip: mat4x4<f32>,
  // Slice coordinates (x, y, s, 1) to continuous texel index, where s counts slab samples from
  // the center of the slab.
  slice_to_index: mat4x4<f32>,
  // The range of indices a sample may have, which includes the border.
  bounds_min: vec4<f32>,
  bounds_max: vec4<f32>,
  // x, y: shift and scale used without a lookup table. z, w: the same for the lookup table,
  // where the scale gives a table index.
  color_shift_scale: vec4<f32>,
  background_color: vec4<f32>,
  // a: the alpha of a lookup table that takes the components for colors as they are.
  backing_color: vec4<f32>,
  // x, y: spacing. z, w: offset. All in slice coordinates.
  checkerboard: vec4<f32>,
  // x: opacity. y: light reaching the slice. z: factor applied to the composited slab.
  // w: upper end of the range of the lookup table.
  material: vec4<f32>,
  // x: interpolation. y: slab mode. z: slab samples. w: flags.
  modes: vec4<u32>,
  // x: components. y: color mode. z: the component to look up, or the number of components that
  // make up the magnitude. w: polygon points.
  counts: vec4<u32>,
  // x: size of the lookup table. y: texel for values below its range. z: texel for values above,
  // which the texel for NaN follows.
  // w: clipping planes.
  table: vec4<u32>,
  // x: id of the prop for the hardware selector. y: one when it selects points, zero for cells.
  // z: the number of layers along z, of points or of cells, whose ids fit a signed 32 bit
  // integer after one is added.
  ids: vec4<u32>,
  // The size of the whole image in voxels, and where the first texel lies in it. The two differ
  // from the texture when it only holds a part of the image.
  whole_dimensions: vec4<u32>,
  texel_offset: vec4<i32>,
  // The last texel of the part of the image the texture holds, which with Streaming may be
  // smaller than the texture.
  last_texel: vec4<i32>,
  // Clipping planes in slice coordinates. A fragment is kept where (x, y, 0, 1) is on the
  // positive side of all of them.
  clipping_planes: array<vec4<f32>, 6>,
  // Polygon points. x, y: on the polygon. z, w: pushed far outward, for the background.
  points: array<vec4<f32>, 32>,
}

@group(0) @binding(0) var<uniform> reslice: ResliceUniforms;
@group(0) @binding(1) var volume: texture_3d<VTK_VOLUME_SAMPLE_TYPE>;
@group(0) @binding(2) var color_table: texture_2d<f32>;

struct VertexOutput
{
  @builtin(position) position: vec4<f32>,
  @location(0) slice_position: vec2<f32>,
  @location(1) @interpolate(flat) region: u32,
}

struct FragmentOutput
{
  @location(0) color: vec4<f32>,
  @location(1) ids: vec4<u32>,
}

// The draw call always has the same number of vertices so that a recorded render bundle stays
// valid while the polygon changes. Triangles the polygon does not need collapse to a point.
@vertex
fn vertexMain(@builtin(vertex_index) vertex_id: u32) -> VertexOutput
{
  var output: VertexOutput;
  output.position = vec4<f32>(0.0, 0.0, 0.0, 1.0);
  output.slice_position = vec2<f32>(0.0);
  output.region = REGION_IMAGE;

  let point_count = min(reslice.counts.w, MAX_POLYGON_POINTS);
  if (point_count < 3u)
  {
    return output;
  }

  let triangle = vertex_id / 3u;
  let corner = vertex_id % 3u;
  var position: vec2<f32>;
  if (triangle < POLYGON_TRIANGLES)
  {
    // A fan around the first point.
    if (triangle >= point_count - 2u)
    {
      return output;
    }
    let index = select(triangle + corner, 0u, corner == 0u);
    position = reslice.points[index].xy;
  }
  else
  {
    // Two triangles per polygon edge, between the edge and the same edge pushed outward.
    let background_triangle = triangle - POLYGON_TRIANGLES;
    let edge = background_triangle / 2u;
    if ((reslice.modes.w & FLAG_BACKGROUND) == 0u || edge >= point_count)
    {
      return output;
    }
    let first = reslice.points[edge];
    let second = reslice.points[(edge + 1u) % point_count];
    var corners: array<vec2<f32>, 3>;
    if (background_triangle % 2u == 0u)
    {
      corners = array<vec2<f32>, 3>(first.xy, first.zw, second.xy);
    }
    else
    {
      corners = array<vec2<f32>, 3>(second.xy, first.zw, second.zw);
    }
    position = corners[corner];
    output.region = REGION_BACKGROUND;
  }

  output.position = reslice.slice_to_clip * vec4<f32>(position, 0.0, 1.0);
  output.slice_position = position;
  return output;
}

fn fetch(index: vec3<i32>) -> vec4<f32>
{
  return vec4<f32>(textureLoad(volume, clamp(index, vec3<i32>(0), reslice.last_texel.xyz), 0));
}

// vtkInterpolationMath adds a large bias to a position before it takes the voxel and the
// fraction from it, which rounds the position to 1/65536 of a voxel. A position that close to
// a voxel therefore is that voxel, with no fraction of the next one.
fn quantize(position: vec3<f32>) -> vec3<f32>
{
  return round(position * 65536.0) / 65536.0;
}

fn sampleNearest(position: vec3<f32>) -> vec4<f32>
{
  return fetch(vec3<i32>(floor(quantize(position) + vec3<f32>(0.5))));
}

// vtkImageInterpolator does not read the next voxel when the fraction is zero, which matters
// when that voxel is NaN: its product with zero would still be NaN.
fn blend(first: vec4<f32>, second: vec4<f32>, fraction: f32) -> vec4<f32>
{
  if (fraction <= 0.0)
  {
    return first;
  }
  return mix(first, second, fraction);
}

fn sampleLinear(position: vec3<f32>) -> vec4<f32>
{
  let rounded = quantize(position);
  let base = floor(rounded);
  let f = rounded - base;
  let i = vec3<i32>(base);
  let c00 = blend(fetch(i), fetch(i + vec3<i32>(1, 0, 0)), f.x);
  let c10 = blend(fetch(i + vec3<i32>(0, 1, 0)), fetch(i + vec3<i32>(1, 1, 0)), f.x);
  let c01 = blend(fetch(i + vec3<i32>(0, 0, 1)), fetch(i + vec3<i32>(1, 0, 1)), f.x);
  let c11 = blend(fetch(i + vec3<i32>(0, 1, 1)), fetch(i + vec3<i32>(1, 1, 1)), f.x);
  return blend(blend(c00, c10, f.y), blend(c01, c11, f.y), f.z);
}

// The weights of vtkTricubicInterpWeights, for the voxels at -1, 0, 1 and 2.
fn cubicWeights(f: f32) -> vec4<f32>
{
  let fm1 = f - 1.0;
  let fd2 = f * 0.5;
  let ft3 = f * 3.0;
  return vec4<f32>(-fd2 * fm1 * fm1, ((ft3 - 2.0) * fd2 - 1.0) * fm1,
    -((ft3 - 4.0) * f - 1.0) * fd2, f * fd2 * fm1);
}

fn sampleCubic(position: vec3<f32>) -> vec4<f32>
{
  let rounded = quantize(position);
  let base = floor(rounded);
  let f = rounded - base;
  let i = vec3<i32>(base);
  let wx = cubicWeights(f.x);
  let wy = cubicWeights(f.y);
  let wz = cubicWeights(f.z);
  // Voxels with no weight are left out, as on the CPU, so that a NaN among them does not
  // spread.
  var result = vec4<f32>(0.0);
  for (var k = 0; k < 4; k++)
  {
    if (wz[k] == 0.0)
    {
      continue;
    }
    var slice = vec4<f32>(0.0);
    for (var j = 0; j < 4; j++)
    {
      if (wy[j] == 0.0)
      {
        continue;
      }
      let row = i + vec3<i32>(0, j - 1, k - 1);
      var line = vec4<f32>(0.0);
      for (var l = 0; l < 4; l++)
      {
        if (wx[l] != 0.0)
        {
          line += wx[l] * fetch(row + vec3<i32>(l - 1, 0, 0));
        }
      }
      slice += wy[j] * line;
    }
    result += wz[k] * slice;
  }
  return result;
}

fn sampleVolume(position: vec3<f32>) -> vec4<f32>
{
  switch (reslice.modes.x)
  {
    case INTERPOLATION_LINEAR
    {
      return sampleLinear(position);
    }
    case INTERPOLATION_CUBIC
    {
      return sampleCubic(position);
    }
    default
    {
      return sampleNearest(position);
    }
  }
}

fn insideBounds(position: vec3<f32>) -> bool
{
  return all(position >= reslice.bounds_min.xyz) && all(position <= reslice.bounds_max.xyz);
}

struct SlabResult
{
  value: vec4<f32>,
  count: u32,
}

// Composite the samples of the slab the way vtkImageReslice does: only samples inside the image
// take part, and the mean and the sum use the trapezoid rule over the samples that did.
fn sampleSlab(slice_position: vec2<f32>) -> SlabResult
{
  var result: SlabResult;
  let center = (reslice.slice_to_index * vec4<f32>(slice_position, 0.0, 1.0)).xyz;
  let sample_count = clamp(reslice.modes.z, 1u, MAX_SLAB_SAMPLES);
  if (sample_count == 1u)
  {
    if (insideBounds(center))
    {
      result.value = sampleVolume(center) * reslice.material.z;
      result.count = 1u;
    }
    return result;
  }

  let step = reslice.slice_to_index[2].xyz;
  let first_offset = -0.5 * f32(sample_count - 1u);
  // Adding the samples one after the other rounds the running sum at every step, and over a
  // slab those errors add up to what a narrow window shows. The sums are therefore made in a
  // cascade: entry n of these arrays is the sum of a block of 2^n samples, and two blocks of
  // one size merge into one of the next, so that a sample goes through a dozen additions at
  // most.
  //
  // There are two of them because a 32 bit float holds neither the sum of a few hundred 16 bit
  // values that differ little, nor the sum of their differences from the first one when they
  // differ a lot. The values are summed both ways, and the result is taken from the sum that
  // stayed smaller, which is the one that lost less.
  var plain_blocks: array<vec4<f32>, SLAB_CASCADE_LEVELS>;
  var difference_blocks: array<vec4<f32>, SLAB_CASCADE_LEVELS>;
  var first = vec4<f32>(0.0);
  var last = vec4<f32>(0.0);
  var smallest = vec4<f32>(0.0);
  var largest = vec4<f32>(0.0);
  var count = 0u;
  for (var i = 0u; i < sample_count; i++)
  {
    let position = center + (first_offset + f32(i)) * step;
    if (!insideBounds(position))
    {
      continue;
    }
    let value = sampleVolume(position);
    if (count == 0u)
    {
      first = value;
      smallest = value;
      largest = value;
    }
    // vtkImageReslice keeps what it has when that compares smaller, or larger, than the sample,
    // and takes the sample otherwise. A comparison with NaN is never true, so a NaN replaces
    // what was there, and whatever follows a NaN replaces it in turn.
    smallest = select(min(smallest, value), value, nanMask(smallest) | nanMask(value));
    largest = select(max(largest, value), value, nanMask(largest) | nanMask(value));
    last = value;
    var plain_block = value;
    var difference_block = value - first;
    var level = 0u;
    // Every set bit of the number of samples so far is a block waiting to be merged.
    for (var waiting = count; (waiting & 1u) != 0u; waiting >>= 1u)
    {
      plain_block += plain_blocks[level];
      difference_block += difference_blocks[level];
      level++;
    }
    plain_blocks[level] = plain_block;
    difference_blocks[level] = difference_block;
    count++;
  }
  result.count = count;
  if (count == 0u)
  {
    return result;
  }

  var value = first;
  if (count > 1u)
  {
    var plain_sum = vec4<f32>(0.0);
    var difference_sum = vec4<f32>(0.0);
    for (var level = 0u; level < SLAB_CASCADE_LEVELS; level++)
    {
      if (((count >> level) & 1u) != 0u)
      {
        plain_sum += plain_blocks[level];
        difference_sum += difference_blocks[level];
      }
    }
    // The trapezoid rule over count samples: the samples at the ends count half. It is written
    // once for the samples themselves and once with every sample taken as first + difference.
    let steps = f32(count - 1u);
    let plain = plain_sum - 0.5 * (first + last);
    let differences = difference_sum - 0.5 * (last - first);
    let use_differences = abs(differences) <= abs(plain);
    switch (reslice.modes.y)
    {
      case SLAB_MIN
      {
        value = smallest;
      }
      case SLAB_MAX
      {
        value = largest;
      }
      case SLAB_MEAN
      {
        value = select(plain / steps, first + differences / steps, use_differences);
      }
      default
      {
        value = select(plain, first * steps + differences, use_differences);
      }
    }
  }
  result.value = value * reslice.material.z;
  return result;
}

// Comparisons with NaN are not dependable in a shader, the bits are.
fn isNan(value: f32) -> bool
{
  return (bitcast<u32>(value) & 0x7fffffffu) > 0x7f800000u;
}

fn nanMask(value: vec4<f32>) -> vec4<bool>
{
  return (bitcast<vec4<u32>>(value) & vec4<u32>(0x7fffffffu)) > vec4<u32>(0x7f800000u);
}

fn lookup(scalar: f32) -> vec4<f32>
{
  let size = reslice.table.x;
  if (isNan(scalar))
  {
    // The color the table has for NaN comes after the one for values above its range.
    return textureLoad(color_table, vec2<u32>(reslice.table.z + 1u, 0u), 0);
  }
  let position = (scalar + reslice.color_shift_scale.z) * reslice.color_shift_scale.w;
  if (position < 0.0)
  {
    return textureLoad(color_table, vec2<u32>(reslice.table.y, 0u), 0);
  }
  if ((reslice.modes.w & FLAG_INTERPOLATED_TABLE) != 0u)
  {
    // The entries are samples of a function made of straight segments, taken at regular steps
    // that include the ends of every segment.
    let last = size - 1u;
    if (scalar > reslice.material.w)
    {
      return textureLoad(color_table, vec2<u32>(reslice.table.z, 0u), 0);
    }
    let lower = min(u32(position), last);
    let upper = min(lower + 1u, last);
    return mix(textureLoad(color_table, vec2<u32>(lower, 0u), 0),
      textureLoad(color_table, vec2<u32>(upper, 0u), 0), position - f32(lower));
  }
  if (scalar > reslice.material.w)
  {
    return textureLoad(color_table, vec2<u32>(reslice.table.z, 0u), 0);
  }
  return textureLoad(color_table, vec2<u32>(min(u32(position), size - 1u), 0u), 0);
}

// What vtkImageMapper3D does to a pixel: without a lookup table the components are luminance,
// luminance and alpha, RGB or RGBA after a shift and a scale; with one, a scalar picks a color.
fn mapColor(value: vec4<f32>) -> vec4<f32>
{
  let components = reslice.counts.x;
  switch (reslice.counts.y)
  {
    case COLOR_TABLE_COMPONENT
    {
      return lookup(value[min(reslice.counts.z, 3u)]);
    }
    case COLOR_TABLE_MAGNITUDE
    {
      var squares = 0.0;
      for (var c = 0u; c < min(reslice.counts.z, 4u); c++)
      {
        squares += value[c] * value[c];
      }
      return lookup(sqrt(squares));
    }
    default
    {
      let scaled = clamp((value + vec4<f32>(reslice.color_shift_scale.x)) *
          reslice.color_shift_scale.y,
        vec4<f32>(0.0), vec4<f32>(1.0));
      let table_alpha = reslice.backing_color.a;
      switch (components)
      {
        case 1u
        {
          return vec4<f32>(scaled.xxx, table_alpha);
        }
        case 2u
        {
          return vec4<f32>(scaled.xxx, scaled.y * table_alpha);
        }
        case 3u
        {
          return vec4<f32>(scaled.xyz, table_alpha);
        }
        default
        {
          return vec4<f32>(scaled.xyz, scaled.w * table_alpha);
        }
      }
    }
  }
}

// The CPU mappers make colors of 8 bits per component, rounded to the nearest. That decides
// whether a faint alpha is nothing at all, which in turn decides whether the fragment is drawn.
fn toBytes(color: vec4<f32>) -> vec4<f32>
{
  return floor(color * 255.0 + vec4<f32>(0.5)) / 255.0;
}

// True for the squares of the checkerboard that are left out.
fn checkerboardHides(slice_position: vec2<f32>) -> bool
{
  let cell = floor((slice_position - reslice.checkerboard.zw) / reslice.checkerboard.xy);
  let parity = cell.x + cell.y;
  return parity - 2.0 * floor(parity * 0.5) > 0.5;
}

// The id of the point or of the cell of the image in the middle of the slab, which names the
// fragment for the hardware selector.
struct SelectionId
{
  id: u32,
  // False in the layers of an image whose ids do not fit the integer the selector reads.
  fits: bool,
}

fn selectionId(slice_position: vec2<f32>) -> SelectionId
{
  let center = (reslice.slice_to_index * vec4<f32>(slice_position, 0.0, 1.0)).xyz +
    vec3<f32>(reslice.texel_offset.xyz);
  let points = vec3<i32>(reslice.whole_dimensions.xyz);
  if (reslice.ids.y != 0u)
  {
    let point = vec3<u32>(
      clamp(vec3<i32>(floor(center + vec3<f32>(0.5))), vec3<i32>(0), points - vec3<i32>(1)));
    if (point.z >= reslice.ids.z)
    {
      return SelectionId(0u, false);
    }
    return SelectionId(point.x + u32(points.x) * (point.y + u32(points.y) * point.z), true);
  }
  // A flat image still has one layer of cells.
  let cells = max(points - vec3<i32>(1), vec3<i32>(1));
  let cell = vec3<u32>(clamp(vec3<i32>(floor(center)), vec3<i32>(0), cells - vec3<i32>(1)));
  if (cell.z >= reslice.ids.z)
  {
    return SelectionId(0u, false);
  }
  return SelectionId(cell.x + u32(cells.x) * (cell.y + u32(cells.y) * cell.z), true);
}

@fragment
fn fragmentMain(input: VertexOutput) -> FragmentOutput
{
  var output: FragmentOutput;
  // Only a fragment of the image is something to select. The background around it and the
  // backing carry the id of the prop and nothing else, which the selector does not take for a
  // hit.
  output.ids = vec4<u32>(0u, reslice.ids.x, 0u, 0u);

  let plane_count = min(reslice.table.w, MAX_CLIPPING_PLANES);
  for (var i = 0u; i < plane_count; i++)
  {
    if (dot(reslice.clipping_planes[i], vec4<f32>(input.slice_position, 0.0, 1.0)) < 0.0)
    {
      discard;
    }
  }

  let flags = reslice.modes.w;
  let light = reslice.material.y;
  // Where the reslice filter of the superclass would write the background into the image, it
  // has the opacity the lookup table gives its color, and that of the prop. Where the
  // superclass draws a polygon around the image instead, that polygon is opaque.
  var background = vec4<f32>(reslice.background_color.rgb * light, 1.0);
  if ((flags & FLAG_BACKGROUND_FROM_RESLICE) != 0u)
  {
    background.a = reslice.background_color.a * reslice.material.x;
  }
  // The checkerboard is drawn in the mode in which the superclass has one, which is the mode in
  // which its reslice filter also fills in the background. The squares it hides are hidden
  // from all of that image, background included.
  let hidden = (flags & FLAG_CHECKERBOARD) != 0u && checkerboardHides(input.slice_position);
  if (input.region == REGION_BACKGROUND)
  {
    if (background.a <= 0.0 || hidden)
    {
      discard;
    }
    output.color = background;
    return output;
  }

  var color = vec4<f32>(0.0);
  var drawn = false;
  if ((flags & FLAG_IMAGE) != 0u && !hidden)
  {
    let slab = sampleSlab(input.slice_position);
    if (slab.count == 0u)
    {
      if ((flags & FLAG_BACKGROUND) != 0u)
      {
        color = background;
        drawn = true;
      }
    }
    else
    {
      let mapped = toBytes(mapColor(slab.value));
      color = vec4<f32>(mapped.rgb * light, mapped.a * reslice.material.x);
      drawn = true;

      // A voxel without any opacity is not something to select, whatever is drawn under it.
      let selection = selectionId(input.slice_position);
      if (color.a > 0.0 && selection.fits)
      {
        output.ids = vec4<u32>(selection.id + 1u, reslice.ids.x, 1u, 1u);
      }
    }
  }
  if ((flags & FLAG_BACKING) != 0u)
  {
    color = vec4<f32>(mix(reslice.backing_color.rgb * light, color.rgb, color.a), 1.0);
    drawn = true;
  }
  // A fragment without any opacity leaves no color, no depth and no id behind, as with the
  // shader vtkOpenGLImageSliceMapper draws with.
  if (!drawn || color.a <= 0.0)
  {
    discard;
  }
  output.color = color;
  return output;
}
