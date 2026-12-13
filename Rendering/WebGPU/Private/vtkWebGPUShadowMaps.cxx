// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#include "Private/vtkWebGPUShadowMaps.h"

#include "Private/vtkWebGPUBindGroupInternals.h"
#include "Private/vtkWebGPUBindGroupLayoutInternals.h"
#include "Private/vtkWebGPURenderPassDescriptorInternals.h"
#include "vtkActor.h"
#include "vtkAlgorithm.h"
#include "vtkAlgorithmOutput.h"
#include "vtkBoundingBox.h"
#include "vtkCollectionRange.h"
#include "vtkCompositeDataIterator.h"
#include "vtkCompositeDataSet.h"
#include "vtkDataObject.h"
#include "vtkInformation.h"
#include "vtkInformationIntegerKey.h"
#include "vtkLight.h"
#include "vtkLightCollection.h"
#include "vtkMapper.h"
#include "vtkMath.h"
#include "vtkMatrix4x4.h"
#include "vtkNew.h"
#include "vtkPlane.h"
#include "vtkPlaneCollection.h"
#include "vtkProp.h"
#include "vtkProp3D.h"
#include "vtkPropCollection.h"
#include "vtkSkybox.h"
#include "vtkWebGPUCamera.h"
#include "vtkWebGPUConfiguration.h"
#include "vtkWebGPURenderWindow.h"
#include "vtkWebGPURenderer.h"

#include <algorithm>
#include <cmath>
#include <unordered_set>

VTK_ABI_NAMESPACE_BEGIN

