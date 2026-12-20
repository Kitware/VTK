// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// The WGSL of slang/vtkSSAOSlang.slang, used when Slang is not requested or not available.

struct SSAOParameters
{
  projection: array<vec4<f32>, 4>,
  inverseProjection: array<vec4<f32>, 4>,
  viewport: vec4<f32>,
  settings: vec4<f32>,
  options: vec4<u32>,
}

@group(0) @binding(0) var depthTexture: texture_depth_2d;
@group(0) @binding(1) var<uniform> parameters: SSAOParameters;
@group(0) @binding(2) var<storage, read> kernel: array<vec4<f32>>;
@group(0) @binding(3) var colorTexture: texture_2d<f32>;
@group(0) @binding(4) var occlusionTexture: texture_2d<f32>;

@vertex
fn vertexMain(@builtin(vertex_index) vertexId: u32) -> @builtin(position) vec4<f32>
{
  var corners = array<vec2<f32>, 3>(vec2<f32>(-1.0, -1.0), vec2<f32>(3.0, -1.0),
    vec2<f32>(-1.0, 3.0));
  return vec4<f32>(corners[vertexId], 0.0, 1.0);
}

fn transformRows(rows: array<vec4<f32>, 4>, v: vec4<f32>) -> vec4<f32>
{
  return vec4<f32>(dot(rows[0], v), dot(rows[1], v), dot(rows[2], v), dot(rows[3], v));
}

fn inViewport(pixel: vec2<i32>) -> bool
{
  let p = vec2<f32>(pixel);
  return all(p >= parameters.viewport.xy) &&
    all(p < parameters.viewport.xy + parameters.viewport.zw);
}

fn loadDepth(pixel: vec2<i32>) -> f32
{
  return textureLoad(depthTexture, pixel, 0);
}

fn viewPosition(pixel: vec2<i32>, depth: f32) -> vec3<f32>
{
  let uv = (vec2<f32>(pixel) + 0.5 - parameters.viewport.xy) / parameters.viewport.zw;
  let ndc = vec4<f32>(2.0 * uv.x - 1.0, 1.0 - 2.0 * uv.y, depth, 1.0);
  let view = transformRows(parameters.inverseProjection, ndc);
  return view.xyz / view.w;
}

fn isGeometry(depth: f32) -> bool
{
  return depth > 0.0 && depth < 1.0;
}

fn positionDelta(pixel: vec2<i32>, center: vec3<f32>, step: vec2<i32>) -> vec3<f32>
{
  let after = pixel + step;
  let before = pixel - step;
  var afterDepth = 1.0;
  if (inViewport(after))
  {
    afterDepth = loadDepth(after);
  }
  var beforeDepth = 1.0;
  if (inViewport(before))
  {
    beforeDepth = loadDepth(before);
  }
  let hasAfter = isGeometry(afterDepth);
  let hasBefore = isGeometry(beforeDepth);
  if (!hasAfter && !hasBefore)
  {
    return vec3<f32>(0.0);
  }
  var afterDelta = vec3<f32>(0.0);
  if (hasAfter)
  {
    afterDelta = viewPosition(after, afterDepth) - center;
  }
  var beforeDelta = vec3<f32>(0.0);
  if (hasBefore)
  {
    beforeDelta = center - viewPosition(before, beforeDepth);
  }
  if (!hasBefore || (hasAfter && abs(afterDelta.z) < abs(beforeDelta.z)))
  {
    return afterDelta;
  }
  return beforeDelta;
}

fn noiseAngle(pixel: vec2<i32>) -> f32
{
  let p = vec2<f32>(pixel);
  return 6.283185 * fract(52.9829189 * fract(dot(p, vec2<f32>(0.06711056, 0.00583715))));
}

