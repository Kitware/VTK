// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#include "vtkWebGPUPolyDataMapper.h"
#include "BoundaryEdgesDistance.h"
#include "Private/vtkWebGPUBoundaryEdges.h"

#include "Private/vtkWebGPUHandle.h"
#include "Private/vtkWebGPUHelpersPrivate.h"
#include "vtkHardwareSelector.h"

#include "vtkArrayDispatch.h"
#include "vtkArrayDispatchDataSetArrayList.h"
#include "vtkCamera.h"
#include "vtkCellArray.h"
#include "vtkCellArrayIterator.h"
#include "vtkCellData.h"
#include "vtkCellType.h"
#include "vtkCommand.h"
#include "vtkDataArray.h"
#include "vtkDataArrayRange.h"
#include "vtkFloatArray.h"
#include "vtkGlyph3DMapper.h"
#include "vtkImageData.h"
#include "vtkLogger.h"
#include "vtkLookupTable.h"
#include "vtkMath.h"
#include "vtkMatrix4x4.h"
#include "vtkObjectFactory.h"
#include "vtkOverrideAttribute.h"
#include "vtkPlaneCollection.h"
#include "vtkPointData.h"
#include "vtkPoints.h"
#include "vtkPolyData.h"
#include "vtkPolyDataMapper.h"
#include "vtkProperty.h"
#include "vtkScalarsToColors.h"
#include "vtkSmartPointer.h"
#include "vtkTimeStamp.h"
#include "vtkWebGPUActor.h"
#include "vtkWebGPUCamera.h"
#include "vtkWebGPUCellToPrimitiveConverter.h"
#include "vtkWebGPUCommandEncoderDebugGroup.h"
#include "vtkWebGPUComputePass.h"
#include "vtkWebGPUComputePipeline.h"
#include "vtkWebGPUComputeRenderBuffer.h"
#include "vtkWebGPUConfiguration.h"
#include "vtkWebGPURenderPipelineCache.h"
#include "vtkWebGPURenderTextureDeviceResource.h"
#include "vtkWebGPURenderWindow.h"
#include "vtkWebGPURenderer.h"
#include "vtkWebGPUShaderProperty.h"
#include "vtkWebGPUTexture.h"

#include "PBRFunctions.h"
#include "Private/vtkWebGPUShadowMaps.h"
#include "SceneShadows.h"
#include "vtkPolyDataFSWGSL.h"
#include "vtkPolyDataVSWGSL.h"

#include "Private/vtkWebGPUActorInternals.h"
#include "Private/vtkWebGPUBindGroupInternals.h"
#include "Private/vtkWebGPUBindGroupLayoutInternals.h"
#include "Private/vtkWebGPUPipelineLayoutInternals.h"
#include "Private/vtkWebGPURenderPipelineDescriptorInternals.h"
#include "Private/vtkWebGPUSlangInternals.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <iterator>
#include <sstream>

VTK_ABI_NAMESPACE_BEGIN

namespace
{
struct PBRShaderFeatures
{
  bool ImageBasedLighting = false;
  bool Shadows = false;
  bool Tangents = false;
  bool LinearizeColors = false;
  bool AlbedoTexture = false;
  bool MaterialTexture = false;
  bool EmissiveTexture = false;
  bool NormalTexture = false;
  bool AnisotropyTexture = false;
  bool CoatNormalTexture = false;
  bool SpecularTexture = false;
  bool SpecularColorTexture = false;
  int DebugView = vtkWebGPURenderer::PBR_DEBUG_VIEW_NONE;
};

// Whether the shaders of a prop look the shadow maps of its renderer up. A prop that does not
// receive shadows keeps the shaders it has without them.
bool ReceivesShadows(bool rendererHasShadows, vtkProp* prop)
{
  // An unlit prop has no light to shadow.
  auto* actor = vtkActor::SafeDownCast(prop);
  return rendererHasShadows && vtkWebGPUShadowMaps::IsReceiver(prop) &&
    (actor == nullptr || actor->GetProperty()->GetLighting());
}

bool NeedsShadowTransmittance(vtkActor* actor)
{
  // A glyph helper's block can be opaque even when the glyph actor draws a translucent pass.
  return vtkGlyph3DMapper::SafeDownCast(actor->GetMapper()) != nullptr ||
    actor->HasTranslucentPolygonalGeometry();
}

std::string BuildPBRLightingSource(const PBRShaderFeatures& features)
{
  std::ostringstream code;
  code << R"(
  var pbr_ambient = color_options.ambient_intensity * ambient_color;
  var pbr_albedo = color_options.diffuse_intensity * diffuse_color;
)";
  if (features.LinearizeColors)
  {
    code << R"(
  pbr_ambient = pow(pbr_ambient, vec3<f32>(2.2));
  pbr_albedo = pow(pbr_albedo, vec3<f32>(2.2));
)";
  }
  code << R"(
  var pbr_color = pbr_ambient + pbr_albedo;
  var pbr_debug = vec3<f32>(0.0);
)";
  const auto sample = [&code](const char* name)
  {
    code << "  let pbr_" << name << "_sample = textureSample(pbr_" << name << "_texture, pbr_"
         << name << "_sampler, vertex.uv);\n";
  };
  if (features.AlbedoTexture)
  {
    sample("albedo");
    code << "  pbr_color = pbr_ambient + pbr_albedo * pbr_albedo_sample.rgb;\n";
  }
  if (features.MaterialTexture)
  {
    sample("material");
  }
  if (features.EmissiveTexture)
  {
    sample("emissive");
  }
  if (features.NormalTexture)
  {
    sample("normal");
  }
  if (features.AnisotropyTexture)
  {
    sample("anisotropy");
  }
  if (features.CoatNormalTexture)
  {
    sample("coat_normal");
  }
  if (features.SpecularTexture)
  {
    sample("specular");
  }
  if (features.SpecularColorTexture)
  {
    sample("specular_color");
  }

  if (features.DebugView != vtkWebGPURenderer::PBR_DEBUG_VIEW_NONE)
  {
    // The debug views are computed in the lit branch, so enter it even when the actor is not
    // lit: the material inputs stay inspectable and the terms that need a light stay zero.
    code << "  let pbr_lit = true;\n";
  }
  else
  {
    code << R"(
  let pbr_lit = isLightingEnabled(actor.render_options.flags_2) &&
    (scene_lights.count > 0u || )"
         << (features.ImageBasedLighting ? "true" : "false") << R"();
)";
  }
  code << R"(
  if (pbr_lit)
  {
    var roughness = color_options.roughness;
    var metallic = color_options.metallic;
    var ao = 1.0;
    var emissive = vec3<f32>(0.0);
)";
  if (features.AlbedoTexture)
  {
    code << R"(
    pbr_albedo = pbr_albedo_sample.rgb * pbr_albedo;
    opacity = pbr_albedo_sample.a;
)";
  }
  if (features.MaterialTexture)
  {
    code << R"(
    roughness = pbr_material_sample.g * roughness;
    metallic = pbr_material_sample.b * metallic;
    ao = pbr_material_sample.r;
)";
  }
  if (features.EmissiveTexture)
  {
    code << R"(
    emissive = pbr_emissive_sample.rgb * color_options.emissive_factor;
)";
  }
  // KHR_materials_specular: the strength is stored in the alpha channel
  code << "    let dielectric_strength = "
       << (features.SpecularTexture ? "pbr_specular_sample.a" : "1.0") << ";\n";
  code << "    let dielectric_color = "
       << (features.SpecularColorTexture ? "pbr_specular_color_sample.rgb" : "vec3<f32>(1.0)")
       << ";\n";
  code << R"(
    var surface: PBRSurface;
    surface.normal = normal_VC;
    surface.view = normalize(-vertex.position_VC.xyz);
    surface.coat_normal = normal_VC;
    let pbr_has_coat = color_options.coat_strength > 0.0;
    var pbr_has_anisotropy = false;
    var anisotropy = 0.0;
)";
  if (features.Tangents)
  {
    code << R"(
    var tangent = vertex.tangent_VC;
)";
    code << R"(
    pbr_has_anisotropy = color_options.anisotropy != 0.0;
    if (pbr_has_anisotropy)
    {
      anisotropy = color_options.anisotropy;
      var rotation = 2.0 * PBR_PI * color_options.anisotropy_rotation;
)";
    if (features.AnisotropyTexture)
    {
      code << R"(
      anisotropy = pbr_anisotropy_sample.r * anisotropy;
      rotation = pbr_anisotropy_sample.g * rotation;
)";
    }
    code << R"(
      let s = -sin(rotation);
      let c = cos(rotation);
      let n = normalize(surface.normal);
      tangent = (1.0 - c) * dot(vertex.tangent_VC, n) * n + c * vertex.tangent_VC -
        s * cross(n, vertex.tangent_VC);
    }
)";
    code << R"(
    tangent = normalize(tangent - dot(tangent, surface.normal) * surface.normal);
    surface.tangent = tangent;
    surface.bitangent = cross(surface.normal, tangent);
    surface.TdV = dot(surface.tangent, surface.view);
    surface.BdV = dot(surface.bitangent, surface.view);
    let tbn = mat3x3<f32>(surface.tangent, surface.bitangent, surface.normal);
)";
    if (features.NormalTexture)
    {
      code << R"(
    let scale = color_options.normal_scale;
    let normal_TS = normalize((pbr_normal_sample.xyz * 2.0 - 1.0) * vec3<f32>(scale, scale, 1.0));
    surface.normal = normalize(tbn * normal_TS);
)";
    }
    if (features.CoatNormalTexture)
    {
      code << R"(
    if (pbr_has_coat)
    {
      let coat_scale = color_options.coat_normal_scale;
      let coat_normal_TS = normalize((pbr_coat_normal_sample.xyz * 2.0 - 1.0) *
        vec3<f32>(coat_scale, coat_scale, 1.0));
      surface.coat_normal = normalize(tbn * coat_normal_TS);
    }
)";
    }
  }
  code << R"(
    surface.NdV = clamp(dot(surface.normal, surface.view), 1e-5, 1.0);
    surface.coat_NdV = clamp(dot(surface.coat_normal, surface.view), 1e-5, 1.0);

    var material: PBRMaterial;
    material.albedo = pbr_albedo;
    material.metallic = metallic;
    material.roughness = roughness;

    let specular_weight = color_options.base_specular_weight * dielectric_strength;
    let dielectric_F0 = min(vec3<f32>(actor.color_options.base_f0) *
      color_options.base_specular_color * dielectric_color, vec3<f32>(1.0));
    material.F0 = mix(dielectric_F0 * specular_weight, pbr_albedo, metallic);
    let f90 = clamp(dot(vec3<f32>(color_options.base_f0), vec3<f32>(50.0 * 0.33)), 0.0, 1.0);
    material.F90 = mix(vec3<f32>(f90 * specular_weight), color_options.edge_tint, metallic);
)";
  code << R"(
    if (pbr_has_anisotropy)
    {
      material.anisotropy = anisotropy;
      let r2 = roughness * roughness;
      let aspect = sqrt(1.0 - 0.9 * anisotropy);
      material.alpha_t = max(r2 / aspect, 0.001);
      material.alpha_b = max(r2 * aspect, 0.001);
    }
    if (pbr_has_coat)
    {
      material.coat_strength = color_options.coat_strength;
      material.coat_roughness = color_options.coat_roughness;
      material.coat_F0 = vec3<f32>(color_options.coat_f0);
      material.coat_F90 = vec3<f32>(1.0);
      material.coat_color_factor =
        mix(vec3<f32>(1.0), color_options.coat_color, material.coat_strength);
    }
)";
  code << R"(
    var Lo = vec3<f32>(0.0);
    for (var i = 0u; i < scene_lights.count; i++)
    {
      let light = scene_lights.values[i];
      var L: vec3<f32>;
      var attenuation = 1.0;
      var shadowing = vec3<f32>(1.0);
      if (scene_lights.count == 1u && light.light_type == VTK_LIGHT_TYPE_HEADLIGHT)
      {
        L = surface.view;
      }
      else
      {
        var direction = light.direction_vc;
        if (light.light_type == VTK_LIGHT_TYPE_HEADLIGHT)
        {
          direction = vec3<f32>(0.0, 0.0, -1.0);
        }
        if (light.positional == 0u)
        {
          L = -normalize(direction);
        }
        else
        {
          L = light.position_vc - vertex.position_VC.xyz;
          let distance = length(L);
          L = normalize(L);
          attenuation = 1.0 / (light.attenuation.x + light.attenuation.y * distance +
            light.attenuation.z * distance * distance);
          if (light.cone_angle < 90.0)
          {
            let cone_dot = dot(-L, normalize(direction));
            if (cone_dot >= cos(radians(light.cone_angle)))
            {
              attenuation = attenuation * pow(cone_dot, light.exponent);
            }
            else
            {
              attenuation = 0.0;
            }
          }
        }
      }
)";
  if (features.Shadows)
  {
    code << R"(
      // A lone headlight lights every point from the position of the camera, as in the OpenGL
      // backend, and not along the view direction that its shadow map is drawn along. Nothing
      // hides that position from a point that a perspective camera sees; with a parallel
      // projection, it casts no shadows either.
      let lights_from_camera = scene_lights.count == 1u &&
        light.light_type == VTK_LIGHT_TYPE_HEADLIGHT;
      if (receivesShadows(actor.render_options.flags_2) && !lights_from_camera)
      {
        shadowing = sceneShadowColor(i, vertex.position_VC.xyz, surface.normal, L);
      }
)";
  }
  code << R"(
      Lo += pbrEvaluateLight(surface, material, L, light.color * attenuation * shadowing,
        pbr_has_anisotropy, pbr_has_coat);
    }
    pbr_color = vec3<f32>(0.0);
    var pbr_ibl_diffuse = vec3<f32>(0.0);
    var pbr_ibl_specular = vec3<f32>(0.0);
)";
  if (features.ImageBasedLighting)
  {
    code << R"(
    let view = scene_transform.view;
    let environment_matrix = ibl_parameters.environment_rotation *
      transpose(mat3x3<f32>(view[0].xyz, view[1].xyz, view[2].xyz));
    var irradiance: vec3<f32>;
    if (ibl_parameters.use_spherical_harmonics != 0u)
    {
      var harmonics: array<vec3<f32>, 9>;
      for (var k = 0u; k < 9u; k++)
      {
        harmonics[k] = ibl_spherical_harmonics[k].xyz;
      }
      irradiance = pbrEvaluateSphericalHarmonics(environment_matrix * surface.normal, &harmonics);
    }
    else
    {
      irradiance = textureSampleLevel(ibl_irradiance_texture, ibl_sampler,
        environment_matrix * surface.normal, 0.0).rgb;
    }
    var reflection_normal = surface.normal;
)";
    code << R"(
    if (pbr_has_anisotropy)
    {
      let anisotropic_tangent = cross(surface.bitangent, surface.view);
      let anisotropic_normal = cross(anisotropic_tangent, surface.bitangent);
      reflection_normal = normalize(mix(surface.normal, anisotropic_normal, anisotropy));
    }
)";
    code << R"(
    let reflection = normalize(environment_matrix * reflect(-surface.view, reflection_normal));
    let prefiltered = textureSampleLevel(ibl_prefilter_texture, ibl_sampler, reflection,
      roughness * ibl_parameters.prefilter_max_level).rgb;
    let brdf = textureSampleLevel(ibl_brdf_texture, ibl_sampler,
      vec2<f32>(surface.NdV, roughness), 0.0).rg;
    let ibl_albedo = (1.0 - metallic) * (1.0 - material.F0) * pbr_albedo;
    let Fmax = mix(vec3<f32>(f90 * specular_weight), vec3<f32>(1.0), metallic);
    let Fr = max(Fmax * (1.0 - roughness), material.F0) - material.F0;
    let k_S = material.F0 + Fr * pow(1.0 - surface.NdV, 5.0);
    let FssEss = k_S * brdf.r + material.F90 * brdf.g;
    let Ems = 1.0 - (brdf.r + brdf.g);
    let F_avg = material.F0 + (Fmax - material.F0) / 21.0;
    let FmsEms = Ems * FssEss * F_avg / max(1.0 - F_avg * Ems, vec3<f32>(1e-5));
    let k_D = ibl_albedo * (1.0 - FssEss - FmsEms);
    pbr_ibl_specular = FssEss * prefiltered;
    pbr_ibl_diffuse = (FmsEms + k_D) * irradiance;
    pbr_color = pbr_ibl_diffuse + pbr_ibl_specular;
)";
    code << R"(
    if (pbr_has_coat)
    {
      let coat_reflection =
        normalize(environment_matrix * reflect(-surface.view, surface.coat_normal));
      let coat_prefiltered = textureSampleLevel(ibl_prefilter_texture, ibl_sampler,
        coat_reflection, material.coat_roughness * ibl_parameters.prefilter_max_level).rgb;
      let coat_brdf = textureSampleLevel(ibl_brdf_texture, ibl_sampler,
        vec2<f32>(surface.coat_NdV, material.coat_roughness), 0.0).rg;
      let Fc = pbrFresnelSchlick(material.coat_F0, material.coat_F90, surface.coat_NdV) *
        material.coat_strength;
      // the coat reflects light away from the base layer, which only sees what gets through
      pbr_color = pbr_ibl_diffuse * (1.0 - Fc) * (1.0 - Fc) + pbr_ibl_specular * (1.0 - Fc);
      pbr_color *= material.coat_color_factor;
      pbr_color += coat_prefiltered * (material.coat_F0 * coat_brdf.r + coat_brdf.g) *
        material.coat_strength;
    }
)";
  }
  code << R"(
    pbr_color += Lo;
    pbr_color = mix(pbr_color, pbr_color * ao, color_options.occlusion_strength);
    pbr_color += emissive;
)";
  using Renderer = vtkWebGPURenderer;
  const char* gamma = "pow(max(%s, vec3<f32>(0.0)), vec3<f32>(1.0 / 2.2))";
  std::string debug;
  switch (features.DebugView)
  {
    case Renderer::PBR_DEBUG_VIEW_ALBEDO:
      debug = "material.albedo";
      break;
    case Renderer::PBR_DEBUG_VIEW_NORMAL:
      debug = "surface.normal * 0.5 + vec3<f32>(0.5)";
      break;
    case Renderer::PBR_DEBUG_VIEW_ROUGHNESS:
      debug = "vec3<f32>(roughness)";
      break;
    case Renderer::PBR_DEBUG_VIEW_METALLIC:
      debug = "vec3<f32>(metallic)";
      break;
    case Renderer::PBR_DEBUG_VIEW_AMBIENT_OCCLUSION:
      debug = "vec3<f32>(ao)";
      break;
    case Renderer::PBR_DEBUG_VIEW_EMISSIVE:
      debug = "emissive";
      break;
    case Renderer::PBR_DEBUG_VIEW_F0:
      debug = "material.F0";
      break;
    case Renderer::PBR_DEBUG_VIEW_NDOTV:
      debug = "vec3<f32>(surface.NdV)";
      break;
    case Renderer::PBR_DEBUG_VIEW_DIRECT_LIGHTING:
      debug = "Lo";
      break;
    case Renderer::PBR_DEBUG_VIEW_DIFFUSE_IBL:
      debug = "pbr_ibl_diffuse";
      break;
    case Renderer::PBR_DEBUG_VIEW_SPECULAR_IBL:
      debug = "pbr_ibl_specular";
      break;
    default:
      break;
  }
  const bool encodeDebug = features.DebugView == Renderer::PBR_DEBUG_VIEW_ALBEDO ||
    features.DebugView == Renderer::PBR_DEBUG_VIEW_EMISSIVE ||
    features.DebugView == Renderer::PBR_DEBUG_VIEW_F0 ||
    features.DebugView == Renderer::PBR_DEBUG_VIEW_DIRECT_LIGHTING ||
    features.DebugView == Renderer::PBR_DEBUG_VIEW_DIFFUSE_IBL ||
    features.DebugView == Renderer::PBR_DEBUG_VIEW_SPECULAR_IBL;
  if (!debug.empty())
  {
    code << "    pbr_debug = " << debug << ";\n";
  }
  code << R"(
  }
  output.color = vec4<f32>(pow(max(pbr_color, vec3<f32>(0.0)), vec3<f32>(1.0 / 2.2)),
    color_options.opacity * opacity);
)";
  if (!debug.empty())
  {
    char encoded[128];
    std::snprintf(encoded, sizeof(encoded), gamma, "pbr_debug");
    code << "  output.color = vec4<f32>(" << (encodeDebug ? encoded : "pbr_debug") << ", 1.0);\n";
  }
  return code.str();
}

std::map<vtkWebGPUPolyDataMapper::GraphicsPipelineType,
  std::vector<vtkWebGPUCellToPrimitiveConverter::TopologySourceType>>
  PipelineBindGroupCombos[VTK_SURFACE + 1] = { // VTK_POINTS
    { { vtkWebGPUPolyDataMapper::GFX_PIPELINE_POINTS,
        { vtkWebGPUCellToPrimitiveConverter::TOPOLOGY_SOURCE_VERTS,
          vtkWebGPUCellToPrimitiveConverter::TOPOLOGY_SOURCE_LINE_POINTS,
          vtkWebGPUCellToPrimitiveConverter::TOPOLOGY_SOURCE_POLYGON_POINTS } },
      { vtkWebGPUPolyDataMapper::GFX_PIPELINE_POINTS_SHAPED,
        { vtkWebGPUCellToPrimitiveConverter::TOPOLOGY_SOURCE_VERTS,
          vtkWebGPUCellToPrimitiveConverter::TOPOLOGY_SOURCE_LINE_POINTS,
          vtkWebGPUCellToPrimitiveConverter::TOPOLOGY_SOURCE_POLYGON_POINTS } },
      { vtkWebGPUPolyDataMapper::GFX_PIPELINE_POINTS_HOMOGENEOUS_CELL_SIZE,
        { vtkWebGPUCellToPrimitiveConverter::TOPOLOGY_SOURCE_VERTS,
          vtkWebGPUCellToPrimitiveConverter::TOPOLOGY_SOURCE_LINE_POINTS,
          vtkWebGPUCellToPrimitiveConverter::TOPOLOGY_SOURCE_POLYGON_POINTS } },
      { vtkWebGPUPolyDataMapper::GFX_PIPELINE_POINTS_SHAPED_HOMOGENEOUS_CELL_SIZE,
        { vtkWebGPUCellToPrimitiveConverter::TOPOLOGY_SOURCE_VERTS,
          vtkWebGPUCellToPrimitiveConverter::TOPOLOGY_SOURCE_LINE_POINTS,
          vtkWebGPUCellToPrimitiveConverter::TOPOLOGY_SOURCE_POLYGON_POINTS } } },
    // VTK_WIREFRAME
    { { vtkWebGPUPolyDataMapper::GFX_PIPELINE_LINES,
        { vtkWebGPUCellToPrimitiveConverter::TOPOLOGY_SOURCE_LINES,
          vtkWebGPUCellToPrimitiveConverter::TOPOLOGY_SOURCE_POLYGON_EDGES } },
      { vtkWebGPUPolyDataMapper::GFX_PIPELINE_LINES_THICK,
        { vtkWebGPUCellToPrimitiveConverter::TOPOLOGY_SOURCE_LINES,
          vtkWebGPUCellToPrimitiveConverter::TOPOLOGY_SOURCE_POLYGON_EDGES } },
      { vtkWebGPUPolyDataMapper::GFX_PIPELINE_LINES_ROUND_CAP_ROUND_JOIN,
        { vtkWebGPUCellToPrimitiveConverter::TOPOLOGY_SOURCE_LINES,
          vtkWebGPUCellToPrimitiveConverter::TOPOLOGY_SOURCE_POLYGON_EDGES } },
      { vtkWebGPUPolyDataMapper::GFX_PIPELINE_LINES_MITER_JOIN,
        { vtkWebGPUCellToPrimitiveConverter::TOPOLOGY_SOURCE_LINES,
          vtkWebGPUCellToPrimitiveConverter::TOPOLOGY_SOURCE_POLYGON_EDGES } },
      { vtkWebGPUPolyDataMapper::GFX_PIPELINE_LINES_HOMOGENEOUS_CELL_SIZE,
        { vtkWebGPUCellToPrimitiveConverter::TOPOLOGY_SOURCE_LINES,
          vtkWebGPUCellToPrimitiveConverter::TOPOLOGY_SOURCE_POLYGON_EDGES } },
      { vtkWebGPUPolyDataMapper::GFX_PIPELINE_LINES_THICK_HOMOGENEOUS_CELL_SIZE,
        { vtkWebGPUCellToPrimitiveConverter::TOPOLOGY_SOURCE_LINES,
          vtkWebGPUCellToPrimitiveConverter::TOPOLOGY_SOURCE_POLYGON_EDGES } },
      { vtkWebGPUPolyDataMapper::GFX_PIPELINE_LINES_ROUND_CAP_ROUND_JOIN_HOMOGENEOUS_CELL_SIZE,
        { vtkWebGPUCellToPrimitiveConverter::TOPOLOGY_SOURCE_LINES,
          vtkWebGPUCellToPrimitiveConverter::TOPOLOGY_SOURCE_POLYGON_EDGES } },
      { vtkWebGPUPolyDataMapper::GFX_PIPELINE_LINES_MITER_JOIN_HOMOGENEOUS_CELL_SIZE,
        { vtkWebGPUCellToPrimitiveConverter::TOPOLOGY_SOURCE_LINES,
          vtkWebGPUCellToPrimitiveConverter::TOPOLOGY_SOURCE_POLYGON_EDGES } } },
    // VTK_SURFACE
    {
      { vtkWebGPUPolyDataMapper::GFX_PIPELINE_POINTS,
        { vtkWebGPUCellToPrimitiveConverter::TOPOLOGY_SOURCE_VERTS } },
      { vtkWebGPUPolyDataMapper::GFX_PIPELINE_POINTS_SHAPED,
        { vtkWebGPUCellToPrimitiveConverter::TOPOLOGY_SOURCE_VERTS } },
      { vtkWebGPUPolyDataMapper::GFX_PIPELINE_LINES,
        { vtkWebGPUCellToPrimitiveConverter::TOPOLOGY_SOURCE_LINES } },
      { vtkWebGPUPolyDataMapper::GFX_PIPELINE_LINES_THICK,
        { vtkWebGPUCellToPrimitiveConverter::TOPOLOGY_SOURCE_LINES } },
      { vtkWebGPUPolyDataMapper::GFX_PIPELINE_LINES_ROUND_CAP_ROUND_JOIN,
        { vtkWebGPUCellToPrimitiveConverter::TOPOLOGY_SOURCE_LINES } },
      { vtkWebGPUPolyDataMapper::GFX_PIPELINE_LINES_MITER_JOIN,
        { vtkWebGPUCellToPrimitiveConverter::TOPOLOGY_SOURCE_LINES } },
      { vtkWebGPUPolyDataMapper::GFX_PIPELINE_TRIANGLES,
        { vtkWebGPUCellToPrimitiveConverter::TOPOLOGY_SOURCE_POLYGONS } },
      { vtkWebGPUPolyDataMapper::GFX_PIPELINE_POINTS_HOMOGENEOUS_CELL_SIZE,
        { vtkWebGPUCellToPrimitiveConverter::TOPOLOGY_SOURCE_VERTS } },
      { vtkWebGPUPolyDataMapper::GFX_PIPELINE_POINTS_SHAPED_HOMOGENEOUS_CELL_SIZE,
        { vtkWebGPUCellToPrimitiveConverter::TOPOLOGY_SOURCE_VERTS } },
      { vtkWebGPUPolyDataMapper::GFX_PIPELINE_LINES_HOMOGENEOUS_CELL_SIZE,
        { vtkWebGPUCellToPrimitiveConverter::TOPOLOGY_SOURCE_LINES } },
      { vtkWebGPUPolyDataMapper::GFX_PIPELINE_LINES_THICK_HOMOGENEOUS_CELL_SIZE,
        { vtkWebGPUCellToPrimitiveConverter::TOPOLOGY_SOURCE_LINES } },
      { vtkWebGPUPolyDataMapper::GFX_PIPELINE_LINES_ROUND_CAP_ROUND_JOIN_HOMOGENEOUS_CELL_SIZE,
        { vtkWebGPUCellToPrimitiveConverter::TOPOLOGY_SOURCE_LINES } },
      { vtkWebGPUPolyDataMapper::GFX_PIPELINE_LINES_MITER_JOIN_HOMOGENEOUS_CELL_SIZE,
        { vtkWebGPUCellToPrimitiveConverter::TOPOLOGY_SOURCE_LINES } },
      { vtkWebGPUPolyDataMapper::GFX_PIPELINE_TRIANGLES_HOMOGENEOUS_CELL_SIZE,
        { vtkWebGPUCellToPrimitiveConverter::TOPOLOGY_SOURCE_POLYGONS } },
    }
  };

std::array<const char*, vtkWebGPUPolyDataMapper::PointDataAttributes::POINT_NB_ATTRIBUTES>
  PointAttribLabels{ "point_coordinates", "point_colors", "point_normals", "point_tangents",
    "point_uvs", "point_color_uvs" };

std::array<const char*, vtkWebGPUPolyDataMapper::CellDataAttributes::CELL_NB_ATTRIBUTES>
  CellAttribLabels{ "cell_colors", "cell_normals" };

template <typename DestValueT>
struct WriteTypedArray
{
  WGPUBuffer DstBuffer;
  vtkSmartPointer<vtkWebGPUConfiguration> WGPUConfiguration;
  std::uint64_t LastWatermark = 0;
  std::uint64_t NewWatermark = 0;

  template <typename SourceValueT>
  void operator()(vtkAOSDataArrayTemplate<SourceValueT>* array, const char* description)
  {
    if (array == nullptr || this->DstBuffer == nullptr)
    {
      return;
    }
    const auto values = vtk::DataArrayValueRange(array);
    std::vector<DestValueT> castedValues;
    DestValueT* dataPtr = nullptr;
    const std::size_t sizeBytes = values.size() * sizeof(DestValueT);
    if constexpr (std::is_same_v<SourceValueT, DestValueT>)
    {
      dataPtr = array->GetPointer(0);
    }
    else
    {
      castedValues.reserve(values.size());
      std::copy(values.begin(), values.end(), std::back_inserter(castedValues));
      dataPtr = castedValues.data();
    }
    this->WGPUConfiguration->WriteBuffer(
      this->DstBuffer, LastWatermark, dataPtr, sizeBytes, description);
    this->NewWatermark = this->LastWatermark + sizeBytes;
  }

  template <typename SourceArrayT>
  void operator()(SourceArrayT* array, const char* description)
  {
    if (array == nullptr || this->DstBuffer == nullptr)
    {
      return;
    }
    const auto values = vtk::DataArrayValueRange(array);
    std::vector<DestValueT> scaledValues;
    const std::size_t sizeBytes = values.size() * sizeof(DestValueT);
    scaledValues.reserve(values.size());
    std::copy(values.begin(), values.end(), std::back_inserter(scaledValues));
    this->WGPUConfiguration->WriteBuffer(
      this->DstBuffer, LastWatermark, scaledValues.data(), sizeBytes, description);
    this->NewWatermark = this->LastWatermark + sizeBytes;
  }
};

template <typename DestValueT>
struct WriteTypedArrayWithScale
{
  WGPUBuffer DstBuffer;
  vtkSmartPointer<vtkWebGPUConfiguration> WGPUConfiguration;
  float Denominator = 1.0;
  std::uint64_t LastWatermark = 0;
  std::uint64_t NewWatermark = 0;

  template <typename SourceArrayT>
  void operator()(SourceArrayT* array, const char* description)
  {
    if (array == nullptr || this->DstBuffer == nullptr)
    {
      return;
    }
    const auto values = vtk::DataArrayValueRange(array);
    std::vector<DestValueT> scaledValues;
    const std::size_t sizeBytes = values.size() * sizeof(DestValueT);

    if (this->Denominator != 1.0)
    {
      scaledValues.reserve(values.size());
      for (const auto& value : values)
      {
        scaledValues.emplace_back(value / this->Denominator);
      }
    }
    else
    {
      static bool warnOnce = false;
      if (!warnOnce)
      {
        vtkWarningWithObjectMacro(this->WGPUConfiguration,
          "Suggestion: Please use WriteTypedArray to upload " << description
                                                              << " when scaling is not needed.");
      }
    }
    this->WGPUConfiguration->WriteBuffer(
      this->DstBuffer, LastWatermark, scaledValues.data(), sizeBytes, description);
    this->NewWatermark = this->LastWatermark + sizeBytes;
  }
};

// Subtract a shift from 3-component points in double precision, then convert them to float.
struct ShiftPoints
{
  const double* Shift;
  std::vector<vtkTypeFloat32>& Values;

  template <typename ArrayT>
  void operator()(ArrayT* array)
  {
    const auto tuples = vtk::DataArrayTupleRange<3>(array);
    this->Values.resize(tuples.size() * 3);
    auto out = this->Values.begin();
    for (const auto tuple : tuples)
    {
      for (int i = 0; i < 3; ++i)
      {
        *out++ = static_cast<vtkTypeFloat32>(static_cast<double>(tuple[i]) - this->Shift[i]);
      }
    }
  }
};
}

//------------------------------------------------------------------------------
vtkTypeUInt32 vtkWebGPUPolyDataMapper::GetShadingFeatures(vtkActor* actor, vtkRenderer* renderer)
{
  vtkProperty* property = actor->GetProperty();
  vtkTypeUInt32 features = static_cast<vtkTypeUInt32>(property->GetInterpolation());
  features |= vtkWebGPUActorInternals::GetActorTexture(actor) ? 0x8u : 0u;
  if (auto* wgpuRenderer = vtkWebGPURenderer::SafeDownCast(renderer))
  {
    features |= wgpuRenderer->HasImageBasedLighting() ? 0x4u : 0u;
    // The layout of every pipeline changes with the shadows, the shaders of the receivers too.
    features |= wgpuRenderer->HasShadows() ? 0x10u : 0u;
    // A texture can become translucent even when the deep framebuffer is disabled.
    if (wgpuRenderer->HasShadows() && vtkWebGPUShadowMaps::DrawsDepthOnly(actor) &&
      ::NeedsShadowTransmittance(actor))
    {
      features |= 1u << 31;
    }
    if (::ReceivesShadows(wgpuRenderer->HasShadows(), actor))
    {
      // LightsPrimitives() reads the sphere and tube flags when the shaders are built.
      features |= 1u << 28;
      features |= property->GetRenderPointsAsSpheres() ? (1u << 29) : 0u;
      features |= property->GetRenderLinesAsTubes() ? (1u << 30) : 0u;
    }
    features |= static_cast<vtkTypeUInt32>(wgpuRenderer->GetPBRDebugView()) << 16;
  }
  if (property->GetInterpolation() == VTK_PBR)
  {
    const auto textures = vtkWebGPUActorInternals::GetPBRTextures(actor);
    for (std::size_t i = 0; i < textures.size(); ++i)
    {
      features |= textures[i] ? (0x20u << i) : 0u;
    }
  }
  return features;
}

//------------------------------------------------------------------------------
vtkStandardNewMacro(vtkWebGPUPolyDataMapper);

//------------------------------------------------------------------------------
vtkWebGPUPolyDataMapper::vtkWebGPUPolyDataMapper()
{
  this->TimeToDraw = 0.0001;
}

//------------------------------------------------------------------------------
vtkWebGPUPolyDataMapper::~vtkWebGPUPolyDataMapper()
{
  // A mapper can be destroyed without a call to ReleaseGraphicsResources(), for example after
  // vtkActor::SetMapper() replaces it. A recorded render bundle can still use
  // the clipping buffers, so release them without destroying them.
  this->ReleaseTopologyBindGroupInfos();
  this->ReleaseClippingPlanes(/*destroyBuffers=*/false);
}