namespace
{
// Mirrors SceneShadow in wgsl/SceneShadows.wgsl and in the Slang programs.
struct ShadowBlock
{
  // View coordinates of the renderer -> texture coordinates and depth of the shadow map.
  vtkTypeFloat32 ViewToShadow[4][4] = {};
  vtkTypeInt32 Layer = -1;
  vtkTypeFloat32 Attenuation = 1.0f;
  // Size of a texel in texture coordinates.
  vtkTypeFloat32 TexelSize = 0.0f;
  // Depth of one texel: as it is for a directional light, at distance one for a spot light.
  vtkTypeFloat32 DepthBias = 0.0f;
  // Width of a texel in the scene: as it is for a directional light, at distance one for a spot
  // light.
  vtkTypeFloat32 TexelWorldSize = 0.0f;
  vtkTypeUInt32 Perspective = 0;
  vtkTypeFloat32 Padding[2] = {};
};
static_assert(sizeof(ShadowBlock) == 96, "ShadowBlock must match the SceneShadow shader structure");

vtkWebGPU::TextureView MakeDepthView(WGPUTexture texture, WGPUTextureViewDimension dimension,
  WGPUTextureAspect aspect, std::uint32_t baseLayer, std::uint32_t layerCount, const char* label)
{
  WGPUTextureViewDescriptor descriptor = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
  descriptor.label = WGPUStringView{ label, WGPU_STRLEN };
  descriptor.dimension = dimension;
  descriptor.aspect = aspect;
  descriptor.baseMipLevel = 0;
  descriptor.mipLevelCount = 1;
  descriptor.baseArrayLayer = baseLayer;
  descriptor.arrayLayerCount = layerCount;
  return vtkWebGPU::TextureView::Acquire(wgpuTextureCreateView(texture, &descriptor));
}

std::vector<vtkProp*> GetProps(vtkWebGPURenderer* renderer)
{
  std::vector<vtkProp*> props;
  vtkPropCollection* collection = renderer->GetViewProps();
  props.reserve(static_cast<std::size_t>(collection->GetNumberOfItems()));
  vtkCollectionSimpleIterator iterator;
  vtkProp* prop = nullptr;
  for (collection->InitTraversal(iterator); (prop = collection->GetNextProp(iterator));)
  {
    props.push_back(prop);
  }
  return props;
}

// When what a prop draws was last modified. The redraw time of an actor covers the first input of
// its mapper, but neither its other inputs, like the source of a glyph mapper, nor its clipping
// planes.
vtkMTimeType GetOccluderMTime(vtkProp* prop)
{
  vtkMTimeType time = prop->GetRedrawMTime();
  auto* actor = vtkActor::SafeDownCast(prop);
  vtkAbstractMapper* mapper = actor ? actor->GetMapper() : nullptr;
  for (int port = 0; mapper && port < mapper->GetNumberOfInputPorts(); ++port)
  {
    for (int index = 0; index < mapper->GetNumberOfInputConnections(port); ++index)
    {
      vtkAlgorithmOutput* connection = mapper->GetInputConnection(port, index);
      vtkAlgorithm* producer = connection ? connection->GetProducer() : nullptr;
      if (producer)
      {
        producer->Update(connection->GetIndex());
        vtkDataObject* data = producer->GetOutputDataObject(connection->GetIndex());
        time = std::max(time, data ? data->GetMTime() : producer->GetMTime());
        // A composite dataset keeps its time stamp when one of its leaves is modified.
        if (auto* composite = vtkCompositeDataSet::SafeDownCast(data))
        {
          auto iterator = vtk::TakeSmartPointer(composite->NewIterator());
          for (iterator->InitTraversal(); !iterator->IsDoneWithTraversal();
               iterator->GoToNextItem())
          {
            time = std::max(time, iterator->GetCurrentDataObject()->GetMTime());
          }
        }
      }
    }
  }
  vtkPlaneCollection* planes = mapper ? mapper->GetClippingPlanes() : nullptr;
  if (planes)
  {
    time = std::max(time, planes->GetMTime());
    vtkCollectionSimpleIterator iterator;
    vtkPlane* plane = nullptr;
    for (planes->InitTraversal(iterator); (plane = planes->GetNextPlane(iterator));)
    {
      time = std::max(time, plane->GetMTime());
    }
  }
  return time;
}

// The extent of a box along a direction, as distances from an origin.
void ProjectBounds(const double bounds[6], const double origin[3], const double direction[3],
  double& nearest, double& farthest)
{
  nearest = VTK_DOUBLE_MAX;
  farthest = -VTK_DOUBLE_MAX;
  for (int corner = 0; corner < 8; ++corner)
  {
    const double point[3] = { bounds[corner & 1], bounds[2 + ((corner >> 1) & 1)],
      bounds[4 + ((corner >> 2) & 1)] };
    const double distance = (point[0] - origin[0]) * direction[0] +
      (point[1] - origin[1]) * direction[1] + (point[2] - origin[2]) * direction[2];
    nearest = std::min(nearest, distance);
    farthest = std::max(farthest, distance);
  }
}

// Point the camera along the light, with a frustum that holds the bounds of the occluders.
void FitLightCamera(
  vtkLight* light, const double bounds[6], std::uint32_t resolution, vtkWebGPUCamera* camera)
{
  double position[3];
  double focalPoint[3];
  light->GetTransformedPosition(position);
  light->GetTransformedFocalPoint(focalPoint);
  double direction[3] = { focalPoint[0] - position[0], focalPoint[1] - position[1],
    focalPoint[2] - position[2] };
  if (vtkMath::Normalize(direction) == 0.0)
  {
    direction[2] = -1.0;
  }
  double right[3];
  double up[3];
  vtkMath::Perpendiculars(direction, right, up, 0.0);
  camera->SetViewUp(up);

  if (light->GetPositional())
  {
    double nearest = 0.0;
    double farthest = 0.0;
    ::ProjectBounds(bounds, position, direction, nearest, farthest);
    // The planes stay clear of the occluders, which they would clip. Depth precision is lost when
    // the near plane comes too close to the light.
    const double margin = std::max(0.01 * (farthest - nearest), 1e-30);
    nearest = std::max(nearest - margin, margin);
    farthest = std::max(farthest + margin, 2.0 * nearest);
    camera->ParallelProjectionOff();
    camera->SetPosition(position);
    camera->SetFocalPoint(position[0] + direction[0] * nearest,
      position[1] + direction[1] * nearest, position[2] + direction[2] * nearest);
    // The cone angle goes from the axis of the cone to its edge.
    camera->SetViewAngle(2.0 * light->GetConeAngle());
    camera->SetClippingRange(nearest, farthest);
  }
  else
  {
    const double origin[3] = { 0.0, 0.0, 0.0 };
    double minimum[3];
    double maximum[3];
    ::ProjectBounds(bounds, origin, right, minimum[0], maximum[0]);
    ::ProjectBounds(bounds, origin, up, minimum[1], maximum[1]);
    ::ProjectBounds(bounds, origin, direction, minimum[2], maximum[2]);
    const double depth = std::max(maximum[2] - minimum[2], 1e-30);
    // The camera looks at the bounds from just before them.
    const double margin = 0.01 * depth;
    const double center[2] = { 0.5 * (minimum[0] + maximum[0]), 0.5 * (minimum[1] + maximum[1]) };
    double eye[3];
    for (int i = 0; i < 3; ++i)
    {
      eye[i] = center[0] * right[i] + center[1] * up[i] + (minimum[2] - margin) * direction[i];
    }
    // The filter reads a few texels around a position, which have to be in the map too.
    const double border = 1.0 + 8.0 / resolution;
    const double size = std::max({ maximum[0] - minimum[0], maximum[1] - minimum[1], 1e-30 });
    camera->ParallelProjectionOn();
    camera->SetPosition(eye);
    camera->SetFocalPoint(
      eye[0] + direction[0] * depth, eye[1] + direction[1] * depth, eye[2] + direction[2] * depth);
    camera->SetParallelScale(0.5 * size * border);
    camera->SetClippingRange(margin, 2.0 * margin + depth);
  }
  camera->CacheSceneTransforms(static_cast<int>(resolution), static_cast<int>(resolution));
}
}

