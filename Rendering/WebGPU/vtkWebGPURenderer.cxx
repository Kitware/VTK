// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#include "vtkWebGPURenderer.h"
#include "ABufferResolve.h" // for the resolve shader source
#include "Private/vtkWebGPUBindGroupInternals.h"
#include "Private/vtkWebGPUBindGroupLayoutInternals.h"
#include "Private/vtkWebGPUComputePassInternals.h"
#include "Private/vtkWebGPUEnvironmentMap.h"
#include "Private/vtkWebGPUFXAAFilter.h"
#include "Private/vtkWebGPUHandle.h"
#include "Private/vtkWebGPUHelpersPrivate.h"
#include "Private/vtkWebGPUImageProcessingStage.h"
#include "Private/vtkWebGPUPipelineLayoutInternals.h"
#include "Private/vtkWebGPURenderPassDescriptorInternals.h"
#include "Private/vtkWebGPURenderPipelineDescriptorInternals.h"
#include "Private/vtkWebGPUShadowMaps.h"
#include "Private/vtkWebGPUSlangInternals.h"
#include "vtkABufferResolveSlang.h"
#include "vtkAbstractMapper.h"
#include "vtkAbstractVolumeMapper.h"
#include "vtkActor2D.h"
#include "vtkBackgroundSlang.h"
#include "vtkCollectionRange.h"
#include "vtkCuller.h"
#include "vtkCullerCollection.h"
#include "vtkFrameBufferObjectBase.h"
#include "vtkHardwareSelector.h"
#include "vtkLight.h"
#include "vtkLightCollection.h"
#include "vtkNew.h"
#include "vtkObjectFactory.h"
#include "vtkOpaquePass.h"
#include "vtkOverrideAttribute.h"
#include "vtkRenderPass.h"
#include "vtkRenderState.h"
#include "vtkRenderer.h"
#include "vtkRendererCollection.h"
#include "vtkTransform.h"
#include "vtkVolume.h"
#include "vtkWebGPUActor.h"
#include "vtkWebGPUCamera.h"
#include "vtkWebGPUCameraPass.h"
#include "vtkWebGPUComputePass.h"
#include "vtkWebGPUComputeRenderBuffer.h"
#include "vtkWebGPUConfiguration.h"
#include "vtkWebGPUDeepFramebuffer.h"
#include "vtkWebGPUHexagonalBokehBlurPass.h"
#include "vtkWebGPULight.h"
#include "vtkWebGPUPolyDataMapper.h"
#include "vtkWebGPUPolyDataMapper2D.h"
#include "vtkWebGPURenderWindow.h"
#include "vtkWebGPUSSAOPass.h"
#include "vtkWebGPUTexture.h"

#include "vtkCamera.h"
#include "vtkImageData.h"
#include "vtkMath.h"
#include "vtkMatrix3x3.h"

#include <vtksys/SystemTools.hxx>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <unordered_map>
#include <unordered_set>

VTK_ABI_NAMESPACE_BEGIN

namespace
{
struct IBLBlock
{
  float EnvironmentRotation[3][4] = {};
  float PrefilterMaxLevel = 0.0f;
  vtkTypeUInt32 UseSphericalHarmonics = 0;
  vtkTypeUInt32 Pad[2] = {};
};
static_assert(sizeof(IBLBlock) == 64, "IBLBlock must match the WGSL IBLParameters layout");

std::uint32_t GetBackgroundFlags(
  vtkViewport::GradientModes mode, bool dither, bool premultipliedAlpha)
{
  const auto gradientMode = std::min(static_cast<std::uint32_t>(mode), 3u);
  return (1u << gradientMode) | ((dither ? 1u : 0u) << 4) | ((premultipliedAlpha ? 1u : 0u) << 5);
}

const char* backgroundShaderSource = R"(
    struct VertexOutput {
      @builtin(position) position: vec4<f32>,
    }

    @vertex
    fn vertexMain(@builtin(vertex_index) vertex_id: u32) -> VertexOutput {
      var output: VertexOutput;
      var coords: array<vec2<f32>, 4> = array<vec2<f32>, 4>(
        vec2<f32>(-1, -1), // bottom-left
        vec2<f32>(-1,  1), // top-left
        vec2<f32>( 1, -1), // bottom-right
        vec2<f32>( 1,  1)  // top-right
      );
      output.position = vec4<f32>(coords[vertex_id].xy, 1.0, 1.0);
      return output;
    }

    struct FragmentInput {
      @builtin(position) position: vec4<f32>
    };
    struct FragmentOutput {
      @location(0) color: vec4<f32>,
      @location(1) ids: vec4<u32>,
    };

    @fragment
    fn fragmentMain() -> FragmentOutput {
      var output: FragmentOutput;
      output.color = vec4<f32>(1, 1, 1, 1);
      output.ids = vec4<u32>(0u);
      return output;
    }
  )";

// Gradient and textured backgrounds share the viewport-sized quad and tile coordinates.
// Unlike the flat background above, this shader writes the color directly
// instead of relying on the pipeline blend constant.
const char* backgroundQuadShaderSource = R"(
    struct BackgroundOptions {
      stopColor0: vec4<f32>,
      stopColor1: vec4<f32>,
      // Maps the quad's local 0..1 coordinates onto the renderer's full extent.
      // These differ from (1,1,0,0) only when the window is rendered in tiles,
      // where the encoder viewport covers just the visible slice of the renderer.
      tcoordScaleOffset: vec4<f32>,
      flags: u32,
    }
    @group(0) @binding(0) var<uniform> background: BackgroundOptions;
    //VTK::Background::Dec

    const VTK_GRADIENT_VERTICAL: u32 = 0x1u;
    const VTK_GRADIENT_HORIZONTAL: u32 = 0x2u;
    const VTK_GRADIENT_RADIAL_VIEWPORT_FARTHEST_SIDE: u32 = 0x4u;
    const VTK_GRADIENT_RADIAL_VIEWPORT_FARTHEST_CORNER: u32 = 0x8u;
    const BIT_MASK_GRADIENT_MODE: u32 = 0xfu;
    const BIT_POSITION_DITHER: u32 = 4u;
    const BIT_POSITION_PREMULTIPLIED_ALPHA: u32 = 5u;

    fn getGradientMode(flags: u32) -> u32 {
      return flags & BIT_MASK_GRADIENT_MODE;
    }

    fn usesDither(flags: u32) -> bool {
      return ((flags >> BIT_POSITION_DITHER) & 0x1u) != 0u;
    }

    fn hasPremultipliedAlpha(flags: u32) -> bool {
      return ((flags >> BIT_POSITION_PREMULTIPLIED_ALPHA) & 0x1u) != 0u;
    }

    struct VertexOutput {
      @builtin(position) position: vec4<f32>,
      @location(0) tcoord: vec2<f32>,
    }

    @vertex
    fn vertexMain(@builtin(vertex_index) vertex_id: u32) -> VertexOutput {
      var output: VertexOutput;
      var coords: array<vec2<f32>, 4> = array<vec2<f32>, 4>(
        vec2<f32>(-1, -1), // bottom-left
        vec2<f32>(-1,  1), // top-left
        vec2<f32>( 1, -1), // bottom-right
        vec2<f32>( 1,  1)  // top-right
      );
      output.position = vec4<f32>(coords[vertex_id].xy, 1.0, 1.0);
      // Background is the first stop at t=0, so t must increase upwards.
      output.tcoord = coords[vertex_id].xy * 0.5 + 0.5;
      return output;
    }

    struct FragmentOutput {
      @location(0) color: vec4<f32>,
      @location(1) ids: vec4<u32>,
    };

    // Keep the dither granularity identical to the OpenGL backend.
    const DITHERING_GRANULARITY: f32 = 0.001960784313725;

    fn generateRandom(st: vec2<f32>) -> f32 {
      return fract(sin(dot(st, vec2<f32>(12.9898, 78.233))) * 43758.5453123);
    }

    @fragment
    fn fragmentMain(input: VertexOutput) -> FragmentOutput {
      let tcoord = input.tcoord * background.tcoordScaleOffset.xy
                   + background.tcoordScaleOffset.zw;

      var output: FragmentOutput;
      //VTK::Background::Impl
      output.ids = vec4<u32>(0u);
      return output;
    }
  )";
const char* gradientBackgroundColor = R"(
      let mode = getGradientMode(background.flags);
      var value: f32 = 0.0;
      if (mode == VTK_GRADIENT_VERTICAL) {
        value = tcoord.y;
      } else if (mode == VTK_GRADIENT_HORIZONTAL) {
        value = tcoord.x;
      } else if (mode == VTK_GRADIENT_RADIAL_VIEWPORT_FARTHEST_SIDE) {
        value = clamp(length(tcoord - vec2<f32>(0.5, 0.5)) * 2.0, 0.0, 1.0);
      } else {
        value = length(tcoord - vec2<f32>(0.5, 0.5)) * sqrt(2.0);
      }

      var rgb: vec3<f32> = mix(background.stopColor0.rgb, background.stopColor1.rgb, value);
      if (usesDither(background.flags)) {
        let noise = mix(-DITHERING_GRANULARITY, DITHERING_GRANULARITY,
                        generateRandom(tcoord));
        rgb = rgb + vec3<f32>(noise);
      }

      output.color = vec4<f32>(rgb, background.stopColor0.a);
  )";

//------------------------------------------------------------------------------
const vtkWebGPUSlangInternals::Program& GetBackgroundProgram()
{
  static const vtkWebGPUSlangInternals::Program program{ vtkBackgroundSlang,
    { "vertexMain", "fragmentMain" } };
  return program;
}

//------------------------------------------------------------------------------
const vtkWebGPUSlangInternals::Program& GetResolveProgram()
{
  static const vtkWebGPUSlangInternals::Program program{ vtkABufferResolveSlang,
    { "resolveVertexMain", "resolveFragmentMain" } };
  return program;
}
}

//------------------------------------------------------------------------------
vtkStandardNewMacro(vtkWebGPURenderer);

//------------------------------------------------------------------------------
vtkWebGPURenderer::vtkWebGPURenderer()
{
  // vtkRenderer's constructor installs a vtkFrustumCoverageCuller. Remember it so that
  // WarnIfCullingWithRenderBundles() can tell it apart from a culler the application chose.
  vtkCollectionSimpleIterator cit;
  this->Cullers->InitTraversal(cit);
  this->DefaultCuller.Reset(this->Cullers->GetNextCuller(cit));
}

//------------------------------------------------------------------------------
vtkWebGPURenderer::~vtkWebGPURenderer() = default;

//------------------------------------------------------------------------------
vtkOverrideAttribute* vtkWebGPURenderer::CreateOverrideAttributes()
{
  auto* renderingBackendAttribute =
    vtkOverrideAttribute::CreateAttributeChain("RenderingBackend", "WebGPU", nullptr);
  return renderingBackendAttribute;
}

//------------------------------------------------------------------------------
void vtkWebGPURenderer::PrintSelf(ostream& os, vtkIndent indent)
{
  this->Superclass::PrintSelf(os, indent);
  os << indent << "ShadowMapResolution: " << this->ShadowMapResolution << '\n';
}

//------------------------------------------------------------------------------
std::size_t vtkWebGPURenderer::WriteSceneTransformsBuffer(std::size_t offset /*=0*/)
{
  std::size_t wroteBytes = 0;
  auto* wgpuRenderWindow = vtkWebGPURenderWindow::SafeDownCast(this->GetRenderWindow());
  auto* wgpuConfiguration = wgpuRenderWindow->GetWGPUConfiguration();
  const auto size = vtkWebGPUCamera::GetCacheSizeBytes();
  const auto data =
    reinterpret_cast<vtkWebGPUCamera*>(this->ActiveCamera)->GetCachedSceneTransforms();
  wgpuConfiguration->WriteBuffer(this->SceneTransformBuffer, offset, data, size, "SceneTransforms");
  wroteBytes += size;
  return wroteBytes;
}

//------------------------------------------------------------------------------
std::size_t vtkWebGPURenderer::WriteLightsBuffer(std::size_t offset /*=0*/)
{
  std::size_t wroteBytes = 0;
  auto* wgpuRenderWindow = vtkWebGPURenderWindow::SafeDownCast(this->GetRenderWindow());
  auto* wgpuConfiguration = wgpuRenderWindow->GetWGPUConfiguration();

  const vtkTypeUInt32 count = static_cast<vtkTypeUInt32>(this->LightIDs.size());
  const auto size = vtkWebGPULight::GetCacheSizeBytes();
  // WGSL SceneLights layout: count (u32, 4 bytes) + implicit padding (12 bytes) +
  // values array (count * 80 bytes). The 12-byte padding aligns 'values' to 16 bytes
  // after the 4-byte count. We write exactly this layout.
  constexpr std::size_t kLightArrayOffset = 16; // offset of values[] in SceneLights
  std::vector<uint8_t> stage;
  stage.resize(kLightArrayOffset + count * size, 0);

  // number of lights.
  const uint8_t* countu8 = reinterpret_cast<const uint8_t*>(&count);
  std::memcpy(stage.data(), countu8, sizeof(vtkTypeUInt32));
  wroteBytes = kLightArrayOffset; // skip count + 12-byte alignment padding

  // the lights themselves.
  for (const auto& lightID : this->LightIDs)
  {
    vtkWebGPULight* wgpuLight =
      reinterpret_cast<vtkWebGPULight*>(this->Lights->GetItemAsObject(static_cast<int>(lightID)));
    assert(wgpuLight != nullptr);

    const auto data = wgpuLight->GetCachedLightInformation();
    std::memcpy(&stage[wroteBytes], data, size);
    wroteBytes += size;
  }
  wgpuConfiguration->WriteBuffer(
    this->SceneLightsBuffer, offset, stage.data(), stage.size(), "LightInformation");
  return stage.size();
}

//------------------------------------------------------------------------------
void vtkWebGPURenderer::WriteIBLUniformBuffer()
{
  if (!this->IBLUniformBuffer || !this->ImageBasedLightingReady)
  {
    return;
  }
  auto* wgpuRenderWindow = vtkWebGPURenderWindow::SafeDownCast(this->GetRenderWindow());
  auto* wgpuConfiguration = wgpuRenderWindow->GetWGPUConfiguration();

  IBLBlock uniforms;
  vtkMatrix3x3* rotation = this->GetEnvironmentRotationMatrix();
  for (int column = 0; column < 3; ++column)
  {
    for (int row = 0; row < 3; ++row)
    {
      uniforms.EnvironmentRotation[column][row] =
        static_cast<float>(rotation->GetElement(column, row));
    }
  }
  uniforms.PrefilterMaxLevel = static_cast<float>(this->EnvironmentMap->GetPrefilterLevels() - 1);
  uniforms.UseSphericalHarmonics = this->GetUseSphericalHarmonics() ? 1 : 0;
  wgpuConfiguration->WriteBuffer(
    this->IBLUniformBuffer, 0, &uniforms, sizeof(IBLBlock), "IBLUniformUpdate");
}

