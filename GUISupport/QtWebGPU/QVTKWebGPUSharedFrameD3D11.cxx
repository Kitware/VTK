// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
// The shared frame for Qt's Direct3D 11 backend: a texture created on Qt's device and shared with
// the render window's device, Direct3D 12 or 11, through an NT handle. Windows only.
#include "QVTKWebGPUSharedFrame.h"

#include "vtkNew.h"
#include "vtkWebGPUConfiguration.h"
#include "vtkWebGPURenderWindow.h"
#include "vtkWebGPUSharedTexture.h"

#include <rhi/qrhi.h>
#include <rhi/qrhi_platform.h>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <d3d11_1.h>
#include <dxgi1_2.h>
#include <windows.h>

VTK_ABI_NAMESPACE_BEGIN

namespace
{
template <typename T>
void ReleaseCOM(T*& object)
{
  if (object != nullptr)
  {
    object->Release();
    object = nullptr;
  }
}

// Whether `device` is on the adapter that `renderWindow`'s WebGPU device uses. A texture shared
// across adapters cannot be imported.
bool IsOnRenderWindowAdapter(ID3D11Device* device, vtkWebGPURenderWindow* renderWindow)
{
  vtkWebGPUConfiguration* configuration = renderWindow->GetWGPUConfiguration();
  IDXGIDevice* dxgiDevice = nullptr;
  if (configuration == nullptr ||
    FAILED(device->QueryInterface(__uuidof(IDXGIDevice), reinterpret_cast<void**>(&dxgiDevice))))
  {
    return false;
  }
  IDXGIAdapter* adapter = nullptr;
  DXGI_ADAPTER_DESC description = {};
  const bool described =
    SUCCEEDED(dxgiDevice->GetAdapter(&adapter)) && SUCCEEDED(adapter->GetDesc(&description));
  ReleaseCOM(adapter);
  ReleaseCOM(dxgiDevice);
  return described && description.VendorId == configuration->GetAdapterVendorID() &&
    description.DeviceId == configuration->GetAdapterDeviceID();
}

class D3D11SharedFrame : public QVTKWebGPUSharedFrame
{
public:
  ~D3D11SharedFrame() override { this->release(nullptr); }

  int backend() const override { return QRhi::D3D11; }

  Status copyFromRenderWindow(
    QRhi* rhi, vtkWebGPURenderWindow* renderWindow, const QSize& size) override
  {
    if (rhi->backend() != QRhi::D3D11)
    {
      return Status::Unsupported;
    }
    const auto* handles = static_cast<const QRhiD3D11NativeHandles*>(rhi->nativeHandles());
    auto* device = handles != nullptr ? static_cast<ID3D11Device*>(handles->dev) : nullptr;
    if (device == nullptr || !vtkWebGPUSharedTexture::IsDXGISharedHandleSupported(renderWindow) ||
      !IsOnRenderWindowAdapter(device, renderWindow))
    {
      return Status::Unsupported;
    }
    if (this->Handle != nullptr && this->Size == size && this->Shared->CopyFromRenderWindow())
    {
      return Status::Done;
    }
    // There is no texture of that size yet, or the render window's device changed since the
    // import. Share a new one.
    this->release(rhi);
    if (!this->createSharedTexture(device, size) ||
      !this->Shared->ImportDXGISharedHandle(renderWindow, this->Handle) ||
      !this->Shared->CopyFromRenderWindow())
    {
      this->release(rhi);
      return Status::Failed;
    }
    this->Size = size;
    return Status::Done;
  }

  Status copyToTexture(
    QRhi* rhi, QRhiCommandBuffer* cb, QRhiTexture* target, QRhiResourceUpdateBatch* batch) override
  {
    if (rhi->backend() != QRhi::D3D11)
    {
      batch->release();
      return Status::NeedsNewFrame;
    }
    const auto* handles = static_cast<const QRhiD3D11NativeHandles*>(rhi->nativeHandles());
    auto* device = handles != nullptr ? static_cast<ID3D11Device*>(handles->dev) : nullptr;
    auto* context =
      handles != nullptr ? static_cast<ID3D11DeviceContext*>(handles->context) : nullptr;
    if (device == nullptr || context == nullptr ||
      (!this->RhiTexture && !this->openOnQtDevice(rhi, device)))
    {
      batch->release();
      return Status::Failed;
    }
    batch->copyTexture(target, this->RhiTexture.get());
    cb->resourceUpdate(batch);

    // Qt's Direct3D 11 backend only flushes at the end of a frame, but the next copy from the
    // render window must not start before Qt has read the texture. beginExternal() submits the
    // copy; wait for it here.
    cb->beginExternal();
    const bool waited = this->waitForGPU(device, context);
    cb->endExternal();
    return waited ? Status::Done : Status::Failed;
  }

  void releaseQtResources(QRhi*) override
  {
    this->RhiTexture.reset();
    ReleaseCOM(this->QtTexture);
    ReleaseCOM(this->Query);
    this->QueryDevice = nullptr;
  }