//------------------------------------------------------------------------------
vtkOverrideAttribute* vtkWebGPUPolyDataMapper::CreateOverrideAttributes()
{
  auto* renderingBackendAttribute =
    vtkOverrideAttribute::CreateAttributeChain("RenderingBackend", "WebGPU", nullptr);
  return renderingBackendAttribute;
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper::PrintSelf(ostream& os, vtkIndent indent)
{
  this->Superclass::PrintSelf(os, indent);
  os << indent << "HasPointColors: " << (this->HasPointAttributes[POINT_COLORS] ? "On\n" : "Off\n");
  os << indent
     << "HasPointNormals: " << (this->HasPointAttributes[POINT_NORMALS] ? "On\n" : "Off\n");
  os << indent
     << "HasPointTangents: " << (this->HasPointAttributes[POINT_TANGENTS] ? "On\n" : "Off\n");
  os << indent << "HasPointUVs: " << (this->HasPointAttributes[POINT_UVS] ? "On\n" : "Off\n");
  os << indent << "HasCellColors: " << (this->HasCellAttributes[CELL_COLORS] ? "On\n" : "Off\n");
  os << indent << "HasCellNormals: " << (this->HasCellAttributes[CELL_NORMALS] ? "On\n" : "Off\n");
  os << indent << "LastScalarVisibility: " << (this->LastScalarVisibility ? "On\n" : "Off\n");
  os << indent << "LastScalarMode: " << this->LastScalarMode << '\n';
}

//------------------------------------------------------------------------------
vtkPolyDataMapper::MapperHashType vtkWebGPUPolyDataMapper::GenerateHash(vtkPolyData* polydata)
{
  int cellFlag = 0;
  auto* scalars = this->GetAbstractScalars(
    polydata, this->ScalarMode, this->ArrayAccessMode, this->ArrayId, this->ArrayName, cellFlag);
  bool hasScalars = this->ScalarVisibility && (scalars != nullptr);
  bool hasPointScalars = hasScalars && !cellFlag;
  // check cellFlag == 2 as well because field data mode treats field data like cell data
  bool hasCellScalars = hasScalars && (cellFlag == 1 || cellFlag == 2);
  bool usesPointNormals = polydata->GetPointData()->GetNormals() != nullptr;
  bool usesPointTexCoords = polydata->GetPointData()->GetTCoords() != nullptr;
  bool usesPointColorsWithTextureMaps =
    this->CanUseTextureMapForColoring(polydata) && hasPointScalars;
  bool usesPointColors = !usesPointColorsWithTextureMaps && hasPointScalars;
  bool usesCellColorTexture = !usesPointColorsWithTextureMaps && !usesPointColors && hasCellScalars;
  bool usesCellNormals = !usesPointNormals && (polydata->GetCellData()->GetNormals() != nullptr);

  MapperHashType hash = 0;
  auto* dataArray = vtkArrayDownCast<vtkDataArray>(scalars);
  vtkScalarsToColors* lut = nullptr;
  if (dataArray && dataArray->GetLookupTable())
  {
    lut = dataArray->GetLookupTable();
  }
  else
  {
    lut = this->LookupTable;
  }
  hash = std::hash<MapperHashType>{}(reinterpret_cast<std::uintptr_t>(lut));
  hash += (usesPointColors << 1);
  hash += (usesPointNormals << 2);
  hash += (usesPointTexCoords << 3);
  hash += (usesPointColorsWithTextureMaps << 4);
  hash += (usesCellColorTexture << 5);
  hash += (usesCellNormals << 6);
  return hash;
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper::RenderPiece(vtkRenderer* renderer, vtkActor* actor)
{
  vtkLogScopeFunction(TRACE);
  auto wgpuRenderWindow = vtkWebGPURenderWindow::SafeDownCast(renderer->GetRenderWindow());
  // No vtkRenderWindow::CheckAbortStatus() call here: under emscripten it indirects into the
  // JS getTimeNow() at a cost of about 0.2ms per call, and vtkRenderWindow caps the check to
  // 5 times per second, so asking for it costs a guaranteed ~1ms per second of rendering.

  auto* wgpuConfiguration = wgpuRenderWindow->GetWGPUConfiguration();
  auto* wgpuRenderer = vtkWebGPURenderer::SafeDownCast(renderer);
  auto* displayProperty = actor->GetProperty();
  this->SelectingPoints = vtkWebGPUPolyDataMapper::IsSelectingPoints(wgpuRenderer);
  vtkLog(TRACE,
    "RenderPiece for actor: " << actor << " in renderer: " << renderer
                              << " in stage: " << static_cast<int>(wgpuRenderer->GetRenderStage()));
  switch (wgpuRenderer->GetRenderStage())
  {
    case vtkWebGPURenderer::RenderStageEnum::SyncDeviceResources:
    {
      if (!this->EnsureInput())
      {
        this->ReleaseGraphicsResources(wgpuRenderWindow);
        return;
      }
      if (this->ShouldReleaseGraphicsResourcesOnSync())
      {
        this->ReleaseGraphicsResources(wgpuRenderWindow);
      }
      this->LastInput = this->CurrentInput;
      this->DeducePointCellAttributeAvailability();
      if (!this->AllocateAttributeBuffers(wgpuConfiguration))
      {
        vtkErrorMacro(
          << "Unable to render. Failed to allocate buffers for point and cell attributes.");
        return;
      }
      this->UpdateCoordinateShift(renderer, actor);
      this->BeginUpdateMeshGeometryBuffers();
      // update (i.e, write) GPU buffers if the data is outdated.
      this->UpdateMeshGeometryBuffers(wgpuConfiguration);
      this->EndUpdateMeshGeometryBuffers();
      if (this->ColorTextureHostResource)
      {
        this->ColorTextureHostResource->Render(renderer);
      }
      if (this->UpdateClippingPlanesBuffer(wgpuConfiguration, actor))
      {
        wgpuRenderer->InvalidateBundle();
      }
      this->UpdateMeshTopologyBuffers(wgpuConfiguration, displayProperty);
      this->UpdateBoundaryEdges(renderer, actor);
      this->SynchronizeActorPipelines(renderer, actor);
      break;
    }
    case vtkWebGPURenderer::RenderStageEnum::RecordingCommands:
    {
      if (!vtkWebGPUPolyDataMapper::ShouldRecordDrawCommands(
            wgpuRenderer, vtkWebGPUActor::SafeDownCast(actor)))
      {
        break;
      }
      if (wgpuRenderer->GetUseRenderBundles())
      {
        this->RecordDrawCommands(renderer, actor, wgpuRenderer->GetRenderBundleEncoder());
      }
      else
      {
        this->RecordDrawCommands(renderer, actor, wgpuRenderer->GetRenderPassEncoder());
      }
      break;
    }
    default:
      break;
  }
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper::SynchronizeActorPipelines(vtkRenderer* renderer, vtkActor* actor)
{
  auto* wgpuRenderWindow = vtkWebGPURenderWindow::SafeDownCast(renderer->GetRenderWindow());
  auto* wgpuConfiguration = wgpuRenderWindow->GetWGPUConfiguration();
  auto* wgpuRenderer = vtkWebGPURenderer::SafeDownCast(renderer);
  if (this->RebuildGraphicsPipelines)
  {
    // Mesh layouts are shared by every actor using this mapper. When one of them
    // changes, every actor rebuilds its pipelines the next time it synchronizes.
    ++this->PipelineGeneration;
  }
  // Both checks below compare these two with the values cached for the actor.
  const bool usesDeepFramebuffer =
    this->UsesDeepFramebuffer(wgpuRenderer, vtkWebGPUActor::SafeDownCast(actor));
  const vtkTypeUInt32 triangleFragmentDepth =
    this->GetTriangleFragmentDepth(wgpuRenderer, vtkWebGPUActor::SafeDownCast(actor));
  // setup graphics pipeline
  const bool rebuildPipelines = this->GetNeedToRebuildGraphicsPipelines(
    actor, renderer, usesDeepFramebuffer, triangleFragmentDepth);
  if (rebuildPipelines)
  {
    vtkLog(TRACE, "rebuild graphics pipelines");
    if (this->BoundaryEdges)
    {
      this->BoundaryEdges->InvalidateRenderBindGroups();
    }
    // Create bind group for the point/cell attribute buffers.
    this->ReleaseClippingPlanesBindGroups();
    vtkWebGPU::ReleaseAndNull(this->MeshAttributeBindGroup, wgpuBindGroupRelease);
    this->MeshAttributeBindGroup = this->CreateMeshAttributeBindGroup(
      wgpuConfiguration->GetDevice(), this->GetObjectDescription() + "-MeshAttributeBindGroup");
    // render bundle must reference new bind groups and/or pipelines
    wgpuRenderer->InvalidateBundle();
    this->SetupGraphicsPipelines(wgpuRenderWindow->GetDevice(), renderer, actor);
  }
  // invalidate render bundle when any of the cached properties of an actor have changed.
  if (this->CacheActorRendererProperties(
        actor, renderer, usesDeepFramebuffer, triangleFragmentDepth))
  {
    wgpuRenderer->InvalidateBundle();
  }
  auto& state = this->CachedActorRendererProperties[std::make_pair(actor, renderer)];
  if (rebuildPipelines)
  {
    std::copy(std::begin(this->GraphicsPipelineKeys), std::end(this->GraphicsPipelineKeys),
      state.GraphicsPipelineKeys.begin());
    std::copy(std::begin(this->PointSelectionDepthKeys), std::end(this->PointSelectionDepthKeys),
      state.PointSelectionDepthKeys.begin());
    std::copy(
      std::begin(this->ShadowMapKeys), std::end(this->ShadowMapKeys), state.ShadowMapKeys.begin());
    std::copy(std::begin(this->ShadowTransmittanceKeys), std::end(this->ShadowTransmittanceKeys),
      state.ShadowTransmittanceKeys.begin());
    state.LastPipelineGeneration = this->PipelineGeneration;
    state.LastIndexedTriangles = this->IndexedTriangles;
  }
  state.SyncTime.Modified();
}

//------------------------------------------------------------------------------
vtkTypeUInt32 vtkWebGPUPolyDataMapper::GetTriangleFragmentDepth(
  vtkWebGPURenderer* wgpuRenderer, vtkWebGPUActor* wgpuActor)
{
  vtkTypeUInt32 result = 0;
  if (this->UsesFragmentDepth(GFX_PIPELINE_TRIANGLES, wgpuRenderer, wgpuActor))
  {
    result |= 1u;
  }
  if (this->UsesFragmentDepth(
        GFX_PIPELINE_TRIANGLES_HOMOGENEOUS_CELL_SIZE, wgpuRenderer, wgpuActor))
  {
    result |= 2u;
  }
  return result;
}

//------------------------------------------------------------------------------
vtkMTimeType vtkWebGPUPolyDataMapper::GetShaderStateMTime(vtkActor* actor)
{
  vtkMTimeType mtime =
    vtkWebGPUSlangInternals::GetRequestMTime(vtkWebGPUSlangInternals::GetSlangProperty(actor));
  if (auto* wgpuActor = vtkWebGPUActor::SafeDownCast(actor))
  {
    mtime = std::max(mtime, wgpuActor->Internals->Slang.BindingsModified.GetMTime());
  }
  if (auto* mapper = vtkWebGPUPolyDataMapper::SafeDownCast(actor ? actor->GetMapper() : nullptr))
  {
    mtime = std::max(mtime, mapper->SlangShaderPropertyTime.GetMTime());
  }
  return mtime;
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper::SetSlangShaderProperty(vtkWebGPUShaderProperty* property)
{
  if (this->SlangShaderProperty == property)
  {
    return;
  }
  this->SlangShaderProperty = property;
  this->SlangShaderPropertyTime.Modified();
  this->Modified();
}

bool vtkWebGPUPolyDataMapper::CacheActorRendererProperties(vtkActor* actor, vtkRenderer* renderer,
  bool usesDeepFramebuffer, vtkTypeUInt32 triangleFragmentDepth)
{
  const auto key = std::make_pair(actor, renderer);
  auto it = this->CachedActorRendererProperties.find(key);
  auto* displayProperty = actor->GetProperty();
  if (it != this->CachedActorRendererProperties.end() && it->second.Renderer != renderer)
  {
    // The state of a renderer that was destroyed, whose address this one has.
    this->CachedActorRendererProperties.erase(it);
    it = this->CachedActorRendererProperties.end();
  }
  if (it == this->CachedActorRendererProperties.end())
  {
    ActorState state = {};
    state.Renderer = renderer;
    state.LastActorBackfaceCulling = displayProperty->GetBackfaceCulling();
    state.LastActorFrontfaceCulling = displayProperty->GetFrontfaceCulling();
    state.LastRepresentation = displayProperty->GetRepresentation();
    state.LastVertexVisibility = displayProperty->GetVertexVisibility();
    state.LastUsesDeepFramebuffer = usesDeepFramebuffer;
    state.LastWidePoints =
      vtkWebGPUActorInternals::GetPointSize(displayProperty, this->SelectingPoints) > 1;
    state.LastWideLines = displayProperty->GetLineWidth() > 1;
    state.LastLineJoin = displayProperty->GetLineJoin();
    state.LastSelectingPoints = this->SelectingPoints;
    state.LastShadingFeatures = GetShadingFeatures(actor, renderer);
    state.LastShaderPropertyMTime = GetShaderStateMTime(actor);
    state.LastTriangleFragmentDepth = triangleFragmentDepth;
    state.LastNumberOfInstances = this->NumberOfInstances;
    this->CachedActorRendererProperties[key] = state;
    return true;
  }
  else
  {
    auto& state = it->second;
    bool cacheChanged = false;
    if (state.LastActorBackfaceCulling != (displayProperty->GetBackfaceCulling() != 0))
    {
      cacheChanged = true;
    }
    state.LastActorBackfaceCulling = displayProperty->GetBackfaceCulling();
    if (state.LastActorFrontfaceCulling != (displayProperty->GetFrontfaceCulling() != 0))
    {
      cacheChanged = true;
    }
    state.LastActorFrontfaceCulling = displayProperty->GetFrontfaceCulling();
    if (state.LastRepresentation != displayProperty->GetRepresentation())
    {
      cacheChanged = true;
    }
    state.LastRepresentation = displayProperty->GetRepresentation();
    if (state.LastVertexVisibility != (displayProperty->GetVertexVisibility() != 0))
    {
      cacheChanged = true;
    }
    state.LastVertexVisibility = displayProperty->GetVertexVisibility();
    if (state.LastUsesDeepFramebuffer != usesDeepFramebuffer)
    {
      cacheChanged = true;
    }
    state.LastUsesDeepFramebuffer = usesDeepFramebuffer;
    const vtkMTimeType shaderPropertyMTime = GetShaderStateMTime(actor);
    if (state.LastShaderPropertyMTime != shaderPropertyMTime)
    {
      cacheChanged = true;
    }
    state.LastShaderPropertyMTime = shaderPropertyMTime;
    if (state.LastSelectingPoints != this->SelectingPoints)
    {
      cacheChanged = true;
    }
    state.LastSelectingPoints = this->SelectingPoints;
    if (state.LastTriangleFragmentDepth != triangleFragmentDepth)
    {
      cacheChanged = true;
    }
    state.LastTriangleFragmentDepth = triangleFragmentDepth;
    if (state.LastNumberOfInstances != this->NumberOfInstances)
    {
      cacheChanged = true;
    }
    state.LastNumberOfInstances = this->NumberOfInstances;
    const bool widePoints =
      vtkWebGPUActorInternals::GetPointSize(displayProperty, this->SelectingPoints) > 1;
    if (state.LastWidePoints != widePoints)
    {
      cacheChanged = true;
    }
    state.LastWidePoints = widePoints;
    const bool wideLines = displayProperty->GetLineWidth() > 1;
    if (state.LastWideLines != wideLines)
    {
      cacheChanged = true;
    }
    state.LastWideLines = wideLines;
    if (state.LastLineJoin != displayProperty->GetLineJoin())
    {
      cacheChanged = true;
    }
    state.LastLineJoin = displayProperty->GetLineJoin();
    const vtkTypeUInt32 shadingFeatures = GetShadingFeatures(actor, renderer);
    if (state.LastShadingFeatures != shadingFeatures)
    {
      cacheChanged = true;
    }
    state.LastShadingFeatures = shadingFeatures;
    return cacheChanged;
  }
}

//------------------------------------------------------------------------------
const vtkWebGPUPolyDataMapper::ActorState* vtkWebGPUPolyDataMapper::GetCurrentActorState(
  vtkRenderer* renderer, vtkActor* actor) const
{
  // Another actor that synchronizes later in the same pass may add pipelines for its own
  // topology, which leaves the pipelines already built for this actor valid.
  const auto it = this->CachedActorRendererProperties.find(std::make_pair(actor, renderer));
  auto* wgpuRenderer = vtkWebGPURenderer::SafeDownCast(renderer);
  if (it != this->CachedActorRendererProperties.end() && wgpuRenderer &&
    it->second.SyncTime > wgpuRenderer->DeviceResourcesSyncTime)
  {
    return &it->second;
  }
  return nullptr;
}

//------------------------------------------------------------------------------
const std::string* vtkWebGPUPolyDataMapper::GetActorPipelineKeys(
  vtkRenderer* renderer, vtkActor* actor, PipelineVariant variant) const
{
  if (const auto* state = this->GetCurrentActorState(renderer, actor))
  {
    switch (variant)
    {
      case PipelineVariant::PointSelectionDepth:
        return state->PointSelectionDepthKeys.data();
      case PipelineVariant::ShadowMap:
        return state->ShadowMapKeys.data();
      case PipelineVariant::ShadowTransmittance:
        return state->ShadowTransmittanceKeys.data();
      case PipelineVariant::Frame:
        break;
    }
    return state->GraphicsPipelineKeys.data();
  }
  switch (variant)
  {
    case PipelineVariant::PointSelectionDepth:
      return this->PointSelectionDepthKeys;
    case PipelineVariant::ShadowMap:
      return this->ShadowMapKeys;
    case PipelineVariant::ShadowTransmittance:
      return this->ShadowTransmittanceKeys;
    case PipelineVariant::Frame:
      break;
  }
  return this->GraphicsPipelineKeys;
}

//------------------------------------------------------------------------------
bool vtkWebGPUPolyDataMapper::IsDrawingOpaqueShadowMap(vtkRenderer* renderer)
{
  auto* wgpuRenderer = vtkWebGPURenderer::SafeDownCast(renderer);
  return wgpuRenderer &&
    wgpuRenderer->DrawingShadowMap == vtkWebGPURenderer::ShadowMapPass::Depth &&
    !wgpuRenderer->GetRecordingTranslucentPass();
}

//------------------------------------------------------------------------------
bool vtkWebGPUPolyDataMapper::IsDrawingTranslucentShadowMap(vtkRenderer* renderer)
{
  auto* wgpuRenderer = vtkWebGPURenderer::SafeDownCast(renderer);
  return wgpuRenderer && wgpuRenderer->DrawingShadowMap != vtkWebGPURenderer::ShadowMapPass::None &&
    !vtkWebGPUPolyDataMapper::IsDrawingOpaqueShadowMap(renderer);
}

//------------------------------------------------------------------------------
vtkWebGPUPolyDataMapper::PipelineVariant vtkWebGPUPolyDataMapper::GetRecordedPipelineVariant(
  vtkRenderer* renderer)
{
  auto* wgpuRenderer = vtkWebGPURenderer::SafeDownCast(renderer);
  switch (wgpuRenderer ? wgpuRenderer->DrawingShadowMap : vtkWebGPURenderer::ShadowMapPass::None)
  {
    case vtkWebGPURenderer::ShadowMapPass::Depth:
      return PipelineVariant::ShadowMap;
    case vtkWebGPURenderer::ShadowMapPass::Transmittance:
      return PipelineVariant::ShadowTransmittance;
    case vtkWebGPURenderer::ShadowMapPass::None:
      break;
  }
  return PipelineVariant::Frame;
}

//------------------------------------------------------------------------------
bool vtkWebGPUPolyDataMapper::GetActorIndexedTriangles(vtkRenderer* renderer, vtkActor* actor) const
{
  const auto* state = this->GetCurrentActorState(renderer, actor);
  return state ? state->LastIndexedTriangles : this->IndexedTriangles;
}

//------------------------------------------------------------------------------
vtkWebGPUPolyDataMapper::DrawCallArgs vtkWebGPUPolyDataMapper::GetDrawCallArgs(
  GraphicsPipelineType pipelineType,
  vtkWebGPUCellToPrimitiveConverter::TopologySourceType topologySourceType)
{
  const auto& bgInfo = this->TopologyBindGroupInfos[topologySourceType];
  switch (topologySourceType)
  {
    case vtkWebGPUCellToPrimitiveConverter::TOPOLOGY_SOURCE_VERTS:
    case vtkWebGPUCellToPrimitiveConverter::TOPOLOGY_SOURCE_LINE_POINTS:
    case vtkWebGPUCellToPrimitiveConverter::TOPOLOGY_SOURCE_POLYGON_POINTS:
      if (pipelineType == GFX_PIPELINE_POINTS ||
        pipelineType == GFX_PIPELINE_POINTS_HOMOGENEOUS_CELL_SIZE)
      {
        return { /*VertexOffset=*/0, /*vertexCount=*/bgInfo.VertexCount, /*InstanceOffset=*/0,
          /*instanceCount=*/1 };
      }
      if (pipelineType == GFX_PIPELINE_POINTS_SHAPED ||
        pipelineType == GFX_PIPELINE_POINTS_SHAPED_HOMOGENEOUS_CELL_SIZE)
      {
        return { /*VertexOffset=*/0, /*vertexCount=*/4, /*InstanceOffset=*/0,
          /*instanceCount=*/bgInfo.VertexCount };
      }
      break;
    case vtkWebGPUCellToPrimitiveConverter::TOPOLOGY_SOURCE_LINES:
    case vtkWebGPUCellToPrimitiveConverter::TOPOLOGY_SOURCE_POLYGON_EDGES:
      if (pipelineType == GFX_PIPELINE_LINES ||
        pipelineType == GFX_PIPELINE_LINES_HOMOGENEOUS_CELL_SIZE)
      {
        return { /*VertexOffset=*/0, /*vertexCount=*/bgInfo.VertexCount, /*InstanceOffset=*/0,
          /*instanceCount=*/1 };
      }
      if (pipelineType == GFX_PIPELINE_LINES_THICK ||
        pipelineType == GFX_PIPELINE_LINES_THICK_HOMOGENEOUS_CELL_SIZE)
      {
        return { /*VertexOffset=*/0, /*vertexCount=*/4, /*InstanceOffset=*/0,
          /*instanceCount=*/bgInfo.VertexCount / 2 };
      }
      if (pipelineType == GFX_PIPELINE_LINES_MITER_JOIN ||
        pipelineType == GFX_PIPELINE_LINES_MITER_JOIN_HOMOGENEOUS_CELL_SIZE)
      {
        return { /*VertexOffset=*/0, /*vertexCount=*/4, /*InstanceOffset=*/0,
          /*instanceCount=*/bgInfo.VertexCount / 2 };
      }
      if (pipelineType == GFX_PIPELINE_LINES_ROUND_CAP_ROUND_JOIN ||
        pipelineType == GFX_PIPELINE_LINES_ROUND_CAP_ROUND_JOIN_HOMOGENEOUS_CELL_SIZE)
      {
        return { /*VertexOffset=*/0, /*vertexCount=*/36, /*InstanceOffset=*/0,
          /*instanceCount=*/bgInfo.VertexCount / 2 };
      }
      break;
    case vtkWebGPUCellToPrimitiveConverter::TOPOLOGY_SOURCE_POLYGONS:
      return { /*VertexOffset=*/0, /*vertexCount=*/bgInfo.VertexCount, /*InstanceOffset=*/0,
        /*instanceCount=*/static_cast<std::uint32_t>(this->NumberOfInstances) };
    case vtkWebGPUCellToPrimitiveConverter::NUM_TOPOLOGY_SOURCE_TYPES:
    default:
      break;
  }
  return {};
}

//------------------------------------------------------------------------------
vtkWebGPUPolyDataMapper::DrawCallArgs vtkWebGPUPolyDataMapper::GetDrawCallArgsForDrawingVertices(
  vtkWebGPUCellToPrimitiveConverter::TopologySourceType topologySourceType)
{
  const auto& bgInfo = this->TopologyBindGroupInfos[topologySourceType];
  return { /*VertexOffset=*/0, /*VertexCount=*/4, /*InstanceOffset=*/0,
    /*InstanceCount=*/bgInfo.VertexCount };
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper::RecordPointSelectionDepthPass(
  vtkRenderer* renderer, vtkActor* actor, const WGPURenderPassEncoder& passEncoder)
{
  WGPURenderPassEncoder encoder(passEncoder);
  auto* wgpuRenderWindow = vtkWebGPURenderWindow::SafeDownCast(renderer->GetRenderWindow());
  auto* wgpuPipelineCache = wgpuRenderWindow->GetWGPUPipelineCache();
  const int representation = actor->GetProperty()->GetRepresentation();
  for (const auto& pipelineMapping : PipelineBindGroupCombos[representation])
  {
    const auto& pipelineType = pipelineMapping.first;
    if (!this->IsPipelineSupported(pipelineType))
    {
      continue;
    }
    const auto& pipelineKey = this->GetActorPipelineKeys(
      renderer, actor, PipelineVariant::PointSelectionDepth)[pipelineType];
    if (pipelineKey.empty())
    {
      continue;
    }
    WGPURenderPipeline pipeline = wgpuPipelineCache->GetRenderPipeline(pipelineKey);
    if (pipeline == nullptr)
    {
      continue;
    }
    bool pipelineBound = false;
    for (const auto& bindGroupType : pipelineMapping.second)
    {
      const auto& bgInfo = this->TopologyBindGroupInfos[bindGroupType];
      if (bgInfo.VertexCount == 0)
      {
        continue;
      }
      const bool homogeneous = bgInfo.CellIdBuffer == nullptr;
      if (homogeneous != IsPipelineForHomogeneousCellSize(pipelineType))
      {
        continue;
      }
      if (!pipelineBound)
      {
        wgpuRenderPassEncoderSetPipeline(encoder, pipeline);
        pipelineBound = true;
      }
      wgpuRenderPassEncoderSetBindGroup(encoder, 3, bgInfo.BindGroup, 0, nullptr);
      const auto args = this->GetDrawCallArgs(pipelineType, bindGroupType);
      wgpuRenderPassEncoderDraw(
        encoder, args.VertexCount, args.InstanceCount, args.VertexOffset, args.InstanceOffset);
    }
  }
}

void vtkWebGPUPolyDataMapper::RecordPointSelectionDepthPass(
  vtkRenderer* renderer, vtkActor* actor, const WGPURenderBundleEncoder& bundleEncoder)
{
  WGPURenderBundleEncoder encoder(bundleEncoder);
  auto* wgpuRenderWindow = vtkWebGPURenderWindow::SafeDownCast(renderer->GetRenderWindow());
  auto* wgpuPipelineCache = wgpuRenderWindow->GetWGPUPipelineCache();
  const int representation = actor->GetProperty()->GetRepresentation();
  for (const auto& pipelineMapping : PipelineBindGroupCombos[representation])
  {
    const auto& pipelineType = pipelineMapping.first;
    if (!this->IsPipelineSupported(pipelineType))
    {
      continue;
    }
    const auto& pipelineKey = this->GetActorPipelineKeys(
      renderer, actor, PipelineVariant::PointSelectionDepth)[pipelineType];
    if (pipelineKey.empty())
    {
      continue;
    }
    WGPURenderPipeline pipeline = wgpuPipelineCache->GetRenderPipeline(pipelineKey);
    if (pipeline == nullptr)
    {
      continue;
    }
    bool pipelineBound = false;
    for (const auto& bindGroupType : pipelineMapping.second)
    {
      const auto& bgInfo = this->TopologyBindGroupInfos[bindGroupType];
      if (bgInfo.VertexCount == 0)
      {
        continue;
      }
      const bool homogeneous = bgInfo.CellIdBuffer == nullptr;
      if (homogeneous != IsPipelineForHomogeneousCellSize(pipelineType))
      {
        continue;
      }
      if (!pipelineBound)
      {
        wgpuRenderBundleEncoderSetPipeline(encoder, pipeline);
        pipelineBound = true;
      }
      wgpuRenderBundleEncoderSetBindGroup(encoder, 3, bgInfo.BindGroup, 0, nullptr);
      const auto args = this->GetDrawCallArgs(pipelineType, bindGroupType);
      wgpuRenderBundleEncoderDraw(
        encoder, args.VertexCount, args.InstanceCount, args.VertexOffset, args.InstanceOffset);
    }
  }
}

//------------------------------------------------------------------------------
std::vector<vtkWebGPUPolyDataMapper::ActivePipeline>
vtkWebGPUPolyDataMapper::CollectActivePipelines(vtkActor* actor, int representation)
{
  auto* displayProperty = actor->GetProperty();
  const float pointSize =
    vtkWebGPUActorInternals::GetPointSize(displayProperty, this->SelectingPoints);
  const float lineWidth = displayProperty->GetLineWidth();
  const auto lineJoinType = displayProperty->GetLineJoin();
  const bool showVertices = displayProperty->GetVertexVisibility();

  std::vector<ActivePipeline> active;
  for (const auto& pipelineMapping : PipelineBindGroupCombos[representation])
  {
    const auto& pipelineType = pipelineMapping.first;
    // Skip pipelines that are not supported.
    if (!this->IsPipelineSupported(pipelineType))
    {
      continue;
    }
    bool skip = false;
    switch (pipelineType)
    {
      case GFX_PIPELINE_POINTS:
        // do not draw points wider than 1 pixel using GFX_PIPELINE_POINTS pipeline.
        // instead, let the GFX_PIPELINE_POINTS_SHAPED pipeline render the points
        // if that is supported.
        skip = (pointSize > 1) && this->IsPipelineSupported(GFX_PIPELINE_POINTS_SHAPED);
        break;
      case GFX_PIPELINE_POINTS_HOMOGENEOUS_CELL_SIZE:
        // do not draw points wider than 1 pixel using GFX_PIPELINE_POINTS pipeline.
        // instead, let the GFX_PIPELINE_POINTS_SHAPED pipeline render the points
        // if that is supported.
        skip = (pointSize > 1) &&
          this->IsPipelineSupported(GFX_PIPELINE_POINTS_SHAPED_HOMOGENEOUS_CELL_SIZE);
        break;
      case GFX_PIPELINE_POINTS_SHAPED:
      case GFX_PIPELINE_POINTS_SHAPED_HOMOGENEOUS_CELL_SIZE:
        // Skip GFX_PIPELINE_POINTS_SHAPED for pointSize <= 1
        skip = pointSize <= 1;
        break;
      case GFX_PIPELINE_LINES:
        // do not draw lines wider than 1 pixel using GFX_PIPELINE_LINES pipeline.
        // instead, let the GFX_PIPELINE_LINES_THICK pipeline render the points.
        // GFX_PIPELINE_LINES_MITER_JOIN is used if "vtkProperty::UseMiterJoin" is turned on.
        // GFX_PIPELINE_LINES_ROUND_CAP_ROUND_JOIN is used if "vtkProperty::UseRoundCapRoundJoin" is
        // turned on.
        if (lineWidth > 1)
        {
          skip = this->IsPipelineSupported(GFX_PIPELINE_LINES_THICK) ||
            this->IsPipelineSupported(GFX_PIPELINE_LINES_ROUND_CAP_ROUND_JOIN) ||
            this->IsPipelineSupported(GFX_PIPELINE_LINES_MITER_JOIN);
        }
        break;
      case GFX_PIPELINE_LINES_HOMOGENEOUS_CELL_SIZE:
        // do not draw lines wider than 1 pixel using GFX_PIPELINE_LINES pipeline.
        // instead, let the GFX_PIPELINE_LINES_THICK pipeline render the points.
        // GFX_PIPELINE_LINES_MITER_JOIN is used if "vtkProperty::UseMiterJoin" is turned on.
        // GFX_PIPELINE_LINES_ROUND_CAP_ROUND_JOIN is used if "vtkProperty::UseRoundCapRoundJoin" is
        // turned on.
        if (lineWidth > 1)
        {
          skip = this->IsPipelineSupported(GFX_PIPELINE_LINES_THICK_HOMOGENEOUS_CELL_SIZE) ||
            this->IsPipelineSupported(
              GFX_PIPELINE_LINES_ROUND_CAP_ROUND_JOIN_HOMOGENEOUS_CELL_SIZE) ||
            this->IsPipelineSupported(GFX_PIPELINE_LINES_MITER_JOIN_HOMOGENEOUS_CELL_SIZE);
        }
        break;
      case GFX_PIPELINE_LINES_THICK:
      case GFX_PIPELINE_LINES_THICK_HOMOGENEOUS_CELL_SIZE:
        skip = (lineWidth <= 1) || (lineJoinType != vtkProperty::LineJoinType::NoJoin);
        break;
      case GFX_PIPELINE_LINES_MITER_JOIN:
      case GFX_PIPELINE_LINES_MITER_JOIN_HOMOGENEOUS_CELL_SIZE:
        skip = (lineWidth <= 1) || (lineJoinType != vtkProperty::LineJoinType::MiterJoin);
        break;
      case GFX_PIPELINE_LINES_ROUND_CAP_ROUND_JOIN:
      case GFX_PIPELINE_LINES_ROUND_CAP_ROUND_JOIN_HOMOGENEOUS_CELL_SIZE:
        skip = (lineWidth <= 1) || (lineJoinType != vtkProperty::LineJoinType::RoundCapRoundJoin);
        break;
      case GFX_PIPELINE_TRIANGLES:
      case GFX_PIPELINE_TRIANGLES_HOMOGENEOUS_CELL_SIZE:
      case GFX_PIPELINE_NB_TYPES:
        break;
    }
    if (skip)
    {
      continue;
    }

    const bool homogeneous = IsPipelineForHomogeneousCellSize(pipelineType);
    std::vector<vtkWebGPUCellToPrimitiveConverter::TopologySourceType> bindGroupTypes;
    for (const auto& bindGroupType : pipelineMapping.second)
    {
      const auto& bgInfo = this->TopologyBindGroupInfos[bindGroupType];
      if (bgInfo.VertexCount == 0)
      {
        continue;
      }
      if ((bgInfo.CellIdBuffer == nullptr) == homogeneous)
      {
        bindGroupTypes.emplace_back(bindGroupType);
      }
    }
    if (!bindGroupTypes.empty())
    {
      active.push_back({ pipelineType, std::move(bindGroupTypes), false });
    }
  }

  if (showVertices && (representation != VTK_POINTS)) // Don't draw vertices on top of points.
  {
    std::vector<vtkWebGPUCellToPrimitiveConverter::TopologySourceType> homogeneousBindGroupTypes,
      nonHomogeneousBindGroupTypes;
    for (const auto& bindGroupType : { vtkWebGPUCellToPrimitiveConverter::TOPOLOGY_SOURCE_VERTS,
           vtkWebGPUCellToPrimitiveConverter::TOPOLOGY_SOURCE_LINE_POINTS,
           vtkWebGPUCellToPrimitiveConverter::TOPOLOGY_SOURCE_POLYGON_POINTS })
    {
      const auto& bgInfo = this->TopologyBindGroupInfos[bindGroupType];
      if (bgInfo.VertexCount == 0)
      {
        continue;
      }
      if (bgInfo.CellIdBuffer == nullptr)
      {
        homogeneousBindGroupTypes.emplace_back(bindGroupType);
      }
      else
      {
        nonHomogeneousBindGroupTypes.emplace_back(bindGroupType);
      }
    }
    if (!homogeneousBindGroupTypes.empty())
    {
      const auto pipelineType =
        (pointSize > 1 &&
          this->IsPipelineSupported(GFX_PIPELINE_POINTS_SHAPED_HOMOGENEOUS_CELL_SIZE))
        ? GFX_PIPELINE_POINTS_SHAPED_HOMOGENEOUS_CELL_SIZE
        : GFX_PIPELINE_POINTS_HOMOGENEOUS_CELL_SIZE;
      active.push_back({ pipelineType, std::move(homogeneousBindGroupTypes), true });
    }
    if (!nonHomogeneousBindGroupTypes.empty())
    {
      const auto pipelineType =
        (pointSize > 1 && this->IsPipelineSupported(GFX_PIPELINE_POINTS_SHAPED))
        ? GFX_PIPELINE_POINTS_SHAPED
        : GFX_PIPELINE_POINTS;
      active.push_back({ pipelineType, std::move(nonHomogeneousBindGroupTypes), true });
    }
  }
  return active;
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper::RecordDrawCommands(
  vtkRenderer* renderer, vtkActor* actor, const WGPURenderPassEncoder& passEncoder)
{
  vtkLogScopeFunction(TRACE);
  WGPURenderPassEncoder encoder(passEncoder);
  wgpuRenderPassEncoderSetBindGroup(encoder, 2, this->GetMeshAttributeBindGroup(renderer, actor),
    this->MeshAttributeDynamicOffsets.size(), this->MeshAttributeDynamicOffsets.data());
  this->SetVertexBuffers(passEncoder);

  if (this->SelectingPoints)
  {
    this->RecordPointSelectionDepthPass(renderer, actor, passEncoder);
  }

  const int representation =
    this->SelectingPoints ? VTK_POINTS : actor->GetProperty()->GetRepresentation();

  auto* wgpuRenderWindow = vtkWebGPURenderWindow::SafeDownCast(renderer->GetRenderWindow());
  auto* wgpuPipelineCache = wgpuRenderWindow->GetWGPUPipelineCache();

  // Draw indexed only with the triangle pipeline built for it, whatever the actor's state now.
  const bool indexedTriangles = this->GetActorIndexedTriangles(renderer, actor);
  for (const auto& activePipeline : this->CollectActivePipelines(actor, representation))
  {
    const auto& pipelineKey = this->GetActorPipelineKeys(renderer, actor,
      vtkWebGPUPolyDataMapper::GetRecordedPipelineVariant(renderer))[activePipeline.Type];
    const auto pipelineLabel =
      this->GetObjectDescription() + this->GetGraphicsPipelineTypeAsString(activePipeline.Type);
    WGPURenderPipeline pipeline = wgpuPipelineCache->GetRenderPipeline(pipelineKey);
    if (pipeline == nullptr)
    {
      // Binding a null pipeline crashes inside the WebGPU implementation.
      vtkErrorMacro(<< "No render pipeline was built for " << pipelineLabel);
      continue;
    }
    wgpuRenderPassEncoderSetPipeline(encoder, pipeline);
    vtkScopedEncoderDebugGroup(passEncoder, pipelineLabel.c_str());
    for (const auto& bindGroupType : activePipeline.BindGroupTypes)
    {
      const auto& bgInfo = this->TopologyBindGroupInfos[bindGroupType];
      wgpuRenderPassEncoderSetBindGroup(encoder, 3, bgInfo.BindGroup, 0, nullptr);
      const auto topologyBGInfoName =
        vtkWebGPUCellToPrimitiveConverter::GetTopologySourceTypeAsString(bindGroupType);
      vtkScopedEncoderDebugGroup(passEncoder, topologyBGInfoName);
      const auto args = activePipeline.DrawAsVertices
        ? this->GetDrawCallArgsForDrawingVertices(bindGroupType)
        : this->GetDrawCallArgs(activePipeline.Type, bindGroupType);
      if (!activePipeline.DrawAsVertices &&
        activePipeline.Type == GFX_PIPELINE_TRIANGLES_HOMOGENEOUS_CELL_SIZE && indexedTriangles)
      {
        wgpuRenderPassEncoderSetIndexBuffer(
          encoder, bgInfo.ConnectivityBuffer, WGPUIndexFormat_Uint32, 0, WGPU_WHOLE_SIZE);
        wgpuRenderPassEncoderDrawIndexed(
          encoder, args.VertexCount, args.InstanceCount, args.VertexOffset, 0, args.InstanceOffset);
      }
      else
      {
        wgpuRenderPassEncoderDraw(
          encoder, args.VertexCount, args.InstanceCount, args.VertexOffset, args.InstanceOffset);
      }
    }
  }
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper::RecordDrawCommands(
  vtkRenderer* renderer, vtkActor* actor, const WGPURenderBundleEncoder& bundleEncoder)
{
  vtkLog(TRACE, "record draw commands to bundle");
  WGPURenderBundleEncoder encoder(bundleEncoder);
  wgpuRenderBundleEncoderSetBindGroup(encoder, 2, this->GetMeshAttributeBindGroup(renderer, actor),
    this->MeshAttributeDynamicOffsets.size(), this->MeshAttributeDynamicOffsets.data());
  this->SetVertexBuffers(bundleEncoder);

  if (this->SelectingPoints)
  {
    this->RecordPointSelectionDepthPass(renderer, actor, bundleEncoder);
  }

  auto* wgpuRenderWindow = vtkWebGPURenderWindow::SafeDownCast(renderer->GetRenderWindow());
  auto* wgpuPipelineCache = wgpuRenderWindow->GetWGPUPipelineCache();

  const int representation =
    this->SelectingPoints ? VTK_POINTS : actor->GetProperty()->GetRepresentation();

  // Draw indexed only with the triangle pipeline built for it, whatever the actor's state now.
  const bool indexedTriangles = this->GetActorIndexedTriangles(renderer, actor);
  for (const auto& activePipeline : this->CollectActivePipelines(actor, representation))
  {
    const auto& pipelineKey = this->GetActorPipelineKeys(renderer, actor,
      vtkWebGPUPolyDataMapper::GetRecordedPipelineVariant(renderer))[activePipeline.Type];
    const auto pipelineLabel =
      this->GetObjectDescription() + this->GetGraphicsPipelineTypeAsString(activePipeline.Type);
    WGPURenderPipeline pipeline = wgpuPipelineCache->GetRenderPipeline(pipelineKey);
    if (pipeline == nullptr)
    {
      // Binding a null pipeline crashes inside the WebGPU implementation.
      vtkErrorMacro(<< "No render pipeline was built for " << pipelineLabel);
      continue;
    }
    wgpuRenderBundleEncoderSetPipeline(encoder, pipeline);
    vtkScopedEncoderDebugGroup(bundleEncoder, pipelineLabel.c_str());
    for (const auto& bindGroupType : activePipeline.BindGroupTypes)
    {
      const auto& bgInfo = this->TopologyBindGroupInfos[bindGroupType];
      wgpuRenderBundleEncoderSetBindGroup(encoder, 3, bgInfo.BindGroup, 0, nullptr);
      const auto topologyBGInfoName =
        vtkWebGPUCellToPrimitiveConverter::GetTopologySourceTypeAsString(bindGroupType);
      vtkScopedEncoderDebugGroup(bundleEncoder, topologyBGInfoName);
      const auto args = activePipeline.DrawAsVertices
        ? this->GetDrawCallArgsForDrawingVertices(bindGroupType)
        : this->GetDrawCallArgs(activePipeline.Type, bindGroupType);
      if (!activePipeline.DrawAsVertices &&
        activePipeline.Type == GFX_PIPELINE_TRIANGLES_HOMOGENEOUS_CELL_SIZE && indexedTriangles)
      {
        wgpuRenderBundleEncoderSetIndexBuffer(
          encoder, bgInfo.ConnectivityBuffer, WGPUIndexFormat_Uint32, 0, WGPU_WHOLE_SIZE);
        wgpuRenderBundleEncoderDrawIndexed(
          encoder, args.VertexCount, args.InstanceCount, args.VertexOffset, 0, args.InstanceOffset);
      }
      else
      {
        wgpuRenderBundleEncoderDraw(
          encoder, args.VertexCount, args.InstanceCount, args.VertexOffset, args.InstanceOffset);
      }
    }
  }
}

//------------------------------------------------------------------------------
std::vector<WGPUBindGroupLayoutEntry> vtkWebGPUPolyDataMapper::GetMeshBindGroupLayoutEntries()
{
  std::vector<WGPUBindGroupLayoutEntry> entries;
  std::uint32_t bindingId = 0;
  auto addBufferEntry = [&entries](
                          vtkWebGPUBindGroupLayoutInternals::LayoutEntryInitializationHelper helper)
  { entries.push_back(helper); };
  for (int attributeIndex = 0; attributeIndex < POINT_NB_ATTRIBUTES; ++attributeIndex)
  {
    if (this->HasPointAttributes[attributeIndex])
    {
      addBufferEntry(
        { bindingId++, WGPUShaderStage_Vertex, WGPUBufferBindingType_ReadOnlyStorage });
    }
  }
  if (this->HasPointAttributes[POINT_COLOR_UVS])
  {
    if (this->ColorTextureHostResource != nullptr)
    {
      if (auto devRc = this->ColorTextureHostResource->GetDeviceResource())
      {
        entries.push_back(devRc->MakeSamplerBindGroupLayoutEntry(
          bindingId++, static_cast<WGPUShaderStage>(WGPUShaderStage_Fragment)));
        entries.push_back(devRc->MakeTextureViewBindGroupLayoutEntry(
          bindingId++, static_cast<WGPUShaderStage>(WGPUShaderStage_Fragment)));
      }
    }
  }
  for (int attributeIndex = 0; attributeIndex < CELL_NB_ATTRIBUTES; ++attributeIndex)
  {
    if (this->HasCellAttributes[attributeIndex])
    {
      addBufferEntry(
        { bindingId++, WGPUShaderStage_Vertex, WGPUBufferBindingType_ReadOnlyStorage });
    }
  }
  if (this->GetNumberOfClippingPlanes() > 0)
  {
    addBufferEntry({ bindingId++, WGPUShaderStage_Vertex | WGPUShaderStage_Fragment,
      WGPUBufferBindingType_ReadOnlyStorage });
  }
  if (this->HasBoundaryEdges())
  {
    // One storage buffer per stage. The vertex stage reads the patch owner and
    // its segment range from the topology and passes them on; the fragment
    // stage reads the view's projected segments and tiles.
    addBufferEntry({ bindingId++, WGPUShaderStage_Vertex, WGPUBufferBindingType_ReadOnlyStorage });
    addBufferEntry(
      { bindingId++, WGPUShaderStage_Fragment, WGPUBufferBindingType_ReadOnlyStorage });
  }
  return entries;
}

//------------------------------------------------------------------------------
WGPUBindGroupLayout vtkWebGPUPolyDataMapper::CreateMeshAttributeBindGroupLayout(
  const WGPUDevice& device, const std::string& label)
{
  return vtkWebGPUBindGroupLayoutInternals::MakeBindGroupLayout(
    device, this->GetMeshBindGroupLayoutEntries(), label);
}

//------------------------------------------------------------------------------
std::vector<WGPUBindGroupLayoutEntry> vtkWebGPUPolyDataMapper::GetTopologyBindGroupLayoutEntries(
  bool homogeneousCellSize, bool useEdgeArray)
{
  std::vector<WGPUBindGroupLayoutEntry> entries;
  std::uint32_t bindingId = 0;
  auto addBufferEntry = [&entries](
                          vtkWebGPUBindGroupLayoutInternals::LayoutEntryInitializationHelper helper)
  { entries.push_back(helper); };
  if (homogeneousCellSize)
  {
    // connectivity
    addBufferEntry({
      bindingId++,
      WGPUShaderStage_Vertex,
      WGPUBufferBindingType_ReadOnlyStorage,
    });
    // cell_id_offset
    addBufferEntry({
      bindingId++,
      WGPUShaderStage_Vertex | WGPUShaderStage_Fragment,
      WGPUBufferBindingType_Uniform,
    });
  }
  else
  {
    // connectivity, cell_ids [,edge_array]
    std::size_t numberOfBindings = useEdgeArray ? 3 : 2;
    for (std::size_t i = 0; i < numberOfBindings; ++i)
    {
      addBufferEntry({
        bindingId++,
        WGPUShaderStage_Vertex,
        WGPUBufferBindingType_ReadOnlyStorage,
      });
    }
  }
  return entries;
}

//------------------------------------------------------------------------------
WGPUBindGroupLayout vtkWebGPUPolyDataMapper::CreateTopologyBindGroupLayout(
  const WGPUDevice& device, const std::string& label, bool homogeneousCellSize, bool useEdgeArray)
{
  return vtkWebGPUBindGroupLayoutInternals::MakeBindGroupLayout(
    device, this->GetTopologyBindGroupLayoutEntries(homogeneousCellSize, useEdgeArray), label);
}

//------------------------------------------------------------------------------
std::vector<WGPUBindGroupEntry> vtkWebGPUPolyDataMapper::GetMeshBindGroupEntries()
{
  std::vector<WGPUBindGroupEntry> entries;
  std::uint32_t bindingId = 0;
  auto addBufferEntry = [&entries](std::uint32_t binding, const WGPUBuffer& buffer)
  {
    auto entry =
      vtkWebGPUBindGroupInternals::BindingInitializationHelper{ binding, buffer, 0 }.GetAsBinding();
    entries.push_back(entry);
  };
  for (int attributeIndex = 0; attributeIndex < POINT_NB_ATTRIBUTES; ++attributeIndex)
  {
    if (this->HasPointAttributes[attributeIndex])
    {
      addBufferEntry(bindingId++, this->PointBuffers[attributeIndex].Buffer);
    }
  }
  if (this->HasPointAttributes[POINT_COLOR_UVS])
  {
    if (this->ColorTextureHostResource != nullptr)
    {
      if (auto devRc = this->ColorTextureHostResource->GetDeviceResource())
      {
        entries.push_back(devRc->MakeSamplerBindGroupEntry(bindingId++));
        entries.push_back(devRc->MakeTextureViewBindGroupEntry(bindingId++));
      }
    }
  }
  for (int attributeIndex = 0; attributeIndex < CELL_NB_ATTRIBUTES; ++attributeIndex)
  {
    if (this->HasCellAttributes[attributeIndex])
    {
      addBufferEntry(bindingId++, this->CellBuffers[attributeIndex].Buffer);
    }
  }
  if (this->GetNumberOfClippingPlanes() > 0)
  {
    addBufferEntry(bindingId++, this->ClippingPlanesBuffer);
  }
  if (this->HasBoundaryEdges())
  {
    addBufferEntry(bindingId++, this->BoundaryEdges->GetTopologyBuffer());
    addBufferEntry(bindingId++, this->BoundaryEdges->GetViewBuffer());
  }
  return entries;
}

//------------------------------------------------------------------------------
WGPUBindGroup vtkWebGPUPolyDataMapper::CreateMeshAttributeBindGroup(
  const WGPUDevice& device, const std::string& label)
{
  vtkWebGPU::BindGroupLayout layout = vtkWebGPU::BindGroupLayout::Acquire(
    this->CreateMeshAttributeBindGroupLayout(device, label + "_LAYOUT"));

  return vtkWebGPUBindGroupInternals::MakeBindGroup(
    device, layout, this->GetMeshBindGroupEntries(), label);
}

//------------------------------------------------------------------------------
std::vector<WGPUBindGroupEntry> vtkWebGPUPolyDataMapper::GetTopologyBindGroupEntries(
  vtkWebGPUCellToPrimitiveConverter::TopologySourceType topologySourceType,
  bool homogeneousCellSize, bool useEdgeArray)
{
  std::vector<WGPUBindGroupEntry> entries;
  std::uint32_t bindingId = 0;
  const auto& info = this->TopologyBindGroupInfos[topologySourceType];
  auto addBufferEntry = [&entries](std::uint32_t binding, const WGPUBuffer& buffer)
  {
    auto entry =
      vtkWebGPUBindGroupInternals::BindingInitializationHelper{ binding, buffer }.GetAsBinding();
    entries.push_back(entry);
  };
  if (homogeneousCellSize)
  {
    // connectivity
    addBufferEntry(bindingId++, info.ConnectivityBuffer);
    // cell_id_offset
    addBufferEntry(bindingId++, info.CellIdOffsetUniformBuffer);
  }
  else
  {
    // connectivity, cell_ids [,edge_array]
    std::size_t numberOfBindings = useEdgeArray ? 3 : 2;
    std::array<WGPUBuffer, 3> buffers = { info.ConnectivityBuffer, info.CellIdBuffer,
      info.EdgeArrayBuffer };
    for (std::size_t i = 0; i < numberOfBindings; ++i)
    {
      addBufferEntry(bindingId++, buffers[i]);
    }
  }
  return entries;
}

//------------------------------------------------------------------------------
WGPUBindGroup vtkWebGPUPolyDataMapper::CreateTopologyBindGroup(const WGPUDevice& device,
  const std::string& label,
  vtkWebGPUCellToPrimitiveConverter::TopologySourceType topologySourceType)
{
  const auto& info = this->TopologyBindGroupInfos[topologySourceType];
  bool homogeneousCellSize = info.CellIdBuffer == nullptr;
  bool useEdgeArray = info.EdgeArrayBuffer != nullptr;
  vtkWebGPU::BindGroupLayout layout =
    vtkWebGPU::BindGroupLayout::Acquire(this->CreateTopologyBindGroupLayout(
      device, label + "_LAYOUT", homogeneousCellSize, useEdgeArray));
  return vtkWebGPUBindGroupInternals::MakeBindGroup(device, layout,
    this->GetTopologyBindGroupEntries(topologySourceType, homogeneousCellSize, useEdgeArray),
    label);
}

//------------------------------------------------------------------------------
unsigned long vtkWebGPUPolyDataMapper::GetPointAttributeByteSize(
  vtkWebGPUPolyDataMapper::PointDataAttributes attribute)
{
  switch (attribute)
  {
    case PointDataAttributes::POINT_POSITIONS:
      return static_cast<unsigned long>(
        this->CurrentInput->GetNumberOfPoints() * 3 * sizeof(vtkTypeFloat32));

    case PointDataAttributes::POINT_COLORS:
      return this->HasPointAttributes[POINT_COLORS]
        ? static_cast<unsigned long>(this->Colors->GetDataSize() * sizeof(vtkTypeFloat32))
        : 0;

    case PointDataAttributes::POINT_NORMALS:
      if (this->HasPointAttributes[attribute])
      {
        return static_cast<unsigned long>(
          this->CurrentInput->GetPointData()->GetNormals()->GetNumberOfValues() *
          sizeof(vtkTypeFloat32));
      }

      break;

    case PointDataAttributes::POINT_TANGENTS:
      if (this->HasPointAttributes[attribute])
      {
        return static_cast<unsigned long>(
          this->CurrentInput->GetPointData()->GetTangents()->GetNumberOfValues() *
          sizeof(vtkTypeFloat32));
      }

      break;

    case PointDataAttributes::POINT_UVS:
      if (this->HasPointAttributes[attribute])
      {
        return static_cast<unsigned long>(
          this->CurrentInput->GetPointData()->GetTCoords()->GetNumberOfValues() *
          sizeof(vtkTypeFloat32));
      }
      break;

    case PointDataAttributes::POINT_COLOR_UVS:
      if (this->HasPointAttributes[attribute])
      {
        return static_cast<unsigned long>(
          this->ColorCoordinates->GetNumberOfValues() * sizeof(vtkTypeFloat32));
      }
      break;

    default:
      break;
  }

  return 0;
}

//------------------------------------------------------------------------------
unsigned long vtkWebGPUPolyDataMapper::GetCellAttributeByteSize(
  vtkWebGPUPolyDataMapper::CellDataAttributes attribute)
{
  switch (attribute)
  {
    case CellDataAttributes::CELL_COLORS:
      if (this->HasCellAttributes[attribute])
      {
        // are we using a single color value replicated over all cells?
        if (this->FieldDataTupleId > -1 && this->ScalarMode == VTK_SCALAR_MODE_USE_FIELD_DATA)
        {
          return static_cast<unsigned long>(this->CurrentInput->GetNumberOfCells() *
            this->Colors->GetNumberOfComponents() * sizeof(vtkTypeFloat32));
        }
        else
        {
          return static_cast<unsigned long>(this->Colors->GetDataSize() * sizeof(vtkTypeFloat32));
        }
      }

      break;

    case CellDataAttributes::CELL_NORMALS:
      if (this->HasCellAttributes[attribute])
      {
        return static_cast<unsigned long>(
          this->CurrentInput->GetCellData()->GetNormals()->GetDataSize() * sizeof(vtkTypeFloat32));
      }

      break;

    default:
      break;
  }

  return 0;
}

//------------------------------------------------------------------------------
unsigned long vtkWebGPUPolyDataMapper::GetPointAttributeElementSize(
  vtkWebGPUPolyDataMapper::PointDataAttributes attribute)
{
  switch (attribute)
  {
    case PointDataAttributes::POINT_POSITIONS:
      return 3 * sizeof(vtkTypeFloat32);

    case PointDataAttributes::POINT_COLORS:
      if (this->HasPointAttributes[POINT_COLORS])
      {
        return vtkDataArray::SafeDownCast(this->Colors)->GetNumberOfComponents() *
          sizeof(vtkTypeFloat32);
      }

      break;

    case PointDataAttributes::POINT_NORMALS:
      if (this->HasPointAttributes[attribute])
      {
        return this->CurrentInput->GetPointData()->GetNormals()->GetNumberOfComponents() *
          sizeof(vtkTypeFloat32);
      }

      break;

    case PointDataAttributes::POINT_TANGENTS:
      if (this->HasPointAttributes[attribute])
      {
        return this->CurrentInput->GetPointData()->GetTangents()->GetNumberOfComponents() *
          sizeof(vtkTypeFloat32);
      }

      break;

    case PointDataAttributes::POINT_UVS:
      if (this->HasPointAttributes[attribute])
      {
        return this->CurrentInput->GetPointData()->GetTCoords()->GetNumberOfComponents() *
          sizeof(vtkTypeFloat32);
      }
      break;

    case PointDataAttributes::POINT_COLOR_UVS:
      if (this->HasPointAttributes[attribute])
      {
        return this->ColorCoordinates->GetNumberOfComponents() * sizeof(vtkTypeFloat32);
      }
      break;

    default:
      break;
  }

  return 0;
}

//------------------------------------------------------------------------------
unsigned long vtkWebGPUPolyDataMapper::GetCellAttributeElementSize(
  vtkWebGPUPolyDataMapper::CellDataAttributes attribute)
{
  switch (attribute)
  {
    case CellDataAttributes::CELL_COLORS:
      if (this->HasCellAttributes[attribute])
      {
        return vtkDataArray::SafeDownCast(this->Colors)->GetNumberOfComponents() *
          sizeof(vtkTypeFloat32);
      }

      break;

    case CellDataAttributes::CELL_NORMALS:
      if (this->HasCellAttributes[attribute])
      {
        return this->CurrentInput->GetCellData()->GetNormals()->GetNumberOfComponents() *
          sizeof(vtkTypeFloat32);
      }

      break;
    default:
      break;
  }

  return 0;
}

//------------------------------------------------------------------------------
unsigned long vtkWebGPUPolyDataMapper::GetExactPointBufferSize(
  vtkWebGPUPolyDataMapper::PointDataAttributes attribute)
{
  unsigned long result = 0;

  switch (attribute)
  {
    case POINT_POSITIONS:
      result = this->GetPointAttributeByteSize(POINT_POSITIONS);
      break;
    case POINT_COLORS:
      result = this->GetPointAttributeByteSize(POINT_COLORS);
      break;
    case POINT_NORMALS:
      result = this->GetPointAttributeByteSize(POINT_NORMALS);
      break;
    case POINT_TANGENTS:
      result = this->GetPointAttributeByteSize(POINT_TANGENTS);
      break;
    case POINT_UVS:
      result = this->GetPointAttributeByteSize(POINT_UVS);
      break;
    case POINT_COLOR_UVS:
      result = this->GetPointAttributeByteSize(POINT_COLOR_UVS);
      break;
    case POINT_NB_ATTRIBUTES:
    case POINT_UNDEFINED:
      break;
  }
  result = static_cast<unsigned long>(vtkWebGPUConfiguration::Align(result, 32));
  return result;
}

//------------------------------------------------------------------------------
unsigned long vtkWebGPUPolyDataMapper::GetExactCellBufferSize(
  vtkWebGPUPolyDataMapper::CellDataAttributes attribute)
{
  unsigned long result = 0;

  switch (attribute)
  {
    case CELL_COLORS:
      result = this->GetCellAttributeByteSize(CELL_COLORS);
      break;
    case CELL_NORMALS:
      result = this->GetCellAttributeByteSize(CELL_NORMALS);
      break;
    case CELL_NB_ATTRIBUTES:
    case CELL_UNDEFINED:
      break;
  }

  result = static_cast<unsigned long>(vtkWebGPUConfiguration::Align(result, 32));
  return result;
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper::DeducePointCellAttributeAvailability()
{
  this->ResetPointCellAttributeState();
  auto* mesh = this->CurrentInput;
  // For vertex coloring, this sets this->Colors as side effect.
  // For texture map coloring, this sets ColorCoordinates
  // and ColorTextureMap as a side effect.
  int cellFlag = 0;
  // when mesh==nullptr, this method resets `this->Colors` to nullptr
  this->MapScalars(mesh, 1.0, cellFlag);
  if (!mesh)
  {
    return;
  }

  vtkPointData* pointData = mesh->GetPointData();
  vtkCellData* cellData = mesh->GetCellData();

  this->HasPointAttributes[POINT_POSITIONS] = true;
  this->HasPointAttributes[POINT_NORMALS] = pointData->GetNormals() != nullptr;
  this->HasPointAttributes[POINT_TANGENTS] = pointData->GetTangents();
  this->HasPointAttributes[POINT_UVS] = pointData->GetTCoords();
  if (this->Colors != nullptr && this->Colors->GetNumberOfValues() > 0)
  {
    // we've point scalars mapped to colors.
    this->HasPointAttributes[POINT_COLORS] = true;
  }
  if (this->ColorCoordinates != nullptr && this->ColorCoordinates->GetNumberOfValues() > 0)
  {
    this->HasPointAttributes[POINT_COLOR_UVS] = true;
  }
  // check for cell normals
  this->HasCellAttributes[CELL_NORMALS] = cellData->GetNormals() != nullptr;
  // check for cell scalars
  if (this->ScalarVisibility)
  {
    // We must figure out how the scalars should be mapped to the polydata.
    if ((this->ScalarMode == VTK_SCALAR_MODE_USE_CELL_DATA ||
          this->ScalarMode == VTK_SCALAR_MODE_USE_CELL_FIELD_DATA ||
          this->ScalarMode == VTK_SCALAR_MODE_USE_FIELD_DATA ||
          !this->CurrentInput->GetPointData()->GetScalars()) &&
      this->ScalarMode != VTK_SCALAR_MODE_USE_POINT_FIELD_DATA && this->Colors &&
      this->Colors->GetNumberOfTuples() > 0)
    {
      this->HasCellAttributes[CELL_COLORS] = true;
      // reset point color state when cell scalars must be visible
      this->HasPointAttributes[POINT_COLORS] = false;
    }
  }
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper::ResetPointCellAttributeState()
{
  for (int i = 0; i < POINT_NB_ATTRIBUTES; ++i)
  {
    this->HasPointAttributes[i] = false;
  }
  for (int i = 0; i < CELL_NB_ATTRIBUTES; ++i)
  {
    this->HasCellAttributes[i] = false;
  }
}

//------------------------------------------------------------------------------
bool vtkWebGPUPolyDataMapper::ShouldReleaseGraphicsResourcesOnSync()
{
  return this->MeshAttributeBindGroup && this->LastInput != this->CurrentInput;
}

//------------------------------------------------------------------------------
bool vtkWebGPUPolyDataMapper::AllocateAttributeBuffers(vtkWebGPUConfiguration* wgpuConfiguration)
{
  bool success = true;
  for (int attributeIndex = 0; attributeIndex < PointDataAttributes::POINT_NB_ATTRIBUTES;
       attributeIndex++)
  {
    uint64_t currentBufferSize = 0;
    const uint64_t requiredBufferSize =
      this->GetExactPointBufferSize(static_cast<PointDataAttributes>(attributeIndex));
    if (this->PointBuffers[attributeIndex].Buffer)
    {
      currentBufferSize = this->PointBuffers[attributeIndex].Size;
    }
    if (currentBufferSize != requiredBufferSize)
    {
      if (this->PointBuffers[attributeIndex].Buffer)
      {
        wgpuBufferDestroy(this->PointBuffers[attributeIndex].Buffer);
        this->PointBuffers[attributeIndex].Size = 0;
      }
      WGPUBufferDescriptor descriptor = WGPU_BUFFER_DESCRIPTOR_INIT;
      descriptor.size = requiredBufferSize;
      const auto label = PointAttribLabels[attributeIndex] + std::string("@") +
        this->CurrentInput->GetObjectDescription();
      descriptor.label = vtkWebGPUMakeStringView(label);
      descriptor.mappedAtCreation = false;
      descriptor.usage = WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst;
      this->PointBuffers[attributeIndex].Buffer = wgpuConfiguration->CreateBuffer(descriptor);
      this->PointBuffers[attributeIndex].Size = requiredBufferSize;
      // invalidate timestamp
      this->PointAttributesBuildTimestamp[attributeIndex] = vtkTimeStamp();
      this->RebuildGraphicsPipelines = true;
      success &= (this->PointBuffers[attributeIndex].Buffer != nullptr);
    }
  }

  for (int attributeIndex = 0; attributeIndex < CellDataAttributes::CELL_NB_ATTRIBUTES;
       attributeIndex++)
  {
    uint64_t currentBufferSize = 0;
    const uint64_t requiredBufferSize =
      this->GetExactCellBufferSize(static_cast<CellDataAttributes>(attributeIndex));
    if (this->CellBuffers[attributeIndex].Buffer)
    {
      currentBufferSize = this->CellBuffers[attributeIndex].Size;
    }
    if (currentBufferSize != requiredBufferSize)
    {
      if (this->CellBuffers[attributeIndex].Buffer)
      {
        wgpuBufferDestroy(this->CellBuffers[attributeIndex].Buffer);
        this->CellBuffers[attributeIndex].Size = 0;
      }
      WGPUBufferDescriptor descriptor = WGPU_BUFFER_DESCRIPTOR_INIT;
      descriptor.size = requiredBufferSize;
      const auto label = CellAttribLabels[attributeIndex] + std::string("@") +
        this->CurrentInput->GetObjectDescription();
      descriptor.label = vtkWebGPUMakeStringView(label);
      descriptor.mappedAtCreation = false;
      descriptor.usage = WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst;
      this->CellBuffers[attributeIndex].Buffer = wgpuConfiguration->CreateBuffer(descriptor);
      this->CellBuffers[attributeIndex].Size = requiredBufferSize;
      // invalidate timestamp
      this->CellAttributesBuildTimestamp[attributeIndex] = vtkTimeStamp();
      this->RebuildGraphicsPipelines = true;
      success &= (this->CellBuffers[attributeIndex].Buffer != nullptr);
    }
  }
  return success;
}

//------------------------------------------------------------------------------
bool vtkWebGPUPolyDataMapper::AttributeBuffer::RecordUpload(
  vtkDataArray* array, vtkMTimeType buildTime)
{
  const std::size_t index = this->NumberOfUploads++;
  if (index == this->Uploads.size())
  {
    this->Uploads.emplace_back();
  }
  auto& upload = this->Uploads[index];
  const bool needsWrite = array->GetMTime() > buildTime || upload.Array.GetPointer() != array ||
    upload.Offset != this->Watermark;
  upload.Array = array;
  upload.Offset = this->Watermark;
  return needsWrite;
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper::UploadAttributeToGPUBuffer(vtkWebGPUConfiguration* wgpuConfiguration,
  vtkDataArray* dataArray, PointDataAttributes attributeType, float denominator /*= 1.0f*/)
{
  if (!dataArray)
  {
    return;
  }
  auto& attribBuffer = this->PointBuffers[attributeType];
  const auto& label = PointAttribLabels[attributeType];
  if (attribBuffer.RecordUpload(
        dataArray, this->PointAttributesBuildTimestamp[attributeType].GetMTime()))
  {
    using DispatchT = vtkArrayDispatch::DispatchByArray<vtkArrayDispatch::PointArrays>;
    const double* shift = this->CoordinateShift;
    if (attributeType == POINT_POSITIONS && dataArray->GetNumberOfComponents() == 3 &&
      (shift[0] != 0.0 || shift[1] != 0.0 || shift[2] != 0.0))
    {
      std::vector<vtkTypeFloat32> values;
      ::ShiftPoints worker{ shift, values };
      if (!DispatchT::Execute(dataArray, worker))
      {
        worker(dataArray);
      }
      const std::size_t sizeBytes = values.size() * sizeof(vtkTypeFloat32);
      wgpuConfiguration->WriteBuffer(
        attribBuffer.Buffer, attribBuffer.Watermark, values.data(), sizeBytes, label);
      attribBuffer.Watermark += sizeBytes;
    }
    else if (denominator != 1.0f)
    {
      ::WriteTypedArrayWithScale<vtkTypeFloat32> writer{ attribBuffer.Buffer, wgpuConfiguration,
        denominator, attribBuffer.Watermark };
      if (!DispatchT::Execute(dataArray, writer, label))
      {
        writer(dataArray, label);
      }
      attribBuffer.Watermark = writer.NewWatermark;
    }
    else
    {
      ::WriteTypedArray<vtkTypeFloat32> writer{ attribBuffer.Buffer, wgpuConfiguration,
        attribBuffer.Watermark };
      if (!DispatchT::Execute(dataArray, writer, label))
      {
        writer(dataArray, label);
      }
      attribBuffer.Watermark = writer.NewWatermark;
    }
    attribBuffer.Touched = true;
  }
  else
  {
    attribBuffer.Watermark += dataArray->GetDataSize() * sizeof(vtkTypeFloat32);
  }
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper::UploadAttributeToGPUBuffer(vtkWebGPUConfiguration* wgpuConfiguration,
  vtkDataArray* dataArray, CellDataAttributes attributeType, float denominator /*= 1.0f*/)
{
  if (!dataArray)
  {
    return;
  }
  auto& attribBuffer = this->CellBuffers[attributeType];
  const auto& label = CellAttribLabels[attributeType];
  if (attribBuffer.RecordUpload(
        dataArray, this->CellAttributesBuildTimestamp[attributeType].GetMTime()))
  {
    using DispatchT = vtkArrayDispatch::DispatchByArray<vtkArrayDispatch::PointArrays>;
    if (denominator != 1.0f)
    {
      ::WriteTypedArrayWithScale<vtkTypeFloat32> writer{ attribBuffer.Buffer, wgpuConfiguration,
        denominator, attribBuffer.Watermark };
      if (!DispatchT::Execute(dataArray, writer, label))
      {
        writer(dataArray, label);
      }
      attribBuffer.Watermark = writer.NewWatermark;
    }
    else
    {
      ::WriteTypedArray<vtkTypeFloat32> writer{ attribBuffer.Buffer, wgpuConfiguration,
        attribBuffer.Watermark };
      if (!DispatchT::Execute(dataArray, writer, label))
      {
        writer(dataArray, label);
      }
      attribBuffer.Watermark = writer.NewWatermark;
    }
    attribBuffer.Touched = true;
  }
  else
  {
    attribBuffer.Watermark += dataArray->GetDataSize() * sizeof(vtkTypeFloat32);
  }
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper::SetVBOShiftScaleMethod(int method)
{
  if (this->ShiftScaleMethod == method)
  {
    return;
  }
  this->ShiftScaleMethod = method;
  this->Modified();
}

//------------------------------------------------------------------------------
bool vtkWebGPUPolyDataMapper::GetCoordinateShiftBounds(double bounds[6])
{
  if (!this->CurrentInput || !this->CurrentInput->GetPoints() ||
    this->CurrentInput->GetNumberOfPoints() == 0)
  {
    return false;
  }
  this->CurrentInput->GetPoints()->GetBounds(bounds);
  return true;
}

//------------------------------------------------------------------------------
bool vtkWebGPUPolyDataMapper::UpdateCoordinateShift(vtkRenderer* renderer, vtkActor* actor)
{
  double shift[3] = { 0.0, 0.0, 0.0 };
  std::copy_n(this->CoordinateShift, 3, shift);
  // Compute passes that read or write the point coordinates expect them unshifted. The mapper does
  // not own these buffers, so one can be gone already.
  const auto usesPositions = [](const auto& buffer)
  { return buffer && buffer->GetPointBufferAttribute() == POINT_POSITIONS; };
  const bool positionsUsedOnGPU = std::any_of(this->SetupComputeRenderBuffers.begin(),
                                    this->SetupComputeRenderBuffers.end(), usesPositions) ||
    std::any_of(this->NotSetupComputeRenderBuffers.begin(),
      this->NotSetupComputeRenderBuffers.end(), usesPositions);
  // A vertex hook that places the points itself takes them in their own coordinates.
  const bool positionsPlacedByHook =
    this->NumberOfInstances > 1 || vtkMath::AreBoundsInitialized(this->DrawnBounds);
  // The camera methods depend on the actor and the renderer, but all of those that share this
  // mapper draw the same points, after the whole frame is synchronized. The first one chooses.
  auto* window =
    vtkWebGPURenderWindow::SafeDownCast(renderer ? renderer->GetRenderWindow() : nullptr);
  const bool shiftFollowsCamera =
    this->ShiftScaleMethod == ShiftScaleMethodType::NEAR_PLANE_SHIFT_SCALE ||
    this->ShiftScaleMethod == ShiftScaleMethodType::FOCAL_POINT_SHIFT_SCALE;
  const bool shiftChosenInFrame =
    shiftFollowsCamera && window && this->CameraShiftTime > window->FrameStartTime;
  double bounds[6];
  if (positionsUsedOnGPU || positionsPlacedByHook || !this->GetCoordinateShiftBounds(bounds))
  {
    shift[0] = shift[1] = shift[2] = 0.0;
  }
  else if (!(shiftFollowsCamera && this->PauseShiftScale) && !shiftChosenInFrame)
  {
    shift[0] = shift[1] = shift[2] = 0.0;
    double center[3];
    double diag2 = 0.0;
    double dist2 = 0.0;
    for (int i = 0; i < 3; ++i)
    {
      center[i] = 0.5 * (bounds[2 * i] + bounds[2 * i + 1]);
      const double delta = bounds[2 * i + 1] - bounds[2 * i];
      diag2 += delta * delta;
      dist2 += center[i] * center[i];
    }
    vtkCamera* camera = renderer ? renderer->GetActiveCamera() : nullptr;
    switch (this->ShiftScaleMethod)
    {
      case ShiftScaleMethodType::DISABLE_SHIFT_SCALE:
      case ShiftScaleMethodType::MANUAL_SHIFT_SCALE:
        break;
      case ShiftScaleMethodType::AUTO_SHIFT_SCALE:
        // Shift points that are far from the origin relative to their size, or a single point far
        // from the origin. Unlike vtkOpenGLVertexBufferObject, do not shift points for spanning a
        // very large or small size: that is for scaling, which this mapper does not do.
        if ((diag2 > 0 && dist2 / diag2 > 1.0e6) || (diag2 == 0 && dist2 > 1.0e6))
        {
          std::copy_n(center, 3, shift);
        }
        break;
      case ShiftScaleMethodType::NEAR_PLANE_SHIFT_SCALE:
      case ShiftScaleMethodType::FOCAL_POINT_SHIFT_SCALE:
        if (camera && actor)
        {
          // The camera snaps these points, so the shift changes only when the view moves far.
          const double* worldShift =
            this->ShiftScaleMethod == ShiftScaleMethodType::FOCAL_POINT_SHIFT_SCALE
            ? camera->GetFocalPointShift()
            : camera->GetNearPlaneShift();
          vtkNew<vtkMatrix4x4> worldToModel;
          actor->GetModelToWorldMatrix(worldToModel);
          worldToModel->Invert();
          double point[4] = { worldShift[0], worldShift[1], worldShift[2], 1.0 };
          worldToModel->MultiplyPoint(point, point);
          if (point[3] != 0.0)
          {
            for (int i = 0; i < 3; ++i)
            {
              shift[i] = point[i] / point[3];
            }
          }
          this->CameraShiftTime.Modified();
        }
        break;
      default:
        std::copy_n(center, 3, shift);
        break;
    }
  }
  const bool changed = !std::equal(shift, shift + 3, this->CoordinateShift);
  if (changed)
  {
    std::copy_n(shift, 3, this->CoordinateShift);
    // Write the point coordinates again, even those whose arrays did not change.
    this->PointBuffers[POINT_POSITIONS].Uploads.clear();
  }
  if (auto* wgpuActor = vtkWebGPUActor::SafeDownCast(actor))
  {
    wgpuActor->SetCoordinateShift(this->CoordinateShift);
  }
  return changed;
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper::BeginUpdateMeshGeometryBuffers()
{
  vtkLogScopeFunction(TRACE);
  for (int attributeIndex = 0; attributeIndex < PointDataAttributes::POINT_NB_ATTRIBUTES;
       attributeIndex++)
  {
    this->PointBuffers[attributeIndex].Watermark = 0;
    this->PointBuffers[attributeIndex].Touched = false;
    this->PointBuffers[attributeIndex].NumberOfUploads = 0;
  }
  for (int attributeIndex = 0; attributeIndex < CellDataAttributes::CELL_NB_ATTRIBUTES;
       attributeIndex++)
  {
    this->CellBuffers[attributeIndex].Watermark = 0;
    this->CellBuffers[attributeIndex].Touched = false;
    this->CellBuffers[attributeIndex].NumberOfUploads = 0;
  }
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper::UpdateMeshGeometryBuffers(vtkWebGPUConfiguration* wgpuConfiguration)
{
  vtkLogScopeFunction(TRACE);

  // For vertex coloring, this sets this->Colors as side effect.
  // For texture map coloring, this sets ColorCoordinates
  // and ColorTextureMap as a side effect.
  int cellFlag = 0;
  // when this->CurrentInput==nullptr, this method resets `this->Colors` to nullptr
  this->MapScalars(this->CurrentInput, 1.0, cellFlag);
  if (this->ColorTextureMap)
  {
    if (this->ColorTextureHostResource == nullptr)
    {
      this->ColorTextureHostResource = vtk::TakeSmartPointer(vtkWebGPUTexture::New());
      this->ColorTextureHostResource->RepeatOff();
    }
    this->ColorTextureHostResource->SetInputData(this->ColorTextureMap);
  }
  else
  {
    this->ColorTextureHostResource = nullptr;
  }
  vtkPointData* pointData = this->CurrentInput->GetPointData();
  vtkDataArray* pointPositions = this->CurrentInput->GetPoints()->GetData();
  vtkDataArray* pointColors =
    this->HasPointAttributes[POINT_COLORS] ? vtkDataArray::SafeDownCast(this->Colors) : nullptr;
  vtkDataArray* pointNormals = pointData->GetNormals();
  vtkDataArray* pointTangents = pointData->GetTangents();
  vtkDataArray* pointUvs = pointData->GetTCoords();
  vtkDataArray* colorUvs =
    this->HasPointAttributes[POINT_COLOR_UVS] ? this->ColorCoordinates : nullptr;

  for (int attributeIndex = 0; attributeIndex < PointDataAttributes::POINT_NB_ATTRIBUTES;
       attributeIndex++)
  {
    const auto attributeType = PointDataAttributes(attributeIndex);
    switch (PointDataAttributesOrder[attributeIndex])
    {
      case PointDataAttributes::POINT_POSITIONS:
        this->UploadAttributeToGPUBuffer(wgpuConfiguration, pointPositions, attributeType);
        break;
      case PointDataAttributes::POINT_COLORS:
        this->UploadAttributeToGPUBuffer(wgpuConfiguration, pointColors, attributeType,
          /*denominator=*/255.0f);
        break;
      case PointDataAttributes::POINT_NORMALS:
        this->UploadAttributeToGPUBuffer(wgpuConfiguration, pointNormals, attributeType);
        break;
      case PointDataAttributes::POINT_TANGENTS:
        this->UploadAttributeToGPUBuffer(wgpuConfiguration, pointTangents, attributeType);
        break;
      case PointDataAttributes::POINT_UVS:
        this->UploadAttributeToGPUBuffer(wgpuConfiguration, pointUvs, attributeType);
        break;
      case PointDataAttributes::POINT_COLOR_UVS:
        this->UploadAttributeToGPUBuffer(wgpuConfiguration, colorUvs, attributeType);
        break;

      default:
        break;
    }
  }

  vtkCellData* cellData = this->CurrentInput->GetCellData();
  vtkDataArray* cellColors = nullptr;
  vtkSmartPointer<vtkUnsignedCharArray> cellColorsFromFieldData;
  if (this->HasCellAttributes[CELL_COLORS])
  {
    // are we using a single color value replicated over all cells?
    if (this->FieldDataTupleId > -1 && this->ScalarMode == VTK_SCALAR_MODE_USE_FIELD_DATA)
    {
      const vtkIdType numCells = this->CurrentInput->GetNumberOfCells();
      const int numComponents = this->Colors->GetNumberOfComponents();
      cellColorsFromFieldData = vtk::TakeSmartPointer(vtkUnsignedCharArray::New());
      cellColorsFromFieldData->SetNumberOfComponents(numComponents);
      cellColorsFromFieldData->SetNumberOfTuples(numCells);
      for (int i = 0; i < numComponents; ++i)
      {
        cellColorsFromFieldData->FillComponent(
          i, this->Colors->GetComponent(this->FieldDataTupleId, i));
      }
      cellColors = cellColorsFromFieldData.Get();
    }
    else
    {
      cellColors = this->Colors;
    }
  }
  vtkDataArray* cellNormals =
    this->HasCellAttributes[CELL_NORMALS] ? cellData->GetNormals() : nullptr;

  for (int attributeIndex = 0; attributeIndex < CellDataAttributes::CELL_NB_ATTRIBUTES;
       attributeIndex++)
  {
    const auto attributeType = CellDataAttributes(attributeIndex);
    switch (CellDataAttributesOrder[attributeIndex])
    {
      case CellDataAttributes::CELL_COLORS:
        this->UploadAttributeToGPUBuffer(wgpuConfiguration, cellColors, attributeType,
          /*denominator=*/255.0f);
        break;
      case CellDataAttributes::CELL_NORMALS:
        this->UploadAttributeToGPUBuffer(wgpuConfiguration, cellNormals, attributeType);
        break;
      default:
        break;
    }
  }
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper::EndUpdateMeshGeometryBuffers()
{
  vtkLogScopeFunction(TRACE);
  for (int attributeIndex = 0; attributeIndex < PointDataAttributes::POINT_NB_ATTRIBUTES;
       attributeIndex++)
  {
    auto& buffer = this->PointBuffers[attributeIndex];
    // Forget meshes that are no longer written, such as removed blocks.
    buffer.Uploads.resize(buffer.NumberOfUploads);
    if (buffer.Touched)
    {
      this->PointAttributesBuildTimestamp[attributeIndex].Modified();
    }
  }
  for (int attributeIndex = 0; attributeIndex < CellDataAttributes::CELL_NB_ATTRIBUTES;
       attributeIndex++)
  {
    auto& buffer = this->CellBuffers[attributeIndex];
    buffer.Uploads.resize(buffer.NumberOfUploads);
    if (buffer.Touched)
    {
      this->CellAttributesBuildTimestamp[attributeIndex].Modified();
    }
  }
}

//------------------------------------------------------------------------------
bool vtkWebGPUPolyDataMapper::EnsureInput()
{
  this->CurrentInput = this->CachedInput;
  if (!this->CurrentInput)
  {
    this->InvokeEvent(vtkCommand::StartEvent, nullptr);
    if (!this->Static)
    {
      int port = 0;
      if (auto* producer = this->GetInputAlgorithm(0, 0, port))
      {
        producer->Update(port);
      }
    }
    this->InvokeEvent(vtkCommand::EndEvent, nullptr);
    this->CurrentInput = this->GetInput();
  }
  return this->CurrentInput != nullptr && this->CurrentInput->GetNumberOfPoints() > 0;
}

//------------------------------------------------------------------------------
bool vtkWebGPUPolyDataMapper::UpdateClippingPlanesBuffer(
  vtkWebGPUConfiguration* wgpuConfiguration, vtkActor* actor)
{
  const auto planeCount =
    static_cast<vtkTypeUInt32>(std::min(this->GetNumberOfClippingPlanes(), 6));
  // The plane count is buffer data. Only the first plane added or the last one
  // removed changes the mesh bind group layout of every actor using this mapper.
  bool bindingsChanged = false;
  if ((this->ClippingPlanesData.PlaneCount == 0) != (planeCount == 0))
  {
    this->RebuildGraphicsPipelines = true;
    this->CachedActorRendererProperties.clear();
    bindingsChanged = true;
  }
  if (planeCount == 0)
  {
    this->ReleaseClippingPlanes();
    return bindingsChanged;
  }
  if (this->GetNumberOfClippingPlanes() > 6)
  {
    // we only support up to 6 clipping planes.
    // this is a limitation of the shader code and the way we handle clipping planes.
    // if more than 6 clipping planes are needed, then we need to use a different approach.
    // for now, we just log a warning.
    vtkWarningMacro(<< "Too many clipping planes: " << this->GetNumberOfClippingPlanes()
                    << ", maximum is " << 6);
  }
  // Planes can be added, removed or replaced without being modified, and the
  // actor can move. Recompute the few equations on every sync and upload them
  // only when they change. Convert them to model coordinates in double: in float
  // world coordinates far from the origin, a vertex and a plane lose their
  // separation.
  ClippingPlanesState data;
  data.PlaneCount = planeCount;
  vtkNew<vtkMatrix4x4> modelToWorld;
  actor->GetModelToWorldMatrix(modelToWorld);
  for (vtkTypeUInt32 i = 0; i < planeCount; i++)
  {
    double planeEquation[4];
    this->GetClippingPlaneInDataCoords(modelToWorld, i, planeEquation);
    // The shader tests the shifted point coordinates.
    planeEquation[3] += vtkMath::Dot(planeEquation, this->CoordinateShift);
    std::copy_n(planeEquation, 4, data.PlaneEquations[i]);
  }
  // Drop the planes of destroyed actors; a new actor can reuse an address.
  // Recorded render bundles keep their own references to the buffers.
  if (this->ClippingActorDeleted)
  {
    this->ClippingActorDeleted = false;
    for (auto it = this->ClippingPlanesPerActor.begin(); it != this->ClippingPlanesPerActor.end();)
    {
      if (it->second.Actor)
      {
        ++it;
        continue;
      }
      vtkWebGPU::ReleaseAndNull(it->second.BindGroup, wgpuBindGroupRelease);
      vtkWebGPU::ReleaseAndNull(it->second.Buffer, wgpuBufferRelease);
      it = this->ClippingPlanesPerActor.erase(it);
    }
  }
  auto& clipping = this->ClippingPlanesPerActor[actor];
  if (!clipping.Actor)
  {
    clipping.Actor = actor;
    clipping.DeleteObserver = actor->AddObserver(
      vtkCommand::DeleteEvent, this, &vtkWebGPUPolyDataMapper::OnClippingActorDeleted);
  }
  if (clipping.Buffer == nullptr)
  {
    const auto label = this->GetObjectDescription() + "-ClippingPlanesBuffer";
    WGPUBufferDescriptor desc = WGPU_BUFFER_DESCRIPTOR_INIT;
    desc.label = vtkWebGPUMakeStringView(label);
    desc.mappedAtCreation = false;
    desc.size = vtkWebGPUConfiguration::Align(sizeof(ClippingPlanesState), 16);
    desc.usage = WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst;
    clipping.Buffer = wgpuConfiguration->CreateBuffer(desc);
    clipping.Uploaded = false;
    // The actor's draw commands must bind its new buffer.
    bindingsChanged = true;
  }
  this->ClippingPlanesData = data;
  this->ClippingPlanesBuffer = clipping.Buffer;
  if (clipping.Uploaded && std::memcmp(&clipping.Data, &data, sizeof(data)) == 0)
  {
    return bindingsChanged;
  }
  clipping.Data = data;
  clipping.Uploaded = true;
  this->ClippingPlanesBuildTimestamp.Modified();
  wgpuConfiguration->WriteBuffer(
    clipping.Buffer, 0, &clipping.Data, sizeof(clipping.Data), "ClippingPlanesBufferUpdate");
  return bindingsChanged;
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper::ReleaseClippingPlanesBindGroups()
{
  for (auto& entry : this->ClippingPlanesPerActor)
  {
    vtkWebGPU::ReleaseAndNull(entry.second.BindGroup, wgpuBindGroupRelease);
  }
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper::ReleaseClippingPlanes(bool destroyBuffers)
{
  this->ReleaseClippingPlanesBindGroups();
  for (auto& entry : this->ClippingPlanesPerActor)
  {
    if (entry.second.Actor)
    {
      entry.second.Actor->RemoveObserver(entry.second.DeleteObserver);
    }
    if (entry.second.Buffer)
    {
      if (destroyBuffers)
      {
        wgpuBufferDestroy(entry.second.Buffer);
      }
      vtkWebGPU::ReleaseAndNull(entry.second.Buffer, wgpuBufferRelease);
    }
  }
  this->ClippingPlanesPerActor.clear();
  this->ClippingPlanesData = {};
  this->ClippingPlanesBuffer = nullptr;
  this->ClippingPlanesBuildTimestamp = vtkTimeStamp();
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper::UpdateMeshTopologyBuffers(
  vtkWebGPUConfiguration* wgpuConfiguration, vtkProperty* displayProperty)
{
  auto* mesh = this->CurrentInput;
  std::array<vtkTypeUInt32*, vtkWebGPUCellToPrimitiveConverter::NUM_TOPOLOGY_SOURCE_TYPES>
    vertexCounts;
  std::array<WGPUBuffer*, vtkWebGPUCellToPrimitiveConverter::NUM_TOPOLOGY_SOURCE_TYPES>
    connectivityBuffers;
  std::array<WGPUBuffer*, vtkWebGPUCellToPrimitiveConverter::NUM_TOPOLOGY_SOURCE_TYPES>
    cellIdBuffers;
  std::array<WGPUBuffer*, vtkWebGPUCellToPrimitiveConverter::NUM_TOPOLOGY_SOURCE_TYPES>
    edgeArrayBuffers;
  std::array<WGPUBuffer*, vtkWebGPUCellToPrimitiveConverter::NUM_TOPOLOGY_SOURCE_TYPES>
    cellIdOffsetUniformBuffers;

  std::array<std::array<WGPUBuffer, 4>,
    vtkWebGPUCellToPrimitiveConverter::NUM_TOPOLOGY_SOURCE_TYPES>
    previousBuffers;
  for (int i = 0; i < vtkWebGPUCellToPrimitiveConverter::NUM_TOPOLOGY_SOURCE_TYPES; ++i)
  {
    auto& bgInfo = this->TopologyBindGroupInfos[i];
    previousBuffers[i] = { bgInfo.ConnectivityBuffer, bgInfo.CellIdBuffer, bgInfo.EdgeArrayBuffer,
      bgInfo.CellIdOffsetUniformBuffer };
    vertexCounts[i] = &(bgInfo.VertexCount);
    connectivityBuffers[i] = &(bgInfo.ConnectivityBuffer);
    cellIdBuffers[i] = &(bgInfo.CellIdBuffer);
    edgeArrayBuffers[i] = &(bgInfo.EdgeArrayBuffer);
    cellIdOffsetUniformBuffers[i] = &(bgInfo.CellIdOffsetUniformBuffer);
  }
  bool updateTopologyBindGroup = false;
  updateTopologyBindGroup |= this->CellConverter->DispatchMeshToPrimitiveComputePipeline(
    wgpuConfiguration, mesh, displayProperty->GetRepresentation(), vertexCounts,
    connectivityBuffers, cellIdBuffers, edgeArrayBuffers, cellIdOffsetUniformBuffers);
  // Handle vertex visibility.
  if ((displayProperty->GetVertexVisibility() || this->SelectingPoints) &&
    // avoids dispatching the cell-to-vertex pipeline again.
    displayProperty->GetRepresentation() != VTK_POINTS)
  {
    // dispatch compute pipeline that extracts cell vertices.
    updateTopologyBindGroup |= this->CellConverter->DispatchMeshToPrimitiveComputePipeline(
      wgpuConfiguration, mesh, VTK_POINTS, vertexCounts, connectivityBuffers, cellIdBuffers,
      edgeArrayBuffers, cellIdOffsetUniformBuffers);
  }
  // Rebuild topology bind group if required (when VertexCount > 0)
  for (int i = 0; i < vtkWebGPUCellToPrimitiveConverter::NUM_TOPOLOGY_SOURCE_TYPES; ++i)
  {
    const auto topologySourceType = vtkWebGPUCellToPrimitiveConverter::TopologySourceType(i);
    auto& bgInfo = this->TopologyBindGroupInfos[i];
    const std::array<WGPUBuffer, 4> currentBuffers = { bgInfo.ConnectivityBuffer,
      bgInfo.CellIdBuffer, bgInfo.EdgeArrayBuffer, bgInfo.CellIdOffsetUniformBuffer };
    for (std::size_t j = 0; j < currentBuffers.size(); ++j)
    {
      if (previousBuffers[i][j] != currentBuffers[j])
      {
        vtkWebGPU::ReleaseAndNull(previousBuffers[i][j], wgpuBufferRelease);
      }
    }
    // setup bind group
    if (updateTopologyBindGroup && bgInfo.VertexCount > 0)
    {
      const std::string& label = this->GetObjectDescription() + "-" +
        vtkWebGPUCellToPrimitiveConverter::GetTopologySourceTypeAsString(topologySourceType);
      vtkWebGPU::ReleaseAndNull(bgInfo.BindGroup, wgpuBindGroupRelease);
      bgInfo.BindGroup =
        this->CreateTopologyBindGroup(wgpuConfiguration->GetDevice(), label, topologySourceType);
      this->RebuildGraphicsPipelines = true;
    }
    if (bgInfo.VertexCount == 0)
    {
      if (bgInfo.ConnectivityBuffer)
      {
        wgpuBufferDestroy(bgInfo.ConnectivityBuffer);
        vtkWebGPU::ReleaseAndNull(bgInfo.ConnectivityBuffer, wgpuBufferRelease);
      }
      if (bgInfo.CellIdBuffer)
      {
        wgpuBufferDestroy(bgInfo.CellIdBuffer);
        vtkWebGPU::ReleaseAndNull(bgInfo.CellIdBuffer, wgpuBufferRelease);
      }
      if (bgInfo.EdgeArrayBuffer)
      {
        wgpuBufferDestroy(bgInfo.EdgeArrayBuffer);
        vtkWebGPU::ReleaseAndNull(bgInfo.EdgeArrayBuffer, wgpuBufferRelease);
      }
      if (bgInfo.CellIdOffsetUniformBuffer)
      {
        wgpuBufferDestroy(bgInfo.CellIdOffsetUniformBuffer);
        vtkWebGPU::ReleaseAndNull(bgInfo.CellIdOffsetUniformBuffer, wgpuBufferRelease);
      }
      if (bgInfo.BindGroup != nullptr)
      {
        vtkWebGPU::ReleaseAndNull(bgInfo.BindGroup, wgpuBindGroupRelease);
        this->RebuildGraphicsPipelines = true;
      }
    }
  }
}

//------------------------------------------------------------------------------
const char* vtkWebGPUPolyDataMapper::GetGraphicsPipelineTypeAsString(
  GraphicsPipelineType graphicsPipelineType)
{
  switch (graphicsPipelineType)
  {
    case GFX_PIPELINE_POINTS:
      return "GFX_PIPELINE_POINTS";
    case GFX_PIPELINE_POINTS_HOMOGENEOUS_CELL_SIZE:
      return "GFX_PIPELINE_POINTS_HOMOGENEOUS_CELL_SIZE";
    case GFX_PIPELINE_POINTS_SHAPED:
      return "GFX_PIPELINE_POINTS_SHAPED";
    case GFX_PIPELINE_POINTS_SHAPED_HOMOGENEOUS_CELL_SIZE:
      return "GFX_PIPELINE_POINTS_SHAPED_HOMOGENEOUS_CELL_SIZE";
    case GFX_PIPELINE_LINES:
      return "GFX_PIPELINE_LINES";
    case GFX_PIPELINE_LINES_HOMOGENEOUS_CELL_SIZE:
      return "GFX_PIPELINE_LINES_HOMOGENEOUS_CELL_SIZE";
    case GFX_PIPELINE_LINES_THICK:
      return "GFX_PIPELINE_LINES_THICK";
    case GFX_PIPELINE_LINES_THICK_HOMOGENEOUS_CELL_SIZE:
      return "GFX_PIPELINE_LINES_THICK_HOMOGENEOUS_CELL_SIZE";
    case GFX_PIPELINE_LINES_ROUND_CAP_ROUND_JOIN:
      return "GFX_PIPELINE_LINES_ROUND_CAP_ROUND_JOIN";
    case GFX_PIPELINE_LINES_ROUND_CAP_ROUND_JOIN_HOMOGENEOUS_CELL_SIZE:
      return "GFX_PIPELINE_LINES_ROUND_CAP_ROUND_JOIN_HOMOGENEOUS_CELL_SIZE";
    case GFX_PIPELINE_LINES_MITER_JOIN:
      return "GFX_PIPELINE_LINES_MITER_JOIN";
    case GFX_PIPELINE_LINES_MITER_JOIN_HOMOGENEOUS_CELL_SIZE:
      return "GFX_PIPELINE_LINES_MITER_JOIN_HOMOGENEOUS_CELL_SIZE";
    case GFX_PIPELINE_TRIANGLES:
      return "GFX_PIPELINE_TRIANGLES";
    case GFX_PIPELINE_TRIANGLES_HOMOGENEOUS_CELL_SIZE:
      return "GFX_PIPELINE_TRIANGLES_HOMOGENEOUS_CELL_SIZE";
    case GFX_PIPELINE_NB_TYPES:
      break;
  }
  return "";
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper::SetupGraphicsPipelines(
  const WGPUDevice& device, vtkRenderer* renderer, vtkActor* actor)
{
  vtkLogScopeFunction(TRACE);
  auto* wgpuActor = vtkWebGPUActor::SafeDownCast(actor);
  auto* wgpuRenderWindow = vtkWebGPURenderWindow::SafeDownCast(renderer->GetRenderWindow());
  auto* wgpuRenderer = vtkWebGPURenderer::SafeDownCast(renderer);
  auto* wgpuPipelineCache = wgpuRenderWindow->GetWGPUPipelineCache();
  const auto vertexBufferLayouts = this->GetVertexBufferLayouts();
  for (int i = 0; i < GFX_PIPELINE_NB_TYPES; ++i)
  {
    this->GraphicsPipelineKeys[i].clear();
    this->PointSelectionDepthKeys[i].clear();
    this->ShadowMapKeys[i].clear();
    this->ShadowTransmittanceKeys[i].clear();
  }
  this->IndexedTriangles = this->UsesIndexedTriangles(
    GFX_PIPELINE_TRIANGLES_HOMOGENEOUS_CELL_SIZE, wgpuRenderer, wgpuActor);

  vtkWebGPURenderPipelineDescriptorInternals descriptor;
  descriptor.vertex.buffers =
    reinterpret_cast<const WGPUVertexBufferLayout*>(vertexBufferLayouts.data());
  descriptor.vertex.bufferCount = vertexBufferLayouts.size();
  descriptor.vertex.entryPoint = WGPUStringView{ "vertexMain", WGPU_STRLEN };
  descriptor.cFragment.entryPoint = WGPUStringView{ "fragmentMain", WGPU_STRLEN };
  descriptor.EnableBlending(0);
  descriptor.cTargets[0].format = wgpuRenderer->GetColorTextureFormat();
  ///@{ TODO: Only for valid depth stencil formats
  auto depthState = descriptor.EnableDepthStencil(wgpuRenderWindow->GetDepthStencilFormat());
  const bool usesDeepFramebuffer =
    vtkWebGPUPolyDataMapper::UsesDeepFramebuffer(wgpuRenderer, wgpuActor);
  depthState->depthWriteEnabled =
    usesDeepFramebuffer ? WGPUOptionalBool_False : WGPUOptionalBool_True;
  // Use LessEqual (matching OpenGL's GL_LEQUAL) so that primitives drawn later
  // at the same depth overwrite earlier ones. The draw order within a single
  // polydata actor is Points → Lines → Triangles (ascending pipeline enum),
  // which with LessEqual gives: Triangles > Lines > Points at coincident depth,
  // matching the OpenGL renderer's convention.
  depthState->depthCompare = WGPUCompareFunction_LessEqual;
  ///@}
  // Prepare selection ids output.
  descriptor.cTargets[1].format = wgpuRenderWindow->GetPreferredSelectorIdsTextureFormat();
  descriptor.cFragment.targetCount++;
  descriptor.DisableBlending(1);
  if (usesDeepFramebuffer)
  {
    descriptor.cTargets[0].writeMask = WGPUColorWriteMask_None;
    descriptor.cTargets[1].writeMask = WGPUColorWriteMask_None;
  }

  // Update local parameters that decide whether a pipeline must be rebuilt.
  this->RebuildGraphicsPipelines = false;
  // Every actor that the shadow maps draw with pipelines of their own gets them while the renderer
  // draws shadows: whether it casts them depends on keys, its own or those of its assembly, that
  // do not rebuild its pipelines. Those that draw the depth of a translucent actor write it,
  // whether the frame does or not. A translucent actor also draws the light that it lets through.
  // The actor of a mapper subclass is drawn into the maps with the pipelines of its frame: these
  // ones leave shader replacements out, which its own shader code may need to compile.
  const bool buildShadowMapPipelines =
    wgpuRenderer->HasShadows() && vtkWebGPUShadowMaps::DrawsDepthOnly(actor);
  const bool buildTransmittancePipelines =
    buildShadowMapPipelines && ::NeedsShadowTransmittance(actor);

  if (actor->GetProperty()->GetBackfaceCulling())
  {
    descriptor.primitive.cullMode = WGPUCullMode_Back;
  }
  else if (actor->GetProperty()->GetFrontfaceCulling())
  {
    descriptor.primitive.cullMode = WGPUCullMode_Front;
  }

  this->SlangShadersEnabled = this->PrepareSlangShaders(wgpuActor, renderer);

  std::vector<WGPUBindGroupLayout> basicBGLayoutEntries;
  wgpuRenderer->PopulateBindgroupLayouts(basicBGLayoutEntries);
  wgpuActor->Internals->PopulateBindgroupLayouts(basicBGLayoutEntries);
  // The renderer and the actor own their layouts. The ones this mapper creates are held in
  // locals, because the vectors store only the raw handles.
  const vtkWebGPU::BindGroupLayout meshAttributeLayout =
    vtkWebGPU::BindGroupLayout::Acquire(this->CreateMeshAttributeBindGroupLayout(
      device, this->GetObjectDescription() + "MeshAttributeBindGroupLayout"));
  basicBGLayoutEntries.emplace_back(meshAttributeLayout.Get());

  auto* displayProperty = actor->GetProperty();
  const float pointSize =
    vtkWebGPUActorInternals::GetPointSize(displayProperty, this->SelectingPoints);
  const int representation = displayProperty->GetRepresentation();
  const bool showVertices = displayProperty->GetVertexVisibility();

  // Build exactly the pipelines that RecordDrawCommands will bind
  std::vector<GraphicsPipelineType> pipelinesToBuild;
  for (const auto& activePipeline : this->CollectActivePipelines(actor, representation))
  {
    pipelinesToBuild.push_back(activePipeline.Type);
  }

  // A point selection records the point pipelines whatever the representation
  // is, and the VTK_POINTS topology is already dispatched for it above, so the
  // pipelines have to be built here too or the draw sets a null pipeline.
  if ((showVertices || this->SelectingPoints) && (representation != VTK_POINTS))
  {
    bool hasHomogeneousData = false;
    bool hasNonHomogeneousData = false;
    for (const auto& bindGroupType : { vtkWebGPUCellToPrimitiveConverter::TOPOLOGY_SOURCE_VERTS,
           vtkWebGPUCellToPrimitiveConverter::TOPOLOGY_SOURCE_LINE_POINTS,
           vtkWebGPUCellToPrimitiveConverter::TOPOLOGY_SOURCE_POLYGON_POINTS })
    {
      const auto& bgInfo = this->TopologyBindGroupInfos[bindGroupType];
      if (bgInfo.VertexCount == 0)
        continue;
      if (bgInfo.CellIdBuffer == nullptr)
        hasHomogeneousData = true;
      else
        hasNonHomogeneousData = true;
    }

    if (hasHomogeneousData)
    {
      if (pointSize > 1 &&
        this->IsPipelineSupported(GFX_PIPELINE_POINTS_SHAPED_HOMOGENEOUS_CELL_SIZE))
        pipelinesToBuild.push_back(GFX_PIPELINE_POINTS_SHAPED_HOMOGENEOUS_CELL_SIZE);
      else
        pipelinesToBuild.push_back(GFX_PIPELINE_POINTS_HOMOGENEOUS_CELL_SIZE);
    }
    if (hasNonHomogeneousData)
    {
      if (pointSize > 1 && this->IsPipelineSupported(GFX_PIPELINE_POINTS_SHAPED))
        pipelinesToBuild.push_back(GFX_PIPELINE_POINTS_SHAPED);
      else
        pipelinesToBuild.push_back(GFX_PIPELINE_POINTS);
    }
  }

  pipelinesToBuild.erase(
    std::unique(pipelinesToBuild.begin(), pipelinesToBuild.end()), pipelinesToBuild.end());

  for (auto pipelineType : pipelinesToBuild)
  {
    int i = static_cast<int>(pipelineType);
    auto bgls = basicBGLayoutEntries;
    // add topology bind group layout.
    const bool homogeneousCellSize = IsPipelineForHomogeneousCellSize(pipelineType);
    const bool useEdgeArrray = pipelineType == GFX_PIPELINE_TRIANGLES ||
      pipelineType == GFX_PIPELINE_TRIANGLES_HOMOGENEOUS_CELL_SIZE;
    const vtkWebGPU::BindGroupLayout topologyLayout =
      vtkWebGPU::BindGroupLayout::Acquire(this->CreateTopologyBindGroupLayout(device,
        this->GetObjectDescription() + "TopologyBindGroupLayout", homogeneousCellSize,
        useEdgeArrray));
    bgls.emplace_back(topologyLayout.Get());

    // Held in a local: the descriptor stores only the raw handle, so the
    // reference has to outlive the CreateRenderPipeline call below.
    vtkWebGPU::PipelineLayout pipelineLayout =
      vtkWebGPU::PipelineLayout::Acquire(vtkWebGPUPipelineLayoutInternals::MakePipelineLayout(
        device, bgls, this->GetObjectDescription() + "-PipelineLayout"));
    descriptor.layout = pipelineLayout;

    const auto label =
      this->GetObjectDescription() + this->GetGraphicsPipelineTypeAsString(pipelineType);
    descriptor.label = vtkWebGPUMakeStringView(label);
    descriptor.primitive.topology =
      WGPUPrimitiveTopology(this->GetPrimitiveTopologyForPipeline(pipelineType));
    std::string vertexShaderSource = vtkPolyDataVSWGSL;
    std::string fragmentShaderSource = vtkPolyDataFSWGSL;
    this->ApplyShaderReplacements(
      pipelineType, wgpuRenderer, wgpuActor, vertexShaderSource, fragmentShaderSource);
    if (this->SlangShadersEnabled)
    {
      std::string slangShaders;
      if (this->BuildSlangShaders(wgpuRenderer, wgpuActor, pipelineType, slangShaders))
      {
        vertexShaderSource = slangShaders;
        fragmentShaderSource = std::move(slangShaders);
      }
    }
    // The actor's Slang parameters and textures add group 1 entries that the shader
    // source alone does not determine, so they go into the key.
    const std::string& actorLayout = wgpuActor->Internals->Slang.LayoutSignature;
    // generate a unique key for the pipeline descriptor and shader source pointer
    this->GraphicsPipelineKeys[i] = wgpuPipelineCache->GetPipelineKey(
      (&descriptor), vertexShaderSource.c_str(), fragmentShaderSource.c_str(), actorLayout);

    // create a pipeline if it does not already exist
    if (wgpuPipelineCache->GetRenderPipeline(this->GraphicsPipelineKeys[i]) == nullptr)
    {
      wgpuPipelineCache->CreateRenderPipelineAsync((&descriptor), wgpuRenderWindow,
        vertexShaderSource.c_str(), fragmentShaderSource.c_str(), actorLayout);
    }

    this->PointSelectionDepthKeys[i].clear();
    if (this->SelectingPoints)
    {
      std::string depthVertexShaderSource = vtkPolyDataVSWGSL;
      std::string depthFragmentShaderSource = vtkPolyDataFSWGSL;
      this->BuildingPointSelectionDepthPass = true;
      this->ApplyShaderReplacements(
        pipelineType, wgpuRenderer, wgpuActor, depthVertexShaderSource, depthFragmentShaderSource);
      if (this->SlangShadersEnabled)
      {
        std::string slangShaders;
        if (this->BuildSlangShaders(wgpuRenderer, wgpuActor, pipelineType, slangShaders))
        {
          depthVertexShaderSource = slangShaders;
          depthFragmentShaderSource = std::move(slangShaders);
        }
      }
      this->BuildingPointSelectionDepthPass = false;
      this->PointSelectionDepthKeys[i] = wgpuPipelineCache->GetPipelineKey((&descriptor),
        depthVertexShaderSource.c_str(), depthFragmentShaderSource.c_str(), actorLayout);
      if (wgpuPipelineCache->GetRenderPipeline(this->PointSelectionDepthKeys[i]) == nullptr)
      {
        wgpuPipelineCache->CreateRenderPipeline((&descriptor), wgpuRenderWindow,
          depthVertexShaderSource.c_str(), depthFragmentShaderSource.c_str(), actorLayout);
      }
    }

    if (buildShadowMapPipelines)
    {
      // The shadow maps take the depth of the actor, seen from each light, in a render pass
      // without color attachments.
      std::string shadowVertexShaderSource = vtkPolyDataVSWGSL;
      std::string shadowFragmentShaderSource = vtkPolyDataFSWGSL;
      this->BuildingShadowMapShaders = ShadowMapShaders::Depth;
      this->ApplyShaderReplacements(pipelineType, wgpuRenderer, wgpuActor, shadowVertexShaderSource,
        shadowFragmentShaderSource);
      // A fragment that is neither discarded nor moved needs no fragment shader. The texture of
      // the actor discards the fragments where it is transparent.
      bool fragmentStage = this->GetNumberOfClippingPlanes() > 0 ||
        this->UsesFragmentDepth(pipelineType, wgpuRenderer, wgpuActor) ||
        this->SamplesActorTexture(wgpuActor);
      if (this->SlangShadersEnabled)
      {
        // A Slang program runs whole: its hooks can discard fragments, or move them.
        std::string slangShaders;
        if (this->BuildSlangShaders(wgpuRenderer, wgpuActor, pipelineType, slangShaders))
        {
          shadowVertexShaderSource = slangShaders;
          shadowFragmentShaderSource = std::move(slangShaders);
          fragmentStage = true;
        }
      }
      this->BuildingShadowMapShaders = ShadowMapShaders::None;
      const auto targetCount = descriptor.cFragment.targetCount;
      const auto depthWrite = depthState->depthWriteEnabled;
      descriptor.cFragment.targetCount = 0;
      descriptor.fragment = fragmentStage ? &descriptor.cFragment : nullptr;
      depthState->depthWriteEnabled = WGPUOptionalBool_True;
      this->ShadowMapKeys[i] = wgpuPipelineCache->GetPipelineKey((&descriptor),
        shadowVertexShaderSource.c_str(), shadowFragmentShaderSource.c_str(), actorLayout);
      if (wgpuPipelineCache->GetRenderPipeline(this->ShadowMapKeys[i]) == nullptr)
      {
        wgpuPipelineCache->CreateRenderPipelineAsync((&descriptor), wgpuRenderWindow,
          shadowVertexShaderSource.c_str(), shadowFragmentShaderSource.c_str(), actorLayout);
      }
      descriptor.fragment = &descriptor.cFragment;

      if (buildTransmittancePipelines)
      {
        // The light that the actor lets through, which multiplies the light that the actors drawn
        // before let through, in front of the depth of the opaque occluders.
        std::string transmittanceVertexShaderSource = vtkPolyDataVSWGSL;
        std::string transmittanceFragmentShaderSource = vtkPolyDataFSWGSL;
        this->BuildingShadowMapShaders = ShadowMapShaders::Transmittance;
        this->ApplyShaderReplacements(pipelineType, wgpuRenderer, wgpuActor,
          transmittanceVertexShaderSource, transmittanceFragmentShaderSource);
        if (this->SlangShadersEnabled)
        {
          std::string slangShaders;
          if (this->BuildSlangShaders(wgpuRenderer, wgpuActor, pipelineType, slangShaders))
          {
            transmittanceVertexShaderSource = slangShaders;
            transmittanceFragmentShaderSource = std::move(slangShaders);
          }
        }
        this->BuildingShadowMapShaders = ShadowMapShaders::None;
        const WGPUColorTargetState target = descriptor.cTargets[0];
        const WGPUBlendState blend = descriptor.cBlends[0];
        descriptor.cFragment.targetCount = 1;
        descriptor.cTargets[0].format = vtkWebGPUShadowMaps::TransmittanceFormat;
        descriptor.cTargets[0].writeMask = WGPUColorWriteMask_All;
        WGPUBlendState* multiply = descriptor.EnableBlending(0);
        multiply->color.operation = WGPUBlendOperation_Add;
        multiply->color.srcFactor = WGPUBlendFactor_Zero;
        multiply->color.dstFactor = WGPUBlendFactor_Src;
        multiply->alpha = multiply->color;
        depthState->depthWriteEnabled = WGPUOptionalBool_False;
        this->ShadowTransmittanceKeys[i] =
          wgpuPipelineCache->GetPipelineKey((&descriptor), transmittanceVertexShaderSource.c_str(),
            transmittanceFragmentShaderSource.c_str(), actorLayout);
        if (wgpuPipelineCache->GetRenderPipeline(this->ShadowTransmittanceKeys[i]) == nullptr)
        {
          wgpuPipelineCache->CreateRenderPipelineAsync((&descriptor), wgpuRenderWindow,
            transmittanceVertexShaderSource.c_str(), transmittanceFragmentShaderSource.c_str(),
            actorLayout);
        }
        descriptor.cTargets[0] = target;
        descriptor.cBlends[0] = blend;
      }
      descriptor.cFragment.targetCount = targetCount;
      depthState->depthWriteEnabled = depthWrite;
    }
  }
  // Rendering state is frozen after this point, so the pipelines have to be in the cache
  // before returning. Submitting them all first lets them be compiled concurrently.
  wgpuPipelineCache->WaitForPendingRenderPipelines();
}

//------------------------------------------------------------------------------
const char* vtkWebGPUPolyDataMapper::GetSlangShaderSource()
{
  return vtkWebGPUSlangInternals::GetSource();
}

//------------------------------------------------------------------------------
const char* vtkWebGPUPolyDataMapper::GetSlangProgramSource()
{
  return vtkWebGPUSlangInternals::GetSource();
}

namespace
{
//------------------------------------------------------------------------------
vtkWebGPUSlangInternals::Program SlangProgram(const char* source)
{
  vtkWebGPUSlangInternals::Program program = vtkWebGPUSlangInternals::GetSurfaceProgram();
  program.Source = source;
  return program;
}
}

//------------------------------------------------------------------------------
std::vector<std::pair<std::string, std::string>> vtkWebGPUPolyDataMapper::GetSlangDefines(
  vtkWebGPUActor* wgpuActor, GraphicsPipelineType pipelineType)
{
  vtkSlangShaderManager::StringPairs defines;
  std::uint32_t binding = 0;
  const char* pointDefines[POINT_NB_ATTRIBUTES] = { nullptr, "VTK_POINT_COLORS_BINDING",
    "VTK_POINT_NORMALS_BINDING", "VTK_POINT_TANGENTS_BINDING", "VTK_POINT_UVS_BINDING",
    "VTK_POINT_COLOR_UVS_BINDING" };
  for (int i = 0; i < POINT_NB_ATTRIBUTES; ++i)
  {
    if (this->HasPointAttributes[i])
    {
      const std::uint32_t index = binding++;
      if (pointDefines[i])
      {
        defines.emplace_back(pointDefines[i], std::to_string(index));
      }
    }
  }
  if (this->HasPointAttributes[POINT_COLOR_UVS] && this->ColorTextureHostResource &&
    this->ColorTextureHostResource->GetDeviceResource())
  {
    defines.emplace_back("VTK_POINT_COLOR_SAMPLER_BINDING", std::to_string(binding++));
    defines.emplace_back("VTK_POINT_COLOR_TEXTURE_BINDING", std::to_string(binding++));
  }
  const char* cellDefines[CELL_NB_ATTRIBUTES] = { "VTK_CELL_COLORS_BINDING",
    "VTK_CELL_NORMALS_BINDING" };
  for (int i = 0; i < CELL_NB_ATTRIBUTES; ++i)
  {
    if (this->HasCellAttributes[i])
    {
      defines.emplace_back(cellDefines[i], std::to_string(binding++));
    }
  }
  if (this->GetNumberOfClippingPlanes() > 0)
  {
    defines.emplace_back("VTK_CLIPPING_PLANES_BINDING", std::to_string(binding++));
  }

  if (this->HasPointAttributes[POINT_COLORS] || this->HasCellAttributes[CELL_COLORS])
  {
    defines.emplace_back("VTK_HAS_VERTEX_COLORS", "1");
  }
  auto* texture = vtkWebGPUActorInternals::GetActorTexture(wgpuActor);
  if (texture && texture->GetDeviceResource())
  {
    defines.emplace_back(
      this->HasPointAttributes[POINT_UVS] ? "VTK_ACTOR_TEXTURE" : "VTK_ACTOR_TEXTURE_UNUSED", "1");
  }
  const char* pipeline = nullptr;
  switch (pipelineType)
  {
    case GFX_PIPELINE_POINTS:
    case GFX_PIPELINE_POINTS_HOMOGENEOUS_CELL_SIZE:
      pipeline = "VTK_PIPELINE_POINTS";
      break;
    case GFX_PIPELINE_POINTS_SHAPED:
    case GFX_PIPELINE_POINTS_SHAPED_HOMOGENEOUS_CELL_SIZE:
      pipeline = "VTK_PIPELINE_POINTS_SHAPED";
      break;
    case GFX_PIPELINE_LINES:
    case GFX_PIPELINE_LINES_HOMOGENEOUS_CELL_SIZE:
      pipeline = "VTK_PIPELINE_LINES";
      break;
    case GFX_PIPELINE_LINES_THICK:
    case GFX_PIPELINE_LINES_THICK_HOMOGENEOUS_CELL_SIZE:
      pipeline = "VTK_PIPELINE_LINES_THICK";
      break;
    case GFX_PIPELINE_LINES_ROUND_CAP_ROUND_JOIN:
    case GFX_PIPELINE_LINES_ROUND_CAP_ROUND_JOIN_HOMOGENEOUS_CELL_SIZE:
      pipeline = "VTK_PIPELINE_LINES_ROUND";
      break;
    case GFX_PIPELINE_LINES_MITER_JOIN:
    case GFX_PIPELINE_LINES_MITER_JOIN_HOMOGENEOUS_CELL_SIZE:
      pipeline = "VTK_PIPELINE_LINES_MITER";
      break;
    default:
      break;
  }
  if (pipeline)
  {
    defines.emplace_back(pipeline, "1");
  }
  const std::string lighting =
    this->GetPrimitiveLightingCondition(pipelineType, wgpuActor->GetProperty());
  if (lighting == "false")
  {
    defines.emplace_back("VTK_UNLIT", "1");
  }
  else if (lighting != "true")
  {
    defines.emplace_back("VTK_PRIMITIVE_LIGHTING", lighting);
  }
  if (IsPipelineForHomogeneousCellSize(pipelineType))
  {
    defines.emplace_back("VTK_HOMOGENEOUS_CELL_SIZE", "1");
  }
  return defines;
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper::PrepareSlang(vtkRenderer* renderer, vtkActor* actor)
{
  if (this->GetNumberOfInputConnections(0) > 0 && !this->Static)
  {
    this->GetInputAlgorithm()->Update();
  }
  this->CurrentRenderer = renderer;
  this->CurrentActor = actor;
  this->InvokeEvent(vtkCommand::UpdateShaderEvent);
  this->CurrentRenderer = nullptr;
  this->CurrentActor = nullptr;
}

//------------------------------------------------------------------------------
bool vtkWebGPUPolyDataMapper::PrepareSlangShaders(vtkWebGPUActor* wgpuActor, vtkRenderer* renderer)
{
  auto* wgpuRenderWindow = vtkWebGPURenderWindow::SafeDownCast(renderer->GetRenderWindow());
  auto* wgpuConfiguration = wgpuRenderWindow->GetWGPUConfiguration();
  vtkShaderProperty* shaderProperty = vtkWebGPUSlangInternals::GetSlangProperty(wgpuActor);
  const std::string unsupported =
    vtkWebGPUSlangInternals::GetUnsupportedCustomizations(shaderProperty);
  if (unsupported != this->SlangUnsupportedCustomizations)
  {
    if (!unsupported.empty())
    {
      vtkWarningMacro(<< "Shader code is not supported on WebGPU; customize the Slang shaders "
                         "with typed hooks instead (IShaderHooks, see "
                         "vtkWebGPUShaderProperty). Ignoring"
                      << unsupported);
    }
    this->SlangUnsupportedCustomizations = unsupported;
  }
  vtkWebGPUSlangInternals::Parameters parameters;
  bool enabled = false;
  std::string error, customizationError;
  if (vtkWebGPUSlangInternals::IsRequested(shaderProperty) &&
    wgpuActor->GetProperty()->GetInterpolation() == VTK_PBR)
  {
    error = "PBR interpolation is not supported";
    auto* wgpuProperty = vtkWebGPUShaderProperty::SafeDownCast(shaderProperty);
    if (error != this->SlangCompileError && wgpuProperty && wgpuProperty->HasSlang())
    {
      vtkWarningMacro(<< "Slang shading: " << error << "; using the WGSL shaders.");
    }
  }
  else if (vtkWebGPUSlangInternals::IsRequested(shaderProperty))
  {
    const auto program = SlangProgram(this->GetSlangProgramSource());
    vtkWebGPUSlangInternals::ReportIgnoredSpecializations(
      this, program, shaderProperty, this->SlangIgnoredSpecializations);
    std::string wgsl;
    enabled = vtkWebGPUSlangInternals::Compile(program, shaderProperty,
      this->GetSlangDefines(wgpuActor, GFX_PIPELINE_TRIANGLES), wgsl, parameters, error,
      std::string(), &customizationError);
    if (!enabled)
    {
      if (error != this->SlangCompileError)
      {
        vtkErrorMacro(<< "Slang shading: " << error << "; using the WGSL shaders.");
      }
      parameters = {};
    }
    else if (!customizationError.empty() && customizationError != this->SlangCompileError)
    {
      vtkErrorMacro(<< "Slang shading: " << customizationError
                    << "; using the program's default types.");
    }
  }
  this->SlangCompileError = enabled ? customizationError : error;
  if (parameters != wgpuActor->Internals->Slang.Plan)
  {
    wgpuActor->Internals->Slang.Plan = parameters;
    wgpuActor->SlangParametersChanged(renderer, wgpuConfiguration);
  }
  return enabled;
}

//------------------------------------------------------------------------------
bool vtkWebGPUPolyDataMapper::BuildSlangShaders(vtkWebGPURenderer* wgpuRenderer,
  vtkWebGPUActor* wgpuActor, GraphicsPipelineType pipelineType, std::string& wgsl)
{
  auto defines = this->GetSlangDefines(wgpuActor, pipelineType);
  if (this->BuildsDeepFramebufferShaders(wgpuRenderer, wgpuActor))
  {
    defines.emplace_back("VTK_DEEP_FRAMEBUFFER", "1");
  }
  if (this->BuildingShadowMapShaders == ShadowMapShaders::Depth)
  {
    defines.emplace_back("VTK_SHADOW_DEPTH", "1");
  }
  if (this->BuildingShadowMapShaders == ShadowMapShaders::Transmittance)
  {
    defines.emplace_back("VTK_SHADOW_TRANSMITTANCE", "1");
  }
  if (vtkWebGPUPolyDataMapper::IsSelectingPoints(wgpuRenderer))
  {
    defines.emplace_back("VTK_SELECT_POINTS", "1");
  }
  if (this->BuildingPointSelectionDepthPass)
  {
    defines.emplace_back("VTK_POINT_SELECTION_DEPTH_PASS", "1");
  }
  // Only the pipelines that light their primitives look the shadow maps up. The others, such as
  // thin lines without normals, keep the Slang program whatever the SlangKit library. Without the
  // shadow() hook, the lit pipelines use the WGSL shaders, and so do the pipelines that draw them
  // into the shadow maps: the hooks of a Slang program can clip or move what it draws, which the
  // maps must follow. Those pipelines do not look the maps up, as their fragments are not lit.
  if (::ReceivesShadows(wgpuRenderer->HasShadows(), wgpuActor) &&
    this->LightsPrimitives(pipelineType, wgpuActor->GetProperty()))
  {
    if (!vtkWebGPUSlangInternals::HasShadowHook())
    {
      if (!this->WarnedAboutShadowHook)
      {
        vtkWarningMacro(<< "Slang shading: this SlangKit library has no shadow() hook, which the "
                           "shadows of the renderer need; using the WGSL shaders for the lit "
                           "primitives.");
        this->WarnedAboutShadowHook = true;
      }
      return false;
    }
    if (this->BuildingShadowMapShaders == ShadowMapShaders::None)
    {
      defines.emplace_back("VTK_SHADOWS", "1");
    }
  }
  auto* wgpuRenderWindow = vtkWebGPURenderWindow::SafeDownCast(wgpuRenderer->GetRenderWindow());
  const bool depth16 =
    wgpuRenderWindow && wgpuRenderWindow->GetDepthStencilFormat() == WGPUTextureFormat_Depth16Unorm;
  defines.emplace_back("VTK_DEPTH_BITS", depth16 ? "16" : "24");
  std::string compiled, error, customizationError;
  vtkWebGPUSlangInternals::Parameters parameters;
  if (!vtkWebGPUSlangInternals::Compile(SlangProgram(this->GetSlangProgramSource()),
        vtkWebGPUSlangInternals::GetSlangProperty(wgpuActor), defines, compiled, parameters, error,
        this->GetObjectDescription() + "-" + this->GetGraphicsPipelineTypeAsString(pipelineType),
        &customizationError))
  {
    vtkErrorMacro(<< "Slang shading: " << error << "; using the WGSL shaders.");
    return false;
  }
  if (!customizationError.empty() && customizationError != this->SlangCompileError)
  {
    vtkErrorMacro(<< "Slang shading for " << this->GetGraphicsPipelineTypeAsString(pipelineType)
                  << ": " << customizationError << "; using the program's default types.");
  }
  if (parameters != wgpuActor->Internals->Slang.Plan)
  {
    vtkErrorMacro(<< "Slang shaders declare different parameters for "
                  << this->GetGraphicsPipelineTypeAsString(pipelineType)
                  << "; using the WGSL shaders.");
    return false;
  }
  for (const auto& resource : parameters.Resources)
  {
    if (!wgpuActor->Internals->Slang.HasTexture(resource))
    {
      return false;
    }
  }
  wgsl = std::move(compiled);
  if (wgpuRenderer->HasImageBasedLighting())
  {
    // The scene bind group layout gains the image based lighting entries; key the pipeline on it.
    wgsl += "\n// SceneBindGroupLayout with image based lighting\n";
  }
  if (wgpuRenderer->HasShadows())
  {
    // The scene bind group layout gains the shadow entries, whether this prop receives shadows.
    wgsl += "\n// SceneBindGroupLayout with shadows\n";
  }
  return true;
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper::ApplyShaderReplacements(GraphicsPipelineType pipelineType,
  vtkWebGPURenderer* wgpuRenderer, vtkWebGPUActor* wgpuActor, std::string& vss, std::string& fss)
{
  std::fill(this->NumberOfBindings.begin(), this->NumberOfBindings.end(), 0);

  this->ReplaceShaderConstantsDef(pipelineType, wgpuRenderer, wgpuActor, vss, fss);
  this->ReplaceShaderActorDef(pipelineType, wgpuRenderer, wgpuActor, vss, fss);
  this->ReplaceShaderCustomDef(pipelineType, wgpuRenderer, wgpuActor, vss, fss);
  this->ReplaceShaderClippingPlanesDef(pipelineType, wgpuRenderer, wgpuActor, vss, fss);

  this->ReplaceShaderRendererBindings(pipelineType, wgpuRenderer, wgpuActor, vss, fss);
  this->ReplaceShaderActorBindings(pipelineType, wgpuRenderer, wgpuActor, vss, fss);
  this->ReplaceShaderMeshAttributeBindings(pipelineType, wgpuRenderer, wgpuActor, vss, fss);
  this->ReplaceShaderClippingPlanesBindings(pipelineType, wgpuRenderer, wgpuActor, vss, fss);
  this->ReplaceShaderBoundaryBindings(pipelineType, vss, fss);
  this->ReplaceShaderTopologyBindings(pipelineType, wgpuRenderer, wgpuActor, vss, fss);
  this->ReplaceShaderCustomBindings(pipelineType, wgpuRenderer, wgpuActor, vss, fss);

  this->ReplaceShaderVertexOutputDef(pipelineType, wgpuRenderer, wgpuActor, vss, fss);

  this->ReplaceVertexShaderInputDef(pipelineType, wgpuRenderer, wgpuActor, vss);
  this->ReplaceVertexShaderMainStart(pipelineType, wgpuRenderer, wgpuActor, vss);
  this->ReplaceVertexShaderCamera(pipelineType, wgpuRenderer, wgpuActor, vss);
  this->ReplaceVertexShaderNormalTransform(pipelineType, wgpuRenderer, wgpuActor, vss);
  this->ReplaceVertexShaderVertexId(pipelineType, wgpuRenderer, wgpuActor, vss);
  this->ReplaceVertexShaderPrimitiveId(pipelineType, wgpuRenderer, wgpuActor, vss);
  this->ReplaceVertexShaderCellId(pipelineType, wgpuRenderer, wgpuActor, vss);
  this->ReplaceVertexShaderPosition(pipelineType, wgpuRenderer, wgpuActor, vss);
  this->ReplaceVertexShaderClippingPlanes(pipelineType, wgpuRenderer, wgpuActor, vss);
  this->ReplaceVertexShaderPositionVC(pipelineType, wgpuRenderer, wgpuActor, vss);
  this->ReplaceVertexShaderPicking(pipelineType, wgpuRenderer, wgpuActor, vss);
  this->ReplaceVertexShaderColors(pipelineType, wgpuRenderer, wgpuActor, vss);
  this->ReplaceVertexShaderUVs(pipelineType, wgpuRenderer, wgpuActor, vss);
  this->ReplaceVertexShaderEdges(pipelineType, wgpuRenderer, wgpuActor, vss);
  this->ReplaceVertexShaderNormals(pipelineType, wgpuRenderer, wgpuActor, vss);
  this->ReplaceVertexShaderTangents(pipelineType, wgpuRenderer, wgpuActor, vss);
  this->ReplaceVertexShaderMainEnd(pipelineType, wgpuRenderer, wgpuActor, vss);

  this->ReplaceFragmentShaderOutputDef(pipelineType, wgpuRenderer, wgpuActor, fss);
  this->ReplaceFragmentShaderMainStart(pipelineType, wgpuRenderer, wgpuActor, fss);
  this->ReplaceFragmentShaderClippingPlanes(pipelineType, wgpuRenderer, wgpuActor, fss);
  if (this->BuildingShadowMapShaders != ShadowMapShaders::None)
  {
    // A shadow map has no color attachments: the fragments keep what discards them or moves them,
    // and leave their color and their ids zero. Shaped points discard the fragments outside their
    // shape while they compute their normals, and move those of spheres.
    if (pipelineType == GFX_PIPELINE_POINTS_SHAPED ||
      pipelineType == GFX_PIPELINE_POINTS_SHAPED_HOMOGENEOUS_CELL_SIZE)
    {
      this->ReplaceFragmentShaderNormals(pipelineType, wgpuRenderer, wgpuActor, fss);
    }
    if (this->BuildingShadowMapShaders == ShadowMapShaders::Depth &&
      this->SamplesActorTexture(wgpuActor))
    {
      // OpenGL discards the fragments of opacity 0: a texture that vtkTexture::IsTranslucent()
      // finds opaque, without interpolation, cuts holes in the actor where it is transparent, and
      // in its shadow. The colors of the fragment sample the texture.
      this->ReplaceFragmentShaderColors(pipelineType, wgpuRenderer, wgpuActor, fss);
      vtkWebGPURenderPipelineCache::Substitute(fss, "//VTK::Lights::Impl",
        R"(if (actor_tex_color.a <= 0.0)
  {
    discard;
  })",
        /*all=*/true);
    }
    if (this->BuildingShadowMapShaders == ShadowMapShaders::Transmittance)
    {
      // A translucent fragment lets 1 - opacity of the light through, tinted by its color in
      // proportion to its opacity. The opacity is that of the frame, and so is the base color
      // texture of a physically based actor, which tints the color and, when lit, gives the
      // opacity.
      this->ReplaceFragmentShaderColors(pipelineType, wgpuRenderer, wgpuActor, fss);
      std::string transmittance = "var transmittance_color = diffuse_color;\n";
      if (wgpuActor->GetProperty()->GetInterpolation() == VTK_PBR &&
        this->HasPointAttributes[POINT_UVS] &&
        vtkWebGPUActorInternals::GetPBRTextures(wgpuActor)[vtkWebGPUActorInternals::PBR_ALBEDO] !=
          nullptr)
      {
        transmittance +=
          R"(  let pbr_albedo_sample = textureSample(pbr_albedo_texture, pbr_albedo_sampler, vertex.uv);
  transmittance_color = transmittance_color * pbr_albedo_sample.rgb;
  if (isLightingEnabled(actor.render_options.flags_2))
  {
    opacity = pbr_albedo_sample.a;
  }
)";
      }
      transmittance +=
        R"(  let transmittance_alpha = clamp(color_options.opacity * opacity, 0.0, 1.0);
  output.color = vec4<f32>((1.0 - transmittance_alpha) *
    mix(vec3<f32>(1.0), transmittance_color, transmittance_alpha), 1.0);)";
      vtkWebGPURenderPipelineCache::Substitute(
        fss, "//VTK::Lights::Impl", transmittance, /*all=*/true);
    }
  }
  else
  {
    this->ReplaceFragmentShaderColors(pipelineType, wgpuRenderer, wgpuActor, fss);
    this->ReplaceFragmentShaderNormals(pipelineType, wgpuRenderer, wgpuActor, fss);
    this->ReplaceFragmentShaderEdges(pipelineType, wgpuRenderer, wgpuActor, fss);
    this->ReplaceFragmentShaderLights(pipelineType, wgpuRenderer, wgpuActor, fss);
    this->ReplaceFragmentShaderPicking(pipelineType, wgpuRenderer, wgpuActor, fss);
  }
  this->ReplaceFragmentShaderCoincidentOffset(pipelineType, wgpuRenderer, wgpuActor, fss);
  this->ReplaceFragmentShaderMainEnd(pipelineType, wgpuRenderer, wgpuActor, fss);
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper::ReplaceShaderConstantsDef(GraphicsPipelineType pipelineType,
  vtkWebGPURenderer* vtkNotUsed(wgpuRenderer), vtkWebGPUActor* vtkNotUsed(wgpuActor),
  std::string& vss, std::string& vtkNotUsed(fss))
{
  std::string code;
  switch (pipelineType)
  {
    case GFX_PIPELINE_POINTS:
    case GFX_PIPELINE_POINTS_HOMOGENEOUS_CELL_SIZE:
      break;
    case GFX_PIPELINE_POINTS_SHAPED:
    case GFX_PIPELINE_POINTS_SHAPED_HOMOGENEOUS_CELL_SIZE:
    {
      code = R"(
/**
* (-1, 1) |-------------------------------|(1, 1)
*         |-                              |
*         |    -                          |
*         |        -                      |
* (-1, 0) |              -                |
*         |                   -           |
*         |                        -      |
*         |                              -|
* (-1,-1) |-------------------------------|(1, -1)
*/
// this triangle strip describes a quad spanning a bi-unit domain.
const TRIANGLE_VERTS = array(
  vec2f(-1, -1),
  vec2f(1, -1),
  vec2f(-1, 1),
  vec2f(1, 1),
);)";
      break;
    }
    case GFX_PIPELINE_LINES:
    case GFX_PIPELINE_LINES_HOMOGENEOUS_CELL_SIZE:
      break;
    case GFX_PIPELINE_LINES_ROUND_CAP_ROUND_JOIN:
    case GFX_PIPELINE_LINES_ROUND_CAP_ROUND_JOIN_HOMOGENEOUS_CELL_SIZE:
    {
      code = R"(
/**
  * (0, 0.5) |-------------------------------|(1, 0.5)
  *         /|-                              |\
  *       /  |    -                          |  \
  *     /  \ |        -                      | /  \
  * (0, 0)---|              -                |-----|
  *     \  / |                   -           |    /
  *       \  |                        -      | \ /
  *         \|                              -|/
  * (0,-0.5) |-------------------------------|(1, -0.5)
  * The semicircle points are generated using this python snippet.
    import math
    def generate_instance_round_round(tris, resolution):
      for step in range(resolution):
        theta0 = math.pi / 2 + (step * math.pi) / resolution
        theta1 = math.pi / 2 + ((step + 1) * math.pi) / resolution
        tris.append([0, 0, 0])
        tris.append([0.5 * math.cos(theta0), 0.5 * math.sin(theta0), 0])
        tris.append([0.5 * math.cos(theta1), 0.5 * math.sin(theta1), 0])
      for step in range(resolution):
        theta0 = (3 * math.pi) / 2 + (step * math.pi) / resolution
        theta1 = (3 * math.pi) / 2 + ((step + 1) * math.pi) / resolution
        tris.append([0, 0, 1])
        tris.append([0.5 * math.cos(theta0), 0.5 * math.sin(theta0), 1])
        tris.append([0.5 * math.cos(theta1), 0.5 * math.sin(theta1), 1])
    tris = []
    resolution = 10  # example resolution
    generate_instance_round_round(tris, resolution)
    print(tris)
  */
const TRIANGLE_VERTS = array(
  vec3(0, -0.5, 0),
  vec3(0, -0.5, 1),
  vec3(0, 0.5, 1),
  vec3(0, -0.5, 0),
  vec3(0, 0.5, 1),
  vec3(0, 0.5, 0),
  // left semicircle
  vec3(0, 0, 0),
  vec3(3.061616997868383e-17, 0.5, 0),
  vec3(-0.2938926261462365, 0.4045084971874737, 0),
  vec3(0, 0, 0),
  vec3(-0.2938926261462365, 0.4045084971874737, 0),
  vec3(-0.47552825814757677, 0.15450849718747375, 0),
  vec3(0, 0, 0),
  vec3(-0.47552825814757677, 0.15450849718747375, 0),
  vec3(-0.4755282581475768, -0.15450849718747364, 0),
  vec3(0, 0, 0),
  vec3(-0.4755282581475768, -0.15450849718747364, 0),
  vec3(-0.2938926261462366, -0.40450849718747367, 0),
  vec3(0, 0, 0),
  vec3(-0.2938926261462366, -0.40450849718747367, 0),
  vec3(-9.184850993605148e-17, -0.5, 0),
  // right semicircle
  vec3(0, 0, 1),
  vec3(-9.184850993605148e-17, -0.5, 1),
  vec3(0.29389262614623646, -0.4045084971874738, 1),
  vec3(0, 0, 1),
  vec3(0.29389262614623646, -0.4045084971874738, 1),
  vec3(0.47552825814757677, -0.1545084971874738, 1),
  vec3(0, 0, 1),
  vec3(0.47552825814757677, -0.1545084971874738, 1),
  vec3(0.4755282581475768, 0.1545084971874736, 1),
  vec3(0, 0, 1),
  vec3(0.4755282581475768, 0.1545084971874736, 1),
  vec3(0.2938926261462367, 0.4045084971874736, 1),
  vec3(0, 0, 1),
  vec3(0.2938926261462367, 0.4045084971874736, 1),
  vec3(1.5308084989341916e-16, 0.5, 1)
);)";
      break;
    }
    case GFX_PIPELINE_LINES_THICK:
    case GFX_PIPELINE_LINES_THICK_HOMOGENEOUS_CELL_SIZE:
    case GFX_PIPELINE_LINES_MITER_JOIN:
    case GFX_PIPELINE_LINES_MITER_JOIN_HOMOGENEOUS_CELL_SIZE:
    {
      code = R"(
/**
  * (0, 0.5) |-------------------------------|(1, 0.5)
  *          |-                              |
  *          |    -                          |
  *          |        -                      |
  * (0, 0)   |              -                |
  *          |                   -           |
  *          |                        -      |
  *          |                              -|
  * (0,-0.5) |-------------------------------|(1, -0.5)
  */
const TRIANGLE_VERTS = array(
  vec2(0, -0.5),
  vec2(1, -0.5),
  vec2(0, 0.5),
  vec2(1, 0.5),
);)";
      break;
    }
    case GFX_PIPELINE_TRIANGLES:
    case GFX_PIPELINE_TRIANGLES_HOMOGENEOUS_CELL_SIZE:
    case GFX_PIPELINE_NB_TYPES:
      break;
  }
  if (!code.empty())
  {
    vtkWebGPURenderPipelineCache::Substitute(vss, "//VTK::Constants::Def", code, /*all=*/true);
  }
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper::ReplaceShaderActorDef(GraphicsPipelineType vtkNotUsed(pipelineType),
  vtkWebGPURenderer* vtkNotUsed(wgpuRenderer), vtkWebGPUActor* wgpuActor, std::string& vss,
  std::string& fss)
{
  const std::string code = R"(
struct Actor
{
  transform: ActorTransform,
  render_options: ActorRenderOptions,
  color_options: ActorColorOptions,
  backface_color_options: ActorColorOptions,
};
)";
  vtkWebGPURenderPipelineCache::Substitute(vss, "//VTK::Actor::Def", code, /*all=*/true);
  if (wgpuActor->GetProperty()->GetInterpolation() == VTK_PBR)
  {
    vtkWebGPURenderPipelineCache::Substitute(
      fss, "//VTK::Actor::Def", code + PBRFunctions, /*all=*/true);
  }
  else
  {
    vtkWebGPURenderPipelineCache::Substitute(fss, "//VTK::Actor::Def", code, /*all=*/true);
  }
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper::ReplaceShaderClippingPlanesDef(
  GraphicsPipelineType vtkNotUsed(pipelineType), vtkWebGPURenderer* vtkNotUsed(wgpuRenderer),
  vtkWebGPUActor* vtkNotUsed(wgpuActor), std::string& vss, std::string& fss)
{
  if (this->GetNumberOfClippingPlanes() == 0)
  {
    return;
  }
  const std::string code = R"(
struct ClippingPlanes
{
  plane_equations: array<vec4<f32>, 6>,
  count: u32,
};
)";
  vtkWebGPURenderPipelineCache::Substitute(vss, "//VTK::ClippingPlanes::Def", code, /*all=*/true);
  vtkWebGPURenderPipelineCache::Substitute(fss, "//VTK::ClippingPlanes::Def", code, /*all=*/true);
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper::ReplaceShaderCustomDef(GraphicsPipelineType vtkNotUsed(pipelineType),
  vtkWebGPURenderer* vtkNotUsed(wgpuRenderer), vtkWebGPUActor* vtkNotUsed(wgpuActor),
  std::string& vtkNotUsed(vss), std::string& vtkNotUsed(fss))
{
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper::ReplaceShaderRendererBindings(
  GraphicsPipelineType vtkNotUsed(pipelineType), vtkWebGPURenderer* wgpuRenderer,
  vtkWebGPUActor* vtkNotUsed(wgpuActor), std::string& vss, std::string& fss)
{
  auto& bindingId = this->NumberOfBindings[GROUP_RENDERER];

  std::stringstream codeStream;
  codeStream << "@group(" << GROUP_RENDERER << ") @binding(" << bindingId++
             << ") var<uniform> scene_transform: SceneTransform;\n";
  codeStream << "@group(" << GROUP_RENDERER << ") @binding(" << bindingId++
             << ") var<storage, read> scene_lights: SceneLights;\n";
  bindingId += 3;

  if (wgpuRenderer->HasImageBasedLighting())
  {
    codeStream << R"(
struct IBLParameters
{
  environment_rotation: mat3x3<f32>,
  prefilter_max_level: f32,
  use_spherical_harmonics: u32,
}
)";
    // vtkWebGPUEnvironmentMap always generates these as rgba16float, so the sample type is
    // f32 whatever the format of the environment texture they were built from.
    const char* declarations[] = { "var ibl_sampler: sampler;",
      "var ibl_prefilter_texture: texture_cube<f32>;",
      "var ibl_irradiance_texture: texture_cube<f32>;", "var ibl_brdf_texture: texture_2d<f32>;",
      "var<uniform> ibl_parameters: IBLParameters;",
      "var<storage, read> ibl_spherical_harmonics: array<vec4<f32>, 9>;" };
    for (const char* declaration : declarations)
    {
      codeStream << "@group(" << GROUP_RENDERER << ") @binding(" << bindingId++ << ") "
                 << declaration << "\n";
    }
  }

  vtkWebGPURenderPipelineCache::Substitute(
    vss, "//VTK::Renderer::Bindings", codeStream.str(), /*all=*/true);
  if (wgpuRenderer->HasShadows())
  {
    // Only the fragment shader looks the shadow maps up.
    codeStream << "@group(" << GROUP_RENDERER << ") @binding("
               << vtkWebGPUShadowMaps::ParametersBinding
               << ") var<uniform> scene_shadows: SceneShadows;\n";
    codeStream << "@group(" << GROUP_RENDERER << ") @binding(" << vtkWebGPUShadowMaps::MapsBinding
               << ") var scene_shadow_maps: texture_depth_2d_array;\n";
    codeStream << "@group(" << GROUP_RENDERER << ") @binding("
               << vtkWebGPUShadowMaps::SamplerBinding
               << ") var scene_shadow_sampler: sampler_comparison;\n";
    codeStream << "@group(" << GROUP_RENDERER << ") @binding("
               << vtkWebGPUShadowMaps::TranslucentMapsBinding
               << ") var scene_translucent_shadow_maps: texture_depth_2d_array;\n";
    codeStream << "@group(" << GROUP_RENDERER << ") @binding("
               << vtkWebGPUShadowMaps::TransmittanceBinding
               << ") var scene_shadow_transmittance: texture_2d_array<f32>;\n";
    codeStream << "@group(" << GROUP_RENDERER << ") @binding("
               << vtkWebGPUShadowMaps::TransmittanceSamplerBinding
               << ") var scene_shadow_transmittance_sampler: sampler;\n";
    codeStream << SceneShadows;
  }
  vtkWebGPURenderPipelineCache::Substitute(
    fss, "//VTK::Renderer::Bindings", codeStream.str(), /*all=*/true);
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper::ReplaceShaderActorBindings(
  GraphicsPipelineType vtkNotUsed(pipelineType), vtkWebGPURenderer* vtkNotUsed(wgpuRenderer),
  vtkWebGPUActor* wgpuActor, std::string& vss, std::string& fss)
{
  auto& bindingId = this->NumberOfBindings[GROUP_ACTOR];

  std::stringstream codeStream;
  codeStream << "@group(" << GROUP_ACTOR << ") @binding(" << bindingId++
             << ") var<storage, read> actor: Actor;";
  if (auto* wgpuTexture = vtkWebGPUActorInternals::GetActorTexture(wgpuActor))
  {
    if (auto devRc = wgpuTexture->GetDeviceResource())
    {
      const char* textureTypeStr =
        vtkWebGPURenderTextureDeviceResource::GetWGSLTexture2DTypeString(devRc->GetSampleType());
      codeStream << "\n@group(" << GROUP_ACTOR << ") @binding(" << bindingId++
                 << ") var actor_texture_sampler: sampler;\n";
      codeStream << "@group(" << GROUP_ACTOR << ") @binding(" << bindingId++
                 << ") var actor_texture: " << textureTypeStr << ";\n";
    }
  }
  static constexpr const char* pbrTextureNames[] = { "albedo", "material", "emissive", "normal",
    "anisotropy", "coat_normal", "specular", "specular_color" };
  const auto pbrTextures = vtkWebGPUActorInternals::GetPBRTextures(wgpuActor);
  for (std::size_t i = 0; i < pbrTextures.size(); ++i)
  {
    if (pbrTextures[i])
    {
      // The bind group layout takes its sample type from the device resource, so the shader
      // has to agree with it or the bind group fails validation.
      const char* textureTypeStr = vtkWebGPURenderTextureDeviceResource::GetWGSLTexture2DTypeString(
        pbrTextures[i]->GetDeviceResource()->GetSampleType());
      codeStream << "@group(" << GROUP_ACTOR << ") @binding(" << bindingId++ << ") var pbr_"
                 << pbrTextureNames[i] << "_sampler: sampler;\n";
      codeStream << "@group(" << GROUP_ACTOR << ") @binding(" << bindingId++ << ") var pbr_"
                 << pbrTextureNames[i] << "_texture: " << textureTypeStr << ";\n";
    }
  }

  vtkWebGPURenderPipelineCache::Substitute(
    vss, "//VTK::Actor::Bindings", codeStream.str(), /*all=*/true);
  vtkWebGPURenderPipelineCache::Substitute(
    fss, "//VTK::Actor::Bindings", codeStream.str(), /*all=*/true);
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper::ReplaceShaderClippingPlanesBindings(
  GraphicsPipelineType vtkNotUsed(pipelineType), vtkWebGPURenderer* vtkNotUsed(wgpuRenderer),
  vtkWebGPUActor* vtkNotUsed(wgpuActor), std::string& vss, std::string& fss)
{
  if (this->GetNumberOfClippingPlanes() == 0)
  {
    return;
  }
  auto& bindingId = this->NumberOfBindings[GROUP_CLIPPING_PLANES];

  std::stringstream codeStream;
  codeStream << "@group(" << GROUP_CLIPPING_PLANES << ") @binding(" << bindingId++
             << ") var<storage, read> clipping_planes: ClippingPlanes;";

  vtkWebGPURenderPipelineCache::Substitute(
    vss, "//VTK::ClippingPlanes::Bindings", codeStream.str(), /*all=*/true);
  vtkWebGPURenderPipelineCache::Substitute(
    fss, "//VTK::ClippingPlanes::Bindings", codeStream.str(), /*all=*/true);
}

//------------------------------------------------------------------------------
std::vector<vtkPolyData*> vtkWebGPUPolyDataMapper::GetBoundaryEdgeInputs()
{
  return { this->CurrentInput };
}

bool vtkWebGPUPolyDataMapper::HasBoundaryEdges() const
{
  return this->BoundaryEdges && this->BoundaryEdges->IsActive();
}

bool vtkWebGPUPolyDataMapper::UpdateBoundaryEdges(vtkRenderer* renderer, vtkActor* actor)
{
  if (!this->BoundaryEdges)
  {
    auto* property = actor->GetProperty();
    if (!property->GetEdgeVisibility() || property->GetEdgeOpacity() == 0 ||
      property->GetRepresentation() != VTK_SURFACE)
    {
      return false;
    }
    this->BoundaryEdges = std::make_unique<vtkWebGPUBoundaryEdges>();
  }
  const bool wasActive = this->HasBoundaryEdges();
  if (this->BoundaryEdges->UpdateTopology(this->GetBoundaryEdgeInputs()) &&
    !this->BoundaryEdges->IsActive())
  {
    this->BoundaryEdges->ReleaseGraphicsResources();
  }
  const auto usesPositions = [](const auto& buffer)
  { return buffer && buffer->GetPointBufferAttribute() == POINT_POSITIONS; };
  const bool positionsComputedOnGPU = std::any_of(this->SetupComputeRenderBuffers.begin(),
                                        this->SetupComputeRenderBuffers.end(), usesPositions) ||
    std::any_of(this->NotSetupComputeRenderBuffers.begin(),
      this->NotSetupComputeRenderBuffers.end(), usesPositions);

  // Every change to the mesh or topology layout sets RebuildGraphicsPipelines
  // before this point, so the counts carry over until the next rebuild. Drop
  // them even without topology: the rebuild clears the flag before topology returns.
  if (this->RebuildGraphicsPipelines)
  {
    this->BoundaryStorageBufferCountsValid = false;
  }
  std::array<std::uint32_t, 2> storageBufferCounts{};
  if (this->BoundaryEdges->HasTopology())
  {
    if (!this->BoundaryStorageBufferCountsValid)
    {
      // ActorBlock is visible in both stages. The scene has lights and three
      // deep-framebuffer buffers in the fragment stage; reserve its optional IBL
      // buffer too, so shared renderers and later IBL changes cannot exceed limits.
      std::array<std::uint32_t, 2> counts = { 1, 6 };
      const auto countStorageBuffers = [&counts](const auto& entries)
      {
        for (const auto& entry : entries)
        {
          if (entry.buffer.type == WGPUBufferBindingType_Storage ||
            entry.buffer.type == WGPUBufferBindingType_ReadOnlyStorage)
          {
            counts[0] += (entry.visibility & WGPUShaderStage_Vertex) != 0 ? 1u : 0u;
            counts[1] += (entry.visibility & WGPUShaderStage_Fragment) != 0 ? 1u : 0u;
          }
        }
      };
      // Virtual layouts include subclass bindings (notably composite properties).
      // Reserve the largest topology layout, including its optional edge array.
      countStorageBuffers(this->GetMeshBindGroupLayoutEntries());
      countStorageBuffers(this->GetTopologyBindGroupLayoutEntries(false, true));
      if (this->HasBoundaryEdges())
      {
        // Keep the counts independent of the current path; they are added below.
        counts[0] -= 1;
        counts[1] -= 1;
      }
      this->BoundaryStorageBufferCounts = counts;
      this->BoundaryStorageBufferCountsValid = true;
    }
    // Count the candidate boundary bindings even while a prior layout is in
    // fallback, so an unchanged failure does not oscillate between paths.
    storageBufferCounts = { this->BoundaryStorageBufferCounts[0] + 1,
      this->BoundaryStorageBufferCounts[1] + 1 };
  }
  const bool resourcesChanged = this->BoundaryEdges->Update(renderer, actor,
    this->PointBuffers[POINT_POSITIONS].Buffer, this->ClippingPlanesData.PlaneEquations,
    this->GetNumberOfClippingPlanes() > 0 ? this->ClippingPlanesData.PlaneCount : 0,
    this->CoordinateShift, positionsComputedOnGPU, storageBufferCounts);
  const bool changed = resourcesChanged || wasActive != this->HasBoundaryEdges();
  // View buffers can change without changing their layout. Only the render
  // bundle must be rerecorded in that case; reuse the compiled pipelines.
  if (wasActive != this->HasBoundaryEdges())
  {
    this->RebuildGraphicsPipelines = true;
    // Every actor/renderer variant of a shared mapper needs the new layout,
    // including opaque/translucent variants synchronized after this actor.
    this->CachedActorRendererProperties.clear();
  }
  if (changed)
  {
    // Clipping bind groups bind the boundary buffers too.
    this->ReleaseClippingPlanesBindGroups();
    vtkWebGPURenderer::SafeDownCast(renderer)->InvalidateBundle();
  }
  return changed;
}

WGPUBindGroup vtkWebGPUPolyDataMapper::GetMeshAttributeBindGroup(
  vtkRenderer* renderer, vtkActor* actor)
{
  // Each actor binds the clipping planes in its own model coordinates. A new
  // bind group binds ClippingPlanesBuffer, so point it at this actor's buffer.
  ActorClippingPlanes* clipping = nullptr;
  if (this->GetNumberOfClippingPlanes() > 0)
  {
    auto it = this->ClippingPlanesPerActor.find(actor);
    if (it != this->ClippingPlanesPerActor.end() && it->second.Buffer)
    {
      clipping = &it->second;
      this->ClippingPlanesBuffer = clipping->Buffer;
    }
  }
  auto* window = vtkWebGPURenderWindow::SafeDownCast(renderer->GetRenderWindow());
  // Without a synchronized view there are no projected segments to bind. The
  // other bind groups have the same layout, so the draw remains valid.
  if (this->HasBoundaryEdges() && this->BoundaryEdges->SelectView(renderer, actor))
  {
    if (!this->BoundaryEdges->GetRenderBindGroup())
    {
      this->BoundaryEdges->SetRenderBindGroup(
        this->CreateMeshAttributeBindGroup(window->GetDevice(), "BoundaryMeshAttributes"));
    }
    return this->BoundaryEdges->GetRenderBindGroup();
  }
  if (clipping)
  {
    if (!clipping->BindGroup)
    {
      // The layout still has the boundary bindings. This actor has no view yet,
      // for example when it hides edges and synchronized before the boundary
      // resources existed. Its shaders read no view, but the binding needs one.
      if (this->HasBoundaryEdges() && !this->BoundaryEdges->SelectAnyView())
      {
        return this->MeshAttributeBindGroup;
      }
      clipping->BindGroup =
        this->CreateMeshAttributeBindGroup(window->GetDevice(), "ClippingMeshAttributes");
    }
    return clipping->BindGroup;
  }
  return this->MeshAttributeBindGroup;
}

void vtkWebGPUPolyDataMapper::ReplaceShaderBoundaryBindings(
  GraphicsPipelineType pipelineType, std::string& vss, std::string& fss)
{
  if (!this->HasBoundaryEdges())
  {
    return;
  }
  auto& binding = this->NumberOfBindings[GROUP_MESH];
  std::ostringstream vertexCode;
  vertexCode << "@group(" << GROUP_MESH << ") @binding(" << binding++
             << ") var<storage, read> boundary_topology: array<u32>;\n";
  std::ostringstream fragmentCode;
  fragmentCode << "@group(" << GROUP_MESH << ") @binding(" << binding++
               << ") var<storage, read> boundary_view: array<u32>;\n";
  if (pipelineType == GFX_PIPELINE_TRIANGLES ||
    pipelineType == GFX_PIPELINE_TRIANGLES_HOMOGENEOUS_CELL_SIZE)
  {
    fragmentCode << BoundaryEdgesDistance;
  }
  vtkWebGPURenderPipelineCache::Substitute(
    vss, "//VTK::BoundaryEdges::Bindings", vertexCode.str(), true);
  vtkWebGPURenderPipelineCache::Substitute(
    fss, "//VTK::BoundaryEdges::Bindings", fragmentCode.str(), true);
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper::ReplaceShaderMeshAttributeBindings(
  GraphicsPipelineType vtkNotUsed(pipelineType), vtkWebGPURenderer* vtkNotUsed(wgpuRenderer),
  vtkWebGPUActor* vtkNotUsed(wgpuActor), std::string& vss, std::string& fss)
{
  auto& bindingId = this->NumberOfBindings[GROUP_MESH];

  const char* pointAttributeLabels[POINT_NB_ATTRIBUTES] = { "point_coordinates", "point_colors",
    "point_normals", "point_tangents", "point_uvs", "point_color_uvs" };

  std::stringstream codeStream;
  for (int i = 0; i < POINT_NB_ATTRIBUTES; ++i)
  {
    if (this->HasPointAttributes[i])
    {
      codeStream << "@group(" << GROUP_MESH << ") @binding(" << bindingId++
                 << ") var<storage, read> " << pointAttributeLabels[i] << " : array<f32>;\n ";
    }
  }
  if (this->HasPointAttributes[POINT_COLOR_UVS])
  {
    if (auto deviceResource = this->ColorTextureHostResource->GetDeviceResource())
    {
      codeStream << "@group(" << GROUP_MESH << ") @binding(" << bindingId++
                 << ") var point_color_sampler: sampler;\n ";
      const char* textureTypeStr = vtkWebGPURenderTextureDeviceResource::GetWGSLTexture2DTypeString(
        deviceResource->GetSampleType());
      codeStream << "@group(" << GROUP_MESH << ") @binding(" << bindingId++
                 << ") var point_color_texture: " << textureTypeStr << ";\n";
    }
  }
  const char* cellAttributeLabels[CELL_NB_ATTRIBUTES] = { "cell_colors", "cell_normals" };
  for (int i = 0; i < CELL_NB_ATTRIBUTES; ++i)
  {
    if (this->HasCellAttributes[i])
    {
      codeStream << "@group(" << GROUP_MESH << ") @binding(" << bindingId++
                 << ") var<storage, read> " << cellAttributeLabels[i] << " : array<f32>;\n ";
    }
  }
  vtkWebGPURenderPipelineCache::Substitute(
    vss, "//VTK::Mesh::Bindings", codeStream.str(), /*all=*/true);
  vtkWebGPURenderPipelineCache::Substitute(
    fss, "//VTK::Mesh::Bindings", codeStream.str(), /*all=*/true);
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper::ReplaceShaderCustomBindings(
  GraphicsPipelineType vtkNotUsed(pipelineType), vtkWebGPURenderer* vtkNotUsed(wgpuRenderer),
  vtkWebGPUActor* vtkNotUsed(wgpuActor), std::string& vtkNotUsed(vss), std::string& vtkNotUsed(fss))
{
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper::ReplaceShaderTopologyBindings(GraphicsPipelineType pipelineType,
  vtkWebGPURenderer* wgpuRenderer, vtkWebGPUActor* wgpuActor, std::string& vss, std::string& fss)
{
  if (this->UsesIndexedTriangles(pipelineType, wgpuRenderer, wgpuActor))
  {
    vtkWebGPURenderPipelineCache::Substitute(fss, "//VTK::Topology::Bindings",
      "@group(3) @binding(1) var<uniform> cell_id_offset: u32;", true);
  }
  switch (pipelineType)
  {
    case GFX_PIPELINE_POINTS:
    case GFX_PIPELINE_POINTS_SHAPED:
    case GFX_PIPELINE_LINES:
    case GFX_PIPELINE_LINES_THICK:
    case GFX_PIPELINE_LINES_ROUND_CAP_ROUND_JOIN:
    case GFX_PIPELINE_LINES_MITER_JOIN:
      vtkWebGPURenderPipelineCache::Substitute(vss, "//VTK::Topology::Bindings", R"(
      @group(3) @binding(0) var<storage, read> connectivity: array<u32>;
      @group(3) @binding(1) var<storage, read> cell_ids: array<u32>;)",
        /*all=*/true);
      break;
    case GFX_PIPELINE_TRIANGLES:
      vtkWebGPURenderPipelineCache::Substitute(vss, "//VTK::Topology::Bindings", R"(
    @group(3) @binding(0) var<storage, read> connectivity: array<u32>;
    @group(3) @binding(1) var<storage, read> cell_ids: array<u32>;
    @group(3) @binding(2) var<storage, read> edge_array: array<f32>;)",
        /*all=*/true);
      break;
    case GFX_PIPELINE_POINTS_HOMOGENEOUS_CELL_SIZE:
    case GFX_PIPELINE_POINTS_SHAPED_HOMOGENEOUS_CELL_SIZE:
    case GFX_PIPELINE_LINES_HOMOGENEOUS_CELL_SIZE:
    case GFX_PIPELINE_LINES_THICK_HOMOGENEOUS_CELL_SIZE:
    case GFX_PIPELINE_LINES_ROUND_CAP_ROUND_JOIN_HOMOGENEOUS_CELL_SIZE:
    case GFX_PIPELINE_LINES_MITER_JOIN_HOMOGENEOUS_CELL_SIZE:
    case GFX_PIPELINE_TRIANGLES_HOMOGENEOUS_CELL_SIZE:
      vtkWebGPURenderPipelineCache::Substitute(vss, "//VTK::Topology::Bindings", R"(
    @group(3) @binding(0) var<storage, read> connectivity: array<u32>;
    @group(3) @binding(1) var<uniform> cell_id_offset: u32;)",
        /*all=*/true);
      break;
    case GFX_PIPELINE_NB_TYPES:
      break;
  }
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper::ReplaceVertexShaderInputDef(GraphicsPipelineType pipelineType,
  vtkWebGPURenderer* vtkNotUsed(wgpuRenderer), vtkWebGPUActor* vtkNotUsed(wgpuActor),
  std::string& vss)
{
  std::stringstream codeStream;
  codeStream << "struct VertexInput\n{\n";
  // Triangle pipeline does not need instance ID.
  if (pipelineType != GFX_PIPELINE_TRIANGLES)
  {
    codeStream << "  @builtin(instance_index) instance_id: u32,\n";
  }
  codeStream << "  @builtin(vertex_index) vertex_id: u32,\n};";
  vtkWebGPURenderPipelineCache::Substitute(
    vss, "//VTK::VertexInput::Def", codeStream.str(), /*all=*/true);
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper::ReplaceShaderVertexOutputDef(GraphicsPipelineType pipelineType,
  vtkWebGPURenderer* vtkNotUsed(wgpuRenderer), vtkWebGPUActor* vtkNotUsed(wgpuActor),
  std::string& vss, std::string& fss)
{
  std::stringstream codeStream;
  std::size_t id = 0;
  codeStream << "struct VertexOutput\n{\n";
  codeStream << "  @builtin(position) position: vec4<f32>,\n";
  codeStream << "  @location(" << id++ << ") color: vec4<f32>,\n";
  codeStream << "  @location(" << id++ << ") uv: vec2<f32>,\n";
  codeStream << "  @location(" << id++ << ") lut_uv: vec2<f32>,\n";
  codeStream << "  @location(" << id++ << ") position_VC: vec4<f32>,\n";
  codeStream << "  @location(" << id++ << ") normal_VC: vec3<f32>,\n";
  if (this->HasPointAttributes[POINT_TANGENTS])
  {
    codeStream << "  @location(" << id++ << ") tangent_VC: vec3<f32>,\n";
  }
  switch (pipelineType)
  {
    case GFX_PIPELINE_POINTS:
    case GFX_PIPELINE_POINTS_HOMOGENEOUS_CELL_SIZE:
      break;
    case GFX_PIPELINE_POINTS_SHAPED:
    case GFX_PIPELINE_POINTS_SHAPED_HOMOGENEOUS_CELL_SIZE:
      codeStream << "  @location(" << id++ << ") p_coord: vec2<f32>,\n";
      break;
    case GFX_PIPELINE_LINES:
    case GFX_PIPELINE_LINES_HOMOGENEOUS_CELL_SIZE:
      break;
    case GFX_PIPELINE_LINES_THICK:
    case GFX_PIPELINE_LINES_THICK_HOMOGENEOUS_CELL_SIZE:
    case GFX_PIPELINE_LINES_ROUND_CAP_ROUND_JOIN:
    case GFX_PIPELINE_LINES_ROUND_CAP_ROUND_JOIN_HOMOGENEOUS_CELL_SIZE:
    case GFX_PIPELINE_LINES_MITER_JOIN:
    case GFX_PIPELINE_LINES_MITER_JOIN_HOMOGENEOUS_CELL_SIZE:
      codeStream << "  @location(" << id++ << ") dist_to_centerline: f32,\n";
      break;
    case GFX_PIPELINE_TRIANGLES:
    case GFX_PIPELINE_TRIANGLES_HOMOGENEOUS_CELL_SIZE:
      if (this->HasBoundaryEdges())
      {
        // Patch owner, then the first segment and the size of its range.
        codeStream << "  @location(" << id++ << ") @interpolate(flat) boundary: vec3<u32>,\n";
      }
      codeStream << "  @location(" << id++ << ") edge_dists: vec3<f32>,\n";
      codeStream << "  @location(" << id++ << ") @interpolate(flat) hide_edge: f32,\n";
      break;
    case GFX_PIPELINE_NB_TYPES:
      break;
  }
  if (this->GetNumberOfClippingPlanes() > 0)
  {
    codeStream << "  @location(" << id++ << ") clip_dists_0: vec3<f32>,\n";
    codeStream << "  @location(" << id++ << ") clip_dists_1: vec3<f32>,\n";
  }
  codeStream << "  @location(" << id++ << ") @interpolate(flat) cell_id: u32,\n";
  codeStream << "  @location(" << id++ << ") @interpolate(flat) point_id: u32,\n";
  codeStream << "  @location(" << id++ << ") @interpolate(flat) prop_id: u32,\n";
  codeStream << "  @location(" << id++ << ") @interpolate(flat) composite_id: u32,\n";
  codeStream << "  @location(" << id++ << ") @interpolate(flat) process_id: u32,\n};";
  vtkWebGPURenderPipelineCache::Substitute(
    vss, "//VTK::VertexOutput::Def", codeStream.str(), /*all=*/true);
  vtkWebGPURenderPipelineCache::Substitute(
    fss, "//VTK::VertexOutput::Def", codeStream.str(), /*all=*/true);
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper::ReplaceVertexShaderMainStart(
  GraphicsPipelineType vtkNotUsed(pipelineType), vtkWebGPURenderer* vtkNotUsed(wgpuRenderer),
  vtkWebGPUActor* vtkNotUsed(wgpuActor), std::string& vss)
{
  vtkWebGPURenderPipelineCache::Substitute(vss, "//VTK::VertexMain::Start", R"(@vertex
fn vertexMain(vertex: VertexInput) -> VertexOutput
{
  var output: VertexOutput;
)",
    /*all=*/true);
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper::ReplaceVertexShaderCamera(
  GraphicsPipelineType vtkNotUsed(pipelineType), vtkWebGPURenderer* vtkNotUsed(wgpuRenderer),
  vtkWebGPUActor* vtkNotUsed(wgpuActor), std::string& vss)
{
  // Compose the model and view first. Their translations largely cancel, which keeps the
  // precision of large coordinates, and the Slang shaders compose them in the same order. Some
  // drivers reorder a product of matrices despite parentheses, so multiply column by column.
  vtkWebGPURenderPipelineCache::Substitute(vss, "//VTK::Camera::Impl",
    R"(let world = actor.transform.world;
  let model_view = mat4x4<f32>(
    scene_transform.view * world[0],
    scene_transform.view * world[1],
    scene_transform.view * world[2],
    scene_transform.view * world[3]);
  let model_view_projection = mat4x4<f32>(
    scene_transform.projection * model_view[0],
    scene_transform.projection * model_view[1],
    scene_transform.projection * model_view[2],
    scene_transform.projection * model_view[3]);)",
    /*all=*/true);
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper::ReplaceVertexShaderNormalTransform(
  GraphicsPipelineType vtkNotUsed(pipelineType), vtkWebGPURenderer* vtkNotUsed(wgpuRenderer),
  vtkWebGPUActor* vtkNotUsed(wgpuActor), std::string& vss)
{
  vtkWebGPURenderPipelineCache::Substitute(vss, "//VTK::NormalTransform::Impl",
    "let normal_model_view = scene_transform.normal * actor.transform.normal;",
    /*all=*/true);
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper::ReplaceVertexShaderVertexId(GraphicsPipelineType pipelineType,
  vtkWebGPURenderer* vtkNotUsed(wgpuRenderer), vtkWebGPUActor* vtkNotUsed(wgpuActor),
  std::string& vss)
{
  switch (pipelineType)
  {
    case GFX_PIPELINE_POINTS:
    case GFX_PIPELINE_POINTS_HOMOGENEOUS_CELL_SIZE:
      vtkWebGPURenderPipelineCache::Substitute(vss, "//VTK::VertexId::Impl",
        "let pull_vertex_id: u32 = vertex.vertex_id;",
        /*all=*/true);
      break;
    case GFX_PIPELINE_POINTS_SHAPED:
    case GFX_PIPELINE_POINTS_SHAPED_HOMOGENEOUS_CELL_SIZE:
      vtkWebGPURenderPipelineCache::Substitute(vss, "//VTK::VertexId::Impl",
        R"(let pull_vertex_id: u32 = vertex.instance_id;
  let p_coord_id = vertex.vertex_id;)",
        /*all=*/true);
      break;
    case GFX_PIPELINE_LINES:
    case GFX_PIPELINE_LINES_HOMOGENEOUS_CELL_SIZE:
      vtkWebGPURenderPipelineCache::Substitute(vss, "//VTK::VertexId::Impl",
        R"(let pull_vertex_id = vertex.vertex_id;)",
        /*all=*/true);
      break;
    case GFX_PIPELINE_LINES_THICK:
    case GFX_PIPELINE_LINES_THICK_HOMOGENEOUS_CELL_SIZE:
    case GFX_PIPELINE_LINES_ROUND_CAP_ROUND_JOIN:
    case GFX_PIPELINE_LINES_ROUND_CAP_ROUND_JOIN_HOMOGENEOUS_CELL_SIZE:
    case GFX_PIPELINE_LINES_MITER_JOIN:
    case GFX_PIPELINE_LINES_MITER_JOIN_HOMOGENEOUS_CELL_SIZE:
      vtkWebGPURenderPipelineCache::Substitute(vss, "//VTK::VertexId::Impl",
        R"(let p_coord_id = vertex.vertex_id;)",
        /*all=*/true);
      break;
    case GFX_PIPELINE_TRIANGLES:
    case GFX_PIPELINE_TRIANGLES_HOMOGENEOUS_CELL_SIZE:
      vtkWebGPURenderPipelineCache::Substitute(vss, "//VTK::VertexId::Impl",
        "let pull_vertex_id: u32 = vertex.vertex_id;",
        /*all=*/true);
      break;
    case GFX_PIPELINE_NB_TYPES:
      break;
  }
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper::ReplaceVertexShaderPrimitiveId(GraphicsPipelineType pipelineType,
  vtkWebGPURenderer* vtkNotUsed(wgpuRenderer), vtkWebGPUActor* vtkNotUsed(wgpuActor),
  std::string& vss)
{
  switch (pipelineType)
  {
    case GFX_PIPELINE_POINTS:
    case GFX_PIPELINE_POINTS_HOMOGENEOUS_CELL_SIZE:
    case GFX_PIPELINE_POINTS_SHAPED:
    case GFX_PIPELINE_POINTS_SHAPED_HOMOGENEOUS_CELL_SIZE:
      vtkWebGPURenderPipelineCache::Substitute(vss, "//VTK::PrimitiveId::Impl",
        R"(let primitive_size: u32 = 1u;
  let primitive_id: u32 = pull_vertex_id;)",
        /*all=*/true);
      break;
    case GFX_PIPELINE_LINES:
    case GFX_PIPELINE_LINES_HOMOGENEOUS_CELL_SIZE:
      vtkWebGPURenderPipelineCache::Substitute(vss, "//VTK::PrimitiveId::Impl",
        R"(let primitive_size: u32 = 2u;
  let primitive_id: u32 = pull_vertex_id / primitive_size;)",
        /*all=*/true);
      break;
    case GFX_PIPELINE_LINES_THICK:
    case GFX_PIPELINE_LINES_THICK_HOMOGENEOUS_CELL_SIZE:
    case GFX_PIPELINE_LINES_ROUND_CAP_ROUND_JOIN:
    case GFX_PIPELINE_LINES_ROUND_CAP_ROUND_JOIN_HOMOGENEOUS_CELL_SIZE:
    case GFX_PIPELINE_LINES_MITER_JOIN:
    case GFX_PIPELINE_LINES_MITER_JOIN_HOMOGENEOUS_CELL_SIZE:
      vtkWebGPURenderPipelineCache::Substitute(vss, "//VTK::PrimitiveId::Impl",
        R"(let primitive_id: u32 = vertex.instance_id;
  let primitive_size: u32 = 2u;)",
        /*all=*/true);
      break;
    case GFX_PIPELINE_TRIANGLES:
    case GFX_PIPELINE_TRIANGLES_HOMOGENEOUS_CELL_SIZE:
      vtkWebGPURenderPipelineCache::Substitute(vss, "//VTK::PrimitiveId::Impl",
        R"(let primitive_size: u32 = 3u;
  let primitive_id: u32 = pull_vertex_id / primitive_size;)",
        /*all=*/true);
      break;
    case GFX_PIPELINE_NB_TYPES:
      break;
  }
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper::ReplaceVertexShaderCellId(GraphicsPipelineType pipelineType,
  vtkWebGPURenderer* vtkNotUsed(wgpuRenderer), vtkWebGPUActor* vtkNotUsed(wgpuActor),
  std::string& vss)
{
  switch (pipelineType)
  {
    case GFX_PIPELINE_POINTS:
    case GFX_PIPELINE_POINTS_SHAPED:
    case GFX_PIPELINE_LINES:
    case GFX_PIPELINE_LINES_THICK:
    case GFX_PIPELINE_LINES_ROUND_CAP_ROUND_JOIN:
    case GFX_PIPELINE_LINES_MITER_JOIN:
    case GFX_PIPELINE_TRIANGLES:
      vtkWebGPURenderPipelineCache::Substitute(vss, "//VTK::CellId::Impl",
        R"(let cell_id = cell_ids[primitive_id];)",
        /*all=*/true);
      break;
    case GFX_PIPELINE_POINTS_HOMOGENEOUS_CELL_SIZE:
    case GFX_PIPELINE_POINTS_SHAPED_HOMOGENEOUS_CELL_SIZE:
    case GFX_PIPELINE_LINES_HOMOGENEOUS_CELL_SIZE:
    case GFX_PIPELINE_LINES_THICK_HOMOGENEOUS_CELL_SIZE:
    case GFX_PIPELINE_LINES_ROUND_CAP_ROUND_JOIN_HOMOGENEOUS_CELL_SIZE:
    case GFX_PIPELINE_LINES_MITER_JOIN_HOMOGENEOUS_CELL_SIZE:
    case GFX_PIPELINE_TRIANGLES_HOMOGENEOUS_CELL_SIZE:
      vtkWebGPURenderPipelineCache::Substitute(vss, "//VTK::CellId::Impl",
        R"(let cell_id = primitive_id + cell_id_offset;)",
        /*all=*/true);
      break;
    case GFX_PIPELINE_NB_TYPES:
      break;
  }
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper::ReplaceVertexShaderPosition(GraphicsPipelineType pipelineType,
  vtkWebGPURenderer* wgpuRenderer, vtkWebGPUActor* wgpuActor, std::string& vss)
{
  switch (pipelineType)
  {
    case GFX_PIPELINE_POINTS_SHAPED:
    case GFX_PIPELINE_POINTS_SHAPED_HOMOGENEOUS_CELL_SIZE:
      vtkWebGPURenderPipelineCache::Substitute(vss, "//VTK::Position::Impl",
        R"(// pull the point id
  let point_id = connectivity[pull_vertex_id];
  // pull the position for this vertex.
  let vertex_MC = vec4<f32>(point_coordinates[3u * point_id], point_coordinates[3u * point_id + 1u], point_coordinates[3u * point_id + 2u], 1);
  // transform to view and then to clip space.
  let vertex_DC = model_view_projection * vertex_MC;
  // transform to 2-D screen plane.
  let resolution = scene_transform.viewport.zw;
  let vertex_screen = resolution * (0.5 * vertex_DC.xy / vertex_DC.w + 0.5);

  var point_size = actor.render_options.point_size;
  // The point rendering algorithm is unstable for point_size < 1.0
  if point_size < 1.0
  {
    point_size = 1.0;
  }
  output.p_coord = TRIANGLE_VERTS[p_coord_id];
  let adjusted_vertex_screen = vertex_screen + 0.5 * point_size * output.p_coord;
  output.position = vec4(vertex_DC.w * ((2.0 * adjusted_vertex_screen) / resolution - 1.0), vertex_DC.z, vertex_DC.w);
  output.point_id = point_id;)",
        /*all=*/true);
      break;
    case GFX_PIPELINE_LINES_THICK:
    case GFX_PIPELINE_LINES_THICK_HOMOGENEOUS_CELL_SIZE:
      vtkWebGPURenderPipelineCache::Substitute(vss, "//VTK::Position::Impl",
        R"(var width: f32 = actor.render_options.line_width;
    if (width < 1.0)
    {
      // lines thinner than 1 pixel don't look good.
      width = 1.0;
    }
    let p_coord = TRIANGLE_VERTS[p_coord_id];

    let pull_vertex_id = select(2 * primitive_id, 2 * primitive_id + 1, p_coord.x == 1);
    let vertex_MC = vec4<f32>(point_coordinates[3u * connectivity[pull_vertex_id]],
      point_coordinates[3u * connectivity[pull_vertex_id] + 1u],
      point_coordinates[3u * connectivity[pull_vertex_id] + 2u], 1);

    // pull the point id
    let point_id = connectivity[pull_vertex_id];

    let p0_id: u32 = 2 * primitive_id;
    let p1_id = p0_id + 1;

    let p0_point_id: u32 = connectivity[p0_id];
    let p1_point_id: u32 = connectivity[p1_id];

    let p0_MC = vec4(point_coordinates[3u * p0_point_id], point_coordinates[3u * p0_point_id + 1u], point_coordinates[3u * p0_point_id + 2u], 1);
    let p1_MC = vec4(point_coordinates[3u * p1_point_id], point_coordinates[3u * p1_point_id + 1u], point_coordinates[3u * p1_point_id + 2u], 1);

    // transform to view and then to clip space.
    let p0_DC = model_view_projection * p0_MC;
    let p1_DC = model_view_projection * p1_MC;

    // transform to 2-D screen plane.
    let resolution = scene_transform.viewport.zw;
    let p0_screen = resolution * (0.5 * p0_DC.xy / p0_DC.w + 0.5);
    let p1_screen = resolution * (0.5 * p1_DC.xy / p1_DC.w + 0.5);

    // Expand the line segment into a quad by moving the vertices along X, and Y dimension
    // of the parametric space.
    let x_basis = normalize(p1_screen - p0_screen);
    let y_basis = vec2(-x_basis.y, x_basis.x);

    let adjusted_p1 = p0_screen + p_coord.x * x_basis + p_coord.y * y_basis * width;
    let adjusted_p2 = p1_screen + p_coord.x * x_basis + p_coord.y * y_basis * width;
    let p = mix(adjusted_p1, adjusted_p2, p_coord.x);

    // used to select the z, w coordinate.
    let p_DC = mix(p0_DC, p1_DC, p_coord.x);

    output.position = vec4(p_DC.w * ((2.0 * p) / resolution - 1.0), p_DC.z, p_DC.w);
    output.dist_to_centerline = p_coord.y;
  output.point_id = point_id;)",
        /*all=*/true);
      break;
    case GFX_PIPELINE_LINES_ROUND_CAP_ROUND_JOIN:
    case GFX_PIPELINE_LINES_ROUND_CAP_ROUND_JOIN_HOMOGENEOUS_CELL_SIZE:
      vtkWebGPURenderPipelineCache::Substitute(vss, "//VTK::Position::Impl",
        R"(var width: f32 = actor.render_options.line_width;
  if (width < 1.0)
  {
    // lines thinner than 1 pixel don't look good.
    width = 1.0;
  }
  let p_coord = TRIANGLE_VERTS[p_coord_id];

  let p0_id: u32 = 2 * primitive_id;
  let p1_id = p0_id + 1;

  let p0_point_id: u32 = connectivity[p0_id];
  let p1_point_id: u32 = connectivity[p1_id];

  let p0_MC = vec4(point_coordinates[3u * p0_point_id], point_coordinates[3u * p0_point_id + 1u], point_coordinates[3u * p0_point_id + 2u], 1);
  let p1_MC = vec4(point_coordinates[3u * p1_point_id], point_coordinates[3u * p1_point_id + 1u], point_coordinates[3u * p1_point_id + 2u], 1);

  // transform to view and then to clip space.
  let p0_DC = model_view_projection * p0_MC;
  let p1_DC = model_view_projection * p1_MC;

  // transform to 2-D screen plane.
  let resolution = scene_transform.viewport.zw;
  let p0_screen = resolution * (0.5 * p0_DC.xy / p0_DC.w + 0.5);
  let p1_screen = resolution * (0.5 * p1_DC.xy / p1_DC.w + 0.5);

  let x_basis = normalize(p1_screen - p0_screen);
  let y_basis = vec2(-x_basis.y, x_basis.x);

  let adjusted_p1 = p0_screen + (p_coord.x * x_basis + p_coord.y * y_basis) * width;
  let adjusted_p2 = p1_screen + (p_coord.x * x_basis + p_coord.y * y_basis) * width;
  let p = mix(adjusted_p1, adjusted_p2, p_coord.z);

  // used to select the z, w coordinate.
  let p_DC = mix(p0_DC, p1_DC, p_coord.z);

  output.position = vec4(p_DC.w * ((2.0 * p) / resolution - 1.0), p_DC.z, p_DC.w);
  output.dist_to_centerline = p_coord.y;

  let pull_vertex_id = select(p0_id, p1_id, p_coord.z == 1);
  // pull the point id
  let point_id = connectivity[pull_vertex_id];
  let vertex_MC = vec4<f32>(point_coordinates[3u * point_id],
    point_coordinates[3u * point_id + 1u],
    point_coordinates[3u * point_id + 2u], 1);
  output.point_id = point_id;)",
        /*all=*/true);
      break;
    case GFX_PIPELINE_LINES_MITER_JOIN:
      vtkWebGPURenderPipelineCache::Substitute(vss, "//VTK::Position::Impl",
        R"(var width: f32 = actor.render_options.line_width;
  if (width < 1.0)
  {
    // lines thinner than 1 pixel don't look good.
    width = 1.0;
  }
  let p_coord = TRIANGLE_VERTS[p_coord_id];

  let pull_vertex_id = select(2 * primitive_id, 2 * primitive_id + 1, p_coord.x == 1);
  let vertex_MC = vec4<f32>(point_coordinates[3u * connectivity[pull_vertex_id]],
    point_coordinates[3u * connectivity[pull_vertex_id] + 1u],
    point_coordinates[3u * connectivity[pull_vertex_id] + 2u], 1);

  // pull the point id
  let point_id = connectivity[pull_vertex_id];

  var is_polyline_rl: bool = false; // whether polyline is going from right -> left in the connectivity buffer.
  var is_polyline_lr: bool = false; // whether polyline is going from left -> right in the connectivity buffer.
  var is_non_intersecting_vertex: bool = true;
  if (primitive_id > 0 && p_coord.x == 0)
  {
    is_polyline_rl = cell_ids[primitive_id - 1] == cell_ids[primitive_id];
  }
  else if (primitive_id < arrayLength(&cell_ids) - 1 && p_coord.x == 1)
  {
    is_polyline_lr = cell_ids[primitive_id + 1] == cell_ids[primitive_id];
  }
  if (is_polyline_lr || is_polyline_rl)
  {
    let p0_id = select(pull_vertex_id + 1, pull_vertex_id - 1, is_polyline_lr);
    let p1_id = pull_vertex_id;
    let p2_id = select(pull_vertex_id - 2, pull_vertex_id + 2, is_polyline_lr);

    var pos = p_coord;

    if (p_coord.x == 1)
    {
      pos = vec2(1.0 - p_coord.x, -p_coord.y);
    }

    let p0_point_id = connectivity[p0_id];
    let p1_point_id = connectivity[p1_id];
    let p2_point_id = connectivity[p2_id];

    let p0_MC = vec4<f32>(point_coordinates[3u * p0_point_id], point_coordinates[3u * p0_point_id + 1u], point_coordinates[3u * p0_point_id + 2u], 1);
    let p1_MC = vec4<f32>(point_coordinates[3u * p1_point_id], point_coordinates[3u * p1_point_id + 1u], point_coordinates[3u * p1_point_id + 2u], 1);
    let p2_MC = vec4<f32>(point_coordinates[3u * p2_point_id], point_coordinates[3u * p2_point_id + 1u], point_coordinates[3u * p2_point_id + 2u], 1);

    // transform to view and then to clip space.
    let p0_DC = model_view_projection * p0_MC;
    let p1_DC = model_view_projection * p1_MC;
    let p2_DC = model_view_projection * p2_MC;

    // transform to 2-D screen plane.
    let resolution = scene_transform.viewport.zw;
    let p0_screen = resolution * (0.5 * p0_DC.xy / p0_DC.w + 0.5);
    let p1_screen = resolution * (0.5 * p1_DC.xy / p1_DC.w + 0.5);
    let p2_screen = resolution * (0.5 * p2_DC.xy / p2_DC.w + 0.5);

    // Find the normal vector.
    let tangent = normalize(normalize(p2_screen - p1_screen) + normalize(p1_screen - p0_screen));
    let normal = vec2f(-tangent.y, tangent.x);

    // Find the vector perpendicular to p0_screen -> p1_screen.
    let p01 = p1_screen - p0_screen;
    let p21 = p1_screen - p2_screen;
    let p01_normal = normalize(vec2f(-p01.y, p01.x));

    // Determine the bend direction.
    let sigma = sign(dot(p01 + p21, normal));
    if (sign(pos.y) == sigma)
    {
      // This is an intersecting vertex. Adjust the position so that there's no overlap.
      let offset: vec2<f32> =  0.5 * width * -sigma * normal / dot(normal, p01_normal);
      if (length(offset) < min(length(p01), length(p21))) // clamp excessive offsets
      {
        let adjusted_pos: vec2<f32> = p1_screen + offset;
        output.position = vec4<f32>(p1_DC.w * ((2.0 * adjusted_pos) / resolution - 1.0), p1_DC.z, p1_DC.w);
        is_non_intersecting_vertex = false;
      }
    }
  }
  if (is_non_intersecting_vertex)
  {
    let p0_id: u32 = 2 * primitive_id;
    let p1_id = p0_id + 1;

    let p0_point_id: u32 = connectivity[p0_id];
    let p1_point_id: u32 = connectivity[p1_id];

    let p0_MC = vec4<f32>(point_coordinates[3u * p0_point_id], point_coordinates[3u * p0_point_id + 1u], point_coordinates[3u * p0_point_id + 2u], 1);
    let p1_MC = vec4<f32>(point_coordinates[3u * p1_point_id], point_coordinates[3u * p1_point_id + 1u], point_coordinates[3u * p1_point_id + 2u], 1);

    // transform to view and then to clip space.
    let p0_DC = model_view_projection * p0_MC;
    let p1_DC = model_view_projection * p1_MC;

    // transform to 2-D screen plane.
    let resolution = scene_transform.viewport.zw;
    let p0_screen = resolution * (0.5 * p0_DC.xy / p0_DC.w + 0.5);
    let p1_screen = resolution * (0.5 * p1_DC.xy / p1_DC.w + 0.5);

    // Expand the line segment into a quad by moving the vertices along X, and Y dimension
    // of the parametric space.
    let x_basis = normalize(p1_screen - p0_screen);
    let y_basis = vec2(-x_basis.y, x_basis.x);
    let adjusted_p1 = p0_screen + p_coord.x * x_basis + p_coord.y * y_basis * width;
    let adjusted_p2 = p1_screen + p_coord.x * x_basis + p_coord.y * y_basis * width;
    let p = mix(adjusted_p1, adjusted_p2, p_coord.x);

    // used to select the z, w coordinate.
    let p_DC = mix(p0_DC, p1_DC, p_coord.x);

    output.position = vec4(p_DC.w * ((2.0 * p) / resolution - 1.0), p_DC.z, p_DC.w);
  }
  output.dist_to_centerline = p_coord.y;
  output.point_id = point_id;)",
        /*all=*/true);
      break;

    case GFX_PIPELINE_LINES_MITER_JOIN_HOMOGENEOUS_CELL_SIZE:
      vtkWebGPURenderPipelineCache::Substitute(vss, "//VTK::Position::Impl",
        R"(var width: f32 = actor.render_options.line_width;
  if (width < 1.0)
  {
    // lines thinner than 1 pixel don't look good.
    width = 1.0;
  }
  let p_coord = TRIANGLE_VERTS[p_coord_id];

  let pull_vertex_id = select(2 * primitive_id, 2 * primitive_id + 1, p_coord.x == 1);
  let vertex_MC = vec4<f32>(point_coordinates[3u * connectivity[pull_vertex_id]],
    point_coordinates[3u * connectivity[pull_vertex_id] + 1u],
    point_coordinates[3u * connectivity[pull_vertex_id] + 2u], 1);

  // pull the point id
  let point_id = connectivity[pull_vertex_id];

  let p0_id: u32 = 2 * primitive_id;
  let p1_id = p0_id + 1;

  let p0_point_id: u32 = connectivity[p0_id];
  let p1_point_id: u32 = connectivity[p1_id];

  let p0_MC = vec4<f32>(point_coordinates[3u * p0_point_id], point_coordinates[3u * p0_point_id + 1u], point_coordinates[3u * p0_point_id + 2u], 1);
  let p1_MC = vec4<f32>(point_coordinates[3u * p1_point_id], point_coordinates[3u * p1_point_id + 1u], point_coordinates[3u * p1_point_id + 2u], 1);

  // transform to view and then to clip space.
  let p0_DC = model_view_projection * p0_MC;
  let p1_DC = model_view_projection * p1_MC;

  // transform to 2-D screen plane.
  let resolution = scene_transform.viewport.zw;
  let p0_screen = resolution * (0.5 * p0_DC.xy / p0_DC.w + 0.5);
  let p1_screen = resolution * (0.5 * p1_DC.xy / p1_DC.w + 0.5);

  // Expand the line segment into a quad by moving the vertices along X, and Y dimension
  // of the parametric space.
  let x_basis = normalize(p1_screen - p0_screen);
  let y_basis = vec2(-x_basis.y, x_basis.x);
  let adjusted_p1 = p0_screen + p_coord.x * x_basis + p_coord.y * y_basis * width;
  let adjusted_p2 = p1_screen + p_coord.x * x_basis + p_coord.y * y_basis * width;
  let p = mix(adjusted_p1, adjusted_p2, p_coord.x);

  // used to select the z, w coordinate.
  let p_DC = mix(p0_DC, p1_DC, p_coord.x);

  output.position = vec4(p_DC.w * ((2.0 * p) / resolution - 1.0), p_DC.z, p_DC.w);
  output.dist_to_centerline = p_coord.y;
  output.point_id = point_id;)",
        /*all=*/true);
      break;
    case GFX_PIPELINE_POINTS:
    case GFX_PIPELINE_POINTS_HOMOGENEOUS_CELL_SIZE:
    case GFX_PIPELINE_LINES:
    case GFX_PIPELINE_LINES_HOMOGENEOUS_CELL_SIZE:
    case GFX_PIPELINE_TRIANGLES:
    case GFX_PIPELINE_TRIANGLES_HOMOGENEOUS_CELL_SIZE:
      vtkWebGPURenderPipelineCache::Substitute(vss, "//VTK::Position::Impl",
        R"(// pull the point id
  let point_id = connectivity[pull_vertex_id];
  // pull the position for this vertex.
  let vertex_MC = vec4<f32>(point_coordinates[3u * point_id], point_coordinates[3u * point_id + 1u], point_coordinates[3u * point_id + 2u], 1);

      // NDC transforms
  output.position = model_view_projection * vertex_MC;
  output.point_id = point_id;)",
        /*all=*/true);
      break;
    case GFX_PIPELINE_NB_TYPES:
      break;
  }
  if (this->UsesIndexedTriangles(pipelineType, wgpuRenderer, wgpuActor))
  {
    vtkWebGPURenderPipelineCache::Substitute(vss, "let point_id = connectivity[pull_vertex_id];",
      "let point_id = vertex.vertex_id;", true);
  }
}

void vtkWebGPUPolyDataMapper::ReplaceVertexShaderClippingPlanes(
  GraphicsPipelineType vtkNotUsed(pipelineType), vtkWebGPURenderer* vtkNotUsed(wgpuRenderer),
  vtkWebGPUActor* vtkNotUsed(wgpuActor), std::string& vss)
{
  if (this->GetNumberOfClippingPlanes() == 0)
  {
    return;
  }
  vtkWebGPURenderPipelineCache::Substitute(vss, "//VTK::ClippingPlanes::Impl",
    R"(for (var i: u32 = 0u; i < clipping_planes.count && i < 3u; i++)
    {
      let plane_eq = clipping_planes.plane_equations[i];
      output.clip_dists_0[i % 3u] = dot(plane_eq, vertex_MC);
    }
    for (var i: u32 = 3u; i < clipping_planes.count; i++)
    {
      let plane_eq = clipping_planes.plane_equations[i];
      output.clip_dists_1[i % 3u] = dot(plane_eq, vertex_MC);
    })",
    /*all=*/true);
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper::ReplaceVertexShaderPositionVC(
  GraphicsPipelineType vtkNotUsed(pipelineType), vtkWebGPURenderer* vtkNotUsed(wgpuRenderer),
  vtkWebGPUActor* vtkNotUsed(wgpuActor), std::string& vss)
{
  vtkWebGPURenderPipelineCache::Substitute(vss, "//VTK::PositionVC::Impl",
    "output.position_VC = scene_transform.inverted_projection * output.position;",
    /*all=*/true);
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper::ReplaceVertexShaderPicking(
  GraphicsPipelineType vtkNotUsed(pipelineType), vtkWebGPURenderer* vtkNotUsed(wgpuRenderer),
  vtkWebGPUActor* vtkNotUsed(wgpuActor), std::string& vss)
{
  vtkWebGPURenderPipelineCache::Substitute(vss, "//VTK::Picking::Impl", R"(
    // Write indices
    output.cell_id = cell_id;
    output.prop_id = actor.color_options.id;
    output.composite_id = 0;
    output.process_id = 0;
    )",
    /*all=*/true);
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper::ReplaceVertexShaderColors(
  GraphicsPipelineType vtkNotUsed(pipelineType), vtkWebGPURenderer* vtkNotUsed(wgpuRenderer),
  vtkWebGPUActor* vtkNotUsed(wgpuActor), std::string& vss)
{
  if (this->HasPointAttributes[POINT_COLORS])
  {
    vtkWebGPURenderPipelineCache::Substitute(vss, "//VTK::Colors::Impl", R"(
      // Smooth shading
      output.color = vec4<f32>(
        point_colors[4u * point_id],
        point_colors[4u * point_id + 1u],
        point_colors[4u * point_id + 2u],
        point_colors[4u * point_id + 3u],
      );
      )",
      /*all=*/true);
  }
  else if (this->HasCellAttributes[CELL_COLORS])
  {
    vtkWebGPURenderPipelineCache::Substitute(vss, "//VTK::Colors::Impl", R"(
        // Flat shading
        output.color = vec4<f32>(
          cell_colors[4u * cell_id],
          cell_colors[4u * cell_id + 1u],
          cell_colors[4u * cell_id + 2u],
          cell_colors[4u * cell_id + 3u],
        );
      )",
      /*all=*/true);
  }
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper::ReplaceVertexShaderUVs(GraphicsPipelineType vtkNotUsed(pipelineType),
  vtkWebGPURenderer* vtkNotUsed(wgpuRenderer), vtkWebGPUActor* vtkNotUsed(wgpuActor),
  std::string& vss)
{
  std::stringstream codeStream;
  if (this->HasPointAttributes[POINT_UVS])
  {
    // Same operations as the OpenGL backend's tcMatrix, including the homogeneous divide.
    codeStream << R"(
      let uv_in = vec2<f32>(point_uvs[2u * point_id], point_uvs[2u * point_id + 1u]);
      let uv_transformed = actor.transform.texture_coordinate * vec4<f32>(uv_in, 0.0, 1.0);
      output.uv = uv_transformed.xy / uv_transformed.w;
    )";
  }
  if (this->HasPointAttributes[POINT_COLOR_UVS])
  {
    // Transformed too: vtkMapper makes it two component and OpenGL passes it through the matrix.
    codeStream << R"(
      let lut_uv_in = vec2<f32>(
        point_color_uvs[2u * point_id], point_color_uvs[2u * point_id + 1u]);
      let lut_uv_transformed = actor.transform.texture_coordinate * vec4<f32>(lut_uv_in, 0.0, 1.0);
      output.lut_uv = lut_uv_transformed.xy / lut_uv_transformed.w;
    )";
  }
  vtkWebGPURenderPipelineCache::Substitute(vss, "//VTK::UVs::Impl", codeStream.str(), /*all=*/true);
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper::ReplaceVertexShaderEdges(GraphicsPipelineType pipelineType,
  vtkWebGPURenderer* vtkNotUsed(wgpuRenderer), vtkWebGPUActor* vtkNotUsed(wgpuActor),
  std::string& vss)
{
  if (pipelineType == GFX_PIPELINE_TRIANGLES ||
    pipelineType == GFX_PIPELINE_TRIANGLES_HOMOGENEOUS_CELL_SIZE)
  {
    std::stringstream codeStream;
    if (this->HasBoundaryEdges())
    {
      codeStream << R"(let boundary_owner = boundary_topology[4u + cell_id];
  let boundary_range = boundary_topology[1] + 2u * boundary_owner;
  output.boundary = vec3<u32>(boundary_owner, boundary_topology[boundary_range],
    boundary_topology[boundary_range + 1u]);
  if (boundary_owner == 0u) {
)";
    }
    codeStream << R"(// Representation: VTK_SURFACE + Edge visibility turned on
  let representation = getRepresentation(actor.render_options.flags);
  let show_edges = getEdgeVisibility(actor.render_options.flags);
  if (representation == VTK_SURFACE && show_edges && actor.render_options.edge_opacity > 0.0)
  {
    let i0 = primitive_id * 3u;
    let p0_point_id = connectivity[i0];
    let p1_point_id = connectivity[i0 + 1u];
    let p2_point_id = connectivity[i0 + 2u];

    let p0_MC = vec4<f32>(point_coordinates[3u * p0_point_id], point_coordinates[3u * p0_point_id + 1u], point_coordinates[3u * p0_point_id + 2u], 1);
    let p1_MC = vec4<f32>(point_coordinates[3u * p1_point_id], point_coordinates[3u * p1_point_id + 1u], point_coordinates[3u * p1_point_id + 2u], 1);
    let p2_MC = vec4<f32>(point_coordinates[3u * p2_point_id], point_coordinates[3u * p2_point_id + 1u], point_coordinates[3u * p2_point_id + 2u], 1);

    let p0_3D_DC: vec4<f32> = model_view_projection * p0_MC;
    let p1_3D_DC: vec4<f32> = model_view_projection * p1_MC;
    let p2_3D_DC: vec4<f32> = model_view_projection * p2_MC;
    let p0_DC: vec2<f32> = p0_3D_DC.xy / p0_3D_DC.w;
    let p1_DC: vec2<f32> = p1_3D_DC.xy / p1_3D_DC.w;
    let p2_DC: vec2<f32> = p2_3D_DC.xy / p2_3D_DC.w;
    let use_vertex_id: u32 = pull_vertex_id % 3u;
    let scale = scene_transform.viewport.zw * 0.5;)";
    if (pipelineType == GFX_PIPELINE_TRIANGLES_HOMOGENEOUS_CELL_SIZE)
    {
      codeStream << R"(
    let edge_value: f32 = -1.0;)";
    }
    else
    {
      codeStream << R"(
    let edge_value: f32 = edge_array[primitive_id];)";
    }
    codeStream << R"(
    if use_vertex_id == 0u {
      let v10 = scale * (p1_DC - p0_DC);
      let v20 = scale * (p2_DC - p0_DC) ;
      let area0: f32 = abs(v10.x * v20.y - v10.y * v20.x);
      let h0: f32 = area0 / length(v10 - v20);
      output.edge_dists = vec3<f32>(h0 * p0_3D_DC.w, 0.0, 0.0);
    } else if use_vertex_id == 1u {
      let v01 = scale * (p0_DC - p1_DC);
      let v21 = scale * (p2_DC - p1_DC) ;
      let area1: f32 = abs(v01.x * v21.y - v01.y * v21.x);
      let h1: f32 = area1 / length(v01 - v21);
      output.edge_dists = vec3<f32>(0.0, h1 * p1_3D_DC.w, 0.0);
    } else if use_vertex_id == 2u {
      let v02 = scale * (p0_DC - p2_DC);
      let v12 = scale * (p1_DC - p2_DC) ;
      let area2: f32 = abs(v02.x * v12.y - v02.y * v12.x);
      let h2: f32 = area2 / length(v02 - v12);
      output.edge_dists = vec3<f32>(0.0, 0.0, h2 * p2_3D_DC.w);
    }
    output.hide_edge = edge_value;
  })";
    if (this->HasBoundaryEdges())
    {
      codeStream << "\n}\n";
    }
    vtkWebGPURenderPipelineCache::Substitute(
      vss, "//VTK::Edges::Impl", codeStream.str(), /*all=*/true);
  }
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper::ReplaceVertexShaderNormals(GraphicsPipelineType pipelineType,
  vtkWebGPURenderer* vtkNotUsed(wgpuRenderer), vtkWebGPUActor* vtkNotUsed(wgpuActor),
  std::string& vss)
{
  if (this->HasPointAttributes[POINT_NORMALS])
  {
    vtkWebGPURenderPipelineCache::Substitute(vss, "//VTK::Normals::Impl",
      R"(// pull normal of this vertex from cell normals
  let normal_MC = vec3f(point_normals[3u * point_id], point_normals[3u * point_id + 1u], point_normals[3u * point_id + 2u]);
  output.normal_VC = normal_model_view * normal_MC;)",
      /*all=*/true);
  }
  else if (this->HasCellAttributes[CELL_NORMALS])
  {
    vtkWebGPURenderPipelineCache::Substitute(vss, "//VTK::Normals::Impl",
      R"(// this if is after cell normals, so that when both are available, point normals are used.
  // pull normal of this vertex from point normals
  let normal_MC = vec3f(cell_normals[3u * cell_id], cell_normals[3u * cell_id + 1u], cell_normals[3u * cell_id + 2u]);
  output.normal_VC = normal_model_view * normal_MC;)",
      /*all=*/true);
  }
  else
  {
    switch (pipelineType)
    {
      case GFX_PIPELINE_POINTS:
      case GFX_PIPELINE_POINTS_HOMOGENEOUS_CELL_SIZE:
      case GFX_PIPELINE_POINTS_SHAPED:
      case GFX_PIPELINE_POINTS_SHAPED_HOMOGENEOUS_CELL_SIZE:
      case GFX_PIPELINE_LINES:
      case GFX_PIPELINE_LINES_HOMOGENEOUS_CELL_SIZE:
      case GFX_PIPELINE_LINES_THICK:
      case GFX_PIPELINE_LINES_THICK_HOMOGENEOUS_CELL_SIZE:
      case GFX_PIPELINE_LINES_ROUND_CAP_ROUND_JOIN:
      case GFX_PIPELINE_LINES_ROUND_CAP_ROUND_JOIN_HOMOGENEOUS_CELL_SIZE:
      case GFX_PIPELINE_LINES_MITER_JOIN:
      case GFX_PIPELINE_LINES_MITER_JOIN_HOMOGENEOUS_CELL_SIZE:
        vtkWebGPURenderPipelineCache::Substitute(vss, "//VTK::Normals::Impl",
          "output.normal_VC = vec3<f32>(0.0, 0.0, 1.0);",
          /*all=*/true);
        break;
      case GFX_PIPELINE_TRIANGLES:
      case GFX_PIPELINE_TRIANGLES_HOMOGENEOUS_CELL_SIZE:
        vtkWebGPURenderPipelineCache::Substitute(vss, "//VTK::Normals::Impl",
          R"(let next_id: u32 = (pull_vertex_id + 1u) % 3u;
  let prev_id: u32 = (pull_vertex_id + 2u) % 3u;
  let next_point_id = connectivity[primitive_id * 3u + next_id];
  let prev_point_id = connectivity[primitive_id * 3u + prev_id];
  let next_MC = vec3f(point_coordinates[3u * next_point_id], point_coordinates[3u * next_point_id + 1u], point_coordinates[3u * next_point_id + 2u]);
  let prev_MC = vec3f(point_coordinates[3u * prev_point_id], point_coordinates[3u * prev_point_id + 1u], point_coordinates[3u * prev_point_id + 2u]);
  let normal_MC = computeFaceNormal(vertex_MC.xyz, next_MC, prev_MC);
  output.normal_VC = normal_model_view * normal_MC;)",
          /*all=*/true);
        break;
      case GFX_PIPELINE_NB_TYPES:
        break;
    }
  }
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper::ReplaceVertexShaderTangents(
  GraphicsPipelineType vtkNotUsed(pipelineType), vtkWebGPURenderer* vtkNotUsed(wgpuRenderer),
  vtkWebGPUActor* vtkNotUsed(wgpuActor), std::string& vss)
{
  if (this->HasPointAttributes[POINT_TANGENTS])
  {
    vtkWebGPURenderPipelineCache::Substitute(vss, "//VTK::Tangents::Impl",
      R"(let tangent_MC = vec3f(point_tangents[3u * point_id], point_tangents[3u * point_id + 1u], point_tangents[3u * point_id + 2u]);
  output.tangent_VC = normal_model_view * tangent_MC;)",
      /*all=*/true);
  }
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper::ReplaceVertexShaderMainEnd(
  GraphicsPipelineType vtkNotUsed(pipelineType), vtkWebGPURenderer* vtkNotUsed(wgpuRenderer),
  vtkWebGPUActor* vtkNotUsed(wgpuActor), std::string& vss)
{
  vtkWebGPURenderPipelineCache::Substitute(vss, "//VTK::VertexMain::End", R"( return output;
})",
    /*all=*/true);
}

//------------------------------------------------------------------------------
bool vtkWebGPUPolyDataMapper::UsesDeepFramebuffer(
  vtkWebGPURenderer* wgpuRenderer, vtkWebGPUActor* wgpuActor)
{
  if (wgpuRenderer == nullptr || wgpuActor == nullptr)
  {
    return false;
  }
  if (wgpuRenderer->GetSelector() != nullptr)
  {
    return false;
  }
  return wgpuRenderer->GetUseDeepFramebufferTransparency() &&
    wgpuActor->HasTranslucentPolygonalGeometry();
}

bool vtkWebGPUPolyDataMapper::ShouldRecordDrawCommands(
  vtkWebGPURenderer* wgpuRenderer, vtkWebGPUActor* wgpuActor)
{
  if (wgpuRenderer != nullptr && wgpuRenderer->GetSelector() != nullptr && wgpuActor != nullptr &&
    !wgpuActor->GetPickable())
  {
    return false;
  }
  // The pipelines of the shadow maps write depth even for an actor that the frame draws into the
  // deep framebuffer, whose opaque blocks are drawn into the opaque maps.
  if (!vtkWebGPUPolyDataMapper::UsesDeepFramebuffer(wgpuRenderer, wgpuActor) ||
    wgpuRenderer->DrawingShadowMap != vtkWebGPURenderer::ShadowMapPass::None)
  {
    return true;
  }
  return wgpuRenderer->GetRecordingTranslucentPass();
}

bool vtkWebGPUPolyDataMapper::IsSelectingPoints(vtkWebGPURenderer* wgpuRenderer)
{
  if (wgpuRenderer == nullptr)
  {
    return false;
  }
  auto* selector = wgpuRenderer->GetSelector();
  return selector != nullptr &&
    selector->GetFieldAssociation() == vtkDataObject::FIELD_ASSOCIATION_POINTS;
}

//------------------------------------------------------------------------------
bool vtkWebGPUPolyDataMapper::UsesIndexedTriangles(
  GraphicsPipelineType pipelineType, vtkWebGPURenderer* wgpuRenderer, vtkWebGPUActor* wgpuActor)
{
  if (pipelineType != GFX_PIPELINE_TRIANGLES_HOMOGENEOUS_CELL_SIZE ||
    this->BuildingPointSelectionDepthPass || this->SelectingPoints ||
    !this->HasPointAttributes[POINT_NORMALS] || this->HasCellAttributes[CELL_NORMALS] ||
    this->HasCellAttributes[CELL_COLORS] || this->GetNumberOfClippingPlanes() != 0 ||
    wgpuRenderer == nullptr || wgpuActor == nullptr || wgpuRenderer->GetSelector() != nullptr)
  {
    return false;
  }
  auto* property = wgpuActor->GetProperty();
  if (property->GetRepresentation() != VTK_SURFACE || property->GetEdgeVisibility() ||
    property->GetVertexVisibility() || wgpuActor->HasTranslucentPolygonalGeometry())
  {
    return false;
  }
  // The Slang shaders pull every vertex through the connectivity buffer.
  if (vtkWebGPUSlangInternals::IsRequested(vtkWebGPUSlangInternals::GetSlangProperty(wgpuActor)))
  {
    return false;
  }
  auto* window = vtkWebGPURenderWindow::SafeDownCast(wgpuRenderer->GetRenderWindow());
  return window != nullptr && window->GetDevice() != nullptr &&
    wgpuDeviceHasFeature(window->GetDevice(), WGPUFeatureName_PrimitiveIndex);
}

//------------------------------------------------------------------------------
bool vtkWebGPUPolyDataMapper::UsesFragmentDepth(
  GraphicsPipelineType pipelineType, vtkWebGPURenderer* wgpuRenderer, vtkWebGPUActor* wgpuActor)
{
  // Shaped points change depth for sphere shading, and the point-selection depth
  // pass applies a bias. Deep-framebuffer shaders also need the fragment depth
  // when appending their nodes. Keep the existing depth path for these draws.
  return (pipelineType != GFX_PIPELINE_TRIANGLES &&
           pipelineType != GFX_PIPELINE_TRIANGLES_HOMOGENEOUS_CELL_SIZE) ||
    this->BuildingPointSelectionDepthPass ||
    vtkMapper::GetResolveCoincidentTopology() != VTK_RESOLVE_OFF ||
    this->BuildsDeepFramebufferShaders(wgpuRenderer, wgpuActor);
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper::ReplaceFragmentShaderOutputDef(GraphicsPipelineType pipelineType,
  vtkWebGPURenderer* wgpuRenderer, vtkWebGPUActor* wgpuActor, std::string& fss)
{
  // Avoid exporting an unchanged depth for ordinary triangles. Besides the
  // unnecessary shader work, a fragment-depth output can restrict early depth tests.
  std::string outputDef = R"(struct FragmentOutput
{)";
  if (this->UsesFragmentDepth(pipelineType, wgpuRenderer, wgpuActor))
  {
    outputDef += "\n  @builtin(frag_depth) frag_depth: f32,";
  }
  outputDef += R"(
  @location(0) color: vec4<f32>,
  @location(1) ids: vec4<u32>, // {cell, prop, composite, process}Id
};)";
  if (this->BuildsDeepFramebufferShaders(wgpuRenderer, wgpuActor))
  {
    outputDef += R"(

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

@group(0) @binding(2) var<storage, read_write> abufferHeads: array<atomic<u32>>;
@group(0) @binding(3) var<storage, read_write> abufferNodes: array<FragmentNode>;
@group(0) @binding(4) var<storage, read_write> abufferCounter: array<atomic<u32>>;

const ABUFFER_END: u32 = 0xFFFFFFFFu;)";
  }
  vtkWebGPURenderPipelineCache::Substitute(
    fss, "//VTK::FragmentOutput::Def", outputDef, /*all=*/true);
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper::ReplaceFragmentShaderMainStart(GraphicsPipelineType pipelineType,
  vtkWebGPURenderer* wgpuRenderer, vtkWebGPUActor* wgpuActor, std::string& fss)
{
  const std::string depthInitialization =
    this->UsesFragmentDepth(pipelineType, wgpuRenderer, wgpuActor)
    ? "\n  output.frag_depth = vertex.position.z;"
    : "";
  const bool indexedTriangles = this->UsesIndexedTriangles(pipelineType, wgpuRenderer, wgpuActor);
  const std::string primitiveIndexInput =
    indexedTriangles ? "  @builtin(primitive_index) primitive_id: u32,\n" : "";
  if (indexedTriangles)
  {
    fss.insert(0, "enable primitive_index;\n");
  }
  const std::string basicCode = R"(@fragment
fn fragmentMain(
  vertex: VertexOutput) -> FragmentOutput {
  var output: FragmentOutput;)" +
    depthInitialization + R"(
  var color_options = actor.color_options;)";
  const std::string frontFacingCode = "@fragment\nfn fragmentMain(\n" + primitiveIndexInput +
    R"(  @builtin(front_facing) is_front_facing: bool,
  vertex: VertexOutput) -> FragmentOutput {
  var output: FragmentOutput;)" +
    depthInitialization + R"(
  var color_options = actor.color_options;)";

  switch (pipelineType)
  {
    case GFX_PIPELINE_POINTS:
    case GFX_PIPELINE_POINTS_HOMOGENEOUS_CELL_SIZE:
      vtkWebGPURenderPipelineCache::Substitute(
        fss, "//VTK::FragmentMain::Start", basicCode, /*all=*/true);
      break;
    case GFX_PIPELINE_POINTS_SHAPED:
    case GFX_PIPELINE_POINTS_SHAPED_HOMOGENEOUS_CELL_SIZE:
      vtkWebGPURenderPipelineCache::Substitute(
        fss, "//VTK::FragmentMain::Start", frontFacingCode, /*all=*/true);
      break;
    case GFX_PIPELINE_LINES:
    case GFX_PIPELINE_LINES_HOMOGENEOUS_CELL_SIZE:
      vtkWebGPURenderPipelineCache::Substitute(
        fss, "//VTK::FragmentMain::Start", basicCode, /*all=*/true);
      break;
    case GFX_PIPELINE_LINES_THICK:
    case GFX_PIPELINE_LINES_THICK_HOMOGENEOUS_CELL_SIZE:
    case GFX_PIPELINE_LINES_ROUND_CAP_ROUND_JOIN:
    case GFX_PIPELINE_LINES_ROUND_CAP_ROUND_JOIN_HOMOGENEOUS_CELL_SIZE:
    case GFX_PIPELINE_LINES_MITER_JOIN:
    case GFX_PIPELINE_LINES_MITER_JOIN_HOMOGENEOUS_CELL_SIZE:
      vtkWebGPURenderPipelineCache::Substitute(
        fss, "//VTK::FragmentMain::Start", frontFacingCode, /*all=*/true);
      break;
    case GFX_PIPELINE_TRIANGLES:
    case GFX_PIPELINE_TRIANGLES_HOMOGENEOUS_CELL_SIZE:
    {
      std::string code = frontFacingCode;
      if (!this->HasPointAttributes[POINT_COLORS] && !this->HasCellAttributes[CELL_COLORS] &&
        !this->HasPointAttributes[POINT_COLOR_UVS])
      {
        code += R"(
  if (!is_front_facing && hasBackfaceProperty(actor.render_options.flags_2))
  {
    color_options = actor.backface_color_options;
  })";
      }
      vtkWebGPURenderPipelineCache::Substitute(
        fss, "//VTK::FragmentMain::Start", code, /*all=*/true);
      break;
    }
    case GFX_PIPELINE_NB_TYPES:
      break;
  }
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper::ReplaceFragmentShaderClippingPlanes(
  GraphicsPipelineType vtkNotUsed(pipelineType), vtkWebGPURenderer* vtkNotUsed(wgpuRenderer),
  vtkWebGPUActor* vtkNotUsed(wgpuActor), std::string& fss)
{
  if (this->GetNumberOfClippingPlanes() == 0)
  {
    return;
  }
  vtkWebGPURenderPipelineCache::Substitute(fss, "//VTK::ClippingPlanes::Impl",
    R"(for (var i: u32 = 0u; i < clipping_planes.count && i < 3u; i++)
    {
      if (vertex.clip_dists_0[i % 3u] < 0)
      {
        discard;
      }
    }
    for (var i: u32 = 3u; i < clipping_planes.count; i++)
    {
      if (vertex.clip_dists_1[i % 3u] < 0)
      {
        discard;
      }
    })",
    /*all=*/true);
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper::ReplaceFragmentShaderColors(GraphicsPipelineType pipelineType,
  vtkWebGPURenderer* vtkNotUsed(wgpuRenderer), vtkWebGPUActor* wgpuActor, std::string& fss)
{
  std::string basicColorFSImpl = R"(var ambient_color: vec3<f32> = vec3<f32>(0., 0., 0.);
  var diffuse_color: vec3<f32> = vec3<f32>(0., 0., 0.);
  var specular_color: vec3<f32> = vec3<f32>(0., 0., 0.);
  var opacity: f32;
  ambient_color = color_options.ambient_color;
  diffuse_color = color_options.diffuse_color;
  opacity = 1.0;
  )";
  if (this->HasPointAttributes[POINT_COLORS] || this->HasCellAttributes[CELL_COLORS])
  {
    basicColorFSImpl += R"(
  ambient_color = vertex.color.rgb;
  diffuse_color = vertex.color.rgb;
  opacity = vertex.color.a;
)";
  }
  else if (this->HasPointAttributes[POINT_COLOR_UVS])
  {
    if (this->ColorTextureHostResource != nullptr)
    {
      if (this->ColorTextureHostResource->GetDeviceResource() != nullptr)
      {
        basicColorFSImpl += R"(
  let lut_tex_color: vec4<f32> = textureSample(point_color_texture, point_color_sampler, vertex.lut_uv);
  ambient_color = lut_tex_color.rgb;
  diffuse_color = lut_tex_color.rgb;
  opacity = opacity * lut_tex_color.a;
)";
      }
    }
  }

  if (this->HasPointAttributes[POINT_UVS])
  {
    if (auto* wgpuTexture = vtkWebGPUActorInternals::GetActorTexture(wgpuActor))
    {
      if (wgpuTexture->GetDeviceResource() != nullptr)
      {
        basicColorFSImpl += R"(
  var actor_tex_color: vec4<f32> = textureSample(actor_texture, actor_texture_sampler, vertex.uv);
)";
        if (pipelineType == GFX_PIPELINE_TRIANGLES ||
          pipelineType == GFX_PIPELINE_TRIANGLES_HOMOGENEOUS_CELL_SIZE)
        {
          // ReplaceFragmentShaderMainStart declares is_front_facing for triangle pipelines.
          // Sample before branching so texture derivatives remain in uniform control flow.
          basicColorFSImpl += R"(
  if (!is_front_facing && !showTexturesOnBackface(actor.render_options.flags_2))
  {
    actor_tex_color = vec4<f32>(1.0);
  }
)";
        }
        basicColorFSImpl += R"(
  ambient_color = ambient_color * actor_tex_color.rgb;
  diffuse_color = diffuse_color * actor_tex_color.rgb;
  opacity = opacity * actor_tex_color.a;
)";
      }
    }
  }
  switch (pipelineType)
  {
    case GFX_PIPELINE_POINTS:
    case GFX_PIPELINE_POINTS_HOMOGENEOUS_CELL_SIZE:
    case GFX_PIPELINE_POINTS_SHAPED:
    case GFX_PIPELINE_POINTS_SHAPED_HOMOGENEOUS_CELL_SIZE:
      vtkWebGPURenderPipelineCache::Substitute(fss, "//VTK::Colors::Impl",
        basicColorFSImpl +
          R"(// Colors are acquired either from a global per-actor color, or from per-vertex colors, or from cell colors.
  let show_vertices = getVertexVisibility(actor.render_options.flags);
  if (show_vertices)
  {
    // use vertex color instead of point scalar colors when drawing vertices.
    ambient_color = color_options.vertex_color;
    diffuse_color = color_options.vertex_color;
    opacity = 1.0;
  })",
        /*all=*/true);
      break;
    case GFX_PIPELINE_LINES:
    case GFX_PIPELINE_LINES_HOMOGENEOUS_CELL_SIZE:
    case GFX_PIPELINE_LINES_THICK:
    case GFX_PIPELINE_LINES_THICK_HOMOGENEOUS_CELL_SIZE:
    case GFX_PIPELINE_LINES_ROUND_CAP_ROUND_JOIN:
    case GFX_PIPELINE_LINES_ROUND_CAP_ROUND_JOIN_HOMOGENEOUS_CELL_SIZE:
    case GFX_PIPELINE_LINES_MITER_JOIN:
    case GFX_PIPELINE_LINES_MITER_JOIN_HOMOGENEOUS_CELL_SIZE:
    case GFX_PIPELINE_TRIANGLES:
    case GFX_PIPELINE_TRIANGLES_HOMOGENEOUS_CELL_SIZE:
      vtkWebGPURenderPipelineCache::Substitute(fss, "//VTK::Colors::Impl", basicColorFSImpl,
        /*all=*/true);
      break;
    case GFX_PIPELINE_NB_TYPES:
      break;
  }
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper::ReplaceFragmentShaderNormals(GraphicsPipelineType pipelineType,
  vtkWebGPURenderer* vtkNotUsed(wgpuRenderer), vtkWebGPUActor* vtkNotUsed(wgpuActor),
  std::string& fss)
{
  switch (pipelineType)
  {
    case GFX_PIPELINE_POINTS:
    case GFX_PIPELINE_POINTS_HOMOGENEOUS_CELL_SIZE:
      vtkWebGPURenderPipelineCache::Substitute(fss, "//VTK::Normals::Impl",
        "var normal_VC: vec3<f32> = normalize(vertex.normal_VC);",
        /*all=*/true);
      break;
    case GFX_PIPELINE_POINTS_SHAPED:
    case GFX_PIPELINE_POINTS_SHAPED_HOMOGENEOUS_CELL_SIZE:
      vtkWebGPURenderPipelineCache::Substitute(fss, "//VTK::Normals::Impl",
        R"(let d = length(vertex.p_coord); // distance of fragment from the input vertex.
  let shape = getPoint2DShape(actor.render_options.flags);
  let draw_spheres = getRenderPointsAsSpheres(actor.render_options.flags);
  if (((shape == POINT_2D_ROUND) || draw_spheres) && (d > 1))
  {
    discard;
  }

  let point_size = clamp(actor.render_options.point_size, 1.0f, 100000.0f);
  var normal_VC = normalize(vertex.normal_VC);
  if (draw_spheres)
  {
    if (d > 1)
    {
      discard;
    }
    normal_VC = normalize(vec3f(vertex.p_coord, 1));
    normal_VC.z = sqrt(1.0f - d * d);
    // Pushes the fragment in order to fake a sphere.
    // See Rendering/OpenGL2/PixelsToZBufferConversion.txt for the math behind this. Note that,
    // that document assumes the conventions for depth buffer in OpenGL,
    // where, the z-buffer spans [-1, 1]. In WebGPU, the depth buffer spans [0, 1].
    let r = point_size / (scene_transform.viewport.z * scene_transform.projection[0][0]);
    if (getUseParallelProjection(scene_transform.flags))
    {
      let s = scene_transform.projection[2][2];
      output.frag_depth = vertex.position.z + normal_VC.z * r * s;
    }
    else
    {
      let s = -scene_transform.projection[2][2];
      output.frag_depth = (s - vertex.position.z) / (normal_VC.z * r - 1.0) + s;
    }
  }
  else
  {
    output.frag_depth = vertex.position.z;
  })",
        /*all=*/true);
      break;
    case GFX_PIPELINE_LINES:
    case GFX_PIPELINE_LINES_HOMOGENEOUS_CELL_SIZE:
      vtkWebGPURenderPipelineCache::Substitute(fss, "//VTK::Normals::Impl",
        "var normal_VC: vec3<f32> = normalize(vertex.normal_VC);",
        /*all=*/true);
      break;
    case GFX_PIPELINE_LINES_THICK:
    case GFX_PIPELINE_LINES_THICK_HOMOGENEOUS_CELL_SIZE:
    case GFX_PIPELINE_LINES_ROUND_CAP_ROUND_JOIN:
    case GFX_PIPELINE_LINES_ROUND_CAP_ROUND_JOIN_HOMOGENEOUS_CELL_SIZE:
    case GFX_PIPELINE_LINES_MITER_JOIN:
    case GFX_PIPELINE_LINES_MITER_JOIN_HOMOGENEOUS_CELL_SIZE:
      vtkWebGPURenderPipelineCache::Substitute(fss, "//VTK::Normals::Impl",
        R"(let dist_to_centerline = abs(vertex.dist_to_centerline);
  // adjust z component of normal in order to emulate a tube if necessary.
  var normal_VC: vec3<f32> = normalize(vertex.normal_VC);
  let draw_tubes = getRenderLinesAsTubes(actor.render_options.flags);
  if (draw_tubes)
  {
    normal_VC.z = 1.0 - 2.0 * dist_to_centerline;
  }
  else
  {
    if (normal_VC.z < 0.0)
    {
      normal_VC = -vertex.normal_VC;
      normal_VC = normalize(normal_VC);
    }
  })",
        /*all=*/true);
      break;

    case GFX_PIPELINE_TRIANGLES:
    case GFX_PIPELINE_TRIANGLES_HOMOGENEOUS_CELL_SIZE:
      if (this->HasPointAttributes[POINT_NORMALS] || this->HasCellAttributes[CELL_NORMALS])
      {
        // A back face's normal points the other way, as in vtkOpenGLPolyDataMapper.
        vtkWebGPURenderPipelineCache::Substitute(fss, "//VTK::Normals::Impl",
          R"(var normal_VC: vec3<f32> = normalize(vertex.normal_VC);
  if !is_front_facing
  {
    normal_VC = -normal_VC;
  })",
          /*all=*/true);
      }
      else
      {
        // A normal computed from the triangle's points faces the eye, as in
        // vtkOpenGLPolyDataMapper. Whether the triangle is a front face says nothing
        // about it: a transform that mirrors turns the front faces into back faces.
        vtkWebGPURenderPipelineCache::Substitute(fss, "//VTK::Normals::Impl",
          R"(var normal_VC: vec3<f32> = normalize(vertex.normal_VC);
  if getUseParallelProjection(scene_transform.flags)
  {
    if normal_VC.z < 0.0
    {
      normal_VC = -normal_VC;
    }
  }
  else if dot(normal_VC, vertex.position_VC.xyz) > 0.0
  {
    normal_VC = -normal_VC;
  })",
          /*all=*/true);
      }
      break;
    case GFX_PIPELINE_NB_TYPES:
      break;
  }
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper::ReplaceFragmentShaderEdges(GraphicsPipelineType pipelineType,
  vtkWebGPURenderer* vtkNotUsed(wgpuRenderer), vtkWebGPUActor* vtkNotUsed(wgpuActor),
  std::string& fss)
{
  if (pipelineType == GFX_PIPELINE_TRIANGLES ||
    pipelineType == GFX_PIPELINE_TRIANGLES_HOMOGENEOUS_CELL_SIZE)
  {
    vtkWebGPURenderPipelineCache::Substitute(fss, "//VTK::Edges::Impl",
      R"(// Representation: VTK_SURFACE with edge visibility turned on.
  var unlit_edge_weight: f32 = 0.0;
  let representation = getRepresentation(actor.render_options.flags);
  let show_edges = getEdgeVisibility(actor.render_options.flags);
  if (representation == VTK_SURFACE && show_edges && actor.render_options.edge_opacity > 0.0)
  {
    let use_line_width_for_edge_thickness = getUseLineWidthForEdgeThickness(actor.render_options.flags);
    let line_width: f32 = select(actor.render_options.edge_width, actor.render_options.line_width, use_line_width_for_edge_thickness);
    // Undo perspective correction.
    let dists = vertex.edge_dists.xyz * vertex.position.w;
    var d: f32 = 0.0;
    // Compute the shortest distance to a *boundary* edge of the polygon. The
    // hide_edge value encodes which of this triangle's three edges are real
    // polygon boundary edges (as opposed to internal triangulation diagonals
    // that must not be drawn). Encoding:
    //   value < 0      : all three edges are boundary (used by the already-
    //                    triangulated homogeneous path which writes -1).
    //   value >= 0     : 3-bit mask, bit0=edge(v0,v1), bit1=edge(v1,v2),
    //                    bit2=edge(v2,v0). dists[0] is the distance to edge
    //                    (v1,v2), dists[1] to edge (v2,v0), dists[2] to edge
    //                    (v0,v1); so bit0->dists[2], bit1->dists[0], bit2->dists[1].
    // d is the min distance over the visible (boundary) edges; a large value
    // when no edge is boundary so nothing is drawn.
    //VTK::BoundaryEdges::Distance
    if vertex.hide_edge < 0.0
    {
      d = min(dists[0], min(dists[1], dists[2]));
    }
    else
    {
      let mask: u32 = u32(vertex.hide_edge + 0.5);
      var dmin: f32 = 3.4e38;
      if ((mask & 1u) != 0u) { dmin = min(dmin, dists[2]); }
      if ((mask & 2u) != 0u) { dmin = min(dmin, dists[0]); }
      if ((mask & 4u) != 0u) { dmin = min(dmin, dists[1]); }
      d = dmin;
    }
    let half_line_width: f32 = 0.5 * line_width;
    let coverage = clamp(half_line_width + 0.5 - d, 0.0, 1.0);
    let edge_weight = coverage * actor.render_options.edge_opacity;
    // The screen direction away from the nearest edge. Framebuffer y points down, view y up.
    let edge_gradient = vec2<f32>(dpdx(d), -dpdy(d));

    let draw_tubes = getRenderLinesAsTubes(actor.render_options.flags) &&
      isLightingEnabled(actor.render_options.flags_2) && scene_lights.count > 0u;
    if (draw_tubes)
    {
      diffuse_color = mix(diffuse_color, actor.color_options.edge_color, edge_weight);
      ambient_color = mix(ambient_color, actor.color_options.edge_color, edge_weight);
      // Turn the normal around a tube that lies along the edge, as vtkOpenGLPolyDataMapper does:
      // from the surface normal at the middle of the edge to the direction away from the edge at
      // the side of the tube.
      let away = cross(normal_VC, cross(vec3<f32>(edge_gradient, 0.0), normal_VC));
      // An edge without a width has no tube. The gradient is huge where a neighboring pixel found
      // no edge, and says nothing about the direction then.
      let away_squared = dot(away, away);
      if (half_line_width > 0.0 && coverage > 0.0 && away_squared > 0.0 && away_squared < 1e30)
      {
        let tube_normal = normalize(away);
        var r = d / half_line_width;
        // Part of a real tube hides itself as the surface turns away from the eye.
        let a = tube_normal.z;
        r = 0.5 * r + 0.5 * (r + a) / (1.0 + abs(a));
        let len_z = sqrt(clamp(1.0 - r * r, 0.0, 1.0));
        normal_VC = mix(normal_VC, normalize(r * tube_normal + len_z * normal_VC), coverage);
      }
    }
    else
    {
      // Ordinary edges use their specified color independently of surface lighting.
      unlit_edge_weight = edge_weight;
    }
  })",
      /*all=*/true);
    if (this->HasBoundaryEdges())
    {
      vtkWebGPURenderPipelineCache::Substitute(fss, "//VTK::BoundaryEdges::Distance",
        "if (vertex.boundary.x != 0u) {\n"
        "  d = boundary_distance(vertex.position.xy, vertex.boundary, is_front_facing);\n"
        "} else ",
        /*all=*/true);
    }
    vtkWebGPURenderPipelineCache::Substitute(fss, "//VTK::Edges::Color",
      R"(output.color = vec4<f32>(
    mix(output.color.rgb, actor.color_options.edge_color, unlit_edge_weight), output.color.a);)",
      /*all=*/true);
  }
}

