// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * @class   vtkOpenGLSSAOPass
 * @brief   Implement a screen-space ambient occlusion pass with OpenGL.
 *
 * The OpenGL implementation of vtkSSAOPass. The delegate renders the color, the position and the
 * normal of the fragments in view coordinates into three textures. The occlusion is then
 * computed from the positions and the normals, and multiplied with the color.
 *
 * Volumes rendered by vtkOpenGLGPUVolumeRayCastMapper write their depth where their opacity
 * reaches VolumeOpacityThreshold, so they are occluded too. Their volume property must enable
 * shading.
 *
 * @sa
 * vtkSSAOPass
 */

#ifndef vtkOpenGLSSAOPass_h
#define vtkOpenGLSSAOPass_h

#include "vtkRenderingOpenGL2Module.h" // For export macro
#include "vtkSSAOPass.h"
#include "vtkSmartPointer.h"  // For vtkSmartPointer
#include "vtkWrappingHints.h" // For VTK_MARSHALAUTO

#include <string> // For std::string

VTK_ABI_NAMESPACE_BEGIN
class vtkAbstractMapper;
class vtkMatrix4x4;
class vtkOpenGLFramebufferObject;
class vtkOpenGLQuadHelper;
class vtkOpenGLRenderWindow;
class vtkOpenGLVertexArrayObject;
class vtkOverrideAttribute;
class vtkProp;
class vtkShaderProgram;
class vtkTextureObject;

class VTKRENDERINGOPENGL2_EXPORT VTK_MARSHALAUTO vtkOpenGLSSAOPass : public vtkSSAOPass
{
public:
  static vtkOpenGLSSAOPass* New();
  VTK_NEWINSTANCE
  static vtkOverrideAttribute* CreateOverrideAttributes();
  vtkTypeMacro(vtkOpenGLSSAOPass, vtkSSAOPass);
  void PrintSelf(ostream& os, vtkIndent indent) override;

  /**
   * Perform rendering according to a render state.
   */
  void Render(const vtkRenderState* s) override;

  /**
   * Release graphics resources and ask components to release their own resources.
   */
  void ReleaseGraphicsResources(vtkWindow* w) override;

  ///@{
  /**
   * Shader hooks, as in vtkOpenGLRenderPass. The mappers call them while the delegate renders.
   * A subclass that overrides them, as it did when vtkSSAOPass was a
   * vtkOpenGLImageProcessingPass, calls these implementations.
   */
  virtual bool PreReplaceShaderValues(std::string& vertexShader, std::string& geometryShader,
    std::string& fragmentShader, vtkAbstractMapper* mapper, vtkProp* prop);
  virtual bool PostReplaceShaderValues(std::string& vertexShader, std::string& geometryShader,
    std::string& fragmentShader, vtkAbstractMapper* mapper, vtkProp* prop);
  virtual bool SetShaderParameters(vtkShaderProgram* program, vtkAbstractMapper* mapper,
    vtkProp* prop, vtkOpenGLVertexArrayObject* VAO = nullptr);
  ///@}

  /**
   * As in vtkOpenGLRenderPass: the time of the last change to the shader code these hooks
   * inject, which makes the mappers rebuild their shaders. Returns 0 by default.
   */
  virtual vtkMTimeType GetShaderStageMTime();

  ///@{
  /**
   * As in vtkOpenGLRenderPass: the number of active draw buffers the mappers write while the
   * delegate renders.
   */
  void SetActiveDrawBuffers(unsigned int count);
  unsigned int GetActiveDrawBuffers();
  ///@}

protected:
  vtkOpenGLSSAOPass();
  ~vtkOpenGLSSAOPass() override;

  /**
   * Called for each prop before the delegate renders, after the shader hooks are registered with
   * it. Adds the GLDepthMaskOverride information key to volumes, which allows them to write to
   * the depth texture by overriding the value of glDepthMask.
   */
  virtual void PreRenderProp(vtkProp* prop);
  /**
   * Called for each prop after the delegate renders. Cleans the GLDepthMaskOverride information
   * key of volumes.
   */
  virtual void PostRenderProp(vtkProp* prop);

  void InitializeGraphicsResources(vtkOpenGLRenderWindow* renWin, int w, int h);

  /**
   * Prepare `FrameBufferObject` for rendering and render the delegate into it.
   */
  void RenderDelegate(const vtkRenderState* s, int w, int h);

  ///@{
  /**
   * Post-processing rendering functions called after RenderDelegate.
   */
  void RenderSSAO(vtkOpenGLRenderWindow* renWin, vtkMatrix4x4* projection, int w, int h);
  void RenderCombine(vtkOpenGLRenderWindow* renWin);
  ///@}

  vtkTextureObject* ColorTexture = nullptr;
  vtkTextureObject* PositionTexture = nullptr;
  vtkTextureObject* NormalTexture = nullptr;
  vtkTextureObject* SSAOTexture = nullptr;
  vtkTextureObject* DepthTexture = nullptr;

  vtkOpenGLFramebufferObject* FrameBufferObject = nullptr;

  vtkOpenGLQuadHelper* SSAOQuadHelper = nullptr;
  vtkOpenGLQuadHelper* CombineQuadHelper = nullptr;

private:
  vtkOpenGLSSAOPass(const vtkOpenGLSSAOPass&) = delete;
  void operator=(const vtkOpenGLSSAOPass&) = delete;

  /**
   * The vtkOpenGLImageProcessingPass that renders the delegate and registers the shader hooks of
   * this pass with the props.
   */
  class vtkDelegateRenderer;
  vtkSmartPointer<vtkDelegateRenderer> DelegateRenderer;
};

#define vtkOpenGLSSAOPass_OVERRIDE_ATTRIBUTES vtkOpenGLSSAOPass::CreateOverrideAttributes()
VTK_ABI_NAMESPACE_END
#endif
