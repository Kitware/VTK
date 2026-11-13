// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#include "vtkWebGPUShaderProperty.h"
#include "Private/vtkWebGPUSlangDeviceBuffers.h"
#include "Private/vtkWebGPUSlangInternals.h"
#include "vtkDataArray.h"
#include "vtkObjectFactory.h"
#include "vtkOverrideAttribute.h"
#include "vtkTexture.h"
#include "vtkUniforms.h"
#include "vtksys/FStream.hxx"

#include <sstream>

VTK_ABI_NAMESPACE_BEGIN

vtkStandardNewMacro(vtkWebGPUShaderProperty);

vtkWebGPUShaderProperty::vtkWebGPUShaderProperty() = default;

vtkWebGPUShaderProperty::~vtkWebGPUShaderProperty() = default;

//------------------------------------------------------------------------------
void vtkWebGPUShaderProperty::SetSlangSpecialization(
  const char* interfaceName, const char* typeName)
{
  if (!interfaceName)
  {
    return;
  }
  for (auto it = this->SlangSpecializations.begin(); it != this->SlangSpecializations.end(); ++it)
  {
    if (it->first == interfaceName)
    {
      if (!typeName || !*typeName)
      {
        this->SlangSpecializations.erase(it);
        this->Modified();
      }
      else if (it->second != typeName)
      {
        it->second = typeName;
        this->Modified();
      }
      return;
    }
  }
  if (typeName && *typeName)
  {
    this->SlangSpecializations.emplace_back(interfaceName, typeName);
    this->Modified();
  }
}

//------------------------------------------------------------------------------
const char* vtkWebGPUShaderProperty::GetSlangSpecialization(const char* interfaceName)
{
  for (const auto& s : this->SlangSpecializations)
  {
    if (interfaceName && s.first == interfaceName)
    {
      return s.second.c_str();
    }
  }
  return nullptr;
}

//------------------------------------------------------------------------------
void vtkWebGPUShaderProperty::RemoveAllSlangSpecializations()
{
  if (!this->SlangSpecializations.empty())
  {
    this->SlangSpecializations.clear();
    this->Modified();
  }
}

//------------------------------------------------------------------------------
int vtkWebGPUShaderProperty::GetNumberOfSlangSpecializations()
{
  return static_cast<int>(this->SlangSpecializations.size());
}

//------------------------------------------------------------------------------
const char* vtkWebGPUShaderProperty::GetNthSlangSpecializationInterface(int n)
{
  return n >= 0 && n < this->GetNumberOfSlangSpecializations()
    ? this->SlangSpecializations[n].first.c_str()
    : nullptr;
}

//------------------------------------------------------------------------------
const char* vtkWebGPUShaderProperty::GetNthSlangSpecializationType(int n)
{
  return n >= 0 && n < this->GetNumberOfSlangSpecializations()
    ? this->SlangSpecializations[n].second.c_str()
    : nullptr;
}

//------------------------------------------------------------------------------
void vtkWebGPUShaderProperty::SetGlobalUseSlang(bool use)
{
  vtkWebGPUSlangInternals::SetGlobalRequest(use);
}

//------------------------------------------------------------------------------
bool vtkWebGPUShaderProperty::GetGlobalUseSlang()
{
  return vtkWebGPUSlangInternals::GetGlobalRequest();
}

//------------------------------------------------------------------------------
void vtkWebGPUShaderProperty::SetSlangTexture(const char* name, vtkTexture* texture)
{
  if (!name)
  {
    return;
  }
  for (auto it = this->SlangTextures.begin(); it != this->SlangTextures.end(); ++it)
  {
    if (it->first == name)
    {
      if (!texture)
      {
        this->SlangTextures.erase(it);
        this->Modified();
      }
      else if (it->second != texture)
      {
        it->second = texture;
        this->Modified();
      }
      return;
    }
  }
  if (texture)
  {
    this->SlangTextures.emplace_back(name, texture);
    this->Modified();
  }
}

//------------------------------------------------------------------------------
vtkTexture* vtkWebGPUShaderProperty::GetSlangTexture(const char* name)
{
  for (const auto& texture : this->SlangTextures)
  {
    if (name && texture.first == name)
    {
      return texture.second;
    }
  }
  return nullptr;
}

//------------------------------------------------------------------------------
void vtkWebGPUShaderProperty::RemoveAllSlangTextures()
{
  if (!this->SlangTextures.empty())
  {
    this->SlangTextures.clear();
    this->Modified();
  }
}

