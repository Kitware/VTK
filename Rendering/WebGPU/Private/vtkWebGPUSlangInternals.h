// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#ifndef vtkWebGPUSlangInternals_h
#define vtkWebGPUSlangInternals_h

#include "vtkRenderingWebGPUModule.h"
#include "vtkSlangShaderManager.h"
#include "vtkType.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

VTK_ABI_NAMESPACE_BEGIN
class vtkActor;
class vtkObject;
class vtkShaderProperty;
class vtkUniforms;

class VTKRENDERINGWEBGPU_EXPORT vtkWebGPUSlangInternals
{
public:
  static constexpr std::uint32_t ParameterBinding = 16;
  static constexpr std::uint32_t HookBinding = 32;

  using Parameters = vtkSlangShaderManager::Plan;

  struct Program
  {
    const char* Source = nullptr;
    std::vector<std::string> EntryPoints;
    std::uint32_t ParameterGroup = 1;
    std::uint32_t FirstParameterBinding = ParameterBinding;
  };

  static const Program& GetSurfaceProgram();

  /// The shader property whose Slang customization draws `actor`: its mapper's own
  /// (vtkWebGPUPolyDataMapper::SetSlangShaderProperty) when it has one, else the actor's.
  static vtkShaderProperty* GetSlangProperty(vtkActor* actor);

  static bool IsRequested(vtkShaderProperty* property);

  /**
   * Whether the SlangKit library has the shadow() hook and ISurfaceSource::shadow(), with which
   * the Slang programs apply the shadow maps of the renderer.
   */
  static bool HasShadowHook();

  static bool GetGlobalRequest();
  static void SetGlobalRequest(bool request);
  static vtkMTimeType GetRequestMTime(vtkShaderProperty* property);

  static std::string GetUnsupportedCustomizations(vtkShaderProperty* property);

  /**
   * Whether `program` has a type parameter for the interface `interfaceName`.
   */
  static bool TakesSpecialization(const Program& program, const char* interfaceName);

  static std::string GetIgnoredSpecializations(const Program& program, vtkShaderProperty* property);

  static void ReportIgnoredSpecializations(vtkObject* reporter, const Program& program,
    vtkShaderProperty* property, std::string& reported);

  static bool Compile(vtkShaderProperty* property,
    const vtkSlangShaderManager::StringPairs& defines, std::string& wgsl, Parameters& parameters,
    std::string& error, const std::string& label = std::string());

  static bool Compile(const Program& program, vtkShaderProperty* property,
    const vtkSlangShaderManager::StringPairs& defines, std::string& wgsl, Parameters& parameters,
    std::string& error, const std::string& label = std::string(),
    std::string* customizationError = nullptr);

  static bool CompileSource(const std::string& source, const std::vector<std::string>& entryPoints,
    const vtkSlangShaderManager::StringPairs& defines, std::string& wgsl, std::string& error,
    const std::string& label);

  static const char* GetPassSource(vtkObject* reporter, const Program& program,
    const vtkSlangShaderManager::StringPairs& defines, const char* wgsl, bool requested,
    std::string& reported, const std::string& label);

  /// A resource of a compute entry point: its name (the global's), group and binding, and
  /// whether it is a storage buffer.
  struct ComputeBinding
  {
    std::string Name;
    std::uint32_t Group = 0;
    std::uint32_t Index = 0;
    bool StorageBuffer = false;
  };

  /// The name of vtk_compute's buffer: the dispatch's thread count and threads per row.
  static constexpr const char* ComputeThreadsBuffer = "vtkComputeThreads";

  /// Compile the compute entry point `entryPoint` of the property's Slang module (the
  /// module is the program), with the property's search paths. The module may import
  /// vtk_compute (ComputeThreadsBuffer).
  static bool CompileCompute(vtkShaderProperty* property, const std::string& entryPoint,
    std::string& wgsl, std::vector<ComputeBinding>& bindings, std::string& error);

  /// Compile the compute entry point `entryPoint` of `source`, with `modules` to import
  /// and `searchPaths`, on the shared manager under its lock, and its bindings.
  static bool CompileComputeSource(const std::string& source, const std::string& entryPoint,
    const std::vector<std::string>& modules, const std::vector<std::string>& searchPaths,
    const std::string& label, std::string& wgsl, std::vector<ComputeBinding>& bindings,
    std::string& error);

  static const char* GetSource();

  static bool IsSampler(const Parameters::Resource& resource);

  /// A StructuredBuffer field: bound from vtkWebGPUShaderProperty::SetSlangBuffer.
  static bool IsBuffer(const Parameters::Resource& resource);

  static int GetDimensions(const Parameters::Resource& resource);

  /**
   * Pack the custom uniforms that match the fields of a parameter block. A field set in
   * both `fragment` and `vertex` takes the fragment value and is added to `duplicated`;
   * one set in `overrides` (the property's interactive uniforms, while interacting) takes
   * that value instead.
   */
  static std::vector<std::uint8_t> Pack(const Parameters& parameters, std::size_t block,
    vtkUniforms* fragment, vtkUniforms* vertex, std::vector<std::string>* mismatched = nullptr,
    std::vector<std::string>* duplicated = nullptr, vtkUniforms* overrides = nullptr);

  static std::vector<std::string> Unmatched(const Parameters& parameters, vtkUniforms* uniforms);

private:
  static bool CompileOnce(const Program& program, vtkShaderProperty* property,
    const vtkSlangShaderManager::StringPairs& defines, std::string& wgsl, Parameters& parameters,
    std::string& error, const std::string& label);
};

VTK_ABI_NAMESPACE_END
#endif
// VTK-HeaderTest-Exclude: vtkWebGPUSlangInternals.h
