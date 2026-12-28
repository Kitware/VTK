// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * @class vtkWebGPUImageProcessingStage
 * @brief The part of an image processing pass of the WebGPU backend that the renderer uses.
 *
 * A WebGPU render pipeline is created for the format of the color attachment it draws into, and
 * the renderer creates its pipelines before it records any command. So an image processing pass,
 * such as vtkWebGPUToneMappingPass, adds its stage to the renderer with
 * vtkWebGPURenderer::AddImageProcessingStage() while the renderer configures its passes. The
 * renderer then draws into the color texture of the last stage that was added. Once it has
 * recorded its commands, each stage processes its color texture into the color texture of the
 * stage added before it, and the first one into the render window, inside the viewport of the
 * renderer.
 */

#ifndef vtkWebGPUImageProcessingStage_h
#define vtkWebGPUImageProcessingStage_h

#include "Private/vtkWebGPUHandle.h" // for vtkWebGPU::Handle

#include <cstdint>          // for std::uint32_t
#include <initializer_list> // for std::initializer_list
#include <string>           // for std::string

VTK_ABI_NAMESPACE_BEGIN
class vtkWebGPURenderer;

class vtkWebGPUImageProcessingStage
{
public:
  virtual ~vtkWebGPUImageProcessingStage();

  /**
   * Get the format of the color texture that the renderer draws into.
   */
  WGPUTextureFormat GetColorTextureFormat() const { return WGPUTextureFormat_RGBA16Float; }

  /**
   * Get the color texture that the renderer draws into. It is (re)created at the size of the
   * render window of the renderer.
   */
  WGPUTextureView GetColorTextureView(vtkWebGPURenderer* renderer);

  /**
   * Process the color texture into `destination`, inside the viewport of the renderer.
   */
  virtual void Resolve(vtkWebGPURenderer* renderer, WGPUTextureView destination,
    WGPUTextureFormat destinationFormat) = 0;

  /**
   * Release the color texture. Subclasses release their own resources too.
   */
  virtual void ReleaseGraphicsResources();

protected:
  /**
   * Shader source of a `vertexMain` entry point that draws a triangle covering the viewport,
   * without any vertex buffer.
   */
  static const char* GetFullScreenTriangleSource();

  /**
   * Create a render pipeline with a `vertexMain` entry point and a fragment entry point,
   * `fragmentMain` by default, a single bind group of the given layout, one color target per
   * format and no depth. The color targets blend with the given state, if any.
   */
  static vtkWebGPU::RenderPipeline CreatePipeline(WGPUDevice device, const std::string& source,
    WGPUBindGroupLayout layout, std::initializer_list<WGPUTextureFormat> formats, const char* label,
    const char* fragmentEntryPoint = "fragmentMain", const WGPUBlendState* blend = nullptr);

  /**
   * Begin a render pass that loads and stores the given color attachments, with the viewport and
   * scissor rectangle of the renderer. The encoder is null when the viewport is empty.
   */
  static vtkWebGPU::RenderPassEncoder BeginRenderPass(vtkWebGPURenderer* renderer,
    std::initializer_list<WGPUTextureView> attachments, const char* label);

  /**
   * Size of the color texture.
   */
  std::uint32_t Width = 0;
  std::uint32_t Height = 0;

private:
  vtkWebGPU::Texture Texture;
  vtkWebGPU::TextureView View;
};

VTK_ABI_NAMESPACE_END
#endif
// VTK-HeaderTest-Exclude: vtkWebGPUImageProcessingStage.h