//------------------------------------------------------------------------------
const char* vtkWebGPUPolyDataMapper::GetPrimitiveLightingCondition(
  GraphicsPipelineType pipelineType, vtkProperty* property) const
{
  if (this->HasPointAttributes[POINT_NORMALS] && property->GetInterpolation() != VTK_FLAT)
  {
    return "true";
  }

  // Both shaders compute their own normals for spheres and tubes. Read the actor uniform so
  // toggling either property also works when the renderer reuses the same pipeline.
  switch (pipelineType)
  {
    case GFX_PIPELINE_POINTS_SHAPED:
    case GFX_PIPELINE_POINTS_SHAPED_HOMOGENEOUS_CELL_SIZE:
      return "getRenderPointsAsSpheres(actor.render_options.flags)";
    case GFX_PIPELINE_LINES_THICK:
    case GFX_PIPELINE_LINES_THICK_HOMOGENEOUS_CELL_SIZE:
    case GFX_PIPELINE_LINES_ROUND_CAP_ROUND_JOIN:
    case GFX_PIPELINE_LINES_ROUND_CAP_ROUND_JOIN_HOMOGENEOUS_CELL_SIZE:
    case GFX_PIPELINE_LINES_MITER_JOIN:
    case GFX_PIPELINE_LINES_MITER_JOIN_HOMOGENEOUS_CELL_SIZE:
      return "getRenderLinesAsTubes(actor.render_options.flags)";
    case GFX_PIPELINE_TRIANGLES:
    case GFX_PIPELINE_TRIANGLES_HOMOGENEOUS_CELL_SIZE:
      return property->GetRepresentation() == VTK_SURFACE ? "true" : "false";
    default:
      return "false";
  }
}