//------------------------------------------------------------------------------
void vtkWebGPURenderer::UpdateEnvironmentMap()
{
  bool ready = false;
  bool regenerated = false;
  auto* texture = vtkWebGPUTexture::SafeDownCast(this->GetEnvironmentTexture());
  if (this->GetUseImageBasedLighting() && texture && texture->GetInput())
  {
    texture->Render(this);
    auto deviceResource = texture->GetDeviceResource();
    if (deviceResource)
    {
      vtkWebGPUEnvironmentMap::Source source;
      source.View = deviceResource->MakeTextureViewBindGroupEntry(0).textureView;
      source.IsCubeMap = texture->GetCubeMap();
      int dimensions[3] = { 0, 0, 0 };
      texture->GetInput()->GetDimensions(dimensions);
      source.Height = static_cast<std::uint32_t>(dimensions[1]);
      source.ConvertToLinear = this->EnvironmentIsSRGB;
      double up[3];
      double right[3];
      double front[3];
      this->GetEnvironmentUp(up);
      this->GetEnvironmentRight(right);
      vtkMath::Cross(up, right, front);
      for (int i = 0; i < 3; ++i)
      {
        source.Right[i] = static_cast<float>(right[i]);
        source.Up[i] = static_cast<float>(up[i]);
        source.Front[i] = static_cast<float>(front[i]);
      }
      source.ModifiedTime = std::max(texture->GetMTime(), texture->GetInput()->GetMTime());
      if (!this->EnvironmentMap)
      {
        this->EnvironmentMap = std::make_unique<vtkWebGPUEnvironmentMap>();
      }
      auto* wgpuRenderWindow = vtkWebGPURenderWindow::SafeDownCast(this->GetRenderWindow());
      regenerated = this->EnvironmentMap->Update(wgpuRenderWindow->GetWGPUConfiguration(), source);
      ready = this->EnvironmentMap->IsReady();
      std::string dumpDirectory;
      if (regenerated && vtksys::SystemTools::GetEnv("VTK_WEBGPU_PBR_DUMP_DIR", dumpDirectory) &&
        !this->EnvironmentMap->Dump(wgpuRenderWindow->GetWGPUConfiguration(), dumpDirectory))
      {
        vtkWarningMacro("Failed to write the image based lighting textures to " << dumpDirectory);
      }
    }
  }
  if (regenerated && ready == this->ImageBasedLightingReady)
  {
    vtkWebGPU::ReleaseAndNull(this->SceneBindGroup, wgpuBindGroupRelease);
  }
  this->ImageBasedLightingReady = ready;
}

//------------------------------------------------------------------------------
void vtkWebGPURenderer::CreateBuffers()
{
  const auto transformSize = vtkWebGPUCamera::GetCacheSizeBytes();
  const auto transformSizePadded = vtkWebGPUConfiguration::Align(transformSize, 32);

  // Match WriteLightsBuffer: count (4) + padding (12) + N * 80 bytes per light.
  // Ensure we have space for at least 1 light to match shader expectations
  const auto lightCount = std::max(std::size_t(1), this->LightIDs.size());
  const auto lightSize = 16 + lightCount * vtkWebGPULight::GetCacheSizeBytes();
  const auto lightSizePadded = vtkWebGPUConfiguration::Align(lightSize, 32);

  auto* wgpuRenderWindow = vtkWebGPURenderWindow::SafeDownCast(this->GetRenderWindow());
  auto* wgpuConfiguration = wgpuRenderWindow->GetWGPUConfiguration();
  bool createSceneBindGroup = false;

  if (this->SceneTransformBuffer == nullptr)
  {
    const std::string label = "SceneTransforms-" + this->GetObjectDescription();
    this->SceneTransformBuffer = wgpuConfiguration->CreateBuffer(transformSizePadded,
      static_cast<WGPUBufferUsage>(WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst), false,
      label.c_str());
    createSceneBindGroup = true;
  }

  bool recreateLightsBuffer = false;
  if (this->SceneLightsBuffer == nullptr)
  {
    recreateLightsBuffer = true;
    createSceneBindGroup = true;
  }
  else if (this->AllocatedLightsBufferSize < lightSizePadded)
  {
    // Buffer exists but is too small for the number of lights, need to recreate it
    vtkDebugMacro(<< "Recreating lights buffer: " << this->AllocatedLightsBufferSize << " < "
                  << lightSizePadded);
    recreateLightsBuffer = true;
    createSceneBindGroup = true;
  }

  if (recreateLightsBuffer)
  {
    const std::string label = "LightInformation-" + this->GetObjectDescription();
    vtkWebGPU::ReleaseAndNull(this->SceneLightsBuffer, wgpuBufferRelease);
    this->SceneLightsBuffer = wgpuConfiguration->CreateBuffer(lightSizePadded,
      static_cast<WGPUBufferUsage>(WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst), false,
      label.c_str());
    this->AllocatedLightsBufferSize = lightSizePadded;
  }

  if (this->ImageBasedLightingReady && this->IBLUniformBuffer == nullptr)
  {
    const std::string label = "IBLUniforms-" + this->GetObjectDescription();
    this->IBLUniformBuffer = wgpuConfiguration->CreateBuffer(sizeof(IBLBlock),
      static_cast<WGPUBufferUsage>(WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst), false,
      label.c_str());
    createSceneBindGroup = true;
  }

  if (createSceneBindGroup || this->SceneBindGroup == nullptr)
  {
    this->SetupSceneBindGroup();
  }
}

//------------------------------------------------------------------------------
WGPUTextureView vtkWebGPURenderer::GetColorTextureView()
{
  const auto& stages =
    this->DrawingBackground ? this->BackgroundImageProcessingStages : this->ImageProcessingStages;
  if (!stages.empty())
  {
    return stages.back()->GetColorTextureView(this);
  }
  auto* wgpuRenderWindow = vtkWebGPURenderWindow::SafeDownCast(this->RenderWindow);
  return wgpuRenderWindow ? wgpuRenderWindow->GetOffscreenColorAttachmentView() : nullptr;
}

//------------------------------------------------------------------------------
WGPUTextureFormat vtkWebGPURenderer::GetColorTextureFormat()
{
  const auto& stages =
    this->DrawingBackground ? this->BackgroundImageProcessingStages : this->ImageProcessingStages;
  if (!stages.empty())
  {
    return stages.back()->GetColorTextureFormat();
  }
  auto* wgpuRenderWindow = vtkWebGPURenderWindow::SafeDownCast(this->RenderWindow);
  return wgpuRenderWindow ? wgpuRenderWindow->GetOffscreenColorTextureFormat()
                          : WGPUTextureFormat_Undefined;
}

//------------------------------------------------------------------------------
WGPUTextureFormat vtkWebGPURenderer::GetOverlayColorTextureFormat()
{
  if (this->DeferOverlayProps)
  {
    // RenderDeferredProps() draws them into the render window.
    auto* wgpuRenderWindow = vtkWebGPURenderWindow::SafeDownCast(this->RenderWindow);
    return wgpuRenderWindow ? wgpuRenderWindow->GetOffscreenColorTextureFormat()
                            : WGPUTextureFormat_Undefined;
  }
  return this->GetColorTextureFormat();
}

//------------------------------------------------------------------------------
void vtkWebGPURenderer::Clear()
{
  if (!this->DrawBackgroundInClearPass || this->RenderStage != RenderStageEnum::RecordingCommands)
  {
    return;
  }

  // Draw a quad as big as viewport and colored by the background color.
  auto* wgpuRenderWindow = vtkWebGPURenderWindow::SafeDownCast(this->RenderWindow);
  auto* wgpuPipelineCache = wgpuRenderWindow->GetWGPUPipelineCache();

  auto* backgroundTexture =
    this->TexturedBackground ? this->GetCurrentBackgroundTexture() : nullptr;
  if (!this->Transparent() &&
    ((backgroundTexture && backgroundTexture->GetDeviceResource()) || this->GradientBackground))
  {
    this->ClearBackground(backgroundTexture);
    return;
  }
  vtkWebGPURenderPipelineDescriptorInternals bkgPipelineDescriptor;
  bkgPipelineDescriptor.vertex.entryPoint = WGPUStringView{ "vertexMain", WGPU_STRLEN };
  bkgPipelineDescriptor.vertex.bufferCount = 0;
  bkgPipelineDescriptor.cFragment.entryPoint = WGPUStringView{ "fragmentMain", WGPU_STRLEN };
  bkgPipelineDescriptor.cTargets[0].format = this->GetColorTextureFormat();

  auto depthState =
    bkgPipelineDescriptor.EnableDepthStencil(wgpuRenderWindow->GetDepthStencilFormat());
  depthState->depthWriteEnabled =
    this->PreserveDepthBuffer ? WGPUOptionalBool_False : WGPUOptionalBool_True;
  depthState->depthCompare = WGPUCompareFunction_Always;

  bkgPipelineDescriptor.primitive.frontFace = WGPUFrontFace_CCW;
  bkgPipelineDescriptor.primitive.cullMode = WGPUCullMode_Front;
  bkgPipelineDescriptor.primitive.topology = WGPUPrimitiveTopology_TriangleStrip;

  for (int i = 0; i < vtkWebGPURenderPipelineDescriptorInternals::kMaxColorAttachments; ++i)
  {
    auto* blendState = bkgPipelineDescriptor.EnableBlending(i);
    if (this->Transparent())
    {
      blendState->color.srcFactor = WGPUBlendFactor_Zero;
      blendState->color.dstFactor = WGPUBlendFactor_One;
      blendState->alpha.srcFactor = WGPUBlendFactor_Zero;
      blendState->alpha.dstFactor = WGPUBlendFactor_One;
    }
    else
    {
      blendState->color.srcFactor = WGPUBlendFactor_Constant;
      blendState->color.dstFactor = WGPUBlendFactor_Zero;
      blendState->alpha.srcFactor = WGPUBlendFactor_Constant;
      blendState->alpha.dstFactor = WGPUBlendFactor_Zero;
    }
  }
  // Prepare selection ids output.
  bkgPipelineDescriptor.cTargets[1].format =
    wgpuRenderWindow->GetPreferredSelectorIdsTextureFormat();
  bkgPipelineDescriptor.cFragment.targetCount++;
  bkgPipelineDescriptor.DisableBlending(1);
  const char* shaderSource =
    vtkWebGPUSlangInternals::GetPassSource(this, GetBackgroundProgram(), {}, backgroundShaderSource,
      vtkWebGPUSlangInternals::GetGlobalRequest(), this->SlangBackgroundError, "Background");
  // A transparent renderer (a layer over another) keeps what is below it: the colour by
  // the blending above, and the ids, which do not blend, by not writing them. Its
  // background would otherwise replace the scene's selection ids, and what a surface
  // LIC reads there, with the background's.
  bkgPipelineDescriptor.cTargets[1].writeMask =
    this->Transparent() ? WGPUColorWriteMask_None : WGPUColorWriteMask_All;
  const auto pipelineKey =
    wgpuPipelineCache->GetPipelineKey((&bkgPipelineDescriptor), shaderSource);
  if (wgpuPipelineCache->GetRenderPipeline(pipelineKey) == nullptr)
  {
    wgpuPipelineCache->CreateRenderPipeline(
      (&bkgPipelineDescriptor), wgpuRenderWindow, shaderSource);
  }
  auto pipeline = wgpuPipelineCache->GetRenderPipeline(pipelineKey);

  WGPURenderPassEncoder encoder(this->WGPURenderEncoder);
  wgpuRenderPassEncoderSetPipeline(encoder, pipeline);
  WGPUColor bkgColor = { this->Background[0], this->Background[1], this->Background[2],
    this->BackgroundAlpha };
  wgpuRenderPassEncoderSetBlendConstant(encoder, &bkgColor);
  wgpuRenderPassEncoderDraw(encoder, 4, 1, 0, 0);
}

//------------------------------------------------------------------------------
void vtkWebGPURenderer::WarnIfCullingWithRenderBundles()
{
  if (this->WarnedAboutCullingWithRenderBundles || !this->UseRenderBundles)
  {
    return;
  }
  vtkCollectionSimpleIterator cit;
  vtkCuller* culler = nullptr;
  for (this->Cullers->InitTraversal(cit); (culler = this->Cullers->GetNextCuller(cit));)
  {
    // The culler installed by vtkRenderer's constructor is not the application's choice, so
    // silently overriding it is what everyone already expects.
    if (culler == this->DefaultCuller.Lock())
    {
      continue;
    }
    this->WarnedAboutCullingWithRenderBundles = true;
    vtkWarningMacro(<< culler->GetClassName()
                    << " has no effect while render bundles are enabled. A render bundle is a "
                       "fixed list of draw commands replayed across frames, so it cannot be driven "
                       "by a prop list that culling resizes every frame, and DeviceRender() "
                       "restores the props that the cullers removed. Call UseRenderBundlesOff() on "
                       "this renderer for culling to take effect.");
    break;
  }
}

//------------------------------------------------------------------------------
vtkTypeUInt32 vtkWebGPURenderer::GetCurrentPropId() const
{
  if (this->CurrentPropId != NoPropId || this->CurrentProp == nullptr)
  {
    return this->CurrentPropId;
  }
  // A vtkRenderPass is going through the props, and has named the one it renders. Passes go
  // through them in order and a mapper asks several times per prop, so the search starts where
  // the last one ended.
  const std::size_t count = this->PropArray.size();
  for (std::size_t n = 0; n < count; ++n)
  {
    const std::size_t i = (this->LastNamedProp + n) % count;
    if (this->PropArray[i] == this->CurrentProp)
    {
      this->LastNamedProp = i;
      return static_cast<vtkTypeUInt32>(i);
    }
  }
  return NoPropId;
}

//------------------------------------------------------------------------------
vtkProp* vtkWebGPURenderer::GetPropWithId(vtkTypeUInt32 id)
{
  if (id >= this->PropArray.size())
  {
    return nullptr;
  }
  return this->PropArray[id];
}

//------------------------------------------------------------------------------
vtkWebGPUTexture* vtkWebGPURenderer::GetCurrentBackgroundTexture()
{
  if (!this->RenderWindow->GetStereoRender() ||
    (this->ActiveCamera->GetLeftEye() && this->BackgroundTexture))
  {
    return vtkWebGPUTexture::SafeDownCast(this->BackgroundTexture);
  }
  return vtkWebGPUTexture::SafeDownCast(this->RightBackgroundTexture);
}

