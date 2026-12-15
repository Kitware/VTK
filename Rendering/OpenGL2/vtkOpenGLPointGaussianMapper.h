// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * @class   vtkOpenGLPointGaussianMapper
 * @brief   render points as Gaussian splats with OpenGL
 *
 * OpenGL implementation of vtkPointGaussianMapper. Each input point is rendered
 * as a splat with a Gaussian opacity profile. Splats can be isotropic or
 * anisotropic, with per-point scales, rotations, colors, and opacities.
 * Transparency and point picking are supported.
 *
 * By default, geometry shaders expand points into splats. UseInstancing draws
 * instanced quads instead, including on OpenGL ES. UseDepthSorting orders splat
 * centers back to front using compute shaders when available, with a CPU
 * fallback. Instancing with depth sorting uses CPU sorting and also works on
 * OpenGL ES and WebGL2. Both options are off by default.
 * Instancing keeps Gaussian attributes in a texture and uploads only original
 * point IDs when the draw order changes. CPU sorting uses stable radix passes
 * on full-precision depth keys and runs synchronously before drawing.
 *
 * Gaussian centers always come from the dataset points. Each selected point-data
 * array contains one tuple per point. UseKnownArrays controls automatic selection
 * of the following two layouts; it is false by default.
 *
 * @par Known arrays: raw PLY layout (UseKnownArrays = true)
 * Use the grouped numeric point arrays produced by vtkPLYReader:
 * - "scale": three logarithmic axis scales, converted to linear scales with exp().
 * - "rot": four quaternion components in WXYZ order.
 * - "opacity": one opacity logit, converted to [0, 1] with the sigmoid function
 *   and stored in the alpha of the decoded "color" array.
 * - "f_dc": three degree-zero spherical harmonic (SH) coefficients, converted
 *   to base RGB colors with 0.5 + Y_0^0 * f_dc, clamped and encoded as unsigned chars.
 * - "f_rest" (optional): 9, 24, or 45 higher-order SH components for degrees
 *   one, two, or three. Coefficients are grouped by channel: all R coefficients,
 *   followed by all G coefficients, then all B coefficients.
 *
 * These parameters follow the PLY serialization in the
 * [3D Gaussian Splatting reference
 * implementation](https://github.com/graphdeco-inria/gaussian-splatting/blob/main/scene/gaussian_model.py).
 * See vtkPLYReader's GroupNumberedProperties option for combining numbered
 * properties such as scale_0, scale_1, and scale_2 into the "scale" array.
 * Conversion uses an internal copy without modifying the input. Higher-order
 * coefficients are converted to the named RGB arrays described below.
 * The decoded copy is cached per input leaf until its modification time changes;
 * changing mapper settings does not repeat the conversion.
 *
 * @par Known arrays: decoded SPZ/SPLAT layout (UseKnownArrays = true)
 * Use the arrays produced by vtkSPZReader or vtkSplatReader:
 * - "scale": three linear Gaussian axis scales.
 * - "rotation": four decoded quaternion components in WXYZ order.
 * - "color": unsigned-char RGBA colors, with opacity in the alpha component.
 * - Optional higher-order SH arrays listed below, as produced by vtkSPZReader.
 *   SPLAT files do not contain higher-order SH coefficients.
 *
 * These decoded values are used directly. In both known layouts the mapper
 * selects anisotropic splats, direct RGBA point colors from "color", and the
 * known scale and rotation arrays automatically. Opacity always comes from the
 * "color" alpha; an input array named "opacity" is not used. Manual array selections
 * are ignored while UseKnownArrays is true, but are retained for later use.
 * Detection is per polydata leaf, so composite inputs may mix the two layouts.
 * The presence of "rot", "f_dc", or "f_rest" selects the raw PLY layout;
 * otherwise the decoded layout is expected. Missing or malformed required
 * arrays are reported as errors, and that leaf is not drawn; the other leaves
 * of a composite input still are.
 *
 * @par Manual array selection (UseKnownArrays = false, the default)
 * Supply decoded attributes and configure the mapper's array settings yourself:
 * - Enable Anisotropic and use SetScaleArray("arrayName") for three-component
 *   linear axis scales and SetRotationArray("arrayName") for WXYZ quaternions.
 * - Select RGB or RGBA point colors as the active scalars, or use
 *   SetScalarModeToUsePointFieldData() and SelectColorArray("arrayName"). Use
 *   SetColorModeToDirectScalars() to use RGB values directly.
 * - Optionally use SetOpacityArray("arrayName") for decoded opacity in [0, 1].
 *   Otherwise opacity comes from color alpha, or is 1 for RGB colors.
 * - Optionally select higher-order spherical harmonic (SH) arrays with
 *   SetSHDegree1Array("arrayName"), SetSHDegree2Array("arrayName"), and
 *   SetSHDegree3Array("arrayName"). These selections default to nullptr.
 *
 * No logarithmic scale, opacity logit, or raw SH conversion is performed in
 * manual mode. All attribute names are configurable.
 *
 * @par Higher-order spherical harmonic arrays
 * Decoded input can supply optional view-dependent colors using unsigned-char
 * arrays, one per degree, with the following names in known-array mode:
 * - Degree 1: "sh_degree_1", 9 components (3 RGB coefficients).
 * - Degree 2: "sh_degree_2", 15 components (5 RGB coefficients).
 * - Degree 3: "sh_degree_3", 21 components (7 RGB coefficients).
 * Each tuple contains consecutive RGB coefficients in increasing spherical
 * harmonic order m. For degree l, m ranges from -l to +l, identifying the
 * 2*l + 1 directional basis functions within that degree. For degree 1, the
 * tuple stores RGB for m=-1, then RGB for m=0, then RGB for m=+1.
 *
 * Values in [0, 255] encode coefficients in [-1, 1]. A degree is used only when
 * its array and all arrays from preceding degrees are present. Their evaluated
 * contributions are added to the selected RGB colors, which supply the base color.
 *
 * @sa vtkPointGaussianMapper vtkPLYReader vtkSPZReader vtkSplatReader
 */

#ifndef vtkOpenGLPointGaussianMapper_h
#define vtkOpenGLPointGaussianMapper_h

#include "vtkPointGaussianMapper.h"
#include "vtkRenderingOpenGL2Module.h" // For export macro
#include "vtkSmartPointer.h"
#include "vtkWrappingHints.h" // For VTK_MARSHALAUTO
#include <memory>             // for unique_ptr
#include <vector>             // for ivar

VTK_ABI_NAMESPACE_BEGIN
class vtkOpenGLPointGaussianMapperHelper;
class vtkOverrideAttribute;

class VTKRENDERINGOPENGL2_EXPORT VTK_MARSHALAUTO vtkOpenGLPointGaussianMapper
  : public vtkPointGaussianMapper
{
public:
  static vtkOpenGLPointGaussianMapper* New();
  VTK_NEWINSTANCE
  static vtkOverrideAttribute* CreateOverrideAttributes();
  vtkTypeMacro(vtkOpenGLPointGaussianMapper, vtkPointGaussianMapper);
  void PrintSelf(ostream& os, vtkIndent indent) override;
  void ShallowCopy(vtkAbstractMapper* mapper) override;

  ///@{
  /**
   * Automatically select Gaussian splatting arrays using either known layout:
   * - Raw PLY: scale (3 log scales), rot (4 WXYZ quaternion components),
   *   opacity (1 logit), f_dc (3 degree-zero SH coefficients), and optional
   *   f_rest (9, 24, or 45 channel-major higher-order SH components).
   *   Decode scales, opacity, and SH values in an internal copy, with opacity
   *   stored in the alpha of an RGBA color array.
   * - Decoded SPZ/SPLAT: scale (3 linear scales), rotation (4 WXYZ components),
   *   color (unsigned-char RGBA, including opacity), and optional named SH arrays.
   *   Use these values directly.
   * Presence of rot, f_dc, or f_rest selects the raw layout; otherwise expect
   * the decoded layout. Both layouts select anisotropic splats and direct point
   * colors automatically, without changing the input or manual array settings.
   * When false, select decoded arrays by hand through the usual mapper settings.
   * Default is false. See the class documentation for both layouts.
   */
  vtkSetMacro(UseKnownArrays, bool);
  vtkGetMacro(UseKnownArrays, bool);
  vtkBooleanMacro(UseKnownArrays, bool);
  ///@}

  ///@{
  /**
   * Draw splats as instanced quads instead of expanding points in a geometry
   * shader. This works on OpenGL ES and WebGL2, including with depth sorting.
   * A ScaleFactor of zero still draws ordinary points. Default is false.
   */
  virtual void SetUseInstancing(bool value);
  vtkGetMacro(UseInstancing, bool);
  vtkBooleanMacro(UseInstancing, bool);
  ///@}

  ///@{
  /**
   * Sort splat centers back to front before drawing. Instanced rendering uses
   * CPU sorting and uploads sorted point IDs, including on WebGL2.
   * Geometry-shader rendering uses compute shaders when available, with a CPU
   * fallback. Sorting is local to each composite leaf;
   * it does not interleave splats belonging to different leaves or actors.
   * To blend splats in sorted draw order, call renderer->UseOITOff() to disable
   * the renderer's default order-independent transparency and mapper->EmissiveOff()
   * to disable the mapper's default additive blending.
   * Default is false.
   */
  virtual void SetUseDepthSorting(bool value);
  vtkGetMacro(UseDepthSorting, bool);
  vtkBooleanMacro(UseDepthSorting, bool);
  ///@}

  /**
   * Release any graphics resources that are being consumed by this mapper.
   * The parameter window could be used to determine which graphic
   * resources to release.
   */
  void ReleaseGraphicsResources(vtkWindow*) override;

  /**
   * Based on emissive setting
   */
  bool HasTranslucentPolygonalGeometry() override;

  /**
   * This calls RenderPiece (in a for loop if streaming is necessary).
   */
  void Render(vtkRenderer* ren, vtkActor* act) override;

  /**
   * allows a mapper to update a selections color buffers
   * Called from a prop which in turn is called from the selector
   */
  void ProcessSelectorPixelBuffers(
    vtkHardwareSelector* sel, std::vector<unsigned int>& pixeloffsets, vtkProp* prop) override;

protected:
  vtkOpenGLPointGaussianMapper();
  ~vtkOpenGLPointGaussianMapper() override;

  void ReportReferences(vtkGarbageCollector* collector) override;

  /**
   * One rendering helper per polydata input, or per polydata leaf of a composite
   * input. Each helper sorts its own Gaussians independently; Gaussians from
   * different leaves are not combined into a global depth order.
   */
  std::vector<vtkOpenGLPointGaussianMapperHelper*> Helpers;

  virtual vtkOpenGLPointGaussianMapperHelper* CreateHelper();
  virtual void CopyMapperValuesToHelper(vtkOpenGLPointGaussianMapperHelper* helper);

  /**
   * Validate the known layout and decode raw PLY parameters into a private copy,
   * cached per input leaf until its modification time changes.
   * Return decoded input unchanged, or any input when UseKnownArrays is false.
   * A null result indicates invalid known arrays.
   */
  vtkSmartPointer<vtkPolyData> PrepareInput(vtkPolyData* input);

  vtkTimeStamp HelperUpdateTime;
  vtkTimeStamp ScaleTableUpdateTime;
  vtkTimeStamp OpacityTableUpdateTime;

  // unused
  void RenderPiece(vtkRenderer*, vtkActor*) override {}

  void RenderInternal(vtkRenderer*, vtkActor*);

  // create the table for opacity values
  void BuildOpacityTable();

  // create the table for scale values
  void BuildScaleTable();

  float* OpacityTable;  // the table
  double OpacityScale;  // used for quick lookups
  double OpacityOffset; // used for quick lookups
  float* ScaleTable;    // the table
  double ScaleScale;    // used for quick lookups
  double ScaleOffset;   // used for quick lookups

  /**
   * We need to override this method because the standard streaming
   * demand driven pipeline may not be what we need as we can handle
   * hierarchical data as input
   */
  vtkExecutive* CreateDefaultExecutive() override;

  /**
   * Need to define the type of data handled by this mapper.
   */
  int FillInputPortInformation(int port, vtkInformation* info) override;

  /**
   * Need to loop over the hierarchy to compute bounds
   */
  void ComputeBounds() override;

  // used by the hardware selector
  std::vector<std::vector<unsigned int>> PickPixels;

private:
  struct vtkInternals;
  std::unique_ptr<vtkInternals> Internals;
  bool UseKnownArrays = false;
  bool UseInstancing = false;
  bool UseDepthSorting = false;
  vtkOpenGLPointGaussianMapper(const vtkOpenGLPointGaussianMapper&) = delete;
  void operator=(const vtkOpenGLPointGaussianMapper&) = delete;
};

#define vtkOpenGLPointGaussianMapper_OVERRIDE_ATTRIBUTES                                           \
  vtkOpenGLPointGaussianMapper::CreateOverrideAttributes()
VTK_ABI_NAMESPACE_END
#endif
