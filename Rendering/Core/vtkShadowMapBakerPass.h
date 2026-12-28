// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * @class   vtkShadowMapBakerPass
 * @brief   Implement a builder of shadow map pass.
 *
 * Bake a list of shadow maps, once per light that casts shadows.
 * It works in conjunction with the vtkShadowMapPass, which uses the
 * shadow maps for rendering the opaque geometry (a technique to render hard
 * shadows in hardware).
 *
 * The rendering backends implement this pass: vtkShadowMapBakerPass::New() returns
 * vtkOpenGLShadowMapBakerPass or vtkWebGPUShadowMapBakerPass, depending on the backend in use.
 * They differ in how they store and filter the maps: OpenGL bakes exponential shadow maps,
 * which ExponentialConstant tunes, and WebGPU depth maps, which it filters with a percentage
 * closer filter. The WebGPU renderer draws its maps itself, with the props that cast shadows, so
 * vtkWebGPUShadowMapBakerPass does not use its DelegatePass, nor a CompositeZPass.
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
 * vtkRenderPass, vtkOpaquePass, vtkShadowMapPass, vtkRenderer::SetUseShadows()
 */

#ifndef vtkShadowMapBakerPass_h
#define vtkShadowMapBakerPass_h

#include "vtkDeprecation.h" // For VTK_DEPRECATED_IN_9_8_0
#include "vtkRenderPass.h"
#include "vtkRenderingCoreModule.h" // For export macro
#include "vtkSmartPointer.h"        // for ivars
#include "vtkWrappingHints.h"       // For VTK_MARSHALAUTO

#include <string> // For std::string

VTK_ABI_NAMESPACE_BEGIN
class vtkAbstractMapper;
class vtkOpenGLVertexArrayObject;
class vtkProp;
class vtkShaderProgram;
class vtkInformationIntegerKey;
class vtkInformationObjectBaseVectorKey;
class vtkLight;

class VTKRENDERINGCORE_EXPORT VTK_MARSHALAUTO vtkShadowMapBakerPass : public vtkRenderPass
{
public:
  static vtkShadowMapBakerPass* New();
  vtkTypeMacro(vtkShadowMapBakerPass, vtkRenderPass);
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
   * Delegate for rendering the camera, lights, and geometry.
   * If it is NULL, nothing will be rendered and a warning will be emitted.
   * It defaults to a vtkCameraPass with a sequence of
   * vtkLightPass/vtkOpaquePass.
   */
  vtkGetObjectMacro(DelegatePass, vtkRenderPass);
  virtual void SetDelegatePass(vtkRenderPass* delegatePass);
  ///@}

  ///@{
  /**
   * Delegate for compositing of the shadow maps across processors.
   * If it is NULL, there is no z compositing.
   * It is usually set to a vtkCompositeZPass (Parallel package).
   * Initial value is a NULL pointer. The WebGPU backend does not composite its shadow maps.
   */
  vtkGetObjectMacro(CompositeZPass, vtkRenderPass);
  virtual void SetCompositeZPass(vtkRenderPass* compositeZPass);
  ///@}

  ///@{
  /**
   * Set/Get the number of pixels in each dimension of the shadow maps
   * (shadow maps are square). Initial value is 1024. The greater the better.
   * Resolution does not have to be a power-of-two value.
   */
  vtkSetMacro(Resolution, unsigned int);
  vtkGetMacro(Resolution, unsigned int);
  ///@}

  ///@{
  /**
   * Set/Get the exponential constant for the Exponential Shadow Maps. The
   * default value differs from the value recommended by the authors of the Exponential
   * Shadow Map paper, VTK uses 11.f instead of 80.f. Empirically this improves rendering
   * performance with minimal tradeoff in shadow resolution.
   *
   * The author's recommended value of 80.f represents the maximum practical value for
   * 32-bit floating point precision in the shadow map. Values that are too
   * small will lead to "light leaking" (where shadows get attenuated away from
   * the light source). Larger values will cause shadows near the light to
   * disappear.
   *
   * Only the OpenGL backend bakes exponential shadow maps. The WebGPU backend ignores it.
   */
  vtkSetMacro(ExponentialConstant, float);
  vtkGetMacro(ExponentialConstant, float);
  ///@}

  /**
   * INTERNAL USE ONLY.
   * Internally used by vtkShadowMapBakerPass and vtkShadowMapPass.
   * Tell if there is at least one shadow.
   * Initial value is false.
   */
  bool GetHasShadows();

  /**
   * Tell if the light \c l can create shadows.
   * The light has to not be a head light and to be directional or
   * positional with an angle less than 90 degrees.
   * CAST_SHADOWS key should not be different than 0 if it exists.
   * \pre l_exists: l!=0
   */
  static bool LightCreatesShadow(vtkLight* l);

  /**
   * key that can be used on actors to define if they create shadows.
   * Value is 1 if the actor casts shadows, 0 otherwise.
   * If the key is not set, the actor will cast shadows if opaque.
   * This is vtkProp::SHADOW_OCCLUDER(), which every rendering backend reads.
   */
  static vtkInformationIntegerKey* OCCLUDER();

  /**
   * key that can be used on lights to define if they cast shadows.
   * Value is 1 if the light casts shadows, 0 otherwise.
   * If the key is not set, the light will cast shadows if not headlight.
   * This is vtkLight::CAST_SHADOWS(), which every rendering backend reads.
   */
  static vtkInformationIntegerKey* CAST_SHADOWS();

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
   * Default constructor. The delegate renders the lights and the opaque geometry through a
   * camera pass.
   */
  vtkShadowMapBakerPass();

  /**
   * Destructor.
   */
  ~vtkShadowMapBakerPass() override;

  vtkSmartPointer<vtkRenderPass> DelegatePass;
  vtkSmartPointer<vtkRenderPass> CompositeZPass;
  unsigned int Resolution = 1024;
  float ExponentialConstant{ 11.0f };
  bool HasShadows = false;

private:
  vtkShadowMapBakerPass(const vtkShadowMapBakerPass&) = delete;
  void operator=(const vtkShadowMapBakerPass&) = delete;

  // VTK_DEPRECATED_IN_9_8_0 Remove with the warning in Render().
  bool WarnedAboutMissingImplementation = false; // Warn once, not on every frame
};

VTK_ABI_NAMESPACE_END
#endif
