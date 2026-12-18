// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * @class   vtkOpenGLShadowMapPass
 * @brief   OpenGL implementation of vtkShadowMapPass.
 *
 * Render the opaque polygonal geometry of a scene with the exponential shadow maps that its
 * vtkOpenGLShadowMapBakerPass bakes (a technique to render hard shadows in hardware).
 * vtkShadowMapPass::New() returns this class when the OpenGL backend is in use.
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
 * vtkShadowMapPass, vtkOpenGLShadowMapBakerPass
 */

#ifndef vtkOpenGLShadowMapPass_h
#define vtkOpenGLShadowMapPass_h

#include "vtkRenderingOpenGL2Module.h" // For export macro
#include "vtkShadowMapPass.h"
#include "vtkSmartPointer.h"  // For ivars
#include "vtkTimeStamp.h"     // For ivars
#include "vtkWrappingHints.h" // For VTK_MARSHALAUTO

#include <string>        // For member variables.
#include <unordered_map> // For ivars
#include <vector>        // STL Header

VTK_ABI_NAMESPACE_BEGIN
class vtkAbstractMapper;
class vtkOpenGLRenderWindow;
class vtkOpenGLShaderHooksForwarder;
class vtkOpenGLShadowMapBakerPass;
class vtkOpenGLVertexArrayObject;
class vtkOverrideAttribute;
class vtkProp;
class vtkRenderer;
class vtkShaderProgram;

class VTKRENDERINGOPENGL2_EXPORT VTK_MARSHALAUTO vtkOpenGLShadowMapPass : public vtkShadowMapPass
{
public:
  static vtkOpenGLShadowMapPass* New();
  VTK_NEWINSTANCE
  static vtkOverrideAttribute* CreateOverrideAttributes();
  vtkTypeMacro(vtkOpenGLShadowMapPass, vtkShadowMapPass);
  void PrintSelf(ostream& os, vtkIndent indent) override;

  /**
   * Perform rendering according to a render state \p s.
   * The renderer must be a vtkOpenGLRenderer, and the ShadowMapBakerPass a
   * vtkOpenGLShadowMapBakerPass: otherwise, the pass warns once and renders its delegate without
   * shadows.
   * \pre s_exists: s!=0
   */
  void Render(const vtkRenderState* s) override;

  /**
   * get the matrices for all the
   * shadow maps.
   */
  std::vector<double> ShadowMapTransforms() override { return this->ShadowTransforms; }

  /**
   * get the texture units for the shadow maps
   * for each light. If a light does not cast a shadow
   * it is set to -1
   */
  std::vector<int> GetShadowMapTextureUnits() override { return this->ShadowTextureUnits; }

  /**
   * Get the shader code to compute light factors based
   * on a mappers vertexVC variable
   */
  std::string GetFragmentDeclaration() override { return this->FragmentDeclaration; }
  std::string GetFragmentImplementation() override { return this->FragmentImplementation; }

  ///@{
  /**
   * Number of active draw buffers, as in vtkOpenGLRenderPass.
   */
  void SetActiveDrawBuffers(unsigned int count) override;
  unsigned int GetActiveDrawBuffers() override;
  ///@}

  ///@{
  /**
   * Shader hooks, as in vtkOpenGLRenderPass. The mappers call them while the pass renders its
   * delegate. A subclass that overrides them, as it did when vtkShadowMapPass was a
   * vtkOpenGLRenderPass, calls these implementations.
   */
  bool PreReplaceShaderValues(std::string& vertexShader, std::string& geometryShader,
    std::string& fragmentShader, vtkAbstractMapper* mapper, vtkProp* prop) override;
  bool PostReplaceShaderValues(std::string& vertexShader, std::string& geometryShader,
    std::string& fragmentShader, vtkAbstractMapper* mapper, vtkProp* prop) override;
  bool SetShaderParameters(vtkShaderProgram* program, vtkAbstractMapper* mapper, vtkProp* prop,
    vtkOpenGLVertexArrayObject* VAO = nullptr) override;
  vtkMTimeType GetShaderStageMTime() override;
  ///@}

protected:
  /**
   * Default constructor. The ShadowMapBakerPass is a vtkOpenGLShadowMapBakerPass.
   */
  vtkOpenGLShadowMapPass();

  /**
   * Destructor.
   */
  ~vtkOpenGLShadowMapPass() override;

  /**
   * Check if shadow mapping is supported by the current OpenGL context.
   * \pre w_exists: w!=0
   */
  void CheckSupport(vtkOpenGLRenderWindow* w);

  vtkTimeStamp LastRenderTime;

  // to store the shader code and settings
  void BuildShaderCode();
  std::string FragmentDeclaration;
  std::string FragmentImplementation;

  std::vector<int> ShadowTextureUnits;
  std::vector<double> ShadowTransforms;
  std::vector<float> ShadowAttenuation;
  std::vector<int> ShadowParallel;

private:
  vtkOpenGLShadowMapPass(const vtkOpenGLShadowMapPass&) = delete;
  void operator=(const vtkOpenGLShadowMapPass&) = delete;

  static bool IsReceiver(vtkAbstractMapper* mapper, vtkProp* prop);

  /**
   * Stamps ReceiversChanged when the RECEIVER key of a prop of the renderer changed since the
   * previous frame. The mappers rebuild their shaders when the stage time of a pass changes, but
   * not when the keys of a prop do.
   */
  void UpdateReceivers(vtkRenderer* renderer);

  vtkSmartPointer<vtkOpenGLShaderHooksForwarder> ShaderHooks;
  // Whether each prop of the renderer was a receiver in the previous frame. The props are only
  // compared, never dereferenced.
  std::unordered_map<vtkProp*, bool> Receivers;
  vtkTimeStamp ReceiversChanged;
  bool WarnedAboutRenderer = false;
};

#define vtkOpenGLShadowMapPass_OVERRIDE_ATTRIBUTES                                                 \
  vtkOpenGLShadowMapPass::CreateOverrideAttributes()
VTK_ABI_NAMESPACE_END
#endif