//------------------------------------------------------------------------------
void vtkWebGPURenderer::ClearBackground(vtkWebGPUTexture* texture)
{
  auto* wgpuRenderWindow = vtkWebGPURenderWindow::SafeDownCast(this->RenderWindow);
  auto* wgpuPipelineCache = wgpuRenderWindow->GetWGPUPipelineCache();
  auto* wgpuConfiguration = wgpuRenderWindow->GetWGPUConfiguration();

  // Match the WGSL BackgroundOptions layout, including uniform buffer alignment.
  struct BackgroundOptions
  {
    float StopColor0[4];
    float StopColor1[4];
    float TCoordScaleOffset[4];
    std::uint32_t Flags;
    std::uint32_t Padding[3];
  };
  static_assert(sizeof(BackgroundOptions) == 64, "BackgroundOptions must match WGSL");
  static_assert(offsetof(BackgroundOptions, Flags) == 48, "Background flags must match WGSL");
  BackgroundOptions options = {};
  options.Flags = GetBackgroundFlags(
    this->GradientMode, this->DitherGradient, texture && texture->GetPremultipliedAlpha());
  for (int i = 0; i < 3; ++i)
  {
    options.StopColor0[i] = static_cast<float>(this->Background[i]);
    options.StopColor1[i] = static_cast<float>(this->Background2[i]);
  }
  options.StopColor0[3] = static_cast<float>(this->BackgroundAlpha);
  options.StopColor1[3] = static_cast<float>(this->BackgroundAlpha);

  // vtkWebGPUCamera::UpdateViewport() sets the encoder viewport to the part of
  // this renderer visible in the current tile, so the quad only covers that
  // slice. Rescale the texture coordinates so the background is still evaluated
  // over the renderer's whole extent and stays continuous across tiles.
  options.TCoordScaleOffset[0] = 1.0f;
  options.TCoordScaleOffset[1] = 1.0f;
  options.TCoordScaleOffset[2] = 0.0f;
  options.TCoordScaleOffset[3] = 0.0f;
  if (auto* window = this->GetVTKWindow())
  {
    const double* viewport = this->GetViewport();
    const double* tile = window->GetTileViewport();
    for (int axis = 0; axis < 2; ++axis)
    {
      const double vMin = viewport[axis];
      const double vMax = viewport[axis + 2];
      const double extent = vMax - vMin;
      if (extent <= 0.0)
      {
        continue;
      }
      const double visibleMin = std::max(vMin, tile[axis]);
      const double visibleMax = std::min(vMax, tile[axis + 2]);
      options.TCoordScaleOffset[axis] = static_cast<float>((visibleMax - visibleMin) / extent);
      options.TCoordScaleOffset[axis + 2] = static_cast<float>((visibleMin - vMin) / extent);
    }
  }

  if (this->BackgroundOptionsBuffer == nullptr)
  {
    const std::string label = "BackgroundOptions-" + this->GetObjectDescription();
    this->BackgroundOptionsBuffer = wgpuConfiguration->CreateBuffer(sizeof(BackgroundOptions),
      static_cast<WGPUBufferUsage>(WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst), false,
      label.c_str());
  }
  wgpuConfiguration->WriteBuffer(
    this->BackgroundOptionsBuffer, 0, &options, sizeof(options), "BackgroundOptions");

  vtkWebGPURenderPipelineDescriptorInternals bkgPipelineDescriptor;
  bkgPipelineDescriptor.vertex.entryPoint = WGPUStringView{ "vertexMain", WGPU_STRLEN };
  bkgPipelineDescriptor.vertex.bufferCount = 0;
  bkgPipelineDescriptor.cFragment.entryPoint = WGPUStringView{ "fragmentMain", WGPU_STRLEN };
  bkgPipelineDescriptor.cTargets[0].format = this->GetColorTextureFormat();

  auto depthState =
    bkgPipelineDescriptor.EnableDepthStencil(wgpuRenderWindow->GetDepthStencilFormat());
  depthState->depthWriteEnabled =
    this->PreserveDepthBuffer ? WGPUOptionalBool_False : WGPUOptionalBool_True;
  depthState->depthCompare = WGPUCompareFunction_Always;

  bkgPipelineDescriptor.primitive.frontFace = WGPUFrontFace_CCW;
  bkgPipelineDescriptor.primitive.cullMode = WGPUCullMode_Front;
  bkgPipelineDescriptor.primitive.topology = WGPUPrimitiveTopology_TriangleStrip;

  // The shader writes the final color, so pass it through untouched rather than
  // going through the blend constant used by the flat background path.
  bkgPipelineDescriptor.DisableBlending(0);

  // Prepare selection ids output.
  bkgPipelineDescriptor.cTargets[1].format =
    wgpuRenderWindow->GetPreferredSelectorIdsTextureFormat();
  bkgPipelineDescriptor.cFragment.targetCount++;
  bkgPipelineDescriptor.DisableBlending(1);

  std::string shaderSource = backgroundQuadShaderSource;
  std::string declarations;
  std::string colorCode = gradientBackgroundColor;
  vtkSlangShaderManager::StringPairs defines{ { "VTK_BACKGROUND_QUAD", "1" } };
  auto resource = texture ? texture->GetDeviceResource() : nullptr;
  bool useSampler = false;
  if (resource)
  {
    using TextureResource = vtkWebGPURenderTextureDeviceResource;
    if (texture->GetCubeMap() || resource->GetDimension() != TextureResource::DIMENSION_2D ||
      (resource->GetSampleType() != TextureResource::FLOAT &&
        resource->GetSampleType() != TextureResource::UNFILTERABLE_FLOAT))
    {
      vtkErrorMacro("Background textures must be two-dimensional color textures.");
      return;
    }
    declarations = "@group(0) @binding(1) var backgroundTexture: " +
      std::string(TextureResource::GetWGSLTexture2DTypeString(resource->GetSampleType())) + ";\n";
    defines.emplace_back("VTK_BACKGROUND_TEXTURE", "1");
    useSampler = resource->GetSampleType() == TextureResource::FLOAT;
    if (useSampler)
    {
      defines.emplace_back("VTK_BACKGROUND_TEXTURE_FILTERABLE", "1");
      declarations += "@group(0) @binding(2) var backgroundSampler: sampler;\n";
      colorCode = "let color = textureSample(backgroundTexture, backgroundSampler, tcoord);\n";
    }
    else
    {
      // Float32 textures without float32-filterable use nearest-neighbor sampling.
      // textureLoad also lets the automatic layout infer an unfilterable texture binding.
      colorCode = R"(let size = vec2<i32>(textureDimensions(backgroundTexture));
      let pixel = clamp(vec2<i32>(tcoord * vec2<f32>(size)), vec2<i32>(0), size - 1);
      let color = textureLoad(backgroundTexture, pixel, 0);
)";
    }
    // Match a textured overlay over the renderer's solid background, including alpha.
    colorCode +=
      R"(let rgb = select(color.rgb * color.a, color.rgb, hasPremultipliedAlpha(background.flags));
      output.color = vec4<f32>(
      rgb + background.stopColor0.rgb * (1.0 - color.a),
      color.a + background.stopColor0.a * (1.0 - color.a));)";
  }
  vtkWebGPURenderPipelineCache::Substitute(
    shaderSource, "//VTK::Background::Dec", declarations, /*all=*/true);
  vtkWebGPURenderPipelineCache::Substitute(
    shaderSource, "//VTK::Background::Impl", colorCode, /*all=*/true);
  const char* source = vtkWebGPUSlangInternals::GetPassSource(this, GetBackgroundProgram(), defines,
    shaderSource.c_str(), vtkWebGPUSlangInternals::GetGlobalRequest(), this->SlangBackgroundError,
    "BackgroundQuad");
  const auto pipelineKey = wgpuPipelineCache->GetPipelineKey((&bkgPipelineDescriptor), source);
  if (wgpuPipelineCache->GetRenderPipeline(pipelineKey) == nullptr)
  {
    wgpuPipelineCache->CreateRenderPipeline((&bkgPipelineDescriptor), wgpuRenderWindow, source);
  }
  auto pipeline = wgpuPipelineCache->GetRenderPipeline(pipelineKey);
  WGPURenderPipeline wgpuPipeline = pipeline;

  // The pipeline uses an automatic layout, so take the bind group layout from it
  // rather than declaring one separately.
  vtkWebGPU::BindGroupLayout autoLayout =
    vtkWebGPU::BindGroupLayout::Acquire(wgpuRenderPipelineGetBindGroupLayout(wgpuPipeline, 0));
  std::vector<WGPUBindGroupEntry> entries = {
    vtkWebGPUBindGroupInternals::BindingInitializationHelper(
      0, this->BackgroundOptionsBuffer, 0, sizeof(BackgroundOptions))
      .GetAsBinding()
  };
  if (resource)
  {
    entries.push_back(resource->MakeTextureViewBindGroupEntry(1));
    if (useSampler)
    {
      entries.push_back(resource->MakeSamplerBindGroupEntry(2));
    }
  }
  vtkWebGPU::BindGroup bindGroup =
    vtkWebGPU::BindGroup::Acquire(vtkWebGPUBindGroupInternals::MakeBindGroup(
      wgpuConfiguration->GetDevice(), autoLayout, entries, "BackgroundOptionsBindGroup"));

  WGPURenderPassEncoder encoder(this->WGPURenderEncoder);
  wgpuRenderPassEncoderSetPipeline(encoder, wgpuPipeline);
  wgpuRenderPassEncoderSetBindGroup(encoder, 0, bindGroup, 0, nullptr);
  wgpuRenderPassEncoderDraw(encoder, 4, 1, 0, 0);
}

//------------------------------------------------------------------------------
void vtkWebGPURenderer::DeviceRender()
{
  vtkDebugMacro(<< __func__);
  auto* webgpuWindow = vtkWebGPURenderWindow::SafeDownCast(this->RenderWindow);
  if (webgpuWindow == nullptr || webgpuWindow->GetDevice() == nullptr)
  {
    // The window has reported why it has no device; there is nothing to render with.
    return;
  }

  // A selection has its own draw list. Neither replay nor replace the display bundle.
  const bool useRenderBundles = this->UseRenderBundles;
  if (this->Selector)
  {
    this->UseRenderBundles = false;
  }

  // Rendering preparation (camera update, light update, ...) may already have been done by an
  // occlusion culling compute pass (or something else) when pre-rendering some props to fill the z
  // buffer
  if (this->UseRenderBundles)
  {
    this->WarnIfCullingWithRenderBundles();
    // Undo culling for the duration of this frame.
    this->PropArray.clear();
    vtkCollectionSimpleIterator pit;
    vtkProp* prop = nullptr;
    for (this->Props->InitTraversal(pit); (prop = this->Props->GetNextProp(pit));)
    {
      // AllocateTime() diverts a blurred skybox to BackgroundProp instead of
      // PropArray. Leave it there, or it would be drawn twice.
      if (prop->GetVisibility() && prop != this->BackgroundProp)
      {
        this->PropArray.push_back(prop);
      }
    }
  }

  if (this->RenderStage == RenderStageEnum::AwaitingPreparation)
  {
    this->UpdateBuffers();
  }

  this->ConfigureComputePipelines();
  this->PreRenderComputePipelines();
  // Geometry pass
  if (this->Pass != nullptr)
  {
    this->BeginKeepingBackground();
    this->RenderStage = RenderStageEnum::RecordingCommands;
    vtkRenderState s(this);
    s.SetPropArrayAndCount(this->PropArray.data(), static_cast<int>(this->PropArray.size()));
    s.SetFrameBuffer(nullptr);
    this->Pass->Render(&s);
    this->EndKeepingBackground();
    this->RenderStage = RenderStageEnum::Finished;
    // The passes drew the geometry into the color texture of the last image processing stage.
    if (!this->ImageProcessingStages.empty())
    {
      if (auto* wgpuRenderWindow = vtkWebGPURenderWindow::SafeDownCast(this->RenderWindow))
      {
        this->ResolveImageProcessingStages(this->ImageProcessingStages,
          wgpuRenderWindow->GetOffscreenColorAttachmentView(),
          wgpuRenderWindow->GetOffscreenColorTextureFormat());
      }
    }
  }
  else
  {
    this->RecordRenderCommands();
  }

  this->DrawBackgroundInClearPass = true;

  if (this->DeferOverlayProps)
  {
    if (this->ApplyFXAAToFrame)
    {
      this->ApplyFXAA();
    }
    else
    {
      this->RenderPostRasterizationNow();
    }
    this->RenderDeferredProps();
  }

  // The render window renders the post rasterization props once every renderer has drawn. A
  // renderer drawn after this one (on a higher layer, or later on the same one) would then be
  // covered by them, and might have cleared the depth they read: render them now, over this
  // renderer's own frame.
  if (!this->PostRasterizationProps.empty() && this->IsFollowedByAnotherRenderer())
  {
    this->RenderPostRasterizationNow();
  }
  this->UseRenderBundles = useRenderBundles;
}

//------------------------------------------------------------------------------
bool vtkWebGPURenderer::IsFollowedByAnotherRenderer()
{
  auto* window = this->RenderWindow;
  if (window == nullptr || window->GetRenderers() == nullptr)
  {
    return false;
  }
  // vtkRendererCollection::Render() draws the layers in order, each in collection order.
  const int layers = window->GetNumberOfLayers();
  bool seenSelf = false;
  for (auto* renderer : vtk::Range(window->GetRenderers()))
  {
    if (renderer == this)
    {
      seenSelf = true;
      continue;
    }
    const int layer = renderer->GetLayer();
    if (!renderer->GetDraw() || layer < 0 || layer >= layers)
    {
      continue;
    }
    if (layer > this->GetLayer() || (layer == this->GetLayer() && seenSelf))
    {
      return true;
    }
  }
  return false;
}

//------------------------------------------------------------------------------
void vtkWebGPURenderer::RenderPostRasterizationNow()
{
  auto* window = vtkWebGPURenderWindow::SafeDownCast(this->RenderWindow);
  if (window == nullptr || window->CommandEncoder == nullptr)
  {
    return;
  }
  // As vtkWebGPURenderWindow::Frame() does: flush what has been recorded, so that the attachments
  // can be read and sampled, then give the post rasterization props a new command encoder, which
  // the renderers drawn after this one record into too.
  window->SubmitCommandEncoder();
  if (!this->PostRenderComputePipelinesDispatched)
  {
    this->PostRenderComputePipelines();
    this->PostRenderComputePipelinesDispatched = true;
  }
  window->CreateCommandEncoder();
  this->PostRasterizationRender();
}

//------------------------------------------------------------------------------
void vtkWebGPURenderer::RecordRenderCommands()
{
  // A culler records the props that were visible in the previous frame first, and they are left out
  // of the recording of the rest of the frame, so their overlays must still be drawn.
  this->MergeDeferredProps = this->KeepDeferredProps;
  if (!this->MergeDeferredProps)
  {
    this->DeferredProps.clear();
    if (!this->EncodingPropList)
    {
      this->PropOrderBeforeSplit.clear();
    }
  }
  this->KeepDeferredProps = this->EncodingPropList;
  if (auto* wgpuRenderWindow = vtkWebGPURenderWindow::SafeDownCast(this->RenderWindow))
  {
    // This comes before the load operations are chosen, which must keep the blurred background.
    this->BeginKeepingBackground();
    vtkWebGPURenderPassDescriptorInternals renderPassDescriptor(
      { this->GetColorTextureView(), wgpuRenderWindow->GetHardwareSelectorAttachmentView() },
      wgpuRenderWindow->GetDepthStencilView(),
      /*clearColor=*/false, /*clearDepth=*/false, /*clearStencil=*/false);
    // Clear() draws a quad, which loads every attachment and then writes every pixel. When the
    // quad would cover the whole window, the load operations leave the same values for less.
    const bool clearWithLoadOperations = this->CanClearWithLoadOperations();
    if (clearWithLoadOperations)
    {
      // The background quad blends to the background color and writes zero ids, or keeps
      // both for a transparent renderer (see Clear()), writes depth 1, and leaves the stencil
      // alone.
      if (!this->Transparent())
      {
        auto& color = renderPassDescriptor.ColorAttachments[0];
        color.loadOp = WGPULoadOp_Clear;
        color.clearValue = { this->Background[0], this->Background[1], this->Background[2],
          this->BackgroundAlpha };
        auto& ids = renderPassDescriptor.ColorAttachments[1];
        ids.loadOp = WGPULoadOp_Clear;
        ids.clearValue = { 0.0, 0.0, 0.0, 0.0 };
      }
      if (!this->PreserveDepthBuffer)
      {
        renderPassDescriptor.DepthStencilAttachmentInfo.depthLoadOp = WGPULoadOp_Clear;
        renderPassDescriptor.DepthStencilAttachmentInfo.depthClearValue = 1.0f;
      }
    }
    renderPassDescriptor.label =
      WGPUStringView{ "vtkWebGPURenderer::RecordRenderCommands", WGPU_STRLEN };
    if (this->ShouldClearColorTexture())
    {
      renderPassDescriptor.ColorAttachments[0].loadOp = WGPULoadOp_Clear;
    }
    vtkWebGPU::ReleaseAndNull(this->WGPURenderEncoder, wgpuRenderPassEncoderRelease);
    this->WGPURenderEncoder =
      wgpuRenderWindow->NewRenderPass(static_cast<WGPURenderPassDescriptor&>(renderPassDescriptor));
    this->BeginRecording();

    // 1. Draw the background color/texture.
    // updates viewport and scissor rectangles on the render pass encoder.
    this->ActiveCamera->UpdateViewport(this);
    // clear the viewport rectangle to background color, unless the render pass already did.
    if (this->RenderWindow->GetErase() && this->Erase && !clearWithLoadOperations)
    {
      this->Clear();
    }
    // 2. Now render all opaque and translucent props.
    this->UpdateGeometry();
    this->EndKeepingBackground();
    this->EndRecording();
  }
  else
  {
    vtkErrorMacro(
      << "Cannot record render commands because RenderWindow is not a vtkWebGPURenderWindow!");
  }
}

