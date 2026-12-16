// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#include "Private/vtkWebGPUShadowMaps.h"

#include "Private/vtkWebGPUActorInternals.h"
#include "Private/vtkWebGPUBindGroupInternals.h"
#include "Private/vtkWebGPUBindGroupLayoutInternals.h"
#include "Private/vtkWebGPURenderPassDescriptorInternals.h"
#include "Private/vtkWebGPUSlangInternals.h"
#include "vtkActor.h"
#include "vtkAlgorithm.h"
#include "vtkAlgorithmOutput.h"
#include "vtkAssembly.h"
#include "vtkAssemblyNode.h"
#include "vtkAssemblyPath.h"
#include "vtkBoundingBox.h"
#include "vtkCamera.h"
#include "vtkCollectionRange.h"
#include "vtkCompositeDataDisplayAttributes.h"
#include "vtkCompositeDataIterator.h"
#include "vtkCompositeDataSet.h"
#include "vtkCompositePolyDataMapper.h"
#include "vtkDataObject.h"
#include "vtkGlyph3DMapper.h"
#include "vtkImageData.h"
#include "vtkImageMapper3D.h"
#include "vtkImageProperty.h"
#include "vtkImageSlice.h"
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
#include "vtkPropAssembly.h"
#include "vtkPropCollection.h"
#include "vtkProperty.h"
#include "vtkScalarsToColors.h"
#include "vtkShaderProperty.h"
#include "vtkSkybox.h"
#include "vtkTexture.h"
#include "vtkTransform.h"
#include "vtkTrivialProducer.h"
#include "vtkUniforms.h"
#include "vtkVolume.h"
#include "vtkWebGPUCamera.h"
#include "vtkWebGPUComputePass.h"
#include "vtkWebGPUComputePipeline.h"
#include "vtkWebGPUComputePointCloudMapper.h"
#include "vtkWebGPUComputeRenderBuffer.h"
#include "vtkWebGPUConfiguration.h"
#include "vtkWebGPUGlyph3DMapper.h"
#include "vtkWebGPUImageSliceMapper.h"
#include "vtkWebGPUPolyDataMapper.h"
#include "vtkWebGPURenderWindow.h"
#include "vtkWebGPURenderer.h"
#include "vtkWebGPUShaderProperty.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <typeinfo>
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
  // Whether translucent props cast shadows in the layer of the translucent maps.
  vtkTypeUInt32 Translucent = 0;
  vtkTypeFloat32 Padding = 0.0f;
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

bool IsAssembly(vtkProp* prop)
{
  return vtkAssembly::SafeDownCast(prop) != nullptr ||
    vtkPropAssembly::SafeDownCast(prop) != nullptr;
}

bool DrawsDepthOnly(vtkProp* prop);
bool IsFullyTransparent(vtkActor* actor);

// Call fn with each part that an assembly draws, and the matrix it places the part with.
template <typename Function>
void ForEachPart(vtkProp* assembly, Function fn)
{
  assembly->InitPathTraversal();
  while (vtkAssemblyPath* path = assembly->GetNextPath())
  {
    vtkAssemblyNode* node = path->GetLastNode();
    vtkProp* part = node ? node->GetViewProp() : nullptr;
    if (part != nullptr && part != assembly)
    {
      fn(part, node->GetMatrix());
    }
  }
}

// The translucency of an actor follows the image of its texture, which vtkTexture reads as its
// producer left it. Bring the producers up to date before the props are sorted into the maps, as
// the textures do when they are drawn: an image that a filter makes translucent would otherwise
// cast the shadow of an opaque prop for a frame. A trivial producer has nothing to update.
void UpdateTextureProducers(vtkWebGPURenderer* renderer)
{
  auto update = [](vtkProp* prop)
  {
    // An actor without a mapper draws nothing, and its texture is not loaded.
    auto* actor = vtkActor::SafeDownCast(prop);
    vtkTexture* texture =
      actor && actor->GetVisibility() && actor->GetMapper() ? actor->GetTexture() : nullptr;
    vtkAlgorithm* producer = texture ? texture->GetInputAlgorithm() : nullptr;
    if (producer != nullptr && !vtkTrivialProducer::SafeDownCast(producer))
    {
      producer->Update();
    }
  };
  for (auto* prop : ::GetProps(renderer))
  {
    // A hidden prop draws nothing, and neither do the parts of a hidden assembly.
    if (!prop->GetVisibility())
    {
      continue;
    }
    if (::IsAssembly(prop))
    {
      ::ForEachPart(prop, [&](vtkProp* part, vtkMatrix4x4*) { update(part); });
    }
    else
    {
      update(prop);
    }
  }
}

// Whether a prop draws depth with the opaque geometry of the scene. A volume is drawn with the
// volumetric geometry, and a compute point cloud by a compute pass after the props, but both have
// the opaque geometry of a vtkProp. An actor without a mapper draws nothing, but keeps the bounds
// it had.
bool DrawsOpaqueDepth(vtkProp* prop)
{
  if (vtkVolume::SafeDownCast(prop))
  {
    return false;
  }
  auto* actor = vtkActor::SafeDownCast(prop);
  return !actor ||
    (actor->GetMapper() != nullptr &&
      !vtkWebGPUComputePointCloudMapper::SafeDownCast(actor->GetMapper()));
}

// Whether a prop that is not an assembly draws depth into the maps, drawn with keys: its own, or
// those of the assembly that draws it, which the assembly gives it as it draws it.
bool IsPartOccluder(vtkWebGPURenderer* renderer, vtkProp* prop, vtkInformation* keys)
{
  // A prop of the overlay has no place in the scene, and a skybox is its background.
  if (prop == nullptr || !prop->GetVisibility() || !vtkProp3D::SafeDownCast(prop) ||
    vtkSkybox::SafeDownCast(prop) || !::DrawsOpaqueDepth(prop))
  {
    return false;
  }
  // The key keeps a prop from casting shadows. It cannot make one cast that draws no depth.
  if (keys && keys->Has(vtkProp::SHADOW_OCCLUDER()) && keys->Get(vtkProp::SHADOW_OCCLUDER()) == 0)
  {
    return false;
  }
  // A composite prop of opacity 0 has opaque geometry, as its blocks may have an opacity of their
  // own. Without one, it draws nothing, and its bounds would only stretch the maps.
  auto* actor = vtkActor::SafeDownCast(prop);
  if (actor != nullptr && ::IsFullyTransparent(actor))
  {
    return false;
  }
  // An actor with translucent geometry is drawn into the deep framebuffer, without depth, even
  // where it is opaque. The polydata mappers draw the maps with pipelines of their own, which
  // write the depth of its opaque blocks; the pipelines of other mappers would draw nothing.
  const bool isActor = actor != nullptr;
  if (renderer != nullptr && renderer->GetUseDeepFramebufferTransparency() && isActor &&
    prop->HasTranslucentPolygonalGeometry() && !::DrawsDepthOnly(prop))
  {
    return false;
  }
  // A vtkProp has opaque geometry unless it says otherwise, which only an actor does. Another prop,
  // such as an image, draws its opaque geometry only when it has no translucent geometry.
  if (!prop->HasOpaqueGeometry() || (!isActor && prop->HasTranslucentPolygonalGeometry()))
  {
    return false;
  }
  // A prop with nothing to draw would activate the maps without a place in them.
  const double* bounds = prop->GetBounds();
  return bounds != nullptr && vtkMath::AreBoundsInitialized(bounds);
}

