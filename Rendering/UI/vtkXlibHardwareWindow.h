// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

/**
 * @class   vtkXlibHardwareWindow
 * @brief   represents a window in a windows GUI
 */

#ifndef vtkXlibHardwareWindow_h
#define vtkXlibHardwareWindow_h

#include "vtkHardwareWindow.h"
#include "vtkRenderingUIModule.h" // For export macro

#include "vtkWrappingHints.h" // For VTK_MARSHALAUTO
#include "vtkX11Functions.h"  // Needed for X types used in the public interface

VTK_ABI_NAMESPACE_BEGIN
// Forward declarations
class vtkImageData;

class VTKRENDERINGUI_EXPORT VTK_MARSHALAUTO vtkXlibHardwareWindow : public vtkHardwareWindow
{
public:
  static vtkXlibHardwareWindow* New();
  vtkTypeMacro(vtkXlibHardwareWindow, vtkHardwareWindow);
  void PrintSelf(ostream& os, vtkIndent indent) override;

  ///@{
  /**
   * Get/set the X11 display.
   *
   * If unset, windows will open the default display (":0.0" unless
   * the DISPLAY environment variable is provided).
   */
  VTK_MARSHALEXCLUDE(VTK_MARSHAL_EXCLUDE_REASON_NOT_SUPPORTED)
  Display* GetDisplayId();
  VTK_MARSHALEXCLUDE(VTK_MARSHAL_EXCLUDE_REASON_NOT_SUPPORTED)
  void SetDisplayId(Display* display);
  ///@}

  /**
   * Sets the parent of the window that WILL BE created.
   */
  VTK_MARSHALEXCLUDE(VTK_MARSHAL_EXCLUDE_REASON_NOT_SUPPORTED)
  void SetParentId(Window);

  /**
   * Get this RenderWindow's X window id.
   */
  VTK_MARSHALEXCLUDE(VTK_MARSHAL_EXCLUDE_REASON_NOT_SUPPORTED)
  Window GetWindowId();

  ///@{
  /**
   * Set this RenderWindow's X window id to a pre-existing window.
   */
  VTK_MARSHALEXCLUDE(VTK_MARSHAL_EXCLUDE_REASON_NOT_SUPPORTED)
  void SetWindowId(Window);
  void SetWindowId(void*) override;
  ///@}

  void Create() override;
  void Destroy() override;

  ///@{
  /**
   * These are window system independent methods that are used
   * to help interface vtkWindow to native windowing systems.
   */
  void SetDisplayId(void*) override;
  void SetParentId(void*) override;
  void* GetGenericDisplayId() override;
  void* GetGenericWindowId() override;
  void* GetGenericParentId() override;
  ///@}

  ///@{
  /**
   * Set the size of the window in pixels.
   */
  void SetSize(int, int) override;
  using vtkHardwareWindow::SetSize;
  ///@}

  ///@{
  /**
   * Set the position of the window.
   */
  void SetPosition(int, int) override;
  using vtkHardwareWindow::SetPosition;
  ///@}

  ///@{
  /**
   * Hide or Show the mouse cursor, it is nice to be able to hide the
   * default cursor if you want VTK to display a 3D cursor instead.
   */
  void HideCursor() override;
  void ShowCursor() override;
  ///@}

  /**
   * Change the shape of the cursor
   */
  void SetCurrentCursor(int) override;

  /**
   * Set name of window.
   */
  void SetWindowName(const char*) override;

  /**
   * For window manager that supports it, set the icon displayed
   * in the taskbar and the title bar.
   */
  void SetIcon(vtkImageData* img) override;

  /**
   * Set this RenderWindow's X window id to a pre-existing window.
   */
  void SetWindowInfo(const char* info) override;

  /**
   * Set whether this xwindow should be coverable by other windows,
   * as opposed to always on top.
   */
  void SetCoverable(vtkTypeBool coverable) override;

  /**
   * Ensure the X display is opened.
   */
  bool EnsureDisplay() override;

  ///@{
  /**
   * Get/set whether this window owns the X11 Display connection.
   * Used during cleanup sequencing to control when the Display is closed.
   */
  vtkTypeBool GetOwnDisplay();
  void SetOwnDisplay(vtkTypeBool ownDisplay);
  ///@}

  /**
   * Close the X11 Display connection.
   * Only closes if OwnDisplay is true. Safe to call even if the window
   * has already been destroyed (WindowId == 0).
   */
  void CloseDisplay();

protected:
  vtkXlibHardwareWindow();
  ~vtkXlibHardwareWindow() override;

  // Helper members
  vtkXVisualInfo* GetDesiredVisualInfo();

  Display* DisplayId;
  Window ParentId;
  Window WindowId;
  Colormap ColorMap;
  vtkTypeBool OwnDisplay;
  vtkTypeBool OwnWindow;
  vtkTypeBool CursorHidden;

  // we must keep track of the cursors we are using
  Cursor XCCrosshair;
  Cursor XCArrow;
  Cursor XCSizeAll;
  Cursor XCSizeNS;
  Cursor XCSizeWE;
  Cursor XCSizeNE;
  Cursor XCSizeNW;
  Cursor XCSizeSE;
  Cursor XCSizeSW;
  Cursor XCHand;
  Cursor XCIbeam;
  Cursor XCWait;
  Cursor XCProgress;
  Cursor XCNotAllowed;
  Cursor XCCustom;

private:
  vtkXlibHardwareWindow(const vtkXlibHardwareWindow&) = delete;
  void operator=(const vtkXlibHardwareWindow&) = delete;
};

VTK_ABI_NAMESPACE_END
#endif // vtkXlibHardwareWindow_h
