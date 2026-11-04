// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
// Ported from Rendering/OpenGL2/glsl/vtkFXAAFilterFS.glsl.

struct Parameters
{
  invTexSize: vec2<f32>,
  relativeContrastThreshold: f32,
  hardContrastThreshold: f32,
  subpixelBlendLimit: f32,
  subpixelContrastThreshold: f32,
  endpointSearchIterations: u32,
  highQualityEndpoints: u32,
  debugOption: u32,
  padding0: u32,
  padding1: u32,
  padding2: u32,
};

@group(0) @binding(0) var<uniform> parameters: Parameters;
@group(0) @binding(1) var input: texture_2d<f32>;
@group(0) @binding(2) var inputSampler: sampler;

struct VertexOutput
{
  @builtin(position) position: vec4<f32>,
  @location(0) texCoord: vec2<f32>,
};

@vertex
fn vertexMain(@builtin(vertex_index) vertex: u32) -> VertexOutput
{
  let positions = array<vec2<f32>, 3>(
    vec2<f32>(-1.0, -1.0), vec2<f32>(3.0, -1.0), vec2<f32>(-1.0, 3.0));
  let position = positions[vertex];
  return VertexOutput(vec4<f32>(position, 0.0, 1.0),
    vec2<f32>(0.5 * position.x + 0.5, 0.5 - 0.5 * position.y));
}

fn sampleColor(position: vec2<f32>) -> vec4<f32>
{
  return textureSampleLevel(input, inputSampler,
    vec2<f32>(position.x, 1.0 - position.y), 0.0);
}

fn luminosity(rgb: vec3<f32>) -> f32
{
  return dot(rgb, vec3<f32>(0.299, 0.587, 0.114));
}

struct EndpointResult
{
  position: vec2<f32>,
  color: vec4<f32>,
  status: u32,
};

fn finishEndpointSearch(posC: vec2<f32>, lengthSign: f32, horizontal: bool,
  dstN: f32, dstP: f32, needEdgeAA: bool, stepsN: u32, stepsP: u32) -> EndpointResult
{
  var result = EndpointResult(posC, vec4<f32>(0.0), select(0u, 1u, needEdgeAA));
  if (parameters.debugOption == 3u)
  {
    let iterations = f32(max(parameters.endpointSearchIterations, 1u));
    result.color = vec4<f32>(f32(stepsN) / iterations, 0.0,
      f32(stepsP) / iterations, 1.0);
    result.status = 2u;
    return result;
  }
  if (parameters.debugOption == 4u)
  {
    result.color = vec4<f32>(1.0, 1.0, 0.0, 1.0);
    if (needEdgeAA)
    {
      let maxDistance = f32(max(parameters.endpointSearchIterations, 1u));
      result.color = select(vec4<f32>(0.0, 0.0, 1.0 - dstP / maxDistance, 1.0),
        vec4<f32>(1.0 - dstN / maxDistance, 0.0, 0.0, 1.0), dstN < dstP);
    }
    result.status = 2u;
    return result;
  }
  let dst = min(dstN, dstP);
  let invNegSpanLength = -1.0 / (dstN + dstP);
  let pixelOffset = dst * invNegSpanLength + 0.5;
  if (parameters.debugOption == 5u && needEdgeAA)
  {
    result.color = vec4<f32>(-2.0 * dst * invNegSpanLength, 0.0, 0.0, 1.0);
    result.status = 2u;
    return result;
  }
  if (horizontal)
  {
    result.position.y += pixelOffset * lengthSign;
  }
  else
  {
    result.position.x += pixelOffset * lengthSign;
  }
  return result;
}

