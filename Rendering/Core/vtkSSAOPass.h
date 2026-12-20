// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * @class   vtkSSAOPass
 * @brief   Implement a screen-space ambient occlusion pass.
 *
 * SSAO darkens some pixels to improve depth perception simulating ambient occlusion
 * in screen space.
 * For each fragment, random samples inside a hemisphere at the fragment position oriented with
 * the normal are tested against other fragments to compute an average occlusion.
 * The number of samples and the radius of the hemisphere are configurables.
 *
 * The rendering backends provide the implementation through the object factory, so a subclass
 * derives from the class of a backend, such as vtkOpenGLSSAOPass or vtkWebGPUSSAOPass.
 *
 * @sa
 * vtkRenderPass vtkRenderer::SetUseSSAO
 */

#ifndef vtkSSAOPass_h
#define vtkSSAOPass_h

#include "vtkImageProcessingPass.h"
#include "vtkRenderingCoreModule.h" // For export macro
#include "vtkWrappingHints.h"       // For VTK_MARSHALAUTO

#include <vector> // For vector

VTK_ABI_NAMESPACE_BEGIN

class VTKRENDERINGCORE_EXPORT VTK_MARSHALAUTO vtkSSAOPass : public vtkImageProcessingPass
{
public:
  static vtkSSAOPass* New();
  vtkTypeMacro(vtkSSAOPass, vtkImageProcessingPass);
  void PrintSelf(ostream& os, vtkIndent indent) override;

  /**
   * Perform rendering according to a render state.
   * The rendering backends implement it. This class renders nothing and warns once.
   */
  void Render(const vtkRenderState* s) override;

  ///@{
  /**
   * Get/Set the SSAO hemisphere radius.
   * Default is 0.5
   */
  vtkGetMacro(Radius, double);
  vtkSetMacro(Radius, double);
  ///@}

  ///@{
  /**
   * Get/Set the number of samples.
   * Default is 32
   */
  vtkGetMacro(KernelSize, unsigned int);
  vtkSetClampMacro(KernelSize, unsigned int, 1, 1000);
  ///@}

  ///@{
  /**
   * Get/Set the bias when comparing samples.
   * Default is 0.01
   */
  vtkGetMacro(Bias, double);
  vtkSetMacro(Bias, double);
  ///@}

  ///@{
  /**
   * Get/Set blurring of the ambient occlusion.
   * Blurring can help to improve the result if samples number is low.
   * Default is false
   */
  vtkGetMacro(Blur, bool);
  vtkSetMacro(Blur, bool);
  vtkBooleanMacro(Blur, bool);
  ///@}

  ///@{
  /**
   * Set the format to use for the depth texture of the OpenGL backend:
   * vtkTextureObject::Float32 (its default) and vtkTextureObject::Fixed32 are supported.
   * The WebGPU backend reads the depth buffer of the render window and ignores it.
   */
  vtkSetMacro(DepthFormat, int);
  vtkGetMacro(DepthFormat, int);
  ///@}

  ///@{
  /**
   * Get/Set the opacity threshold value used to write depth information for volumes.
   * When the opacity of the current raycast sample reaches this value, the fragment depth is
   * written to the depth buffer which results in SSAO being applied at this location.
   * Default is 0.9. The WebGPU backend does not apply SSAO to volumes and ignores it.
   */
  vtkGetMacro(VolumeOpacityThreshold, double);
  vtkSetClampMacro(VolumeOpacityThreshold, double, 0.0, 1.0);
  ///@}

  ///@{
  /**
   * Control intensity of darkening.
   * Default is 1.0. Larger value causes stronger darkening. 0 means no darkening at all.
   */
  vtkGetMacro(IntensityScale, double);
  vtkSetMacro(IntensityScale, double);
  ///@}

  ///@{
  /**
   * Control intensity of darkening.
   * Range is between 0.0 and 1.0. Default is 0.0. Larger value prevents darkening
   * lightly occluded regions, which can be particularly noticeable when IntensityScale is set to a
   * higher value.
   */
  vtkGetMacro(IntensityShift, double);
  vtkSetClampMacro(IntensityShift, double, 0.0, 1.0);
  ///@}

protected:
  vtkSSAOPass() = default;
  ~vtkSSAOPass() override = default;

  /**
   * Fill Kernel with KernelSize samples of the unit hemisphere around +z, three coordinates each,
   * more of them close to its center. The samples are the same in every backend and every run.
   */
  void ComputeKernel();

  std::vector<float> Kernel;
  unsigned int KernelSize = 32;
  double Radius = 0.5;
  double Bias = 0.01;
  bool Blur = false;

  int DepthFormat = 0;

  double VolumeOpacityThreshold = 0.9;

  double IntensityScale = 1.0;
  double IntensityShift = 0.0;

private:
  vtkSSAOPass(const vtkSSAOPass&) = delete;
  void operator=(const vtkSSAOPass&) = delete;

  // VTK_DEPRECATED_IN_9_8_0 Remove with the warning in Render().
  bool WarnedAboutMissingImplementation = false; // Warn once, not on every frame
};

VTK_ABI_NAMESPACE_END
#endif