//------------------------------------------------------------------------------
bool vtkWebGPURenderer::CanClearWithLoadOperations()
{
  // A render pass (this->Pass) clears through its own Clear() call, a gradient or a texture
  // needs the quad, and a scissor rectangle limits the quad to part of the viewport.
  if (this->Pass != nullptr || !this->DrawBackgroundInClearPass || this->GradientBackground ||
    !this->RenderWindow->GetErase() || !this->Erase || this->ActiveCamera == nullptr ||
    this->ActiveCamera->GetUseScissor() ||
    (this->TexturedBackground && this->GetCurrentBackgroundTexture() != nullptr))
  {
    return false;
  }
  // Load operations clear the whole attachment, so the viewport has to cover all of it.
  int width = 0, height = 0, originX = 0, originY = 0;
  this->GetTiledSizeAndOrigin(&width, &height, &originX, &originY);
  const int* windowSize = this->RenderWindow->GetActualSize();
  return originX == 0 && originY == 0 && width == windowSize[0] && height == windowSize[1];
}

//------------------------------------------------------------------------------
bool vtkWebGPURenderer::RecordBackground()
{
  auto* wgpuRenderWindow = vtkWebGPURenderWindow::SafeDownCast(this->RenderWindow);
  // With an occlusion culler, the first recording of the frame already drew the background.
  if (!this->BackgroundProp || this->BackgroundImageProcessingStages.empty() ||
    !this->DrawBackgroundInClearPass || !wgpuRenderWindow)
  {
    return false;
  }
  // The OpenGL pass draws the background into a framebuffer without depth. The depth of the window
  // can hold the geometry of the layers below this renderer, which must not hide the background.
  const int* size = wgpuRenderWindow->GetActualSize();
  const auto width = static_cast<std::uint32_t>(std::max(1, size[0]));
  const auto height = static_cast<std::uint32_t>(std::max(1, size[1]));
  const WGPUTextureFormat depthFormat = wgpuRenderWindow->GetDepthStencilFormat();
  if (!this->BackgroundDepthTexture || wgpuTextureGetWidth(this->BackgroundDepthTexture) != width ||
    wgpuTextureGetHeight(this->BackgroundDepthTexture) != height ||
    wgpuTextureGetFormat(this->BackgroundDepthTexture) != depthFormat)
  {
    vtkWebGPU::ReleaseAndNull(this->BackgroundDepthView, wgpuTextureViewRelease);
    vtkWebGPU::ReleaseAndNull(this->BackgroundDepthTexture, wgpuTextureRelease);
    auto* wgpuConfiguration = wgpuRenderWindow->GetWGPUConfiguration();
    this->BackgroundDepthTexture =
      wgpuConfiguration->CreateTexture({ width, height, 1 }, WGPUTextureDimension_2D, depthFormat,
        WGPUTextureUsage_RenderAttachment, 1, "BackgroundDepthTexture");
    this->BackgroundDepthView =
      wgpuConfiguration->CreateView(this->BackgroundDepthTexture, WGPUTextureViewDimension_2D,
        WGPUTextureAspect_All, depthFormat, 0, 1, "BackgroundDepthTextureView");
  }
  this->DrawingBackground = true;
  vtkWebGPURenderPassDescriptorInternals renderPassDescriptor(
    { this->GetColorTextureView(), wgpuRenderWindow->GetHardwareSelectorAttachmentView() },
    this->BackgroundDepthView, /*clearColor=*/false, /*clearDepth=*/true, /*clearStencil=*/true);
  renderPassDescriptor.label = WGPUStringView{ "vtkWebGPURenderer::RecordBackground", WGPU_STRLEN };
  // The color texture of the stage only holds the background of this renderer.
  renderPassDescriptor.ColorAttachments[0].loadOp = WGPULoadOp_Clear;
  vtkWebGPU::ReleaseAndNull(this->WGPURenderEncoder, wgpuRenderPassEncoderRelease);
  this->WGPURenderEncoder =
    wgpuRenderWindow->NewRenderPass(static_cast<WGPURenderPassDescriptor&>(renderPassDescriptor));
  this->RenderStage = RenderStageEnum::RecordingCommands;
  wgpuRenderPassEncoderSetBindGroup(this->WGPURenderEncoder, 0, this->SceneBindGroup, 0, nullptr);
  // The camera pass only sets the viewport of a render pass that it begins itself.
  int vpWidth, vpHeight, vpOriginX, vpOriginY;
  this->GetTiledSizeAndOrigin(&vpWidth, &vpHeight, &vpOriginX, &vpOriginY);
  vpOriginY = size[1] - vpOriginY - vpHeight;
  wgpuRenderPassEncoderSetViewport(this->WGPURenderEncoder, static_cast<float>(vpOriginX),
    static_cast<float>(vpOriginY), static_cast<float>(vpWidth), static_cast<float>(vpHeight), 0.0f,
    1.0f);
  if (vpWidth > 0 && vpHeight > 0)
  {
    wgpuRenderPassEncoderSetScissorRect(this->WGPURenderEncoder,
      static_cast<std::uint32_t>(vpOriginX), static_cast<std::uint32_t>(vpOriginY),
      static_cast<std::uint32_t>(vpWidth), static_cast<std::uint32_t>(vpHeight));
  }

  vtkRenderState s(this);
  s.SetPropArrayAndCount(&this->BackgroundProp, 1);
  s.SetFrameBuffer(nullptr);
  this->BackgroundPass->Render(&s);

  wgpuRenderPassEncoderEnd(this->WGPURenderEncoder);
  vtkWebGPU::ReleaseAndNull(this->WGPURenderEncoder, wgpuRenderPassEncoderRelease);
  this->DrawingBackground = false;

  // The blurred background goes where the geometry is drawn.
  this->ResolveImageProcessingStages(this->BackgroundImageProcessingStages,
    this->GetColorTextureView(), this->GetColorTextureFormat());
  return true;
}

//------------------------------------------------------------------------------
void vtkWebGPURenderer::BeginKeepingBackground()
{
  this->BackgroundRecorded = this->RecordBackground();
  if (this->BackgroundRecorded)
  {
    // Keep the blurred background, but clear the depth, as the OpenGL renderer does. A preserved
    // color buffer makes the renderer transparent, so neither the load operations nor Clear()
    // erase the background.
    this->PreserveColorBufferBeforeBackground = this->PreserveColorBuffer;
    this->PreserveDepthBufferBeforeBackground = this->PreserveDepthBuffer;
    this->PreserveColorBuffer = true;
    this->PreserveDepthBuffer = false;
  }
}

//------------------------------------------------------------------------------
void vtkWebGPURenderer::EndKeepingBackground()
{
  if (this->BackgroundRecorded)
  {
    this->PreserveColorBuffer = this->PreserveColorBufferBeforeBackground;
    this->PreserveDepthBuffer = this->PreserveDepthBufferBeforeBackground;
    this->BackgroundRecorded = false;
  }
}

//------------------------------------------------------------------------------
bool vtkWebGPURenderer::VisiblePropSetChanged()
{
  this->VisibleProps.clear();
  vtkCollectionSimpleIterator pit;
  vtkProp* prop = nullptr;
  for (this->Props->InitTraversal(pit); (prop = this->Props->GetNextProp(pit));)
  {
    if (prop->GetVisibility())
    {
      this->VisibleProps.push_back(prop);
    }
  }
  if (this->VisibleProps == this->LastVisibleProps)
  {
    return false;
  }
  this->LastVisibleProps.swap(this->VisibleProps);
  return true;
}

//------------------------------------------------------------------------------
void vtkWebGPURenderer::InvalidateBundle()
{
  this->RebuildRenderBundle = true;
  // Dropping the handle without releasing leaks the bundle and everything it retains.
  vtkWebGPU::ReleaseAndNull(this->Bundle, wgpuRenderBundleRelease);
}

//------------------------------------------------------------------------------
bool vtkWebGPURenderer::PropSupportsReusingRenderBundle(vtkProp* prop) const
{
  if (!this->CanReuseRenderBundle())
  {
    return false;
  }
  if (auto* webgpuActor = vtkWebGPUActor::SafeDownCast(prop))
  {
    return webgpuActor->SupportRenderBundles();
  }
  else if (auto* actor2D = vtkActor2D::SafeDownCast(prop))
  {
    if (auto* webgpuMapper2D = vtkWebGPUPolyDataMapper2D::SafeDownCast(actor2D->GetMapper()))
    {
      (void)webgpuMapper2D;
      return true;
    }
    else
    {
      return false;
    }
  }
  else
  {
    return false;
  }
}

//------------------------------------------------------------------------------
void vtkWebGPURenderer::AddImageProcessingStage(vtkWebGPUImageProcessingStage* stage)
{
  if (this->DrawingBackground)
  {
    this->BackgroundImageProcessingStages.push_back(stage);
  }
  else
  {
    this->ImageProcessingStages.push_back(stage);
  }
}

//------------------------------------------------------------------------------
void vtkWebGPURenderer::ResolveImageProcessingStages(
  const std::vector<vtkWebGPUImageProcessingStage*>& stages, WGPUTextureView destination,
  WGPUTextureFormat destinationFormat)
{
  // The renderer drew into the last stage, which feeds the one added before it.
  for (std::size_t i = stages.size(); i-- > 0;)
  {
    if (i > 0)
    {
      stages[i]->Resolve(
        this, stages[i - 1]->GetColorTextureView(this), stages[i - 1]->GetColorTextureFormat());
    }
    else
    {
      stages[i]->Resolve(this, destination, destinationFormat);
    }
  }
}

//------------------------------------------------------------------------------
void vtkWebGPURenderer::ConfigurePasses()
{
  this->RequestedShadowMapResolution = 0;
  this->ImageProcessingStages.clear();
  this->BackgroundImageProcessingStages.clear();
  this->DeepFramebufferSize[0] = 0;
  this->DeepFramebufferSize[1] = 0;
  this->RenderStage = RenderStageEnum::ConfiguringPasses;
  vtkRenderState s(this);
  s.SetPropArrayAndCount(nullptr, 0);
  s.SetFrameBuffer(nullptr);
  if (this->Pass != nullptr)
  {
    this->Pass->Render(&s);
  }
  this->OccludeOpaqueGeometryOnly = false;
  if (this->Pass == nullptr && this->UseSSAO && !this->Selector)
  {
    this->OccludeOpaqueGeometryOnly = true;
    // As the OpenGL renderer, occlude the geometry with the SSAO settings of the renderer. The
    // pass only adds its image processing stage here; the renderer draws the props itself.
    if (!this->SSAOPass)
    {
      vtkNew<vtkOpaquePass> ssaoDelegate;
      this->SSAOPass = vtkSmartPointer<vtkWebGPUSSAOPass>::New();
      this->SSAOPass->SetDelegatePass(ssaoDelegate);
    }
    this->SSAOPass->SetRadius(this->SSAORadius);
    this->SSAOPass->SetBias(this->SSAOBias);
    this->SSAOPass->SetKernelSize(this->SSAOKernelSize);
    this->SSAOPass->SetBlur(this->SSAOBlur);
    this->SSAOPass->Render(&s);
  }
  // vtkRenderer::AllocateTime() sets the background prop when the skybox is blurred.
  if (this->BackgroundProp)
  {
    if (!this->BackgroundPass)
    {
      vtkNew<vtkOpaquePass> backgroundOpaquePass;
      vtkNew<vtkWebGPUCameraPass> backgroundCameraPass;
      backgroundCameraPass->SetDelegatePass(backgroundOpaquePass);
      this->BackgroundPass = vtkSmartPointer<vtkWebGPUHexagonalBokehBlurPass>::New();
      this->BackgroundPass->SetDelegatePass(backgroundCameraPass);
    }
    this->BackgroundPass->SetCircleOfConfusionRadius(this->GetSkyboxBlurRadius());
    this->DrawingBackground = true;
    this->BackgroundPass->Render(&s);
    this->DrawingBackground = false;
  }
  const WGPUTextureFormat colorFormat = this->GetColorTextureFormat();
  if (this->LastColorTextureFormat != WGPUTextureFormat_Undefined &&
    colorFormat != this->LastColorTextureFormat)
  {
    // The pipelines of the props target the previous format.
    vtkCollectionSimpleIterator pit;
    vtkProp* prop = nullptr;
    for (this->Props->InitTraversal(pit); (prop = this->Props->GetNextProp(pit));)
    {
      prop->ReleaseGraphicsResources(this->RenderWindow);
    }
    this->InvalidateBundle();
  }
  this->LastColorTextureFormat = colorFormat;
}

//------------------------------------------------------------------------------
void vtkWebGPURenderer::UpdateBuffers()
{
  this->ConfigurePasses();
  this->RenderStage = RenderStageEnum::SyncDeviceResources;
  this->DeviceResourcesSyncTime.Modified();
  this->UpdateEnvironmentMap();
  // The shaders of the props that receive shadows depend on whether shadows are drawn.
  if (!this->ShadowMaps)
  {
    this->ShadowMaps = std::make_unique<vtkWebGPUShadowMaps>();
  }
  if (this->ShadowMaps->Configure(this) != this->LastHasShadows)
  {
    // The scene bind group binds the shadow maps, or their placeholder.
    this->LastHasShadows = this->ShadowMaps->IsActive();
    vtkWebGPU::ReleaseAndNull(this->SceneBindGroup, wgpuBindGroupRelease);
    this->InvalidateBundle();
  }
  this->SetupBindGroupLayouts();
  this->DeepFramebufferPopulated = !this->Selector && this->PrepareDeepFramebuffer();
  if (this->DeepFramebufferPopulated)
  {
    this->DeepFramebuffer->Clear();
  }
  this->UpdateCamera(); // brings the camera's transform matrices up-to-date.
  if (this->TexturedBackground && !this->Transparent())
  {
    if (auto* texture = this->GetCurrentBackgroundTexture())
    {
      // Match vtkOpenGLRenderer's background interpolation and upload before recording.
      texture->InterpolateOn();
      texture->Render(this);
    }
  }
  this->UpdateLightGeometry();
  this->UpdateLights();

  // Render bundle is rebuilt if any mapper needs to re-record render commands.
  if (this->UseRenderBundles)
  {
    if (this->Bundle != nullptr)
    {
      this->RebuildRenderBundle = false;
    }
    else
    {
      this->RebuildRenderBundle = true;
    }
    // Invalidate the bundle when the set of visible props has changed.
    // This handles actor visibility toggles, additions, and removals.
    //
    // This deliberately looks at every prop the renderer owns rather than at
    // PropArray. PropArray is the *culled* list: vtkRenderer installs a
    // vtkFrustumCoverageCuller by default, so AllocateTime() resizes it every
    // frame according to what the camera can currently see. Comparing that
    // against the previous frame's rendered set means any camera motion at all
    // reports a changed prop set and re-records the whole bundle, which is
    // exactly the work render bundles exist to avoid. The visible prop set,
    // by contrast, only changes when the application actually changes it.
    if (this->VisiblePropSetChanged())
    {
      this->InvalidateBundle();
    }
    // Invalidate the bundle if the number of lights has changed
    if (this->LightIDs.size() != this->PreviousLightCount)
    {
      this->InvalidateBundle();
      this->PreviousLightCount = this->LightIDs.size();
    }
  }
  this->ApplyFXAAToFrame = this->ShouldApplyFXAA();
  const bool deferProps = this->ShouldDeferOverlayProps();
  if (this->DeferOverlayProps != deferProps)
  {
    this->DeferOverlayProps = deferProps;
    this->RebuildRenderBundle = true;
  }
  this->UpdateGeometry(); // mappers prepare geometry SSBO and pipeline layout.
  if (!this->DeepFramebufferPopulated)
  {
    // Some props know whether they are translucent only once they have updated
    // (a text actor makes its texture then), so ask again.
    this->DeepFramebufferPopulated = this->PrepareDeepFramebuffer();
    if (this->DeepFramebufferPopulated)
    {
      this->DeepFramebuffer->Clear();
    }
  }

  if (this->ShadowMaps->Allocate(this))
  {
    vtkWebGPU::ReleaseAndNull(this->SceneBindGroup, wgpuBindGroupRelease);
    this->InvalidateBundle();
  }
  this->CreateBuffers();
  this->WriteSceneTransformsBuffer();
  this->WriteLightsBuffer();
  this->WriteIBLUniformBuffer();
  // The shadow maps are drawn with the buffers and the bind group layout of the scene.
  this->ShadowMaps->Update(this);
}

