// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * @class   vtkWebGPUExternalVolumeMapper
 * @brief   A WebGPU volume mapper whose picture is rendered by other code.
 *
 * The volume is rendered by code outside VTK, on whatever device it likes (another
 * GPU, the CPU), and this mapper blends the result into the frame. It lets a library
 * volume render its own data structures (octrees, AMR, unstructured meshes) in a VTK
 * scene without converting them to vtkImageData. Once the renderer's rasterization
 * pass has been flushed (vtkWebGPURenderer::AddPostRasterizationProp), the mapper
 *
 * 1. reads the depth the opaque geometry left in the renderer's viewport
 *    (GetDepth(), unless NeedsDepth is off);
 * 2. calls RenderImage(), which renders the volume as the renderer's camera sees it,
 *    each ray ending at that depth, and hands the picture to SetImage();
 * 3. draws the picture over the viewport, blended as premultiplied colour.
 *
 * RenderImage() invokes vtkCommand::RenderEvent, during which GetCurrentRenderer()
 * and GetCurrentVolume() are those being drawn: observe it, or override RenderImage()
 * in a C++ subclass. In Python, subclass
 * `vtkmodules.util.vtkWebGPUVolumeMapper.VTKPythonWebGPUVolumeMapperBase` and override
 * its `RenderImage(renderer, volume)`.
 *
 * The picture may be smaller than the viewport (it is stretched over it), which is how
 * a renderer too slow for an interactive frame keeps up while the camera moves.
 *
 * The input is of any type, and what the renderer makes of it is its own business;
 * there must be one, since vtkVolume does not render a mapper without.
 *
 * The volume is one finished layer: it is blended over its renderer's opaque geometry,
 * before the renderers drawn after that one (on higher layers) draw, so translucent
 * geometry inside it, and other volumes sharing its space, are not composited sample by
 * sample as vtkWebGPUVolumeRayCastMapper's volumes are.
 *
 * One mapper may draw in several renderers, side by side or in other windows: each
 * renderer has its own picture and GPU resources.
 */
#ifndef vtkWebGPUExternalVolumeMapper_h
#define vtkWebGPUExternalVolumeMapper_h

#include "vtkAbstractVolumeMapper.h"
#include "vtkNew.h"                         // for the depth array
#include "vtkRenderingVolumeWebGPUModule.h" // For export macro
#include "vtkSmartPointer.h"                // for the image

#include <memory> // for the internals

VTK_ABI_NAMESPACE_BEGIN
class vtkDataArray;
class vtkFloatArray;

class VTKRENDERINGVOLUMEWEBGPU_EXPORT vtkWebGPUExternalVolumeMapper : public vtkAbstractVolumeMapper
{
public:
  static vtkWebGPUExternalVolumeMapper* New();
  vtkTypeMacro(vtkWebGPUExternalVolumeMapper, vtkAbstractVolumeMapper);
  void PrintSelf(ostream& os, vtkIndent indent) override;

  /**
   * Registers the volume to be drawn after the rasterization pass, and there reads
   * the depth, calls RenderImage() and blends its picture.
   */
  void Render(vtkRenderer* ren, vtkVolume* vol) override;

  void ReleaseGraphicsResources(vtkWindow* window) override;

  ///@{
  /**
   * Whether the frame's depth is read before RenderImage() is called. On by default;
   * a volume with no geometry in or before it does not need it.
   */
  vtkSetMacro(NeedsDepth, bool);
  vtkGetMacro(NeedsDepth, bool);
  vtkBooleanMacro(NeedsDepth, bool);
  ///@}

  ///@{
  /**
   * During RenderImage(): the renderer and volume being drawn. Null otherwise.
   */
  vtkRenderer* GetCurrentRenderer() { return this->CurrentRenderer; }
  vtkVolume* GetCurrentVolume() { return this->CurrentVolume; }
  ///@}

  ///@{
  /**
   * During RenderImage(): the depth of the renderer's viewport, DepthSize[0] by
   * DepthSize[1] values in [0, 1] from the camera's near plane to its far plane, the
   * bottom row first. Empty when NeedsDepth is off.
   */
  vtkFloatArray* GetDepth();
  vtkGetVector2Macro(DepthSize, int);
  ///@}

  /**
   * Called during RenderImage(): the picture to blend over the viewport, `width` by
   * `height` tuples of premultiplied RGBA, the bottom row first. A vtkFloatArray is
   * drawn as it is, a vtkUnsignedCharArray as 8-bit values. The array is read before
   * RenderImage() returns and is not kept. Without a picture, nothing is drawn.
   */
  void SetImage(vtkDataArray* rgba, int width, int height);

  ///@{
  /**
   * The bounds of what is rendered, for the renderer's camera, clipping range and
   * culling. Without them, the input's: a dataset's, or what a vtkExternalDataObject's
   * Describe() gives, so a mapper whose input says where it is need not set them.
   */
  void SetBounds(double xmin, double xmax, double ymin, double ymax, double zmin, double zmax);
  double* GetBounds() override;
  void GetBounds(double bounds[6]) override { this->Superclass::GetBounds(bounds); }
  ///@}

protected:
  vtkWebGPUExternalVolumeMapper();
  ~vtkWebGPUExternalVolumeMapper() override;

  int FillInputPortInformation(int port, vtkInformation* info) override;

  /**
   * Renders the picture and hands it to SetImage(). Invokes vtkCommand::RenderEvent.
   */
  virtual void RenderImage(vtkRenderer* ren, vtkVolume* vol);

private:
  vtkWebGPUExternalVolumeMapper(const vtkWebGPUExternalVolumeMapper&) = delete;
  void operator=(const vtkWebGPUExternalVolumeMapper&) = delete;

  void Composite(vtkRenderer* ren, vtkVolume* vol);

  bool NeedsDepth = true;
  vtkRenderer* CurrentRenderer = nullptr;
  vtkVolume* CurrentVolume = nullptr;
  int DepthSize[2] = { 0, 0 };
  vtkNew<vtkFloatArray> Depth;
  vtkSmartPointer<vtkDataArray> Image;
  int ImageSize[2] = { 0, 0 };
  double CustomBounds[6];
  bool HasCustomBounds = false;

  class vtkInternals;
  std::unique_ptr<vtkInternals> Internals;
};

VTK_ABI_NAMESPACE_END
#endif
