// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#include "Private/vtkWebGPUSlangInternals.h"

#include "vtkActor.h"
#include "vtkCallbackCommand.h"
#include "vtkNew.h"
#include "vtkObject.h"
#include "vtkTimeStamp.h"
#include "vtkUniforms.h"
#include "vtkWebGPUPolyDataMapper.h"
#include "vtkWebGPUShaderProperty.h"

#include "vtkComputeThreadsSlang.h"
#include "vtkPolyDataSurfaceSlang.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>

VTK_ABI_NAMESPACE_BEGIN

namespace
{
//------------------------------------------------------------------------------
// Every mapper shares the manager below, and its GetLast*() calls describe its most recent
// compile, so a compile holds this lock until its results have been read.
std::mutex& GetManagerMutex()
{
  static std::mutex mutex;
  return mutex;
}

//------------------------------------------------------------------------------
vtkSlangShaderManager* GetManager()
{
  static vtkNew<vtkSlangShaderManager> manager;
  static const bool quiet = []()
  {
    vtkNew<vtkCallbackCommand> ignore;
    manager->AddObserver(vtkCommand::ErrorEvent, ignore);
    if (const char* directory = std::getenv("VTK_SLANG_CACHE_DIR"))
    {
      manager->SetCacheDirectory(directory);
    }
    return true;
  }();
  (void)quiet;
  return manager;
}

//------------------------------------------------------------------------------
bool Unsupported(
  const std::string& name, unsigned int group, unsigned int index, std::string& error)
{
  error = "Slang overrides may only have plain data, texture, and sampler parameters; binding '" +
    name + "' (group " + std::to_string(group) + ", binding " + std::to_string(index) +
    ") is not supported";
  return false;
}

struct GlobalRequest
{
  bool Requested = false;
  vtkTimeStamp Modified;
};

//------------------------------------------------------------------------------
std::vector<std::string> GetProgramInterfaces(const char* source)
{
  std::vector<std::string> interfaces;
  const std::string text = source ? source : "";
  const std::string keyword = "type_param ";
  for (std::size_t at = text.find(keyword); at != std::string::npos;
       at = text.find(keyword, at + keyword.size()))
  {
    const std::size_t colon = text.find(':', at);
    const std::size_t end = text.find(';', at);
    if ((at > 0 && text[at - 1] != '\n') || colon == std::string::npos ||
      end == std::string::npos || colon > end)
    {
      continue;
    }
    const std::size_t first = text.find_first_not_of(" \t", colon + 1);
    const std::size_t last = text.find_last_not_of(" \t", end - 1);
    if (first != std::string::npos && first <= last)
    {
      interfaces.push_back(text.substr(first, last - first + 1));
    }
  }
  return interfaces;
}

//------------------------------------------------------------------------------
bool TakesInterface(const std::vector<std::string>& interfaces, const char* name)
{
  return name && std::find(interfaces.begin(), interfaces.end(), name) != interfaces.end();
}

//------------------------------------------------------------------------------
GlobalRequest& GetGlobalRequestState()
{
  static GlobalRequest state = []()
  {
    GlobalRequest initial;
    const char* env = std::getenv("VTK_WEBGPU_SLANG");
    initial.Requested = env && env[0] == '1';
    return initial;
  }();
  return state;
}
}

//------------------------------------------------------------------------------
vtkShaderProperty* vtkWebGPUSlangInternals::GetSlangProperty(vtkActor* actor)
{
  if (!actor)
  {
    return nullptr;
  }
  if (auto* mapper = vtkWebGPUPolyDataMapper::SafeDownCast(actor->GetMapper()))
  {
    if (auto* own = mapper->GetSlangShaderProperty())
    {
      return own;
    }
  }
  return actor->GetShaderProperty();
}

//------------------------------------------------------------------------------
bool vtkWebGPUSlangInternals::IsRequested(vtkShaderProperty* property)
{
  auto* wgpuProperty = vtkWebGPUShaderProperty::SafeDownCast(property);
  return (wgpuProperty && wgpuProperty->HasSlang()) || GetGlobalRequest();
}

//------------------------------------------------------------------------------
bool vtkWebGPUSlangInternals::HasShadowHook()
{
  static const bool hasShadowHook =
    vtkSlangShaderManager::GetLibraryModuleSource("slangkit_hooks").find("ShadowContext") !=
    std::string::npos;
  return hasShadowHook;
}

