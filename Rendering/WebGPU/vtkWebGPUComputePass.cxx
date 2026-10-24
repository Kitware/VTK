// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "vtkWebGPUComputePass.h"
#include "Private/vtkWebGPUComputePassBufferStorageInternals.h"
#include "Private/vtkWebGPUComputePassInternals.h"
#include "Private/vtkWebGPUComputePassTextureStorageInternals.h"
#include "Private/vtkWebGPUSlangInternals.h"
#include "vtkAOSDataArrayTemplate.h"
#include "vtkArrayDispatch.h"
#include "vtkDataArray.h"
#include "vtkDataArrayRange.h"
#include "vtkObjectFactory.h"
#include "vtkWebGPUComputeBuffer.h"
#include "vtkWebGPUComputeRenderBuffer.h"
#include "vtkWebGPUComputeTexture.h"
#include "vtkWebGPUComputeTextureView.h"
#include "vtksys/FStream.hxx"

#include <algorithm>

VTK_ABI_NAMESPACE_BEGIN

vtkStandardNewMacro(vtkWebGPUComputePass);

namespace
{
/**
 * Dispatch worker that copies mapped GPU memory into concrete VTK arrays.
 * Needed as `GetVoidPointer()` in VTK is prohibited.
 *
 * Related to ReadBufferFromGPU() method.
 */
struct MappedBufferCopyWorker
{
  const void* MappedData;
  std::size_t ByteSize;

  template <typename ArrayType>
  void operator()(ArrayType* array)
  {
    using ValueType = typename ArrayType::ValueType;
    auto range = vtk::DataArrayValueRange(array);
    const auto* src = static_cast<const ValueType*>(this->MappedData);

    std::copy(src, src + range.size(), range.begin());
  }
};

}

//------------------------------------------------------------------------------
vtkWebGPUComputePass::vtkWebGPUComputePass()
{
  this->Internals = vtkSmartPointer<vtkWebGPUComputePassInternals>::New();
  this->Internals->SetParentPass(this);

  this->Internals->TextureStorage =
    vtkSmartPointer<vtkWebGPUComputePassTextureStorageInternals>::New();
  this->Internals->TextureStorage->SetComputePass(this);

  this->Internals->BufferStorage =
    vtkSmartPointer<vtkWebGPUComputePassBufferStorageInternals>::New();
  this->Internals->BufferStorage->SetComputePass(this);
}

//------------------------------------------------------------------------------
vtkWebGPUComputePass::~vtkWebGPUComputePass()
{
  this->ReleaseResources();
}

//------------------------------------------------------------------------------
void vtkWebGPUComputePass::PrintSelf(ostream& os, vtkIndent indent)
{
  os << indent << "ShaderSource: " << this->ShaderSource << std::endl;
  os << indent << "SlangShaderSource: " << this->SlangShaderSource << std::endl;
  os << indent << "ShaderEntryPoint: " << this->ShaderEntryPoint << std::endl;

  os << indent << "Groups X/Y/Z: " << this->GroupsX << ", " << this->GroupsY << ", "
     << this->GroupsZ << std::endl;

  os << indent << "Label: " << this->Label << std::endl;

  this->Internals->PrintSelf(os, indent);
}

//------------------------------------------------------------------------------
void vtkWebGPUComputePass::SetLabel(const std::string& label)
{
  this->Label = label;
}

//------------------------------------------------------------------------------
void vtkWebGPUComputePass::SetShaderSource(const std::string& source)
{
  if (this->ShaderSource == source)
  {
    return;
  }
  this->ShaderSource = source;
  if (this->Internals->Initialized)
  {
    this->Internals->Initialized = false;
    this->Internals->BindGroupOrLayoutsInvalidated = true;
  }
  this->Modified();
}

//------------------------------------------------------------------------------
void vtkWebGPUComputePass::SetShaderSourceFromPath(const char* shaderFilePath)
{
  if (!vtksys::SystemTools::FileExists(shaderFilePath))
  {
    vtkLogF(ERROR, "Given shader file path '%s' doesn't exist", shaderFilePath);

    return;
  }

  vtksys::ifstream inputFileStream(shaderFilePath);
  std::string source(
    (std::istreambuf_iterator<char>(inputFileStream)), std::istreambuf_iterator<char>());

  this->SetShaderSource(source);
}

//------------------------------------------------------------------------------
void vtkWebGPUComputePass::SetSlangShaderSource(const std::string& source)
{
  if (this->SlangShaderSource == source)
  {
    return;
  }
  this->SlangShaderSource = source;
  if (this->Internals->Initialized)
  {
    this->Internals->Initialized = false;
    this->Internals->BindGroupOrLayoutsInvalidated = true;
  }
  this->Modified();
}

