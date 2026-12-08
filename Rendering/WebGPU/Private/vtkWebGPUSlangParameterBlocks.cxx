// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#include "Private/vtkWebGPUSlangParameterBlocks.h"

#include "Private/vtkWebGPUBindGroupInternals.h"
#include "Private/vtkWebGPUBindGroupLayoutInternals.h"
#include "vtkProperty.h"
#include "vtkRenderer.h"
#include "vtkShaderProperty.h"
#include "vtkStringFormatter.h"
#include "vtkUniforms.h"
#include "vtkWebGPUConfiguration.h"
#include "vtkWebGPUShaderProperty.h"
#include "vtkWebGPUTexture.h"

#include <algorithm>
#include <map>

VTK_ABI_NAMESPACE_BEGIN

//------------------------------------------------------------------------------
void vtkWebGPUSlangParameterBlocks::Release()
{
  this->Plan = {};
  this->UniformBuffers.clear();
  this->LastUploaded = vtkTimeStamp();
  this->UniformProblems.clear();
  this->Textures.clear();
  this->TextureProblems.clear();
  this->ReportedTextureProblems.clear();
  this->LayoutSignature.clear();
}

//------------------------------------------------------------------------------
bool vtkWebGPUSlangParameterBlocks::UpdateTextures(vtkRenderer* renderer,
  vtkShaderProperty* shaderProperty, vtkProperty* property, vtkObject* reporter)
{
  auto* wgpuShaderProperty = vtkWebGPUShaderProperty::SafeDownCast(shaderProperty);
  std::vector<Texture> textures;
  std::map<std::string, vtkSmartPointer<vtkWebGPURenderTextureDeviceResource>> loaded;
  std::string problems;
  for (const auto& resource : this->Plan.Resources)
  {
    const bool sampler = vtkWebGPUSlangInternals::IsSampler(resource);
    const int dimensions = vtkWebGPUSlangInternals::GetDimensions(resource);
    const std::string& name =
      sampler ? this->Plan.Resources[resource.Texture].Field : resource.Field;
    auto it = loaded.find(name);
    if (it == loaded.end())
    {
      vtkSmartPointer<vtkWebGPURenderTextureDeviceResource> deviceResource;
      vtkTexture* named =
        wgpuShaderProperty ? wgpuShaderProperty->GetSlangTexture(name.c_str()) : nullptr;
      if (!named && property)
      {
        named = property->GetTexture(name.c_str());
      }
      auto* texture = vtkWebGPUTexture::SafeDownCast(named);
      if (texture)
      {
        texture->Render(renderer);
        deviceResource = texture->GetDeviceResource();
      }
      if (!deviceResource)
      {
        problems += "\n  '" + name + "' is not set with vtkWebGPUShaderProperty::SetSlangTexture" +
          (property ? " or vtkProperty::SetTexture" : "");
      }
      else if (static_cast<int>(deviceResource->GetDimension()) + 1 != dimensions)
      {
        problems += "\n  '" + name + "' is " +
          vtk::to_string(static_cast<int>(deviceResource->GetDimension()) + 1) +
          "D but the shader declares a Texture" + vtk::to_string(dimensions) + "D";
        deviceResource = nullptr;
      }
      it = loaded.emplace(name, deviceResource).first;
    }
    textures.push_back(
      { resource.Index, sampler, it->second, it->second ? it->second->GetMTime() : 0 });
  }
  this->TextureProblems = std::move(problems);
  if (reporter)
  {
    this->ReportTextureProblems(reporter);
  }
  if (textures == this->Textures)
  {
    return false;
  }
  this->Textures = std::move(textures);
  return true;
}

//------------------------------------------------------------------------------
void vtkWebGPUSlangParameterBlocks::ReportTextureProblems(vtkObject* reporter)
{
  if (this->TextureProblems == this->ReportedTextureProblems)
  {
    return;
  }
  if (!this->TextureProblems.empty())
  {
    vtkWarningWithObjectMacro(
      reporter, << "Slang override textures cannot be bound; using the WGSL shader:"
                << this->TextureProblems);
  }
  this->ReportedTextureProblems = this->TextureProblems;
}

//------------------------------------------------------------------------------
bool vtkWebGPUSlangParameterBlocks::HasTexture(const Parameters::Resource& resource) const
{
  return std::any_of(this->Textures.begin(), this->Textures.end(),
    [&resource](const Texture& texture)
    {
      return texture.Binding == resource.Index &&
        texture.Sampler == vtkWebGPUSlangInternals::IsSampler(resource) && texture.DeviceResource;
    });
}

//------------------------------------------------------------------------------
void vtkWebGPUSlangParameterBlocks::CreateBuffers(
  vtkWebGPUConfiguration* configuration, const std::string& description)
{
  this->UniformBuffers.clear();
  for (const auto& block : this->Plan.Blocks)
  {
    const auto label = "SlangUniforms" + vtk::to_string(block.Index) + "-" + description;
    this->UniformBuffers.emplace_back(vtkWebGPU::Buffer::Acquire(
      configuration->CreateBuffer(vtkWebGPUConfiguration::Align(block.SizeBytes, 16),
        static_cast<WGPUBufferUsage>(WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst), false,
        label.c_str())));
  }
  this->LastUploaded = vtkTimeStamp();
}

