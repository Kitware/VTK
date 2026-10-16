// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * @class   vtkSSAAPass
 * @brief   Implement Screen Space Anti Aliasing pass.
 *
 * Render to a larger image and then sample down
 *
 * The delegate is used once.
 *
 * Its delegate is usually set to a vtkCameraPass or to a post-processing pass.
 *
 * @par Implementation:
 * As the filter is separable, it first blurs the image horizontally and then
 * vertically. This reduces the number of texture samples taken.
 *
 * @sa
 * vtkRenderPass
 */

#ifndef vtkWebGPUSSAAPass_h
#define vtkWebGPUSSAAPass_h

#include "vtkRenderingWebGPUModule.h" // For export macro
#include "vtkSSAAPass.h"
#include "vtkWrappingHints.h" // For VTK_MARSHALAUTO

#include <memory> // for unique_ptr

VTK_ABI_NAMESPACE_BEGIN
class vtkOverrideAttribute;

class VTKRENDERINGWEBGPU_EXPORT VTK_MARSHALAUTO vtkWebGPUSSAAPass : public vtkSSAAPass
{
public:
  static vtkWebGPUSSAAPass* New();
  VTK_NEWINSTANCE
  static vtkOverrideAttribute* CreateOverrideAttributes();
  vtkTypeMacro(vtkWebGPUSSAAPass, vtkSSAAPass);
  void PrintSelf(ostream& os, vtkIndent indent) override;

  /**
   * Perform rendering according to a render state \p s.
   * \pre s_exists: s!=0
   */
  void Render(const vtkRenderState* s) override;

  /**
   * Release graphics resources and ask components to release their own
   * resources.
   * \pre w_exists: w!=0
   */
  void ReleaseGraphicsResources(vtkWindow* w) override;

protected:
  /**
   * Default constructor. DelegatePass is set to NULL.
   */
  vtkWebGPUSSAAPass();

  /**
   * Destructor.
   */
  ~vtkWebGPUSSAAPass() override;

private:
  vtkWebGPUSSAAPass(const vtkWebGPUSSAAPass&) = delete;
  void operator=(const vtkWebGPUSSAAPass&) = delete;

  class vtkInternals;
  std::unique_ptr<vtkInternals> Internals;
};

#define vtkWebGPUSSAAPass_OVERRIDE_ATTRIBUTES vtkWebGPUSSAAPass::CreateOverrideAttributes()
VTK_ABI_NAMESPACE_END
#endif