//------------------------------------------------------------------------------
bool vtkWebGPUSlangInternals::GetGlobalRequest()
{
  return GetGlobalRequestState().Requested;
}

//------------------------------------------------------------------------------
void vtkWebGPUSlangInternals::SetGlobalRequest(bool request)
{
  auto& state = GetGlobalRequestState();
  if (state.Requested != request)
  {
    state.Requested = request;
    state.Modified.Modified();
  }
}

//------------------------------------------------------------------------------
vtkMTimeType vtkWebGPUSlangInternals::GetRequestMTime(vtkShaderProperty* property)
{
  const vtkMTimeType global = GetGlobalRequestState().Modified.GetMTime();
  return property ? std::max(property->GetMTime(), global) : global;
}

//------------------------------------------------------------------------------
std::string vtkWebGPUSlangInternals::GetUnsupportedCustomizations(vtkShaderProperty* property)
{
  std::string unsupported;
  if (!property)
  {
    return unsupported;
  }
  const bool code[5] = { property->HasVertexShaderCode(), property->HasFragmentShaderCode(),
    property->HasGeometryShaderCode(), property->HasTessControlShaderCode(),
    property->HasTessEvalShaderCode() };
  const char* stages[5] = { "vertex", "fragment", "geometry", "tessellation control",
    "tessellation evaluation" };
  for (int i = 0; i < 5; ++i)
  {
    if (code[i])
    {
      unsupported += std::string(" ") + stages[i] + " shader code;";
    }
  }
  return unsupported;
}

//------------------------------------------------------------------------------
bool vtkWebGPUSlangInternals::TakesSpecialization(const Program& program, const char* interfaceName)
{
  return TakesInterface(GetProgramInterfaces(program.Source), interfaceName);
}

//------------------------------------------------------------------------------
std::string vtkWebGPUSlangInternals::GetIgnoredSpecializations(
  const Program& program, vtkShaderProperty* property)
{
  std::string ignored;
  auto* wgpuProperty = vtkWebGPUShaderProperty::SafeDownCast(property);
  if (!wgpuProperty || wgpuProperty->GetNumberOfSlangSpecializations() == 0)
  {
    return ignored;
  }
  const auto interfaces = GetProgramInterfaces(program.Source);
  for (int i = 0; i < wgpuProperty->GetNumberOfSlangSpecializations(); ++i)
  {
    const char* name = wgpuProperty->GetNthSlangSpecializationInterface(i);
    if (!TakesInterface(interfaces, name))
    {
      ignored += std::string(ignored.empty() ? "" : ", ") + name + " = " +
        wgpuProperty->GetNthSlangSpecializationType(i);
    }
  }
  return ignored;
}

//------------------------------------------------------------------------------
void vtkWebGPUSlangInternals::ReportIgnoredSpecializations(
  vtkObject* reporter, const Program& program, vtkShaderProperty* property, std::string& reported)
{
  const std::string ignored = GetIgnoredSpecializations(program, property);
  if (ignored != reported && !ignored.empty())
  {
    vtkWarningWithObjectMacro(reporter,
      << "Ignoring Slang specializations that this mapper's program does not take: " << ignored
      << ".");
  }
  reported = ignored;
}

//------------------------------------------------------------------------------
bool vtkWebGPUSlangInternals::CompileSource(const std::string& source,
  const std::vector<std::string>& entryPoints, const vtkSlangShaderManager::StringPairs& defines,
  std::string& wgsl, std::string& error, const std::string& label)
{
  std::lock_guard<std::mutex> lock(GetManagerMutex());
  vtkSlangShaderManager* manager = GetManager();
  wgsl = manager->CompileSourceToWGSL(source, entryPoints, defines, {}, {}, {}, label);
  if (wgsl.empty())
  {
    error = "the Slang shaders failed to compile:\n" + manager->GetLastDiagnostics();
    return false;
  }
  error.clear();
  return true;
}

