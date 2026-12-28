// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
// The shadow maps are as large as the device allows, and released when the shadows are turned off.
// The pipelines that draw them without a fragment stage compile no fragment shader.
#include "vtkActor.h"
#include "vtkCamera.h"
#include "vtkCubeSource.h"
#include "vtkLight.h"
#include "vtkNew.h"
#include "vtkPlaneSource.h"
#include "vtkPolyDataMapper.h"
#include "vtkRenderWindow.h"
#include "vtkTesting.h"
#include "vtkWebGPURenderer.h"

#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <map>
#include <set>
#include <vector>

#ifndef __EMSCRIPTEN__
#include "Private/vtkWebGPUHelpersPrivate.h"
#include "Private/vtkWebGPUProcDispatch.h"

namespace
{
// Intercepts the device calls that size, create and release the shadow maps, and those that
// compile shader modules and create pipelines with them. The native entry points are restored
// even on an early test failure.
struct DeviceProbe
{
  explicit DeviceProbe(std::uint32_t largestTexture)
    : Original(vtkWebGPUProcs)
    , LargestTexture(largestTexture)
  {
    Active = this;
    vtkWebGPUProcs.DeviceGetLimits = GetLimits;
    vtkWebGPUProcs.DeviceCreateTexture = CreateTexture;
    vtkWebGPUProcs.TextureAddRef = AddRef;
    vtkWebGPUProcs.TextureRelease = Release;
    vtkWebGPUProcs.DeviceCreateShaderModule = CreateShaderModule;
    vtkWebGPUProcs.DeviceCreateRenderPipeline = CreateRenderPipeline;
    vtkWebGPUProcs.DeviceCreateRenderPipelineAsync = CreateRenderPipelineAsync;
    vtkWebGPUProcs.DeviceCreateComputePipeline = CreateComputePipeline;
  }
  ~DeviceProbe()
  {
    vtkWebGPUProcs.DeviceGetLimits = this->Original.DeviceGetLimits;
    vtkWebGPUProcs.DeviceCreateTexture = this->Original.DeviceCreateTexture;
    vtkWebGPUProcs.TextureAddRef = this->Original.TextureAddRef;
    vtkWebGPUProcs.TextureRelease = this->Original.TextureRelease;
    vtkWebGPUProcs.DeviceCreateShaderModule = this->Original.DeviceCreateShaderModule;
    vtkWebGPUProcs.DeviceCreateRenderPipeline = this->Original.DeviceCreateRenderPipeline;
    vtkWebGPUProcs.DeviceCreateRenderPipelineAsync = this->Original.DeviceCreateRenderPipelineAsync;
    vtkWebGPUProcs.DeviceCreateComputePipeline = this->Original.DeviceCreateComputePipeline;
    Active = nullptr;
  }
  DeviceProbe(const DeviceProbe&) = delete;
  DeviceProbe& operator=(const DeviceProbe&) = delete;

  static WGPUStatus GetLimits(WGPUDevice device, WGPULimits* limits)
  {
    const WGPUStatus status = Active->Original.DeviceGetLimits(device, limits);
    if (status == WGPUStatus_Success && limits->maxTextureDimension2D > Active->LargestTexture)
    {
      limits->maxTextureDimension2D = Active->LargestTexture;
    }
    return status;
  }
  static WGPUTexture CreateTexture(WGPUDevice device, const WGPUTextureDescriptor* descriptor)
  {
    WGPUTexture texture = Active->Original.DeviceCreateTexture(device, descriptor);
    if (vtkWebGPUStringViewToStdString(descriptor->label) == "ShadowMaps")
    {
      Active->MapSizes.push_back(descriptor->size.width);
      Active->MapReferences[texture] = 1;
    }
    return texture;
  }
  static void AddRef(WGPUTexture texture)
  {
    auto map = Active->MapReferences.find(texture);
    if (map != Active->MapReferences.end())
    {
      ++map->second;
    }
    Active->Original.TextureAddRef(texture);
  }
  static void Release(WGPUTexture texture)
  {
    auto map = Active->MapReferences.find(texture);
    if (map != Active->MapReferences.end())
    {
      --map->second;
    }
    Active->Original.TextureRelease(texture);
  }
  static WGPUShaderModule CreateShaderModule(
    WGPUDevice device, const WGPUShaderModuleDescriptor* descriptor)
  {
    WGPUShaderModule module = Active->Original.DeviceCreateShaderModule(device, descriptor);
    Active->CreatedModules.insert(module);
    return module;
  }
  static void Use(const WGPURenderPipelineDescriptor* descriptor)
  {
    Active->UsedModules.insert(descriptor->vertex.module);
    if (descriptor->fragment != nullptr)
    {
      Active->UsedModules.insert(descriptor->fragment->module);
    }
    else
    {
      ++Active->PipelinesWithoutFragmentStage;
    }
  }
  static WGPURenderPipeline CreateRenderPipeline(
    WGPUDevice device, const WGPURenderPipelineDescriptor* descriptor)
  {
    Use(descriptor);
    return Active->Original.DeviceCreateRenderPipeline(device, descriptor);
  }
  static WGPUFuture CreateRenderPipelineAsync(WGPUDevice device,
    const WGPURenderPipelineDescriptor* descriptor, WGPUCreateRenderPipelineAsyncCallbackInfo info)
  {
    Use(descriptor);
    return Active->Original.DeviceCreateRenderPipelineAsync(device, descriptor, info);
  }
  static WGPUComputePipeline CreateComputePipeline(
    WGPUDevice device, const WGPUComputePipelineDescriptor* descriptor)
  {
    Active->UsedModules.insert(descriptor->compute.module);
    return Active->Original.DeviceCreateComputePipeline(device, descriptor);
  }

