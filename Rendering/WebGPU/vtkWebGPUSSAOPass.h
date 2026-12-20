// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * @class   vtkWebGPUSSAOPass
 * @brief   Implement a screen-space ambient occlusion pass with WebGPU.
 *
 * The WebGPU implementation of vtkSSAOPass. The renderer draws its frame into a color texture of
 * the pass. The pass then computes the occlusion of each pixel from the depth buffer of the
 * render window alone: it unprojects the position of the pixel in view coordinates, and
 * reconstructs its normal from the positions of its neighbors. So it occludes everything that
 * writes depth, with the hemisphere kernel, radius, bias and intensity of vtkSSAOPass, and
 * multiplies the color with the occlusion, blurred with the same 3x3 kernel as OpenGL when Blur
 * is on.
 *
 * Unlike the OpenGL implementation, it occludes everything its renderer draws, not only its
 * delegate. The reconstructed normals are those of the triangles, not the interpolated normals of
 * the mappers, and volumes, which do not write depth, are not occluded: DepthFormat and
 * VolumeOpacityThreshold are ignored. The shaders are written in Slang, and in WGSL when Slang is
 * not requested or not available.
 *
 * @sa
 * vtkSSAOPass
 */

#ifndef vtkWebGPUSSAOPass_h
#define vtkWebGPUSSAOPass_h

#include "vtkRenderingWebGPUModule.h" // For export macro
#include "vtkSSAOPass.h"
#include "vtkWrappingHints.h" // For VTK_MARSHALAUTO

#include <memory> // for std::unique_ptr

VTK_ABI_NAMESPACE_BEGIN
class vtkOverrideAttribute;

class VTKRENDERINGWEBGPU_EXPORT VTK_MARSHALAUTO vtkWebGPUSSAOPass : public vtkSSAOPass
{
public:
  static vtkWebGPUSSAOPass* New();
  VTK_NEWINSTANCE
  static vtkOverrideAttribute* CreateOverrideAttributes();
  vtkTypeMacro(vtkWebGPUSSAOPass, vtkSSAOPass);
  void PrintSelf(ostream& os, vtkIndent indent) override;

  /**
   * Perform rendering according to a render state.
   */
  void Render(const vtkRenderState* s) override;

  /**
   * Release graphics resources and ask components to release their own resources.
   */
  void ReleaseGraphicsResources(vtkWindow* w) override;

protected:
  vtkWebGPUSSAOPass();
  ~vtkWebGPUSSAOPass() override;

private:
  vtkWebGPUSSAOPass(const vtkWebGPUSSAOPass&) = delete;
  void operator=(const vtkWebGPUSSAOPass&) = delete;

  class vtkInternals;
  std::unique_ptr<vtkInternals> Internals;
};

#define vtkWebGPUSSAOPass_OVERRIDE_ATTRIBUTES vtkWebGPUSSAOPass::CreateOverrideAttributes()
VTK_ABI_NAMESPACE_END
#endif