//------------------------------------------------------------------------------
bool vtkWebGPUSlangInternals::CompileCompute(vtkShaderProperty* property,
  const std::string& entryPoint, std::string& wgsl, std::vector<ComputeBinding>& bindings,
  std::string& error)
{
  auto* wgpuProperty = vtkWebGPUShaderProperty::SafeDownCast(property);
  const char* module = wgpuProperty ? wgpuProperty->GetSlangModule() : nullptr;
  if (!module || !*module)
  {
    error = "no Slang module holds the compute entry point '" + entryPoint + "'";
    return false;
  }
  std::vector<std::string> searchPaths;
  for (int i = 0; i < wgpuProperty->GetNumberOfSlangSearchPaths(); ++i)
  {
    searchPaths.emplace_back(wgpuProperty->GetNthSlangSearchPath(i));
  }
  // vtk_compute: the dispatch's thread count and a thread's number, for the entry point
  // to import.
  return CompileComputeSource(module, entryPoint, { vtkComputeThreadsSlang }, searchPaths,
    "SlangCompute-" + entryPoint, wgsl, bindings, error);
}

//------------------------------------------------------------------------------
bool vtkWebGPUSlangInternals::CompileComputeSource(const std::string& source,
  const std::string& entryPoint, const std::vector<std::string>& modules,
  const std::vector<std::string>& searchPaths, const std::string& label, std::string& wgsl,
  std::vector<ComputeBinding>& bindings, std::string& error)
{
  // The manager is shared: its last bindings and diagnostics are read under the same lock
  // as the compile that left them.
  std::lock_guard<std::mutex> lock(GetManagerMutex());
  vtkSlangShaderManager* manager = GetManager();
  wgsl = manager->CompileSourceToWGSL(source, { entryPoint }, {}, modules, {}, searchPaths, label);
  if (wgsl.empty())
  {
    error = "the Slang compute entry point '" + entryPoint + "' failed to compile:\n" +
      manager->GetLastDiagnostics();
    return false;
  }
  bindings.clear();
  for (const auto& binding : manager->GetLastBindings())
  {
    bindings.push_back({ binding.Name, binding.Group, binding.Index,
      binding.Kind == vtkSlangShaderManager::Binding::StorageBuffer });
  }
  return true;
}

//------------------------------------------------------------------------------
const char* vtkWebGPUSlangInternals::GetPassSource(vtkObject* reporter, const Program& program,
  const vtkSlangShaderManager::StringPairs& defines, const char* wgsl, bool requested,
  std::string& reported, const std::string& label)
{
  if (!requested)
  {
    reported.clear();
    return wgsl;
  }
  struct Compiled
  {
    std::string WGSL;
    std::string Error;
  };
  static std::mutex mutex;
  static std::map<std::pair<const char*, std::string>, Compiled> passes;
  std::pair<const char*, std::string> key{ program.Source, {} };
  for (const auto& entryPoint : program.EntryPoints)
  {
    key.second += ' ' + entryPoint;
  }
  for (const auto& define : defines)
  {
    key.second += ';' + define.first + '=' + define.second;
  }
  std::lock_guard<std::mutex> lock(mutex);
  auto found = passes.find(key);
  if (found == passes.end())
  {
    Compiled pass;
    CompileSource(program.Source, program.EntryPoints, defines, pass.WGSL, pass.Error, label);
    found = passes.emplace(key, std::move(pass)).first;
  }
  const Compiled& pass = found->second;
  if (pass.WGSL.empty())
  {
    if (pass.Error != reported)
    {
      vtkErrorWithObjectMacro(reporter,
        << "Slang shading for " << label << ": " << pass.Error << "; using the WGSL shaders.");
    }
    reported = pass.Error;
    return wgsl;
  }
  reported.clear();
  return pass.WGSL.c_str();
}

//------------------------------------------------------------------------------
const char* vtkWebGPUSlangInternals::GetSource()
{
  return vtkPolyDataSurfaceSlang;
}

//------------------------------------------------------------------------------
const vtkWebGPUSlangInternals::Program& vtkWebGPUSlangInternals::GetSurfaceProgram()
{
  static const Program program{ vtkPolyDataSurfaceSlang, { "vertexMain", "fragmentMain" } };
  return program;
}

//------------------------------------------------------------------------------
bool vtkWebGPUSlangInternals::Compile(vtkShaderProperty* property,
  const vtkSlangShaderManager::StringPairs& defines, std::string& wgsl, Parameters& parameters,
  std::string& error, const std::string& label)
{
  return Compile(GetSurfaceProgram(), property, defines, wgsl, parameters, error, label);
}