//------------------------------------------------------------------------------
bool vtkWebGPUPolyDataMapper::SamplesActorTexture(vtkWebGPUActor* actor) const
{
  // As ReplaceFragmentShaderColors().
  vtkWebGPUTexture* texture = vtkWebGPUActorInternals::GetActorTexture(actor);
  return this->HasPointAttributes[POINT_UVS] && texture != nullptr &&
    texture->GetDeviceResource() != nullptr;
}

//------------------------------------------------------------------------------
bool vtkWebGPUPolyDataMapper::LightsPrimitives(
  GraphicsPipelineType pipelineType, vtkProperty* property) const
{
  // The WGSL shaders read the sphere and tube flags at run time; the shading features of the
  // shadows rebuild the pipelines when they change.
  const std::string condition = this->GetPrimitiveLightingCondition(pipelineType, property);
  if (condition == "true" || condition == "false")
  {
    return condition == "true";
  }
  if (condition.find("getRenderPointsAsSpheres") != std::string::npos)
  {
    return property->GetRenderPointsAsSpheres();
  }
  return property->GetRenderLinesAsTubes();
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper::ReplaceFragmentShaderLights(GraphicsPipelineType pipelineType,
  vtkWebGPURenderer* wgpuRenderer, vtkWebGPUActor* wgpuActor, std::string& fss)
{
  vtkProperty* property = wgpuActor->GetProperty();
  if (property->GetInterpolation() == VTK_PBR)
  {
    PBRShaderFeatures features;
    features.ImageBasedLighting = wgpuRenderer->HasImageBasedLighting();
    features.Shadows = ::ReceivesShadows(wgpuRenderer && wgpuRenderer->HasShadows(), wgpuActor);
    features.DebugView = wgpuRenderer->GetPBRDebugView();
    features.Tangents =
      this->HasPointAttributes[POINT_NORMALS] && this->HasPointAttributes[POINT_TANGENTS];
    features.LinearizeColors = this->HasPointAttributes[POINT_COLORS] ||
      this->HasCellAttributes[CELL_COLORS] || this->HasPointAttributes[POINT_COLOR_UVS];
    if (this->HasPointAttributes[POINT_UVS])
    {
      using Internals = vtkWebGPUActorInternals;
      const auto textures = Internals::GetPBRTextures(wgpuActor);
      features.AlbedoTexture = textures[Internals::PBR_ALBEDO] != nullptr;
      features.MaterialTexture = textures[Internals::PBR_MATERIAL] != nullptr;
      features.EmissiveTexture = textures[Internals::PBR_EMISSIVE] != nullptr;
      features.NormalTexture = features.Tangents && textures[Internals::PBR_NORMAL] != nullptr;
      features.AnisotropyTexture =
        features.Tangents && textures[Internals::PBR_ANISOTROPY] != nullptr;
      features.CoatNormalTexture =
        features.Tangents && textures[Internals::PBR_COAT_NORMAL] != nullptr;
      features.SpecularTexture = textures[Internals::PBR_SPECULAR] != nullptr;
      features.SpecularColorTexture = textures[Internals::PBR_SPECULAR_COLOR] != nullptr;
    }
    vtkWebGPURenderPipelineCache::Substitute(
      fss, "//VTK::Lights::Impl", BuildPBRLightingSource(features), /*all=*/true);
    return;
  }

  const std::string lighting =
    this->GetPrimitiveLightingCondition(pipelineType, wgpuActor->GetProperty());
  if (lighting != "false")
  {
    vtkWebGPURenderPipelineCache::Substitute(fss, "//VTK::Lights::Impl",
      R"(
if !VTK_PRIMITIVE_LIGHTING || scene_lights.count == 0u || !isLightingEnabled(actor.render_options.flags_2)
{
  // No lights: ambient + diffuse only
  output.color = vec4<f32>(
    color_options.ambient_intensity * ambient_color + color_options.diffuse_intensity * diffuse_color,
    color_options.opacity * opacity
  );
}
else
{
  var total_diffuse: vec3<f32> = vec3<f32>(0.0);
  var total_specular: vec3<f32> = vec3<f32>(0.0);
  var total_ambient: vec3<f32> = color_options.ambient_intensity * ambient_color;

  // In view space, the camera is at the origin.
  let frag_position_vc: vec3<f32> = vertex.position_VC.xyz;
  let view_dir: vec3<f32> = normalize(-frag_position_vc);

  for(var i: u32 = 0u; i < scene_lights.count; i = i + 1u)
  {
    let light: SceneLight = scene_lights.values[i];
    var light_color: vec3<f32> = light.color;

    // Compute diffuse and reflect direction based on light type
    var df: f32 = 0.0;
    var reflect_dir: vec3<f32>;
    // Direction from the fragment to the light.
    var to_light: vec3<f32> = vec3<f32>(0.0, 0.0, 1.0);

    if(light.light_type == VTK_LIGHT_TYPE_HEADLIGHT)
    {
      // Headlight: illuminates along the camera view direction (i.e., -z in view space)
      df = max(0.000001f, normal_VC.z);
      reflect_dir = reflect(vec3<f32>(0.0, 0.0, -1.0), normal_VC);
    }
    else if(light.positional == 0u)
    {
      // Directional camera or scene light.
      // light.direction_vc points FROM the light source TOWARD the scene (incident direction).
      // Diffuse needs the direction FROM the surface TO the light, i.e. -light.direction_vc.
      // Specular reflect() takes the incident ray (light.direction_vc), not its negation.
      let light_dir: vec3<f32> = normalize(light.direction_vc);
      df = max(dot(normal_VC, -light_dir), 0.0);
      reflect_dir = reflect(light_dir, normal_VC);
      to_light = -light_dir;
    }
    else if(light.cone_angle >= 90.0f)
    {
      // Positional (point) light
      let lvec: vec3<f32> = normalize(light.position_vc - frag_position_vc);
      df = max(dot(normal_VC, lvec), 0.0);
      reflect_dir = reflect(-lvec, normal_VC);
      to_light = lvec;
    }
    else
    {
      // Spot light
      let lvec: vec3<f32> = normalize(light.position_vc - frag_position_vc);
      let spot_dir: vec3<f32> = normalize(light.direction_vc);
      // lvec points FROM fragment TO light, but cone check needs direction FROM light TO fragment
      // aligned with the spot direction. Use -lvec to get direction from light to fragment.
      let spot_cos: f32 = dot(-lvec, spot_dir);
      let spot_cutoff: f32 = cos(radians(light.cone_angle));
      if(spot_cos > spot_cutoff)
      {
        df = max(dot(normal_VC, lvec), 0.0) * pow(spot_cos, light.exponent);
      }
      reflect_dir = reflect(-lvec, normal_VC);
      to_light = lvec;
    }
    //VTK::Shadows::Impl

    // Diffuse contribution
    total_diffuse += df * diffuse_color * light_color;

    // Specular contribution
    let sf: f32 = pow(max(dot(view_dir, reflect_dir), 0.0), color_options.specular_power);
    total_specular += sf * color_options.specular_intensity * color_options.specular_color * light_color;
  }

  output.color = vec4<f32>(
    total_ambient + color_options.diffuse_intensity * total_diffuse + total_specular,
    color_options.opacity * opacity
  );
}
)",
      /*all=*/true);
    vtkWebGPURenderPipelineCache::Substitute(fss, "//VTK::Shadows::Impl",
      ::ReceivesShadows(wgpuRenderer && wgpuRenderer->HasShadows(), wgpuActor) ? R"(
    if (receivesShadows(actor.render_options.flags_2))
    {
      light_color *= sceneShadowColor(i, frag_position_vc, normal_VC, to_light);
    })"
                                                                               : "",
      /*all=*/true);
    vtkWebGPURenderPipelineCache::Substitute(fss, "VTK_PRIMITIVE_LIGHTING", lighting, true);
  }
  else
  {
    vtkWebGPURenderPipelineCache::Substitute(fss, "//VTK::Lights::Impl",
      R"(output.color = vec4<f32>(
      color_options.ambient_intensity * ambient_color + color_options.diffuse_intensity * diffuse_color,
      color_options.opacity * opacity);)",
      true);
  }
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper::ReplaceFragmentShaderPicking(GraphicsPipelineType pipelineType,
  vtkWebGPURenderer* wgpuRenderer, vtkWebGPUActor* wgpuActor, std::string& fss)
{
  if (this->BuildingPointSelectionDepthPass)
  {
    vtkWebGPURenderPipelineCache::Substitute(fss, "//VTK::Picking::Impl",
      R"(
    output.ids = vec4<u32>(0u, 0u, 0u, 0u);
    output.frag_depth = min(output.frag_depth + 0.0005, 1.0);)",
      /*all=*/true);
    return;
  }
  const std::string attributeId =
    vtkWebGPUPolyDataMapper::IsSelectingPoints(wgpuRenderer) ? "point_id" : "cell_id";
  const std::string attributeExpression =
    this->UsesIndexedTriangles(pipelineType, wgpuRenderer, wgpuActor)
    ? "primitive_id + cell_id_offset"
    : "vertex." + attributeId;
  vtkWebGPURenderPipelineCache::Substitute(fss, "//VTK::Picking::Impl",
    "\n    output.ids.x = " + attributeExpression +
      R"( + 1;
    output.ids.y = vertex.prop_id + 1;
    output.ids.z = vertex.composite_id + 1;
    output.ids.w = vertex.process_id + 1;)",
    /*all=*/true);
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper::ReplaceFragmentShaderCoincidentOffset(
  GraphicsPipelineType pipelineType, vtkWebGPURenderer* wgpuRenderer, vtkWebGPUActor* wgpuActor,
  std::string& fss)
{
  if (!this->UsesFragmentDepth(pipelineType, wgpuRenderer, wgpuActor))
  {
    return;
  }
  // Select the coincident factor and offset fields from the actor uniform buffer based on the
  // primitive type handled by this pipeline. The formula mirrors the OpenGL2 implementation:
  //   frag_depth += c_factor * depth_slope_scale + c_offset / 65000.0
  // where depth_slope_scale approximates the maximum depth slope (dFdx/dFdy of depth).
  // When the coincident parameters are zero (resolution is off), this is a no-op.
  std::string factorExpr;
  std::string offsetExpr;

  switch (pipelineType)
  {
    case GFX_PIPELINE_TRIANGLES:
    case GFX_PIPELINE_TRIANGLES_HOMOGENEOUS_CELL_SIZE:
      factorExpr = "actor.render_options.coin_polygon_factor";
      offsetExpr = "actor.render_options.coin_polygon_offset";
      break;
    case GFX_PIPELINE_LINES:
    case GFX_PIPELINE_LINES_HOMOGENEOUS_CELL_SIZE:
    case GFX_PIPELINE_LINES_THICK:
    case GFX_PIPELINE_LINES_THICK_HOMOGENEOUS_CELL_SIZE:
    case GFX_PIPELINE_LINES_ROUND_CAP_ROUND_JOIN:
    case GFX_PIPELINE_LINES_ROUND_CAP_ROUND_JOIN_HOMOGENEOUS_CELL_SIZE:
    case GFX_PIPELINE_LINES_MITER_JOIN:
    case GFX_PIPELINE_LINES_MITER_JOIN_HOMOGENEOUS_CELL_SIZE:
      factorExpr = "actor.render_options.coin_line_factor";
      offsetExpr = "actor.render_options.coin_line_offset";
      break;
    case GFX_PIPELINE_POINTS:
    case GFX_PIPELINE_POINTS_HOMOGENEOUS_CELL_SIZE:
    case GFX_PIPELINE_POINTS_SHAPED:
    case GFX_PIPELINE_POINTS_SHAPED_HOMOGENEOUS_CELL_SIZE:
      // Points have no slope-dependent factor, only a fixed offset.
      factorExpr = "0.0";
      offsetExpr = "actor.render_options.coin_point_offset";
      break;
    default:
      return;
  }

  // c_offset is in units of the smallest resolvable depth difference. The depth
  // format is part of the pipeline, so the resolution is a shader constant.
  // Depth24Plus may be backed by a 32-bit float, whose 24-bit significand
  // resolves the same as a 24-bit integer near 1.0.
  int depthBits = 24;
  auto* wgpuRenderWindow = vtkWebGPURenderWindow::SafeDownCast(wgpuRenderer->GetRenderWindow());
  if (wgpuRenderWindow &&
    wgpuRenderWindow->GetDepthStencilFormat() == WGPUTextureFormat_Depth16Unorm)
  {
    depthBits = 16;
  }

  // The slope comes from the rasterized depth, as OpenGL's polygon offset does, not from the
  // depth the shader writes. Sphere impostors write a depth from sqrt(1 - d * d), which is NaN in
  // the helper invocations just outside the disc; a derivative of that depth gives NaN to the live
  // rim pixels of the same quad, and those pass the depth test.
  const std::string code = "  {\n"
                           "    let c_factor: f32 = " +
    factorExpr +
    ";\n"
    "    let c_offset: f32 = " +
    offsetExpr +
    ";\n"
    "    let cscale: f32 = length(vec2<f32>(dpdx(vertex.position.z), dpdy(vertex.position.z)));\n"
    "    output.frag_depth = output.frag_depth + c_factor * cscale + c_offset * exp2(-" +
    std::to_string(depthBits) +
    ".0);\n"
    "  }\n"
    "//VTK::FragmentMain::End";

  vtkWebGPURenderPipelineCache::Substitute(fss, "//VTK::FragmentMain::End", code, /*all=*/true);
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper::ReplaceFragmentShaderMainEnd(
  GraphicsPipelineType vtkNotUsed(pipelineType), vtkWebGPURenderer* wgpuRenderer,
  vtkWebGPUActor* wgpuActor, std::string& fss)
{
  if (!this->BuildsDeepFramebufferShaders(wgpuRenderer, wgpuActor))
  {
    vtkWebGPURenderPipelineCache::Substitute(fss, "//VTK::FragmentMain::End", R"(return output;
})",
      /*all=*/true);
    return;
  }

  vtkWebGPURenderPipelineCache::Substitute(fss, "//VTK::FragmentMain::End",
    R"(  let abufferCoord = vec2<u32>(vertex.position.xy);
  let abufferWidth = atomicLoad(&abufferCounter[2]);
  let abufferPixel = abufferCoord.x + abufferCoord.y * abufferWidth;
  if (abufferCoord.x < abufferWidth && abufferPixel < arrayLength(&abufferHeads)) {
    let abufferNode = atomicAdd(&abufferCounter[0], 1u);
    if (abufferNode == 0xFFFFFFFFu) {
      atomicOr(&abufferCounter[1], 2u);
    }
    if (abufferNode < arrayLength(&abufferNodes)) {
      let abufferPrev = atomicExchange(&abufferHeads[abufferPixel], abufferNode);
      abufferNodes[abufferNode].color = pack4x8unorm(output.color);
      abufferNodes[abufferNode].depth = output.frag_depth;
      abufferNodes[abufferNode].cellId = output.ids.x;
      abufferNodes[abufferNode].propId = output.ids.y;
      abufferNodes[abufferNode].compositeId = output.ids.z;
      abufferNodes[abufferNode].processId = output.ids.w;
      abufferNodes[abufferNode].next = abufferPrev;
    }
  }
  return output;
})",
    /*all=*/true);
}