//------------------------------------------------------------------------------
int vtkWebGPUShaderProperty::GetNumberOfSlangTextures()
{
  return static_cast<int>(this->SlangTextures.size());
}

//------------------------------------------------------------------------------
const char* vtkWebGPUShaderProperty::GetNthSlangTextureName(int n)
{
  return n >= 0 && n < this->GetNumberOfSlangTextures() ? this->SlangTextures[n].first.c_str()
                                                        : nullptr;
}

//------------------------------------------------------------------------------
void vtkWebGPUShaderProperty::SetSlangBuffer(const char* name, vtkDataArray* array)
{
  if (!name)
  {
    return;
  }
  for (auto it = this->SlangBuffers.begin(); it != this->SlangBuffers.end(); ++it)
  {
    if (it->first == name)
    {
      if (!array)
      {
        this->SlangBuffers.erase(it);
        this->Modified();
      }
      else if (it->second != array)
      {
        it->second = array;
        this->Modified();
      }
      return;
    }
  }
  if (array)
  {
    this->SlangBuffers.emplace_back(name, array);
    this->Modified();
  }
}

//------------------------------------------------------------------------------
vtkDataArray* vtkWebGPUShaderProperty::GetSlangBuffer(const char* name)
{
  for (const auto& buffer : this->SlangBuffers)
  {
    if (name && buffer.first == name)
    {
      return buffer.second;
    }
  }
  return nullptr;
}

//------------------------------------------------------------------------------
void vtkWebGPUShaderProperty::RemoveAllSlangBuffers()
{
  if (!this->SlangBuffers.empty())
  {
    this->SlangBuffers.clear();
    this->Modified();
  }
}

//------------------------------------------------------------------------------
int vtkWebGPUShaderProperty::GetNumberOfSlangBuffers()
{
  return static_cast<int>(this->SlangBuffers.size());
}

//------------------------------------------------------------------------------
const char* vtkWebGPUShaderProperty::GetNthSlangBufferName(int n)
{
  return n >= 0 && n < this->GetNumberOfSlangBuffers() ? this->SlangBuffers[n].first.c_str()
                                                       : nullptr;
}

//------------------------------------------------------------------------------
void vtkWebGPUShaderProperty::SetSlangComputedBuffer(
  const char* name, const char* entryPoint, vtkIdType numberOfValues, vtkIdType numberOfThreads)
{
  if (!name)
  {
    return;
  }
  for (auto it = this->SlangComputedBuffers.begin(); it != this->SlangComputedBuffers.end(); ++it)
  {
    if (it->Name == name)
    {
      if (!entryPoint)
      {
        this->SlangComputedBuffers.erase(it);
        this->Modified();
      }
      else if (it->EntryPoint != entryPoint || it->NumberOfValues != numberOfValues ||
        it->NumberOfThreads != numberOfThreads)
      {
        *it = { name, entryPoint, numberOfValues, numberOfThreads };
        this->Modified();
      }
      return;
    }
  }
  if (entryPoint)
  {
    this->SlangComputedBuffers.push_back({ name, entryPoint, numberOfValues, numberOfThreads });
    this->Modified();
  }
}

//------------------------------------------------------------------------------
void vtkWebGPUShaderProperty::RemoveAllSlangComputedBuffers()
{
  if (!this->SlangComputedBuffers.empty())
  {
    this->SlangComputedBuffers.clear();
    this->Modified();
  }
}

//------------------------------------------------------------------------------
int vtkWebGPUShaderProperty::GetNumberOfSlangComputedBuffers()
{
  return static_cast<int>(this->SlangComputedBuffers.size());
}

//------------------------------------------------------------------------------
const char* vtkWebGPUShaderProperty::GetNthSlangComputedBufferName(int n)
{
  return n >= 0 && n < this->GetNumberOfSlangComputedBuffers()
    ? this->SlangComputedBuffers[n].Name.c_str()
    : nullptr;
}

//------------------------------------------------------------------------------
const char* vtkWebGPUShaderProperty::GetNthSlangComputedBufferEntryPoint(int n)
{
  return n >= 0 && n < this->GetNumberOfSlangComputedBuffers()
    ? this->SlangComputedBuffers[n].EntryPoint.c_str()
    : nullptr;
}