//------------------------------------------------------------------------------
bool vtkWebGPUSlangInternals::Compile(const Program& program, vtkShaderProperty* property,
  const vtkSlangShaderManager::StringPairs& defines, std::string& wgsl, Parameters& parameters,
  std::string& error, const std::string& label, std::string* customizationError)
{
  if (customizationError)
  {
    customizationError->clear();
  }
  if (CompileOnce(program, property, defines, wgsl, parameters, error, label))
  {
    return true;
  }
  auto* wgpuProperty = vtkWebGPUShaderProperty::SafeDownCast(property);
  const char* module = wgpuProperty ? wgpuProperty->GetSlangModule() : nullptr;
  const bool customized =
    wgpuProperty && ((module && *module) || wgpuProperty->GetNumberOfSlangSpecializations() > 0);
  std::string defaultError;
  if (!customizationError || !customized ||
    !CompileOnce(program, nullptr, defines, wgsl, parameters, defaultError, label))
  {
    return false;
  }
  *customizationError = error;
  error.clear();
  return true;
}

//------------------------------------------------------------------------------
bool vtkWebGPUSlangInternals::CompileOnce(const Program& program, vtkShaderProperty* property,
  const vtkSlangShaderManager::StringPairs& defines, std::string& wgsl, Parameters& parameters,
  std::string& error, const std::string& label)
{
  std::vector<std::string> modules;
  std::vector<std::string> searchPaths;
  vtkSlangShaderManager::StringPairs specializations;
  vtkSlangShaderManager::StringPairs allDefines = defines;
  if (auto* wgpuProperty = vtkWebGPUShaderProperty::SafeDownCast(property))
  {
    if (wgpuProperty->HasSlang())
    {
      const char* module = wgpuProperty->GetSlangModule();
      if (module && *module)
      {
        // A module with compute entry points for its computed buffers imports vtk_compute,
        // and is compiled here too.
        if (std::strstr(module, "vtk_compute"))
        {
          modules.emplace_back(vtkComputeThreadsSlang);
        }
        modules.emplace_back(module);
      }
      const auto interfaces = GetProgramInterfaces(program.Source);
      for (int i = 0; i < wgpuProperty->GetNumberOfSlangSpecializations(); ++i)
      {
        const char* name = wgpuProperty->GetNthSlangSpecializationInterface(i);
        if (TakesInterface(interfaces, name))
        {
          specializations.emplace_back(name, wgpuProperty->GetNthSlangSpecializationType(i));
        }
      }
      for (int i = 0; i < wgpuProperty->GetNumberOfSlangSearchPaths(); ++i)
      {
        searchPaths.emplace_back(wgpuProperty->GetNthSlangSearchPath(i));
      }
    }
  }

  std::lock_guard<std::mutex> lock(GetManagerMutex());
  vtkSlangShaderManager* manager = GetManager();
  std::string compiled = manager->CompileSourceToWGSL(
    program.Source, program.EntryPoints, allDefines, modules, specializations, searchPaths, label);
  if (compiled.empty())
  {
    error = "the Slang shaders failed to compile:\n" + manager->GetLastDiagnostics();
    return false;
  }

  using Binding = vtkSlangShaderManager::Binding;
  const std::uint32_t group = program.ParameterGroup;
  const std::uint32_t first = program.FirstParameterBinding;
  Parameters plan = manager->GetLastPlan([group, first](const Binding& binding)
    { return binding.Group != group || binding.Index < first; });
  for (const auto& block : plan.Blocks)
  {
    if (block.Group != group || (block.Index != ParameterBinding && block.Index != HookBinding))
    {
      return Unsupported(block.Name, block.Group, block.Index, error);
    }
  }
  for (const auto& resource : plan.Resources)
  {
    if (resource.Group != group || resource.Index < first)
    {
      return Unsupported(resource.Name, resource.Group, resource.Index, error);
    }
    if (IsSampler(resource) && resource.Texture < 0)
    {
      error = "Slang override sampler '" + resource.Field +
        "' must be declared after the texture whose settings it uses";
      return false;
    }
    if (!IsSampler(resource) && !IsBuffer(resource) && GetDimensions(resource) == 0)
    {
      error = "Slang override texture '" + resource.Field +
        "' must be a Texture1D, Texture2D, or Texture3D";
      return false;
    }
  }
  if (!plan.Unsupported.empty())
  {
    const auto& binding = plan.Unsupported.front();
    return Unsupported(binding.Name, binding.Group, binding.Index, error);
  }
  parameters = std::move(plan);
  wgsl = std::move(compiled);
  return true;
}