//------------------------------------------------------------------------------
vtkWebGPUShadowMaps::vtkWebGPUShadowMaps() = default;

//------------------------------------------------------------------------------
vtkWebGPUShadowMaps::~vtkWebGPUShadowMaps() = default;

//------------------------------------------------------------------------------
bool vtkWebGPUShadowMaps::LightCastsShadows(vtkLight* light)
{
  if (light == nullptr || !light->GetSwitch())
  {
    return false;
  }
  // A map covers a cone. A light that shines all around would need six.
  if (light->GetPositional() && light->GetConeAngle() >= 90.0)
  {
    return false;
  }
  vtkInformation* keys = light->GetInformation();
  if (keys && keys->Has(vtkLight::CAST_SHADOWS()))
  {
    return keys->Get(vtkLight::CAST_SHADOWS()) != 0;
  }
  return !light->LightTypeIsHeadlight();
}

//------------------------------------------------------------------------------
bool vtkWebGPUShadowMaps::IsOccluder(vtkProp* prop)
{
  // A prop of the overlay has no place in the scene, and a skybox is its background.
  if (prop == nullptr || !prop->GetVisibility() || !vtkProp3D::SafeDownCast(prop) ||
    vtkSkybox::SafeDownCast(prop))
  {
    return false;
  }
  vtkInformation* keys = prop->GetPropertyKeys();
  if (keys && keys->Has(vtkProp::SHADOW_OCCLUDER()))
  {
    return keys->Get(vtkProp::SHADOW_OCCLUDER()) != 0;
  }
  return prop->HasOpaqueGeometry();
}

//------------------------------------------------------------------------------
bool vtkWebGPUShadowMaps::IsReceiver(vtkProp* prop)
{
  if (prop == nullptr)
  {
    return false;
  }
  vtkInformation* keys = prop->GetPropertyKeys();
  if (keys && keys->Has(vtkProp::SHADOW_RECEIVER()))
  {
    return keys->Get(vtkProp::SHADOW_RECEIVER()) != 0;
  }
  return true;
}

