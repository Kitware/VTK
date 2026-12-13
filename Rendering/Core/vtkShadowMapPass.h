// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * @class   vtkShadowMapPass
 * @brief   Implement a shadow mapping render pass.
 *
 * Render the opaque polygonal geometry of a scene with shadow maps (a
 * technique to render hard shadows in hardware).
 *
 * The rendering backends implement this pass: vtkShadowMapPass::New() returns
 * vtkOpenGLShadowMapPass or vtkWebGPUShadowMapPass, depending on the backend in use, and its
 * ShadowMapBakerPass is the vtkShadowMapBakerPass of the same backend. A renderer with
 * vtkRenderer::SetUseShadows() draws the same shadows without a render pass.
 *
 * This pass expects an initialized depth buffer and color buffer.
 * Initialized buffers means they have been cleared with farthest z-value and
 * background color/gradient/transparent color.
 * An opaque pass may have been performed right after the initialization.
 *
 * Its delegate is usually set to a vtkOpaquePass.
 *
 * @par Implementation:
 * The first pass of the algorithm is to generate a shadow map per light
 * (depth map from the light point of view) by rendering the opaque objects
 * with the OCCLUDER property keys.
 * The second pass is to render the opaque objects with the RECEIVER keys.
 *
 * @sa
 * vtkRenderPass, vtkOpaquePass, vtkShadowMapBakerPass, vtkRenderer::SetUseShadows()
 */

#ifndef vtkShadowMapPass_h
#define vtkShadowMapPass_h

#include "vtkDeprecation.h" // For VTK_DEPRECATED_IN_9_8_0
#include "vtkRenderPass.h"
#include "vtkRenderingCoreModule.h" // For export macro
#include "vtkWrappingHints.h"       // For VTK_MARSHALAUTO

#include <string> // For std::string
#include <vector> // For std::vector

VTK_ABI_NAMESPACE_BEGIN
class vtkAbstractMapper;
class vtkOpenGLVertexArrayObject;
class vtkProp;
class vtkShaderProgram;
class vtkInformationIntegerKey;
class vtkInformationObjectBaseVectorKey;
class vtkInformationObjectBaseKey;
class vtkShadowMapBakerPass;

class VTKRENDERINGCORE_EXPORT VTK_MARSHALAUTO vtkShadowMapPass : public vtkRenderPass
{
public:
  static vtkShadowMapPass* New();
  vtkTypeMacro(vtkShadowMapPass, vtkRenderPass);
  void PrintSelf(ostream& os, vtkIndent indent) override;

  /**
   * Perform rendering according to a render state \p s.
   * The rendering backends implement it. This one draws nothing, and warns once.
   * \pre s_exists: s!=0
   */
  void Render(const vtkRenderState* s) override;

  /**
   * Release graphics resources and ask components to release their own
   * resources.
   * \pre w_exists: w!=0
   */
  void ReleaseGraphicsResources(vtkWindow* w) override;

  ///@{
  /**
   * Pass that generates the shadow maps.
   * the vtkShadowMapPass will use the Resolution ivar of
   * this pass.
   * Initial value is the vtkShadowMapBakerPass of the rendering backend.
   */
  vtkGetObjectMacro(ShadowMapBakerPass, vtkShadowMapBakerPass);
  virtual void SetShadowMapBakerPass(vtkShadowMapBakerPass* shadowMapBakerPass);
  ///@}

  ///@{
  VTK_DEPRECATED_IN_9_8_0("Useless GetDelegatePass() instead.")
  virtual vtkRenderPass* GetOpaqueSequence() { return this->GetDelegatePass(); }
  VTK_DEPRECATED_IN_9_8_0("Useless SetDelegatePass() instead.")
  virtual void SetOpaqueSequence(vtkRenderPass* opaqueSequence)
  {
    this->SetDelegatePass(opaqueSequence);
  }
  ///@}

  ///@{
  /**
   * Pass that render the lights and geometry
   * Typically a sequence pass with a light pass and opaque pass.
   */
  vtkGetObjectMacro(DelegatePass, vtkRenderPass);
  virtual void SetDelegatePass(vtkRenderPass* delegatePass);
  ///@}

  VTK_DEPRECATED_IN_9_8_0("Useless key, do not use.")
  static vtkInformationObjectBaseKey* ShadowMapPass();