//------------------------------------------------------------------------------
bool vtkWebGPUSlangInternals::IsSampler(const Parameters::Resource& resource)
{
  return resource.Kind == vtkSlangShaderManager::Binding::Sampler;
}

//------------------------------------------------------------------------------
bool vtkWebGPUSlangInternals::IsBuffer(const Parameters::Resource& resource)
{
  return resource.Kind == vtkSlangShaderManager::Binding::StorageBuffer;
}

//------------------------------------------------------------------------------
int vtkWebGPUSlangInternals::GetDimensions(const Parameters::Resource& resource)
{
  using Binding = vtkSlangShaderManager::Binding;
  switch (resource.ViewDimension)
  {
    case Binding::Dimension1D:
      return 1;
    case Binding::Dimension2D:
      return 2;
    case Binding::Dimension3D:
      return 3;
    default:
      return 0;
  }
}

//------------------------------------------------------------------------------
std::vector<std::uint8_t> vtkWebGPUSlangInternals::Pack(const Parameters& parameters,
  std::size_t block, vtkUniforms* fragment, vtkUniforms* vertex,
  std::vector<std::string>* mismatched, std::vector<std::string>* duplicated,
  vtkUniforms* overrides)
{
  std::vector<std::uint8_t> data = vtkSlangShaderManager::BlockBytes(parameters, block);
  auto isSet = [](vtkUniforms* uniforms, const char* name)
  {
    const int type = uniforms ? uniforms->GetUniformScalarType(name) : VTK_VOID;
    return type == VTK_FLOAT || type == VTK_INT;
  };
  for (const auto& field : parameters.Blocks[block].Fields)
  {
    const char* name = field.Name.c_str();
    const bool inOverrides = isSet(overrides, name);
    const bool inFragment = isSet(fragment, name);
    const bool inVertex = isSet(vertex, name);
    if (!inOverrides && !inFragment && !inVertex)
    {
      continue;
    }
    // An interactive override wins; then, since a field has one value for both stages,
    // the fragment value.
    vtkUniforms* uniforms = inOverrides ? overrides : (inFragment ? fragment : vertex);
    if (inFragment && inVertex && duplicated)
    {
      duplicated->push_back(field.Name);
    }
    const int components = uniforms->GetUniformNumberOfComponents(name);
    int rowsPerTuple = 1;
    if (uniforms->GetUniformTupleType(name) == vtkUniforms::TupleTypeMatrix)
    {
      rowsPerTuple = components == 9 ? 3 : 4;
    }
    vtkSlangShaderManager::HostValue value;
    value.ScalarType = uniforms->GetUniformScalarType(name);
    value.Width = static_cast<unsigned int>(components / rowsPerTuple);
    value.Runs = static_cast<unsigned int>(uniforms->GetUniformNumberOfTuples(name) * rowsPerTuple);
    std::vector<float> floats;
    std::vector<int> ints;
    if (value.ScalarType == VTK_FLOAT)
    {
      uniforms->GetUniform(name, floats);
      value.Values = floats.data();
    }
    else
    {
      uniforms->GetUniform(name, ints);
      value.Values = ints.data();
    }
    if (vtkSlangShaderManager::Pack(parameters, block, field.Name, value, data) !=
        vtkSlangShaderManager::Packed &&
      mismatched)
    {
      mismatched->push_back(field.Name);
    }
  }
  return data;
}

//------------------------------------------------------------------------------
std::vector<std::string> vtkWebGPUSlangInternals::Unmatched(
  const Parameters& parameters, vtkUniforms* uniforms)
{
  std::vector<std::string> names;
  for (int i = 0; uniforms && i < uniforms->GetNumberOfUniforms(); ++i)
  {
    names.emplace_back(uniforms->GetNthUniformName(i));
  }
  return vtkSlangShaderManager::Unmatched(parameters, names);
}

VTK_ABI_NAMESPACE_END
