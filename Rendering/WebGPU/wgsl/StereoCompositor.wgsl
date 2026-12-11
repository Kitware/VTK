// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
struct StereoOptions {
  mode: u32,
  left_mask: u32,
  right_mask: u32,
  padding: u32,
  anaglyph: array<vec4<u32>, 256>,
}

@group(0) @binding(0) var<uniform> options: StereoOptions;
@group(0) @binding(1) var left_eye: texture_2d<f32>;
@group(0) @binding(2) var right_eye: texture_2d<f32>;

@vertex
fn vertexMain(@builtin(vertex_index) vertex_id: u32) -> @builtin(position) vec4<f32> {
  var coords = array<vec2<f32>, 4>(
    vec2<f32>(-1.0, -1.0), vec2<f32>(-1.0, 1.0),
    vec2<f32>(1.0, -1.0), vec2<f32>(1.0, 1.0));
  return vec4<f32>(coords[vertex_id], 1.0, 1.0);
}

fn to_bytes(c: vec4<f32>) -> vec3<u32> {
  return vec3<u32>(round(c.rgb * 255.0));
}

fn from_bytes(b: vec3<u32>) -> vec4<f32> {
  return vec4<f32>(vec3<f32>(b) / 255.0, 1.0);
}

fn anaglyph_average(b: vec3<u32>) -> u32 {
  return options.anaglyph[b.r].x + options.anaglyph[b.g].y + options.anaglyph[b.b].z;
}

@fragment
fn fragmentMain(@builtin(position) position: vec4<f32>) -> @location(0) vec4<f32> {
  let dims = vec2<i32>(textureDimensions(left_eye));
  let p = vec2<i32>(position.xy);
  let x = p.x;
  let y = dims.y - 1 - p.y;            // VTK row: 0 is the bottom
  var use_right = false;
  switch options.mode {
    case 2u: {                          // VTK_STEREO_RED_BLUE
      let l = to_bytes(textureLoad(left_eye, p, 0));
      let r = to_bytes(textureLoad(right_eye, p, 0));
      return from_bytes(vec3<u32>((l.r + l.g + l.b) / 3u, 0u, (r.r + r.g + r.b) / 3u));
    }
    case 7u: {                          // VTK_STEREO_ANAGLYPH
      let l = to_bytes(textureLoad(left_eye, p, 0));
      let r = to_bytes(textureLoad(right_eye, p, 0));
      let ave_l = anaglyph_average(l);
      let ave_r = anaglyph_average(r);
      var rgb = vec3<u32>(0u);          // channels in neither mask are black
      if ((options.left_mask & 4u) != 0u) { rgb.r = options.anaglyph[l.r].w + ave_l; }
      if ((options.left_mask & 2u) != 0u) { rgb.g = options.anaglyph[l.g].w + ave_l; }
      if ((options.left_mask & 1u) != 0u) { rgb.b = options.anaglyph[l.b].w + ave_l; }
      if ((options.right_mask & 4u) != 0u) { rgb.r = options.anaglyph[r.r].w + ave_r; }
      if ((options.right_mask & 2u) != 0u) { rgb.g = options.anaglyph[r.g].w + ave_r; }
      if ((options.right_mask & 1u) != 0u) { rgb.b = options.anaglyph[r.b].w + ave_r; }
      return from_bytes(rgb & vec3<u32>(255u));
    }
    case 9u: {                          // VTK_STEREO_SPLITVIEWPORT_HORIZONTAL
      let left_width = (dims.x + 1) / 2;
      if (x < left_width) {
        return vec4<f32>(textureLoad(left_eye, vec2<i32>(2 * x, p.y), 0).rgb, 1.0);
      }
      if (dims.x % 2 == 0 && x == dims.x - 1) {
        // vtkStereoCompositor leaves this column untouched for even widths.
        return vec4<f32>(textureLoad(left_eye, p, 0).rgb, 1.0);
      }
      return vec4<f32>(textureLoad(right_eye, vec2<i32>(2 * (x - left_width), p.y), 0).rgb, 1.0);
    }
    case 3u: { use_right = (y & 1) == 1; }          // VTK_STEREO_INTERLACED
    case 6u: { use_right = (x & 1) == 1; }          // VTK_STEREO_DRESDEN
    case 8u: { use_right = ((x + y) & 1) == 1; }    // VTK_STEREO_CHECKERBOARD
    default: {}
  }
  if (use_right) {
    return vec4<f32>(textureLoad(right_eye, p, 0).rgb, 1.0);
  }
  return vec4<f32>(textureLoad(left_eye, p, 0).rgb, 1.0);
}
