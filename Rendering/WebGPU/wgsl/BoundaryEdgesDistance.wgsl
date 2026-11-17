// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

fn boundary_segment_distance(p: vec2f, id: u32, owner: u32, side: u32) -> f32 {
  let segment = boundary_projected.segments[id];
  if (segment.owner != owner) { return 3.4e38; }
  // A curved cell can fold in projection. Do not transfer a boundary on its
  // back-facing sheet onto front-facing fragments (or vice versa).
  if (segment.side != 0u && segment.side != side) { return 3.4e38; }
  let ab = segment.endpoints.zw - segment.endpoints.xy;
  let length_squared = dot(ab, ab);
  var t = 0.0;
  if (length_squared > 0.0) {
    t = clamp(dot(p - segment.endpoints.xy, ab) / length_squared, 0.0, 1.0);
  }
  return length(p - (segment.endpoints.xy + t * ab));
}

fn boundary_distance(p: vec2f, owner: u32, front: bool) -> f32 {
  let side = select(2u, 1u, front);
  let grid = boundary_projected.grid;
  let xy = min(vec2u(max(p - boundary_projected.viewport.xy, vec2f(0.0))) / grid.z,
    grid.xy - 1u);
  let tile = (xy.y * grid.x + xy.x) * (grid.w + 1u);
  let count = boundary_tiles[tile];
  var distance = 3.4e38;
  if (count > grid.w) {
    // Never truncate a stroke when a dense tile overflows. Topology selection
    // bounds each complete range to 256 segments; larger patches stay analytic.
    let range = boundary_topology[1] + 2u * owner;
    let first = boundary_topology[range];
    let size = boundary_topology[range + 1u];
    for (var i = 0u; i < size; i++) {
      distance = min(distance, boundary_segment_distance(p, first + i, owner, side));
    }
  } else {
    for (var i = 0u; i < count; i++) {
      distance = min(distance, boundary_segment_distance(p, boundary_tiles[tile + 1u + i], owner, side));
    }
  }
  return distance;
}
