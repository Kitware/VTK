// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * @class   vtkOpenGLImageProcessingPass
 * @brief   Convenient class for OpenGL post-processing passes.
 *
 * Abstract class with the methods that the OpenGL post-processing passes use to render their
 * delegate into a framebuffer object.
 *
 * @sa
 * vtkImageProcessingPass vtkGaussianBlurPass vtkSobelGradientMagnitudePass
 */

#ifndef vtkOpenGLImageProcessingPass_h
#define vtkOpenGLImageProcessingPass_h

#include "vtkImageProcessingPass.h"
#include "vtkRenderingOpenGL2Module.h" // For export macro
#include "vtkWrappingHints.h"          // For VTK_MARSHALAUTO

VTK_ABI_NAMESPACE_BEGIN
class vtkOpenGLFramebufferObject;
class vtkTextureObject;

class VTKRENDERINGOPENGL2_EXPORT VTK_MARSHALAUTO vtkOpenGLImageProcessingPass
  : public vtkImageProcessingPass
{
public:
  vtkTypeMacro(vtkOpenGLImageProcessingPass, vtkImageProcessingPass);
  void PrintSelf(ostream& os, vtkIndent indent) override;

protected:
  vtkOpenGLImageProcessingPass();
  ~vtkOpenGLImageProcessingPass() override;

  /**
   * Render delegate with a image of different dimensions than the
   * original one.
   * \pre s_exists: s!=0
   * \pre fbo_exists: fbo!=0
   * \pre fbo_has_context: fbo->GetContext()!=0
   * \pre target_exists: target!=0
   * \pre target_has_context: target->GetContext()!=0
   */
  void RenderDelegate(const vtkRenderState* s, int width, int height, int newWidth, int newHeight,
    vtkOpenGLFramebufferObject* fbo, vtkTextureObject* target);

  /**
   * Function called by RenderDelegate to prepare the color target before rendering.
   * The default implementation copies the pixel data from the render window's color target before
   * triggering the render on the delegate pass.
   */
  virtual void InitializeRenderTarget(
    vtkTextureObject* textureTarget, const vtkRenderState* states);

private:
  vtkOpenGLImageProcessingPass(const vtkOpenGLImageProcessingPass&) = delete;
  void operator=(const vtkOpenGLImageProcessingPass&) = delete;
};

VTK_ABI_NAMESPACE_END
#endif
