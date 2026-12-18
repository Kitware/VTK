// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "TestComputePassShader.h"
#include "vtkCommand.h"
#include "vtkNew.h"
#include "vtkSlangShaderManager.h"
#include "vtkTestErrorObserver.h"
#include "vtkTesting.h"
#include "vtkWebGPUComputeBuffer.h"
#include "vtkWebGPUComputePass.h"
#include "vtkWebGPUComputePipeline.h"

#include <cstdlib>
#include <iostream>
#include <numeric>
#include <string>
#include <vector>

namespace
{
constexpr int DataSize = 128;

const char* MultiplySlang = R"(
[vk::binding(0, 0)] StructuredBuffer<int>     inputVector1;
[vk::binding(1, 0)] StructuredBuffer<float>   inputVector2;
[vk::binding(2, 0)] RWStructuredBuffer<float> outputData;

[shader("compute")]
[numthreads(32, 1, 1)]
void computeFunction(uint3 id : SV_DispatchThreadID)
{
    uint count, stride;
    inputVector1.GetDimensions(count, stride);
    if (id.x >= count)
        return;
    outputData[id.x] = float(inputVector1[id.x]) * inputVector2[id.x];
}
)";

const char* AddSlang = R"(
[vk::binding(0, 0)] StructuredBuffer<int>     inputVector1;
[vk::binding(1, 0)] StructuredBuffer<float>   inputVector2;
[vk::binding(2, 0)] RWStructuredBuffer<float> outputData;

[shader("compute")]
[numthreads(32, 1, 1)]
void computeFunction(uint3 id : SV_DispatchThreadID)
{
    uint count, stride;
    inputVector1.GetDimensions(count, stride);
    if (id.x >= count)
        return;
    outputData[id.x] = float(inputVector1[id.x]) + inputVector2[id.x];
}
)";

int Fail(const std::string& what)
{
  std::cerr << "FAILED: " << what << "\n";
  return EXIT_FAILURE;
}

std::vector<float> Run(vtkWebGPUComputePipeline* pipeline, vtkWebGPUComputePass* pass, int output)
{
  pass->Dispatch();
  std::vector<float> values(DataSize, -1.f);
  auto onBufferMapped = [](const void* mappedData, void* userdata)
  {
    auto* out = static_cast<std::vector<float>*>(userdata);
    const auto* mapped = static_cast<const float*>(mappedData);
    for (std::size_t i = 0; i < out->size(); ++i)
    {
      (*out)[i] = mapped[i];
    }
  };
  pass->ReadBufferFromGPU(output, onBufferMapped, &values);
  pipeline->Update();
  return values;
}

bool Matches(const std::vector<float>& values, bool add)
{
  for (int i = 0; i < DataSize; ++i)
  {
    const float expected = add ? static_cast<float>(i + i) : static_cast<float>(i * i);
    if (values[i] != expected)
    {
      return false;
    }
  }
  return true;
}
}

int TestSlangComputePass(int, char*[])
{
  if (!vtkSlangShaderManager::IsSlangAvailable())
  {
    std::cout << "Slang is unavailable; skipping.\n";
    return VTK_SKIP_RETURN_CODE;
  }

  std::vector<int> input1(DataSize);
  std::iota(input1.begin(), input1.end(), 0);
  std::vector<float> input2(DataSize);
  std::iota(input2.begin(), input2.end(), 0.f);

  vtkNew<vtkWebGPUComputeBuffer> input1Buffer;
  input1Buffer->SetGroup(0);
  input1Buffer->SetBinding(0);
  input1Buffer->SetMode(vtkWebGPUComputeBuffer::BufferMode::READ_ONLY_COMPUTE_STORAGE);
  input1Buffer->SetDataType(vtkWebGPUComputeBuffer::BufferDataType::STD_VECTOR);
  input1Buffer->SetData(input1);

  vtkNew<vtkWebGPUComputeBuffer> input2Buffer;
  input2Buffer->SetGroup(0);
  input2Buffer->SetBinding(1);
  input2Buffer->SetMode(vtkWebGPUComputeBuffer::BufferMode::READ_ONLY_COMPUTE_STORAGE);
  input2Buffer->SetDataType(vtkWebGPUComputeBuffer::BufferDataType::STD_VECTOR);
  input2Buffer->SetData(input2);

  vtkNew<vtkWebGPUComputeBuffer> outputBuffer;
  outputBuffer->SetGroup(0);
  outputBuffer->SetBinding(2);
  outputBuffer->SetMode(vtkWebGPUComputeBuffer::BufferMode::READ_WRITE_MAP_COMPUTE_STORAGE);
  outputBuffer->SetByteSize(DataSize * sizeof(float));

  vtkNew<vtkWebGPUComputePipeline> pipeline;
  vtkSmartPointer<vtkWebGPUComputePass> pass = pipeline->CreateComputePass();
  vtkNew<vtkTest::ErrorObserver> errors;
  pass->AddObserver(vtkCommand::ErrorEvent, errors);
  pass->SetSlangShaderSource(MultiplySlang);
  pass->SetShaderEntryPoint("computeFunction");
  pass->AddBuffer(input1Buffer);
  pass->AddBuffer(input2Buffer);
  const int output = pass->AddBuffer(outputBuffer);
  pass->SetWorkgroups((DataSize + 31) / 32, 1, 1);

  if (!Matches(Run(pipeline, pass, output), false) || errors->GetError())
  {
    return Fail("the Slang shader did not multiply the inputs");
  }

  pass->SetSlangShaderSource(AddSlang);
  if (!Matches(Run(pipeline, pass, output), true) || errors->GetError())
  {
    return Fail("changing the Slang source did not rebuild the shader");
  }

  pass->SetShaderSource(TestComputePassShader);
  pass->SetSlangShaderSource("this is not Slang");
  if (!Matches(Run(pipeline, pass, output), false))
  {
    return Fail("a Slang source that does not compile did not fall back to the WGSL source");
  }
  if (!errors->GetError() ||
    errors->GetErrorMessage().find("using the WGSL shader") == std::string::npos)
  {
    return Fail("a Slang source that does not compile was not reported");
  }
  return EXIT_SUCCESS;
}
