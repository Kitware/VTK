// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// Allocates Vulkan memory as QVTKWebGPUWidget does on Linux, imports it into Dawn with
// vtkWebGPUSharedTexture::ImportOpaqueFD(), copies renders into it, and renders straight into it.
// Each copy or render must hand the memory over with a semaphore and an image layout, which OpenGL
// waits on before reading. Needs no display or OpenGL. Linux only; skipped unless Dawn runs on
// Vulkan.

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

// Check what Dawn handed the memory over with.
bool CheckHandOver(vtkWebGPUSharedTexture* shared, const char* what)
{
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

bool CopyAndCheckHandOver(vtkWebGPUSharedTexture* shared, const char* what)
{
  if (!shared->CopyFromRenderWindow())
  {
    std::cerr << what << ": the copy failed.\n";
    return false;
  }
  return CheckHandOver(shared, what);
}

bool CheckColor(vtkWebGPURenderWindow* renWin, int red, int green, int blue, const char* what)
{
  unsigned char* pixel = renWin->GetRGBACharPixelData(0, 0, 0, 0, /*front=*/1);
  const bool same = pixel[0] == red && pixel[1] == green && pixel[2] == blue;
  delete[] pixel;
  if (!same)
  {
    std::cerr << what << ": wrong color.\n";
  }
  return same;
}

// Render into two shared textures in turn, as an application does to show one while VTK renders
// the next.
bool RenderIntoSharedTextures(vtkWebGPURenderWindow* renWin, vtkRenderer* renderer,
  vtkWebGPUSharedTexture* first, vtkWebGPUSharedTexture* second)
{
  renderer->SetBackground(0.0, 1.0, 0.0);
  if (!renWin->AttachSharedTexture(first))
  {
    return false;
  }
  renWin->Render();
  if (!CheckHandOver(first, "First render"))
  {
    return false;
  }

  renderer->SetBackground(1.0, 0.0, 0.0);
  if (!renWin->AttachSharedTexture(second))
  {
    return false;
  }
  renWin->Render();
  if (!CheckHandOver(second, "Second render") || first->TakeVkSemaphoreFD() != -1 ||
    !CheckColor(renWin, 255, 0, 0, "Second texture"))
  {
    return false;
  }

  // The first texture still holds its image. A frame that is not shown leaves it alone.
  if (!renWin->AttachSharedTexture(first) || !CheckColor(renWin, 0, 255, 0, "First texture") ||
    !CheckHandOver(first, "Read back"))
  {
    return false;
  }
  renWin->SwapBuffersOff();
  renWin->Render();
  renWin->SwapBuffersOn();
  if (first->TakeVkSemaphoreFD() != -1 || !CheckColor(renWin, 255, 0, 0, "SwapBuffers off") ||
    !renWin->AttachSharedTexture(first) || !CheckColor(renWin, 0, 255, 0, "Not shown"))
  {
    std::cerr << "A frame that is not shown reached the shared texture.\n";
    return false;
  }

  // Memory released while attached must not be rendered into any more.
  second->ReleaseResources();
  first->ReleaseResources();
  renWin->Render();
  return renWin->GetAttachedSharedTexture() == nullptr && CheckColor(renWin, 255, 0, 0, "Detached");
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
  QVTKVulkan::VulkanAllocator::Image secondImage;
  const int secondMemoryFD = allocator.allocate(Width, Height, secondImage);
  if (memoryFD < 0 || secondMemoryFD < 0)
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
    renWin->SetSize(Width, Height);
    renWin->Render();

    vtkNew<vtkWebGPUSharedTexture> second;
    const bool secondImported = second->ImportOpaqueFD(renWin, &secondImage.CreateInfo,
      secondMemoryFD, secondImage.MemoryTypeIndex, secondImage.Size, /*dedicatedAllocation=*/true);
    ::close(secondMemoryFD);
    if (result == EXIT_SUCCESS &&
      (!secondImported || !RenderIntoSharedTextures(renWin, renderer, shared, second)))
    {
      std::cerr << "Failed to render into the shared textures.\n";
      result = EXIT_FAILURE;
    }
  }
  allocator.free(image);
  allocator.free(secondImage);
  return result;
}