//------------------------------------------------------------------------------
bool vtkWebGPUShadowMaps::Configure(vtkWebGPURenderer* renderer)
{
  const bool wasActive = this->Active;
  this->Active = false;
  if (renderer->GetUseShadows() || renderer->RequestedShadowMapResolution > 0)
  {
    bool castsShadows = false;
    for (auto* light : vtk::Range(renderer->GetLights()))
    {
      if (vtkWebGPUShadowMaps::LightCastsShadows(light))
      {
        castsShadows = true;
        break;
      }
    }
    if (castsShadows)
    {
      for (auto* prop : ::GetProps(renderer))
      {
        if (vtkWebGPUShadowMaps::IsOccluder(prop))
        {
          this->Active = true;
          break;
        }
      }
    }
  }
  if (this->Active && !wasActive)
  {
    this->Outdated = true;
  }
  return this->Active;
}

//------------------------------------------------------------------------------
bool vtkWebGPUShadowMaps::Allocate(vtkWebGPURenderer* renderer)
{
  auto* window = vtkWebGPURenderWindow::SafeDownCast(renderer->GetRenderWindow());
  auto* configuration = window ? window->GetWGPUConfiguration() : nullptr;
  if (configuration == nullptr)
  {
    return false;
  }
  bool changed = false;
  const WGPUTextureFormat depthFormat = window->GetDepthStencilFormat();
  const auto usage = static_cast<WGPUTextureUsage>(
    WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding);

  if (!this->Sampler)
  {
    WGPUSamplerDescriptor descriptor = WGPU_SAMPLER_DESCRIPTOR_INIT;
    descriptor.label = WGPUStringView{ "ShadowMapSampler", WGPU_STRLEN };
    descriptor.addressModeU = WGPUAddressMode_ClampToEdge;
    descriptor.addressModeV = WGPUAddressMode_ClampToEdge;
    descriptor.addressModeW = WGPUAddressMode_ClampToEdge;
    descriptor.magFilter = WGPUFilterMode_Linear;
    descriptor.minFilter = WGPUFilterMode_Linear;
    // A position is lit when it is not farther from the light than the depth in the map.
    descriptor.compare = WGPUCompareFunction_LessEqual;
    this->Sampler =
      vtkWebGPU::Sampler::Acquire(wgpuDeviceCreateSampler(configuration->GetDevice(), &descriptor));
    changed = true;
  }
  if (!this->Placeholder || this->DepthFormat != depthFormat)
  {
    this->Placeholder = vtkWebGPU::Texture::Acquire(configuration->CreateTexture(
      { 1, 1, 1 }, WGPUTextureDimension_2D, depthFormat, usage, 1, "ShadowMapPlaceholder"));
    this->PlaceholderView = ::MakeDepthView(this->Placeholder, WGPUTextureViewDimension_2DArray,
      WGPUTextureAspect_DepthOnly, 0, 1, "ShadowMapPlaceholderView");
    changed = true;
  }

  // The lights that the renderer uploads, in the order of its light buffer.
  std::vector<ShadowLight> lights;
  std::uint32_t layers = 0;
  if (this->Active)
  {
    for (const auto& lightId : renderer->LightIDs)
    {
      ShadowLight shadowLight;
      shadowLight.Light =
        vtkLight::SafeDownCast(renderer->GetLights()->GetItemAsObject(static_cast<int>(lightId)));
      if (vtkWebGPUShadowMaps::LightCastsShadows(shadowLight.Light))
      {
        shadowLight.Layer = static_cast<int>(layers++);
      }
      lights.push_back(shadowLight);
    }
  }
  // The information key of a light can give its layer to another light without modifying either.
  const bool sameLayers = lights.size() == this->Lights.size() &&
    std::equal(lights.begin(), lights.end(), this->Lights.begin(),
      [](const ShadowLight& a, const ShadowLight& b)
      { return a.Light == b.Light && a.Layer == b.Layer; });
  if (!sameLayers)
  {
    this->Outdated = true;
  }
  this->Lights = std::move(lights);
  const std::size_t capacity = std::max<std::size_t>(1, renderer->LightIDs.size());
  if (!this->Parameters || this->ParametersCapacity < capacity)
  {
    this->Parameters =
      vtkWebGPU::Buffer::Acquire(configuration->CreateBuffer(capacity * sizeof(ShadowBlock),
        static_cast<WGPUBufferUsage>(WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst), false,
        "ShadowMapParameters"));
    this->ParametersCapacity = capacity;
    changed = true;
  }

  if (layers > 0)
  {
    // A render pass that asks for shadow maps sets their resolution.
    const int requested = renderer->RequestedShadowMapResolution > 0
      ? renderer->RequestedShadowMapResolution
      : renderer->GetShadowMapResolution();
    const auto resolution = static_cast<std::uint32_t>(std::clamp(requested, 1, 8192));
    const bool resized = this->Resolution != resolution;
    if (!this->Maps || resized || this->Layers != layers || this->DepthFormat != depthFormat)
    {
      this->Maps =
        vtkWebGPU::Texture::Acquire(configuration->CreateTexture({ resolution, resolution, layers },
          WGPUTextureDimension_2D, depthFormat, usage, 1, "ShadowMaps"));
      this->MapsView = ::MakeDepthView(this->Maps, WGPUTextureViewDimension_2DArray,
        WGPUTextureAspect_DepthOnly, 0, layers, "ShadowMapsView");
      this->LayerViews.clear();
      this->LightTransforms.clear();
      for (std::uint32_t layer = 0; layer < layers; ++layer)
      {
        this->LayerViews.emplace_back(::MakeDepthView(this->Maps, WGPUTextureViewDimension_2D,
          WGPUTextureAspect_All, layer, 1, "ShadowMapLayerView"));
        this->LightTransforms.emplace_back(vtkWebGPU::Buffer::Acquire(configuration->CreateBuffer(
          vtkWebGPUConfiguration::Align(vtkWebGPUCamera::GetCacheSizeBytes(), 32),
          static_cast<WGPUBufferUsage>(WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst), false,
          "ShadowMapSceneTransforms")));
      }
      this->LightCameras.assign(layers, nullptr);
      this->Layers = layers;
      this->Outdated = true;
      changed = true;
    }
    const WGPUTextureFormat colorFormat = renderer->GetColorTextureFormat();
    const WGPUTextureFormat idsFormat = window->GetPreferredSelectorIdsTextureFormat();
    if (!this->Color || resized || this->ColorFormat != colorFormat || this->IdsFormat != idsFormat)
    {
      this->Color = vtkWebGPU::Texture::Acquire(
        configuration->CreateTexture({ resolution, resolution, 1 }, WGPUTextureDimension_2D,
          colorFormat, WGPUTextureUsage_RenderAttachment, 1, "ShadowMapColor"));
      this->ColorView =
        vtkWebGPU::TextureView::Acquire(wgpuTextureCreateView(this->Color, nullptr));
      this->Ids = vtkWebGPU::Texture::Acquire(
        configuration->CreateTexture({ resolution, resolution, 1 }, WGPUTextureDimension_2D,
          idsFormat, WGPUTextureUsage_RenderAttachment, 1, "ShadowMapIds"));
      this->IdsView = vtkWebGPU::TextureView::Acquire(wgpuTextureCreateView(this->Ids, nullptr));
      this->ColorFormat = colorFormat;
      this->IdsFormat = idsFormat;
    }
    this->Resolution = resolution;
  }
  this->DepthFormat = depthFormat;
  return changed;
}