//------------------------------------------------------------------------------
WGPUPrimitiveTopology vtkWebGPUPolyDataMapper::GetPrimitiveTopologyForPipeline(
  GraphicsPipelineType pipelineType)
{
  WGPUPrimitiveTopology topology = WGPUPrimitiveTopology_Undefined;
  switch (pipelineType)
  {
    case GFX_PIPELINE_POINTS:
    case GFX_PIPELINE_POINTS_HOMOGENEOUS_CELL_SIZE:
      topology = WGPUPrimitiveTopology_PointList;
      break;
    case GFX_PIPELINE_POINTS_SHAPED:
    case GFX_PIPELINE_POINTS_SHAPED_HOMOGENEOUS_CELL_SIZE:
      topology = WGPUPrimitiveTopology_TriangleStrip;
      break;
    case GFX_PIPELINE_LINES:
    case GFX_PIPELINE_LINES_HOMOGENEOUS_CELL_SIZE:
      topology = WGPUPrimitiveTopology_LineList;
      break;
    case GFX_PIPELINE_LINES_THICK:
    case GFX_PIPELINE_LINES_THICK_HOMOGENEOUS_CELL_SIZE:
    case GFX_PIPELINE_LINES_ROUND_CAP_ROUND_JOIN:
    case GFX_PIPELINE_LINES_ROUND_CAP_ROUND_JOIN_HOMOGENEOUS_CELL_SIZE:
    case GFX_PIPELINE_LINES_MITER_JOIN:
    case GFX_PIPELINE_LINES_MITER_JOIN_HOMOGENEOUS_CELL_SIZE:
      topology = WGPUPrimitiveTopology_TriangleStrip;
      break;
    case GFX_PIPELINE_TRIANGLES:
      topology = WGPUPrimitiveTopology_TriangleList;
      break;
    case GFX_PIPELINE_NB_TYPES:
      break;
    case GFX_PIPELINE_TRIANGLES_HOMOGENEOUS_CELL_SIZE:
      break;
  }
  return static_cast<WGPUPrimitiveTopology>(topology);
}