//------------------------------------------------------------------------------
void vtkWebGPUComputePass::SetSlangShaderSourceFromPath(const char* shaderFilePath)
{
  if (!vtksys::SystemTools::FileExists(shaderFilePath))
  {
    vtkLogF(ERROR, "Given shader file path '%s' doesn't exist", shaderFilePath);

    return;
  }

  vtksys::ifstream inputFileStream(shaderFilePath);
  std::string source(
    (std::istreambuf_iterator<char>(inputFileStream)), std::istreambuf_iterator<char>());

  this->SetSlangShaderSource(source);
}

//------------------------------------------------------------------------------
const std::string& vtkWebGPUComputePass::GetCompiledShaderSource()
{
  if (this->SlangShaderSource.empty())
  {
    return this->ShaderSource;
  }
  std::string key = this->ShaderEntryPoint + '\n' + this->SlangShaderSource;
  if (key != this->SlangCompiledKey)
  {
    this->SlangCompiledKey = std::move(key);
    std::string error;
    if (!vtkWebGPUSlangInternals::CompileSource(this->SlangShaderSource, { this->ShaderEntryPoint },
          {}, this->SlangWGSL, error, this->Label))
    {
      vtkErrorMacro(<< "Slang compute shader: " << error
                    << (this->ShaderSource.empty() ? "." : "; using the WGSL shader."));
    }
  }
  return this->SlangWGSL.empty() ? this->ShaderSource : this->SlangWGSL;
}

//------------------------------------------------------------------------------
int vtkWebGPUComputePass::AddBuffer(vtkSmartPointer<vtkWebGPUComputeBuffer> buffer)
{
  return this->Internals->BufferStorage->AddBuffer(buffer);
}

//------------------------------------------------------------------------------
void vtkWebGPUComputePass::AddRenderBuffer(
  vtkSmartPointer<vtkWebGPUComputeRenderBuffer> renderBuffer)
{
  this->Internals->BufferStorage->AddRenderBuffer(renderBuffer);
}

//------------------------------------------------------------------------------
int vtkWebGPUComputePass::AddRenderTexture(
  vtkSmartPointer<vtkWebGPUComputeRenderTexture> renderTexture)
{
  return this->Internals->TextureStorage->AddRenderTexture(renderTexture);
}

//------------------------------------------------------------------------------
int vtkWebGPUComputePass::AddTexture(vtkSmartPointer<vtkWebGPUComputeTexture> texture)
{
  return this->Internals->TextureStorage->AddTexture(texture);
}

//------------------------------------------------------------------------------
vtkSmartPointer<vtkWebGPUComputeTextureView> vtkWebGPUComputePass::CreateTextureView(
  int textureIndex)
{
  return this->Internals->TextureStorage->CreateTextureView(textureIndex);
}

//------------------------------------------------------------------------------
int vtkWebGPUComputePass::AddTextureView(vtkSmartPointer<vtkWebGPUComputeTextureView> textureView)
{
  return this->Internals->TextureStorage->AddTextureView(textureView);
}

//------------------------------------------------------------------------------
void vtkWebGPUComputePass::RebindTextureView(int group, int binding, int textureViewIndex)
{
  this->Internals->TextureStorage->RebindTextureView(group, binding, textureViewIndex);
}

//------------------------------------------------------------------------------
void vtkWebGPUComputePass::DeleteTextureViews(int textureIndex)
{
  this->Internals->TextureStorage->DeleteTextureViews(textureIndex);
}

//------------------------------------------------------------------------------
unsigned int vtkWebGPUComputePass::GetBufferByteSize(int bufferIndex)
{
  return this->Internals->BufferStorage->GetBufferByteSize(bufferIndex);
}

//------------------------------------------------------------------------------
void vtkWebGPUComputePass::ResizeBuffer(int bufferIndex, vtkIdType newByteSize)
{
  this->Internals->BufferStorage->ResizeBuffer(bufferIndex, newByteSize);
}

//------------------------------------------------------------------------------
vtkSmartPointer<vtkWebGPUComputeTexture> vtkWebGPUComputePass::GetComputeTexture(int textureIndex)
{
  return this->Internals->TextureStorage->GetComputeTexture(textureIndex);
}

//------------------------------------------------------------------------------
vtkSmartPointer<vtkWebGPUComputeTextureView> vtkWebGPUComputePass::GetTextureView(
  int textureViewIndex)
{
  return this->Internals->TextureStorage->GetTextureView(textureViewIndex);
}

//------------------------------------------------------------------------------
void vtkWebGPUComputePass::RecreateComputeTexture(int textureIndex)
{
  this->Internals->TextureStorage->RecreateComputeTexture(textureIndex);
}

//------------------------------------------------------------------------------
void vtkWebGPUComputePass::RecreateTextureView(int textureIndex)
{
  this->Internals->TextureStorage->RecreateTextureView(textureIndex);
}

//------------------------------------------------------------------------------
void vtkWebGPUComputePass::ReadBufferFromGPU(
  int bufferIndex, BufferMapAsyncCallback callback, void* userdata)
{
  this->Internals->BufferStorage->ReadBufferFromGPU(bufferIndex, callback, userdata);
}

