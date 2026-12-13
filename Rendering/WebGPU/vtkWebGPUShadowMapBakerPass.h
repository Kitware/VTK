// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * @class   vtkWebGPUShadowMapBakerPass
 * @brief   WebGPU implementation of vtkShadowMapBakerPass.
 *
 * vtkShadowMapBakerPass::New() returns this class when the WebGPU backend is in use. The WebGPU
 * renderer draws its shadow maps itself, before it records the commands of a frame, with the
 * props that cast shadows: this pass asks it to, with its Resolution. Its DelegatePass is not
 * used. The maps are depth maps filtered with a percentage closer filter, so ExponentialConstant
 * has no effect, and they are not composited: a CompositeZPass makes the pass warn once.
 *
 * @sa
 * vtkShadowMapBakerPass, vtkWebGPUShadowMapPass, vtkRenderer::SetUseShadows()
 */

#ifndef vtkWebGPUShadowMapBakerPass_h
#define vtkWebGPUShadowMapBakerPass_h

#include "vtkRenderingWebGPUModule.h" // For export macro
#include "vtkShadowMapBakerPass.h"
#include "vtkWrappingHints.h" // For VTK_MARSHALAUTO

VTK_ABI_NAMESPACE_BEGIN
class vtkOverrideAttribute;

class VTKRENDERINGWEBGPU_EXPORT VTK_MARSHALAUTO vtkWebGPUShadowMapBakerPass
  : public vtkShadowMapBakerPass
{
public:
  static vtkWebGPUShadowMapBakerPass* New();
  VTK_NEWINSTANCE
  static vtkOverrideAttribute* CreateOverrideAttributes();
  vtkTypeMacro(vtkWebGPUShadowMapBakerPass, vtkShadowMapBakerPass);
  void PrintSelf(ostream& os, vtkIndent indent) override;

  /**
   * Ask the renderer, a vtkWebGPURenderer, to draw shadow maps of Resolution texels. With another
   * renderer, the pass warns once and does nothing.
   */
  void Render(const vtkRenderState* s) override;

protected:
  vtkWebGPUShadowMapBakerPass() = default;
  ~vtkWebGPUShadowMapBakerPass() override = default;

private:
  vtkWebGPUShadowMapBakerPass(const vtkWebGPUShadowMapBakerPass&) = delete;
  void operator=(const vtkWebGPUShadowMapBakerPass&) = delete;

  bool WarnedAboutRenderer = false;
  bool WarnedAboutCompositeZPass = false;
};

#define vtkWebGPUShadowMapBakerPass_OVERRIDE_ATTRIBUTES                                            \
  vtkWebGPUShadowMapBakerPass::CreateOverrideAttributes()
VTK_ABI_NAMESPACE_END
#endif
