// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#ifndef vtkWebGPUActor_h
#define vtkWebGPUActor_h

#include "vtkActor.h"

#include "vtkProperty.h"              // for VTK_FLAT
#include "vtkRenderingWebGPUModule.h" // for export macro
#include "vtkWrappingHints.h"         // For VTK_MARSHALAUTO

#include <memory> // for unique_ptr
#include <string> // for std::string

VTK_ABI_NAMESPACE_BEGIN
class vtkMatrix3x3;
class vtkWebGPUConfiguration;
class vtkWebGPURenderPipelineCache;
class vtkWebGPUActorInternals;
class vtkOverrideAttribute;
class VTKRENDERINGWEBGPU_EXPORT VTK_MARSHALAUTO vtkWebGPUActor : public vtkActor
{
public:
  static vtkWebGPUActor* New();
  VTK_NEWINSTANCE
  static vtkOverrideAttribute* CreateOverrideAttributes();
  vtkTypeMacro(vtkWebGPUActor, vtkActor);
  void PrintSelf(ostream& os, vtkIndent indent) override;

  void ReleaseGraphicsResources(vtkWindow* window) override;

  void ShallowCopy(vtkProp* other) override;

  /**
   * Actual actor render method.
   */
  void Render(vtkRenderer* renderer, vtkMapper* mapper) override;

  ///@{
  /**
   * Does this prop have opaque/translucent polygonal geometry?
   * These methods are overridden to skip redundant checks
   * in different rendering stages.
   *
   * If the mapper has already been checked for opaque geometry and neither the mapper
   * nor its input has been modified since the last check, this method uses the last
   * result, instead of asking the mapper to check for opaque geometry again. The
   * HasTranslucentPolygonalGeometry() similarly checks and caches the result of
   * vtkMapper::HasTranslucentPolygonalGeometry()
   *
   * @sa vtkWebGPURenderer::GetRenderStage()
   */
  vtkTypeBool HasOpaqueGeometry() override;
  vtkTypeBool HasTranslucentPolygonalGeometry() override;
  ///@}

  void SetMapper(vtkMapper* mapper) override;

  ///@{
  /**
   * The parameters of the Slang types selected on the actor's shader property: the
   * name, type, and user attributes of each uniform field.
   *
   * The mapper fills these in when it prepares the actor's Slang shaders, so they are
   * empty until the actor has been rendered with Slang shading, and they follow a change
   * to the shader property only after the next render. A UI that builds its controls
   * from them should render once first.
   */
  int GetNumberOfSlangParameters();
  std::string GetSlangParameterName(int index);
  std::string GetSlangParameterType(int index);
  std::string GetSlangParameterAttributes(int index);
  ///@}

  /**
   * The Slang parameters as JSON: each uniform field with its type, shape, and user
   * attributes ([Range], [Label]), and each texture and sampler. Like the getters above,
   * it is empty until the actor has been rendered with Slang shading.
   */
  std::string GetSlangParameterSchema();

protected:
  vtkWebGPUActor();
  ~vtkWebGPUActor() override;

private:
  // for accessing SupportsRenderBundles
  friend class vtkWebGPURenderer;
  // for accessing vtkWebGPUActorInternals::PopulateBindGroupLayouts
  friend class vtkWebGPUPolyDataMapper;
  friend class vtkWebGPUGlyph3DMapperHelper;

  vtkWebGPUActor(const vtkWebGPUActor&) = delete;
  void operator=(const vtkWebGPUActor&) = delete;

  std::unique_ptr<vtkWebGPUActorInternals> Internals;

  /**
   * Returns true if the actor supports rendering with render bundles, false otherwise.
   *
   * This is mainly used for the point cloud mapper. This mapper doesn't use the rasterization
   * pipeline for the rendering and thus doesn't support render bundles.
   */
  bool SupportRenderBundles();
  void SetId(vtkTypeUInt32 id);

  bool UpdateKeyMatrices();

  /**
   * Set what the mapper subtracted from the point coordinates before converting them to float.
   * The model to world matrix adds it back, in double precision.
   */
  void SetCoordinateShift(const double shift[3]);

  const void* GetCachedActorInformation();
  static std::size_t GetCacheSizeBytes();

  bool CacheActorTransforms();
  bool CacheActorRenderOptions(bool selectingPoints);
  bool CacheActorShadeOptions();
  bool CacheActorId();

  bool NeedToRecreateBindGroups();
  void CreateBindGroups(vtkWebGPUConfiguration* wgpuConfiguration);

  void SlangParametersChanged(vtkRenderer* renderer, vtkWebGPUConfiguration* wgpuConfiguration);
  bool UpdateSlangTextures(vtkRenderer* renderer);
  void UploadSlangParameters(
    vtkWebGPUConfiguration* wgpuConfiguration, double desiredUpdateRate = 0.0);
};

#define vtkWebGPUActor_OVERRIDE_ATTRIBUTES vtkWebGPUActor::CreateOverrideAttributes()
VTK_ABI_NAMESPACE_END
#endif
