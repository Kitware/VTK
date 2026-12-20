// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "Private/vtkWebGPUHelpersPrivate.h"
#include "vtkActor.h"
#include "vtkCallbackCommand.h"
#include "vtkConeSource.h"
#include "vtkLogger.h"
#include "vtkNew.h"
#include "vtkPolyDataMapper.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkUnsignedCharArray.h"
#include "vtkWebGPUComputeRenderTexture.h"
#include "vtkWebGPUConfiguration.h"
#include "vtkWebGPURenderWindow.h"

#include <cstdlib>

namespace
{
bool CheckValidationScope(vtkWebGPURenderWindow* window)
{
  struct ScopeResult
  {
    bool Done = false;
    bool Valid = false;
  } result;

  WGPUPopErrorScopeCallbackInfo callback = WGPU_POP_ERROR_SCOPE_CALLBACK_INFO_INIT;
  callback.mode = WGPUCallbackMode_AllowProcessEvents;
  callback.userdata1 = &result;
  callback.callback = [](WGPUPopErrorScopeStatus status, WGPUErrorType type, WGPUStringView message,
                        void* userdata, void*)
  {
    auto& scope = *static_cast<ScopeResult*>(userdata);
    scope.Valid = status == WGPUPopErrorScopeStatus_Success && type == WGPUErrorType_NoError;
    if (!scope.Valid)
    {
      vtkLog(
        ERROR, << "WebGPU validation scope failed: " << vtkWebGPUStringViewToStdString(message));
    }
    scope.Done = true;
  };

  wgpuDevicePopErrorScope(window->GetDevice(), callback);
  while (!result.Done)
  {
    window->GetWGPUConfiguration()->ProcessEvents();
  }
  return result.Valid;
}
}

//------------------------------------------------------------------------------
int TestRenderWindowResize(int, char*[])
{
  constexpr int initialSize = 300;
  static constexpr int width = 400;
  static constexpr int height = 250;

  vtkNew<vtkRenderWindow> window;
  auto* webgpuWindow = vtkWebGPURenderWindow::SafeDownCast(window);
  if (webgpuWindow == nullptr)
  {
    vtkLog(ERROR, "This test needs the WebGPU rendering backend.");
    return EXIT_FAILURE;
  }

  window->SetSize(initialSize, initialSize);
  window->SetMultiSamples(0);
  window->SetShowWindow(false);
  window->SetUseOffScreenBuffers(true);

  vtkNew<vtkConeSource> cone;
  vtkNew<vtkPolyDataMapper> mapper;
  mapper->SetInputConnection(cone->GetOutputPort());
  vtkNew<vtkActor> actor;
  actor->SetMapper(mapper);
  vtkNew<vtkRenderer> renderer;
  renderer->SetBackground(1.0, 0.0, 0.0);
  renderer->AddActor(actor);
  window->AddRenderer(renderer);

  // The renderer starts after the render window has prepared this frame's attachments.
  bool resizeRequested = false;
  vtkNew<vtkCallbackCommand> resize;
  resize->SetClientData(&resizeRequested);
  resize->SetCallback(
    [](vtkObject* caller, unsigned long, void* clientData, void*)
    {
      auto& requested = *static_cast<bool*>(clientData);
      if (!requested)
      {
        requested = true;
        static_cast<vtkRenderer*>(caller)->GetRenderWindow()->SetSize(width, height);
      }
    });
  renderer->AddObserver(vtkCommand::StartEvent, resize);

  window->Initialize();
  if (webgpuWindow->GetDevice() == nullptr)
  {
    vtkLog(ERROR, "Failed to initialize the WebGPU device.");
    return EXIT_FAILURE;
  }

  wgpuDevicePushErrorScope(webgpuWindow->GetDevice(), WGPUErrorFilter_Validation);
  window->Render();
  const int* size = window->GetActualSize();
  const bool firstFrameKeptSize = size[0] == initialSize && size[1] == initialSize;
  window->Render();
  if (!CheckValidationScope(webgpuWindow))
  {
    return EXIT_FAILURE;
  }
  if (!resizeRequested || !firstFrameKeptSize)
  {
    vtkLog(ERROR, "The first frame should keep its original size after the resize request.");
    return EXIT_FAILURE;
  }

  size = window->GetActualSize();
  // GetPixelData takes caller-specified bounds, so also check the actual texture extent.
  auto color = webgpuWindow->AcquireFramebufferRenderTexture();
  WGPUTexture texture = color->GetWebGPUTexture();
  if (size[0] != width || size[1] != height || texture == nullptr ||
    wgpuTextureGetWidth(texture) != width || wgpuTextureGetHeight(texture) != height)
  {
    vtkLog(ERROR, "Expected a 400 by 250 framebuffer after the second render.");
    return EXIT_FAILURE;
  }

  vtkNew<vtkUnsignedCharArray> pixels;
  constexpr vtkIdType pixelCount = width * height;
  constexpr vtkIdType corner = 3 * (pixelCount - 1);
  if (window->GetPixelData(0, 0, width - 1, height - 1, 0, pixels, 0) != 3 * pixelCount ||
    pixels->GetNumberOfTuples() != pixelCount || pixels->GetNumberOfComponents() != 3 ||
    pixels->GetValue(corner) != 255 || pixels->GetValue(corner + 1) != 0 ||
    pixels->GetValue(corner + 2) != 0)
  {
    vtkLog(ERROR, "Expected a 400 by 250 RGB readback with a red corner.");
    return EXIT_FAILURE;
  }
  return EXIT_SUCCESS;
}