//------------------------------------------------------------------------------
bool vtkWebGPUPolyDataMapper::IsPipelineForHomogeneousCellSize(GraphicsPipelineType pipelineType)
{
  bool result = false;
  switch (pipelineType)
  {
    case GFX_PIPELINE_POINTS:
    case GFX_PIPELINE_POINTS_SHAPED:
    case GFX_PIPELINE_LINES:
    case GFX_PIPELINE_LINES_THICK:
    case GFX_PIPELINE_LINES_ROUND_CAP_ROUND_JOIN:
    case GFX_PIPELINE_LINES_MITER_JOIN:
    case GFX_PIPELINE_TRIANGLES:
      result = false;
      break;
    case GFX_PIPELINE_POINTS_HOMOGENEOUS_CELL_SIZE:
    case GFX_PIPELINE_POINTS_SHAPED_HOMOGENEOUS_CELL_SIZE:
    case GFX_PIPELINE_LINES_HOMOGENEOUS_CELL_SIZE:
    case GFX_PIPELINE_LINES_THICK_HOMOGENEOUS_CELL_SIZE:
    case GFX_PIPELINE_LINES_ROUND_CAP_ROUND_JOIN_HOMOGENEOUS_CELL_SIZE:
    case GFX_PIPELINE_LINES_MITER_JOIN_HOMOGENEOUS_CELL_SIZE:
    case GFX_PIPELINE_TRIANGLES_HOMOGENEOUS_CELL_SIZE:
    case GFX_PIPELINE_NB_TYPES:
      result = true;
      break;
  }
  return result;
}