fn nvidiaEndpointSearch(posC: vec2<f32>, lumC: f32, lumHC: f32,
  lengthSign: f32, tcPixel: vec2<f32>, horizontal: bool) -> EndpointResult
{
  let contrastCHC = abs(lumC - lumHC);
  var boundaryCHC = posC;
  var edgeDir = vec2<f32>(0.0);
  if (horizontal)
  {
    boundaryCHC.y += lengthSign * 0.5;
    edgeDir.x = tcPixel.x;
  }
  else
  {
    boundaryCHC.x += lengthSign * 0.5;
    edgeDir.y = tcPixel.y;
  }
  let contrastThreshold = contrastCHC / 4.0;
  let lumAveCHC = 0.5 * (lumC + lumHC);
  var lumAveN = lumAveCHC;
  var lumAveP = lumAveCHC;
  var doneN = false;
  var doneP = false;
  var posN = boundaryCHC - edgeDir;
  var posP = boundaryCHC + edgeDir;
  var stepsN = 0u;
  var stepsP = 0u;
  for (var i = 0u; i < parameters.endpointSearchIterations; i++)
  {
    if (!doneN)
    {
      stepsN++;
      lumAveN = luminosity(sampleColor(posN).rgb);
    }
    if (!doneP)
    {
      stepsP++;
      lumAveP = luminosity(sampleColor(posP).rgb);
    }
    doneN = doneN || abs(lumAveN - lumAveCHC) >= contrastThreshold;
    doneP = doneP || abs(lumAveP - lumAveCHC) >= contrastThreshold;
    if (doneN && doneP)
    {
      break;
    }
    if (!doneN)
    {
      posN -= edgeDir;
    }
    if (!doneP)
    {
      posP += edgeDir;
    }
  }
  let lumCLessThanAve = lumC < lumAveCHC;
  let shadeIfNearN = lumCLessThanAve != (lumAveN < lumAveCHC);
  let shadeIfNearP = lumCLessThanAve != (lumAveP < lumAveCHC);
  let dstN = select(boundaryCHC.y - posN.y, boundaryCHC.x - posN.x, horizontal);
  let dstP = select(posP.y - boundaryCHC.y, posP.x - boundaryCHC.x, horizontal);
  let needEdgeAA = parameters.endpointSearchIterations > 0u &&
    select(shadeIfNearP, shadeIfNearN, dstN < dstP);
  return finishEndpointSearch(posC, lengthSign, horizontal,
    dstN, dstP, needEdgeAA, stepsN, stepsP);
}

fn vtkEndpointSearch(posC: vec2<f32>, lumC: f32, lumHC: f32,
  lengthSign: f32, tcPixel: vec2<f32>, horizontal: bool) -> EndpointResult
{
  var posHC = posC;
  var edgeDir = vec2<f32>(0.0);
  if (horizontal)
  {
    posHC.y += lengthSign;
    edgeDir.x = tcPixel.x;
  }
  else
  {
    posHC.x += lengthSign;
    edgeDir.y = tcPixel.y;
  }
  var lumHCN = lumHC;
  var lumHCP = lumHC;
  var lumCN = lumC;
  var lumCP = lumC;
  var doneN = false;
  var doneP = false;
  var posHCN = posHC - edgeDir;
  var posHCP = posHC + edgeDir;
  var posCN = posC - edgeDir;
  var posCP = posC + edgeDir;
  var stepsN = 0u;
  var stepsP = 0u;
  for (var i = 0u; i < parameters.endpointSearchIterations; i++)
  {
    if (!doneN)
    {
      stepsN++;
      lumHCN = luminosity(sampleColor(posHCN).rgb);
      lumCN = luminosity(sampleColor(posCN).rgb);
    }
    if (!doneP)
    {
      stepsP++;
      lumHCP = luminosity(sampleColor(posHCP).rgb);
      lumCP = luminosity(sampleColor(posCP).rgb);
    }
    doneN = doneN || abs(lumHCN - lumHC) > abs(lumHCN - lumC) ||
      abs(lumCN - lumC) > abs(lumCN - lumHC);
    doneP = doneP || abs(lumHCP - lumHC) > abs(lumHCP - lumC) ||
      abs(lumCP - lumC) > abs(lumCP - lumHC);
    if (doneN && doneP)
    {
      break;
    }
    if (!doneN)
    {
      posHCN -= edgeDir;
      posCN -= edgeDir;
    }
    if (!doneP)
    {
      posHCP += edgeDir;
      posCP += edgeDir;
    }
  }
  let dstN = select(posC.y - posCN.y, posC.x - posCN.x, horizontal);
  let dstP = select(posCP.y - posC.y, posCP.x - posC.x, horizontal);
  let lumCNear = select(lumCP, lumCN, dstN < dstP);
  let needEdgeAA = abs(lumCNear - lumHC) < abs(lumCNear - lumC);
  return finishEndpointSearch(posC, lengthSign, horizontal,
    dstN, dstP, needEdgeAA, stepsN, stepsP);
}

