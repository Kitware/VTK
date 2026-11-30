// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#ifndef vtkOpenGLPointGaussianMapperHelper_h
#define vtkOpenGLPointGaussianMapperHelper_h

#include "vtkOpenGLPolyDataMapper.h"
#include <memory>

VTK_ABI_NAMESPACE_BEGIN

class vtkPointGaussianMapper;

/**
 * @class vtkOpenGLPointGaussianMapperHelper
 * @brief render one polydata input for vtkOpenGLPointGaussianMapper
 *
 * Internal rendering helper created and configured by
 * vtkOpenGLPointGaussianMapper. The owner creates one helper for a polydata
 * input, or one per polydata leaf of a composite input. Applications should
 * configure the owner rather than use this class directly.
 *
 * The helper builds vertex and index buffers, customizes Gaussian splat shaders,
 * and draws splats using geometry shaders or instanced quads. It also manages
 * spherical harmonic textures, depth sorting with GPU or CPU execution, and
 * point picking. Sorting is confined to this helper's input.
 *
 * Input arrays must already contain decoded scales, opacities, and colors;
 * the owner converts raw Gaussian PLY parameters before passing input here.
 * Rendering options and lookup tables are supplied by Owner. Owner and the
 * lookup table pointers are borrowed and must remain valid during rendering.
 * Graphics resources are released through ReleaseGraphicsResources().
 *
 * @sa vtkOpenGLPointGaussianMapper vtkPointGaussianMapper
 */
class VTKRENDERINGOPENGL2_EXPORT vtkOpenGLPointGaussianMapperHelper : public vtkOpenGLPolyDataMapper
{
public:
  static vtkOpenGLPointGaussianMapperHelper* New();
  vtkTypeMacro(vtkOpenGLPointGaussianMapperHelper, vtkOpenGLPolyDataMapper);
  void PrintSelf(ostream& os, vtkIndent indent) override;
  void ReleaseGraphicsResources(vtkWindow* window) override;

  vtkPointGaussianMapper* Owner;

  // set from parent
  float* OpacityTable;  // the table
  double OpacityScale;  // used for quick lookups
  double OpacityOffset; // used for quick lookups
  float* ScaleTable;    // the table
  double ScaleScale;    // used for quick lookups
  double ScaleOffset;   // used for quick lookups

  vtkIdType FlatIndex;

  bool UsingPoints;
  double BoundScale;

  // called by our Owner skips some stuff
  void GaussianRender(vtkRenderer* ren, vtkActor* act);

protected:
  vtkOpenGLPointGaussianMapperHelper();
  ~vtkOpenGLPointGaussianMapperHelper() override;

  /**
   * Create the basic shaders before replacement.
   */
  void GetShaderTemplate(
    std::map<vtkShader::Type, vtkShader*> shaders, vtkRenderer*, vtkActor*) override;

  /**
   * Perform string replacements on the shader templates.
   */
  void ReplaceShaderColor(
    std::map<vtkShader::Type, vtkShader*> shaders, vtkRenderer*, vtkActor*) override;
  void ReplaceShaderPositionVC(
    std::map<vtkShader::Type, vtkShader*> shaders, vtkRenderer*, vtkActor*) override;

  /**
   * Set the shader parameters related to the camera.
   */
  void SetCameraShaderParameters(vtkOpenGLHelper& cellBO, vtkRenderer* ren, vtkActor* act) override;

  /**
   * Set the shader parameters related to the actor and mapper.
   */
  void SetMapperShaderParameters(vtkOpenGLHelper& cellBO, vtkRenderer* ren, vtkActor* act) override;

  /**
   * Determine whether the vertex and index buffers need to be rebuilt.
   */
  bool GetNeedToRebuildBufferObjects(vtkRenderer* ren, vtkActor* act) override;

  /**
   * Update the vertex buffer to contain per-point values.
   */
  void BuildBufferObjects(vtkRenderer* ren, vtkActor* act) override;

  void RenderPieceDraw(vtkRenderer* ren, vtkActor* act) override;

  /**
   * Determine whether the shader source needs to be recomputed.
   */
  bool GetNeedToRebuildShaders(vtkOpenGLHelper& cellBO, vtkRenderer* ren, vtkActor* act) override;

  void ReplaceShaderPicking(
    std::map<vtkShader::Type, vtkShader*> shaders, vtkRenderer*, vtkActor*) override;

  bool UseInstancing();
  bool UseKnownArrays();
  void BuildSphericalHarmonics(vtkRenderer* ren);
  void BuildInstanceTexture(vtkRenderer* ren);
  void SortSplats(vtkRenderer* ren, vtkActor* actor);
  bool SortSplatsGPU(vtkRenderer* ren, const double direction[3]);
  void SortSplatsCPU(const double direction[3]);
  void CacheSplatAttribute(const char* name, vtkDataArray* array, vtkRenderer* ren, int type);

  /**
   * Sorting uploads only original point IDs in draw order; it does not reorder
   * or re-upload Gaussian attributes. The shader fetches positions, colors,
   * scales, and rotations from a texture using these IDs. Each ID is packed as
   * four normalized bytes to preserve all bits through the floating-point vertex
   * attribute API.
   * Call after building the instance texture, completing CPU depth sorting,
   * or restoring original primitive order for cell selection.
   */
  void UpdateInstanceOrder(vtkRenderer* ren);

private:
  struct vtkInternals;
  std::unique_ptr<vtkInternals> Internals;
  vtkOpenGLPointGaussianMapperHelper(const vtkOpenGLPointGaussianMapperHelper&) = delete;
  void operator=(const vtkOpenGLPointGaussianMapperHelper&) = delete;
};

VTK_ABI_NAMESPACE_END
#endif
