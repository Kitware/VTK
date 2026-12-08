// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#include "vtkWebGPUStereoTestHelpers.h"

#include "vtkWebGPURenderWindow.h"

#include <cstdlib>

int TestStereoEyeCompletion(int, char*[])
{
  using namespace vtkWebGPUStereoTest;
  vtkNew<vtkRenderer> renderer;
  AddScene(renderer);
  vtkNew<vtkRenderWindow> window;
  if (!vtkWebGPURenderWindow::SafeDownCast(window))
  {
    std::cerr << "This test requires the WebGPU backend.\n";
    return EXIT_FAILURE;
  }
  window->AddRenderer(renderer);
  window->SetSize(300, 300);
  const auto mono = Capture(window, 0);
  const auto left = Capture(window, VTK_STEREO_LEFT);
  const auto right = Capture(window, VTK_STEREO_RIGHT);
  const int* size = window->GetSize();
  bool passed = true;
  if (Equal(left, right, size, VTK_STEREO_RIGHT, false))
  {
    std::cerr << "The left and right images must differ.\n";
    passed = false;
  }
  passed &= Equal(Capture(window, VTK_STEREO_EMULATE), right, size, VTK_STEREO_EMULATE);
  passed &= Equal(Capture(window, VTK_STEREO_FAKE), left, size, VTK_STEREO_FAKE);
  passed &=
    Equal(Capture(window, VTK_STEREO_ZSPACE_INSPIRE), right, size, VTK_STEREO_ZSPACE_INSPIRE);
  passed &= Equal(Capture(window, 0), mono, size, 0);
  for (int frame = 0; frame < 3; ++frame)
  {
    passed &= Equal(Capture(window, VTK_STEREO_EMULATE), right, size, VTK_STEREO_EMULATE);
  }
  return passed ? EXIT_SUCCESS : EXIT_FAILURE;
}
