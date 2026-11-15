// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * @class vtkAnariRenderWindow
 * @brief Create a render window context for ANARI.
 *
 * vtkAnariRenderWindow is a vtkRenderWindow in the ANARI context.
 * This allows to use ANARI for rendering a 3D scene in VTK.
 * @warning the class only supports offscreen rendering. This render window can be used
 * with a vtkWindowToImageFilter to convert the rendered scene to an image.
 *
 * ANARI only renders 3D scenes; it has no notion of 2D overlays. Unlike the
 * rest of the ANARI module, 2D props (vtkActor2D, vtkTextActor,
 * vtkScalarBarActor, ...) are therefore not translated to ANARI objects:
 * after each frame is copied to the CPU they are rasterized into its color
 * buffer by vtkAnariPolyDataMapper2D, with text rendered through
 * vtkFreeTypeTools and sampled from vtkAnariTexture. See DrawOverlays.
 *
 * @note vtkAnariPass is still available for onscreen rendering. It however still requires OpenGL
 * dependency.
 * @sa vtkAnariPass
 */

#ifndef vtkAnariRenderWindow_h
#define vtkAnariRenderWindow_h

#include "vtkRenderWindow.h"
#include "vtkRenderingAnariCoreModule.h" // for export macro

#include <memory> // for std::unique_ptr

VTK_ABI_NAMESPACE_BEGIN
class vtkAnariSceneGraph;
class vtkAnariDevice;
class vtkAnariRenderer;
class vtkAnariViewNodeFactory;
class vtkAnariOverlayAdapter;
class vtkOverrideAttribute;

class VTKRENDERINGANARICORE_EXPORT vtkAnariRenderWindow : public vtkRenderWindow
{
public:
  static vtkAnariRenderWindow* New();
  static vtkOverrideAttribute* CreateOverrideAttributes();
  vtkTypeMacro(vtkAnariRenderWindow, vtkRenderWindow);
  void PrintSelf(ostream& os, vtkIndent indent) override;

  /**
   * Return the AnariDevice contained by the render window.
   */
  vtkGetObjectMacro(AnariDevice, vtkAnariDevice);

  /**
   * Return the AnariRenderer contained by the render window.
   * vtkAnariRenderer is the internal renderer for parameter management.
   */
  vtkGetObjectMacro(AnariRenderer, vtkAnariRenderer);

  /**
   * Return the scene graph, or nullptr before the first render.
   */
  virtual vtkAnariSceneGraph* GetSceneGraph();

  ///@{
  /**
   * If true, the ANARI device will be wrapped to a debug layer, giving validation info about
   * subtypes, parameters and properties.
   * Default is false.
   */
  vtkGetMacro(UseDebugDevice, bool);
  vtkSetMacro(UseDebugDevice, bool);
  vtkBooleanMacro(UseDebugDevice, bool);
  ///@}

  ///@{
  /**
   * If true, 2D props (text, scalar bars, orientation markers, ...) are drawn
   * into each rendered frame. Turn this off when frames are composited across
   * processes, since overlays drawn into every piece would be blended
   * together.
   * Default is true.
   */
  vtkGetMacro(DrawOverlays, bool);
  vtkSetMacro(DrawOverlays, bool);
  vtkBooleanMacro(DrawOverlays, bool);
  ///@}

  /**
   * @name Pixel query functions
   *
   * Return a pixel buffer containing the pixel data in the region delimited by [x1,y1] to [x2,y2].
   * @warning It is to the caller responsibility to delete the returned buffer after usage.
   * - The `unsigned char*` return overrides return the pointer to the pixel data. If the color
   * buffer query fails in any way, it returns a nullptr.
   * - The `int` return override returns VTK_OK if the pixel data were fetched properly, otherwise
   * it returns VTK_ERROR.
   */
  ///@{

  /**
   * @brief Functions that query RGB pixel image.
   */
  unsigned char* GetPixelData(
    int x1, int y1, int x2, int y2, int vtkNotUsed(front), int vtkNotUsed(right) = 0) override;
  int GetPixelData(int x1, int y1, int x2, int y2, int vtkNotUsed(front),
    vtkUnsignedCharArray* data, int vtkNotUsed(right) = 0) override;

  /**
   * @brief Functions that query RGBA pixel image.
   */
  unsigned char* GetRGBACharPixelData(
    int x1, int y1, int x2, int y2, int vtkNotUsed(front), int vtkNotUsed(right) = 0) override;
  int GetRGBACharPixelData(int x1, int y1, int x2, int y2, int vtkNotUsed(front),
    vtkUnsignedCharArray* data, int vtkNotUsed(right) = 0) override;
  ///@}

protected:
  /**
   * As the render window only supports offscreen rendering for the moment, the constructor calls
   * OffscreenRenderingOn() to enforce it.
   */
  vtkAnariRenderWindow();
  ~vtkAnariRenderWindow() override;

  /**
   * Called to trigger the rendering to ANARI.
   */
  void DoStereoRender() override;

private:
  friend class vtkAnariPolyDataMapper2D;
  friend class vtkAnariTexture;
  // Draws 2D props into the frame; the CPU 2D mapper and texture reach the
  // frame and the bound texture through it.
  vtkAnariOverlayAdapter* GetOverlayAdapter() { return this->OverlayAdapter.get(); }

  vtkAnariRenderWindow(const vtkAnariRenderWindow&) = delete;
  void operator=(const vtkAnariRenderWindow&) = delete;

  ///@{
  /**
   * Return an image buffer containing a subset of the source color buffer coming from the
   * AnariSceneGraph.
   * If the given dimensions are too big, it returns a nullptr.
   * If the success boolean is provided, it will be set to false if the sampling failed, otherwise
   * it will be set to true.
   * If a data array is provided, the function returns VTK_OK and fills the data array if the
   * sampling was successful, otherwise it return VTK_ERROR.
   */
  unsigned char* SampleSourceColorBuffer(int x1, int y1, int x2, int y2, int channelCount);
  unsigned char* SampleSourceColorBuffer(
    int x1, int y1, int x2, int y2, int channelCount, bool& success);
  int SampleSourceColorBuffer(
    int x1, int y1, int x2, int y2, int channelCount, vtkUnsignedCharArray* data);
  ///@}

  /**
   * Return RGBA pixels at the given image coordinates x and y.
   * If the source color buffer is empty, it returns nullptr.
   */
  const unsigned char* SampleSourceColorBuffer(int x, int y) const;

  ///@{
  /**
   * Return the current width or height from the AnariSceneGraph.
   */
  int GetWidth() const;
  int GetHeight() const;
  ///@}

  vtkSmartPointer<vtkAnariSceneGraph> AnariSceneGraph;

  vtkNew<vtkAnariDevice> AnariDevice;
  bool UseDebugDevice = false;
  bool DrawOverlays = true;
  vtkNew<vtkAnariRenderer> AnariRenderer;

  vtkNew<vtkAnariViewNodeFactory> AnariFactory;

  // Draws supported 2D overlays into each finished frame.
  std::unique_ptr<vtkAnariOverlayAdapter> OverlayAdapter;
};

#define vtkAnariRenderWindow_OVERRIDE_ATTRIBUTES vtkAnariRenderWindow::CreateOverrideAttributes()
VTK_ABI_NAMESPACE_END

#endif // vtkAnariRenderWindow_h