//------------------------------------------------------------------------------
bool vtkWebGPURenderer::HasShadows() const
{
  return this->ShadowMaps && this->ShadowMaps->IsActive();
}

//------------------------------------------------------------------------------
int vtkWebGPURenderer::UpdateGeometry(vtkFrameBufferObjectBase* /*fbo=nullptr*/)
{
  if (this->DrawBackgroundInClearPass)
  {
    this->PropsRendered.clear();
    this->NumberOfPropsRendered = 0;
  }

  // Render background prop (skybox) before all other geometry.
  // vtkRenderer stores skybox actors as BackgroundProp rather than in PropArray.
  if (this->BackgroundProp)
  {
    if (this->BackgroundImageProcessingStages.empty())
    {
      this->BackgroundProp->RenderOpaqueGeometry(this);
    }
    else if (this->RenderStage == RenderStageEnum::SyncDeviceResources)
    {
      // RecordBackground() draws it into the color texture of the background pass.
      this->DrawingBackground = true;
      this->BackgroundProp->RenderOpaqueGeometry(this);
      this->DrawingBackground = false;
    }
  }

  if (this->PropArray.size() == 0)
  {
    return 0;
  }

  // We can render everything because if it was
  // not visible it would not have been put in the
  // list in the first place, and if it was allocated
  // no time (culled) it would have been removed from
  // the list
  // Opaque geometry first:
  this->DeviceRenderOpaqueGeometry();

  // do the render library specific stuff about translucent polygonal geometry.
  // As it can be expensive, do a quick check if we can skip this step
  int hasTranslucentPolygonalGeometry = this->UseDepthPeelingForVolumes;
  for (std::size_t i = 0; !hasTranslucentPolygonalGeometry && i < this->PropArray.size(); i++)
  {
    hasTranslucentPolygonalGeometry = this->PropArray[i]->HasTranslucentPolygonalGeometry();
  }
  if (hasTranslucentPolygonalGeometry)
  {
    this->DeviceRenderTranslucentPolygonalGeometry();
  }

  const bool renderVolumes =
    hasTranslucentPolygonalGeometry == 0 || !this->UseDepthPeelingForVolumes;
  if (this->DeferOverlayProps && this->RenderStage == RenderStageEnum::RecordingCommands)
  {
    // The recording of the rest of a culled frame leaves out the props of the culler's recording,
    // but skip any it draws again so that each overlay is drawn once.
    std::unordered_set<vtkProp*> deferred;
    if (this->MergeDeferredProps)
    {
      for (const DeferredProp& entry : this->DeferredProps)
      {
        deferred.insert(entry.Prop);
      }
    }
    for (vtkProp* prop : this->PropArray)
    {
      if (!this->MergeDeferredProps || deferred.insert(prop).second)
      {
        this->DeferredProps.push_back({ prop, renderVolumes });
      }
    }
  }
  else
  {
    if (renderVolumes)
    {
      for (std::size_t i = 0; i < this->PropArray.size(); i++)
      {
        this->CurrentPropId = static_cast<vtkTypeUInt32>(i);
        this->NumberOfPropsRendered += this->PropArray[i]->RenderVolumetricGeometry(this);
      }
    }
    for (std::size_t i = 0; i < this->PropArray.size(); i++)
    {
      if (auto* actor2D = vtkActor2D::SafeDownCast(this->PropArray[i]))
      {
        if (auto* mapper2D = vtkWebGPUPolyDataMapper2D::SafeDownCast(actor2D->GetMapper()))
        {
          mapper2D->SetPropId(static_cast<vtkTypeUInt32>(i));
        }
      }
      this->CurrentPropId = static_cast<vtkTypeUInt32>(i);
      this->NumberOfPropsRendered += this->PropArray[i]->RenderOverlay(this);
    }
  }
  this->CurrentPropId = NoPropId;

  this->RenderTime.Modified();

  vtkDebugMacro(<< "Rendered " << this->NumberOfPropsRendered << " actors");

  return this->NumberOfPropsRendered;
}

//------------------------------------------------------------------------------
int vtkWebGPURenderer::UpdateOpaquePolygonalGeometry()
{
  vtkDebugMacro(<< __func__ << " " << this->RenderStage);
  this->RecordingTranslucentPass = false;
  int result = 0;
  switch (this->RenderStage)
  {
    case RenderStageEnum::SyncDeviceResources:
    {
      for (std::size_t i = 0; i < this->PropArray.size(); i++)
      {
        if (auto* wgpuActor = vtkWebGPUActor::SafeDownCast(this->PropArray[i]))
        {
          wgpuActor->SetId(static_cast<vtkTypeUInt32>(i));
        }
        this->CurrentPropId = static_cast<vtkTypeUInt32>(i);
        this->PropArray[i]->RenderOpaqueGeometry(this);
      }
      this->CurrentPropId = NoPropId;
      result += static_cast<int>(this->PropArray.size());
    }
    break;
    case RenderStageEnum::RecordingCommands:
    {
      for (std::size_t i = 0; i < this->PropArray.size(); i++)
      {
        int rendered = 0;
        if (this->PropSupportsReusingRenderBundle(this->PropArray[i]))
        {
          rendered = 1;
        }
        else
        {
          this->CurrentPropId = static_cast<vtkTypeUInt32>(i);
          rendered = this->PropArray[i]->RenderOpaqueGeometry(this);
          this->CurrentPropId = NoPropId;
        }
        if (rendered > 0)
        {
          result += rendered;
          this->NumberOfPropsRendered += rendered;
          this->PropsRendered.insert(this->PropArray[i]);
        }
      }
    }
    break;
    default:
      break;
  }
  return result;
}

//------------------------------------------------------------------------------
int vtkWebGPURenderer::UpdateTranslucentPolygonalGeometry()
{
  vtkDebugMacro(<< __func__ << " " << this->RenderStage);
  this->RecordingTranslucentPass = true;
  int result = 0;
  switch (this->RenderStage)
  {
    case RenderStageEnum::SyncDeviceResources:
    {
      for (std::size_t i = 0; i < this->PropArray.size(); i++)
      {
        if (auto* wgpuActor = vtkWebGPUActor::SafeDownCast(this->PropArray[i]))
        {
          wgpuActor->SetId(static_cast<vtkTypeUInt32>(i));
        }
        this->CurrentPropId = static_cast<vtkTypeUInt32>(i);
        this->PropArray[i]->RenderTranslucentPolygonalGeometry(this);
      }
      this->CurrentPropId = NoPropId;
      result += static_cast<int>(this->PropArray.size());
    }
    break;
    case RenderStageEnum::RecordingCommands:
    {
      for (std::size_t i = 0; i < this->PropArray.size(); i++)
      {
        int rendered = 0;
        if (this->PropSupportsReusingRenderBundle(this->PropArray[i]))
        {
          rendered = 1;
        }
        else
        {
          this->CurrentPropId = static_cast<vtkTypeUInt32>(i);
          rendered = this->PropArray[i]->RenderTranslucentPolygonalGeometry(this);
          this->CurrentPropId = NoPropId;
        }
        if (rendered > 0)
        {
          result += rendered;
          this->NumberOfPropsRendered += rendered;
          this->PropsRendered.insert(this->PropArray[i]);
        }
      }
    }
    break;
    default:
      break;
  }
  return result;
}

//------------------------------------------------------------------------------
void vtkWebGPURenderer::ConfigureComputePipelines()
{
  vtkWebGPURenderWindow* webGPURenderWindow =
    vtkWebGPURenderWindow::SafeDownCast(this->GetRenderWindow());

  if (webGPURenderWindow == nullptr)
  {
    return;
  }

  for (const auto& computePipeline : this->NotSetupPreRenderComputePipelines)
  {
    this->ConfigureComputeRenderBuffers(computePipeline);
    this->SetupPreRenderComputePipelines.push_back(computePipeline);
  }

  for (const auto& computePipeline : this->NotSetupPostRenderComputePipelines)
  {
    this->ConfigureComputeRenderBuffers(computePipeline);
    this->SetupPostRenderComputePipelines.push_back(computePipeline);
  }

  // All the pipelines have been setup, we can clear the lists
  this->NotSetupPreRenderComputePipelines.clear();
  this->NotSetupPostRenderComputePipelines.clear();
}

//------------------------------------------------------------------------------
const std::vector<vtkSmartPointer<vtkWebGPUComputePipeline>>&
vtkWebGPURenderer::GetSetupPreRenderComputePipelines()
{
  return this->SetupPreRenderComputePipelines;
}

//------------------------------------------------------------------------------
const std::vector<vtkSmartPointer<vtkWebGPUComputePipeline>>&
vtkWebGPURenderer::GetSetupPostRenderComputePipelines()
{
  return this->SetupPostRenderComputePipelines;
}

//------------------------------------------------------------------------------
void vtkWebGPURenderer::ConfigureComputeRenderBuffers(
  vtkSmartPointer<vtkWebGPUComputePipeline> computePipeline)
{
  vtkActorCollection* actors = this->GetActors();
  actors->InitTraversal();
  while (auto* actor = actors->GetNextItem())
  {
    vtkWebGPUActor* wgpuActor = vtkWebGPUActor::SafeDownCast(actor);
    if (wgpuActor == nullptr)
    {
      continue;
    }

    vtkWebGPUPolyDataMapper* wgpuMapper =
      vtkWebGPUPolyDataMapper::SafeDownCast(wgpuActor->GetMapper());
    if (wgpuMapper == nullptr)
    {
      continue;
    }

    // The passes own the buffers that they write: forget those that they released.
    auto& setupBuffers = wgpuMapper->SetupComputeRenderBuffers;
    setupBuffers.erase(std::remove_if(setupBuffers.begin(), setupBuffers.end(),
                         [](const auto& buffer) { return !buffer; }),
      setupBuffers.end());

    std::vector<vtkSmartPointer<vtkWebGPUComputeRenderBuffer>> renderBufferToRemove;
    // We're using an iterator here because we want to erase ComputeRenderBuffers from the
    // "NotSetup" list as we iterate through that same "NotSetupComputeRenderBuffers" list. Using an
    // iterator allows us to remove from a list we're iterating on thanks to the .erase() method
    // that returns an updated iterator on the next element of the vector after deletion
    for (auto it = wgpuMapper->NotSetupComputeRenderBuffers.begin();
         it != wgpuMapper->NotSetupComputeRenderBuffers.end();)
    {
      vtkSmartPointer<vtkWebGPUComputeRenderBuffer> renderBuffer = *it;
      vtkWeakPointer<vtkWebGPUComputePass> associatedPass = nullptr;

      for (const vtkSmartPointer<vtkWebGPUComputePass>& computePass :
        computePipeline->GetComputePasses())
      {
        const vtkSmartPointer<vtkWebGPUComputePass>& associatedComputePass =
          renderBuffer->GetAssociatedComputePass();
        if (computePass == associatedComputePass)
        {
          associatedPass = computePass;

          break;
        }
      }

      if (associatedPass == nullptr)
      {
        // The compute pass that uses the render buffer wasn't found. The render buffer must be used
        // in another compute pipeline
        it++;
        continue;
      }

      renderBuffer->SetMode(vtkWebGPUComputeBuffer::BufferMode::READ_WRITE_COMPUTE_STORAGE);

      bool erased = false;
      if (renderBuffer->GetPointBufferAttribute() !=
        vtkWebGPUPolyDataMapper::PointDataAttributes::POINT_UNDEFINED)
      {
        // Point data attribute

        vtkWebGPUPolyDataMapper::PointDataAttributes bufferAttribute =
          renderBuffer->GetPointBufferAttribute();

        renderBuffer->SetByteSize(wgpuMapper->GetPointAttributeByteSize(bufferAttribute));
        renderBuffer->SetRenderBufferOffset(0);
        renderBuffer->SetRenderBufferElementCount(
          wgpuMapper->GetPointAttributeByteSize(bufferAttribute) /
          wgpuMapper->GetPointAttributeElementSize(bufferAttribute));

        renderBuffer->SetWebGPUBuffer(wgpuMapper->GetPointDataWGPUBuffer(bufferAttribute));

        // The compute pass writes the buffer of the mapper from now on.
        wgpuMapper->SetupComputeRenderBuffers.emplace_back(renderBuffer);
        it = wgpuMapper->NotSetupComputeRenderBuffers.erase(it);
        erased = true;
      }
      else if (renderBuffer->GetCellBufferAttribute() != vtkWebGPUPolyDataMapper::CELL_UNDEFINED)
      {
        // Cell data attribute

        vtkWebGPUPolyDataMapper::CellDataAttributes bufferAttribute =
          renderBuffer->GetCellBufferAttribute();

        renderBuffer->SetByteSize(wgpuMapper->GetCellAttributeByteSize(bufferAttribute));
        renderBuffer->SetRenderBufferOffset(0);
        renderBuffer->SetRenderBufferElementCount(
          wgpuMapper->GetCellAttributeByteSize(bufferAttribute) /
          wgpuMapper->GetCellAttributeElementSize(bufferAttribute));

        renderBuffer->SetWebGPUBuffer(wgpuMapper->GetCellDataWGPUBuffer(bufferAttribute));

        // Erasing the element. erase() returns the iterator on the next element after removal
        wgpuMapper->SetupComputeRenderBuffers.emplace_back(renderBuffer);
        it = wgpuMapper->NotSetupComputeRenderBuffers.erase(it);
        erased = true;
      }
      else
      {
        vtkLog(ERROR,
          "Could not determine the attribute represented by the render buffer with label "
            << renderBuffer->GetLabel());
      }

      if (!erased)
      {
        // We only want to ++ the iterator if we didn't erase an element. If we erased an element,
        // we already got the next iterator with the value returned by erase()
        it++;
      }

      associatedPass->Internals->SetupRenderBuffer(renderBuffer);
    }
  }
}

