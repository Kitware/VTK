// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * @class   vtkWebGPUSurfaceLIC
 * @brief   Image-space line integral convolution of what Slang hooks wrote, after a render.
 *
 * Set on a vtkWebGPURenderer (SetSurfaceLIC). The surfaces to convolve are drawn through
 * Slang hooks whose `output` writes, per pixel, into the hardware selector's ids target
 * (rgba32uint) instead of selection ids:
 *
 * - x: the field's screen-space direction, two halves (f32tof16 of x, then of y << 16);
 * - y: the field's tangential magnitude (asuint), for masking where it vanishes;
 * - z: the view depth (asuint, clip w): positive on these pixels, which marks them, and
 *   compared along a streamline to stop at depth jumps;
 * - w: a noise value in [0, 1] fixed to the surface (asuint).
 *
 * Its colour target holds the surface's colour. After the scene is rendered, the window
 * runs this object's passes on those two targets, within the renderer's viewport: LIC of the noise
 * along the field (forward and backward, RK2, a Hann kernel), a contrast stretch between
 * percentiles (and a high-pass), optionally a second LIC of that (enhanced LIC) and stretch, and a
 * composite multiplying the colour by the result, on the marked pixels only (anything
 * else drawn, a widget say, is left as it is).
 *
 * The passes are Slang, compiled through SlangKit. While the ids hold LIC data, hardware
 * selection on the window does not work.
 */
#ifndef vtkWebGPUSurfaceLIC_h
#define vtkWebGPUSurfaceLIC_h

#include "vtkObject.h"
#include "vtkRenderingWebGPUModule.h" // For export macro
#include "vtkWrappingHints.h"         // For VTK_MARSHALAUTO

#include <memory> // For std::unique_ptr

VTK_ABI_NAMESPACE_BEGIN
class vtkRenderer;
class vtkWebGPURenderWindow;
class vtkWindow;

class VTKRENDERINGWEBGPU_EXPORT VTK_MARSHALAUTO vtkWebGPUSurfaceLIC : public vtkObject
{
public:
  static vtkWebGPUSurfaceLIC* New();
  vtkTypeMacro(vtkWebGPUSurfaceLIC, vtkObject);
  void PrintSelf(ostream& os, vtkIndent indent) override;

  ///@{
  /// Steps along the streamline each way (20) and their length in pixels (1).
  vtkSetClampMacro(NumberOfSteps, int, 1, 200);
  vtkGetMacro(NumberOfSteps, int);
  vtkSetClampMacro(StepSize, double, 0.05, 10.0);
  vtkGetMacro(StepSize, double);
  ///@}

  ///@{
  /// Two LIC passes with a contrast stretch and high-pass between them (on).
  vtkSetMacro(EnhancedLIC, bool);
  vtkGetMacro(EnhancedLIC, bool);
  vtkBooleanMacro(EnhancedLIC, bool);
  ///@}

  ///@{
  /// The high-pass's weight (0.6), and the fraction of pixels clipped at each end of
  /// the contrast stretch (0.01).
  vtkSetClampMacro(HighPass, double, 0.0, 4.0);
  vtkGetMacro(HighPass, double);
  vtkSetClampMacro(ContrastClip, double, 0.0, 0.45);
  vtkGetMacro(ContrastClip, double);
  ///@}

  ///@{
  /// A streamline stops where the tangential magnitude is below MinimumSpeed (1e-3), and
  /// where the view depth jumps by more than DepthJump of itself (0.05).
  vtkSetMacro(MinimumSpeed, double);
  vtkGetMacro(MinimumSpeed, double);
  vtkSetMacro(DepthJump, double);
  vtkGetMacro(DepthJump, double);
  ///@}

  ///@{
  /// The LIC's share of the composite: colour * (Floor + Gain * LIC) (0.2, 1).
  vtkSetMacro(Floor, double);
  vtkGetMacro(Floor, double);
  vtkSetMacro(Gain, double);
  vtkGetMacro(Gain, double);
  ///@}

  /// The passes' Slang source.
  static const char* GetSlangSource();

  /// Run the passes on the window's targets, within the renderer's viewport (the window
  /// calls it after a render, for each renderer that has one).
  VTK_WRAPEXCLUDE void Execute(vtkWebGPURenderWindow* window, vtkRenderer* renderer);

  void ReleaseGraphicsResources(vtkWindow* window);

protected:
  vtkWebGPUSurfaceLIC();
  ~vtkWebGPUSurfaceLIC() override;

  int NumberOfSteps = 20;
  double StepSize = 1.0;
  bool EnhancedLIC = true;
  double HighPass = 0.6;
  double ContrastClip = 0.01;
  double MinimumSpeed = 1e-3;
  double DepthJump = 0.05;
  double Floor = 0.2;
  double Gain = 1.0;

private:
  vtkWebGPUSurfaceLIC(const vtkWebGPUSurfaceLIC&) = delete;
  void operator=(const vtkWebGPUSurfaceLIC&) = delete;

  struct Internals;
  std::unique_ptr<Internals> Internal;
};

VTK_ABI_NAMESPACE_END
#endif
