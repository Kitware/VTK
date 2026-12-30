// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "vtkWebGPUActor.h"
#include "Private/vtkWebGPUHandle.h"

#include "Private/vtkWebGPUActorInternals.h"
#include "Private/vtkWebGPUBindGroupInternals.h"
#include "Private/vtkWebGPUBindGroupLayoutInternals.h"
#include "Private/vtkWebGPUShadowMaps.h"
#include "Private/vtkWebGPUSlangInternals.h"

#include "vtkCompositePolyDataMapper.h"
#include "vtkImageData.h"
#include "vtkInformation.h"
#include "vtkMapper.h"
#include "vtkMatrix3x3.h"
#include "vtkObjectFactory.h"
#include "vtkOverrideAttribute.h"
#include "vtkProperty.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkShaderProperty.h"
#include "vtkTexture.h"
#include "vtkTransform.h"
#include "vtkUniforms.h"
#include "vtkWebGPUComputePointCloudMapper.h"
#include "vtkWebGPUPolyDataMapper.h"
#include "vtkWebGPURenderWindow.h"
#include "vtkWebGPURenderer.h"
#include "vtkWebGPUTexture.h"
#include "vtkWindow.h"

#include <algorithm>
#include <cstring>
#include <map>

namespace
{
// Whether the texture, or the GPU texture it loaded, changed after `time`. Reloading an image
// that was modified in place can replace the GPU texture without modifying the vtkTexture.
bool TextureChangedSince(vtkTexture* texture, vtkMTimeType time)
{
  if (!texture)
  {
    return false;
  }
  if (texture->GetMTime() > time)
  {
    return true;
  }
  auto* wgpuTexture = vtkWebGPUTexture::SafeDownCast(texture);
  if (!wgpuTexture)
  {
    return false;
  }
  auto deviceResource = wgpuTexture->GetDeviceResource();
  return deviceResource && deviceResource->GetMTime() > time;
}
}

VTK_ABI_NAMESPACE_BEGIN

//------------------------------------------------------------------------------
vtkStandardNewMacro(vtkWebGPUActor);

//------------------------------------------------------------------------------
vtkWebGPUActor::vtkWebGPUActor()
  : Internals(new vtkWebGPUActorInternals())
{
}

//------------------------------------------------------------------------------
vtkWebGPUActor::~vtkWebGPUActor() = default;

//------------------------------------------------------------------------------
vtkOverrideAttribute* vtkWebGPUActor::CreateOverrideAttributes()
{
  auto* renderingBackendAttribute =
    vtkOverrideAttribute::CreateAttributeChain("RenderingBackend", "WebGPU", nullptr);
  return renderingBackendAttribute;
}

//------------------------------------------------------------------------------
void vtkWebGPUActor::PrintSelf(ostream& os, vtkIndent indent)
{
  const auto& internals = (*this->Internals);
  os << indent << "ModelTransformsLastUpdated: " << internals.ModelTransformsLastUpdated << '\n';
  os << indent << "ShadingOptionsLastUpdated: " << internals.ShadingOptionsLastUpdated << '\n';
  os << indent << "RenderOptionsLastUpdated: " << internals.RenderOptionsLastUpdated << '\n';
  os << indent << "DeviceResourcesBuildTimestamp: " << internals.DeviceResourcesBuildTimestamp
     << '\n';
  this->Superclass::PrintSelf(os, indent);
}

//------------------------------------------------------------------------------
void vtkWebGPUActor::ReleaseGraphicsResources(vtkWindow* window)
{
  auto& internals = (*this->Internals);
  internals.ActorBindGroupLayout = nullptr;
  internals.ActorBindGroup = nullptr;
  internals.ActorBuffer = nullptr;
  internals.BoundActorTexture = nullptr;
  internals.Slang.Release();
  internals.MapperHasOpaqueGeometry = {};
  internals.MapperHasTranslucentPolygonalGeometry = {};
  this->Superclass::ReleaseGraphicsResources(window);
}

