// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

/**
 * @class   vtkAnariOverlayAdapter
 * @brief   Draws 2D props into a finished pure-ANARI frame.
 *
 * vtkAnariRenderWindow renders only the 3D scene of its first renderer. After
 * the frame is copied to the CPU, this adapter draws the window's 2D content
 * into the color buffer, so readback and regression images include it:
 *
 * - 2D props (vtkActor2D and friends: vtkScalarBarActor, vtkTextActor,
 *   vtkCornerAnnotation, ...) in any renderer render themselves, as under
 *   vtkRenderer, through vtkAnariPolyDataMapper2D, which draws into the frame
 *   exposed by GetActiveCanvas(), textured by vtkAnariTexture through
 *   BindTexture().
 *
 * 3D props outside the first renderer are skipped with one trace-level
 * log message per class. Not called when vtkAnariRenderWindow::DrawOverlays
 * is off, as it should be when frames are composited across processes.
 *
 * Not used by the hybrid OpenGL ANARI pass, where OpenGL draws overlays.
 */

#ifndef vtkAnariOverlayAdapter_h
#define vtkAnariOverlayAdapter_h

#include "vtkRenderingAnariCoreModule.h" // For export macro

#include <set>    // For std::set
#include <string> // For std::string

namespace vtkAnariOverlays
{
VTK_ABI_NAMESPACE_BEGIN
class Canvas;
VTK_ABI_NAMESPACE_END
}

VTK_ABI_NAMESPACE_BEGIN
class vtkRenderWindow;
class vtkRenderer;
class vtkTexture;

class VTKRENDERINGANARICORE_NO_EXPORT vtkAnariOverlayAdapter
{
public:
  vtkAnariOverlayAdapter();

  /**
   * Draw the overlays of `window`'s renderers into `rgba`, the RGBA8 color
   * buffer (row 0 at the bottom) of the frame just rendered for the window's
   * current tile.
   */
  void Draw(vtkRenderWindow* window, unsigned char* rgba, int width, int height);

  /**
   * The canvas wrapping the frame while Draw runs, else nullptr. 2D mappers
   * draw into it.
   */
  vtkAnariOverlays::Canvas* GetActiveCanvas() const { return this->ActiveCanvas; }

  /**
   * The texture 2D mappers sample, like OpenGL's bound texture: a vtkTexture
   * binds itself while its prop renders (vtkTextActor, vtkTextMapper, ...).
   */
  void BindTexture(vtkTexture* texture) { this->BoundTexture = texture; }
  vtkTexture* GetBoundTexture() const { return this->BoundTexture; }

private:
  void DrawRenderer(vtkRenderer* renderer, bool isMain);
  void ReportSkipped(const std::string& what);

  // Whether 2D props get vtkAnariPolyDataMapper2D from the object factory.
  const bool Anari2D;
  std::set<std::string> ReportedSkips;
  vtkAnariOverlays::Canvas* ActiveCanvas = nullptr;
  vtkTexture* BoundTexture = nullptr;
};

VTK_ABI_NAMESPACE_END
#endif
// VTK-HeaderTest-Exclude: vtkAnariOverlayAdapter.h
