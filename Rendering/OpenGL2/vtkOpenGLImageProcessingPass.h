// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * @class   vtkOpenGLImageProcessingPass
 * @brief   Convenient class for OpenGL post-processing passes.
 *
 * Abstract class with the methods that the OpenGL post-processing passes use to render their
 * delegate into a framebuffer object.
 *
 * It also provides the shader hooks of vtkOpenGLRenderPass. Since vtkImageProcessingPass does not
 * depend on OpenGL, this class is not a vtkOpenGLRenderPass: PreRender() registers a helper
 * vtkOpenGLRenderPass with the props instead, which forwards the hooks to this pass.
 *
 * @sa
 * vtkImageProcessingPass vtkOpenGLRenderPass vtkGaussianBlurPass vtkSobelGradientMagnitudePass
 */

#ifndef vtkOpenGLImageProcessingPass_h
#define vtkOpenGLImageProcessingPass_h

#include "vtkImageProcessingPass.h"
#include "vtkRenderingOpenGL2Module.h" // For export macro
#include "vtkWrappingHints.h"          // For VTK_MARSHALAUTO

#include <string> // For std::string

VTK_ABI_NAMESPACE_BEGIN
class vtkAbstractMapper;
class vtkOpenGLFramebufferObject;
class vtkOpenGLVertexArrayObject;
class vtkProp;
class vtkShaderProgram;
class vtkTextureObject;

class VTKRENDERINGOPENGL2_EXPORT VTK_MARSHALAUTO vtkOpenGLImageProcessingPass
  : public vtkImageProcessingPass
{
public:
  vtkTypeMacro(vtkOpenGLImageProcessingPass, vtkImageProcessingPass);
  void PrintSelf(ostream& os, vtkIndent indent) override;

  ///@{
  /**
   * Shader hooks, as in vtkOpenGLRenderPass. The mappers call them while this pass is registered
   * with the props, from PreRender() to PostRender(). The default implementations do nothing.
   */
  virtual bool PreReplaceShaderValues(std::string& vertexShader, std::string& geometryShader,
    std::string& fragmentShader, vtkAbstractMapper* mapper, vtkProp* prop);
  virtual bool PostReplaceShaderValues(std::string& vertexShader, std::string& geometryShader,
    std::string& fragmentShader, vtkAbstractMapper* mapper, vtkProp* prop);
  virtual bool SetShaderParameters(vtkShaderProgram* program, vtkAbstractMapper* mapper,
    vtkProp* prop, vtkOpenGLVertexArrayObject* VAO = nullptr);
  virtual vtkMTimeType GetShaderStageMTime();
  ///@}

  ///@{
  /**
   * Number of active draw buffers, as in vtkOpenGLRenderPass.
   */
  void SetActiveDrawBuffers(unsigned int count);
  unsigned int GetActiveDrawBuffers();
  ///@}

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

  ///@{
  /**
   * Register this pass with the props of the render state so that their mappers call its shader
   * hooks, and unregister it, as vtkOpenGLRenderPass::PreRender() and PostRender() do. They call
   * PreRenderProp() and PostRenderProp() for each prop, which add the helper render pass to the
   * vtkOpenGLRenderPass::RenderPasses() key of the prop and remove it.
   */
  void PreRender(const vtkRenderState* s);
  virtual void PreRenderProp(vtkProp* prop);
  void PostRender(const vtkRenderState* s);
  virtual void PostRenderProp(vtkProp* prop);
  ///@}

private:
  vtkOpenGLImageProcessingPass(const vtkOpenGLImageProcessingPass&) = delete;
  void operator=(const vtkOpenGLImageProcessingPass&) = delete;

  class vtkShaderHooks;
  vtkShaderHooks* ShaderHooks;
};

VTK_ABI_NAMESPACE_END
#endif