//------------------------------------------------------------------------------
void vtkWebGPUActor::ShallowCopy(vtkProp* other)
{
  auto& internals = (*this->Internals);
  this->Superclass::ShallowCopy(other);
  if (auto* wgpuActor = vtkWebGPUActor::SafeDownCast(other))
  {
    const auto& otherInternals = (*wgpuActor->Internals);

    internals.CachedActorInfo = otherInternals.CachedActorInfo;

    internals.MapperHasOpaqueGeometry = otherInternals.MapperHasOpaqueGeometry;
    internals.MapperHasTranslucentPolygonalGeometry =
      otherInternals.MapperHasTranslucentPolygonalGeometry;

    internals.ActorBindGroupLayout = otherInternals.ActorBindGroupLayout;
    internals.ActorBindGroup = otherInternals.ActorBindGroup;
    internals.ActorBuffer = otherInternals.ActorBuffer;
    internals.Slang = otherInternals.Slang;

    internals.MCWCMatrix->DeepCopy(otherInternals.MCWCMatrix);
    std::copy_n(otherInternals.CoordinateShift, 3, internals.CoordinateShift);
    internals.NormalMatrix->DeepCopy(otherInternals.NormalMatrix);
    internals.NormalTransform->DeepCopy(otherInternals.NormalTransform);
  }
}

//------------------------------------------------------------------------------
void vtkWebGPUActor::Render(vtkRenderer* renderer, vtkMapper* mapper)
{
  auto& internals = (*this->Internals);
  if (auto* wgpuRenderer = vtkWebGPURenderer::SafeDownCast(renderer))
  {
    auto* wgpuRenderWindow = vtkWebGPURenderWindow::SafeDownCast(wgpuRenderer->GetRenderWindow());
    auto* wgpuConfiguration = wgpuRenderWindow->GetWGPUConfiguration();
    switch (wgpuRenderer->GetRenderStage())
    {
      case vtkWebGPURenderer::AwaitingPreparation:
        break;
      case vtkWebGPURenderer::SyncDeviceResources:
      {
        if (auto* wgpuTexture = vtkWebGPUActorInternals::GetActorTexture(this))
        {
          wgpuTexture->Render(renderer);
        }
        if (this->GetProperty()->GetInterpolation() == VTK_PBR)
        {
          for (const auto& item : this->GetProperty()->GetAllTextures())
          {
            if (auto* wgpuTexture = vtkWebGPUTexture::SafeDownCast(item.second))
            {
              wgpuTexture->Render(renderer);
            }
          }
        }
        // The mapper's Slang setup first (its delegate may change what is bound).
        if (auto* wgpuMapper = vtkWebGPUPolyDataMapper::SafeDownCast(mapper))
        {
          wgpuMapper->PrepareSlang(renderer, this);
        }
        const bool slangTexturesChanged = this->UpdateSlangTextures(renderer);
        if (slangTexturesChanged)
        {
          internals.Slang.BindingsModified.Modified();
        }
        if (slangTexturesChanged || this->NeedToRecreateBindGroups())
        {
          this->CreateBindGroups(wgpuConfiguration);
        }
        // A recorded bundle still binds the bind group and buffer that CreateBindGroups replaced.
        // Comparing timestamps re-records in every renderer drawing this actor, not just this one.
        if (internals.DeviceResourcesBuildTimestamp > wgpuRenderer->RenderBundleBuildTime)
        {
          wgpuRenderer->InvalidateBundle();
        }
        if (internals.MapperSwappedTime > wgpuRenderer->RenderBundleBuildTime)
        {
          wgpuRenderer->InvalidateBundle();
        }
        mapper->Render(renderer, this);
        // The mapper may have replaced the plan the textures were checked against above.
        internals.Slang.ReportTextureProblems(this);
        this->UploadSlangParameters(wgpuConfiguration,
          renderer->GetRenderWindow() ? renderer->GetRenderWindow()->GetDesiredUpdateRate() : 0.0);
        bool updateBuffers =
          this->CacheActorRenderOptions(vtkWebGPUPolyDataMapper::IsSelectingPoints(wgpuRenderer));
        updateBuffers |= this->CacheActorShadeOptions();
        updateBuffers |= this->CacheActorTransforms();
        updateBuffers |= this->CacheActorId();
        if (updateBuffers)
        {
          wgpuConfiguration->WriteBuffer(internals.ActorBuffer.Get(), 0,
            this->GetCachedActorInformation(), this->GetCacheSizeBytes(), "ActorBufferUpdate");
        }
        break;
      }
      case vtkWebGPURenderer::RecordingCommands:
        if (wgpuRenderer->GetUseRenderBundles() && this->SupportRenderBundles())
        {
          if (wgpuRenderer->GetRebuildRenderBundle())
          {
            wgpuRenderBundleEncoderSetBindGroup(
              wgpuRenderer->GetRenderBundleEncoder(), 1, internals.ActorBindGroup, 0, nullptr);
            mapper->Render(renderer, this);
          }
          // else, no need to record draw commands.
        }
        else
        {
          wgpuRenderPassEncoderSetBindGroup(
            wgpuRenderer->GetRenderPassEncoder(), 1, internals.ActorBindGroup, 0, nullptr);
          mapper->Render(renderer, this);
        }
        break;
      case vtkWebGPURenderer::Finished:
      default:
        break;
    }
  }
  else
  {
    vtkErrorMacro("The renderer passed in vtkWebGPUActor::Render is not a WebGPU renderer.");
  }
}

