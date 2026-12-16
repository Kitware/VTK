// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause


// #include "VTK/wgsl/SceneTransform.wgsl"

struct FragmentNode
{
  color: u32,
  depth: f32,
  cellId: u32,
  propId: u32,
  compositeId: u32,
  processId: u32,
  next: u32,
};

const ABUFFER_END: u32 = 0xFFFFFFFFu;
const MAX_LAYERS: u32 = 16u;
const MAX_LIST_STEPS: u32 = 4096u;

@group(0) @binding(0) var<uniform> scene_transform: SceneTransform;
@group(0) @binding(2) var<storage, read_write> abufferHeads: array<atomic<u32>>;
@group(0) @binding(3) var<storage, read_write> abufferNodes: array<FragmentNode>;
@group(0) @binding(4) var<storage, read_write> abufferCounter: array<atomic<u32>>;
@group(1) @binding(0) var opaqueDepth: texture_depth_2d;

struct ResolveOutput
{
  @location(0) color: vec4<f32>,
  @location(1) ids: vec4<u32>,
};

@vertex
fn resolveVertexMain(@builtin(vertex_index) vertexId: u32) -> @builtin(position) vec4<f32>
{
  let x = f32((vertexId & 1u) * 2u) - 1.0;
  let y = f32((vertexId >> 1u) * 2u) - 1.0;
  return vec4<f32>(x, y, 0.0, 1.0);
}

@fragment
fn resolveFragmentMain(@builtin(position) position: vec4<f32>) -> ResolveOutput
{
  var output: ResolveOutput;
  output.color = vec4<f32>(0.0, 0.0, 0.0, 0.0);
  output.ids = vec4<u32>(0u, 0u, 0u, 0u);

  let coord = vec2<u32>(position.xy);
  let width = atomicLoad(&abufferCounter[2]);
  let pixel = coord.x + coord.y * width;
  if (coord.x >= width || pixel >= arrayLength(&abufferHeads)) {
    discard;
    return output;
  }
  let opaqueDepthValue = textureLoad(opaqueDepth, vec2<i32>(coord), 0);

  var depths: array<f32, MAX_LAYERS>;
  var colors: array<u32, MAX_LAYERS>;
  var nearestDepth: f32 = 3.402823e+38;
  var nearestCell: u32 = 0u;
  var nearestProp: u32 = 0u;
  var nearestComposite: u32 = 0u;
  var nearestProcess: u32 = 0u;
  var count: u32 = 0u;
  var visibleCount: u32 = 0u;
  var node: u32 = atomicLoad(&abufferHeads[pixel]);
  var steps: u32 = 0u;
  loop {
    if (node == ABUFFER_END || node >= arrayLength(&abufferNodes) || steps >= MAX_LIST_STEPS) {
      break;
    }
    steps = steps + 1u;
    let nodeDepth = abufferNodes[node].depth;
    let nodeColor = abufferNodes[node].color;
    let nodeCell = abufferNodes[node].cellId;
    let nodeProp = abufferNodes[node].propId;
    let nodeComposite = abufferNodes[node].compositeId;
    let nodeProcess = abufferNodes[node].processId;
    node = abufferNodes[node].next;

    if (nodeDepth > opaqueDepthValue) {
      continue;
    }
    visibleCount = visibleCount + 1u;

    if (nodeDepth < nearestDepth) {
      nearestDepth = nodeDepth;
      nearestCell = nodeCell;
      nearestProp = nodeProp;
      nearestComposite = nodeComposite;
      nearestProcess = nodeProcess;
    }

    if (count < MAX_LAYERS) {
      var j: u32 = count;
      loop {
        if (j == 0u || depths[j - 1u] < nodeDepth || (depths[j - 1u] == nodeDepth && colors[j - 1u] <= nodeColor)) {
          break;
        }
        depths[j] = depths[j - 1u];
        colors[j] = colors[j - 1u];
        j = j - 1u;
      }
      depths[j] = nodeDepth;
      colors[j] = nodeColor;
      count = count + 1u;
    } else if (nodeDepth < depths[MAX_LAYERS - 1u] || (nodeDepth == depths[MAX_LAYERS - 1u] && nodeColor < colors[MAX_LAYERS - 1u])) {
      var j: u32 = MAX_LAYERS - 1u;
      loop {
        if (j == 0u || depths[j - 1u] < nodeDepth || (depths[j - 1u] == nodeDepth && colors[j - 1u] <= nodeColor)) {
          break;
        }
        depths[j] = depths[j - 1u];
        colors[j] = colors[j - 1u];
        j = j - 1u;
      }
      depths[j] = nodeDepth;
      colors[j] = nodeColor;
    }
  }

  // These bits match vtkWebGPUDeepFramebuffer::FrameStatus. Only pixels that
  // lose fragments contend on the shared diagnostic word.
  if (visibleCount > MAX_LAYERS) {
    atomicOr(&abufferCounter[1], 4u);
  }
  if (node != ABUFFER_END) {
    atomicOr(&abufferCounter[1], 8u);
  }
  if (count == 0u) {
    discard;
    return output;
  }

  var accum = vec4<f32>(0.0, 0.0, 0.0, 0.0);
  var k: u32 = count;
  loop {
    if (k == 0u) {
      break;
    }
    k = k - 1u;
    let src = unpack4x8unorm(colors[k]);
    accum = vec4<f32>(src.rgb * src.a + accum.rgb * (1.0 - src.a), src.a + accum.a * (1.0 - src.a));
  }

  output.color = accum;
  output.ids = vec4<u32>(nearestCell, nearestProp, nearestComposite, nearestProcess);
  return output;
}
