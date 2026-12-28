// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * @class   vtkWebGPUShaderProperty
 * @brief   represent GPU shader properties
 *
 * vtkWebGPUPolyDataMapper's shaders are Slang
 * (Rendering/WebGPU/slang/vtkPolyDataSurfaceSlang.slang) and are customized
 * with Slang types implementing SlangKit interfaces, selected by name.
 *
 * Every WebGPU mapper reads these settings from its prop's shader property.
 * The composite (batched) polydata mapper, vtkWebGPUGlyph3DMapper and
 * vtkWebGPUImageSliceMapper shade through the same surface program and take
 * every interface below. The batched label mapper (vtkLabelsSlang.slang),
 * vtkWebGPUPolyDataMapper2D and vtkWebGPUImageMapper
 * (vtkPolyData2DSlang.slang), and vtkWebGPUComputePointCloudMapper
 * (vtkPointCloudSlang.slang) have no lighting: they take every interface
 * but ILightingModel. A specialization of an interface that a mapper's
 * program does not take warns and is ignored.
 *
 * String shader replacements (AddVertexShaderReplacement and friends) and
 * shader code (SetVertexShaderCode and friends) are not supported: they warn
 * and are ignored. Their typed equivalent is IShaderHooks (module
 * slangkit_hooks): one method per insertion point, each a no-op unless
 * overridden.
 *
 * | Method     | Runs                                   | OpenGL tags it replaces            |
 * |------------|----------------------------------------|------------------------------------|
 * | vertex()   | vertex stage, before projection        | CustomBegin, Normal, TCoord, Color |
 * | position() | vertex stage, after projection         | PositionVC, CustomEnd              |
 * | clip()     | fragment stage, first; false discards  | Clip                               |
 * | color()    | after VTK's colors (scalars, textures) | Color, TCoord, TMap                |
 * | normal()   | after VTK's normal and tube edges      | Normal, Edges                      |
 * | shadow()   | once per light, before it is applied   | Light                              |
 * | lit()      | after lighting and surface edges       | Light, PBR                         |
 * | output()   | last: color, depth, picking ids        | Depth, Coincident, Picking, PrimID |
 *
 * shadow() takes a ShadowContext: the position and the normal of the fragment
 * and the direction to the light, in view coordinates, the index of the light,
 * and visibility, the fraction of the light that reaches the fragment. When the
 * renderer draws shadows (vtkRenderer::SetUseShadows()) and the light has a
 * shadow map that covers the fragment, mapped is true, shadowCoord holds the
 * texture coordinates and the depth of the fragment in the map, and visibility
 * is what the map and vtkLight::ShadowAttenuation leave of the light. The hook
 * may change visibility, which then scales the light. The light that
 * translucent props let through is not part of visibility: it tints the light
 * before the hook runs, so a hook that sets visibility to 1 still gets the
 * shadows of translucent props. It needs a SlangKit
 * library that has the hook; with an older one, a prop that receives shadows
 * is drawn by the WGSL shaders, with a warning.
 *
 * The ids in the contexts are the ones the mapper's WGSL shaders use. With
 * vtkWebGPUGlyph3DMapper, FragmentContext::cellId is the id the glyph is
 * selected by (its input point, or its value in the selection id array), not
 * a cell of the glyph's source. With the composite polydata mapper, cellId
 * also counts the cells of the blocks drawn before it in the same batch.
 *
 * \code{.cpp}
 * prop->SetSlangModule(R"(
 *   module my_hooks;
 *   import slangkit_hooks;
 *   public struct Stripes : IShaderHooks {
 *     float3 tint;
 *     public override void color(inout FragmentContext f) {
 *       if (frac(f.positionVC.y * 4.f) > 0.5f)
 *         f.diffuseColor = tint;
 *     }
 *   };)");
 * prop->SetSlangSpecialization("IShaderHooks", "Stripes");
 * prop->GetFragmentCustomUniforms()->SetUniform3f("hooks.tint", rgb);
 * \endcode
 *
 * The module can also be read from a .slang file (LoadSlangModule),
 * where Slang's language server (slangd) gives completion and diagnostics:
 * point its search paths at SlangKit's shaders directory.
 *
 * Higher-level interfaces (module slangkit_shading) replace whole parts of
 * the shading and are shared with anari-webgpu: IMaterial (`material.`),
 * ILightingModel (`lighting.`), INormalModifier (`normal.`), ISurfaceOutput
 * (`output.`; discard, final color, depth) and IVertexModifier (`vertex.`):
 *
 * \code{.cpp}
 * prop->SetSlangModule(R"(
 *   module my_materials;
 *   import slangkit_shading;
 *   public struct Tinted : IMaterial {
 *     float4 tint;
 *     public MaterialSample evaluate(SurfaceSample s) {
 *       MaterialSample m = HostDrivenMaterial().evaluate(s); // vtkProperty values
 *       m.baseColor *= tint.rgb;
 *       return m;
 *     }
 *   };)");
 * prop->SetSlangSpecialization("IMaterial", "Tinted");
 * prop->GetFragmentCustomUniforms()->SetUniform4f("material.tint", rgba);
 * \endcode
 *
 * Fields of the selected types are parameters, set as custom uniforms
 * (fragment, or vertex) named by path: "hooks.<field>", "material.<field>",
 * and so on. Fields without a value are zero. Matrices are read as columns,
 * as with OpenGL. Texture1D/2D/3D fields are the vtkProperty textures of the
 * same path, set with SetSlangTexture, and a SamplerState field takes the
 * settings of the texture declared before it. Actors also find textures set
 * with vtkProperty::SetTexture, as with OpenGL. A property texture named by
 * such a path is bound to its field only and does not color the actor:
 *
 * \code{.cpp}
 *   public struct Ramp : IMaterial {
 *     Texture2D ramp;
 *     SamplerState rampSampler;
 *     ...
 *   };
 * prop->SetSlangTexture("material.ramp", texture);
 * \endcode
 *
 * A module or type that fails to compile reports an error, and the mapper
 * renders its program's default types instead. If a texture is missing or of
 * another dimension, the prop warns and the mapper uses its WGSL shaders. The point cloud mapper
 * takes plain data parameters only. Selecting any type, or a module, turns the Slang shaders on for
 * all of the mapper's pipelines (points, lines, triangles). UseSlang turns them on with the default
 * types, and SetGlobalUseSlang (or VTK_WEBGPU_SLANG=1) turns them on for every prop.
 *
 * vtkWebGPUVolumeRayCastMapper reads the shader property of its volume. Its ray caster
 * (Rendering/VolumeWebGPU/slang/vtkVolumeRayCastSlang.slang) takes one interface,
 * IVolumeShaderHooks (module slangkit_volume, fields under `hooks.`), whose methods run on the
 * samples of a ray: clip() before a sample is read, opacity() after the opacity transfer function,
 * color() after the color transfer function, lit() after lighting, and output() once on the color
 * of a ray that the volumes cover. opacity(), color() and lit() run when compositing, on
 * isosurfaces and on slices; the other blend modes call clip() and output() only. With volumetric
 * scattering, scatter() runs for each light a sample is lit by, on the value of the phase function
 * and on how much of the light gets to the sample. Each is a no-op unless overridden:
 *
 * \code{.cpp}
 * auto* prop = vtkWebGPUShaderProperty::SafeDownCast(volume->GetShaderProperty());
 * prop->SetSlangModule(R"(
 *   module my_volume_hooks;
 *   import slangkit_volume;
 *   public struct CutAway : IVolumeShaderHooks {
 *     float cut;
 *     public override bool clip(VolumeSample s) { return s.position.x < cut; }
 *   };)");
 * prop->SetSlangSpecialization("IVolumeShaderHooks", "CutAway");
 * prop->GetFragmentCustomUniforms()->SetUniformf("hooks.cut", 0.f);
 * \endcode
 *
 * One program draws every volume of a render pass, so the types of the first volume that selects
 * one for IVolumeShaderHooks, with that volume's values, are used for all of them, with a warning
 * when two volumes select different types. A hook tells the volumes apart by VolumeSample::volume.
 */

