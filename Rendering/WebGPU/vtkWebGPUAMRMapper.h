// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#ifndef vtkWebGPUAMRMapper_h
#define vtkWebGPUAMRMapper_h

#include "vtkAbstractVolumeMapper.h"
#include "vtkRenderingWebGPUModule.h" // for the module export macro
#include "vtkSmartPointer.h"          // for smart pointers

class vtkWebGPURenderer;
class vtkHyperTreeGrid;
class vtkVolume;
class vtkOverlappingAMR;
class vtkWebGPURenderWindow;
class vtkWebGPUComputePipeline;
class vtkWebGPUComputePass;
class vtkWebGPUComputeBuffer;
class vtkWebGPUAMRMapperInternals;

VTK_ABI_NAMESPACE_BEGIN

/**
 * @brief Mapper for rendering vtkHyperTreeGrid with WebGPU
 *
 * This mapper uses a compute shader to ray-march through the hyper tree grid and render it. The
 * compute shader is executed in the Post-Render phase of the vtkWebGPURenderer to ensure that the
 * depth buffer is already populated by the rasterization of the other actors of the scene, enabling
 * correct depth testing when rendering the hyper tree grid with the compute shader.
 */
class VTKRENDERINGWEBGPU_EXPORT vtkWebGPUAMRMapper : public vtkAbstractVolumeMapper
{
public:
  vtkTypeMacro(vtkWebGPUAMRMapper, vtkAbstractVolumeMapper);
  static vtkWebGPUAMRMapper* New();

  void PrintSelf(ostream& os, vtkIndent indent) override;

  virtual void SetInputData(vtkDataObject*);
  virtual void SetInputData(vtkOverlappingAMR*);
  virtual void SetInputData(vtkHyperTreeGrid*);
  virtual vtkHyperTreeGrid* GetInput();
  virtual vtkHyperTreeGrid* GetInput(int port);

  ///@{
  /**
   * When enabled (default), the shader clips samples against per-cell
   * interface planes so that only the material region of mixed cells
   * contributes to the volume. Disable to treat all cells as pure
   * material (useful for debugging or when interface data is irrelevant).
   */
  vtkSetMacro(InterfaceRenderEnabled, bool);
  vtkGetMacro(InterfaceRenderEnabled, bool);
  vtkBooleanMacro(InterfaceRenderEnabled, bool);
  ///@}

  ///@{
  /**
   * Scales the base sampling rate (paper Sec. 4.2: two samples per the
   * region's finest cell). Values < 1 subsample (faster, more aliasing),
   * values > 1 oversample (slower, smoother). Default 1.0 = base rate.
   */
  vtkSetMacro(SamplingRate, double);
  vtkGetMacro(SamplingRate, double);
  ///@}

  ///@{
  /**
   * Maximum AMR level traversed when building bricks. Nodes at this depth
   * are treated as leaves, producing coarser bricks with fewer cells (less
   * memory). 0 (default) = unlimited. The BVH traversal depth in the shader
   * stays hard-capped separately.
   */
  vtkSetMacro(MaxTraversalDepth, unsigned int);
  vtkGetMacro(MaxTraversalDepth, unsigned int);
  ///@}

  int FillInputPortInformation(int port, vtkInformation* info) override;

  // Renders in the renderer's post-render phase so the depth buffer from
  // rasterized actors is already available for depth-tested ray marching.
  void Render(vtkRenderer* renderer, vtkVolume* vol) override;

  void ReleaseGraphicsResources(vtkWindow*) override {}

  //@{
  /**
   * Return bounding box (array of six doubles) of data expressed as
   * (xmin,xmax, ymin,ymax, zmin,zmax).
   */
  double* GetBounds() override;
  void GetBounds(double bounds[6]) override;
  //@}

protected:
  /**
   * Creates the compute passes and sets up the observers
   */
  vtkWebGPUAMRMapper();
  ~vtkWebGPUAMRMapper() override;

private:
  vtkWebGPUAMRMapper(const vtkWebGPUAMRMapper&) = delete;
  void operator=(const vtkWebGPUAMRMapper&) = delete;

  bool InterfaceRenderEnabled = true;
  double SamplingRate = 1.0;
  unsigned int MaxTraversalDepth = 0;

  vtkSmartPointer<vtkWebGPUAMRMapperInternals> Internals;
};

VTK_ABI_NAMESPACE_END

#endif