//------------------------------------------------------------------------------
bool vtkWebGPUActor::SupportRenderBundles()
{
  vtkWebGPUComputePointCloudMapper* pointCloudMapper =
    vtkWebGPUComputePointCloudMapper::SafeDownCast(this->GetMapper());
  if (pointCloudMapper != nullptr)
  {
    // This actor is using the point cloud mapper which doesn't support render bundles.
    return false;
  }

  // Assuming that any other mapper supports render bundles
  return true;
}

//------------------------------------------------------------------------------
void vtkWebGPUActor::SetId(vtkTypeUInt32 id)
{
  this->Internals->Id = id;
}

//------------------------------------------------------------------------------
vtkTypeBool vtkWebGPUActor::HasOpaqueGeometry()
{
  if (this->ForceOpaque)
  {
    return true;
  }
  if (this->ForceTranslucent)
  {
    return false;
  }
  if (!this->Mapper)
  {
    return this->Superclass::HasOpaqueGeometry();
  }
  auto& internals = (*this->Internals);
  if (internals.MapperHasOpaqueGeometry.IsOutdated(this->Mapper))
  {
    internals.MapperHasOpaqueGeometry.SetValue(this->Mapper->HasOpaqueGeometry());
  }
  const bool mapperIsOpaque = internals.MapperHasOpaqueGeometry.GetValue();
  // nullify mapper so that the superclass only checks the actor's own state.
  vtkMapper* tmpMapper = this->Mapper;
  this->Mapper = nullptr;
  const bool actorIsOpaque = this->Superclass::HasOpaqueGeometry();
  // restore
  this->Mapper = tmpMapper;
  // Like vtkActor, a composite mapper's opaque blocks are drawn even when the actor
  // itself is translucent, since blocks may override the opacity.
  const bool isComposite = vtkCompositePolyDataMapper::SafeDownCast(this->Mapper) != nullptr;
  return (actorIsOpaque || isComposite) && mapperIsOpaque;
}

//------------------------------------------------------------------------------
vtkTypeBool vtkWebGPUActor::HasTranslucentPolygonalGeometry()
{
  if (this->ForceOpaque)
  {
    return false;
  }
  if (this->ForceTranslucent)
  {
    return true;
  }
  if (!this->Mapper)
  {
    return this->Superclass::HasTranslucentPolygonalGeometry();
  }
  auto& internals = (*this->Internals);
  if (internals.MapperHasTranslucentPolygonalGeometry.IsOutdated(this->Mapper))
  {
    internals.MapperHasTranslucentPolygonalGeometry.SetValue(
      this->Mapper->HasTranslucentPolygonalGeometry());
  }
  const bool mapperIsTranslucent = internals.MapperHasTranslucentPolygonalGeometry.GetValue();
  // nullify mapper so that the superclass only checks the actor's own state.
  vtkMapper* tmpMapper = this->Mapper;
  this->Mapper = nullptr;
  const bool actorIsTranslucent = this->Superclass::HasTranslucentPolygonalGeometry();
  // restore
  this->Mapper = tmpMapper;
  // Either one being translucent makes the actor translucent.
  return actorIsTranslucent || mapperIsTranslucent;
}