#ifndef vtkWebGPUShaderProperty_h
#define vtkWebGPUShaderProperty_h

#include "vtkNew.h"                   // For vtkNew
#include "vtkRenderingWebGPUModule.h" // For export macro
#include "vtkShaderProperty.h"
#include "vtkSmartPointer.h"  // For vtkSmartPointer
#include "vtkWrappingHints.h" // For VTK_MARSHALAUTO

#include <memory>  // For std::shared_ptr
#include <string>  // For std::string
#include <utility> // For std::pair
#include <vector>  // For std::vector

VTK_ABI_NAMESPACE_BEGIN
class vtkDataArray;
class vtkOverrideAttribute;
class vtkTexture;
class vtkWebGPUSlangDeviceBuffers;

class VTKRENDERINGWEBGPU_EXPORT VTK_MARSHALAUTO vtkWebGPUShaderProperty : public vtkShaderProperty
{
public:
  static vtkWebGPUShaderProperty* New();
  VTK_NEWINSTANCE
  static vtkOverrideAttribute* CreateOverrideAttributes();
  vtkTypeMacro(vtkWebGPUShaderProperty, vtkShaderProperty);

  ///@{
  /**
   * Not supported: the Slang shaders are customized with typed hooks
   * (IShaderHooks, see the class documentation) instead. These warn and do
   * nothing.
   */
  void AddVertexShaderReplacement(const std::string&, bool, const std::string&, bool) override;
  void AddFragmentShaderReplacement(const std::string&, bool, const std::string&, bool) override;
  void AddGeometryShaderReplacement(const std::string&, bool, const std::string&, bool) override;
  void AddTessControlShaderReplacement(const std::string&, bool, const std::string&, bool) override;
  void AddTessEvaluationShaderReplacement(
    const std::string&, bool, const std::string&, bool) override;
  int GetNumberOfShaderReplacements() override { return 0; };
  std::string GetNthShaderReplacementTypeAsString(vtkIdType) override { return ""; };
  void GetNthShaderReplacement(vtkIdType, std::string&, bool&, std::string&, bool&) override {};
  void ClearVertexShaderReplacement(const std::string&, bool) override {};
  void ClearFragmentShaderReplacement(const std::string&, bool) override {};
  void ClearGeometryShaderReplacement(const std::string&, bool) override {};
  void ClearTessControlShaderReplacement(const std::string&, bool) override {};
  void ClearTessEvaluationShaderReplacement(const std::string&, bool) override {};
  void ClearAllVertexShaderReplacements() override {};
  void ClearAllFragmentShaderReplacements() override {};
  void ClearAllGeometryShaderReplacements() override {};
  void ClearAllTessControlShaderReplacements() override {};
  void ClearAllTessEvalShaderReplacements() override {};
  void ClearAllShaderReplacements() override {};
  ///@}

