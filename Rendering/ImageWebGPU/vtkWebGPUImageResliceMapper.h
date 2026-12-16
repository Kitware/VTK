// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * @class   vtkWebGPUImageResliceMapper
 * @brief   slice a 3D image on the GPU with WebGPU
 *
 * vtkWebGPUImageResliceMapper overrides vtkImageResliceMapper when the WebGPU
 * rendering backend is in use.  The superclass reslices the image on the CPU
 * each time the slice or the camera changes and then uploads the result as a
 * 2D texture.  This class uploads the image once as a 3D texture and draws the
 * polygon that the slice plane cuts from it.  The fragment shader turns each
 * pixel into a voxel position, interpolates the voxels, composites the slab if
 * there is one, and applies the window, level and lookup table of the
 * vtkImageProperty.  Changing the slice, the camera or the colors only updates
 * a small uniform buffer.
 *
 * The slice geometry is still computed by the superclass, so the slice plane,
 * SliceFacesCamera, SliceAtFocalPoint, JumpToNearestSlice, the slab settings,
 * Border and Background behave the same way.  The image is always resampled at
 * the resolution of the screen, and the colors are always applied after the
 * interpolation.  ImageSampleFactor and NumberOfThreads therefore have no
 * effect, and ResampleToScreenPixels and SeparateWindowLevelOperation do not
 * change how the image is sampled.  These two keep the rest of what they
 * decide in the superclass.  With a slice that faces the camera,
 * ResampleToScreenPixels on and SeparateWindowLevelOperation off, the
 * background is as transparent as the image and the checkerboard of the
 * vtkImageProperty is drawn.  Otherwise the background is opaque and there is
 * no checkerboard.  Without a lookup table, SeparateWindowLevelOperation also
 * turns a window below zero into a threshold.
 *
 * Voxels are read with `textureLoad` and interpolated in the shader in 32 bit
 * floating point.  Integer images are stored in integer textures of the same
 * width, so 8 and 16 bit values are exact and no optional device feature is
 * needed.  64 bit integers and doubles are converted to 32 bit floats.  The
 * colors are computed in 32 bit floats as well.  When those cannot resolve the
 * values within the window to a level of gray or an entry of the lookup table,
 * as with 32 bit integers beyond 2^24 or doubles far from zero under a narrow
 * window, the image is sliced on the CPU.
 *
 * The whole image is uploaded when it changes.  With Streaming on, the mapper
 * asks the pipeline for the part of the image the slice needs, as the
 * superclass does, and uploads that part each time the slice moves, into a
 * texture with some room to spare so that it is made again only when the part
 * outgrows it.  An image that does not fit the device as one texture can be
 * sliced that way.
 *
 * The mapper falls back to the CPU implementation of the superclass, for the
 * frames where one of these holds:
 *
 * - UseGPUReslice is off.
 * - The interpolator set with SetInterpolator() is not a vtkImageInterpolator,
 *   or it selects some of the components.  vtkImageReslice sets the mode, the
 *   border and the tolerance of a vtkImageInterpolator itself, so one of those
 *   is sliced on the GPU.
 * - The image has more than four components, or one of its dimensions exceeds
 *   the `maxTextureDimension3D` limit of the device.
 * - 32 bit floats do not resolve the values within the window.
 * - The lookup table uses a logarithmic scale or indexed lookup, or cannot be
 *   copied faithfully into a texture of the device.  A vtkLookupTable that
 *   fits can, and so can a vtkColorTransferFunction made of straight segments
 *   in RGB whose nodes lie on a regular grid.
 * - The slab takes more than 4096 samples.
 * - The vtkImageResliceToColors filter was given a transform, a stencil, a
 *   scalar shift, an output format other than RGBA, or the wrap or mirror
 *   options.
 * - Streaming is on and the mapper is shared by several visible props or
 *   renderers.
 *
 * A mapper may be used by several vtkImageSlice props and in several render
 * windows.  Each prop is drawn with its own property and lookup table, and
 * each takes the GPU or the CPU path on its own.  As with the superclass, the
 * props share the slice the mapper computes.
 *
 * GetGPUResliceActive() says which path the last render took.  When the image
 * is sliced on the GPU the filter returned by GetImageReslice() is configured
 * but not executed, so its output is not the slice that was drawn.
 *
 * @sa
 * vtkImageResliceMapper vtkImageSlice vtkImageProperty
 */

#ifndef vtkWebGPUImageResliceMapper_h
#define vtkWebGPUImageResliceMapper_h

#include "vtkImageResliceMapper.h"
#include "vtkRenderingImageWebGPUModule.h" // for export macro
#include "vtkWrappingHints.h"              // for VTK_MARSHALAUTO

#include <memory> // for std::unique_ptr

VTK_ABI_NAMESPACE_BEGIN
class vtkOverrideAttribute;

class VTKRENDERINGIMAGEWEBGPU_EXPORT VTK_MARSHALAUTO vtkWebGPUImageResliceMapper
  : public vtkImageResliceMapper
{
public:
  static vtkWebGPUImageResliceMapper* New();
  VTK_NEWINSTANCE
  static vtkOverrideAttribute* CreateOverrideAttributes();
  vtkTypeMacro(vtkWebGPUImageResliceMapper, vtkImageResliceMapper);
  void PrintSelf(ostream& os, vtkIndent indent) override;

  /**
   * This should only be called by the renderer.
   */
  void Render(vtkRenderer* renderer, vtkImageSlice* prop) override;

  /**
   * Release the textures, buffers and pipelines of this mapper.
   */
  void ReleaseGraphicsResources(vtkWindow* window) override;

  /**
   * Whether the most recent render sliced the image on the GPU.  It is false
   * when that render fell back to the CPU implementation of the superclass,
   * and before the first render.
   */
  vtkGetMacro(GPUResliceActive, bool);

protected:
  vtkWebGPUImageResliceMapper();
  ~vtkWebGPUImageResliceMapper() override;

private:
  vtkWebGPUImageResliceMapper(const vtkWebGPUImageResliceMapper&) = delete;
  void operator=(const vtkWebGPUImageResliceMapper&) = delete;

  class vtkInternals;
  std::unique_ptr<vtkInternals> Internals;

  bool GPUResliceActive = false;
};

#define vtkWebGPUImageResliceMapper_OVERRIDE_ATTRIBUTES                                            \
  vtkWebGPUImageResliceMapper::CreateOverrideAttributes()

VTK_ABI_NAMESPACE_END
#endif
