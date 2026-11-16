// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-FileCopyrightText: Copyright 2025 F3D-APP Foundation
// SPDX-License-Identifier: BSD-3-Clause
/**
 * @class vtkOpenGLHexagonalBokehBlurPass
 * @brief OpenGL implementation of vtkHexagonalBokehBlurPass.
 *
 * The delegate is rendered into a floating point texture, which is blurred vertically and
 * diagonally into two other textures. These are then combined and blurred into the current
 * framebuffer.
 *
 * @sa
 * vtkHexagonalBokehBlurPass
 */

#ifndef vtkOpenGLHexagonalBokehBlurPass_h
#define vtkOpenGLHexagonalBokehBlurPass_h

#include "vtkHexagonalBokehBlurPass.h"
#include "vtkRenderingOpenGL2Module.h" // For export macro
#include "vtkSmartPointer.h"           // For vtkSmartPointer
#include "vtkWrappingHints.h"          // For VTK_MARSHALAUTO

#include <memory> // For std::unique_ptr

VTK_ABI_NAMESPACE_BEGIN
class vtkOpenGLFramebufferObject;
class vtkOpenGLQuadHelper;
class vtkOpenGLRenderPass;
class vtkOpenGLRenderWindow;
class vtkOverrideAttribute;
class vtkTextureObject;

class VTKRENDERINGOPENGL2_EXPORT VTK_MARSHALAUTO vtkOpenGLHexagonalBokehBlurPass
  : public vtkHexagonalBokehBlurPass
{
public:
  static vtkOpenGLHexagonalBokehBlurPass* New();
  VTK_NEWINSTANCE
  static vtkOverrideAttribute* CreateOverrideAttributes();
  vtkTypeMacro(vtkOpenGLHexagonalBokehBlurPass, vtkHexagonalBokehBlurPass);
  void PrintSelf(ostream& os, vtkIndent indent) override;

  /**
   * Entry point of the rendering execution for this render pass.
   */
  void Render(const vtkRenderState* s) override;

  /**
   * Release graphics resources held by the render pass.
   */
  void ReleaseGraphicsResources(vtkWindow* w) override;

protected:
  vtkOpenGLHexagonalBokehBlurPass();
  ~vtkOpenGLHexagonalBokehBlurPass() override;

private:
  vtkOpenGLHexagonalBokehBlurPass(const vtkOpenGLHexagonalBokehBlurPass&) = delete;
  void operator=(const vtkOpenGLHexagonalBokehBlurPass&) = delete;

  /**
   * Setup graphics resources needed in this pass.
   */
  void InitializeGraphicsResources(vtkOpenGLRenderWindow* renderWindow, int width, int height);

  /**
   * Render delegate pass.
   */
  void RenderDelegate(const vtkRenderState* s, int width, int height);

  /**
   * First pass: blur vertically and diagonally the input to produce two outputs.
   */
  void RenderDirectionalBlur(vtkOpenGLRenderWindow* renWin, int width, int height, float coc);

  /**
   * Second pass: Combine and blur the two inputs to get the final result.
   */
  void RenderRhomboidBlur(vtkOpenGLRenderWindow* renWin, int width, int height, float coc);

  /**
   * Added to the render pass keys of the props that the delegate renders, as an OpenGL render
   * pass adds itself.
   */
  vtkSmartPointer<vtkOpenGLRenderPass> PropKeysPass;

  vtkSmartPointer<vtkOpenGLFramebufferObject> FrameBufferObject;
  vtkSmartPointer<vtkTextureObject> VerticalBlurTexture;
  vtkSmartPointer<vtkTextureObject> DiagonalBlurTexture;
  vtkSmartPointer<vtkTextureObject> BackgroundTexture;

  std::unique_ptr<vtkOpenGLQuadHelper> BlurQuadHelper;
  std::unique_ptr<vtkOpenGLQuadHelper> RhomboidQuadHelper;
};

#define vtkOpenGLHexagonalBokehBlurPass_OVERRIDE_ATTRIBUTES                                        \
  vtkOpenGLHexagonalBokehBlurPass::CreateOverrideAttributes()
VTK_ABI_NAMESPACE_END

#endif // vtkOpenGLHexagonalBokehBlurPass_h