//------------------------------------------------------------------------------
// Ask lights to load themselves into graphics pipeline.
int vtkWebGPURenderer::UpdateLights()
{
  vtkLightCollection* lc = this->GetLights();
  vtkLight* light;

  int lightingComplexity = LightingComplexityEnum::NoLighting;
  std::size_t lightsUsed = 0;

  vtkMTimeType ltime = lc->GetMTime();
  this->LightIDs.clear();

  vtkCollectionSimpleIterator sit;
  int lightID = 0;
  for (lc->InitTraversal(sit); (light = lc->GetNextLight(sit)); ++lightID)
  {
    vtkTypeBool on = light->GetSwitch();
    if (on)
    {
      ltime = vtkMath::Max(ltime, light->GetMTime());
      this->LightIDs.emplace_back(lightID);
      light->Render(this, 0);
      lightsUsed++;
      if (lightingComplexity == LightingComplexityEnum::NoLighting)
      {
        lightingComplexity = LightingComplexityEnum::Headlight;
      }
    }

    if (lightingComplexity == LightingComplexityEnum::Headlight &&
      (lightsUsed > 1 || light->GetLightType() != VTK_LIGHT_TYPE_HEADLIGHT))
    {
      lightingComplexity = LightingComplexityEnum::Directional;
    }
    if (lightingComplexity < LightingComplexityEnum::Positional && (light->GetPositional()))
    {
      lightingComplexity = LightingComplexityEnum::Positional;
    }
  }

  if (this->GetUseImageBasedLighting() && this->GetEnvironmentTexture() && lightingComplexity == 0)
  {
    lightingComplexity = LightingComplexityEnum::Headlight;
  }

  // create alight if needed
  if (!lightsUsed)
  {
    if (this->AutomaticLightCreation)
    {
      vtkDebugMacro(<< "No lights are on, creating one.");
      this->CreateLight();
      lc->InitTraversal(sit);
      light = lc->GetNextLight(sit);
      ltime = lc->GetMTime();
      light->Render(this, 0);
      lightsUsed = 1;
      this->LightIDs.emplace_back(0);
      lightingComplexity = light->GetLightType() == VTK_LIGHT_TYPE_HEADLIGHT
        ? LightingComplexityEnum::Headlight
        : LightingComplexityEnum::Directional;
      ltime = vtkMath::Max(ltime, light->GetMTime());
    }
  }

  if (lightingComplexity != this->LightingComplexity || lightsUsed != this->NumberOfLightsUsed)
  {
    this->LightingComplexity = lightingComplexity;
    this->NumberOfLightsUsed = lightsUsed;
    this->LightingUpdateTime = ltime;
  }

  // for lighting complexity 2,3 camera has an impact
  vtkCamera* cam = this->GetActiveCamera();
  if (this->LightingComplexity > 1)
  {
    ltime = vtkMath::Max(ltime, cam->GetMTime());
  }

  if (ltime <= this->LightingUploadTimestamp.GetMTime())
  {
    return static_cast<int>(this->NumberOfLightsUsed);
  }

  this->LightingUpdateTime = ltime;
  return static_cast<int>(this->NumberOfLightsUsed);
}

//------------------------------------------------------------------------------
void vtkWebGPURenderer::SetEnvironmentTexture(vtkTexture* texture, bool isSRGB /*=false*/)
{
  if (this->EnvironmentIsSRGB != isSRGB)
  {
    this->EnvironmentIsSRGB = isSRGB;
    this->Modified();
  }
  this->Superclass::SetEnvironmentTexture(texture, isSRGB);
}

//------------------------------------------------------------------------------
vtkWebGPUDeepFramebuffer* vtkWebGPURenderer::GetDeepFramebuffer()
{
  if (this->DeepFramebuffer == nullptr)
  {
    this->DeepFramebuffer = vtk::TakeSmartPointer(vtkWebGPUDeepFramebuffer::New());
  }
  return this->DeepFramebuffer;
}

void vtkWebGPURenderer::SetDeepFramebufferAverageLayersPerPixel(vtkTypeUInt32 layers)
{
  auto* framebuffer = this->GetDeepFramebuffer();
  const auto previous = framebuffer->GetMTime();
  framebuffer->SetAverageLayersPerPixel(layers);
  if (framebuffer->GetMTime() != previous)
  {
    this->Modified();
  }
}

vtkTypeUInt32 vtkWebGPURenderer::GetDeepFramebufferAverageLayersPerPixel()
{
  return this->GetDeepFramebuffer()->GetAverageLayersPerPixel();
}

void vtkWebGPURenderer::SetDeepFramebufferMaximumMemoryInBytes(vtkTypeUInt64 bytes)
{
  auto* framebuffer = this->GetDeepFramebuffer();
  const auto previous = framebuffer->GetMTime();
  framebuffer->SetMaximumMemoryInBytes(bytes);
  if (framebuffer->GetMTime() != previous)
  {
    this->Modified();
  }
}

vtkTypeUInt64 vtkWebGPURenderer::GetDeepFramebufferMaximumMemoryInBytes()
{
  return this->GetDeepFramebuffer()->GetMaximumMemoryInBytes();
}

void vtkWebGPURenderer::SetDeepFramebufferAutoResize(bool enable)
{
  auto* framebuffer = this->GetDeepFramebuffer();
  if (framebuffer->GetAutoResize() != enable)
  {
    framebuffer->SetAutoResize(enable);
    this->Modified();
  }
}

bool vtkWebGPURenderer::GetDeepFramebufferAutoResize()
{
  return this->GetDeepFramebuffer()->GetAutoResize();
}

int vtkWebGPURenderer::ReadDeepFramebufferStatistics(bool wait)
{
  if (this->DeepFramebufferFailed)
  {
    return vtkWebGPUDeepFramebuffer::ReadbackFailed;
  }
  if (!this->UseDeepFramebufferTransparency || !this->DeepFramebufferPopulated)
  {
    return vtkWebGPUDeepFramebuffer::Complete;
  }
  return this->DeepFramebuffer->ReadStatistics(wait);
}

void vtkWebGPURenderer::UpdateDeepFramebufferStatistics()
{
  if (this->UseDeepFramebufferTransparency && this->DeepFramebufferPopulated &&
    !this->DeepFramebufferFailed)
  {
    this->DeepFramebuffer->RequestStatistics();
  }
}

bool vtkWebGPURenderer::PrepareDeepFramebuffer()
{
  if (!this->UseDeepFramebufferTransparency)
  {
    return false;
  }
  this->DeepFramebufferFailed = false;

  bool hasTranslucentGeometry = false;
  for (auto* prop : this->PropArray)
  {
    if (prop->HasTranslucentPolygonalGeometry())
    {
      hasTranslucentGeometry = true;
      break;
    }
  }
  if (!hasTranslucentGeometry)
  {
    return false;
  }
  auto* wgpuRenderWindow = vtkWebGPURenderWindow::SafeDownCast(this->GetRenderWindow());
  if (wgpuRenderWindow == nullptr)
  {
    return false;
  }

  this->GetDeepFramebuffer()->SetWGPUConfiguration(wgpuRenderWindow->GetWGPUConfiguration());

  // A render pass may draw the geometry into attachments of its own size.
  const int* size = (this->DeepFramebufferSize[0] > 0 && this->DeepFramebufferSize[1] > 0)
    ? this->DeepFramebufferSize
    : wgpuRenderWindow->GetSize();
  const int width = size[0];
  const int height = size[1];
  const auto generation = this->DeepFramebuffer->GetAllocationGeneration();
  if (!this->DeepFramebuffer->Resize(width, height))
  {
    vtkWarningMacro(<< "Could not allocate a deep framebuffer for " << width << "x" << height
                    << "; falling back to ordinary translucent blending.");
    this->UseDeepFramebufferTransparency = false;
    this->DeepFramebufferFailed = true;
    this->InvalidateBundle();
    return false;
  }

  if (generation != this->DeepFramebuffer->GetAllocationGeneration())
  {
    this->InvalidateBundle();
    // CreateBuffers() creates it again, once the shadow maps it binds are allocated too.
    vtkWebGPU::ReleaseAndNull(this->SceneBindGroup, wgpuBindGroupRelease);
  }
  return true;
}

void vtkWebGPURenderer::ReleaseGraphicsResources(vtkWindow* w)
{
  if (this->FXAAFilter)
  {
    this->FXAAFilter->ReleaseGraphicsResources();
  }
  this->DeferredProps.clear();
  this->KeepDeferredProps = false;
  this->MergeDeferredProps = false;
  this->PropOrderBeforeSplit.clear();
  this->Superclass::ReleaseGraphicsResources(w);
  if (w && this->Pass)
  {
    this->Pass->ReleaseGraphicsResources(w);
  }
  if (w && this->BackgroundPass)
  {
    this->BackgroundPass->ReleaseGraphicsResources(w);
  }
  if (w && this->SSAOPass)
  {
    this->SSAOPass->ReleaseGraphicsResources(w);
  }
  if (this->SurfaceLIC)
  {
    this->SurfaceLIC->ReleaseGraphicsResources(w);
  }
  // These are owned references. Dropping the pointer does not release them; the
  // wgpu:: wrapper members these replaced did that in their destructor.
  vtkWebGPU::ReleaseAndNull(this->Bundle, wgpuRenderBundleRelease);
  vtkWebGPU::ReleaseAndNull(this->WGPUBundleEncoder, wgpuRenderBundleEncoderRelease);
  vtkWebGPU::ReleaseAndNull(this->WGPURenderEncoder, wgpuRenderPassEncoderRelease);
  vtkWebGPU::ReleaseAndNull(this->SceneTransformBuffer, wgpuBufferRelease);
  vtkWebGPU::ReleaseAndNull(this->SceneLightsBuffer, wgpuBufferRelease);
  vtkWebGPU::ReleaseAndNull(this->IBLUniformBuffer, wgpuBufferRelease);
  if (this->EnvironmentMap)
  {
    this->EnvironmentMap->ReleaseGraphicsResources();
  }
  if (this->ShadowMaps)
  {
    this->ShadowMaps->ReleaseGraphicsResources();
  }
  this->ImageBasedLightingReady = false;
  vtkWebGPU::ReleaseAndNull(this->BackgroundOptionsBuffer, wgpuBufferRelease);
  vtkWebGPU::ReleaseAndNull(this->SceneBindGroup, wgpuBindGroupRelease);
  vtkWebGPU::ReleaseAndNull(this->SceneBindGroupLayout, wgpuBindGroupLayoutRelease);
  vtkWebGPU::ReleaseAndNull(this->DeepFramebufferResolveBindGroup, wgpuBindGroupRelease);
  vtkWebGPU::ReleaseAndNull(
    this->DeepFramebufferResolveBindGroupLayout, wgpuBindGroupLayoutRelease);
  vtkWebGPU::ReleaseAndNull(this->DeepFramebufferDepthView, wgpuTextureViewRelease);
  this->DeepFramebufferDepthTexture = nullptr;
  vtkWebGPU::ReleaseAndNull(this->BackgroundDepthView, wgpuTextureViewRelease);
  vtkWebGPU::ReleaseAndNull(this->BackgroundDepthTexture, wgpuTextureRelease);
  this->DeepFramebufferResolveKey.clear();
  for (auto& placeholder : this->DeepFramebufferPlaceholders)
  {
    vtkWebGPU::ReleaseAndNull(placeholder, wgpuBufferRelease);
  }
  if (this->DeepFramebuffer != nullptr)
  {
    this->DeepFramebuffer->ReleaseGraphicsResources();
  }
}

//------------------------------------------------------------------------------
void vtkWebGPURenderer::PreRenderComputePipelines()
{
  // Executing the compute pipelines before the rendering so that the
  // render can take the compute pipelines results into account
  for (vtkWebGPUComputePipeline* pipeline : this->SetupPreRenderComputePipelines)
  {
    pipeline->DispatchAllPasses();
    pipeline->Update();
  }
}

//------------------------------------------------------------------------------
void vtkWebGPURenderer::PostRenderComputePipelines()
{
  if (this->PostRenderComputePipelinesDispatched)
  {
    // Already dispatched this frame, before rendering the post rasterization props early
    // (RenderPostRasterizationNow()).
    this->PostRenderComputePipelinesDispatched = false;
    return;
  }
  // Executing the compute pipelines before the rendering so that the
  // render can take the compute pipelines results into account
  for (const auto& pipeline : this->SetupPostRenderComputePipelines)
  {
    pipeline->DispatchAllPasses();
    pipeline->Update();
  }
}

//------------------------------------------------------------------------------
WGPUCommandBuffer vtkWebGPURenderer::EncodePropListRenderCommand(vtkProp** propList, int listLength)
{
  this->UpdateBuffers();

  // Because all the command encoding / rendering function use the props of the this->PropArray
  // list, we're going to replace the list so that only the props we're interested in are rendered.
  // We need to backup the original list though to restore it afterwards
  std::vector<vtkProp*> propArrayBackup = this->PropArray;
  if (this->DeferOverlayProps)
  {
    this->PropOrderBeforeSplit = propArrayBackup;
  }

  this->PropArray.resize(listLength);
  for (int i = 0; i < listLength; i++)
  {
    this->PropArray[i] = propList[i];
  }

  this->EncodingPropList = true;
  this->RecordRenderCommands();
  this->EncodingPropList = false;

  // Restoring
  this->PropArray = propArrayBackup;

  vtkWebGPURenderWindow* renderWindow =
    vtkWebGPURenderWindow::SafeDownCast(this->GetRenderWindow());
  WGPUCommandEncoder commandEncoder = renderWindow->GetCommandEncoder();
  vtkWebGPU::CommandBuffer commandBuffer =
    vtkWebGPU::CommandBuffer::Acquire(wgpuCommandEncoderFinish(commandEncoder, nullptr));

  // The command encoder of the render window has finished so we need to recreate a new one so that
  // it's ready to be used again by someone else
  renderWindow->CreateCommandEncoder();

  this->DrawBackgroundInClearPass = false;
  return commandBuffer.Release();
}

//------------------------------------------------------------------------------
void vtkWebGPURenderer::BeginRecording()
{
  vtkDebugMacro(<< __func__);
  this->RenderStage = RenderStageEnum::RecordingCommands;
  assert(this->WGPURenderEncoder != nullptr);

  WGPURenderPassEncoder renderEncoder(this->WGPURenderEncoder);
#if !defined(NDEBUG) && !defined(__EMSCRIPTEN__)
  wgpuRenderPassEncoderPushDebugGroup(
    renderEncoder, WGPUStringView{ "Renderer start encoding", WGPU_STRLEN });
#endif
  wgpuRenderPassEncoderSetBindGroup(renderEncoder, 0, this->SceneBindGroup, 0, nullptr);
  if (this->UseRenderBundles && this->RebuildRenderBundle)
  {
    // destroy previous bundle.
    vtkWebGPU::ReleaseAndNull(this->Bundle, wgpuRenderBundleRelease);
    // create a new bundle encoder.
    const std::string label = this->GetObjectDescription();
    auto wgpuRenderWindow = vtkWebGPURenderWindow::SafeDownCast(this->GetRenderWindow());
    const std::vector<WGPUTextureFormat> colorFormats = { this->GetColorTextureFormat(),
      wgpuRenderWindow->GetPreferredSelectorIdsTextureFormat() };
    WGPURenderBundleEncoderDescriptor bundleEncDesc = WGPU_RENDER_BUNDLE_ENCODER_DESCRIPTOR_INIT;
    bundleEncDesc.colorFormatCount = colorFormats.size();
    bundleEncDesc.colorFormats = colorFormats.data();
    bundleEncDesc.depthStencilFormat = wgpuRenderWindow->GetDepthStencilFormat();
    bundleEncDesc.sampleCount =
      1; // multi-sampling only works for 1 or 4 samples on some implementations.
    bundleEncDesc.depthReadOnly = false;
    bundleEncDesc.stencilReadOnly = false;
    bundleEncDesc.label = vtkWebGPUMakeStringView(label);
    bundleEncDesc.nextInChain = nullptr;
    vtkWebGPU::ReleaseAndNull(this->WGPUBundleEncoder, wgpuRenderBundleEncoderRelease);
    this->WGPUBundleEncoder = wgpuRenderWindow->NewRenderBundleEncoder(bundleEncDesc);
    wgpuRenderBundleEncoderSetBindGroup(
      this->WGPUBundleEncoder, 0, this->SceneBindGroup, 0, nullptr);
    this->RenderBundleBuildTime.Modified();
  }
  else
  {
    vtkWebGPU::ReleaseAndNull(this->WGPUBundleEncoder, wgpuRenderBundleEncoderRelease);
  }
}

