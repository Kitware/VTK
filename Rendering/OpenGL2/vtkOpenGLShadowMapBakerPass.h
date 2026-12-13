// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * @class   vtkOpenGLShadowMapBakerPass
 * @brief   OpenGL implementation of vtkShadowMapBakerPass.
 *
 * Bake a list of exponential shadow maps, once per light that casts shadows.
 * It works in conjunction with vtkOpenGLShadowMapPass, which uses the
 * shadow maps for rendering the opaque geometry (a technique to render hard
 * shadows in hardware). vtkShadowMapBakerPass::New() returns this class when the OpenGL backend
 * is in use.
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
 *
 * @sa
 * vtkShadowMapBakerPass, vtkOpenGLShadowMapPass
 */

#ifndef vtkOpenGLShadowMapBakerPass_h
#define vtkOpenGLShadowMapBakerPass_h

#include "vtkRenderingOpenGL2Module.h" // For export macro
#include "vtkShadowMapBakerPass.h"
#include "vtkSmartPointer.h"  // for ivars
#include "vtkWrappingHints.h" // For VTK_MARSHALAUTO

#include <string> // For std::string
#include <vector> // STL Header

VTK_ABI_NAMESPACE_BEGIN
class vtkAbstractMapper;
class vtkCamera;
class vtkLight;
class vtkOpenGLFramebufferObject;
class vtkOpenGLRenderWindow;
class vtkOpenGLShaderHooksForwarder;
class vtkOpenGLVertexArrayObject;
class vtkOverrideAttribute;
class vtkProp;
class vtkShaderProgram;
class vtkTextureObject;

class VTKRENDERINGOPENGL2_EXPORT VTK_MARSHALAUTO vtkOpenGLShadowMapBakerPass
  : public vtkShadowMapBakerPass
{
public:
  static vtkOpenGLShadowMapBakerPass* New();
  VTK_NEWINSTANCE
  static vtkOverrideAttribute* CreateOverrideAttributes();
  vtkTypeMacro(vtkOpenGLShadowMapBakerPass, vtkShadowMapBakerPass);
  void PrintSelf(ostream& os, vtkIndent indent) override;

  /**
   * Perform rendering according to a render state \p s.
   * The renderer must be a vtkOpenGLRenderer: with another one, the pass warns once and bakes
   * nothing.
   * \pre s_exists: s!=0
   */
  void Render(const vtkRenderState* s) override;

  /**
   * Release graphics resources and ask components to release their own
   * resources.
   * \pre w_exists: w!=0
   */
  void ReleaseGraphicsResources(vtkWindow* w) override;

  /**
   * Give access to the baked shadow maps.
   * Textures contain exponential depth values.
   */
  std::vector<vtkSmartPointer<vtkTextureObject>>& GetShadowMaps();

  /**
   * Give access to the cameras built from the lights.
   */
  std::vector<vtkSmartPointer<vtkCamera>>& GetLightCameras();

  ///@{
  /**
   * Number of active draw buffers, as in vtkOpenGLRenderPass.
   */
  void SetActiveDrawBuffers(unsigned int count) override;
  unsigned int GetActiveDrawBuffers() override;
  ///@}
  ///@{
  /**
   * Shader hooks, as in vtkOpenGLRenderPass. The mappers call them while the pass bakes the maps.
   * A subclass that overrides them, as it did when vtkShadowMapBakerPass was a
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
  vtkOpenGLShadowMapBakerPass();
  ~vtkOpenGLShadowMapBakerPass() override;

  /**
   * Helper method to compute the mNearest point in a given direction.
   * To be called several times, with initialized = false the first time.
   * v: point
   * pt: origin of the direction
   * dir: direction
   */
  void PointNearFar(
    double* v, double* pt, double* dir, double& mNear, double& mFar, bool initialized);

  /**
   * Compute the min/max of the projection of a box in a given direction.
   * bb: bounding box
   * pt: origin of the direction
   * dir: direction
   */
  void BoxNearFar(double* bb, double* pt, double* dir, double& mNear, double& mFar);

  /**
   * Build a camera from spot light parameters.
   * \pre light_exists: light!=0
   * \pre lcamera_exists: lcamera!=0
   */
  void BuildCameraLight(vtkLight* light, double* boundingBox, vtkCamera* lcamera);

  /**
   * Check if shadow mapping is supported by the current OpenGL context.
   * \pre w_exists: w!=0
   */
  void CheckSupport(vtkOpenGLRenderWindow* w);

  vtkTimeStamp LastRenderTime;
  bool NeedUpdate;
  size_t CurrentLightIndex;

private:
  vtkOpenGLShadowMapBakerPass(const vtkOpenGLShadowMapBakerPass&) = delete;
  void operator=(const vtkOpenGLShadowMapBakerPass&) = delete;

  static bool IsOccluder(vtkProp* prop);

  bool GetNeedUpdate();
  void SetUpToDate();

  vtkSmartPointer<vtkOpenGLFramebufferObject> FrameBufferObject;
  std::vector<vtkSmartPointer<vtkTextureObject>> ShadowMaps;
  std::vector<vtkSmartPointer<vtkCamera>> LightCameras;
  vtkSmartPointer<vtkOpenGLShaderHooksForwarder> ShaderHooks;
  bool WarnedAboutRenderer = false;
};

#define vtkOpenGLShadowMapBakerPass_OVERRIDE_ATTRIBUTES                                            \
  vtkOpenGLShadowMapBakerPass::CreateOverrideAttributes()
VTK_ABI_NAMESPACE_END
#endif