  /**
   * Render this prop with the Slang programs and their default types. Actors with PBR
   * interpolation keep their WGSL shaders.
   */
  vtkSetMacro(UseSlang, bool);
  vtkGetMacro(UseSlang, bool);
  vtkBooleanMacro(UseSlang, bool);

  ///@{
  /**
   * Render every WebGPU prop with the Slang shaders, as if each shader
   * property had UseSlang on. The renderer and render window's own passes
   * follow it too: the background, the deep framebuffer resolve, presenting,
   * depth readback, cell to primitive conversion, the compute cullers and the 2D context
   * device.
   * Props and passes rebuild their pipelines when this changes. The initial
   * value is on when the environment variable VTK_WEBGPU_SLANG is 1, and off
   * otherwise.
   */
  static void SetGlobalUseSlang(bool use);
  static bool GetGlobalUseSlang();
  static void GlobalUseSlangOn() { vtkWebGPUShaderProperty::SetGlobalUseSlang(true); }
  static void GlobalUseSlangOff() { vtkWebGPUShaderProperty::SetGlobalUseSlang(false); }
  ///@}

  vtkSetStdStringFromCharMacro(SlangModule);
  vtkGetCharFromStdStringMacro(SlangModule);

  bool LoadSlangModule(const char* fileName);

  ///@{
  /**
   * Directories where Slang looks for the modules that the module imports.
   * Compiled shaders are cached in memory, and on disk in the directory named
   * by the environment variable VTK_SLANG_CACHE_DIR when it is set; shader
   * properties with search paths are not cached, because the cache cannot
   * tell when an imported file changes.
   */
  void AddSlangSearchPath(const char* directory);
  void RemoveAllSlangSearchPaths();
  int GetNumberOfSlangSearchPaths();
  const char* GetNthSlangSearchPath(int n);
  ///@}