//------------------------------------------------------------------------------
void vtkWebGPUSlangParameterBlocks::AppendLayoutEntries(
  std::vector<WGPUBindGroupLayoutEntry>& entries, WGPUShaderStage visibility)
{
  const std::size_t first = entries.size();
  for (const auto& block : this->Plan.Blocks)
  {
    entries.emplace_back(vtkWebGPUBindGroupLayoutInternals::LayoutEntryInitializationHelper{
      block.Index, visibility, WGPUBufferBindingType_Uniform, false, block.SizeBytes });
  }
  for (const auto& texture : this->Textures)
  {
    if (texture.DeviceResource)
    {
      entries.push_back(texture.Sampler
          ? texture.DeviceResource->MakeSamplerBindGroupLayoutEntry(texture.Binding, visibility)
          : texture.DeviceResource->MakeTextureViewBindGroupLayoutEntry(
              texture.Binding, visibility));
    }
  }
  this->LayoutSignature.clear();
  for (std::size_t i = first; i < entries.size(); ++i)
  {
    const auto& entry = entries[i];
    this->LayoutSignature += " " + vtk::to_string(entry.binding) + ":" +
      vtk::to_string(static_cast<int>(entry.buffer.type)) + "," +
      vtk::to_string(entry.buffer.minBindingSize) + "," +
      vtk::to_string(static_cast<int>(entry.sampler.type)) + "," +
      vtk::to_string(static_cast<int>(entry.texture.sampleType)) + "," +
      vtk::to_string(static_cast<int>(entry.texture.viewDimension)) + "," +
      vtk::to_string(static_cast<int>(entry.texture.multisampled));
  }
}

//------------------------------------------------------------------------------
void vtkWebGPUSlangParameterBlocks::AppendBindGroupEntries(
  std::vector<WGPUBindGroupEntry>& entries) const
{
  for (std::size_t i = 0; i < this->Plan.Blocks.size() && i < this->UniformBuffers.size(); ++i)
  {
    const auto& block = this->Plan.Blocks[i];
    auto blockInit = vtkWebGPUBindGroupInternals::BindingInitializationHelper{ block.Index,
      this->UniformBuffers[i], 0, vtkWebGPUConfiguration::Align(block.SizeBytes, 16) };
    entries.emplace_back(blockInit.GetAsBinding());
  }
  for (const auto& texture : this->Textures)
  {
    if (texture.DeviceResource)
    {
      entries.push_back(texture.Sampler
          ? texture.DeviceResource->MakeSamplerBindGroupEntry(texture.Binding)
          : texture.DeviceResource->MakeTextureViewBindGroupEntry(texture.Binding));
    }
  }
}

//------------------------------------------------------------------------------
void vtkWebGPUSlangParameterBlocks::Upload(
  vtkWebGPUConfiguration* configuration, vtkShaderProperty* property, vtkObject* reporter)
{
  if (this->Plan.Blocks.empty() || !property ||
    this->UniformBuffers.size() != this->Plan.Blocks.size())
  {
    return;
  }
  vtkUniforms* fragment = property->GetFragmentCustomUniforms();
  vtkUniforms* vertex = property->GetVertexCustomUniforms();
  if (std::max(fragment->GetMTime(), vertex->GetMTime()) <= this->LastUploaded)
  {
    return;
  }
  std::vector<std::string> problems;
  std::vector<std::string> duplicated;
  for (std::size_t i = 0; i < this->Plan.Blocks.size(); ++i)
  {
    const auto data =
      vtkWebGPUSlangInternals::Pack(this->Plan, i, fragment, vertex, &problems, &duplicated);
    configuration->WriteBuffer(
      this->UniformBuffers[i].Get(), 0, data.data(), data.size(), "SlangUniformsUpdate");
  }
  for (vtkUniforms* uniforms : { fragment, vertex })
  {
    for (const auto& name : vtkWebGPUSlangInternals::Unmatched(this->Plan, uniforms))
    {
      problems.push_back(name);
    }
  }
  auto list = [](const std::vector<std::string>& names)
  {
    std::string text;
    for (const auto& name : names)
    {
      text += "\n  '" + name + "'";
    }
    return text;
  };
  std::string message;
  if (!problems.empty())
  {
    message += "\nCustom uniforms that do not match a field of the Slang shaders' parameters:" +
      list(problems);
  }
  if (!duplicated.empty())
  {
    message +=
      "\nCustom uniforms set as both fragment and vertex uniforms (the fragment value is used):" +
      list(duplicated);
  }
  if (message != this->UniformProblems)
  {
    if (!message.empty())
    {
      vtkWarningWithObjectMacro(reporter, << message.substr(1));
    }
    this->UniformProblems = message;
  }
  this->LastUploaded.Modified();
}

VTK_ABI_NAMESPACE_END