  void release(QRhi* rhi) override
  {
    this->releaseQtResources(rhi);
    this->Shared->ReleaseResources();
    if (this->Handle != nullptr)
    {
      ::CloseHandle(this->Handle);
      this->Handle = nullptr;
    }
    this->Size = QSize();
  }

private:
  // Create a texture of `size` on `device`, Qt's, and an NT handle to it. Direct3D 12 opens a
  // texture created with D3D11_RESOURCE_MISC_SHARED, without a keyed mutex, with simultaneous
  // access, which Dawn requires.
  bool createSharedTexture(ID3D11Device* device, const QSize& size)
  {
    D3D11_TEXTURE2D_DESC description = {};
    description.Width = static_cast<UINT>(size.width());
    description.Height = static_cast<UINT>(size.height());
    description.MipLevels = 1;
    description.ArraySize = 1;
    description.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    description.SampleDesc.Count = 1;
    description.Usage = D3D11_USAGE_DEFAULT;
    // Render target: the render window sets the alpha to 1 with a render pass.
    description.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    description.MiscFlags = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;
    ID3D11Texture2D* texture = nullptr;
    if (FAILED(device->CreateTexture2D(&description, nullptr, &texture)))
    {
      return false;
    }
    IDXGIResource1* resource = nullptr;
    const bool shared = SUCCEEDED(texture->QueryInterface(
                          __uuidof(IDXGIResource1), reinterpret_cast<void**>(&resource))) &&
      SUCCEEDED(resource->CreateSharedHandle(
        nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr, &this->Handle));
    ReleaseCOM(resource);
    if (!shared)
    {
      ReleaseCOM(texture);
      this->Handle = nullptr;
      return false;
    }
    // Qt copies from this texture while it keeps this device; another device opens the handle.
    this->QtTexture = texture;
    this->QtTextureDevice = device;
    // The render window makes every pixel opaque, as the widget is.
    this->Shared->OpaqueOn();
    return true;
  }

  // Wrap the shared texture as seen by `device`, Qt's, in a QRhiTexture.
  bool openOnQtDevice(QRhi* rhi, ID3D11Device* device)
  {
    if (this->QtTexture != nullptr && this->QtTextureDevice != device)
    {
      ReleaseCOM(this->QtTexture);
    }
    if (this->QtTexture == nullptr)
    {
      // Qt's device changed since the texture was shared, for instance because the widget moved
      // to another top-level window. The handle keeps the memory, and its image.
      ID3D11Device1* device1 = nullptr;
      const bool opened = SUCCEEDED(device->QueryInterface(
                            __uuidof(ID3D11Device1), reinterpret_cast<void**>(&device1))) &&
        SUCCEEDED(device1->OpenSharedResource1(
          this->Handle, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&this->QtTexture)));
      ReleaseCOM(device1);
      if (!opened)
      {
        this->QtTexture = nullptr;
        return false;
      }
      this->QtTextureDevice = device;
    }
    this->RhiTexture.reset(
      rhi->newTexture(QRhiTexture::RGBA8, this->Size, 1, QRhiTexture::UsedAsTransferSource));
    if (!this->RhiTexture->createFrom(
          { static_cast<quint64>(reinterpret_cast<quintptr>(this->QtTexture)), 0 }))
    {
      this->RhiTexture.reset();
      return false;
    }
    return true;
  }

  // Wait until `context` has executed every command submitted so far.
  bool waitForGPU(ID3D11Device* device, ID3D11DeviceContext* context)
  {
    if (this->Query == nullptr || this->QueryDevice != device)
    {
      ReleaseCOM(this->Query);
      D3D11_QUERY_DESC description = {};
      description.Query = D3D11_QUERY_EVENT;
      if (FAILED(device->CreateQuery(&description, &this->Query)))
      {
        this->Query = nullptr;
        return false;
      }
      this->QueryDevice = device;
    }
    context->End(this->Query);
    context->Flush();
    BOOL done = FALSE;
    HRESULT result;
    while ((result = context->GetData(this->Query, &done, sizeof(done), 0)) == S_FALSE)
    {
      ::SwitchToThread();
    }
    return result == S_OK && done;
  }

  vtkNew<vtkWebGPUSharedTexture> Shared;
  HANDLE Handle = nullptr;
  // The shared texture on Qt's device, and that device, not referenced.
  ID3D11Texture2D* QtTexture = nullptr;
  ID3D11Device* QtTextureDevice = nullptr;
  std::unique_ptr<QRhiTexture> RhiTexture;
  ID3D11Query* Query = nullptr;
  ID3D11Device* QueryDevice = nullptr;
};
}

//------------------------------------------------------------------------------
std::unique_ptr<QVTKWebGPUSharedFrame> QVTKWebGPUCreateD3D11SharedFrame()
{
  return std::make_unique<D3D11SharedFrame>();
}

VTK_ABI_NAMESPACE_END
