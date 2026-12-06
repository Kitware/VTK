// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// Allocates Vulkan memory as QVTKWebGPUWidget does on Linux, imports it into Dawn with
// vtkWebGPUSharedTexture::ImportOpaqueFD(), and copies renders into it. Each copy must hand the
// memory over with a semaphore and an image layout, which OpenGL waits on before reading. Needs
// no display or OpenGL. Linux only; skipped unless Dawn runs on Vulkan.

#include "QVTKWebGPUVulkanAllocator.h"

#include "vtkNew.h"
#include "vtkObjectFactory.h"
#include "vtkTesting.h"
#include "vtkWebGPUConfiguration.h"
#include "vtkWebGPURenderWindow.h"
#include "vtkWebGPURenderer.h"
#include "vtkWebGPUSharedTexture.h"

#include <unistd.h>

#include <cstdlib>
#include <iostream>

namespace
{
constexpr int Width = 64;
constexpr int Height = 48;

// Copy the render window's image and check what Dawn hands the memory over with.
bool CopyAndCheckHandOver(vtkWebGPUSharedTexture* shared, const char* what)
{
  if (!shared->CopyFromRenderWindow())
  {
    std::cerr << what << ": the copy failed.\n";
    return false;
  }
  const int semaphore = shared->TakeVkSemaphoreFD();
  if (semaphore < 0)
  {
    std::cerr << what << ": no semaphore to wait on.\n";
    return false;
  }
  ::close(semaphore);
  if (shared->TakeVkSemaphoreFD() != -1)
  {
    std::cerr << what << ": the semaphore was handed out twice.\n";
    return false;
  }
  if (shared->GetVkImageLayout() == QVTKVulkan::VK_IMAGE_LAYOUT_UNDEFINED)
  {
    std::cerr << what << ": no image layout.\n";
    return false;
  }
  return true;
}
}

int TestQVTKWebGPUOpaqueFD(int, char*[])
{
  // The test executable links both rendering backends; the renderer's camera and the other
  // objects it creates through the object factory must be WebGPU ones, as QVTKWebGPUWidget makes
  // them.
  vtkObjectFactory::SetPreferences("RenderingBackend=WebGPU");
  vtkNew<vtkWebGPURenderWindow> renWin;
  renWin->SetSize(Width, Height);
  renWin->SetShowWindow(false);
  renWin->SetUseOffScreenBuffers(true);
  vtkNew<vtkWebGPURenderer> renderer;
  renderer->SetBackground(1.0, 0.0, 0.0);
  renWin->AddRenderer(renderer);

  vtkWebGPUSharedTexture::RequestFeatures(renWin->GetWGPUConfiguration());
  renWin->Render();
  if (!vtkWebGPUSharedTexture::IsOpaqueFDSupported(renWin))
  {
    std::cerr << "The WebGPU device cannot import opaque file descriptors; is the implementation "
                 "Dawn on Vulkan?\n";
    return VTK_SKIP_RETURN_CODE;
  }

  // Dawn runs on Vulkan, so Vulkan is there and has Dawn's physical device.
  vtkWebGPUConfiguration* configuration = renWin->GetWGPUConfiguration();
  QVTKVulkan::VulkanAllocator allocator;
  if (!allocator.createDevice(
        configuration->GetAdapterVendorID(), configuration->GetAdapterDeviceID()))
  {
    std::cerr << "Failed to create a Vulkan device on Dawn's physical device.\n";
    return EXIT_FAILURE;
  }
  QVTKVulkan::VulkanAllocator::Image image;
  const int memoryFD = allocator.allocate(Width, Height, image);
  if (memoryFD < 0)
  {
    std::cerr << "Failed to allocate exportable memory.\n";
    return EXIT_FAILURE;
  }

  int result = EXIT_SUCCESS;
  {
    vtkNew<vtkWebGPUSharedTexture> shared;
    // As the widget does, which needs the image to allow rendering into it.
    shared->OpaqueOn();
    const bool imported = shared->ImportOpaqueFD(renWin, &image.CreateInfo, memoryFD,
      image.MemoryTypeIndex, image.Size, /*dedicatedAllocation=*/true);
    // The caller keeps the file descriptor; Dawn has its own.
    ::close(memoryFD);
    if (!imported || shared->GetWidth() != Width || shared->GetHeight() != Height)
    {
      std::cerr << "Failed to import the memory.\n";
      result = EXIT_FAILURE;
    }
    else if (!CopyAndCheckHandOver(shared, "First copy"))
    {
      result = EXIT_FAILURE;
    }
    else
    {
      // The second copy acquires memory that Dawn handed over.
      renderer->SetBackground(0.0, 0.0, 1.0);
      renWin->Render();
      if (!CopyAndCheckHandOver(shared, "Second copy"))
      {
        result = EXIT_FAILURE;
      }
    }

    // A render window of another size has nothing to copy into this memory.
    renWin->SetSize(Width + 2, Height);
    renWin->Render();
    if (result == EXIT_SUCCESS && shared->CopyFromRenderWindow())
    {
      std::cerr << "Copied an image into memory of a different size.\n";
      result = EXIT_FAILURE;
    }
  }
  allocator.free(image);
  return result;
}