//------------------------------------------------------------------------------
void vtkWebGPUShadowMaps::Update(vtkWebGPURenderer* renderer)
{
  if (!this->Active || !this->Maps)
  {
    return;
  }
  // A selection draws ids, which no shadow changes, with the pipelines of the selection.
  if (renderer->GetSelector() == nullptr && this->NeedsDrawing(renderer))
  {
    this->FitLightCameras(renderer);
    this->DrawMaps(renderer);
  }
  this->WriteParameters(renderer);
}

//------------------------------------------------------------------------------
bool vtkWebGPUShadowMaps::NeedsDrawing(vtkWebGPURenderer* renderer) const
{
  if (this->Outdated)
  {
    return true;
  }
  const vtkMTimeType drawTime = this->DrawTime.GetMTime();
  if (renderer->GetLights()->GetMTime() > drawTime ||
    renderer->GetViewProps()->GetMTime() > drawTime)
  {
    return true;
  }
  for (const auto& shadowLight : this->Lights)
  {
    if (shadowLight.Layer < 0)
    {
      continue;
    }
    // A light that follows the camera keeps its time stamp, unlike its transform.
    vtkMatrix4x4* transform = shadowLight.Light->GetTransformMatrix();
    if (shadowLight.Light->GetMTime() > drawTime || (transform && transform->GetMTime() > drawTime))
    {
      return true;
    }
  }
  std::size_t occluder = 0;
  for (auto* prop : ::GetProps(renderer))
  {
    if (!vtkWebGPUShadowMaps::IsOccluder(prop))
    {
      continue;
    }
    if (occluder >= this->Occluders.size() || this->Occluders[occluder] != prop ||
      ::GetOccluderMTime(prop) > drawTime)
    {
      return true;
    }
    ++occluder;
  }
  return occluder != this->Occluders.size();
}