  ///@{
  /**
   * OpenGL details of the shadows: the matrices and the texture units of the shadow maps, and the
   * shader code that looks them up. vtkOpenGLShadowMapPass implements them; this class returns
   * empty values.
   */
  VTK_DEPRECATED_IN_9_8_0("Use vtkOpenGLShadowMapPass::ShadowMapTransforms() instead.")
  virtual std::vector<double> ShadowMapTransforms();
  VTK_DEPRECATED_IN_9_8_0("Use vtkOpenGLShadowMapPass::GetShadowMapTextureUnits() instead.")
  virtual std::vector<int> GetShadowMapTextureUnits();
  VTK_DEPRECATED_IN_9_8_0("Use vtkOpenGLShadowMapPass::GetFragmentDeclaration() instead.")
  virtual std::string GetFragmentDeclaration();
  VTK_DEPRECATED_IN_9_8_0("Use vtkOpenGLShadowMapPass::GetFragmentImplementation() instead.")
  virtual std::string GetFragmentImplementation();
  ///@}

  /**
   * key that can be used on actors to define if they receive shadows.
   * Value is 1 if the actor receives shadows, 0 otherwise.
   * If the key is not set, the actor will receive shadows if opaque.
   * This is vtkProp::SHADOW_RECEIVER(), which every rendering backend reads.
   */
  static vtkInformationIntegerKey* RECEIVER();

  ///@{
  /**
   * Shader hooks and draw buffers of vtkOpenGLRenderPass, from which this class derived before it
   * moved to RenderingCore. The OpenGL implementation implements them; this class does nothing.
   */
  VTK_DEPRECATED_IN_9_8_0("Use the hooks of the OpenGL implementation of the pass instead.")
  VTK_WRAPEXCLUDE virtual bool PreReplaceShaderValues(std::string& vertexShader,
    std::string& geometryShader, std::string& fragmentShader, vtkAbstractMapper* mapper,
    vtkProp* prop);
  VTK_DEPRECATED_IN_9_8_0("Use the hooks of the OpenGL implementation of the pass instead.")
  VTK_WRAPEXCLUDE virtual bool PostReplaceShaderValues(std::string& vertexShader,
    std::string& geometryShader, std::string& fragmentShader, vtkAbstractMapper* mapper,
    vtkProp* prop);
  VTK_DEPRECATED_IN_9_8_0("Use the hooks of the OpenGL implementation of the pass instead.")
  VTK_WRAPEXCLUDE virtual bool SetShaderParameters(vtkShaderProgram* program,
    vtkAbstractMapper* mapper, vtkProp* prop, vtkOpenGLVertexArrayObject* VAO = nullptr);
  VTK_DEPRECATED_IN_9_8_0("Use the hooks of the OpenGL implementation of the pass instead.")
  VTK_WRAPEXCLUDE virtual vtkMTimeType GetShaderStageMTime();
  VTK_DEPRECATED_IN_9_8_0("Use the OpenGL implementation of the pass instead.")
  VTK_MARSHALEXCLUDE(VTK_MARSHAL_EXCLUDE_REASON_IS_INTERNAL)
  virtual void SetActiveDrawBuffers(unsigned int count);
  VTK_DEPRECATED_IN_9_8_0("Use the OpenGL implementation of the pass instead.")
  VTK_MARSHALEXCLUDE(VTK_MARSHAL_EXCLUDE_REASON_IS_INTERNAL)
  virtual unsigned int GetActiveDrawBuffers();
  ///@}

  /**
   * The vtkOpenGLRenderPass::RenderPasses() key, which this class had as a vtkOpenGLRenderPass.
   * Null when RenderingOpenGL2 is not loaded.
   */
  VTK_DEPRECATED_IN_9_8_0("Use vtkOpenGLRenderPass::RenderPasses() instead.")
  static vtkInformationObjectBaseVectorKey* RenderPasses();

protected:
  /**
   * Default constructor. The delegate renders the lights and the opaque geometry.
   */
  vtkShadowMapPass();

  /**
   * Destructor.
   */
  ~vtkShadowMapPass() override;

  vtkShadowMapBakerPass* ShadowMapBakerPass = nullptr;
  vtkRenderPass* DelegatePass = nullptr;

private:
  vtkShadowMapPass(const vtkShadowMapPass&) = delete;
  void operator=(const vtkShadowMapPass&) = delete;

  // VTK_DEPRECATED_IN_9_8_0 Remove with the warning in Render().
  bool WarnedAboutMissingImplementation = false; // Warn once, not on every frame
};

VTK_ABI_NAMESPACE_END
#endif
