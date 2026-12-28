// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#ifndef vtkWebGPUSharedTextureTestHelpers_h
#define vtkWebGPUSharedTextureTestHelpers_h

#include "vtkNew.h"
#include "vtkRenderer.h"
#include "vtkTestErrorObserver.h"
#include "vtkWebGPURenderWindow.h"
#include "vtkWebGPUSharedTexture.h"

#include <iostream>

// Render straight into `shared`, which has the size of `renWin`. `top` and `bottom` each cover half
// of the window. `checkRow(row, color, alpha, what)` compares the pixel in the middle of a row,
// counted from the top, with what the other graphics API finds in the memory.
template <typename TCheckRow>
bool TestRenderIntoSharedTexture(vtkWebGPURenderWindow* renWin, vtkRenderer* top,
  vtkRenderer* bottom, vtkWebGPUSharedTexture* shared, TCheckRow checkRow)
{
  const unsigned char red[3] = { 255, 0, 0 };
  const unsigned char green[3] = { 0, 255, 0 };
  const unsigned char blue[3] = { 0, 0, 255 };
  const int width = shared->GetWidth();
  const int height = shared->GetHeight();
  auto check = [&](const unsigned char* topColor, const unsigned char* bottomColor, int alpha,
                 const char* what)
  {
    return checkRow(height / 4, topColor, alpha, what) &&
      checkRow(3 * height / 4, bottomColor, alpha, what);
  };

  shared->OpaqueOff();
  if (!renWin->AttachSharedTexture(shared) || renWin->GetAttachedSharedTexture() != shared)
  {
    std::cerr << "Failed to attach the shared texture.\n";
    return false;
  }
  top->SetBackground(0.0, 1.0, 0.0);
  bottom->SetBackground(1.0, 0.0, 0.0);
  renWin->Render();
  if (!check(green, red, 0, "Attached"))
  {
    return false;
  }

  // Pixels can still be read back between two renders. VTK counts rows from the bottom.
  unsigned char* pixel =
    renWin->GetRGBACharPixelData(width / 2, 3 * height / 4, width / 2, 3 * height / 4, /*front=*/1);
  const bool readBack = pixel[0] == 0 && pixel[1] == 255 && pixel[2] == 0;
  delete[] pixel;
  if (!readBack || !check(green, red, 0, "Read back"))
  {
    std::cerr << "Failed to read the attached shared texture back.\n";
    return false;
  }

  // A frame that is not shown, as for hardware selection, reaches the memory only once it is.
  top->SetBackground(0.0, 0.0, 1.0);
  renWin->SwapBuffersOff();
  renWin->Render();
  if (!check(green, red, 0, "SwapBuffers off"))
  {
    return false;
  }
  renWin->SwapBuffersOn();
  renWin->Frame();
  if (!check(blue, red, 0, "Shown later"))
  {
    return false;
  }

  shared->OpaqueOn();
  renWin->Render();
  if (!check(blue, red, 255, "Opaque"))
  {
    return false;
  }

  renWin->DetachSharedTexture();
  top->SetBackground(0.0, 1.0, 0.0);
  renWin->Render();
  if (renWin->GetAttachedSharedTexture() != nullptr || !check(blue, red, 255, "Detached"))
  {
    return false;
  }

  // Another size does not fit: the render goes to the window's own attachment.
  vtkNew<vtkTest::ErrorObserver> observer;
  renWin->AddObserver(vtkCommand::WarningEvent, observer);
  renWin->AddObserver(vtkCommand::ErrorEvent, observer);
  const bool attached = renWin->AttachSharedTexture(shared);
  renWin->SetSize(width + 2, height);
  renWin->Render();
  const bool warned = observer->GetWarning();
  const bool detached = renWin->GetAttachedSharedTexture() == nullptr;
  const bool refused = !renWin->AttachSharedTexture(shared) && observer->GetError();
  renWin->SetSize(width, height);
  renWin->Render();
  renWin->RemoveObserver(observer);
  if (!attached || !warned || !detached || !refused)
  {
    std::cerr << "A shared texture of another size was not detached and refused.\n";
    return false;
  }
  return check(blue, red, 255, "Resized");
}

#endif