//------------------------------------------------------------------------------
void vtkWebGPUShadowMaps::FitLightCameras(vtkWebGPURenderer* renderer)
{
  this->Occluders.clear();
  vtkBoundingBox box;
  for (auto* prop : ::GetProps(renderer))
  {
    if (!vtkWebGPUShadowMaps::IsOccluder(prop))
    {
      continue;
    }
    this->Occluders.push_back(prop);
    const double* bounds = prop->GetBounds();
    if (bounds && vtkMath::AreBoundsInitialized(bounds))
    {
      box.AddBounds(bounds);
    }
  }
  double bounds[6];
  box.GetBounds(bounds);
  for (const auto& shadowLight : this->Lights)
  {
    if (shadowLight.Layer < 0)
    {
      continue;
    }
    auto& camera = this->LightCameras[shadowLight.Layer];
    if (!box.IsValid())
    {
      // Nothing can be drawn in the map.
      camera = nullptr;
      continue;
    }
    if (!camera)
    {
      camera = vtkSmartPointer<vtkWebGPUCamera>::New();
    }
    ::FitLightCamera(shadowLight.Light, bounds, this->Resolution, camera);
  }
}

//------------------------------------------------------------------------------
void vtkWebGPUShadowMaps::DrawMaps(vtkWebGPURenderer* renderer)
{
  auto* window = vtkWebGPURenderWindow::SafeDownCast(renderer->GetRenderWindow());
  if (window == nullptr || window->GetCommandEncoder() == nullptr)
  {
    return;
  }
  auto* configuration = window->GetWGPUConfiguration();

  // An occluder that the camera does not see was culled, and has not synchronized its device
  // resources in this frame. It still casts shadows on what the camera sees.
  const std::unordered_set<vtkProp*> synchronized(
    renderer->PropArray.begin(), renderer->PropArray.end());
  for (auto* occluder : this->Occluders)
  {
    if (synchronized.count(occluder) == 0)
    {
      occluder->RenderOpaqueGeometry(renderer);
    }
  }

  // A render bundle binds the scene bind group with the camera of the renderer.
  const bool useRenderBundles = renderer->UseRenderBundles;
  const auto renderStage = renderer->RenderStage;
  renderer->UseRenderBundles = false;
  // A prop with translucent geometry is drawn into the deep framebuffer, without depth, even
  // where it is opaque: it is left out of the maps, which the opaque pass alone draws.
  const bool recordingTranslucentPass = renderer->RecordingTranslucentPass;
  renderer->RecordingTranslucentPass = false;
  const auto size = static_cast<float>(this->Resolution);
  for (const auto& shadowLight : this->Lights)
  {
    if (shadowLight.Layer < 0 || !this->LightCameras[shadowLight.Layer])
    {
      continue;
    }
    const auto layer = static_cast<std::size_t>(shadowLight.Layer);
    configuration->WriteBuffer(this->LightTransforms[layer], 0,
      this->LightCameras[layer]->GetCachedSceneTransforms(), vtkWebGPUCamera::GetCacheSizeBytes(),
      "ShadowMapSceneTransforms");
    const vtkWebGPU::BindGroup sceneBindGroup = vtkWebGPU::BindGroup::Acquire(
      renderer->CreateSceneBindGroup(this->LightTransforms[layer], /*drawingShadowMaps=*/true));
    if (!sceneBindGroup)
    {
      continue;
    }
    vtkWebGPURenderPassDescriptorInternals renderPassDescriptor({ this->ColorView, this->IdsView },
      this->LayerViews[layer], /*clearColor=*/true,
      /*clearDepth=*/true, /*clearStencil=*/true);
    renderPassDescriptor.label = WGPUStringView{ "vtkWebGPUShadowMaps::DrawMaps", WGPU_STRLEN };
    vtkWebGPU::ReleaseAndNull(renderer->WGPURenderEncoder, wgpuRenderPassEncoderRelease);
    renderer->WGPURenderEncoder =
      window->NewRenderPass(static_cast<WGPURenderPassDescriptor&>(renderPassDescriptor));
    if (renderer->WGPURenderEncoder == nullptr)
    {
      continue;
    }
    renderer->RenderStage = vtkWebGPURenderer::RenderStageEnum::RecordingCommands;
    wgpuRenderPassEncoderSetBindGroup(renderer->WGPURenderEncoder, 0, sceneBindGroup, 0, nullptr);
    wgpuRenderPassEncoderSetViewport(
      renderer->WGPURenderEncoder, 0.0f, 0.0f, size, size, 0.0f, 1.0f);
    wgpuRenderPassEncoderSetScissorRect(
      renderer->WGPURenderEncoder, 0, 0, this->Resolution, this->Resolution);
    for (auto* occluder : this->Occluders)
    {
      occluder->RenderOpaqueGeometry(renderer);
    }
    wgpuRenderPassEncoderEnd(renderer->WGPURenderEncoder);
    vtkWebGPU::ReleaseAndNull(renderer->WGPURenderEncoder, wgpuRenderPassEncoderRelease);
  }
  renderer->RenderStage = renderStage;
  renderer->UseRenderBundles = useRenderBundles;
  renderer->RecordingTranslucentPass = recordingTranslucentPass;
  this->DrawTime.Modified();
  this->Outdated = false;
}