//------------------------------------------------------------------------------
void vtkWebGPURenderer::SetupBindGroupLayouts()
{
  auto wgpuRenderWindow = vtkWebGPURenderWindow::SafeDownCast(this->GetRenderWindow());
  WGPUDevice device = wgpuRenderWindow->GetDevice();
  const bool useIBL = this->ImageBasedLightingReady;
  // The shadow entries add a uniform buffer, three textures and two samplers to the limits of the
  // fragment stage: they are only in the layout while the renderer draws shadows.
  const bool useShadows = this->HasShadows();
  if (this->SceneBindGroupLayout == nullptr || useIBL != this->LastUseIBL ||
    useShadows != this->LastShadowLayout)
  {
    this->LastUseIBL = useIBL;
    this->LastShadowLayout = useShadows;
    vtkWebGPU::ReleaseAndNull(this->SceneBindGroupLayout, wgpuBindGroupLayoutRelease);
    vtkWebGPU::ReleaseAndNull(this->SceneBindGroup, wgpuBindGroupRelease);
    using LayoutEntry = vtkWebGPUBindGroupLayoutInternals::LayoutEntryInitializationHelper;
    std::vector<WGPUBindGroupLayoutEntry> entries;
    // SceneTransforms
    entries.emplace_back(LayoutEntry{
      0, WGPUShaderStage_Vertex | WGPUShaderStage_Fragment, WGPUBufferBindingType_Uniform });
    // SceneLights
    entries.emplace_back(
      LayoutEntry{ 1, WGPUShaderStage_Fragment, WGPUBufferBindingType_ReadOnlyStorage });
    // Deep framebuffer head pointers, fragment nodes and fragment counter
    for (std::uint32_t binding = 2; binding < 5; ++binding)
    {
      entries.emplace_back(
        LayoutEntry{ binding, WGPUShaderStage_Fragment, WGPUBufferBindingType_Storage });
    }
    if (useIBL)
    {
      entries.emplace_back(
        LayoutEntry{ 5, WGPUShaderStage_Fragment, WGPUSamplerBindingType_Filtering });
      entries.emplace_back(LayoutEntry{
        6, WGPUShaderStage_Fragment, WGPUTextureSampleType_Float, WGPUTextureViewDimension_Cube });
      entries.emplace_back(LayoutEntry{
        7, WGPUShaderStage_Fragment, WGPUTextureSampleType_Float, WGPUTextureViewDimension_Cube });
      entries.emplace_back(LayoutEntry{
        8, WGPUShaderStage_Fragment, WGPUTextureSampleType_Float, WGPUTextureViewDimension_2D });
      entries.emplace_back(
        LayoutEntry{ 9, WGPUShaderStage_Fragment, WGPUBufferBindingType_Uniform });
      entries.emplace_back(
        LayoutEntry{ 10, WGPUShaderStage_Fragment, WGPUBufferBindingType_ReadOnlyStorage });
    }
    // Shadow parameters, shadow maps and their sampler
    if (useShadows)
    {
      vtkWebGPUShadowMaps::AddLayoutEntries(entries);
    }

    this->SceneBindGroupLayout = vtkWebGPUBindGroupLayoutInternals::MakeBindGroupLayout(
      device, entries, "SceneBindGroupLayout");
  }
}

//------------------------------------------------------------------------------
void vtkWebGPURenderer::SetupSceneBindGroup()
{
  vtkWebGPU::ReleaseAndNull(this->SceneBindGroup, wgpuBindGroupRelease);
  this->SceneBindGroup =
    this->CreateSceneBindGroup(this->SceneTransformBuffer, /*drawingShadowMaps=*/false);
}

//------------------------------------------------------------------------------
WGPUBindGroup vtkWebGPURenderer::CreateSceneBindGroup(
  WGPUBuffer sceneTransforms, bool drawingShadowMaps)
{
  auto wgpuRenderWindow = vtkWebGPURenderWindow::SafeDownCast(this->GetRenderWindow());
  WGPUDevice device = wgpuRenderWindow->GetDevice();

  // Calculate current buffer sizes to bind
  const auto transformSize = vtkWebGPUCamera::GetCacheSizeBytes();
  const auto transformSizePadded = vtkWebGPUConfiguration::Align(transformSize, 32);
  const auto lightCount = std::max(std::size_t(1), this->LightIDs.size());
  const auto lightSize = 16 + lightCount * vtkWebGPULight::GetCacheSizeBytes();
  const auto lightSizePadded = vtkWebGPUConfiguration::Align(lightSize, 32);

  std::vector<WGPUBindGroupEntry> entries;
  WGPUBindGroupEntry entry0 = WGPU_BIND_GROUP_ENTRY_INIT;
  entry0.binding = 0;
  entry0.buffer = sceneTransforms;
  entry0.offset = 0;
  entry0.size = transformSizePadded;
  entries.push_back(entry0);

  WGPUBindGroupEntry entry1 = WGPU_BIND_GROUP_ENTRY_INIT;
  entry1.binding = 1;
  entry1.buffer = this->SceneLightsBuffer;
  entry1.offset = 0;
  // The whole buffer: the bind group can outlive a light count that the buffer still has room for.
  entry1.size = std::max<std::uint64_t>(lightSizePadded, this->AllocatedLightsBufferSize);
  entries.push_back(entry1);

  for (int placeholder = 0; placeholder < 3; ++placeholder)
  {
    if (this->DeepFramebufferPlaceholders[placeholder] != nullptr)
    {
      continue;
    }
    if (auto* config = wgpuRenderWindow->GetWGPUConfiguration())
    {
      const std::string label = "DeepFramebufferPlaceholder" + std::to_string(placeholder);
      // As big as the shaders require of the buffer it stands in for, or a frame with
      // translucent geometry drawn before the deep framebuffer exists is rejected.
      this->DeepFramebufferPlaceholders[placeholder] =
        config->CreateBuffer(vtkWebGPUDeepFramebuffer::GetMinimumBindingSize(placeholder),
          static_cast<WGPUBufferUsage>(WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst), false,
          label.c_str());
    }
    if (this->DeepFramebufferPlaceholders[placeholder] == nullptr)
    {
      vtkErrorMacro(<< "Could not allocate a deep framebuffer placeholder buffer.");
      return nullptr;
    }
  }
  WGPUBuffer abuffers[3] = { this->DeepFramebufferPlaceholders[0],
    this->DeepFramebufferPlaceholders[1], this->DeepFramebufferPlaceholders[2] };
  if (this->DeepFramebuffer != nullptr && this->DeepFramebuffer->GetHeadPointersBuffer() != nullptr)
  {
    abuffers[0] = this->DeepFramebuffer->GetHeadPointersBuffer();
    abuffers[1] = this->DeepFramebuffer->GetFragmentNodesBuffer();
    abuffers[2] = this->DeepFramebuffer->GetFragmentCounterBuffer();
  }
  for (std::uint32_t abufferBinding = 0; abufferBinding < 3; ++abufferBinding)
  {
    WGPUBindGroupEntry abufferEntry = WGPU_BIND_GROUP_ENTRY_INIT;
    abufferEntry.binding = 2 + abufferBinding;
    abufferEntry.buffer = abuffers[abufferBinding];
    abufferEntry.offset = 0;
    abufferEntry.size = wgpuBufferGetSize(abuffers[abufferBinding]);
    entries.push_back(abufferEntry);
  }
  if (this->LastUseIBL && this->IBLUniformBuffer)
  {
    using Binding = vtkWebGPUBindGroupInternals::BindingInitializationHelper;
    auto& map = *this->EnvironmentMap;
    entries.emplace_back(Binding{ 5, map.GetSampler() }.GetAsBinding());
    entries.emplace_back(Binding{ 6, map.GetPrefilterView() }.GetAsBinding());
    entries.emplace_back(Binding{ 7, map.GetIrradianceView() }.GetAsBinding());
    entries.emplace_back(Binding{ 8, map.GetLookupTableView() }.GetAsBinding());
    entries.emplace_back(Binding{ 9, this->IBLUniformBuffer, 0, sizeof(IBLBlock) }.GetAsBinding());
    entries.emplace_back(
      Binding{ 10, map.GetHarmonicsBuffer(), 0, vtkWebGPUEnvironmentMap::GetHarmonicsBufferSize() }
        .GetAsBinding());
  }
  if (this->LastShadowLayout)
  {
    this->ShadowMaps->AddBindGroupEntries(entries, drawingShadowMaps);
  }

  WGPUBindGroupDescriptor descriptor = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
  descriptor.label = WGPUStringView{ "SceneBindGroup", WGPU_STRLEN };
  descriptor.layout = this->SceneBindGroupLayout;
  descriptor.entryCount = static_cast<uint32_t>(entries.size());
  descriptor.entries = entries.data();

  return wgpuDeviceCreateBindGroup(device, &descriptor);
}

//------------------------------------------------------------------------------
void vtkWebGPURenderer::ResolveDeepFramebuffer(
  WGPURenderPassEncoder encoder, WGPUTexture depthTexture)
{
  if (!this->UseDeepFramebufferTransparency || this->DeepFramebuffer == nullptr)
  {
    return;
  }
  this->DeepFramebufferFailed = true;
  auto* wgpuRenderWindow = vtkWebGPURenderWindow::SafeDownCast(this->GetRenderWindow());
  if (wgpuRenderWindow == nullptr)
  {
    return;
  }
  WGPUDevice device = wgpuRenderWindow->GetDevice();
  auto* pipelineCache = wgpuRenderWindow->GetWGPUPipelineCache();

  const std::string pipelineLabel = "DeepFramebufferResolve-" + this->GetObjectDescription();
  if (this->DeepFramebufferResolveBindGroupLayout == nullptr)
  {
    using LayoutEntry = vtkWebGPUBindGroupLayoutInternals::LayoutEntryInitializationHelper;
    this->DeepFramebufferResolveBindGroupLayout =
      vtkWebGPUBindGroupLayoutInternals::MakeBindGroupLayout(device,
        { LayoutEntry{
          0, WGPUShaderStage_Fragment, WGPUTextureSampleType_Depth, WGPUTextureViewDimension_2D } },
        pipelineLabel + "-OpaqueDepthLayout");
  }
  if (this->DeepFramebufferDepthTexture != depthTexture ||
    this->DeepFramebufferResolveBindGroup == nullptr)
  {
    vtkWebGPU::ReleaseAndNull(this->DeepFramebufferResolveBindGroup, wgpuBindGroupRelease);
    vtkWebGPU::ReleaseAndNull(this->DeepFramebufferDepthView, wgpuTextureViewRelease);
    this->DeepFramebufferDepthTexture = depthTexture;
    WGPUTextureViewDescriptor viewDescriptor = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
    viewDescriptor.aspect = WGPUTextureAspect_DepthOnly;
    this->DeepFramebufferDepthView =
      wgpuRenderWindow->GetWGPUConfiguration()->CreateView(depthTexture, viewDescriptor);
    this->DeepFramebufferResolveBindGroup = vtkWebGPUBindGroupInternals::MakeBindGroup(device,
      this->DeepFramebufferResolveBindGroupLayout, { { 0, this->DeepFramebufferDepthView } },
      pipelineLabel + "-OpaqueDepth");
  }
  if (this->DeepFramebufferResolveBindGroup == nullptr)
  {
    vtkErrorMacro(<< "Could not bind the opaque depth buffer for transparency resolution.");
    return;
  }
  vtkWebGPURenderPipelineDescriptorInternals pipelineDesc;
  pipelineDesc.label = vtkWebGPUMakeStringView(pipelineLabel);
  pipelineDesc.vertex.entryPoint = WGPUStringView{ "resolveVertexMain", WGPU_STRLEN };
  pipelineDesc.vertex.bufferCount = 0;
  pipelineDesc.cFragment.entryPoint = WGPUStringView{ "resolveFragmentMain", WGPU_STRLEN };
  pipelineDesc.primitive.topology = WGPUPrimitiveTopology_TriangleStrip;

  pipelineDesc.cFragment.targetCount = 2;
  pipelineDesc.cTargets[0].format =
    this->DeepFramebufferResolveFormat != WGPUTextureFormat_Undefined
    ? this->DeepFramebufferResolveFormat
    : this->GetColorTextureFormat();
  pipelineDesc.cTargets[1].format = wgpuRenderWindow->GetPreferredSelectorIdsTextureFormat();
  // The nearest translucent fragment's selection ids, unless a surface LIC reads the ids
  // target: there they would replace what the opaque surfaces' hooks wrote for it (and
  // selection does not work while it is on).
  pipelineDesc.cTargets[1].writeMask =
    this->SurfaceLIC ? WGPUColorWriteMask_None : WGPUColorWriteMask_All;
  auto* blend = pipelineDesc.EnableBlending(0);
  blend->color.srcFactor = WGPUBlendFactor_One;
  blend->color.dstFactor = WGPUBlendFactor_OneMinusSrcAlpha;
  blend->color.operation = WGPUBlendOperation_Add;
  blend->alpha.srcFactor = WGPUBlendFactor_One;
  blend->alpha.dstFactor = WGPUBlendFactor_OneMinusSrcAlpha;
  blend->alpha.operation = WGPUBlendOperation_Add;

  std::vector<WGPUBindGroupLayout> layouts = { this->SceneBindGroupLayout,
    this->DeepFramebufferResolveBindGroupLayout };
  vtkWebGPU::PipelineLayout pipelineLayout =
    vtkWebGPU::PipelineLayout::Acquire(vtkWebGPUPipelineLayoutInternals::MakePipelineLayout(
      device, layouts, pipelineLabel + "-Layout"));
  pipelineDesc.layout = pipelineLayout;

  const std::string maxLayers = std::to_string(this->DeepFramebufferMaximumLayersPerPixel);
  std::string wgslSource = ABufferResolve;
  vtkWebGPURenderPipelineCache::Substitute(wgslSource, "const MAX_LAYERS: u32 = 16u;",
    "const MAX_LAYERS: u32 = " + maxLayers + "u;", /*all=*/true);
  std::string shaderSource = vtkWebGPUSlangInternals::GetPassSource(this, GetResolveProgram(),
    { { "VTK_ABUFFER_MAX_LAYERS", maxLayers } }, wgslSource.c_str(),
    vtkWebGPUSlangInternals::GetGlobalRequest(), this->SlangResolveError, "DeepFramebufferResolve");
  if (this->LastUseIBL)
  {
    shaderSource += "\n// SceneBindGroupLayout with image based lighting\n";
  }
  if (this->LastShadowLayout)
  {
    shaderSource += "\n// SceneBindGroupLayout with shadows\n";
  }
  const auto key = pipelineCache->GetPipelineKey(&pipelineDesc, shaderSource.c_str());
  if (this->DeepFramebufferResolveKey != key)
  {
    pipelineCache->CreateRenderPipeline(&pipelineDesc, wgpuRenderWindow, shaderSource.c_str());
    this->DeepFramebufferResolveKey = key;
  }
  WGPURenderPipeline pipeline = pipelineCache->GetRenderPipeline(key);
  if (pipeline == nullptr)
  {
    vtkErrorMacro(<< "Could not create the deep framebuffer resolve pipeline.");
    return;
  }

  wgpuRenderPassEncoderSetPipeline(encoder, pipeline);
  wgpuRenderPassEncoderSetBindGroup(encoder, 0, this->SceneBindGroup, 0, nullptr);
  wgpuRenderPassEncoderSetBindGroup(encoder, 1, this->DeepFramebufferResolveBindGroup, 0, nullptr);
  wgpuRenderPassEncoderDraw(encoder, 4, 1, 0, 0);
  this->DeepFramebufferFailed = false;
}