//------------------------------------------------------------------------------
void vtkWebGPUActor::SetMapper(vtkMapper* mapper)
{
  if (this->Mapper != mapper)
  {
    auto& internals = (*this->Internals);
    internals.MapperHasOpaqueGeometry = {};
    internals.MapperHasTranslucentPolygonalGeometry = {};
    internals.MapperSwappedTime.Modified();
    // The new mapper may not shift its points, nor call SetCoordinateShift().
    const double noShift[3] = { 0.0, 0.0, 0.0 };
    this->SetCoordinateShift(noShift);
  }
  this->Superclass::SetMapper(mapper);
}

//------------------------------------------------------------------------------
bool vtkWebGPUActor::UpdateKeyMatrices()
{
  auto& internals = (*this->Internals);
  vtkMTimeType rwTime = 0;
  if (this->CoordinateSystem != WORLD && this->CoordinateSystemRenderer)
  {
    rwTime = this->CoordinateSystemRenderer->GetVTKWindow()->GetMTime();
  }

  // has the actor changed or is in device coords?
  if (this->GetMTime() > internals.ModelTransformsLastUpdated ||
    rwTime > internals.ModelTransformsLastUpdated || this->CoordinateSystem == DEVICE)
  {
    this->GetModelToWorldMatrix(internals.MCWCMatrix);
    // The mapper subtracted CoordinateShift from the points: add it back before the matrix is
    // converted to float, so that a large shift and a large translation cancel exactly.
    const double* shift = internals.CoordinateShift;
    double* elements = internals.MCWCMatrix->GetData();
    for (int i = 0; i < 4; ++i)
    {
      double* row = elements + 4 * i;
      row[3] += row[0] * shift[0] + row[1] * shift[1] + row[2] * shift[2];
    }

    internals.MCWCMatrix->Transpose();

    if (this->GetIsIdentity())
    {
      internals.NormalMatrix->Identity();
    }
    else
    {
      internals.NormalTransform->SetMatrix(this->Matrix);
      vtkMatrix4x4* mat4 = internals.NormalTransform->GetMatrix();
      for (int i = 0; i < 3; ++i)
      {
        for (int j = 0; j < 3; ++j)
        {
          internals.NormalMatrix->SetElement(i, j, mat4->GetElement(i, j));
        }
      }
    }
    internals.NormalMatrix->Invert();
    internals.ModelTransformsLastUpdated.Modified();
    return true;
  }
  return false;
}

//------------------------------------------------------------------------------
void vtkWebGPUActor::SetCoordinateShift(const double shift[3])
{
  auto& internals = (*this->Internals);
  if (std::equal(shift, shift + 3, internals.CoordinateShift))
  {
    return;
  }
  std::copy_n(shift, 3, internals.CoordinateShift);
  // Recompute the model to world matrix.
  internals.ModelTransformsLastUpdated = vtkTimeStamp();
}

//------------------------------------------------------------------------------
const void* vtkWebGPUActor::GetCachedActorInformation()
{
  return &(this->Internals->CachedActorInfo);
}

//------------------------------------------------------------------------------
std::size_t vtkWebGPUActor::GetCacheSizeBytes()
{
  return sizeof(vtkWebGPUActorInternals::ActorBlock);
}

//------------------------------------------------------------------------------
bool vtkWebGPUActor::CacheActorTransforms()
{
  auto& internals = (*this->Internals);
  auto& transform = internals.CachedActorInfo.Transform;
  bool updated = false;
  if (this->UpdateKeyMatrices())
  {
    // stage world
    std::transform(internals.MCWCMatrix->GetData(), internals.MCWCMatrix->GetData() + 16,
      &(transform.World[0][0]), [](double& v) -> float { return static_cast<float>(v); });
    // stage normal
    for (int i = 0; i < 3; ++i)
    {
      for (int j = 0; j < 3; ++j)
      {
        transform.Normal[i][j] = internals.NormalMatrix->GetElement(i, j);
      }
    }
    updated = true;
  }

  // vtkActor adds and removes the key around each render, so there is no modification time to
  // compare against: stage it every time and report whether it changed.
  vtkTypeFloat32 textureCoordinate[4][4] = { { 1.0f, 0.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f, 0.0f },
    { 0.0f, 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f, 0.0f, 1.0f } };
  vtkInformation* info = this->GetPropertyKeys();
  if (info && info->Has(vtkProp::GENERAL_TEXTURE_TRANSFORM()) &&
    info->Length(vtkProp::GENERAL_TEXTURE_TRANSFORM()) == 16)
  {
    double* matrix = info->Get(vtkProp::GENERAL_TEXTURE_TRANSFORM());
    // transposed, because WGSL reads the buffer column by column
    for (int i = 0; i < 4; ++i)
    {
      for (int j = 0; j < 4; ++j)
      {
        textureCoordinate[j][i] = static_cast<float>(matrix[i * 4 + j]);
      }
    }
  }
  if (std::memcmp(transform.TextureCoordinate, textureCoordinate, sizeof(textureCoordinate)) != 0)
  {
    std::memcpy(transform.TextureCoordinate, textureCoordinate, sizeof(textureCoordinate));
    updated = true;
  }
  return updated;
}

