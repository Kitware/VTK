// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * @file vtkWebGPUImplExtensions.h
 * @brief Implementation-specific WebGPU structs that upstream webgpu-headers does not declare.
 *
 * VTK compiles against the upstream webgpu-headers C API, which by design only
 * covers the standard surface. Implementations extend it through `nextInChain`
 * using `WGPUSType` values from blocks upstream reserves for them (Emscripten
 * gets 0x0004xxxx, Dawn 0x0005xxxx). The few extensions VTK uses are declared
 * here rather than by pulling in an implementation's own copy of `webgpu.h`,
 * which would redefine the whole standard API.
 *
 * Each declaration must match the implementation's exactly. Dawn's extensions
 * are in vtkWebGPUDawnExtensions.h: Dawn renumbers them between releases, so a
 * configuration with `VTK_USE_DAWN_WEBGPU` checks them against the Dawn found.
 *
 * This is a private implementation header; it is not installed.
 */

#ifndef vtkWebGPUImplExtensions_h
#define vtkWebGPUImplExtensions_h

#include "vtk_wgpu.h" // for the WebGPU C API

#ifdef __EMSCRIPTEN__
// Selects the HTML canvas a surface renders into. Provided by emdawnwebgpu.
#define VTK_WGPUSType_EmscriptenSurfaceSourceCanvasHTMLSelector ((WGPUSType)0x00040000)

typedef struct VTKWGPUEmscriptenSurfaceSourceCanvasHTMLSelector
{
  WGPUChainedStruct chain;
  WGPUStringView selector;
} VTKWGPUEmscriptenSurfaceSourceCanvasHTMLSelector;

#define VTK_WGPU_EMSCRIPTEN_SURFACE_SOURCE_CANVAS_HTML_SELECTOR_INIT                               \
  VTKWGPUEmscriptenSurfaceSourceCanvasHTMLSelector                                                 \
  {                                                                                                \
    /*.chain=*/{ /*.next=*/nullptr,                                                                \
      /*.sType=*/VTK_WGPUSType_EmscriptenSurfaceSourceCanvasHTMLSelector },                        \
      /*.selector=*/WGPUStringView                                                                 \
    {                                                                                              \
      nullptr, WGPU_STRLEN                                                                         \
    }                                                                                              \
  }
#endif // __EMSCRIPTEN__

#if VTK_USE_DAWN_WEBGPU
#include "vtkWebGPUDawnExtensions.h" // for Dawn's extensions
#endif

#endif
// VTK-HeaderTest-Exclude: vtkWebGPUImplExtensions.h