@fragment
fn fragmentMain(vertex: VertexOutput) -> @location(0) vec4<f32>
{
  let tcPixel = parameters.invTexSize;
  let tcC = vec2<f32>(vertex.texCoord.x, 1.0 - vertex.texCoord.y);
  let centerSample = sampleColor(tcC);
  let rgbC = centerSample.rgb;
  let rgbN = sampleColor(tcC + vec2<f32>(0.0, -tcPixel.y)).rgb;
  let rgbS = sampleColor(tcC + vec2<f32>(0.0, tcPixel.y)).rgb;
  let rgbW = sampleColor(tcC + vec2<f32>(-tcPixel.x, 0.0)).rgb;
  let rgbE = sampleColor(tcC + vec2<f32>(tcPixel.x, 0.0)).rgb;
  let lumC = luminosity(rgbC);
  let lumN = luminosity(rgbN);
  let lumS = luminosity(rgbS);
  let lumW = luminosity(rgbW);
  let lumE = luminosity(rgbE);
  let lumMin = min(lumC, min(min(lumN, lumS), min(lumW, lumE)));
  let lumMax = max(lumC, max(max(lumN, lumS), max(lumW, lumE)));
  let lumRange = lumMax - lumMin;
  let lumThreshold = max(parameters.hardContrastThreshold,
    parameters.relativeContrastThreshold * lumMax);
  if (lumRange < lumThreshold || lumRange == 0.0)
  {
    return centerSample;
  }
  let rgbNE = sampleColor(tcC + vec2<f32>(tcPixel.x, -tcPixel.y)).rgb;
  let rgbSE = sampleColor(tcC + vec2<f32>(tcPixel.x, tcPixel.y)).rgb;
  let rgbNW = sampleColor(tcC + vec2<f32>(-tcPixel.x, -tcPixel.y)).rgb;
  let rgbSW = sampleColor(tcC + vec2<f32>(-tcPixel.x, tcPixel.y)).rgb;
  let lumNE = luminosity(rgbNE);
  let lumSE = luminosity(rgbSE);
  let lumNW = luminosity(rgbNW);
  let lumSW = luminosity(rgbSW);
  let lumNS = lumN + lumS;
  let lumWE = lumW + lumE;
  let lumNSWE = lumNS + lumWE;
  let lumNWNE = lumNW + lumNE;
  let lumSWSE = lumSW + lumSE;
  let lumNWSW = lumNW + lumSW;
  let lumNESE = lumNE + lumSE;
  let lumAveNSWE = 0.25 * lumNSWE;
  let lumSubRange = abs(lumAveNSWE - lumC);
  var blendSub = 0.0;
  if (parameters.subpixelContrastThreshold < 1.0)
  {
    blendSub = max(0.0, lumSubRange / lumRange - parameters.subpixelContrastThreshold);
    blendSub = min(parameters.subpixelBlendLimit,
      blendSub * (1.0 / (1.0 - parameters.subpixelContrastThreshold)));
  }
  if (parameters.debugOption == 1u)
  {
    if (blendSub > 0.0)
    {
      return vec4<f32>(vec3<f32>(blendSub / parameters.subpixelBlendLimit), 1.0);
    }
    return vec4<f32>(rgbC, 1.0);
  }
  let rgbSub = (1.0 / 9.0) *
    (rgbNW + rgbN + rgbNE + rgbW + rgbC + rgbE + rgbSW + rgbS + rgbSE);
  let edgeVertRow1 = abs(-2.0 * lumN + lumNWNE);
  let edgeVertRow2 = abs(-2.0 * lumC + lumWE);
  let edgeVertRow3 = abs(-2.0 * lumS + lumSWSE);
  let edgeVert = ((2.0 * edgeVertRow2 + edgeVertRow1) + edgeVertRow3) / 12.0;
  let edgeHorzCol1 = abs(-2.0 * lumW + lumNWSW);
  let edgeHorzCol2 = abs(-2.0 * lumC + lumNS);
  let edgeHorzCol3 = abs(-2.0 * lumE + lumNESE);
  let edgeHorz = ((2.0 * edgeHorzCol2 + edgeHorzCol1) + edgeHorzCol3) / 12.0;
  let horizontal = edgeHorz >= edgeVert;
  if (parameters.debugOption == 2u)
  {
    return select(vec4<f32>(1.0, 0.0, 0.0, 1.0),
      vec4<f32>(0.0, 0.0, 1.0, 1.0), horizontal);
  }
  let lumHC1 = select(lumW, lumN, horizontal);
  let lumHC2 = select(lumE, lumS, horizontal);
  var lengthSign = select(-tcPixel.x, -tcPixel.y, horizontal);
  var lumHC = lumHC1;
  if (abs(lumC - lumHC1) < abs(lumC - lumHC2))
  {
    lumHC = lumHC2;
    lengthSign = -lengthSign;
  }
  var endpoint: EndpointResult;
  if (parameters.highQualityEndpoints != 0u)
  {
    endpoint = vtkEndpointSearch(tcC, lumC, lumHC, lengthSign, tcPixel, horizontal);
  }
  else
  {
    endpoint = nvidiaEndpointSearch(tcC, lumC, lumHC, lengthSign, tcPixel, horizontal);
  }
  if (endpoint.status == 2u)
  {
    return endpoint.color;
  }
  var rgbEdgeAA = rgbC;
  if (endpoint.status == 1u)
  {
    rgbEdgeAA = sampleColor(endpoint.position).rgb;
  }
  if (parameters.debugOption == 6u)
  {
    rgbEdgeAA = rgbC;
  }
  if (parameters.debugOption == 7u)
  {
    blendSub = 0.0;
  }
  return vec4<f32>(mix(rgbEdgeAA, rgbSub, vec3<f32>(blendSub)), centerSample.a);
}