//------------------------------------------------------------------------------
void vtkWebGPURenderer::EndRecording()
{
  vtkDebugMacro(<< __func__);
  this->RenderStage = RenderStageEnum::Finished;
  WGPURenderPassEncoder renderEncoder(this->WGPURenderEncoder);
  if (this->UseRenderBundles)
  {
    if (this->WGPUBundleEncoder)
    {
      vtkWebGPU::ReleaseAndNull(this->Bundle, wgpuRenderBundleRelease);
      this->Bundle = wgpuRenderBundleEncoderFinish(this->WGPUBundleEncoder, nullptr);
    }
    if (this->Bundle != nullptr)
    {
      wgpuRenderPassEncoderExecuteBundles(renderEncoder, 1, &this->Bundle);
    }
  }
#if !defined(NDEBUG) && !defined(__EMSCRIPTEN__)
  wgpuRenderPassEncoderPopDebugGroup(renderEncoder);
#endif
  wgpuRenderPassEncoderEnd(renderEncoder);
  vtkWebGPU::ReleaseAndNull(this->WGPURenderEncoder, wgpuRenderPassEncoderRelease);

  // A culler records the props that were visible in the previous frame first, and the frame is
  // recorded again afterwards into the same textures and fragment lists. Resolve them once, from
  // that recording: the deep framebuffer and a stage may both blend over what is below them.
  auto* wgpuRenderWindow = vtkWebGPURenderWindow::SafeDownCast(this->RenderWindow);
  if (wgpuRenderWindow == nullptr || this->EncodingPropList)
  {
    return;
  }
  int vpWidth, vpHeight, vpOriginX, vpOriginY;
  this->GetTiledSizeAndOrigin(&vpWidth, &vpHeight, &vpOriginX, &vpOriginY);
  if (auto* window = this->GetVTKWindow())
  {
    int* actSize = window->GetActualSize();
    vpOriginY = actSize[1] - vpOriginY - vpHeight;
  }
  // As the OpenGL renderer, UseSSAO occludes the opaque geometry only: the translucent fragments
  // are resolved over the render window once the SSAO stage has resolved into it.
  const bool translucentOverStages =
    this->OccludeOpaqueGeometryOnly && !this->ImageProcessingStages.empty();
  if (!translucentOverStages)
  {
    this->ResolveDeepFramebuffer(this->GetColorTextureView(),
      wgpuRenderWindow->GetHardwareSelectorAttachmentView(),
      wgpuRenderWindow->GetDepthStencilTexture(), vpOriginX, vpOriginY, vpWidth, vpHeight);
  }
  if (!this->ImageProcessingStages.empty())
  {
    this->ResolveImageProcessingStages(this->ImageProcessingStages,
      wgpuRenderWindow->GetOffscreenColorAttachmentView(),
      wgpuRenderWindow->GetOffscreenColorTextureFormat());
  }
  if (translucentOverStages)
  {
    this->DeepFramebufferResolveFormat = wgpuRenderWindow->GetOffscreenColorTextureFormat();
    this->ResolveDeepFramebuffer(wgpuRenderWindow->GetOffscreenColorAttachmentView(),
      wgpuRenderWindow->GetHardwareSelectorAttachmentView(),
      wgpuRenderWindow->GetDepthStencilTexture(), vpOriginX, vpOriginY, vpWidth, vpHeight);
    this->DeepFramebufferResolveFormat = WGPUTextureFormat_Undefined;
  }
}

//------------------------------------------------------------------------------
void vtkWebGPURenderer::ResolveDeepFramebuffer(WGPUTextureView colorView, WGPUTextureView idsView,
  WGPUTexture depthTexture, int x, int y, int width, int height)
{
  auto* wgpuRenderWindow = vtkWebGPURenderWindow::SafeDownCast(this->RenderWindow);
  if (!this->UseDeepFramebufferTransparency || !this->DeepFramebufferPopulated ||
    this->DeepFramebuffer == nullptr || wgpuRenderWindow == nullptr)
  {
    return;
  }
  vtkWebGPURenderPassDescriptorInternals resolvePassDesc({ colorView, idsView }, nullptr,
    /*clearColor=*/false, /*clearDepth=*/false, /*clearStencil=*/false);
  resolvePassDesc.label =
    WGPUStringView{ "vtkWebGPURenderer::ResolveDeepFramebuffer", WGPU_STRLEN };
  WGPURenderPassEncoder resolveEncoder =
    wgpuRenderWindow->NewRenderPass(static_cast<WGPURenderPassDescriptor&>(resolvePassDesc));
  wgpuRenderPassEncoderSetViewport(resolveEncoder, static_cast<float>(x), static_cast<float>(y),
    static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f);

  this->ResolveDeepFramebuffer(resolveEncoder, depthTexture);
  wgpuRenderPassEncoderEnd(resolveEncoder);
  wgpuRenderPassEncoderRelease(resolveEncoder);
}

//------------------------------------------------------------------------------
void vtkWebGPURenderer::PostRasterizationRender()
{
  this->RenderStage = RenderStageEnum::RenderPostRasterization;
  for (vtkProp3D* prop : this->PostRasterizationProps)
  {
    if (auto* actor = vtkActor::SafeDownCast(prop))
    {
      if (auto* mapper = actor->GetMapper())
      {
        mapper->Render(this, actor);
      }
    }
    else if (auto* volume = vtkVolume::SafeDownCast(prop))
    {
      if (auto* mapper = volume->GetMapper())
      {
        mapper->Render(this, volume);
      }
    }
    else
    {
      vtkWarningMacro(<< "Cannot render " << (prop ? prop->GetClassName() : "a null prop")
                      << " after rasterization.");
    }
  }

  this->PostRasterizationProps.clear();
  // The passes may be removed before the next frame configures the render passes again. Keep them
  // until the end of this one, as an occlusion culler makes the renderer record the frame twice
  // but configure its passes only once.
  this->ImageProcessingStages.clear();
  this->BackgroundImageProcessingStages.clear();
  this->RenderStage = RenderStageEnum::AwaitingPreparation; // for next frame.
}

bool vtkWebGPURenderer::GetFXAAViewport(int origin[2], int size[2])
{
  auto* window = vtkWebGPURenderWindow::SafeDownCast(this->RenderWindow);
  if (!window)
  {
    return false;
  }
  int attachmentSize[2];
  window->GetOffscreenColorAttachmentSize(attachmentSize);
  int width, height, x, y;
  this->GetTiledSizeAndOrigin(&width, &height, &x, &y);
  y = attachmentSize[1] - y - height;
  const int endX = std::min(attachmentSize[0], x + width);
  const int endY = std::min(attachmentSize[1], y + height);
  origin[0] = std::max(0, x);
  origin[1] = std::max(0, y);
  size[0] = endX - origin[0];
  size[1] = endY - origin[1];
  return size[0] > 0 && size[1] > 0;
}

bool vtkWebGPURenderer::ShouldApplyFXAA()
{
  int origin[2], size[2];
  return this->UseFXAA && !this->Selector && !this->Pass && !this->PropArray.empty() &&
    this->GetFXAAViewport(origin, size);
}

bool vtkWebGPURenderer::ShouldDeferOverlayProps()
{
  // The same condition as ConfigurePasses() adding the stage of UseSSAO.
  const bool builtInSSAO =
    this->UseSSAO && !this->Selector && !this->Pass && !this->PropArray.empty();
  return builtInSSAO || this->ShouldApplyFXAA();
}

//------------------------------------------------------------------------------
void vtkWebGPURenderer::ApplyFXAA()
{
  auto* window = vtkWebGPURenderWindow::SafeDownCast(this->RenderWindow);
  if (!window)
  {
    return;
  }
  this->RenderPostRasterizationNow();

  int origin[2], size[2];
  if (!this->GetFXAAViewport(origin, size))
  {
    return;
  }
  if (!this->FXAAFilter)
  {
    this->FXAAFilter = std::make_unique<vtkWebGPUFXAAFilter>();
  }
  if (!this->FXAAFilter->Execute(window, origin, size, this->FXAAOptions))
  {
    vtkWarningMacro(<< "FXAA could not process the viewport; retaining the original scene color.");
  }
}

void vtkWebGPURenderer::RenderDeferredProps()
{
  if (this->DeferredProps.empty())
  {
    return;
  }
  auto* window = vtkWebGPURenderWindow::SafeDownCast(this->RenderWindow);
  if (!window)
  {
    this->DeferredProps.clear();
    return;
  }

  WGPUCommandEncoderDescriptor encoderDescriptor = WGPU_COMMAND_ENCODER_DESCRIPTOR_INIT;
  encoderDescriptor.label = WGPUStringView{ "Deferred overlay props", WGPU_STRLEN };
  vtkWebGPU::CommandEncoder encoder = vtkWebGPU::CommandEncoder::Acquire(
    wgpuDeviceCreateCommandEncoder(window->GetDevice(), &encoderDescriptor));
  vtkWebGPURenderPassDescriptorInternals passDescriptor(
    { window->GetOffscreenColorAttachmentView(), window->GetHardwareSelectorAttachmentView() },
    window->GetDepthStencilView(), false, false, false);
  passDescriptor.label = WGPUStringView{ "Deferred overlay props", WGPU_STRLEN };
  vtkWebGPU::RenderPassEncoder propEncoder = vtkWebGPU::RenderPassEncoder::Acquire(
    wgpuCommandEncoderBeginRenderPass(encoder, &passDescriptor));

  const auto previousStage = this->RenderStage;
  const auto previousEncoder = this->WGPURenderEncoder;
  const bool previousUseBundles = this->UseRenderBundles;
  this->RenderStage = RenderStageEnum::RecordingCommands;
  this->WGPURenderEncoder = propEncoder;
  this->UseRenderBundles = false;
  wgpuRenderPassEncoderSetBindGroup(propEncoder, 0, this->SceneBindGroup, 0, nullptr);
  this->ActiveCamera->UpdateViewport(this);
  int unfilteredPropsRendered = 0;
  // The deferred props are in the order of PropArray, which a culler may have set. When a culler
  // split them between two recordings, draw them in the order it gave them before.
  if (this->MergeDeferredProps && !this->PropOrderBeforeSplit.empty())
  {
    std::unordered_map<vtkProp*, std::size_t> order;
    for (std::size_t i = 0; i < this->PropOrderBeforeSplit.size(); ++i)
    {
      order.emplace(this->PropOrderBeforeSplit[i], i);
    }
    const std::size_t last = this->PropOrderBeforeSplit.size();
    std::stable_sort(this->DeferredProps.begin(), this->DeferredProps.end(),
      [&order, last](const DeferredProp& a, const DeferredProp& b)
      {
        const auto ia = order.find(a.Prop);
        const auto ib = order.find(b.Prop);
        return (ia != order.end() ? ia->second : last) < (ib != order.end() ? ib->second : last);
      });
  }
  this->PropOrderBeforeSplit.clear();
  this->MergeDeferredProps = false;
  // The indices of the deferred props are their prop ids.
  for (std::size_t i = 0; i < this->DeferredProps.size(); ++i)
  {
    vtkProp* prop = this->DeferredProps[i].Prop;
    if (this->DeferredProps[i].Volumes && prop->GetVisibility())
    {
      this->CurrentPropId = static_cast<vtkTypeUInt32>(i);
      unfilteredPropsRendered += prop->RenderVolumetricGeometry(this);
    }
  }
  for (std::size_t i = 0; i < this->DeferredProps.size(); ++i)
  {
    vtkProp* prop = this->DeferredProps[i].Prop;
    if (!prop->GetVisibility())
    {
      continue;
    }
    if (auto* actor2D = vtkActor2D::SafeDownCast(prop))
    {
      if (auto* mapper2D = vtkWebGPUPolyDataMapper2D::SafeDownCast(actor2D->GetMapper()))
      {
        mapper2D->SetPropId(static_cast<vtkTypeUInt32>(i));
      }
    }
    this->CurrentPropId = static_cast<vtkTypeUInt32>(i);
    unfilteredPropsRendered += prop->RenderOverlay(this);
  }
  this->CurrentPropId = NoPropId;
  this->NumberOfPropsRendered += unfilteredPropsRendered;
  this->UseRenderBundles = previousUseBundles;
  this->WGPURenderEncoder = previousEncoder;
  this->RenderStage = previousStage;
  this->DeferredProps.clear();
  wgpuRenderPassEncoderEnd(propEncoder);
  vtkWebGPU::CommandBuffer commands =
    vtkWebGPU::CommandBuffer::Acquire(wgpuCommandEncoderFinish(encoder, nullptr));
  WGPUCommandBuffer rawCommands = commands;
  window->FlushCommandBuffers(1, &rawCommands);
}

//------------------------------------------------------------------------------
void vtkWebGPURenderer::AddPostRasterizationProp(vtkProp3D* prop)
{
  // An occlusion culler records the frame twice; the prop is rendered once.
  if (std::find(this->PostRasterizationProps.begin(), this->PostRasterizationProps.end(), prop) ==
    this->PostRasterizationProps.end())
  {
    this->PostRasterizationProps.push_back(prop);
  }
}

//------------------------------------------------------------------------------
void vtkWebGPURenderer::AddPreRenderComputePipeline(
  vtkSmartPointer<vtkWebGPUComputePipeline> pipeline)
{
  this->NotSetupPreRenderComputePipelines.push_back(pipeline);

  this->InitComputePipeline(pipeline);
}

//------------------------------------------------------------------------------
void vtkWebGPURenderer::AddPostRenderComputePipeline(
  vtkSmartPointer<vtkWebGPUComputePipeline> pipeline)
{
  this->NotSetupPostRenderComputePipelines.push_back(pipeline);

  this->InitComputePipeline(pipeline);
}

//------------------------------------------------------------------------------
void vtkWebGPURenderer::InitComputePipeline(vtkSmartPointer<vtkWebGPUComputePipeline> pipeline)
{
  vtkWebGPURenderWindow* wgpuRenderWindow =
    vtkWebGPURenderWindow::SafeDownCast(this->GetRenderWindow());
  vtkWebGPUConfiguration* renderWindowConfiguration = wgpuRenderWindow->GetWGPUConfiguration();

  if (renderWindowConfiguration == nullptr)
  {
    vtkLog(ERROR,
      "Trying to add a compute pipeline to a vtkWebGPURenderer whose vtkWebGPURenderWindow wasn't "
      "initialized (or the renderer wasn't added to the render window.)");

    return;
  }

  pipeline->SetWGPUConfiguration(renderWindowConfiguration);
}

VTK_ABI_NAMESPACE_END
