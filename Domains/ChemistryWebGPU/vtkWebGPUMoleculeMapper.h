// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * @class   vtkWebGPUMoleculeMapper
 * @brief   draw the atoms and bonds of a molecule as ray-cast impostors with WebGPU
 *
 * vtkWebGPUMoleculeMapper overrides vtkMoleculeMapper when the WebGPU rendering backend is in
 * use. It draws every atom as a sphere and every bond as a cylinder that are exact at each
 * pixel, whatever the zoom: a fragment shader intersects the view ray with the sphere or the
 * cylinder, and writes the color and the depth of the point it hits. The rays are those of the
 * camera's projection, parallel or perspective, with or without a view shear.
 *
 * The atoms are one instanced draw call and the bonds are another. There are no vertex buffers:
 * the vertex shader reads the positions of the atoms, their radii and colors, and the atoms each
 * bond joins from storage buffers, and places a small proxy that covers the sphere or cylinder on
 * screen. The mapper uploads the positions as the molecule stores them, and nothing is expanded
 * per vertex on the CPU. The radius scale, the bond radius, the single colors, and the material
 * and the matrix of the actor live in one small uniform block, so changing any of them writes
 * that block and leaves the buffers alone. When the molecule changes, each buffer is written again
 * only if its content differs, so the frames of a trajectory upload positions and nothing else.
 * A bond colored by its two atoms is one cylinder that changes color half way, and the part of a
 * bond that opaque atoms hide is not drawn at all.
 *
 * The shaders are written in Slang on top of SlangKit's surface shading, so the actor's
 * vtkWebGPUShaderProperty can replace the material, the lighting model and the shader hooks of
 * the molecule as it does for a surface. The vertex modifier and the vertex and position hooks
 * see each atom as a point of the molecule: the atom is drawn around where they leave that
 * point, with the radius it has, and the bonds follow the atoms they move. A clip hook is asked
 * about the near and the far side of an atom or a bond one by one, so the far side shows where
 * the hook turns the near side down.
 *
 * With vtkRenderer::UseShadows the atoms and bonds cast shadows and receive them as surfaces do.
 * The shaders take the view from the bind group of the renderer, so the renderer draws the
 * molecule into the shadow map of a light by ray casting it from that light. A translucent
 * molecule casts no shadow.
 *
 * A translucent molecule is drawn through the renderer's order independent transparency. Each
 * atom and bond is then a shell whose far side shows through its near side. The property of the
 * actor may cull the near sides, the far sides or both, as it culls the faces of a surface. A
 * lookup table or bond colors with opacity below one make the molecule translucent just as the
 * opacity of the actor does.
 *
 * The hardware selector reports the id of an atom for an atom and the number of atoms plus the
 * id of a bond for a bond, which GetSelectedAtomsAndBonds() separates. Ghost atoms are not drawn
 * and keep their ids.
 *
 * The lattice is drawn as lines by the superclass's mapper. It is left out of a selection,
 * where its points and cells would be taken for atoms and bonds.
 *
 * @par Differences from the glyphs of vtkMoleculeMapper
 * The transform of the actor applies to the radii as it does to the positions, so a scaled
 * actor draws a scaled molecule. The scale is taken as uniform: atoms stay spheres. AtomColor is
 * used as it is in the SingleColor mode, whatever MapScalars says.
 *
 * @par Limits
 * The impostors need a VTK built with Slang (VTK_USE_SLANG). Without it the mapper draws the
 * glyphs of the superclass, as vtkMoleculeMapper does. With it the mapper draws those glyphs,
 * and says why in a warning, when the shader cannot be compiled, when a texture or buffer that
 * the Slang types of the shader property declare is not set, or when the device rejects a
 * pipeline. GetImpostorsActive() tells which of the two the last render used. A molecule is not
 * drawn, and the mapper says so in an error, when the atoms and the bonds that are to be drawn
 * do not fit in the buffers of the device: one storage buffer for the atoms and one for the
 * bonds, or the buffers of the glyphs, which are several times as large, when glyphs are what
 * the mapper draws.
 *
 * @sa vtkMoleculeMapper vtkOpenGLMoleculeMapper vtkWebGPUShaderProperty
 */

#ifndef vtkWebGPUMoleculeMapper_h
#define vtkWebGPUMoleculeMapper_h

#include "vtkDomainsChemistryWebGPUModule.h" // For export macro
#include "vtkMoleculeMapper.h"

#include <memory> // for std::unique_ptr

VTK_ABI_NAMESPACE_BEGIN
class vtkOverrideAttribute;

class VTKDOMAINSCHEMISTRYWEBGPU_EXPORT vtkWebGPUMoleculeMapper : public vtkMoleculeMapper
{
public:
  static vtkWebGPUMoleculeMapper* New();
  vtkTypeMacro(vtkWebGPUMoleculeMapper, vtkMoleculeMapper);
  void PrintSelf(ostream& os, vtkIndent indent) override;

  static vtkOverrideAttribute* CreateOverrideAttributes();

  ///@{
  /**
   * Reimplemented from base class
   */
  void Render(vtkRenderer* renderer, vtkActor* actor) override;
  void ReleaseGraphicsResources(vtkWindow* window) override;
  ///@}

  /**
   * The time of the mapper, or of the array or the lookup table that the bonds take their own
   * colors from when that is later. The mapper reads both, and they are often changed in place.
   */
  vtkMTimeType GetMTime() override;

  /**
   * Whether an array of colors is looked up in the lookup table or used as it is. The time of
   * the mapper moves when this changes, which that of the superclass does not.
   */
  void SetMapScalars(bool map) override;

  /**
   * Whether the scalar colors of the atoms or the bonds have an opacity below one. The opacity of
   * the actor's property is the actor's to report.
   */
  bool HasTranslucentPolygonalGeometry() override;

  /**
   * Whether the last call to Render() drew the molecule with impostors. It is false when the
   * mapper drew the glyphs of the superclass instead.
   */
  vtkGetMacro(ImpostorsActive, bool);

protected:
  vtkWebGPUMoleculeMapper();
  ~vtkWebGPUMoleculeMapper() override;

  /**
   * The glyphs of the atoms, as the superclass makes them, with the id of the atom that each
   * of them is. A selection reports those ids, which differ from the positions of the glyphs
   * when the molecule has ghost atoms.
   */
  void UpdateAtomGlyphPolyData() override;

  bool ImpostorsActive = false;

private:
  vtkWebGPUMoleculeMapper(const vtkWebGPUMoleculeMapper&) = delete;
  void operator=(const vtkWebGPUMoleculeMapper&) = delete;

  class vtkInternals;
  std::unique_ptr<vtkInternals> Internals;
};

#define vtkWebGPUMoleculeMapper_OVERRIDE_ATTRIBUTES                                                \
  vtkWebGPUMoleculeMapper::CreateOverrideAttributes()

VTK_ABI_NAMESPACE_END
#endif