//------------------------------------------------------------------------------
bool vtkWebGPUPolyDataMapper::GetNeedToRebuildGraphicsPipelines(vtkActor* actor,
  vtkRenderer* renderer, bool usesDeepFramebuffer, vtkTypeUInt32 triangleFragmentDepth)
{
  if (this->RebuildGraphicsPipelines)
  {
    return true;
  }
  const auto key = std::make_pair(actor, renderer);
  auto it = this->CachedActorRendererProperties.find(key);
  if (it == this->CachedActorRendererProperties.end() || it->second.Renderer != renderer)
  {
    return true;
  }
  if (it->second.LastPipelineGeneration != this->PipelineGeneration ||
    it->second.LastIndexedTriangles !=
      this->UsesIndexedTriangles(GFX_PIPELINE_TRIANGLES_HOMOGENEOUS_CELL_SIZE,
        vtkWebGPURenderer::SafeDownCast(renderer), vtkWebGPUActor::SafeDownCast(actor)))
  {
    return true;
  }
  auto* displayProperty = actor->GetProperty();
  if (it->second.LastActorBackfaceCulling != (displayProperty->GetBackfaceCulling() != 0))
  {
    return true;
  }
  if (it->second.LastActorFrontfaceCulling != (displayProperty->GetFrontfaceCulling() != 0))
  {
    return true;
  }
  if (it->second.LastRepresentation != displayProperty->GetRepresentation())
  {
    return true;
  }
  if (it->second.LastVertexVisibility != (displayProperty->GetVertexVisibility() != 0))
  {
    return true;
  }
  if (it->second.LastWidePoints !=
    (vtkWebGPUActorInternals::GetPointSize(displayProperty, this->SelectingPoints) > 1))
  {
    return true;
  }
  if (it->second.LastWideLines != (displayProperty->GetLineWidth() > 1))
  {
    return true;
  }
  if (it->second.LastSelectingPoints != this->SelectingPoints)
  {
    return true;
  }
  if (it->second.LastTriangleFragmentDepth != triangleFragmentDepth)
  {
    return true;
  }
  if (it->second.LastLineJoin != displayProperty->GetLineJoin())
  {
    return true;
  }
  // The fragment shader writes to the deep framebuffer only for translucent actors.
  if (it->second.LastUsesDeepFramebuffer != usesDeepFramebuffer)
  {
    return true;
  }
  if (it->second.LastShaderPropertyMTime != GetShaderStateMTime(actor))
  {
    return true;
  }
  return it->second.LastShadingFeatures != GetShadingFeatures(actor, renderer);
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper::ReleaseTopologyBindGroupInfos()
{
  for (auto& info : this->TopologyBindGroupInfos)
  {
    vtkWebGPU::ReleaseAndNull(info.ConnectivityBuffer, wgpuBufferRelease);
    vtkWebGPU::ReleaseAndNull(info.CellIdBuffer, wgpuBufferRelease);
    vtkWebGPU::ReleaseAndNull(info.EdgeArrayBuffer, wgpuBufferRelease);
    vtkWebGPU::ReleaseAndNull(info.CellIdOffsetUniformBuffer, wgpuBufferRelease);
    vtkWebGPU::ReleaseAndNull(info.BindGroup, wgpuBindGroupRelease);
    info = TopologyBindGroupInfo{};
  }
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper::ReleaseGraphicsResources(vtkWindow* w)
{
  if (this->BoundaryEdges)
  {
    this->BoundaryEdges->ReleaseGraphicsResources();
  }

  this->Superclass::ReleaseGraphicsResources(w);

  // Release mesh buffers, bind groups and reset the attribute build timestamps.
  for (int attributeIndex = 0; attributeIndex < CELL_NB_ATTRIBUTES; ++attributeIndex)
  {
    this->CellBuffers[attributeIndex] = {};
    this->CellAttributesBuildTimestamp[attributeIndex] = vtkTimeStamp();
  }
  for (int attributeIndex = 0; attributeIndex < POINT_NB_ATTRIBUTES; ++attributeIndex)
  {
    this->PointBuffers[attributeIndex] = {};
    this->PointAttributesBuildTimestamp[attributeIndex] = vtkTimeStamp();
  }
  this->ReleaseClippingPlanes();
  if (this->ColorTextureHostResource != nullptr)
  {
    this->ColorTextureHostResource->ReleaseGraphicsResources(w);
    this->ColorTextureHostResource = nullptr;
  }
  this->LastScalarMode = -1;
  this->LastScalarVisibility = false;
  vtkWebGPU::ReleaseAndNull(this->MeshAttributeBindGroup, wgpuBindGroupRelease);

  // Release topology conversion pipelines and reset their build timestamps.
  this->ReleaseTopologyBindGroupInfos();
  this->CellConverter->ReleaseGraphicsResources(w);
  this->RebuildGraphicsPipelines = true;
  for (auto& it : this->CachedActorRendererProperties)
  {
    // The key may name a renderer that is gone, so ask the weak pointer.
    if (auto* wgpuRenderer = vtkWebGPURenderer::SafeDownCast(it.second.Renderer))
    {
      wgpuRenderer->InvalidateBundle();
    }
  }
  this->CachedActorRendererProperties.clear();
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper::MapDataArrayToVertexAttribute(const char*, const char*, int, int) {}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper::MapDataArrayToMultiTextureAttribute(
  const char*, const char*, int, int)
{
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper::RemoveVertexAttributeMapping(const char*) {}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper::RemoveAllVertexAttributeMappings() {}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper::ProcessSelectorPixelBuffers(
  vtkHardwareSelector*, std::vector<unsigned int>&, vtkProp*)
{
}

//------------------------------------------------------------------------------
vtkSmartPointer<vtkWebGPUComputeRenderBuffer>
vtkWebGPUPolyDataMapper::AcquirePointAttributeComputeRenderBuffer(PointDataAttributes attribute,
  int bufferGroup, int bufferBinding, int uniformsGroup, int uniformsBinding)
{
  vtkSmartPointer<vtkWebGPUComputeRenderBuffer> renderBuffer =
    vtkSmartPointer<vtkWebGPUComputeRenderBuffer>::New();

  std::stringstream label;
  label << "Compute render buffer with point attribute " << static_cast<int>(attribute)
        << " and group/binding/uniformGroup/uniformBinding: " << bufferGroup << "/" << bufferBinding
        << "/" << uniformsGroup << "/" << uniformsBinding;

  renderBuffer->SetPointBufferAttribute(attribute);
  renderBuffer->SetCellBufferAttribute(CellDataAttributes::CELL_UNDEFINED);
  renderBuffer->SetGroup(bufferGroup);
  renderBuffer->SetBinding(bufferBinding);
  renderBuffer->SetRenderUniformsGroup(uniformsGroup);
  renderBuffer->SetRenderUniformsBinding(uniformsBinding);
  renderBuffer->SetLabel(label.str());

  this->NotSetupComputeRenderBuffers.insert(renderBuffer);

  return renderBuffer;
}

//------------------------------------------------------------------------------
vtkSmartPointer<vtkWebGPUComputeRenderBuffer>
vtkWebGPUPolyDataMapper::AcquireCellAttributeComputeRenderBuffer(CellDataAttributes attribute,
  int bufferGroup, int bufferBinding, int uniformsGroup, int uniformsBinding)
{
  vtkSmartPointer<vtkWebGPUComputeRenderBuffer> renderBuffer =
    vtkSmartPointer<vtkWebGPUComputeRenderBuffer>::New();

  std::stringstream label;
  label << "Compute render buffer with cell attribute " << static_cast<int>(attribute)
        << " and group/binding/uniformGroup/uniformBinding: " << bufferGroup << "/" << bufferBinding
        << "/" << uniformsGroup << "/" << uniformsBinding;

  renderBuffer->SetPointBufferAttribute(PointDataAttributes::POINT_UNDEFINED);
  renderBuffer->SetCellBufferAttribute(attribute);
  renderBuffer->SetGroup(bufferGroup);
  renderBuffer->SetBinding(bufferBinding);
  renderBuffer->SetRenderUniformsGroup(uniformsGroup);
  renderBuffer->SetRenderUniformsBinding(uniformsBinding);
  renderBuffer->SetLabel(label.str());

  this->NotSetupComputeRenderBuffers.insert(renderBuffer);

  return renderBuffer;
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper::ComputeBounds()
{
  auto* input = this->GetInput();
  if (!input)
  {
    vtkMath::UninitializeBounds(this->Bounds);
    return;
  }
  if (vtkMath::AreBoundsInitialized(this->DrawnBounds))
  {
    std::copy(this->DrawnBounds, this->DrawnBounds + 6, this->Bounds);
    return;
  }
  input->GetCellsBounds(this->Bounds);
}

VTK_ABI_NAMESPACE_END
