// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * @class   vtkWebGPUShadowMapPass
 * @brief   WebGPU implementation of vtkShadowMapPass.
 *
 * vtkShadowMapPass::New() returns this class when the WebGPU backend is in use. It asks its
 * renderer, a vtkWebGPURenderer, to draw shadow maps with the Resolution of its
 * ShadowMapBakerPass, and renders its delegate: the props that receive shadows then look them up,
 * as with vtkRenderer::SetUseShadows(). The renderer draws the maps itself, so the pass works
 * whether or not its ShadowMapBakerPass is rendered too.
 *
 * @sa
 * vtkShadowMapPass, vtkWebGPUShadowMapBakerPass, vtkRenderer::SetUseShadows()
 */

#ifndef vtkWebGPUShadowMapPass_h
#define vtkWebGPUShadowMapPass_h

#include "vtkRenderingWebGPUModule.h" // For export macro
#include "vtkShadowMapPass.h"
#include "vtkWrappingHints.h" // For VTK_MARSHALAUTO

VTK_ABI_NAMESPACE_BEGIN
class vtkOverrideAttribute;

class VTKRENDERINGWEBGPU_EXPORT VTK_MARSHALAUTO vtkWebGPUShadowMapPass : public vtkShadowMapPass
{
public:
  static vtkWebGPUShadowMapPass* New();
  VTK_NEWINSTANCE
  static vtkOverrideAttribute* CreateOverrideAttributes();
  vtkTypeMacro(vtkWebGPUShadowMapPass, vtkShadowMapPass);
  void PrintSelf(ostream& os, vtkIndent indent) override;

  /**
   * Ask the renderer to draw shadow maps and render the delegate. With a renderer that is not a
   * vtkWebGPURenderer, the pass warns once and renders the delegate without shadows.
   */
  void Render(const vtkRenderState* s) override;

protected:
  /**
   * Default constructor. The ShadowMapBakerPass is a vtkWebGPUShadowMapBakerPass.
   */
  vtkWebGPUShadowMapPass();
  ~vtkWebGPUShadowMapPass() override = default;

private:
  vtkWebGPUShadowMapPass(const vtkWebGPUShadowMapPass&) = delete;
  void operator=(const vtkWebGPUShadowMapPass&) = delete;

  bool WarnedAboutRenderer = false;
};

#define vtkWebGPUShadowMapPass_OVERRIDE_ATTRIBUTES                                                 \
  vtkWebGPUShadowMapPass::CreateOverrideAttributes()
VTK_ABI_NAMESPACE_END
#endif
