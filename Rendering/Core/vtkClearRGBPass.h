// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * @class   vtkClearRGBPass
 * @brief   Paint in the color buffer.
 *
 * Clear the color buffer to the specified color.
 *
 * The rendering backends provide the implementation through the object factory, so a subclass
 * derives from the class of a backend, such as vtkOpenGLClearRGBPass or vtkWebGPUClearRGBPass.
 *
 * @sa
 * vtkValuePasses
 */

#ifndef vtkClearRGBPass_h
#define vtkClearRGBPass_h

#include "vtkRenderPass.h"
#include "vtkRenderingCoreModule.h" // For export macro
#include "vtkWrappingHints.h"       // For VTK_MARSHALAUTO

VTK_ABI_NAMESPACE_BEGIN

class VTKRENDERINGCORE_EXPORT VTK_MARSHALAUTO vtkClearRGBPass : public vtkRenderPass
{
public:
  static vtkClearRGBPass* New();
  vtkTypeMacro(vtkClearRGBPass, vtkRenderPass);
  void PrintSelf(ostream& os, vtkIndent indent) override;

  /**
   * Perform rendering according to a render state s.
   * The rendering backends implement it. This class renders nothing and warns once.
   */
  void Render(const vtkRenderState* s) override;

  ///@{
  /**
   * Set/Get the background color of the rendering screen using an rgb color
   * specification.
   */
  vtkSetVector3Macro(Background, double);
  vtkGetVector3Macro(Background, double);
  ///@}

protected:
  /**
   * Default constructor.
   */
  vtkClearRGBPass();

  /**
   * Destructor.
   */
  ~vtkClearRGBPass() override;

  double Background[3];

private:
  vtkClearRGBPass(const vtkClearRGBPass&) = delete;
  void operator=(const vtkClearRGBPass&) = delete;

  // VTK_DEPRECATED_IN_9_8_0 Remove with the warning in Render().
  bool WarnedAboutMissingImplementation = false; // Warn once, not on every frame
};

VTK_ABI_NAMESPACE_END
#endif