  VTK_MARSHALEXCLUDE(VTK_MARSHAL_EXCLUDE_REASON_NOT_SUPPORTED)
  void SetSlangSpecialization(const char* interfaceName, const char* typeName);
  VTK_MARSHALEXCLUDE(VTK_MARSHAL_EXCLUDE_REASON_NOT_SUPPORTED)
  const char* GetSlangSpecialization(const char* interfaceName);
  VTK_MARSHALEXCLUDE(VTK_MARSHAL_EXCLUDE_REASON_NOT_SUPPORTED)
  void RemoveAllSlangSpecializations();
  VTK_MARSHALEXCLUDE(VTK_MARSHAL_EXCLUDE_REASON_NOT_SUPPORTED)
  int GetNumberOfSlangSpecializations();
  VTK_MARSHALEXCLUDE(VTK_MARSHAL_EXCLUDE_REASON_NOT_SUPPORTED)
  const char* GetNthSlangSpecializationInterface(int n);
  VTK_MARSHALEXCLUDE(VTK_MARSHAL_EXCLUDE_REASON_NOT_SUPPORTED)
  const char* GetNthSlangSpecializationType(int n);

  ///@{
  /**
   * Textures for Slang parameters, by parameter path ("material.ramp").
   * Setting nullptr removes one. These take precedence over textures of the
   * same name on an actor's vtkProperty.
   */
  VTK_MARSHALEXCLUDE(VTK_MARSHAL_EXCLUDE_REASON_NOT_SUPPORTED)
  void SetSlangTexture(const char* name, vtkTexture* texture);
  VTK_MARSHALEXCLUDE(VTK_MARSHAL_EXCLUDE_REASON_NOT_SUPPORTED)
  vtkTexture* GetSlangTexture(const char* name);
  VTK_MARSHALEXCLUDE(VTK_MARSHAL_EXCLUDE_REASON_NOT_SUPPORTED)
  void RemoveAllSlangTextures();
  VTK_MARSHALEXCLUDE(VTK_MARSHAL_EXCLUDE_REASON_NOT_SUPPORTED)
  int GetNumberOfSlangTextures();
  VTK_MARSHALEXCLUDE(VTK_MARSHAL_EXCLUDE_REASON_NOT_SUPPORTED)
  const char* GetNthSlangTextureName(int n);
  ///@}

  ///@{
  /**
   * Arrays for Slang StructuredBuffer parameters (read-only storage buffers), by
   * parameter path ("hooks.values"). The array's values are uploaded as they are
   * (32-bit types only: float, int, unsigned int), and again whenever the array is
   * modified. Setting nullptr removes one.
   */
  VTK_MARSHALEXCLUDE(VTK_MARSHAL_EXCLUDE_REASON_NOT_SUPPORTED)
  void SetSlangBuffer(const char* name, vtkDataArray* array);
  VTK_MARSHALEXCLUDE(VTK_MARSHAL_EXCLUDE_REASON_NOT_SUPPORTED)
  vtkDataArray* GetSlangBuffer(const char* name);
  VTK_MARSHALEXCLUDE(VTK_MARSHAL_EXCLUDE_REASON_NOT_SUPPORTED)
  void RemoveAllSlangBuffers();
  VTK_MARSHALEXCLUDE(VTK_MARSHAL_EXCLUDE_REASON_NOT_SUPPORTED)
  int GetNumberOfSlangBuffers();
  VTK_MARSHALEXCLUDE(VTK_MARSHAL_EXCLUDE_REASON_NOT_SUPPORTED)
  const char* GetNthSlangBufferName(int n);
  ///@}

