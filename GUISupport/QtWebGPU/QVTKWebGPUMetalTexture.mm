// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#include "QVTKWebGPUMetalTexture.h"

#include "vtkWebGPURenderWindow.h"

#import <CoreFoundation/CoreFoundation.h>
#import <IOSurface/IOSurface.h>
#import <Metal/Metal.h>

#if __has_feature(objc_arc)
#define QVTK_BRIDGE __bridge
#else
#define QVTK_BRIDGE
#endif

VTK_ABI_NAMESPACE_BEGIN

namespace
{
// The layout of vtkWebGPURenderWindow's color attachment, RGBA8Unorm.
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
}

//------------------------------------------------------------------------------
QVTKWebGPUMetalTexture::~QVTKWebGPUMetalTexture()
{
  this->release();
}

//------------------------------------------------------------------------------
bool QVTKWebGPUMetalTexture::create(
  void* metalDevice, vtkWebGPURenderWindow* renderWindow, int width, int height)
{
  this->release();
  if (metalDevice == nullptr || renderWindow == nullptr || width <= 0 || height <= 0)
  {
    return false;
  }

  IOSurfaceRef surface = CreateRGBASurface(width, height);
  if (surface == nullptr)
  {
    return false;
  }
  this->Surface = const_cast<void*>(static_cast<const void*>(surface));

  id<MTLDevice> device = (QVTK_BRIDGE id<MTLDevice>)metalDevice;
  MTLTextureDescriptor* descriptor =
    [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                       width:static_cast<NSUInteger>(width)
                                                      height:static_cast<NSUInteger>(height)
                                                   mipmapped:NO];
  descriptor.usage = MTLTextureUsageShaderRead;
  id<MTLTexture> texture = [device newTextureWithDescriptor:descriptor iosurface:surface plane:0];
  if (texture == nil)
  {
    this->release();
    return false;
  }
  this->MetalTexture = const_cast<void*>(CFBridgingRetain(texture));
#if !__has_feature(objc_arc)
  // CFBridgingRetain took a reference of its own.
  [texture release];
#endif

  if (!this->Shared->ImportIOSurface(renderWindow, this->Surface))
  {
    this->release();
    return false;
  }
  this->Width = width;
  this->Height = height;
  return true;
}

//------------------------------------------------------------------------------
void QVTKWebGPUMetalTexture::release()
{
  this->Shared->ReleaseResources();
  if (this->MetalTexture != nullptr)
  {
    CFRelease(this->MetalTexture);
    this->MetalTexture = nullptr;
  }
  if (this->Surface != nullptr)
  {
    CFRelease(this->Surface);
    this->Surface = nullptr;
  }
  this->Width = 0;
  this->Height = 0;
}

//------------------------------------------------------------------------------
bool QVTKWebGPUMetalTexture::copyFromRenderWindow()
{
  return this->Shared->CopyFromRenderWindow();
}

VTK_ABI_NAMESPACE_END
