// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// boundary_view holds a view's header, projected segments and screen tiles in
// one buffer. BoundaryEdgesProject.wgsl documents and writes the layout.
fn boundary_segment_distance(p: vec2f, id: u32, owner: u32, side: u32) -> f32 {
  let segment = 8u + 5u * id;
  // Test the owner before loading the endpoints: most segments in a tile
  // belong to other patches.
  let tag = boundary_view[segment + 4u];
  if ((tag & 0x3fffffffu) != owner) { return 3.4e38; }
  // A curved cell can fold in projection. Do not transfer a boundary on its
  // back-facing sheet onto front-facing fragments (or vice versa).
  let segment_side = tag >> 30u;
  if (segment_side != 0u && segment_side != side) { return 3.4e38; }
  let a = vec2f(bitcast<f32>(boundary_view[segment]), bitcast<f32>(boundary_view[segment + 1u]));
  let ab = vec2f(bitcast<f32>(boundary_view[segment + 2u]),
    bitcast<f32>(boundary_view[segment + 3u])) - a;
  let length_squared = dot(ab, ab);
  var t = 0.0;
  if (length_squared > 0.0) {
    t = clamp(dot(p - a, ab) / length_squared, 0.0, 1.0);
  }
  return length(p - (a + t * ab));
}

// boundary is the patch owner and its (first, size) segment range, which the
// vertex stage reads from the topology.
fn boundary_distance(p: vec2f, boundary: vec3u, front: bool) -> f32 {
  let side = select(2u, 1u, front);
  let origin = vec2f(bitcast<f32>(boundary_view[0]), bitcast<f32>(boundary_view[1]));
  let grid = vec4u(boundary_view[2], boundary_view[3], boundary_view[4], boundary_view[5]);
  let xy = min(vec2u(max(p - origin, vec2f(0.0))) / grid.z, grid.xy - 1u);
  let tile = boundary_view[6] + (xy.y * grid.x + xy.x) * (grid.w + 1u);
  let count = boundary_view[tile];
  var distance = 3.4e38;
  if (count > grid.w) {
    // Never truncate a stroke when a dense tile overflows. Topology selection
    // bounds each complete range to 256 segments; larger patches stay analytic.
    for (var i = 0u; i < boundary.z; i++) {
      distance = min(distance, boundary_segment_distance(p, boundary.y + i, boundary.x, side));
    }
  } else {
    for (var i = 0u; i < count; i++) {
      distance = min(distance,
        boundary_segment_distance(p, boundary_view[tile + 1u + i], boundary.x, side));
    }
  }
  return distance;
}