//------------------------------------------------------------------------------
vtkIdType vtkWebGPUShaderProperty::GetNthSlangComputedBufferNumberOfValues(int n)
{
  return n >= 0 && n < this->GetNumberOfSlangComputedBuffers()
    ? this->SlangComputedBuffers[n].NumberOfValues
    : 0;
}

//------------------------------------------------------------------------------
vtkIdType vtkWebGPUShaderProperty::GetNthSlangComputedBufferNumberOfThreads(int n)
{
  return n >= 0 && n < this->GetNumberOfSlangComputedBuffers()
    ? this->SlangComputedBuffers[n].NumberOfThreads
    : 0;
}

//------------------------------------------------------------------------------
vtkWebGPUSlangDeviceBuffers* vtkWebGPUShaderProperty::GetSlangDeviceBuffers()
{
  if (!this->SlangDeviceBuffers)
  {
    this->SlangDeviceBuffers = std::make_shared<vtkWebGPUSlangDeviceBuffers>();
  }
  return this->SlangDeviceBuffers.get();
}

//------------------------------------------------------------------------------
bool vtkWebGPUShaderProperty::HasSlang()
{
  return this->UseSlang || !this->SlangModule.empty() || !this->SlangSpecializations.empty();
}

//------------------------------------------------------------------------------
void vtkWebGPUShaderProperty::AddSlangSearchPath(const char* directory)
{
  if (directory && *directory)
  {
    this->SlangSearchPaths.emplace_back(directory);
    this->Modified();
  }
}

//------------------------------------------------------------------------------
void vtkWebGPUShaderProperty::RemoveAllSlangSearchPaths()
{
  if (!this->SlangSearchPaths.empty())
  {
    this->SlangSearchPaths.clear();
    this->Modified();
  }
}

//------------------------------------------------------------------------------
int vtkWebGPUShaderProperty::GetNumberOfSlangSearchPaths()
{
  return static_cast<int>(this->SlangSearchPaths.size());
}

//------------------------------------------------------------------------------
const char* vtkWebGPUShaderProperty::GetNthSlangSearchPath(int n)
{
  return n >= 0 && n < this->GetNumberOfSlangSearchPaths() ? this->SlangSearchPaths[n].c_str()
                                                           : nullptr;
}

//------------------------------------------------------------------------------
bool vtkWebGPUShaderProperty::LoadSlangModule(const char* fileName)
{
  vtksys::ifstream file(fileName ? fileName : "", std::ios::binary);
  if (!file)
  {
    vtkErrorMacro(<< "Cannot read the Slang module " << (fileName ? fileName : "(null)"));
    return false;
  }
  std::ostringstream source;
  source << file.rdbuf();
  this->SetSlangModule(source.str().c_str());
  return true;
}

namespace
{
const char* const kReplacementsUnsupported =
  "String shader replacements are not supported on WebGPU and are ignored; customize the "
  "Slang shaders with typed hooks instead (IShaderHooks, see vtkWebGPUShaderProperty).";
}

//------------------------------------------------------------------------------
void vtkWebGPUShaderProperty::AddVertexShaderReplacement(
  const std::string&, bool, const std::string&, bool)
{
  vtkWarningMacro(<< kReplacementsUnsupported);
}

//------------------------------------------------------------------------------
void vtkWebGPUShaderProperty::AddFragmentShaderReplacement(
  const std::string&, bool, const std::string&, bool)
{
  vtkWarningMacro(<< kReplacementsUnsupported);
}

//------------------------------------------------------------------------------
void vtkWebGPUShaderProperty::AddGeometryShaderReplacement(
  const std::string&, bool, const std::string&, bool)
{
  vtkWarningMacro(<< kReplacementsUnsupported);
}

//------------------------------------------------------------------------------
void vtkWebGPUShaderProperty::AddTessControlShaderReplacement(
  const std::string&, bool, const std::string&, bool)
{
  vtkWarningMacro(<< kReplacementsUnsupported);
}

//------------------------------------------------------------------------------
void vtkWebGPUShaderProperty::AddTessEvaluationShaderReplacement(
  const std::string&, bool, const std::string&, bool)
{
  vtkWarningMacro(<< kReplacementsUnsupported);
}

vtkOverrideAttribute* vtkWebGPUShaderProperty::CreateOverrideAttributes()
{
  auto* renderingBackendAttribute =
    vtkOverrideAttribute::CreateAttributeChain("RenderingBackend", "WebGPU", nullptr);
  return renderingBackendAttribute;
}

VTK_ABI_NAMESPACE_END