  static DeviceProbe* Active;
  vtkWebGPUProcDispatch Original;
  std::uint32_t LargestTexture;
  // The width of each shadow map array that was created, and the references to each that VTK
  // still holds.
  std::vector<std::uint32_t> MapSizes;
  std::map<WGPUTexture, int> MapReferences;
  std::set<WGPUShaderModule> CreatedModules;
  std::set<WGPUShaderModule> UsedModules;
  int PipelinesWithoutFragmentStage = 0;
};
DeviceProbe* DeviceProbe::Active = nullptr;
}
#endif

int TestShadowMapResources(int, char*[])
{
#ifdef __EMSCRIPTEN__
  std::cout << "The WebGPU entry points cannot be intercepted with Emscripten; skipping.\n";
  return VTK_SKIP_RETURN_CODE;
#else
  // A plane at z = 0 and a unit cube that floats above its center, under a directional light.
  vtkNew<vtkPlaneSource> plane;
  plane->SetOrigin(-2.0, -2.0, 0.0);
  plane->SetPoint1(2.0, -2.0, 0.0);
  plane->SetPoint2(-2.0, 2.0, 0.0);
  vtkNew<vtkPolyDataMapper> planeMapper;
  planeMapper->SetInputConnection(plane->GetOutputPort());
  vtkNew<vtkActor> ground;
  ground->SetMapper(planeMapper);
  vtkNew<vtkCubeSource> cubeSource;
  cubeSource->SetCenter(0.0, 0.0, 1.0);
  vtkNew<vtkPolyDataMapper> cubeMapper;
  cubeMapper->SetInputConnection(cubeSource->GetOutputPort());
  vtkNew<vtkActor> cube;
  cube->SetMapper(cubeMapper);
  vtkNew<vtkLight> light;
  light->SetPosition(1.0, 0.0, 2.0);
  light->SetFocalPoint(0.0, 0.0, 0.0);

  vtkNew<vtkWebGPURenderer> renderer;
  renderer->AddActor(ground);
  renderer->AddActor(cube);
  renderer->AddLight(light);
  renderer->SetShadowMapResolution(1024);
  vtkNew<vtkRenderWindow> window;
  window->SetSize(200, 200);
  window->SetMultiSamples(0);
  window->AddRenderer(renderer);
  vtkCamera* camera = renderer->GetActiveCamera();
  camera->SetPosition(-6.0, 6.0, 8.0);
  camera->SetFocalPoint(0.0, 0.0, 0.0);
  camera->SetViewUp(0.0, 0.0, 1.0);
  renderer->ResetCameraClippingRange();
  // The first frame loads the entry points that the probe intercepts.
  window->Render();

  bool success = true;
  {
    DeviceProbe probe(512);
    renderer->UseShadowsOn();
    window->Render();
    if (probe.MapSizes.size() != 1 || probe.MapSizes.back() != 512)
    {
      std::cerr << "Shadow maps of 1024 texels on a device whose textures have at most 512: "
                << probe.MapSizes.size() << " maps, the last "
                << (probe.MapSizes.empty() ? 0 : probe.MapSizes.back()) << " texels wide.\n";
      success = false;
    }
    // The maps that cast no shadow have no fragment stage, and compile no fragment shader.
    if (probe.PipelinesWithoutFragmentStage == 0)
    {
      std::cerr << "No pipeline draws the shadow maps without a fragment stage.\n";
      success = false;
    }
    for (WGPUShaderModule module : probe.CreatedModules)
    {
      if (probe.UsedModules.count(module) == 0)
      {
        std::cerr << "A shader module was compiled that no pipeline uses.\n";
        success = false;
        break;
      }
    }

    renderer->UseShadowsOff();
    window->Render();
    for (const auto& map : probe.MapReferences)
    {
      if (map.second != 0)
      {
        std::cerr << "The shadow maps are kept with " << map.second
                  << " references after the shadows were turned off.\n";
        success = false;
      }
    }
    renderer->UseShadowsOn();
    window->Render();
    if (probe.MapSizes.size() != 2)
    {
      std::cerr << "The shadow maps were not created again when the shadows were turned on: "
                << probe.MapSizes.size() << " maps were created.\n";
      success = false;
    }
  }
  return success ? EXIT_SUCCESS : EXIT_FAILURE;
#endif
}
