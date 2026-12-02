// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

/**
 * @class   vtkAnariPolyDataMapper2D
 * @brief   CPU vtkPolyDataMapper2D for the pure-ANARI render window.
 *
 * Rasterizes 2D polydata (vertices, lines, polygons and triangle strips,
 * colored by scalars or the actor's property, and textured by the bound
 * vtkAnariTexture) into the CPU color buffer of a vtkAnariRenderWindow, after
 * the ANARI device has rendered the 3D scene, following OpenGL's rules for
 * rendering without multisampling. This lets 2D props such as vtkScalarBarActor and
 * vtkTextActor draw themselves with their own layout code.
 *
 * Selected through the object factory with the same attributes as
 * vtkAnariRenderWindow. Does nothing when the viewport's window is not a
 * vtkAnariRenderWindow drawing its overlays.
 */

#ifndef vtkAnariPolyDataMapper2D_h
#define vtkAnariPolyDataMapper2D_h

#include "vtkPolyDataMapper2D.h"
#include "vtkRenderingAnariCoreModule.h" // For export macro

VTK_ABI_NAMESPACE_BEGIN
class vtkOverrideAttribute;

class VTKRENDERINGANARICORE_EXPORT vtkAnariPolyDataMapper2D : public vtkPolyDataMapper2D
{
public:
  static vtkAnariPolyDataMapper2D* New();
  vtkTypeMacro(vtkAnariPolyDataMapper2D, vtkPolyDataMapper2D);
  void PrintSelf(ostream& os, vtkIndent indent) override;

  /**
   * Object factory attributes: the same as vtkAnariRenderWindow's, so this
   * override is selected exactly when the window is.
   */
  static vtkOverrideAttribute* CreateOverrideAttributes();

  /**
   * Draw the input polydata into the window's overlay canvas, clipped to the
   * viewport. Does nothing outside vtkAnariRenderWindow's overlay pass and for
   * props placed in the background.
   */
  void RenderOverlay(vtkViewport* viewport, vtkActor2D* actor) override;

protected:
  vtkAnariPolyDataMapper2D() = default;
  ~vtkAnariPolyDataMapper2D() override = default;

private:
  vtkAnariPolyDataMapper2D(const vtkAnariPolyDataMapper2D&) = delete;
  void operator=(const vtkAnariPolyDataMapper2D&) = delete;
};

#define vtkAnariPolyDataMapper2D_OVERRIDE_ATTRIBUTES                                               \
  vtkAnariPolyDataMapper2D::CreateOverrideAttributes()
VTK_ABI_NAMESPACE_END
#endif