//------------------------------------------------------------------------------
bool vtkWebGPUActor::CacheActorRenderOptions(bool selectingPoints)
{
  auto& internals = (*this->Internals);
  auto* displayProperty = this->GetProperty();
  auto& ro = internals.CachedActorInfo.RenderOpts;
  const float pointSize = vtkWebGPUActorInternals::GetPointSize(displayProperty, selectingPoints);

  // Global coincident-topology settings have no actor/property MTime. Compare the
  // effective GPU values too, so toggling the mode or changing its parameters
  // updates existing actors without requiring the application to modify them.
  vtkTypeFloat32 polygonFactor = 0, polygonOffset = 0;
  vtkTypeFloat32 lineFactor = 0, lineOffset = 0, pointOffset = 0;
  const int resolveMode = vtkMapper::GetResolveCoincidentTopology();
  if (auto* vtkmap = vtkMapper::SafeDownCast(this->GetMapper()))
  {
    if (resolveMode == VTK_RESOLVE_POLYGON_OFFSET)
    {
      double pgFactor = 0.0, pgUnits = 0.0;
      double lnFactor = 0.0, lnUnits = 0.0;
      double ptUnits = 0.0;
      vtkmap->GetCoincidentTopologyPolygonOffsetParameters(pgFactor, pgUnits);
      vtkmap->GetCoincidentTopologyLineOffsetParameters(lnFactor, lnUnits);
      vtkmap->GetCoincidentTopologyPointOffsetParameter(ptUnits);
      polygonFactor = static_cast<vtkTypeFloat32>(pgFactor);
      polygonOffset = static_cast<vtkTypeFloat32>(pgUnits);
      lineFactor = static_cast<vtkTypeFloat32>(lnFactor);
      lineOffset = static_cast<vtkTypeFloat32>(lnUnits);
      pointOffset = static_cast<vtkTypeFloat32>(ptUnits);
    }
    else if (resolveMode == VTK_RESOLVE_SHIFT_ZBUFFER)
    {
      // Shift-zbuffer mode applies only to the surface pipeline.
      polygonOffset =
        static_cast<vtkTypeFloat32>(vtkMapper::GetResolveCoincidentTopologyZShift() * 4.0);
    }
  }
  // The property keys of a prop have no time stamp of their own.
  const vtkTypeUInt32 receivesShadows = vtkWebGPUShadowMaps::IsReceiver(this) ? 8u : 0u;
  if (displayProperty->GetMTime() > internals.RenderOptionsLastUpdated ||
    this->GetMTime() > internals.RenderOptionsLastUpdated || (ro.Flags2 & 8u) != receivesShadows ||
    ro.CoinPolygonFactor != polygonFactor || ro.CoinPolygonOffset != polygonOffset ||
    ro.CoinLineFactor != lineFactor || ro.CoinLineOffset != lineOffset ||
    ro.CoinPointOffset != pointOffset || ro.PointSize != pointSize)
  {
    ro.PointSize = pointSize;
    ro.LineWidth = displayProperty->GetLineWidth();
    ro.EdgeWidth = displayProperty->GetEdgeWidth();
    ro.EdgeOpacity = displayProperty->GetEdgeOpacity();
    // input property is shifted by `k` positions and then the shifted value is added to flags
    // to update the bit at `k` position.
    ro.Flags = displayProperty->GetRepresentation() | (displayProperty->GetEdgeVisibility() << 2) |
      (displayProperty->GetVertexVisibility() << 3) |
      (displayProperty->GetUseLineWidthForEdgeThickness() << 4) |
      (displayProperty->GetRenderPointsAsSpheres() << 5) |
      (displayProperty->GetRenderLinesAsTubes() << 6) |
      (static_cast<int>(displayProperty->GetPoint2DShape()) << 7);
    ro.Flags2 = (displayProperty->GetLighting() ? 1u : 0u) |
      (this->GetBackfaceProperty() ? 2u : 0u) |
      (displayProperty->GetShowTexturesOnBackface() ? 4u : 0u) | receivesShadows;
    ro.CoinPolygonFactor = polygonFactor;
    ro.CoinPolygonOffset = polygonOffset;
    ro.CoinLineFactor = lineFactor;
    ro.CoinLineOffset = lineOffset;
    ro.CoinPointOffset = pointOffset;
    internals.RenderOptionsLastUpdated.Modified();
    return true;
  }
  return false;
}