// Whether a prop that is not an assembly draws with polydata mappers, which have pipelines without
// color targets for the maps. The others are drawn into the color and selector attachments that
// their pipelines expect, after the depth of the first ones.
bool DrawsDepthOnly(vtkProp* prop)
{
  // Only the mappers of VTK itself: a subclass can add shader code, such as a discard, that the
  // pipelines of the maps would leave out.
  auto is = [](vtkObject* object, const std::type_info& type)
  { return object != nullptr && typeid(*object) == type; };
  if (auto* actor = vtkActor::SafeDownCast(prop))
  {
    vtkMapper* mapper = actor->GetMapper();
    // A composite mapper draws with batched polydata mappers, and a glyph mapper with polydata
    // mappers that draw instances.
    return is(mapper, typeid(vtkWebGPUPolyDataMapper)) ||
      is(mapper, typeid(vtkCompositePolyDataMapper)) || is(mapper, typeid(vtkWebGPUGlyph3DMapper));
  }
  // An image slice draws a textured quad with a polydata mapper.
  auto* image = vtkImageSlice::SafeDownCast(prop);
  return image != nullptr && is(image->GetMapper(), typeid(vtkWebGPUImageSliceMapper));
}

// Whether an actor that a polydata mapper of VTK draws has an opacity of 0 that nothing else
// changes: neither a back face property, nor an opacity of a block of its composite dataset or of
// its glyphs, nor shader code of its own, which a Slang program is too. It lets all of the light
// through. Forced to be opaque, it is left to the opaque maps.
bool IsFullyTransparent(vtkActor* actor)
{
  if (actor->GetProperty()->GetOpacity() > 0.0 || actor->GetBackfaceProperty() != nullptr ||
    actor->GetForceOpaque() || !::DrawsDepthOnly(actor))
  {
    return false;
  }
  vtkMapper* mapper = actor->GetMapper();
  vtkCompositeDataDisplayAttributes* blocks = nullptr;
  if (auto* composite = vtkCompositePolyDataMapper::SafeDownCast(mapper))
  {
    blocks = composite->GetCompositeDataDisplayAttributes();
  }
  else if (auto* glyphs = vtkGlyph3DMapper::SafeDownCast(mapper))
  {
    blocks = glyphs->GetBlockAttributes();
  }
  if (blocks != nullptr && blocks->HasBlockOpacities())
  {
    return false;
  }
  // A Slang program can be asked for with a module or a specialization alone.
  vtkShaderProperty* shaderProperty = actor->GetShaderProperty();
  return !shaderProperty->HasVertexShaderCode() && !shaderProperty->HasFragmentShaderCode() &&
    shaderProperty->GetNumberOfShaderReplacements() == 0 &&
    !vtkWebGPUSlangInternals::IsRequested(shaderProperty);
}

// Whether a prop that is not an assembly casts a shadow through the maps of the translucent props,
// drawn with keys: its own, or those of the assembly that draws it. Only the polydata mappers have
// pipelines that draw the light that translucent geometry lets through.
bool IsPartTranslucentOccluder(vtkProp* prop, vtkInformation* keys)
{
  auto* actor = vtkActor::SafeDownCast(prop);
  if (actor == nullptr || !actor->GetVisibility() || vtkSkybox::SafeDownCast(actor) ||
    !::DrawsDepthOnly(actor))
  {
    return false;
  }
  if (keys && keys->Has(vtkProp::SHADOW_OCCLUDER()) && keys->Get(vtkProp::SHADOW_OCCLUDER()) == 0)
  {
    return false;
  }
  if (!actor->HasTranslucentPolygonalGeometry())
  {
    return false;
  }
  // An actor of opacity 0 lets all of the light through, unless something else gives its
  // fragments an opacity.
  if (::IsFullyTransparent(actor))
  {
    return false;
  }
  const double* bounds = actor->GetBounds();
  return bounds != nullptr && vtkMath::AreBoundsInitialized(bounds);
}

// Whether a prop that is not an assembly casts a shadow, opaque or translucent.
bool IsPartCaster(
  vtkWebGPURenderer* renderer, vtkProp* prop, vtkInformation* keys, bool translucent)
{
  return translucent ? ::IsPartTranslucentOccluder(prop, keys)
                     : ::IsPartOccluder(renderer, prop, keys);
}

// Calls fn(part, matrix) for the parts of an assembly that cast shadows into the opaque maps, or
// into either maps when translucent is true, without placing them.
template <typename Function>
void ForEachCastingPart(
  vtkWebGPURenderer* renderer, vtkProp* assembly, bool translucent, Function fn)
{
  vtkInformation* keys = assembly->GetPropertyKeys();
  ::ForEachPart(assembly,
    [&](vtkProp* part, vtkMatrix4x4* matrix)
    {
      if (::IsPartCaster(renderer, part, keys, false) ||
        (translucent && ::IsPartCaster(renderer, part, keys, true)))
      {
        fn(part, matrix);
      }
    });
}

// Call fn with each part of an assembly that casts a shadow, opaque or translucent, placed and
// given the keys as the assembly places it and gives them when it draws it. The part keeps them
// after fn.
template <typename Function>
void ForEachCasterPart(
  vtkWebGPURenderer* renderer, vtkProp* assembly, bool translucent, Function fn)
{
  vtkInformation* keys = assembly->GetPropertyKeys();
  ::ForEachPart(assembly,
    [&](vtkProp* part, vtkMatrix4x4* matrix)
    {
      if (!::IsPartCaster(renderer, part, keys, translucent))
      {
        return;
      }
      if (part->GetPropertyKeys() != keys)
      {
        part->SetPropertyKeys(keys);
      }
      if (matrix)
      {
        part->PokeMatrix(matrix);
      }
      fn(part);
      if (matrix)
      {
        part->PokeMatrix(nullptr);
      }
    });
}

// Call fn with each part of an assembly that draws depth into the maps.
template <typename Function>
void ForEachOccluderPart(vtkWebGPURenderer* renderer, vtkProp* assembly, Function fn)
{
  ::ForEachCasterPart(renderer, assembly, /*translucent=*/false, fn);
}

// The bounds of what an occluder draws into the maps: for an assembly, those of the parts that
// cast shadows, opaque or translucent, where the assembly places them.
void AddOccluderBounds(
  vtkWebGPURenderer* renderer, vtkProp* prop, bool translucent, vtkBoundingBox& box)
{
  auto add = [&](vtkProp* part)
  {
    const double* bounds = part->GetBounds();
    if (bounds && vtkMath::AreBoundsInitialized(bounds))
    {
      box.AddBounds(bounds);
    }
  };
  if (!::IsAssembly(prop))
  {
    add(prop);
    return;
  }
  ::ForEachCasterPart(renderer, prop, translucent, add);
}

// When the image or the lookup table of a texture was last modified, which can change in place
// without modifying the texture.
vtkMTimeType GetTextureMTime(vtkTexture* texture)
{
  if (texture == nullptr)
  {
    return 0;
  }
  vtkMTimeType time = texture->GetMTime();
  // A texture that maps its scalars has a lookup table of its own.
  if (vtkScalarsToColors* lookupTable = texture->GetLookupTable())
  {
    time = std::max(time, lookupTable->GetMTime());
  }
  if (vtkAlgorithm* producer = texture->GetInputAlgorithm())
  {
    producer->Update();
  }
  if (vtkDataObject* image = texture->GetInputDataObject(0, 0))
  {
    time = std::max(time, image->GetMTime());
  }
  return time;
}

// When what a part of an assembly draws was last modified, without the part itself: the assembly
// modifies it whenever it places it, to draw it or to compute its bounds. The shadow maps compare
// where the assembly places it and what it draws with instead, see GetPartStates(). The inputs of
// the mapper of an actor are left to GetOccluderMTime().
vtkMTimeType GetPartContentMTime(vtkProp* part)
{
  vtkMTimeType time = 0;
  auto add = [&](vtkObject* object)
  {
    if (object != nullptr)
    {
      time = std::max(time, object->GetMTime());
    }
  };
  if (auto* actor = vtkActor::SafeDownCast(part))
  {
    add(actor->GetMapper());
    add(actor->GetProperty());
    add(actor->GetBackfaceProperty());
    add(actor->GetTexture());
    return time;
  }
  if (auto* image = vtkImageSlice::SafeDownCast(part))
  {
    // As vtkImageSlice::GetRedrawMTime(), without the slice.
    vtkImageMapper3D* mapper = image->GetMapper();
    add(mapper);
    if (mapper != nullptr && mapper->GetInputAlgorithm() != nullptr)
    {
      mapper->GetInputAlgorithm()->Update();
      add(mapper->GetInput());
    }
    vtkImageProperty* property = image->GetProperty();
    add(property);
    add(property ? property->GetLookupTable() : nullptr);
    return time;
  }
  return part->GetRedrawMTime();
}

