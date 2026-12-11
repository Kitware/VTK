// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * @class   vtkWebGPUHexagonalBokehBlurPass
 * @brief   WebGPU implementation of vtkHexagonalBokehBlurPass.
 *
 * A WebGPU render pipeline is created for the format of the color attachment it draws into, and
 * the renderer creates them before it records any command. So the renderer runs its render passes
 * once before that, and this pass then makes it draw its geometry into a 16 bit floating point
 * color texture. Once the renderer has recorded its commands, the pass blurs that texture
 * vertically and diagonally into two other textures, and combines and blurs these into the render
 * window, or into the texture of the image processing pass that contains it, in the viewport of
 * the renderer. Unlike the OpenGL implementation, this blurs everything the renderer draws, not
 * only what the delegate draws.
 *
 * @sa
 * vtkHexagonalBokehBlurPass
 */

#ifndef vtkWebGPUHexagonalBokehBlurPass_h
#define vtkWebGPUHexagonalBokehBlurPass_h

#include "vtkHexagonalBokehBlurPass.h"
#include "vtkRenderingWebGPUModule.h" // For export macro
#include "vtkWrappingHints.h"         // For VTK_MARSHALAUTO

#include <memory> // for std::unique_ptr

VTK_ABI_NAMESPACE_BEGIN
class vtkOverrideAttribute;

class VTKRENDERINGWEBGPU_EXPORT VTK_MARSHALAUTO vtkWebGPUHexagonalBokehBlurPass
  : public vtkHexagonalBokehBlurPass
{
public:
  static vtkWebGPUHexagonalBokehBlurPass* New();
  VTK_NEWINSTANCE
  static vtkOverrideAttribute* CreateOverrideAttributes();
  vtkTypeMacro(vtkWebGPUHexagonalBokehBlurPass, vtkHexagonalBokehBlurPass);
  void PrintSelf(ostream& os, vtkIndent indent) override;

  /**
   * Entry point of the rendering execution for this render pass.
   */
  void Render(const vtkRenderState* s) override;

  /**
   * Release graphics resources held by the render pass.
   */
  void ReleaseGraphicsResources(vtkWindow* w) override;

protected:
  vtkWebGPUHexagonalBokehBlurPass();
  ~vtkWebGPUHexagonalBokehBlurPass() override;

private:
  vtkWebGPUHexagonalBokehBlurPass(const vtkWebGPUHexagonalBokehBlurPass&) = delete;
  void operator=(const vtkWebGPUHexagonalBokehBlurPass&) = delete;

  class vtkInternals;
  std::unique_ptr<vtkInternals> Internals;
};

#define vtkWebGPUHexagonalBokehBlurPass_OVERRIDE_ATTRIBUTES                                        \
  vtkWebGPUHexagonalBokehBlurPass::CreateOverrideAttributes()
VTK_ABI_NAMESPACE_END
#endif