//------------------------------------------------------------------------------
bool vtkWebGPUActor::CacheActorShadeOptions()
{
  auto& internals = (*this->Internals);
  auto* frontFaceProperty = this->GetProperty();
  if (frontFaceProperty->GetMTime() > internals.ShadingOptionsLastUpdated ||
    this->GetMTime() > internals.ShadingOptionsLastUpdated)
  {
    vtkWebGPUActorInternals::CacheMaterial(frontFaceProperty, internals.CachedActorInfo.ColorOpts);
    if (auto* backfaceProperty = this->GetBackfaceProperty())
    {
      vtkWebGPUActorInternals::CacheMaterial(
        backfaceProperty, internals.CachedActorInfo.BackfaceColorOpts);
    }
    else
    {
      vtkWebGPUActorInternals::CacheMaterial(
        frontFaceProperty, internals.CachedActorInfo.BackfaceColorOpts);
    }
    internals.ShadingOptionsLastUpdated.Modified();
    return true;
  }
  return false;
}

//------------------------------------------------------------------------------
bool vtkWebGPUActor::CacheActorId()
{
  auto& internals = (*this->Internals);
  if (internals.CachedActorInfo.ColorOpts.Id != internals.Id)
  {
    internals.CachedActorInfo.ColorOpts.Id = internals.Id;
    return true;
  }
  return false;
}

//------------------------------------------------------------------------------
bool vtkWebGPUActor::NeedToRecreateBindGroups()
{
  auto& internals = (*this->Internals);
  if (!(internals.ActorBindGroup && internals.ActorBindGroupLayout && internals.ActorBuffer))
  {
    return true;
  }
  auto* texture = vtkWebGPUActorInternals::GetActorTexture(this);
  if (texture != internals.BoundActorTexture)
  {
    return true;
  }
  if (::TextureChangedSince(texture, internals.DeviceResourcesBuildTimestamp))
  {
    return true;
  }
  const auto pbrTextures = vtkWebGPUActorInternals::GetPBRTextures(this);
  if (pbrTextures != internals.BoundPBRTextures)
  {
    return true;
  }
  for (auto* pbrTexture : pbrTextures)
  {
    if (::TextureChangedSince(pbrTexture, internals.DeviceResourcesBuildTimestamp))
    {
      return true;
    }
  }
  return false;
}