// When what a prop draws was last modified. The redraw time of an actor covers the first input of
// its mapper, but neither its other inputs, like the source of a glyph mapper, nor its clipping
// planes, nor the image of its texture, whose transparent texels discard its fragments. The maps of
// the translucent props also hold the colors of the occluders, which their textures change.
vtkMTimeType GetOccluderMTime(
  vtkWebGPURenderer* renderer, vtkProp* prop, bool translucent, bool part = false)
{
  if (::IsAssembly(prop))
  {
    // The time stamp of an assembly follows those of its parts, which it modifies whenever it
    // places them: count the assembly alone, and what its parts that cast shadows draw. The parts
    // that start or stop casting change the part states, see GetPartStates().
    vtkMTimeType time = prop->vtkObject::GetMTime();
    ::ForEachCastingPart(renderer, prop, translucent,
      [&](vtkProp* assemblyPart, vtkMatrix4x4*) {
        time =
          std::max(time, ::GetOccluderMTime(renderer, assemblyPart, translucent, /*part=*/true));
      });
    // The assembly gives its keys to its parts as it draws them, which can be modified in place.
    if (vtkInformation* keys = prop->GetPropertyKeys())
    {
      time = std::max(time, keys->GetMTime());
    }
    return time;
  }
  vtkMTimeType time = part ? ::GetPartContentMTime(prop) : prop->GetRedrawMTime();
  auto* actor = vtkActor::SafeDownCast(prop);
  // The mapper of an image slice draws it with an actor that takes the shader property of the
  // slice.
  vtkShaderProperty* shaderProperty =
    (actor != nullptr || vtkImageSlice::SafeDownCast(prop) != nullptr) ? prop->GetShaderProperty()
                                                                       : nullptr;
  // The keys of the prop select its shaders, and they can be modified in place.
  if (vtkInformation* keys = prop->GetPropertyKeys())
  {
    time = std::max(time, keys->GetMTime());
  }
  // The shaders of the prop can move, clip or discard what it draws, with their textures too.
  if (auto* wgpuProperty = vtkWebGPUShaderProperty::SafeDownCast(shaderProperty))
  {
    for (int i = 0; i < wgpuProperty->GetNumberOfSlangTextures(); ++i)
    {
      time = std::max(time,
        ::GetTextureMTime(wgpuProperty->GetSlangTexture(wgpuProperty->GetNthSlangTextureName(i))));
    }
  }
  // The texture that the shaders sample discards the fragments of an actor where it is
  // transparent: the actor's own, or else the only color texture of its property.
  if (actor != nullptr)
  {
    vtkTexture* sampled = actor->GetTexture();
    time = std::max(
      time, ::GetTextureMTime(sampled ? sampled : vtkWebGPUActorInternals::GetActorTexture(actor)));
  }
  if (translucent && actor != nullptr)
  {
    for (const auto& texture : actor->GetProperty()->GetAllTextures())
    {
      time = std::max(time, ::GetTextureMTime(texture.second));
    }
  }
  if (shaderProperty != nullptr)
  {
    time = std::max({ time, shaderProperty->GetMTime(), shaderProperty->GetShaderMTime() });
    for (vtkUniforms* uniforms : { shaderProperty->GetFragmentCustomUniforms(),
           shaderProperty->GetVertexCustomUniforms(), shaderProperty->GetGeometryCustomUniforms() })
    {
      time = std::max(time, uniforms ? uniforms->GetMTime() : 0);
    }
  }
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
// The position and the direction of a light in world coordinates, as vtkWebGPULight lights the
// scene with them: it applies the user light transform of the renderer to the lights that are
// neither scene lights nor headlights, in view coordinates, to the position as a point and to the
// direction as a normal.
void GetLightGeometry(vtkRenderer* renderer, vtkLight* light, double position[3],
  double direction[3], double& coneAngle)
{
  coneAngle = light->GetConeAngle();
  double focal[3];
  if (light->LightTypeIsHeadlight())
  {
    // vtkWebGPULight lights along the -z axis of the view coordinates, whatever the position and
    // the focal point of the light, which do not follow the camera when LightFollowCamera is off.
    // The model transform of the camera is part of those coordinates.
    vtkNew<vtkMatrix4x4> viewToWorld;
    vtkMatrix4x4::Invert(renderer->GetActiveCamera()->GetModelViewTransformMatrix(), viewToWorld);
    const double origin[4] = { 0.0, 0.0, 0.0, 1.0 };
    const double axis[4] = { 0.0, 0.0, -1.0, 0.0 };
    double point[4];
    double vector[4];
    viewToWorld->MultiplyPoint(origin, point);
    viewToWorld->MultiplyPoint(axis, vector);
    for (int i = 0; i < 3; ++i)
    {
      position[i] = point[i] / point[3];
      direction[i] = vector[i];
    }
    if (vtkMath::Normalize(direction) == 0.0)
    {
      direction[2] = -1.0;
    }
    return;
  }
  light->GetTransformedPosition(position);
  light->GetTransformedFocalPoint(focal);
  vtkMath::Subtract(focal, position, direction);
  if (vtkMath::Normalize(direction) == 0.0)
  {
    direction[0] = 0.0;
    direction[1] = 0.0;
    direction[2] = -1.0;
  }
  // vtkWebGPULight takes the position to view coordinates as a point and the direction as a
  // normal, through the model view transform of the camera, which a model transform can scale.
  // The shadow map is drawn in world coordinates: take them back there, the direction as the
  // vector it is in view coordinates.
  vtkTransform* user = light->LightTypeIsSceneLight() ? nullptr : renderer->GetUserLightTransform();
  vtkTransform* view = renderer->GetActiveCamera()->GetModelViewTransformObject();
  vtkNew<vtkTransform> viewToWorld;
  viewToWorld->SetMatrix(view->GetMatrix());
  viewToWorld->Inverse();
  double viewPoint[3];
  view->TransformPoint(position, viewPoint);
  double viewDirection[3];
  view->TransformNormal(direction, viewDirection);
  if (user != nullptr)
  {
    user->TransformPoint(viewPoint, viewPoint);
    user->TransformNormal(viewDirection, viewDirection);
  }
  viewToWorld->TransformPoint(viewPoint, position);
  viewToWorld->TransformVector(viewDirection, direction);
  if (light->GetPositional() && coneAngle < 90.0 && vtkMath::Normalize(viewDirection) > 0.0 &&
    vtkMath::Normalize(direction) > 0.0)
  {
    // vtkWebGPULight tests the cone in view coordinates. A model transform that does not keep
    // angles makes it an elliptic cone in world coordinates: the map takes the widest angle of its
    // edge to the axis.
    double u[3];
    double v[3];
    vtkMath::Perpendiculars(viewDirection, u, v, 0.0);
    const double theta = vtkMath::RadiansFromDegrees(coneAngle);
    double widest = 0.0;
    for (int k = 0; k < 32; ++k)
    {
      const double phi = 2.0 * vtkMath::Pi() * k / 32.0;
      double edge[3];
      for (int i = 0; i < 3; ++i)
      {
        edge[i] = std::cos(theta) * viewDirection[i] +
          std::sin(theta) * (std::cos(phi) * u[i] + std::sin(phi) * v[i]);
      }
      double worldEdge[3];
      viewToWorld->TransformVector(edge, worldEdge);
      if (vtkMath::Normalize(worldEdge) > 0.0)
      {
        widest =
          std::max(widest, std::acos(std::clamp(vtkMath::Dot(worldEdge, direction), -1.0, 1.0)));
      }
    }
    coneAngle = std::min(vtkMath::DegreesFromRadians(widest), 89.0);
  }
  if (vtkMath::Normalize(direction) == 0.0)
  {
    direction[2] = -1.0;
  }
}

// Whether the map of a light has a perspective projection, which it has for a spot light. A
// headlight shines along the view direction, as a directional light, positional or not.
bool HasPerspectiveMap(vtkLight* light)
{
  return light->GetPositional() && !light->LightTypeIsHeadlight();
}

void FitLightCamera(const double position[3], const double lightDirection[3], double coneAngle,
  vtkLight* light, const double bounds[6], std::uint32_t resolution, vtkWebGPUCamera* camera)
{
  // Lengths below this one cannot separate the planes and the position of the camera, as when
  // the occluders are a plate across the light.
  const double extent = std::sqrt(
    vtkMath::Distance2BetweenPoints(std::array<double, 3>{ bounds[0], bounds[2], bounds[4] }.data(),
      std::array<double, 3>{ bounds[1], bounds[3], bounds[5] }.data()));
  const double minimum = std::max(1e-3 * extent, 1e-12);
  double direction[3] = { lightDirection[0], lightDirection[1], lightDirection[2] };
  double right[3];
  double up[3];
  vtkMath::Perpendiculars(direction, right, up, 0.0);
  camera->SetViewUp(up);

  if (::HasPerspectiveMap(light))
  {
    double nearest = 0.0;
    double farthest = 0.0;
    ::ProjectBounds(bounds, position, direction, nearest, farthest);
    // The planes stay clear of the occluders, which they would clip. Depth precision is lost when
    // the near plane comes too close to the light.
    const double margin = std::max(0.01 * (farthest - nearest), minimum);
    if (nearest > 0.0)
    {
      // Halfway at most to the nearest occluder, which can be small and close to the light.
      nearest -= std::min(margin, 0.5 * nearest);
    }
    else
    {
      // The occluders surround the light: keep as much depth precision as the scene allows.
      nearest = std::max(1e-4 * std::max(farthest, minimum), 1e-12);
    }
    farthest = std::max(farthest + margin, 2.0 * nearest);
    camera->ParallelProjectionOff();
    camera->SetPosition(position);
    camera->SetFocalPoint(position[0] + direction[0] * nearest,
      position[1] + direction[1] * nearest, position[2] + direction[2] * nearest);
    // The cone angle goes from the axis of the cone to its edge.
    camera->SetViewAngle(2.0 * coneAngle);
    camera->SetClippingRange(nearest, farthest);
  }
  else
  {
    const double origin[3] = { 0.0, 0.0, 0.0 };
    double low[3];
    double high[3];
    ::ProjectBounds(bounds, origin, right, low[0], high[0]);
    ::ProjectBounds(bounds, origin, up, low[1], high[1]);
    ::ProjectBounds(bounds, origin, direction, low[2], high[2]);
    const double depth = std::max(high[2] - low[2], minimum);
    // The camera looks at the bounds from just before them.
    const double margin = std::max(0.01 * depth, minimum);
    const double center[2] = { 0.5 * (low[0] + high[0]), 0.5 * (low[1] + high[1]) };
    double eye[3];
    for (int i = 0; i < 3; ++i)
    {
      eye[i] = center[0] * right[i] + center[1] * up[i] + (low[2] - margin) * direction[i];
    }
    // The filter reads a few texels around a position, which have to be in the map too.
    const double border = 1.0 + 8.0 / resolution;
    const double size = std::max({ high[0] - low[0], high[1] - low[1], minimum });
    camera->ParallelProjectionOn();
    camera->SetPosition(eye);
    camera->SetFocalPoint(
      eye[0] + direction[0] * depth, eye[1] + direction[1] * depth, eye[2] + direction[2] * depth);
    camera->SetParallelScale(0.5 * size * border);
    // The nearest occluder is margin away from the camera: the planes leave room on both sides.
    camera->SetClippingRange(0.5 * margin, 2.0 * margin + depth);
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
  // vtkWebGPULight lights along the view direction from a headlight, positional or not.
  if (light->GetPositional() && !light->LightTypeIsHeadlight() && light->GetConeAngle() >= 90.0)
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
bool vtkWebGPUShadowMaps::DrawsDepthOnly(vtkProp* prop)
{
  return ::DrawsDepthOnly(prop);
}

//------------------------------------------------------------------------------
bool vtkWebGPUShadowMaps::IsOccluder(vtkWebGPURenderer* renderer, vtkProp* prop)
{
  if (prop == nullptr || !prop->GetVisibility())
  {
    return false;
  }
  vtkInformation* keys = prop->GetPropertyKeys();
  if (::IsAssembly(prop))
  {
    // An assembly draws each of its parts on its own, with the keys of the assembly: it casts
    // shadows when one of them does.
    if (keys && keys->Has(vtkProp::SHADOW_OCCLUDER()) && keys->Get(vtkProp::SHADOW_OCCLUDER()) == 0)
    {
      return false;
    }
    bool casts = false;
    ::ForEachPart(prop, [&](vtkProp* part, vtkMatrix4x4*)
      { casts = casts || ::IsPartOccluder(renderer, part, keys); });
    return casts;
  }
  return ::IsPartOccluder(renderer, prop, keys);
}

//------------------------------------------------------------------------------
bool vtkWebGPUShadowMaps::IsTranslucentOccluder(vtkProp* prop)
{
  if (prop == nullptr || !prop->GetVisibility())
  {
    return false;
  }
  vtkInformation* keys = prop->GetPropertyKeys();
  if (::IsAssembly(prop))
  {
    if (keys && keys->Has(vtkProp::SHADOW_OCCLUDER()) && keys->Get(vtkProp::SHADOW_OCCLUDER()) == 0)
    {
      return false;
    }
    bool casts = false;
    ::ForEachPart(prop, [&](vtkProp* part, vtkMatrix4x4*)
      { casts = casts || ::IsPartTranslucentOccluder(part, keys); });
    return casts;
  }
  return ::IsPartTranslucentOccluder(prop, keys);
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
  this->HasTranslucentOccluders = false;
  if (renderer->GetUseShadows() || renderer->RequestedShadowMapResolution > 0)
  {
    // As Allocate() gives a map to the lights of the light buffer of the renderer: the lights that
    // are on, in order, up to MaximumNumberOfLights of them.
    bool castsShadows = false;
    std::size_t index = 0;
    for (auto* light : vtk::Range(renderer->GetLights()))
    {
      if (!light->GetSwitch())
      {
        continue;
      }
      if (index++ >= vtkWebGPUShadowMaps::MaximumNumberOfLights)
      {
        break;
      }
      if (vtkWebGPUShadowMaps::LightCastsShadows(light))
      {
        castsShadows = true;
        break;
      }
    }
    if (castsShadows)
    {
      ::UpdateTextureProducers(renderer);
      for (auto* prop : ::GetProps(renderer))
      {
        this->Active = this->Active || vtkWebGPUShadowMaps::IsOccluder(renderer, prop);
        this->HasTranslucentOccluders =
          this->HasTranslucentOccluders || vtkWebGPUShadowMaps::IsTranslucentOccluder(prop);
        if (this->Active && this->HasTranslucentOccluders)
        {
          break;
        }
      }
      this->Active = this->Active || this->HasTranslucentOccluders;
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
  // A renderer that draws no shadows in this frame needs no resources. While it uses shadows, it
  // keeps the ones it has for the frames that draw them again; the maps of four lights at 2048
  // texels take 64 MiB, three times as much while translucent props cast shadows. Once it stops
  // using shadows, it releases them.
  if (!this->Active)
  {
    this->Lights.clear();
    if (!renderer->GetUseShadows() && renderer->RequestedShadowMapResolution <= 0 &&
      (this->Maps || this->Color || this->TranslucentMaps))
    {
      this->ReleaseGraphicsResources();
    }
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
  if (!this->TransmittanceSampler)
  {
    WGPUSamplerDescriptor descriptor = WGPU_SAMPLER_DESCRIPTOR_INIT;
    descriptor.label = WGPUStringView{ "ShadowMapTransmittanceSampler", WGPU_STRLEN };
    descriptor.addressModeU = WGPUAddressMode_ClampToEdge;
    descriptor.addressModeV = WGPUAddressMode_ClampToEdge;
    descriptor.addressModeW = WGPUAddressMode_ClampToEdge;
    descriptor.magFilter = WGPUFilterMode_Linear;
    descriptor.minFilter = WGPUFilterMode_Linear;
    this->TransmittanceSampler =
      vtkWebGPU::Sampler::Acquire(wgpuDeviceCreateSampler(configuration->GetDevice(), &descriptor));
    changed = true;
  }
  if (!this->TransmittancePlaceholder)
  {
    this->TransmittancePlaceholder =
      vtkWebGPU::Texture::Acquire(configuration->CreateTexture({ 1, 1, 1 }, WGPUTextureDimension_2D,
        vtkWebGPUShadowMaps::TransmittanceFormat, usage, 1, "ShadowMapTransmittancePlaceholder"));
    this->TransmittancePlaceholderView =
      ::MakeDepthView(this->TransmittancePlaceholder, WGPUTextureViewDimension_2DArray,
        WGPUTextureAspect_All, 0, 1, "ShadowMapTransmittancePlaceholderView");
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
      if (lights.size() < vtkWebGPUShadowMaps::MaximumNumberOfLights &&
        vtkWebGPUShadowMaps::LightCastsShadows(shadowLight.Light))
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
  else
  {
    // Keep the light geometry that the maps were drawn with.
    for (std::size_t i = 0; i < lights.size(); ++i)
    {
      lights[i].Position = this->Lights[i].Position;
      lights[i].Direction = this->Lights[i].Direction;
      lights[i].ConeAngle = this->Lights[i].ConeAngle;
      lights[i].Perspective = this->Lights[i].Perspective;
    }
  }
  this->Lights = std::move(lights);
  if (!this->Parameters)
  {
    this->Parameters = vtkWebGPU::Buffer::Acquire(
      configuration->CreateBuffer(vtkWebGPUShadowMaps::MaximumNumberOfLights * sizeof(ShadowBlock),
        static_cast<WGPUBufferUsage>(WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst), false,
        "ShadowMapParameters"));
    changed = true;
  }

  if (layers > 0)
  {
    // A render pass that asks for shadow maps sets their resolution.
    const int requested = renderer->RequestedShadowMapResolution > 0
      ? renderer->RequestedShadowMapResolution
      : renderer->GetShadowMapResolution();
    // The device may not have textures as large as the renderer allows.
    WGPULimits limits = WGPU_LIMITS_INIT;
    std::uint32_t largest = 8192;
    if (wgpuDeviceGetLimits(configuration->GetDevice(), &limits) == WGPUStatus_Success)
    {
      largest = std::min(largest, limits.maxTextureDimension2D);
    }
    const auto resolution =
      std::clamp(static_cast<std::uint32_t>(std::max(requested, 1)), 1u, largest);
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
    // The maps of the translucent props, while some cast shadows: the depth of the nearest one,
    // and the light that they let through, which starts white.
    if (this->HasTranslucentOccluders &&
      (!this->TranslucentMaps || resized || this->TranslucentLayers != layers ||
        this->DepthFormat != depthFormat))
    {
      this->TranslucentMaps =
        vtkWebGPU::Texture::Acquire(configuration->CreateTexture({ resolution, resolution, layers },
          WGPUTextureDimension_2D, depthFormat, usage, 1, "TranslucentShadowMaps"));
      this->TranslucentMapsView =
        ::MakeDepthView(this->TranslucentMaps, WGPUTextureViewDimension_2DArray,
          WGPUTextureAspect_DepthOnly, 0, layers, "TranslucentShadowMapsView");
      this->Transmittance = vtkWebGPU::Texture::Acquire(
        configuration->CreateTexture({ resolution, resolution, layers }, WGPUTextureDimension_2D,
          vtkWebGPUShadowMaps::TransmittanceFormat, usage, 1, "ShadowMapTransmittance"));
      this->TransmittanceView =
        ::MakeDepthView(this->Transmittance, WGPUTextureViewDimension_2DArray,
          WGPUTextureAspect_All, 0, layers, "ShadowMapTransmittanceView");
      this->TranslucentLayerViews.clear();
      this->TransmittanceLayerViews.clear();
      for (std::uint32_t layer = 0; layer < layers; ++layer)
      {
        this->TranslucentLayerViews.emplace_back(
          ::MakeDepthView(this->TranslucentMaps, WGPUTextureViewDimension_2D, WGPUTextureAspect_All,
            layer, 1, "TranslucentShadowMapLayerView"));
        this->TransmittanceLayerViews.emplace_back(
          ::MakeDepthView(this->Transmittance, WGPUTextureViewDimension_2D, WGPUTextureAspect_All,
            layer, 1, "ShadowMapTransmittanceLayerView"));
      }
      this->TranslucentLayers = layers;
      this->Outdated = true;
      changed = true;
    }
    this->Resolution = resolution;
  }
  if (!this->HasTranslucentOccluders && this->TranslucentMaps)
  {
    this->ReleaseTranslucentMaps();
    this->Outdated = true;
    changed = true;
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
    const std::unordered_set<vtkWebGPUComputePass*> postPasses =
      vtkWebGPUShadowMaps::GetComputePasses(renderer, /*preRender=*/false, /*postRender=*/true);
    this->PostRenderComputeWrites = false;
    for (const bool translucent : { false, true })
    {
      for (auto* prop : translucent ? this->TranslucentOccluders : this->Occluders)
      {
        this->PostRenderComputeWrites = this->PostRenderComputeWrites ||
          vtkWebGPUShadowMaps::SharesBuffersWithCompute(postPasses, renderer, prop, translucent);
      }
    }
  }
  this->WriteParameters(renderer);
}

//------------------------------------------------------------------------------
bool vtkWebGPUShadowMaps::NeedsDrawing(vtkWebGPURenderer* renderer) const
{
  if (this->Outdated || this->PostRenderComputeWrites)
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
    // The maps depend on where the light is and where it shines, not on its color, its intensity
    // or its shadow attenuation, which the shaders read from the buffers of each frame. A light
    // that follows the camera keeps its time stamp, unlike its transform, and the user light
    // transform moves the lights that are neither scene lights nor headlights, which setting
    // another transform, or none, does not modify.
    if (::HasPerspectiveMap(shadowLight.Light) != shadowLight.Perspective)
    {
      return true;
    }
    std::array<double, 3> position;
    std::array<double, 3> direction;
    double coneAngle = 0.0;
    ::GetLightGeometry(renderer, shadowLight.Light, position.data(), direction.data(), coneAngle);
    // The round trip through the view coordinates moves a static light by a few ulps when the
    // camera moves.
    auto differs = [](double a, double b)
    { return std::abs(a - b) > 1e-9 * std::max(1.0, std::abs(a)); };
    if (differs(coneAngle, shadowLight.ConeAngle))
    {
      return true;
    }
    for (int i = 0; i < 3; ++i)
    {
      if (differs(position[i], shadowLight.Position[i]) ||
        differs(direction[i], shadowLight.Direction[i]))
      {
        return true;
      }
    }
  }
  // A compute pass can change on the device the geometry of a prop whose polydata mapper shares
  // its buffers with it, which no time stamp tells: draw the maps in every frame while such a prop
  // casts shadows and a pipeline of the renderer has the pass, from the frame the pipeline is added
  // in, before it is set up, until it releases its passes. A pass that runs after the renderer
  // draws moves the prop once more after the last of these frames, see PostRenderComputeWrites.
  const std::unordered_set<vtkWebGPUComputePass*> passes =
    vtkWebGPUShadowMaps::GetComputePasses(renderer, /*preRender=*/true, /*postRender=*/true);
  // The occluders, opaque and translucent, in the order the maps were drawn with, and what they
  // draw. The bounds of the translucent occluders that the maps were fitted to count until the maps
  // are drawn without them.
  std::size_t opaqueIndex = 0;
  std::size_t translucentIndex = 0;
  for (auto* prop : ::GetProps(renderer))
  {
    const bool opaque = vtkWebGPUShadowMaps::IsOccluder(renderer, prop);
    const bool translucent =
      this->HasTranslucentOccluders && vtkWebGPUShadowMaps::IsTranslucentOccluder(prop);
    if (!opaque && !translucent)
    {
      continue;
    }
    if (opaque && (opaqueIndex >= this->Occluders.size() || this->Occluders[opaqueIndex++] != prop))
    {
      return true;
    }
    if (translucent &&
      (translucentIndex >= this->TranslucentOccluders.size() ||
        this->TranslucentOccluders[translucentIndex++] != prop))
    {
      return true;
    }
    if (vtkWebGPUShadowMaps::SharesBuffersWithCompute(passes, renderer, prop, translucent) ||
      ::GetOccluderMTime(renderer, prop, translucent) > drawTime)
    {
      return true;
    }
  }
  if (opaqueIndex != this->Occluders.size() ||
    translucentIndex != this->TranslucentOccluders.size())
  {
    return true;
  }
  return this->GetPartStates(renderer) != this->PartStates;
}

//------------------------------------------------------------------------------
std::unordered_set<vtkWebGPUComputePass*> vtkWebGPUShadowMaps::GetComputePasses(
  vtkWebGPURenderer* renderer, bool preRender, bool postRender)
{
  std::unordered_set<vtkWebGPUComputePass*> passes;
  const auto addPasses = [&](
                           const std::vector<vtkSmartPointer<vtkWebGPUComputePipeline>>& pipelines)
  {
    for (const auto& pipeline : pipelines)
    {
      for (const auto& pass : pipeline->GetComputePasses())
      {
        passes.insert(pass);
      }
    }
  };
  if (preRender)
  {
    addPasses(renderer->GetSetupPreRenderComputePipelines());
    addPasses(renderer->NotSetupPreRenderComputePipelines);
  }
  if (postRender)
  {
    addPasses(renderer->GetSetupPostRenderComputePipelines());
    addPasses(renderer->NotSetupPostRenderComputePipelines);
  }
  return passes;
}

//------------------------------------------------------------------------------
bool vtkWebGPUShadowMaps::SharesBuffersWithCompute(
  const std::unordered_set<vtkWebGPUComputePass*>& passes, vtkWebGPURenderer* renderer,
  vtkProp* prop, bool translucent)
{
  if (passes.empty())
  {
    return false;
  }
  if (::IsAssembly(prop))
  {
    bool shares = false;
    ::ForEachCastingPart(renderer, prop, translucent,
      [&](vtkProp* part, vtkMatrix4x4*)
      {
        shares =
          shares || vtkWebGPUShadowMaps::SharesBuffersWithCompute(passes, renderer, part, false);
      });
    return shares;
  }
  auto* actor = vtkActor::SafeDownCast(prop);
  auto* mapper = vtkWebGPUPolyDataMapper::SafeDownCast(actor ? actor->GetMapper() : nullptr);
  if (mapper == nullptr)
  {
    return false;
  }
  // The pass of a buffer is only compared: a released pass may no longer exist.
  const auto written = [&](vtkWebGPUComputeRenderBuffer* buffer)
  { return buffer != nullptr && passes.count(buffer->GetAssociatedComputePass()) != 0; };
  return std::any_of(mapper->SetupComputeRenderBuffers.begin(),
           mapper->SetupComputeRenderBuffers.end(),
           [&](const auto& buffer) { return written(buffer); }) ||
    std::any_of(mapper->NotSetupComputeRenderBuffers.begin(),
      mapper->NotSetupComputeRenderBuffers.end(),
      [&](const auto& buffer) { return written(buffer); });
}

//------------------------------------------------------------------------------
bool vtkWebGPUShadowMaps::PartState::operator==(const PartState& other) const
{
  return this->Part == other.Part && this->Translucent == other.Translucent &&
    this->Matrix == other.Matrix && this->Objects == other.Objects && this->Forced == other.Forced;
}

//------------------------------------------------------------------------------
std::vector<vtkWebGPUShadowMaps::PartState> vtkWebGPUShadowMaps::GetPartStates(
  vtkWebGPURenderer* renderer) const
{
  std::vector<PartState> states;
  for (const bool translucent : { false, true })
  {
    for (auto* prop : translucent ? this->TranslucentOccluders : this->Occluders)
    {
      if (!::IsAssembly(prop))
      {
        continue;
      }
      vtkInformation* keys = prop->GetPropertyKeys();
      ::ForEachPart(prop,
        [&](vtkProp* part, vtkMatrix4x4* matrix)
        {
          if (!::IsPartCaster(renderer, part, keys, translucent))
          {
            return;
          }
          PartState state;
          state.Part = part;
          state.Translucent = translucent;
          // A vtkPropAssembly in another one places its parts with no matrix of the path: they
          // keep their own.
          auto* prop3D = vtkProp3D::SafeDownCast(part);
          if (matrix == nullptr && prop3D != nullptr)
          {
            matrix = prop3D->GetMatrix();
          }
          if (matrix != nullptr)
          {
            std::copy_n(matrix->GetData(), 16, state.Matrix.begin());
          }
          if (auto* actor = vtkActor::SafeDownCast(part))
          {
            state.Objects = { actor->GetMapper(), actor->GetProperty(),
              actor->GetBackfaceProperty(), actor->GetTexture(), actor->GetShaderProperty() };
            state.Forced = { actor->GetForceOpaque(), actor->GetForceTranslucent() };
          }
          else if (auto* image = vtkImageSlice::SafeDownCast(part))
          {
            state.Objects = { image->GetMapper(), image->GetProperty(), nullptr, nullptr,
              image->GetShaderProperty() };
            state.Forced = { false, image->GetForceTranslucent() };
          }
          states.push_back(state);
        });
    }
  }
  return states;
}

//------------------------------------------------------------------------------
void vtkWebGPUShadowMaps::FitLightCameras(vtkWebGPURenderer* renderer)
{
  this->Occluders.clear();
  this->TranslucentOccluders.clear();
  // The maps hold the translucent occluders too, whose shadows they draw.
  vtkBoundingBox box;
  for (auto* prop : ::GetProps(renderer))
  {
    if (vtkWebGPUShadowMaps::IsOccluder(renderer, prop))
    {
      this->Occluders.push_back(prop);
      ::AddOccluderBounds(renderer, prop, /*translucent=*/false, box);
    }
    if (this->HasTranslucentOccluders && vtkWebGPUShadowMaps::IsTranslucentOccluder(prop))
    {
      this->TranslucentOccluders.push_back(prop);
      ::AddOccluderBounds(renderer, prop, /*translucent=*/true, box);
    }
  }
  this->PartStates = this->GetPartStates(renderer);
  double bounds[6];
  box.GetBounds(bounds);
  for (auto& shadowLight : this->Lights)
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
    ::GetLightGeometry(renderer, shadowLight.Light, shadowLight.Position.data(),
      shadowLight.Direction.data(), shadowLight.ConeAngle);
    shadowLight.Perspective = ::HasPerspectiveMap(shadowLight.Light);
    ::FitLightCamera(shadowLight.Position.data(), shadowLight.Direction.data(),
      shadowLight.ConeAngle, shadowLight.Light, bounds, this->Resolution, camera);
  }
}

//------------------------------------------------------------------------------
void vtkWebGPUShadowMaps::AllocateAttachments(vtkWebGPURenderer* renderer)
{
  auto* window = vtkWebGPURenderWindow::SafeDownCast(renderer->GetRenderWindow());
  auto* configuration = window->GetWGPUConfiguration();
  const WGPUTextureFormat colorFormat = renderer->GetColorTextureFormat();
  const WGPUTextureFormat idsFormat = window->GetPreferredSelectorIdsTextureFormat();
  if (this->Color && this->AttachmentsResolution == this->Resolution &&
    this->ColorFormat == colorFormat && this->IdsFormat == idsFormat)
  {
    return;
  }
  const std::uint32_t resolution = this->Resolution;
  // Nothing reads them, and nothing has to keep them past the render pass.
  this->Color = vtkWebGPU::Texture::Acquire(
    configuration->CreateTexture({ resolution, resolution, 1 }, WGPUTextureDimension_2D,
      colorFormat, WGPUTextureUsage_RenderAttachment, 1, "ShadowMapColor"));
  this->ColorView = vtkWebGPU::TextureView::Acquire(wgpuTextureCreateView(this->Color, nullptr));
  this->Ids =
    vtkWebGPU::Texture::Acquire(configuration->CreateTexture({ resolution, resolution, 1 },
      WGPUTextureDimension_2D, idsFormat, WGPUTextureUsage_RenderAttachment, 1, "ShadowMapIds"));
  this->IdsView = vtkWebGPU::TextureView::Acquire(wgpuTextureCreateView(this->Ids, nullptr));
  this->ColorFormat = colorFormat;
  this->IdsFormat = idsFormat;
  this->AttachmentsResolution = resolution;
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
  const bool recordingTranslucentPass = renderer->RecordingTranslucentPass;
  renderer->RecordingTranslucentPass = true;
  for (auto* occluder : this->TranslucentOccluders)
  {
    if (synchronized.count(occluder) == 0)
    {
      occluder->RenderTranslucentPolygonalGeometry(renderer);
    }
  }
  renderer->RecordingTranslucentPass = recordingTranslucentPass;

  // Draw the occluders, or the parts of an assembly that draw depth into the maps, which are the
  // ones its bounds hold, that draw depth only or not.
  auto drawOccluders = [&](bool depthOnly)
  {
    auto draw = [&](vtkProp* part)
    {
      if (::DrawsDepthOnly(part) == depthOnly)
      {
        part->RenderOpaqueGeometry(renderer);
      }
    };
    for (auto* occluder : this->Occluders)
    {
      if (::IsAssembly(occluder))
      {
        ::ForEachOccluderPart(renderer, occluder, draw);
      }
      else
      {
        draw(occluder);
      }
    }
  };
  bool withAttachments = false;
  for (auto* occluder : this->Occluders)
  {
    if (::IsAssembly(occluder))
    {
      ::ForEachOccluderPart(renderer, occluder,
        [&](vtkProp* part) { withAttachments = withAttachments || !::DrawsDepthOnly(part); });
    }
    else
    {
      withAttachments = withAttachments || !::DrawsDepthOnly(occluder);
    }
  }
  if (withAttachments)
  {
    this->AllocateAttachments(renderer);
  }
  else
  {
    this->Color = nullptr;
    this->ColorView = nullptr;
    this->Ids = nullptr;
    this->IdsView = nullptr;
  }

  // A render bundle binds the scene bind group with the camera of the renderer.
  const bool useRenderBundles = renderer->UseRenderBundles;
  const auto renderStage = renderer->RenderStage;
  renderer->UseRenderBundles = false;
  // The opaque maps hold the opaque geometry, which the opaque pass draws.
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
    // The polydata mappers draw depth alone, into the cleared map. The other occluders are drawn
    // after them, with the color and selector attachments that their pipelines expect.
    for (const bool depthOnly : { true, false })
    {
      if (!depthOnly && !withAttachments)
      {
        break;
      }
      std::vector<WGPUTextureView> colorViews;
      if (!depthOnly)
      {
        colorViews = { this->ColorView, this->IdsView };
      }
      vtkWebGPURenderPassDescriptorInternals renderPassDescriptor(colorViews,
        this->LayerViews[layer], /*clearColor=*/true, /*clearDepth=*/depthOnly,
        /*clearStencil=*/depthOnly);
      renderPassDescriptor.label =
        WGPUStringView{ depthOnly ? "vtkWebGPUShadowMaps::DrawMaps"
                                  : "vtkWebGPUShadowMaps::DrawMaps(attachments)",
          WGPU_STRLEN };
      vtkWebGPU::ReleaseAndNull(renderer->WGPURenderEncoder, wgpuRenderPassEncoderRelease);
      renderer->WGPURenderEncoder =
        window->NewRenderPass(static_cast<WGPURenderPassDescriptor&>(renderPassDescriptor));
      if (renderer->WGPURenderEncoder == nullptr)
      {
        continue;
      }
      renderer->RenderStage = vtkWebGPURenderer::RenderStageEnum::RecordingCommands;
      renderer->DrawingShadowMap = depthOnly ? vtkWebGPURenderer::ShadowMapPass::Depth
                                             : vtkWebGPURenderer::ShadowMapPass::None;
      wgpuRenderPassEncoderSetBindGroup(renderer->WGPURenderEncoder, 0, sceneBindGroup, 0, nullptr);
      wgpuRenderPassEncoderSetViewport(
        renderer->WGPURenderEncoder, 0.0f, 0.0f, size, size, 0.0f, 1.0f);
      wgpuRenderPassEncoderSetScissorRect(
        renderer->WGPURenderEncoder, 0, 0, this->Resolution, this->Resolution);
      drawOccluders(depthOnly);
      renderer->DrawingShadowMap = vtkWebGPURenderer::ShadowMapPass::None;
      wgpuRenderPassEncoderEnd(renderer->WGPURenderEncoder);
      vtkWebGPU::ReleaseAndNull(renderer->WGPURenderEncoder, wgpuRenderPassEncoderRelease);
    }
    if (!this->TranslucentOccluders.empty() && layer < this->TranslucentLayerViews.size())
    {
      this->DrawTranslucentMaps(renderer, sceneBindGroup, layer);
    }
  }
  renderer->RenderStage = renderStage;
  renderer->UseRenderBundles = useRenderBundles;
  renderer->RecordingTranslucentPass = recordingTranslucentPass;
  this->DrawTime.Modified();
  this->Outdated = false;
}

//------------------------------------------------------------------------------
void vtkWebGPUShadowMaps::DrawTranslucentMaps(
  vtkWebGPURenderer* renderer, WGPUBindGroup sceneBindGroup, std::size_t layer)
{
  auto* window = vtkWebGPURenderWindow::SafeDownCast(renderer->GetRenderWindow());
  const auto size = static_cast<float>(this->Resolution);
  // First the depth of the nearest translucent occluder, which tells the positions behind them.
  // Then the light that they let through, which they multiply, in front of the opaque occluders.
  for (const auto pass :
    { vtkWebGPURenderer::ShadowMapPass::Depth, vtkWebGPURenderer::ShadowMapPass::Transmittance })
  {
    const bool depth = pass == vtkWebGPURenderer::ShadowMapPass::Depth;
    std::vector<WGPUTextureView> colorViews;
    if (!depth)
    {
      colorViews = { this->TransmittanceLayerViews[layer] };
    }
    vtkWebGPURenderPassDescriptorInternals renderPassDescriptor(colorViews,
      depth ? this->TranslucentLayerViews[layer].Get() : this->LayerViews[layer].Get(),
      /*clearColor=*/true, /*clearDepth=*/depth, /*clearStencil=*/depth);
    renderPassDescriptor.ColorAttachments[0].clearValue = { 1.0, 1.0, 1.0, 1.0 };
    renderPassDescriptor.label =
      WGPUStringView{ depth ? "vtkWebGPUShadowMaps::DrawTranslucentMaps(depth)"
                            : "vtkWebGPUShadowMaps::DrawTranslucentMaps(transmittance)",
        WGPU_STRLEN };
    vtkWebGPU::ReleaseAndNull(renderer->WGPURenderEncoder, wgpuRenderPassEncoderRelease);
    renderer->WGPURenderEncoder =
      window->NewRenderPass(static_cast<WGPURenderPassDescriptor&>(renderPassDescriptor));
    if (renderer->WGPURenderEncoder == nullptr)
    {
      continue;
    }
    renderer->RenderStage = vtkWebGPURenderer::RenderStageEnum::RecordingCommands;
    renderer->DrawingShadowMap = pass;
    renderer->RecordingTranslucentPass = true;
    wgpuRenderPassEncoderSetBindGroup(renderer->WGPURenderEncoder, 0, sceneBindGroup, 0, nullptr);
    wgpuRenderPassEncoderSetViewport(
      renderer->WGPURenderEncoder, 0.0f, 0.0f, size, size, 0.0f, 1.0f);
    wgpuRenderPassEncoderSetScissorRect(
      renderer->WGPURenderEncoder, 0, 0, this->Resolution, this->Resolution);
    for (auto* occluder : this->TranslucentOccluders)
    {
      if (::IsAssembly(occluder))
      {
        ::ForEachCasterPart(renderer, occluder, /*translucent=*/true,
          [&](vtkProp* part) { part->RenderTranslucentPolygonalGeometry(renderer); });
      }
      else
      {
        occluder->RenderTranslucentPolygonalGeometry(renderer);
      }
    }
    renderer->RecordingTranslucentPass = false;
    renderer->DrawingShadowMap = vtkWebGPURenderer::ShadowMapPass::None;
    wgpuRenderPassEncoderEnd(renderer->WGPURenderEncoder);
    vtkWebGPU::ReleaseAndNull(renderer->WGPURenderEncoder, wgpuRenderPassEncoderRelease);
  }
}

//------------------------------------------------------------------------------
void vtkWebGPUShadowMaps::WriteParameters(vtkWebGPURenderer* renderer)
{
  auto* window = vtkWebGPURenderWindow::SafeDownCast(renderer->GetRenderWindow());
  if (window == nullptr || !this->Parameters)
  {
    return;
  }
  std::vector<ShadowBlock> blocks(vtkWebGPUShadowMaps::MaximumNumberOfLights);

  vtkNew<vtkMatrix4x4> viewToWorld;
  vtkMatrix4x4::Invert(renderer->GetActiveCamera()->GetModelViewTransformMatrix(), viewToWorld);
  // Clip coordinates -> texture coordinates, whose origin is the top left corner.
  vtkNew<vtkMatrix4x4> clipToTexture;
  clipToTexture->SetElement(0, 0, 0.5);
  clipToTexture->SetElement(0, 3, 0.5);
  clipToTexture->SetElement(1, 1, -0.5);
  clipToTexture->SetElement(1, 3, 0.5);
  vtkNew<vtkMatrix4x4> viewToShadow;

  for (std::size_t i = 0; i < std::min(this->Lights.size(), blocks.size()); ++i)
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
    block.Translucent = this->TranslucentMaps && !this->TranslucentOccluders.empty() ? 1u : 0u;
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
    WGPUShaderStage_Fragment, WGPUBufferBindingType_Uniform });
  entries.emplace_back(LayoutEntry{ vtkWebGPUShadowMaps::MapsBinding, WGPUShaderStage_Fragment,
    WGPUTextureSampleType_Depth, WGPUTextureViewDimension_2DArray });
  entries.emplace_back(LayoutEntry{ vtkWebGPUShadowMaps::SamplerBinding, WGPUShaderStage_Fragment,
    WGPUSamplerBindingType_Comparison });
  entries.emplace_back(LayoutEntry{ vtkWebGPUShadowMaps::TranslucentMapsBinding,
    WGPUShaderStage_Fragment, WGPUTextureSampleType_Depth, WGPUTextureViewDimension_2DArray });
  entries.emplace_back(LayoutEntry{ vtkWebGPUShadowMaps::TransmittanceBinding,
    WGPUShaderStage_Fragment, WGPUTextureSampleType_Float, WGPUTextureViewDimension_2DArray });
  entries.emplace_back(LayoutEntry{ vtkWebGPUShadowMaps::TransmittanceSamplerBinding,
    WGPUShaderStage_Fragment, WGPUSamplerBindingType_Filtering });
}

//------------------------------------------------------------------------------
void vtkWebGPUShadowMaps::AddBindGroupEntries(
  std::vector<WGPUBindGroupEntry>& entries, bool drawingMaps) const
{
  using Binding = vtkWebGPUBindGroupInternals::BindingInitializationHelper;
  const bool bindMaps = this->Active && this->MapsView && !drawingMaps;
  entries.emplace_back(Binding{ vtkWebGPUShadowMaps::ParametersBinding, this->Parameters, 0,
    vtkWebGPUShadowMaps::MaximumNumberOfLights * sizeof(ShadowBlock) }
                         .GetAsBinding());
  entries.emplace_back(Binding{ vtkWebGPUShadowMaps::MapsBinding,
    bindMaps ? this->MapsView.Get() : this->PlaceholderView.Get() }
                         .GetAsBinding());
  entries.emplace_back(
    Binding{ vtkWebGPUShadowMaps::SamplerBinding, this->Sampler.Get() }.GetAsBinding());
  // The placeholder of the maps is a depth texture too, which nothing samples: the parameters of
  // the shadows tell that no translucent prop casts shadows.
  const bool bindTranslucent = bindMaps && this->TranslucentMapsView;
  entries.emplace_back(Binding{ vtkWebGPUShadowMaps::TranslucentMapsBinding,
    bindTranslucent ? this->TranslucentMapsView.Get() : this->PlaceholderView.Get() }
                         .GetAsBinding());
  entries.emplace_back(Binding{ vtkWebGPUShadowMaps::TransmittanceBinding,
    bindTranslucent ? this->TransmittanceView.Get() : this->TransmittancePlaceholderView.Get() }
                         .GetAsBinding());
  entries.emplace_back(
    Binding{ vtkWebGPUShadowMaps::TransmittanceSamplerBinding, this->TransmittanceSampler.Get() }
      .GetAsBinding());
}

//------------------------------------------------------------------------------
void vtkWebGPUShadowMaps::ReleaseTranslucentMaps()
{
  this->TranslucentMaps = nullptr;
  this->TranslucentMapsView = nullptr;
  this->TranslucentLayerViews.clear();
  this->Transmittance = nullptr;
  this->TransmittanceView = nullptr;
  this->TransmittanceLayerViews.clear();
  this->TranslucentLayers = 0;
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
  this->Color = nullptr;
  this->ColorView = nullptr;
  this->Ids = nullptr;
  this->IdsView = nullptr;
  this->AttachmentsResolution = 0;
  this->ReleaseTranslucentMaps();
  this->TransmittancePlaceholder = nullptr;
  this->TransmittancePlaceholderView = nullptr;
  this->TransmittanceSampler = nullptr;
  this->TranslucentOccluders.clear();
  this->LightTransforms.clear();
  this->LightCameras.clear();
  this->Lights.clear();
  this->Occluders.clear();
  this->PartStates.clear();
  this->PostRenderComputeWrites = false;
  this->Resolution = 0;
  this->Layers = 0;
  this->Outdated = true;
}
VTK_ABI_NAMESPACE_END
