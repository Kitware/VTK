// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

/**
 * @class   vtkAnariTexture
 * @brief   vtkTexture for the pure-ANARI render window.
 *
 * Loads nothing into a graphics API: the ANARI scene graph and
 * vtkAnariPolyDataMapper2D read the texture's input image directly. While a
 * 2D prop renders, it binds itself in the vtkAnariRenderWindow, as an OpenGL
 * texture binds to a texture unit, so the 2D mapper samples it. It also keeps
 * the object factory from handing pure-ANARI scenes an OpenGL texture, which
 * would need an OpenGL context.
 */

#ifndef vtkAnariTexture_h
#define vtkAnariTexture_h

#include "vtkRenderingAnariCoreModule.h" // For export macro
#include "vtkTexture.h"

VTK_ABI_NAMESPACE_BEGIN
class vtkOverrideAttribute;

class VTKRENDERINGANARICORE_EXPORT vtkAnariTexture : public vtkTexture
{
public:
  static vtkAnariTexture* New();
  vtkTypeMacro(vtkAnariTexture, vtkTexture);
  void PrintSelf(ostream& os, vtkIndent indent) override;

  /**
   * Object factory attributes: the same as vtkAnariRenderWindow's, so this
   * override is selected exactly when the window is.
   */
  static vtkOverrideAttribute* CreateOverrideAttributes();

  /**
   * Bind this texture in the renderer's vtkAnariRenderWindow for
   * vtkAnariPolyDataMapper2D to sample. Nothing is uploaded anywhere.
   */
  void Load(vtkRenderer* renderer) override;

  /**
   * Unbind this texture if it is still the bound one.
   */
  void PostRender(vtkRenderer* renderer) override;

protected:
  vtkAnariTexture() = default;
  ~vtkAnariTexture() override = default;

private:
  vtkAnariTexture(const vtkAnariTexture&) = delete;
  void operator=(const vtkAnariTexture&) = delete;
};

#define vtkAnariTexture_OVERRIDE_ATTRIBUTES vtkAnariTexture::CreateOverrideAttributes()
VTK_ABI_NAMESPACE_END
#endif