//------------------------------------------------------------------------------
void vtkWebGPUActor::CreateBindGroups(vtkWebGPUConfiguration* wgpuConfiguration)
{
  auto& internals = (*this->Internals);
  internals.BoundActorTexture = vtkWebGPUActorInternals::GetActorTexture(this);
  auto* property = this->GetProperty();
  const auto colorTextures = vtkWebGPUActorInternals::GetColorTextures(property).size();
  if (!internals.BoundActorTexture && property->GetInterpolation() != VTK_PBR && colorTextures > 1)
  {
    vtkWarningMacro(<< "WebGPU renders only one property texture, so the " << colorTextures
                    << " textures of " << property->GetObjectDescription() << " are ignored.");
  }
  const auto& device = wgpuConfiguration->GetDevice();

  const auto actorDescription = this->GetObjectDescription();
  const auto bufferLabel = "ActorBlock-" + actorDescription;
  const auto bufferSize = vtkWebGPUConfiguration::Align(vtkWebGPUActor::GetCacheSizeBytes(), 32);
  internals.ActorBuffer = vtkWebGPU::Buffer::Acquire(wgpuConfiguration->CreateBuffer(bufferSize,
    static_cast<WGPUBufferUsage>(WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst), false,
    bufferLabel.c_str()));

  std::uint32_t bindingIdBGL = 0;
  std::vector<WGPUBindGroupLayoutEntry> bglEntries;
  // ActorBlock
  bglEntries.emplace_back(
    vtkWebGPUBindGroupLayoutInternals::LayoutEntryInitializationHelper{ bindingIdBGL++,
      WGPUShaderStage_Vertex | WGPUShaderStage_Fragment, WGPUBufferBindingType_ReadOnlyStorage });
  // Actor texture
  if (auto* wgpuTexture = vtkWebGPUActorInternals::GetActorTexture(this))
  {
    if (auto devRc = wgpuTexture->GetDeviceResource())
    {
      {
        WGPUBindGroupLayoutEntry samplerEntry = devRc->MakeSamplerBindGroupLayoutEntry(
          bindingIdBGL++, static_cast<WGPUShaderStage>(WGPUShaderStage_Fragment));
        bglEntries.push_back(samplerEntry);
      }
      {
        WGPUBindGroupLayoutEntry textureEntry = devRc->MakeTextureViewBindGroupLayoutEntry(
          bindingIdBGL++, static_cast<WGPUShaderStage>(WGPUShaderStage_Fragment));
        bglEntries.push_back(textureEntry);
      }
    }
  }

  internals.BoundPBRTextures = vtkWebGPUActorInternals::GetPBRTextures(this);
  for (auto* texture : internals.BoundPBRTextures)
  {
    if (texture)
    {
      auto devRc = texture->GetDeviceResource();
      bglEntries.push_back(devRc->MakeSamplerBindGroupLayoutEntry(
        bindingIdBGL++, static_cast<WGPUShaderStage>(WGPUShaderStage_Fragment)));
      bglEntries.push_back(devRc->MakeTextureViewBindGroupLayoutEntry(
        bindingIdBGL++, static_cast<WGPUShaderStage>(WGPUShaderStage_Fragment)));
    }
  }
  internals.Slang.CreateBuffers(wgpuConfiguration, actorDescription);
  internals.Slang.AppendLayoutEntries(
    bglEntries, static_cast<WGPUShaderStage>(WGPUShaderStage_Vertex | WGPUShaderStage_Fragment));

  internals.ActorBindGroupLayout = vtkWebGPU::BindGroupLayout::Acquire(
    vtkWebGPUBindGroupLayoutInternals::MakeBindGroupLayout(device, bglEntries, actorDescription));
  std::uint32_t bindingIdBG = 0;
  std::vector<WGPUBindGroupEntry> bgEntries;
  // ActorBlock
  auto actorBindingInit = vtkWebGPUBindGroupInternals::BindingInitializationHelper{ bindingIdBG++,
    internals.ActorBuffer, 0, bufferSize };
  bgEntries.emplace_back(actorBindingInit.GetAsBinding());
  // Actor texture
  if (auto* wgpuTexture = vtkWebGPUActorInternals::GetActorTexture(this))
  {
    if (auto devRc = wgpuTexture->GetDeviceResource())
    {
      {
        WGPUBindGroupEntry samplerEntry = devRc->MakeSamplerBindGroupEntry(bindingIdBG++);
        bgEntries.push_back(samplerEntry);
      }
      {
        WGPUBindGroupEntry textureEntry = devRc->MakeTextureViewBindGroupEntry(bindingIdBG++);
        bgEntries.push_back(textureEntry);
      }
    }
  }

  for (auto* texture : internals.BoundPBRTextures)
  {
    if (texture)
    {
      auto devRc = texture->GetDeviceResource();
      bgEntries.push_back(devRc->MakeSamplerBindGroupEntry(bindingIdBG++));
      bgEntries.push_back(devRc->MakeTextureViewBindGroupEntry(bindingIdBG++));
    }
  }
  internals.Slang.AppendBindGroupEntries(bgEntries);

  internals.ActorBindGroup =
    vtkWebGPU::BindGroup::Acquire(vtkWebGPUBindGroupInternals::MakeBindGroup(
      device, internals.ActorBindGroupLayout, bgEntries, actorDescription));
  internals.DeviceResourcesBuildTimestamp.Modified();
  // Reset timestamps because the previous buffer is now gone and contents of the buffer will need
  // to be re-uploaded.
  internals.ModelTransformsLastUpdated = vtkTimeStamp();
  internals.ShadingOptionsLastUpdated = vtkTimeStamp();
  internals.RenderOptionsLastUpdated = vtkTimeStamp();
}