//------------------------------------------------------------------------------
void vtkWebGPUShadowMaps::WriteParameters(vtkWebGPURenderer* renderer)
{
  auto* window = vtkWebGPURenderWindow::SafeDownCast(renderer->GetRenderWindow());
  if (window == nullptr || !this->Parameters)
  {
    return;
  }
  std::vector<ShadowBlock> blocks(std::max<std::size_t>(1, this->Lights.size()));

  vtkNew<vtkMatrix4x4> viewToWorld;
  vtkMatrix4x4::Invert(renderer->GetActiveCamera()->GetModelViewTransformMatrix(), viewToWorld);
  // Clip coordinates -> texture coordinates, whose origin is the top left corner.
  vtkNew<vtkMatrix4x4> clipToTexture;
  clipToTexture->SetElement(0, 0, 0.5);
  clipToTexture->SetElement(0, 3, 0.5);
  clipToTexture->SetElement(1, 1, -0.5);
  clipToTexture->SetElement(1, 3, 0.5);
  vtkNew<vtkMatrix4x4> viewToShadow;

  for (std::size_t i = 0; i < this->Lights.size(); ++i)
  {
    const auto& shadowLight = this->Lights[i];
    if (shadowLight.Layer < 0 || !this->LightCameras[shadowLight.Layer])
    {
      continue;
    }
    vtkWebGPUCamera* camera = this->LightCameras[shadowLight.Layer];
    vtkMatrix4x4::Multiply4x4(
      clipToTexture, camera->GetProjectionTransformMatrix(1.0, 0, 1), viewToShadow);
    vtkMatrix4x4::Multiply4x4(viewToShadow, camera->GetModelViewTransformMatrix(), viewToShadow);
    vtkMatrix4x4::Multiply4x4(viewToShadow, viewToWorld, viewToShadow);

    auto& block = blocks[i];
    for (int column = 0; column < 4; ++column)
    {
      for (int row = 0; row < 4; ++row)
      {
        block.ViewToShadow[column][row] =
          static_cast<vtkTypeFloat32>(viewToShadow->GetElement(row, column));
      }
    }
    block.Layer = shadowLight.Layer;
    block.Attenuation = shadowLight.Light->GetShadowAttenuation();
    block.TexelSize = 1.0f / this->Resolution;
    const double* range = camera->GetClippingRange();
    const double depth = std::max(range[1] - range[0], 1e-30);
    if (camera->GetParallelProjection())
    {
      const double texel = 2.0 * camera->GetParallelScale() / this->Resolution;
      block.TexelWorldSize = static_cast<vtkTypeFloat32>(texel);
      block.DepthBias = static_cast<vtkTypeFloat32>(texel / depth);
      block.Perspective = 0;
    }
    else
    {
      const double texel = 2.0 *
        std::tan(vtkMath::RadiansFromDegrees(0.5 * camera->GetViewAngle())) / this->Resolution;
      block.TexelWorldSize = static_cast<vtkTypeFloat32>(texel);
      // The depth of a distance d at the distance z from the light is d * near * far /
      // ((far - near) * z * z), and a texel is texel * z wide there.
      block.DepthBias = static_cast<vtkTypeFloat32>(texel * range[0] * range[1] / depth);
      block.Perspective = 1;
    }
  }
  window->GetWGPUConfiguration()->WriteBuffer(
    this->Parameters, 0, blocks.data(), blocks.size() * sizeof(ShadowBlock), "ShadowMapParameters");
}