  ///@{
  /**
   * A storage buffer the GPU fills, for Slang StructuredBuffer parameters as
   * SetSlangBuffer's arrays are (by parameter path, "hooks.placed"): a compute entry
   * point of the Slang module, `entryPoint`, runs `numberOfThreads` threads, then
   * the buffer (`numberOfValues` 32-bit words) is bound wherever its path is.
   *
   * The entry point declares [numthreads(64, 1, 1)] and imports `vtk_compute`, whose
   * `vtkComputeThreadIndex(id)` gives a thread's number from its SV_DispatchThreadID and
   * `vtkComputeThreadCount()` the `numberOfThreads` asked for: the dispatch runs whole
   * groups of 64, so a thread whose number is not below the count returns. Its resources
   * are globals bound by name: the RWStructuredBuffer named as the last part of `name`
   * ("placed") is this buffer, and any other StructuredBuffer named N is the property's
   * buffer whose path ends in N (SetSlangBuffer's, or another computed one), looked for
   * at every computation. It runs again when one of those inputs is uploaded or computed
   * again, or the specification (thread count included) or the module changes: once per
   * change, however many pipelines and frames use the buffer. Setting a null entry point
   * removes it.
   */
  VTK_MARSHALEXCLUDE(VTK_MARSHAL_EXCLUDE_REASON_NOT_SUPPORTED)
  void SetSlangComputedBuffer(
    const char* name, const char* entryPoint, vtkIdType numberOfValues, vtkIdType numberOfThreads);
  VTK_MARSHALEXCLUDE(VTK_MARSHAL_EXCLUDE_REASON_NOT_SUPPORTED)
  void RemoveAllSlangComputedBuffers();
  VTK_MARSHALEXCLUDE(VTK_MARSHAL_EXCLUDE_REASON_NOT_SUPPORTED)
  int GetNumberOfSlangComputedBuffers();
  VTK_MARSHALEXCLUDE(VTK_MARSHAL_EXCLUDE_REASON_NOT_SUPPORTED)
  const char* GetNthSlangComputedBufferName(int n);
  VTK_MARSHALEXCLUDE(VTK_MARSHAL_EXCLUDE_REASON_NOT_SUPPORTED)
  const char* GetNthSlangComputedBufferEntryPoint(int n);
  VTK_MARSHALEXCLUDE(VTK_MARSHAL_EXCLUDE_REASON_NOT_SUPPORTED)
  vtkIdType GetNthSlangComputedBufferNumberOfValues(int n);
  VTK_MARSHALEXCLUDE(VTK_MARSHAL_EXCLUDE_REASON_NOT_SUPPORTED)
  vtkIdType GetNthSlangComputedBufferNumberOfThreads(int n);
  ///@}

  /**
   * The device copies of the Slang buffers (SetSlangBuffer's arrays uploaded, computed
   * buffers computed), shared by every pipeline drawing with this property. Internal.
   */
  VTK_WRAPEXCLUDE VTK_MARSHALEXCLUDE(
    VTK_MARSHAL_EXCLUDE_REASON_NOT_SUPPORTED) vtkWebGPUSlangDeviceBuffers* GetSlangDeviceBuffers();

  ///@{
  /**
   * Uniforms used, while the render window renders interactively, in place of the
   * fragment custom uniforms of the same names: a level of detail that the renderer's
   * own interactor switches, so a client renders it with no round trip to a server (a
   * ray marcher's longer steps while the camera moves, say).
   *
   * A render is interactive when the render window's desired update rate is at least
   * InteractiveUpdateRate (1 by default): an interactor style raises it to the
   * interactor's DesiredUpdateRate (15 by default) for the length of an interaction
   * and lowers it to the StillUpdateRate (0.0001) after.
   */
  VTK_MARSHALEXCLUDE(VTK_MARSHAL_EXCLUDE_REASON_NOT_SUPPORTED)
  vtkUniforms* GetInteractiveFragmentCustomUniforms()
  {
    return this->InteractiveFragmentCustomUniforms;
  }
  vtkSetMacro(InteractiveUpdateRate, double);
  vtkGetMacro(InteractiveUpdateRate, double);
  ///@}

  bool HasSlang();

protected:
  vtkWebGPUShaderProperty();
  ~vtkWebGPUShaderProperty() override;

  bool UseSlang = false;
  std::string SlangModule;
  std::vector<std::pair<std::string, std::string>> SlangSpecializations;
  std::vector<std::string> SlangSearchPaths;
  std::vector<std::pair<std::string, vtkSmartPointer<vtkTexture>>> SlangTextures;
  std::vector<std::pair<std::string, vtkSmartPointer<vtkDataArray>>> SlangBuffers;
  struct ComputedBuffer
  {
    std::string Name;
    std::string EntryPoint;
    vtkIdType NumberOfValues = 0;
    vtkIdType NumberOfThreads = 0;
  };
  std::vector<ComputedBuffer> SlangComputedBuffers;
  std::shared_ptr<vtkWebGPUSlangDeviceBuffers> SlangDeviceBuffers;
  vtkNew<vtkUniforms> InteractiveFragmentCustomUniforms;
  double InteractiveUpdateRate = 1.0;

private:
  vtkWebGPUShaderProperty(const vtkWebGPUShaderProperty&) = delete;
  void operator=(const vtkWebGPUShaderProperty&) = delete;
};

#define vtkWebGPUShaderProperty_OVERRIDE_ATTRIBUTES                                                \
  vtkWebGPUShaderProperty::CreateOverrideAttributes()
VTK_ABI_NAMESPACE_END
#endif
