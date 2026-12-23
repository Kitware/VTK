// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// Copies an off-screen render into a Direct3D 11 texture shared through an NT handle, with
// vtkWebGPUSharedTexture, then reads the texture back with Direct3D 11, which sees it as another
// graphics API would. The copy keeps the alpha of the image, 0 for the renderers' backgrounds,
// unless the shared texture is made opaque. Then renders straight into the texture. Windows only.

#include "vtkNew.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkTesting.h"
#include "vtkWebGPUConfiguration.h"
#include "vtkWebGPURenderWindow.h"
#include "vtkWebGPUSharedTexture.h"
#include "vtkWebGPUSharedTextureTestHelpers.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <d3d11_1.h>
#include <dxgi1_2.h>
#include <windows.h>

#include <cstdlib>
#include <iostream>

namespace
{
constexpr int Width = 64;
constexpr int Height = 48;

template <typename T>
void ReleaseCOM(T*& object)
{
  if (object != nullptr)
  {
    object->Release();
    object = nullptr;
  }
}

// A Direct3D 11 device on the adapter with the given IDs, or nullptr.
ID3D11Device* CreateDevice(UINT vendorID, UINT deviceID, ID3D11DeviceContext** context)
{
  IDXGIFactory1* factory = nullptr;
  if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory))))
  {
    return nullptr;
  }
  ID3D11Device* device = nullptr;
  IDXGIAdapter1* adapter = nullptr;
  for (UINT i = 0; device == nullptr && factory->EnumAdapters1(i, &adapter) == S_OK; ++i)
  {
    DXGI_ADAPTER_DESC1 description = {};
    if (SUCCEEDED(adapter->GetDesc1(&description)) && description.VendorId == vendorID &&
      description.DeviceId == deviceID)
    {
      if (FAILED(D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0,
            D3D11_SDK_VERSION, &device, nullptr, context)))
      {
        device = nullptr;
      }
    }
    ReleaseCOM(adapter);
  }
  ReleaseCOM(factory);
  return device;
}

// Compare the pixel in the middle of the given row of `texture` with an RGB color and an alpha.
bool CheckRow(ID3D11Device* device, ID3D11DeviceContext* context, ID3D11Texture2D* texture, int row,
  const unsigned char expected[3], int expectedAlpha, const char* what)
{
  D3D11_TEXTURE2D_DESC description = {};
  texture->GetDesc(&description);
  description.Usage = D3D11_USAGE_STAGING;
  description.BindFlags = 0;
  description.MiscFlags = 0;
  description.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  ID3D11Texture2D* staging = nullptr;
  if (FAILED(device->CreateTexture2D(&description, nullptr, &staging)))
  {
    std::cerr << what << ": cannot create a staging texture.\n";
    return false;
  }
  context->CopyResource(staging, texture);
  D3D11_MAPPED_SUBRESOURCE mapped = {};
  if (FAILED(context->Map(staging, 0, D3D11_MAP_READ, 0, &mapped)))
  {
    ReleaseCOM(staging);
    std::cerr << what << ": cannot map the staging texture.\n";
    return false;
  }
  const unsigned char* pixel =
    static_cast<const unsigned char*>(mapped.pData) + row * mapped.RowPitch + (Width / 2) * 4;
  const unsigned char actual[4] = { pixel[0], pixel[1], pixel[2], pixel[3] };
  context->Unmap(staging, 0);
  ReleaseCOM(staging);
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

int TestWebGPUSharedTextureDXGI(int, char*[])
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
  if (!vtkWebGPUSharedTexture::IsDXGISharedHandleSupported(webgpuRenWin))
  {
    std::cerr << "The WebGPU device cannot import DXGI shared handles; is the implementation Dawn "
                 "on Direct3D?\n";
    return VTK_SKIP_RETURN_CODE;
  }

  // The texture must be on the render window's adapter.
  vtkWebGPUConfiguration* configuration = webgpuRenWin->GetWGPUConfiguration();
  ID3D11DeviceContext* context = nullptr;
  ID3D11Device* device = CreateDevice(
    configuration->GetAdapterVendorID(), configuration->GetAdapterDeviceID(), &context);
  if (device == nullptr)
  {
    std::cerr << "Failed to create a Direct3D 11 device on the render window's adapter.\n";
    return EXIT_FAILURE;
  }

  D3D11_TEXTURE2D_DESC description = {};
  description.Width = Width;
  description.Height = Height;
  description.MipLevels = 1;
  description.ArraySize = 1;
  description.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
  description.SampleDesc.Count = 1;
  description.Usage = D3D11_USAGE_DEFAULT;
  description.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
  description.MiscFlags = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;
  ID3D11Texture2D* texture = nullptr;
  IDXGIResource1* resource = nullptr;
  HANDLE handle = nullptr;
  if (FAILED(device->CreateTexture2D(&description, nullptr, &texture)) ||
    FAILED(
      texture->QueryInterface(__uuidof(IDXGIResource1), reinterpret_cast<void**>(&resource))) ||
    FAILED(resource->CreateSharedHandle(
      nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr, &handle)))
  {
    std::cerr << "Failed to create a shared Direct3D 11 texture.\n";
    ReleaseCOM(resource);
    ReleaseCOM(texture);
    ReleaseCOM(context);
    ReleaseCOM(device);
    return EXIT_FAILURE;
  }
  ReleaseCOM(resource);

  int result = EXIT_SUCCESS;
  {
    vtkNew<vtkWebGPUSharedTexture> shared;
    const unsigned char red[3] = { 255, 0, 0 };
    const unsigned char blue[3] = { 0, 0, 255 };
    if (!shared->ImportDXGISharedHandle(webgpuRenWin, handle) || shared->GetWidth() != Width ||
      shared->GetHeight() != Height)
    {
      std::cerr << "Failed to import the DXGI shared handle.\n";
      result = EXIT_FAILURE;
    }
    else if (!shared->CopyFromRenderWindow() ||
      !CheckRow(device, context, texture, Height / 4, red, 0, "Top half, first copy") ||
      !CheckRow(device, context, texture, 3 * Height / 4, blue, 0, "Bottom half, first copy"))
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
        !CheckRow(device, context, texture, Height / 4, blue, 255, "Top half, second copy") ||
        !CheckRow(device, context, texture, 3 * Height / 4, red, 255, "Bottom half, second copy"))
      {
        result = EXIT_FAILURE;
      }
    }
    if (result == EXIT_SUCCESS &&
      !TestRenderIntoSharedTexture(webgpuRenWin, top, bottom, shared,
        [&](int row, const unsigned char* color, int alpha, const char* what)
        { return CheckRow(device, context, texture, row, color, alpha, what); }))
    {
      result = EXIT_FAILURE;
    }
    // Memory imported this way has no semaphore to hand over.
    if (result == EXIT_SUCCESS && shared->TakeVkSemaphoreFD() != -1)
    {
      std::cerr << "A DXGI shared handle came with a Vulkan semaphore.\n";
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
  CloseHandle(handle);
  ReleaseCOM(texture);
  ReleaseCOM(context);
  ReleaseCOM(device);
  return result;
}
