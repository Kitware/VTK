// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// Copies an off-screen render into an IOSurface with vtkWebGPUSharedTexture, then reads the
// IOSurface on the CPU, which sees it as another graphics API would. The copy keeps the alpha of
// the image, 0 for the renderers' backgrounds, unless the shared texture is made opaque. Then
// renders straight into the IOSurface.

#include "vtkNew.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkTesting.h"
#include "vtkWebGPURenderWindow.h"
#include "vtkWebGPUSharedTexture.h"
#include "vtkWebGPUSharedTextureTestHelpers.h"

#include <CoreFoundation/CoreFoundation.h>
#include <IOSurface/IOSurface.h>

#include <cstdint>
#include <cstdlib>
#include <iostream>

namespace
{
constexpr int Width = 64;
constexpr int Height = 48;

IOSurfaceRef CreateRGBASurface(int width, int height)
{
  CFMutableDictionaryRef properties = CFDictionaryCreateMutable(
    kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
  auto setInt = [properties](CFStringRef key, int value)
  {
    CFNumberRef number = CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &value);
    CFDictionarySetValue(properties, key, number);
    CFRelease(number);
  };
  setInt(kIOSurfaceWidth, width);
  setInt(kIOSurfaceHeight, height);
  setInt(kIOSurfaceBytesPerElement, 4);
  setInt(kIOSurfacePixelFormat, 0x52474241); // 'RGBA'
  IOSurfaceRef surface = IOSurfaceCreate(properties);
  CFRelease(properties);
  return surface;
}

// Compare the pixel in the middle of the given row with an RGB color and an alpha.
bool CheckRow(IOSurfaceRef surface, int row, const unsigned char expected[3], int expectedAlpha,
  const char* what)
{
  IOSurfaceLock(surface, kIOSurfaceLockReadOnly, nullptr);
  const auto* base = static_cast<const unsigned char*>(IOSurfaceGetBaseAddress(surface));
  const unsigned char* pixel = base + row * IOSurfaceGetBytesPerRow(surface) + (Width / 2) * 4;
  const unsigned char actual[4] = { pixel[0], pixel[1], pixel[2], pixel[3] };
  IOSurfaceUnlock(surface, kIOSurfaceLockReadOnly, nullptr);
  const int wanted[4] = { expected[0], expected[1], expected[2], expectedAlpha };
  for (int i = 0; i < 4; ++i)
  {
    if (std::abs(static_cast<int>(actual[i]) - wanted[i]) > 2)
    {
      std::cerr << what << ": expected " << wanted[0] << ',' << wanted[1] << ',' << wanted[2] << ','
                << wanted[3] << ", found " << int(actual[0]) << ',' << int(actual[1]) << ','
                << int(actual[2]) << ',' << int(actual[3]) << '\n';
      return false;
    }
  }
  return true;
}
}

int TestWebGPUSharedTextureIOSurface(int, char*[])
{
  vtkNew<vtkRenderWindow> renWin;
  auto* webgpuRenWin = vtkWebGPURenderWindow::SafeDownCast(renWin);
  if (webgpuRenWin == nullptr)
  {
    std::cerr << "This test needs the WebGPU rendering backend.\n";
    return EXIT_FAILURE;
  }
  renWin->SetSize(Width, Height);
  renWin->SetShowWindow(false);
  renWin->SetUseOffScreenBuffers(true);

  // Red over blue, so that a copy turned upside down shows.
  vtkNew<vtkRenderer> top;
  top->SetViewport(0.0, 0.5, 1.0, 1.0);
  top->SetBackground(1.0, 0.0, 0.0);
  renWin->AddRenderer(top);
  vtkNew<vtkRenderer> bottom;
  bottom->SetViewport(0.0, 0.0, 1.0, 0.5);
  bottom->SetBackground(0.0, 0.0, 1.0);
  renWin->AddRenderer(bottom);

  vtkWebGPUSharedTexture::RequestFeatures(webgpuRenWin->GetWGPUConfiguration());
  renWin->Render();
  if (!vtkWebGPUSharedTexture::IsIOSurfaceSupported(webgpuRenWin))
  {
    std::cerr << "The WebGPU device cannot import IOSurfaces; is the implementation Dawn?\n";
    return VTK_SKIP_RETURN_CODE;
  }

  IOSurfaceRef surface = CreateRGBASurface(Width, Height);
  if (surface == nullptr)
  {
    std::cerr << "Failed to create an IOSurface.\n";
    return EXIT_FAILURE;
  }
  int result = EXIT_SUCCESS;
  {
    vtkNew<vtkWebGPUSharedTexture> shared;
    const unsigned char red[3] = { 255, 0, 0 };
    const unsigned char blue[3] = { 0, 0, 255 };
    if (!shared->ImportIOSurface(webgpuRenWin, surface) || shared->GetWidth() != Width ||
      shared->GetHeight() != Height)
    {
      std::cerr << "Failed to import the IOSurface.\n";
      result = EXIT_FAILURE;
    }
    else if (!shared->CopyFromRenderWindow() ||
      !CheckRow(surface, Height / 4, red, 0, "Top half, first copy") ||
      !CheckRow(surface, 3 * Height / 4, blue, 0, "Bottom half, first copy"))
    {
      result = EXIT_FAILURE;
    }
    else
    {
      // A second copy writes into memory that already holds an image, this time opaque.
      top->SetBackground(0.0, 0.0, 1.0);
      bottom->SetBackground(1.0, 0.0, 0.0);
      renWin->Render();
      shared->OpaqueOn();
      if (!shared->CopyFromRenderWindow() ||
        !CheckRow(surface, Height / 4, blue, 255, "Top half, second copy") ||
        !CheckRow(surface, 3 * Height / 4, red, 255, "Bottom half, second copy"))
      {
        result = EXIT_FAILURE;
      }
    }
    if (result == EXIT_SUCCESS &&
      !TestRenderIntoSharedTexture(webgpuRenWin, top, bottom, shared,
        [surface](int row, const unsigned char* color, int alpha, const char* what)
        { return CheckRow(surface, row, color, alpha, what); }))
    {
      result = EXIT_FAILURE;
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
  CFRelease(surface);
  return result;
}
