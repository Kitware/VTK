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
#include "vtkWebGPURenderWindow.h"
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
  this->StorageBuffers.clear();
  this->LayoutSignature.clear();
}

namespace
{
/// Bytes of a 32-bit array's values, or 0 if it has another type.
std::uint64_t BufferBytes(vtkDataArray* array)
{
  switch (array->GetDataType())
  {
    case VTK_FLOAT:
    case VTK_INT:
    case VTK_UNSIGNED_INT:
      return static_cast<std::uint64_t>(array->GetNumberOfValues()) * 4;
    default:
      return 0;
  }
}
}

//------------------------------------------------------------------------------
bool vtkWebGPUSlangParameterBlocks::UpdateTextures(vtkRenderer* renderer,
  vtkShaderProperty* shaderProperty, vtkProperty* property, vtkObject* reporter)
{
  auto* wgpuShaderProperty = vtkWebGPUShaderProperty::SafeDownCast(shaderProperty);
  auto* window =
    vtkWebGPURenderWindow::SafeDownCast(renderer ? renderer->GetRenderWindow() : nullptr);
  vtkWebGPUConfiguration* configuration = window ? window->GetWGPUConfiguration() : nullptr;
  std::vector<Texture> textures;
  std::vector<StorageBuffer> buffers;
  std::map<std::string, vtkSmartPointer<vtkWebGPURenderTextureDeviceResource>> loaded;
  std::string problems;
  for (const auto& resource : this->Plan.Resources)
  {
    if (vtkWebGPUSlangInternals::IsBuffer(resource))
    {
      vtkDataArray* array =
        wgpuShaderProperty ? wgpuShaderProperty->GetSlangBuffer(resource.Field.c_str()) : nullptr;
      const std::uint64_t bytes = array ? BufferBytes(array) : 0;
      StorageBuffer buffer;
      buffer.Binding = resource.Index;
      if (!array)
      {
        problems +=
          "\n  '" + resource.Field + "' is not set with vtkWebGPUShaderProperty::SetSlangBuffer";
      }
      else if (!bytes && array->GetNumberOfValues() > 0)
      {
        problems += "\n  '" + resource.Field + "' is a " + array->GetDataTypeAsString() +
          " array; a StructuredBuffer takes float, int or unsigned int values";
      }
      else if (configuration)
      {
        // WebGPU binds no empty buffer: at least one word.
        const std::uint64_t size = std::max<std::uint64_t>(bytes, 4);
        auto previous = std::find_if(this->StorageBuffers.begin(), this->StorageBuffers.end(),
          [&buffer](const StorageBuffer& b) { return b.Binding == buffer.Binding; });
        if (previous != this->StorageBuffers.end() && previous->Buffer &&
          previous->SizeBytes == size)
        {
          buffer = *previous;
        }
        else
        {
          const auto label = "SlangBuffer" + vtk::to_string(resource.Index) + "-" + resource.Field;
          buffer.Buffer = vtkWebGPU::Buffer::Acquire(configuration->CreateBuffer(size,
            static_cast<WGPUBufferUsage>(WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst), false,
            label.c_str()));
          buffer.SizeBytes = size;
          buffer.Uploaded = 0;
        }
        if (bytes && (buffer.Source != array || array->GetMTime() > buffer.Uploaded))
        {
          configuration->WriteBuffer(
            buffer.Buffer.Get(), 0, array->GetVoidPointer(0), bytes, "SlangBufferUpdate");
          buffer.Uploaded = array->GetMTime();
        }
        buffer.Source = array;
      }
      buffers.push_back(buffer);
      continue;
    }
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
  bool buffersChanged = buffers.size() != this->StorageBuffers.size();
  for (std::size_t i = 0; !buffersChanged && i < buffers.size(); ++i)
  {
    buffersChanged = buffers[i].Binding != this->StorageBuffers[i].Binding ||
      buffers[i].Buffer.Get() != this->StorageBuffers[i].Buffer.Get();
  }
  this->StorageBuffers = std::move(buffers);
  if (textures == this->Textures && !buffersChanged)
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
      reporter, << "Slang override textures or buffers cannot be bound; using the WGSL shader:"
                << this->TextureProblems);
  }
  this->ReportedTextureProblems = this->TextureProblems;
}

//------------------------------------------------------------------------------
bool vtkWebGPUSlangParameterBlocks::HasTexture(const Parameters::Resource& resource) const
{
  if (vtkWebGPUSlangInternals::IsBuffer(resource))
  {
    return std::any_of(this->StorageBuffers.begin(), this->StorageBuffers.end(),
      [&resource](const StorageBuffer& buffer)
      { return buffer.Binding == resource.Index && buffer.Buffer; });
  }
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
  for (const auto& buffer : this->StorageBuffers)
  {
    if (buffer.Buffer)
    {
      entries.emplace_back(vtkWebGPUBindGroupLayoutInternals::LayoutEntryInitializationHelper{
        buffer.Binding, visibility, WGPUBufferBindingType_ReadOnlyStorage });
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
  for (const auto& buffer : this->StorageBuffers)
  {
    if (buffer.Buffer)
    {
      auto bufferInit = vtkWebGPUBindGroupInternals::BindingInitializationHelper{ buffer.Binding,
        buffer.Buffer, 0, buffer.SizeBytes };
      entries.emplace_back(bufferInit.GetAsBinding());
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