@fragment
fn occlusionMain(@builtin(position) position: vec4<f32>) -> @location(0) vec4<f32>
{
  let pixel = vec2<i32>(position.xy);
  let depth = loadDepth(pixel);
  if (!isGeometry(depth))
  {
    return vec4<f32>(1.0);
  }
  let center = viewPosition(pixel, depth);
  var normal = cross(positionDelta(pixel, center, vec2<i32>(1, 0)),
    positionDelta(pixel, center, vec2<i32>(0, 1)));
  if (dot(normal, normal) == 0.0)
  {
    return vec4<f32>(1.0);
  }
  normal = normalize(normal);
  var toCamera = -center;
  if (parameters.options.y != 0u)
  {
    toCamera = vec3<f32>(0.0, 0.0, 1.0);
  }
  if (dot(normal, toCamera) < 0.0)
  {
    normal = -normal;
  }

  let angle = noiseAngle(pixel);
  let randomVector = vec3<f32>(cos(angle), sin(angle), 0.0);
  let tangent = normalize(randomVector - normal * dot(randomVector, normal));
  let bitangent = cross(normal, tangent);

  let radius = parameters.settings.x;
  let bias = parameters.settings.y;
  let kernelSize = parameters.options.x;
  var occlusion = 0.0;
  for (var i = 0u; i < kernelSize; i++)
  {
    let offset = kernel[i].xyz;
    let sampleView =
      center + (tangent * offset.x + bitangent * offset.y + normal * offset.z) * radius;
    let clip = transformRows(parameters.projection, vec4<f32>(sampleView, 1.0));
    let ndc = clip.xy / clip.w;
    let uv = vec2<f32>(0.5 * ndc.x + 0.5, 0.5 - 0.5 * ndc.y);
    let samplePixel = vec2<i32>(floor(parameters.viewport.xy + uv * parameters.viewport.zw));
    if (!inViewport(samplePixel))
    {
      continue;
    }
    let sampleDepth = loadDepth(samplePixel);
    if (!isGeometry(sampleDepth))
    {
      continue;
    }
    let sceneZ = viewPosition(samplePixel, sampleDepth).z;
    let rangeCheck = smoothstep(0.0, 1.0, radius / abs(center.z - sceneZ));
    occlusion += select(0.0, 1.0, sceneZ >= sampleView.z + bias) * rangeCheck;
  }
  occlusion = occlusion / f32(kernelSize);
  let ambient = 1.0 - clamp((occlusion - parameters.settings.w) * parameters.settings.z, 0.0, 1.0);
  return vec4<f32>(ambient, ambient, ambient, 1.0);
}

fn loadOcclusion(pixel: vec2<i32>) -> f32
{
  let low = parameters.viewport.xy;
  let high = parameters.viewport.xy + parameters.viewport.zw - 1.0;
  let clamped = vec2<i32>(clamp(vec2<f32>(pixel), low, high));
  return textureLoad(occlusionTexture, clamped, 0).r;
}

@fragment
fn combineMain(@builtin(position) position: vec4<f32>) -> @location(0) vec4<f32>
{
  let pixel = vec2<i32>(position.xy);
  let color = textureLoad(colorTexture, pixel, 0);
  var ambient = loadOcclusion(pixel);
  if (parameters.options.z != 0u && isGeometry(loadDepth(pixel)))
  {
    ambient = 0.195346 * ambient +
      0.077847 * (loadOcclusion(pixel + vec2<i32>(-1, -1)) + loadOcclusion(pixel + vec2<i32>(-1, 1)) +
        loadOcclusion(pixel + vec2<i32>(1, -1)) + loadOcclusion(pixel + vec2<i32>(1, 1))) +
      0.123317 * (loadOcclusion(pixel + vec2<i32>(-1, 0)) + loadOcclusion(pixel + vec2<i32>(1, 0)) +
        loadOcclusion(pixel + vec2<i32>(0, -1)) + loadOcclusion(pixel + vec2<i32>(0, 1)));
  }
  return vec4<f32>(color.rgb * ambient, color.a);
}
