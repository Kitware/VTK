// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * @class   vtkSSAAPass
 * @brief   Implement Screen Space Anti Aliasing pass.
 *
 * Render to a larger image and then sample down
 *
 * This pass expects an initialized depth buffer and color buffer.
 * Initialized buffers means they have been cleared with farthest z-value and
 * background color/gradient/transparent color.
 *
 * The delegate is used once.
 *
 * Its delegate is usually set to a vtkCameraPass or to a post-processing pass.
 *
 * @par Implementation:
 * As the filter is separable, it first blurs the image horizontally and then
 * vertically. This reduces the number of texture samples taken.
 *
 * @sa
 * vtkRenderPass
 */

#ifndef vtkOpenGLSSAAPass_h
#define vtkOpenGLSSAAPass_h

#include "vtkRenderingOpenGL2Module.h" // For export macro
#include "vtkSSAAPass.h"
#include "vtkSmartPointer.h"  // for vtkSmartPointer
#include "vtkTextureObject.h" // for depth/color format
#include "vtkWrappingHints.h" // For VTK_MARSHALAUTO

#include <memory> // for unique_ptr

VTK_ABI_NAMESPACE_BEGIN
class vtkOpenGLFramebufferObject;
class vtkOpenGLHelper;
class vtkOverrideAttribute;
class vtkRenderbuffer;

class VTKRENDERINGOPENGL2_EXPORT VTK_MARSHALAUTO vtkOpenGLSSAAPass : public vtkSSAAPass
{
public:
  static vtkOpenGLSSAAPass* New();
  VTK_NEWINSTANCE
  static vtkOverrideAttribute* CreateOverrideAttributes();
  vtkTypeMacro(vtkOpenGLSSAAPass, vtkSSAAPass);
  void PrintSelf(ostream& os, vtkIndent indent) override;

  /**
   * Perform rendering according to a render state \p s.
   * \pre s_exists: s!=0
   */
  void Render(const vtkRenderState* s) override;

  /**
   * Release graphics resources and ask components to release their own
   * resources.
   * \pre w_exists: w!=0
   */
  void ReleaseGraphicsResources(vtkWindow* w) override;

protected:
  /**
   * Default constructor. DelegatePass is set to NULL.
   */
  vtkOpenGLSSAAPass();

  /**
   * Destructor.
   */
  ~vtkOpenGLSSAAPass() override;

  /**
   * Graphics resources.
   */
  vtkSmartPointer<vtkOpenGLFramebufferObject> FrameBufferObject;
  vtkSmartPointer<vtkTextureObject> Pass1; // render target for the scene (modifiedW x modifiedH)
  vtkSmartPointer<vtkTextureObject> Pass2; // render target for the horizontal pass (W x modifiedH)
  vtkSmartPointer<vtkTextureObject> DepthTexture1; // depth target paired with Pass1
  vtkSmartPointer<vtkTextureObject> DepthTexture2; // depth target paired with Pass2

  // Structures for the various cell types we render.
  std::unique_ptr<vtkOpenGLHelper> SSAAHelper;

private:
  vtkOpenGLSSAAPass(const vtkOpenGLSSAAPass&) = delete;
  void operator=(const vtkOpenGLSSAAPass&) = delete;
};

#define vtkOpenGLSSAAPass_OVERRIDE_ATTRIBUTES vtkOpenGLSSAAPass::CreateOverrideAttributes()
VTK_ABI_NAMESPACE_END
#endif
