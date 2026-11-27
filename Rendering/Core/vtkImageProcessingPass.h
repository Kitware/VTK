// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * @class   vtkImageProcessingPass
 * @brief   Base class for passes that post-process the image of a delegate pass.
 *
 * Abstract class that holds the delegate pass rendering the image to be processed. It does not
 * depend on a rendering backend, so applications can hold any post-processing pass through it.
 * The OpenGL passes derive from vtkOpenGLImageProcessingPass, which renders the delegate into a
 * framebuffer object for them.
 *
 * @sa
 * vtkOpenGLImageProcessingPass vtkCameraPass
 */

#ifndef vtkImageProcessingPass_h
#define vtkImageProcessingPass_h

#include "vtkRenderPass.h"
#include "vtkRenderingCoreModule.h" // For export macro
#include "vtkWrappingHints.h"       // For VTK_MARSHALAUTO

VTK_ABI_NAMESPACE_BEGIN
class VTKRENDERINGCORE_EXPORT VTK_MARSHALAUTO vtkImageProcessingPass : public vtkRenderPass
{
public:
  vtkTypeMacro(vtkImageProcessingPass, vtkRenderPass);
  void PrintSelf(ostream& os, vtkIndent indent) override;

  /**
   * Release graphics resources and ask components to release their own
   * resources.
   * \pre w_exists: w!=0
   */
  void ReleaseGraphicsResources(vtkWindow* w) override;

  ///@{
  /**
   * Delegate for rendering the image to be processed.
   * If it is NULL, nothing will be rendered and a warning will be emitted.
   * It is usually set to a vtkCameraPass or to a post-processing pass.
   * Initial value is a NULL pointer.
   */
  vtkGetObjectMacro(DelegatePass, vtkRenderPass);
  virtual void SetDelegatePass(vtkRenderPass* delegatePass);
  ///@}

protected:
  /**
   * Default constructor. DelegatePass is set to NULL.
   */
  vtkImageProcessingPass() = default;

  /**
   * Destructor.
   */
  ~vtkImageProcessingPass() override;

  vtkRenderPass* DelegatePass = nullptr;

private:
  vtkImageProcessingPass(const vtkImageProcessingPass&) = delete;
  void operator=(const vtkImageProcessingPass&) = delete;
};

VTK_ABI_NAMESPACE_END
#endif