//------------------------------------------------------------------------------
void vtkWebGPUActor::SlangParametersChanged(
  vtkRenderer* renderer, vtkWebGPUConfiguration* wgpuConfiguration)
{
  auto& internals = (*this->Internals);
  this->UpdateSlangTextures(renderer);
  this->CreateBindGroups(wgpuConfiguration);
  internals.Slang.BindingsModified.Modified();
}

//------------------------------------------------------------------------------
bool vtkWebGPUActor::UpdateSlangTextures(vtkRenderer* renderer)
{
  // Render reports the problems once the mapper has settled the plan for the frame.
  return this->Internals->Slang.UpdateTextures(
    renderer, vtkWebGPUSlangInternals::GetSlangProperty(this), this->GetProperty(), nullptr);
}

namespace
{
struct SlangParameter
{
  std::string Name;
  std::string Type;
  std::string Attributes;
};

//------------------------------------------------------------------------------
std::vector<SlangParameter> ListSlangParameters(
  const vtkWebGPUSlangInternals::Parameters& parameters)
{
  std::vector<SlangParameter> list;
  for (const auto& block : parameters.Blocks)
  {
    for (const auto& field : block.Fields)
    {
      std::string attributes;
      for (const auto& attribute : field.Attributes)
      {
        attributes += (attributes.empty() ? "" : " ") + attribute.first + "(";
        for (std::size_t i = 0; i < attribute.second.size(); ++i)
        {
          attributes += (i ? ", " : "") + attribute.second[i];
        }
        attributes += ")";
      }
      list.push_back({ field.Name, field.Type, attributes });
    }
  }
  for (const auto& resource : parameters.Resources)
  {
    list.push_back({ resource.Field,
      vtkWebGPUSlangInternals::IsSampler(resource) ? std::string("SamplerState")
        : vtkWebGPUSlangInternals::IsBuffer(resource)
        ? std::string("StructuredBuffer")
        : "Texture" + std::to_string(vtkWebGPUSlangInternals::GetDimensions(resource)) + "D",
      std::string() });
  }
  return list;
}
}

//------------------------------------------------------------------------------
int vtkWebGPUActor::GetNumberOfSlangParameters()
{
  return static_cast<int>(ListSlangParameters(this->Internals->Slang.Plan).size());
}

//------------------------------------------------------------------------------
std::string vtkWebGPUActor::GetSlangParameterName(int index)
{
  const auto list = ListSlangParameters(this->Internals->Slang.Plan);
  return index >= 0 && index < static_cast<int>(list.size()) ? list[index].Name : std::string();
}

//------------------------------------------------------------------------------
std::string vtkWebGPUActor::GetSlangParameterType(int index)
{
  const auto list = ListSlangParameters(this->Internals->Slang.Plan);
  return index >= 0 && index < static_cast<int>(list.size()) ? list[index].Type : std::string();
}

//------------------------------------------------------------------------------
std::string vtkWebGPUActor::GetSlangParameterAttributes(int index)
{
  const auto list = ListSlangParameters(this->Internals->Slang.Plan);
  return index >= 0 && index < static_cast<int>(list.size()) ? list[index].Attributes
                                                             : std::string();
}

//------------------------------------------------------------------------------
std::string vtkWebGPUActor::GetSlangParameterSchema()
{
  return vtkSlangShaderManager::GetParameterSchema(this->Internals->Slang.Plan);
}

//------------------------------------------------------------------------------
void vtkWebGPUActor::UploadSlangParameters(
  vtkWebGPUConfiguration* wgpuConfiguration, double desiredUpdateRate)
{
  this->Internals->Slang.Upload(
    wgpuConfiguration, vtkWebGPUSlangInternals::GetSlangProperty(this), this, desiredUpdateRate);
}
VTK_ABI_NAMESPACE_END