//------------------------------------------------------------------------------
void vtkWebGPUShadowMaps::AddLayoutEntries(std::vector<WGPUBindGroupLayoutEntry>& entries)
{
  using LayoutEntry = vtkWebGPUBindGroupLayoutInternals::LayoutEntryInitializationHelper;
  entries.emplace_back(LayoutEntry{ vtkWebGPUShadowMaps::ParametersBinding,
    WGPUShaderStage_Fragment, WGPUBufferBindingType_ReadOnlyStorage });
  entries.emplace_back(LayoutEntry{ vtkWebGPUShadowMaps::MapsBinding, WGPUShaderStage_Fragment,
    WGPUTextureSampleType_Depth, WGPUTextureViewDimension_2DArray });
  entries.emplace_back(LayoutEntry{ vtkWebGPUShadowMaps::SamplerBinding, WGPUShaderStage_Fragment,
    WGPUSamplerBindingType_Comparison });
}

//------------------------------------------------------------------------------
void vtkWebGPUShadowMaps::AddBindGroupEntries(
  std::vector<WGPUBindGroupEntry>& entries, bool drawingMaps) const
{
  using Binding = vtkWebGPUBindGroupInternals::BindingInitializationHelper;
  const bool bindMaps = this->Active && this->MapsView && !drawingMaps;
  entries.emplace_back(Binding{ vtkWebGPUShadowMaps::ParametersBinding, this->Parameters, 0,
    this->ParametersCapacity * sizeof(ShadowBlock) }
                         .GetAsBinding());
  entries.emplace_back(Binding{ vtkWebGPUShadowMaps::MapsBinding,
    bindMaps ? this->MapsView.Get() : this->PlaceholderView.Get() }
                         .GetAsBinding());
  entries.emplace_back(
    Binding{ vtkWebGPUShadowMaps::SamplerBinding, this->Sampler.Get() }.GetAsBinding());
}

//------------------------------------------------------------------------------
void vtkWebGPUShadowMaps::ReleaseGraphicsResources()
{
  this->Maps = nullptr;
  this->MapsView = nullptr;
  this->LayerViews.clear();
  this->Placeholder = nullptr;
  this->PlaceholderView = nullptr;
  this->Sampler = nullptr;
  this->Parameters = nullptr;
  this->ParametersCapacity = 0;
  this->Color = nullptr;
  this->ColorView = nullptr;
  this->Ids = nullptr;
  this->IdsView = nullptr;
  this->LightTransforms.clear();
  this->LightCameras.clear();
  this->Lights.clear();
  this->Occluders.clear();
  this->Resolution = 0;
  this->Layers = 0;
  this->Outdated = true;
}
VTK_ABI_NAMESPACE_END
