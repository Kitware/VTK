// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// The shadow maps of the renderer. The module that includes this file declares
// scene_shadows: SceneShadows, scene_shadow_maps: texture_depth_2d_array,
// scene_shadow_sampler: sampler_comparison, and the maps of the translucent props:
// scene_translucent_shadow_maps: texture_depth_2d_array,
// scene_shadow_transmittance: texture_2d_array<f32> and
// scene_shadow_transmittance_sampler: sampler.

//-------------------------------------------------------------------
struct SceneShadow {
  // View coordinates -> texture coordinates and depth of the shadow map.
  view_to_shadow: mat4x4<f32>,
  // Layer of scene_shadow_maps, negative when the light casts no shadow.
  layer: i32,
  // How much of the light a shadow removes, from 0 to 1.
  attenuation: f32,
  // Size of a texel in texture coordinates.
  texel_size: f32,
  // Depth of one texel: as it is for a directional light, at distance one for a spot light.
  depth_bias: f32,
  // Width of a texel in the scene: as it is for a directional light, at distance one for a spot
  // light.
  texel_world_size: f32,
  perspective: u32,
  // Whether translucent props cast shadows in the layer of the translucent maps.
  translucent: u32,
  padding_0: f32,
}

//-------------------------------------------------------------------
// One entry per light of SceneLights, for the first 64 lights (vtkWebGPUShadowMaps).
struct SceneShadows {
  values: array<SceneShadow, 64>
}

//-------------------------------------------------------------------
// The texture coordinates and the depth of a position in the shadow map of a light, in xyz, and
// whether the map covers it, in w. The position, the normal and the direction from the position to
// the light are in view coordinates.
fn sceneShadowCoordinates(shadow: SceneShadow, position_vc: vec3<f32>, normal_vc: vec3<f32>,
  light_direction_vc: vec3<f32>) -> vec4<f32>
{
  let distance = (shadow.view_to_shadow * vec4<f32>(position_vc, 1.0)).w;
  if (distance <= 0.0)
  {
    return vec4<f32>(0.0);
  }
  var texel = shadow.texel_world_size;
  var bias = shadow.depth_bias;
  if (shadow.perspective != 0u)
  {
    texel *= distance;
    bias /= distance;
  }
  // The filter compares depths over a few texels. On a surface that slopes away from the light,
  // those are farther from the light than the surface is at the position, which would shadow
  // itself. Moving the position along the normal by the width of the filter avoids that.
  let cosine = clamp(dot(normal_vc, light_direction_vc), 0.0, 1.0);
  let sine = sqrt(1.0 - cosine * cosine);
  let offset_position = position_vc + normal_vc * (texel * (1.0 + 2.0 * sine));
  let coordinates = shadow.view_to_shadow * vec4<f32>(offset_position, 1.0);
  let projected = coordinates.xyz / coordinates.w;
  if (any(projected.xy < vec2<f32>(0.0)) || any(projected.xy > vec2<f32>(1.0)))
  {
    // No occluder is drawn outside the map.
    return vec4<f32>(0.0);
  }
  // A position beyond the far plane is behind every occluder of the map.
  return vec4<f32>(projected.xy, clamp(projected.z - bias, 0.0, 1.0), 1.0);
}

//-------------------------------------------------------------------
// Fraction of the four texels around a position that are not nearer to the light than depth.
fn sceneShadowCompare(maps: texture_depth_2d_array, base_uv: vec2<f32>, u: f32, v: f32,
  shadow: SceneShadow, depth: f32) -> f32
{
  return textureSampleCompareLevel(maps, scene_shadow_sampler,
    base_uv + vec2<f32>(u, v) * shadow.texel_size, shadow.layer, depth);
}

//-------------------------------------------------------------------
// Fraction of a 5x5 tent of texels around coordinates that are not nearer to the light than their
// depth, in nine comparisons, each of which filters four texels.
fn sceneShadowFilter(maps: texture_depth_2d_array, shadow: SceneShadow,
  coordinates: vec3<f32>) -> f32
{
  let depth = coordinates.z;
  let uv = coordinates.xy / shadow.texel_size;
  var base_uv = floor(uv + vec2<f32>(0.5));
  let s = uv.x + 0.5 - base_uv.x;
  let t = uv.y + 0.5 - base_uv.y;
  base_uv = (base_uv - vec2<f32>(0.5)) * shadow.texel_size;
  let uw0 = 4.0 - 3.0 * s;
  let uw1 = 7.0;
  let uw2 = 1.0 + 3.0 * s;
  let u0 = (3.0 - 2.0 * s) / uw0 - 2.0;
  let u1 = (3.0 + s) / uw1;
  let u2 = s / uw2 + 2.0;
  let vw0 = 4.0 - 3.0 * t;
  let vw1 = 7.0;
  let vw2 = 1.0 + 3.0 * t;
  let v0 = (3.0 - 2.0 * t) / vw0 - 2.0;
  let v1 = (3.0 + t) / vw1;
  let v2 = t / vw2 + 2.0;
  var sum = uw0 * vw0 * sceneShadowCompare(maps, base_uv, u0, v0, shadow, depth);
  sum += uw1 * vw0 * sceneShadowCompare(maps, base_uv, u1, v0, shadow, depth);
  sum += uw2 * vw0 * sceneShadowCompare(maps, base_uv, u2, v0, shadow, depth);
  sum += uw0 * vw1 * sceneShadowCompare(maps, base_uv, u0, v1, shadow, depth);
  sum += uw1 * vw1 * sceneShadowCompare(maps, base_uv, u1, v1, shadow, depth);
  sum += uw2 * vw1 * sceneShadowCompare(maps, base_uv, u2, v1, shadow, depth);
  sum += uw0 * vw2 * sceneShadowCompare(maps, base_uv, u0, v2, shadow, depth);
  sum += uw1 * vw2 * sceneShadowCompare(maps, base_uv, u1, v2, shadow, depth);
  sum += uw2 * vw2 * sceneShadowCompare(maps, base_uv, u2, v2, shadow, depth);
  return sum / 144.0;
}

//-------------------------------------------------------------------
// What is left of a light at a position, once vtkLight::ShadowAttenuation is applied: the opaque
// props remove the light, and the translucent props in front of the position filter it.
fn sceneShadowColor(light_id: u32, position_vc: vec3<f32>, normal_vc: vec3<f32>,
  light_direction_vc: vec3<f32>) -> vec3<f32>
{
  if (light_id >= 64u)
  {
    return vec3<f32>(1.0);
  }
  let shadow = scene_shadows.values[light_id];
  if (shadow.layer < 0)
  {
    return vec3<f32>(1.0);
  }
  let coordinates = sceneShadowCoordinates(shadow, position_vc, normal_vc, light_direction_vc);
  if (coordinates.w == 0.0)
  {
    return vec3<f32>(1.0);
  }
  let visibility = sceneShadowFilter(scene_shadow_maps, shadow, coordinates.xyz);
  let attenuation = shadow.attenuation;
  var color = vec3<f32>(1.0 - attenuation + attenuation * visibility);
  if (shadow.translucent != 0u)
  {
    // The light that the translucent props let through, where the position is behind them.
    let transmittance = textureSampleLevel(scene_shadow_transmittance,
      scene_shadow_transmittance_sampler, coordinates.xy, shadow.layer, 0.0).rgb;
    let in_front = sceneShadowFilter(scene_translucent_shadow_maps, shadow, coordinates.xyz);
    let filtered = mix(transmittance, vec3<f32>(1.0), in_front);
    color *= vec3<f32>(1.0 - attenuation) + attenuation * filtered;
  }
  return color;
}