//------------------------------------------------------------------------------
void vtkWebGPUComputePass::ReadTextureFromGPU(
  int textureIndex, int mipLevel, TextureMapAsyncCallback callback, void* userdata)
{
  this->Internals->TextureStorage->ReadTextureFromGPU(textureIndex, mipLevel, callback, userdata);
}

//------------------------------------------------------------------------------
void vtkWebGPUComputePass::UpdateBufferData(int bufferIndex, vtkDataArray* newData)
{
  this->Internals->BufferStorage->UpdateBufferData(bufferIndex, newData);
}

//------------------------------------------------------------------------------
void vtkWebGPUComputePass::UpdateBufferData(
  int bufferIndex, vtkIdType byteOffset, vtkDataArray* newData)
{
  this->Internals->BufferStorage->UpdateBufferData(bufferIndex, byteOffset, newData);
}

//------------------------------------------------------------------------------
void vtkWebGPUComputePass::SetWorkgroups(int groupsX, int groupsY, int groupsZ)
{
  this->GroupsX = groupsX;
  this->GroupsY = groupsY;
  this->GroupsZ = groupsZ;
}

//------------------------------------------------------------------------------
void vtkWebGPUComputePass::Dispatch()
{
  if (!this->Internals->Initialized)
  {
    this->Internals->CreateShaderModule();

    this->Internals->Initialized = true;
  }

  if (this->Internals->BindGroupOrLayoutsInvalidated || !this->Internals->Initialized)
  {
    this->Internals->CreateBindGroupsAndLayouts();
    this->Internals->CreateWebGPUComputePipeline();

    this->Internals->BindGroupOrLayoutsInvalidated = false;
  }

  this->Internals->WebGPUDispatch(this->GroupsX, this->GroupsY, this->GroupsZ);
}

//------------------------------------------------------------------------------
void vtkWebGPUComputePass::ReleaseResources()
{
  this->Internals->ReleaseResources();

  this->ShaderSource = "";
  this->ShaderEntryPoint = "";

  this->GroupsX = 0;
  this->GroupsY = 0;
  this->GroupsZ = 0;
}

//------------------------------------------------------------------------------
void vtkWebGPUComputePass::WriteBufferData(
  int bufferIndex, vtkIdType byteOffset, const void* data, std::size_t numBytes)
{
  this->Internals->BufferStorage->WriteBuffer(bufferIndex, byteOffset, data, numBytes);
}

//------------------------------------------------------------------------------
void vtkWebGPUComputePass::WriteTextureData(
  int textureIndex, const void* data, std::size_t numBytes)
{
  this->Internals->TextureStorage->WriteTexture(textureIndex, data, numBytes);
}

//------------------------------------------------------------------------------
void vtkWebGPUComputePass::ReadBufferFromGPU(int bufferIndex, vtkDataArray* targetArray)
{
  if (!targetArray)
  {
    vtkErrorMacro(<< "Target data array cannot be null.");
    return;
  }

  std::size_t dataTypeSize = targetArray->GetDataTypeSize();
  int numComponents = targetArray->GetNumberOfComponents();
  if (dataTypeSize == 0 || numComponents <= 0)
  {
    vtkErrorMacro(<< "Invalid target array configuration: dataTypeSize=" << dataTypeSize
                  << ", numComponents=" << numComponents);
    return;
  }

  unsigned int byteSize = this->GetBufferByteSize(bufferIndex);
  if (byteSize == 0)
  {
    vtkLog(ERROR, "Mapped GPU buffer is empty.");
    return;
  }

  std::size_t elementSize = dataTypeSize * numComponents;
  vtkIdType totalTuples = byteSize / elementSize;
  if (totalTuples == 0)
  {
    vtkLog(ERROR,
      "Mapped GPU buffer size " << byteSize << " is smaller than tuple size (" << elementSize
                                << " bytes).");
    return;
  }

  if (byteSize % elementSize != 0)
  {
    vtkLog(ERROR, "GPU buffer size doesn't fit with the tuple size of the given array.");
    return;
  }

  vtkSmartPointer<vtkDataArray> smartTarget = targetArray;
  smartTarget->SetNumberOfTuples(totalTuples);

  this->ReadBufferFromGPU(
    bufferIndex,
    [smartTarget, totalTuples, elementSize](const void* mappedData, void* /*userdata*/)
    {
      if (!mappedData)
      {
        vtkLog(ERROR, "Mapped GPU buffer pointer is null.");
        return;
      }

      MappedBufferCopyWorker worker{ mappedData, totalTuples * elementSize };
      if (!vtkArrayDispatch::DispatchByArray<vtkArrayDispatch::AOSArrays>::Execute(
            smartTarget, worker))
      {
        vtkLog(ERROR,
          "Only standard contiguous AOS numeric arrays are currently supported which is not the "
          "case for "
            << smartTarget->GetClassName());
        return;
      }

      smartTarget->Modified();
    },
    nullptr);
}

VTK_ABI_NAMESPACE_END
