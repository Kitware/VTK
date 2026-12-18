// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

struct Parameters {
  projection: mat4x4f,
  view: mat4x4f,
  model: mat4x4f,
  viewport: vec4f,
  grid: vec4u,
  counts: vec4u,
  clip_count: u32,
  radius: f32,
  padding: vec2u,
  clipping_planes: array<vec4f, 6>,
}
@group(0) @binding(0) var<storage, read> positions: array<f32>;
@group(0) @binding(1) var<storage, read> topology: array<u32>;
// One buffer per view, so that the fragment stage binds a single storage buffer:
//   [0, 8)             viewport origin (f32 bits), grid, tile offset
//   [8, 8 + 5 * n)     n segments: endpoints (f32 bits), owner | side << 30
//   [tile offset, ...) per tile: a count followed by grid.w segment ids
// Keep this layout in sync with BoundaryEdgesDistance.wgsl.
@group(0) @binding(2) var<storage, read_write> view: array<atomic<u32>>;
@group(0) @binding(3) var<uniform> params: Parameters;

const HEADER_SIZE = 8u;
const SEGMENT_SIZE = 5u;
fn tile_offset(tile: u32) -> u32 {
  return HEADER_SIZE + SEGMENT_SIZE * params.counts.x + tile * (params.grid.w + 1u);
}

// A two-dimensional dispatch also handles buffers larger than 65535 workgroups.
fn index(id: vec3u, groups: vec3u) -> u32 {
  return id.x + id.y * groups.x * 64u;
}
@compute @workgroup_size(64)
fn clear_tiles(@builtin(global_invocation_id) id: vec3u,
  @builtin(num_workgroups) groups: vec3u) {
  let tile = index(id, groups);
  if (tile < params.grid.x * params.grid.y) {
    atomicStore(&view[tile_offset(tile)], 0u);
  }
}

// Intersect a segment parameter interval with the positive side of a plane.
fn clip_interval(a: f32, b: f32, interval: vec2f) -> vec2f {
  if (a < 0.0 && b < 0.0) { return vec2f(1.0, 0.0); }
  var result = interval;
  if (a < 0.0) { result.x = max(result.x, a / (a - b)); }
  if (b < 0.0) { result.y = min(result.y, a / (a - b)); }
  return result;
}
fn point(id: u32) -> vec4f {
  return vec4f(positions[3u * id], positions[3u * id + 1u], positions[3u * id + 2u], 1.0);
}
fn pixel(p: vec4f) -> vec2f {
  return params.viewport.xy + (p.xy / p.w * vec2f(0.5, -0.5) + 0.5) * params.viewport.zw;
}

@compute @workgroup_size(64)
fn project_edges(@builtin(global_invocation_id) id: vec3u,
  @builtin(num_workgroups) groups: vec3u) {
  let segment_id = index(id, groups);
  if (segment_id >= params.counts.x) { return; }
  if (segment_id == 0u) {
    atomicStore(&view[0], bitcast<u32>(params.viewport.x));
    atomicStore(&view[1], bitcast<u32>(params.viewport.y));
    atomicStore(&view[2], params.grid.x);
    atomicStore(&view[3], params.grid.y);
    atomicStore(&view[4], params.grid.z);
    atomicStore(&view[5], params.grid.w);
    atomicStore(&view[6], tile_offset(0u));
  }
  // Owner zero marks a culled segment: no fragment searches for it.
  let segment = HEADER_SIZE + SEGMENT_SIZE * segment_id;
  atomicStore(&view[segment + 4u], 0u);
  let offset = params.counts.w + 4u * segment_id;
  let a = point(topology[offset]);
  let b = point(topology[offset + 1u]);
  var interval = vec2f(0.0, 1.0);
  for (var i = 0u; i < params.clip_count; i++) {
    interval = clip_interval(dot(a, params.clipping_planes[i]),
      dot(b, params.clipping_planes[i]), interval);
  }
  // Compose the model and view first, as the surface does, so large coordinates lose the same
  // precision on both. Some drivers reorder a product of matrices despite parentheses, so multiply
  // column by column.
  let model_view = mat4x4<f32>(
    params.view * params.model[0],
    params.view * params.model[1],
    params.view * params.model[2],
    params.view * params.model[3]);
  let transform = mat4x4<f32>(
    params.projection * model_view[0],
    params.projection * model_view[1],
    params.projection * model_view[2],
    params.projection * model_view[3]);
  let ca = transform * a;
  let cb = transform * b;
  // Clip before dividing by w. Expand the lateral frustum by the stroke radius.
  let extent = vec2f(1.0) + 2.0 * params.radius / params.viewport.zw;
  interval = clip_interval(ca.z, cb.z, interval);
  interval = clip_interval(ca.w - ca.z, cb.w - cb.z, interval);
  interval = clip_interval(ca.w * extent.x + ca.x, cb.w * extent.x + cb.x, interval);
  interval = clip_interval(ca.w * extent.x - ca.x, cb.w * extent.x - cb.x, interval);
  interval = clip_interval(ca.w * extent.y + ca.y, cb.w * extent.y + cb.y, interval);
  interval = clip_interval(ca.w * extent.y - ca.y, cb.w * extent.y - cb.y, interval);
  if (interval.x > interval.y) { return; }
  let clipped_a = mix(ca, cb, interval.x);
  let clipped_b = mix(ca, cb, interval.y);
  if (clipped_a.w <= 0.0 || clipped_b.w <= 0.0) { return; }
  let pa = pixel(clipped_a);
  let pb = pixel(clipped_b);
  atomicStore(&view[segment], bitcast<u32>(pa.x));
  atomicStore(&view[segment + 1u], bitcast<u32>(pa.y));
  atomicStore(&view[segment + 2u], bitcast<u32>(pb.x));
  atomicStore(&view[segment + 3u], bitcast<u32>(pb.y));
  var side = 0u;
  let third = topology[offset + 3u];
  if (third != 0xffffffffu) {
    let cc = transform * point(third);
    // Homogeneous coordinates preserve winding even when clipping crosses w=0.
    let orientation = dot(vec3f(ca.xy, ca.w),
      cross(vec3f(cb.xy, cb.w), vec3f(cc.xy, cc.w)));
    side = select(2u, 1u, orientation >= 0.0);
  }
  atomicStore(&view[segment + 4u], topology[offset + 2u] | (side << 30u));
  let lo = min(pa, pb) - params.radius - params.viewport.xy;
  let hi = max(pa, pb) + params.radius - params.viewport.xy;
  if (any(hi < vec2f(0.0)) || any(lo > params.viewport.zw)) { return; }
  let first = vec2u(max(lo, vec2f(0.0))) / params.grid.z;
  let last = min(vec2u(max(hi, vec2f(0.0))) / params.grid.z, params.grid.xy - 1u);
  for (var y = first.y; y <= last.y; y++) {
    for (var x = first.x; x <= last.x; x++) {
      let tile = tile_offset(y * params.grid.x + x);
      let slot = atomicAdd(&view[tile], 1u);
      if (slot < params.grid.w) {
        atomicStore(&view[tile + 1u + slot], segment_id);
      }
    }
  }
}
