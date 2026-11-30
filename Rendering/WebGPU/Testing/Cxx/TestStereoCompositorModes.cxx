// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#include "vtkWebGPUStereoTestHelpers.h"

#include "vtkStereoCompositor.h"
#include "vtkWebGPURenderWindow.h"

#include <cstdlib>

namespace
{
using namespace vtkWebGPUStereoTest;

struct References
{
  vtkSmartPointer<vtkUnsignedCharArray> Mono;
  vtkSmartPointer<vtkUnsignedCharArray> Left;
  vtkSmartPointer<vtkUnsignedCharArray> Right;
  int Size[2];
  bool Valid = true;
};

References MakeReferences(vtkRenderWindow* window, int width, int height)
{
  window->SetSize(width, height);
  References reference;
  reference.Mono = Capture(window, 0);
  reference.Size[0] = window->GetSize()[0];
  reference.Size[1] = window->GetSize()[1];
  if (reference.Size[0] != width || reference.Size[1] != height)
  {
    std::cout << "Requested " << width << 'x' << height << ", received " << reference.Size[0] << 'x'
              << reference.Size[1] << '\n';
  }
  reference.Left = Capture(window, VTK_STEREO_LEFT);
  reference.Valid &=
    window->GetSize()[0] == reference.Size[0] && window->GetSize()[1] == reference.Size[1];
  reference.Right = Capture(window, VTK_STEREO_RIGHT);
  reference.Valid &=
    window->GetSize()[0] == reference.Size[0] && window->GetSize()[1] == reference.Size[1];
  return reference;
}

bool Check(vtkRenderWindow* window, const References& reference, int mode)
{
  if (!reference.Valid)
  {
    std::cerr << "Reference captures changed window size for mode " << mode << '\n';
    return false;
  }
  vtkNew<vtkUnsignedCharArray> expected;
  expected->DeepCopy(mode == 0 ? reference.Mono : reference.Left);
  vtkNew<vtkStereoCompositor> compositor;
  bool valid = true;
  switch (mode)
  {
    case 0:
      break;
    case VTK_STEREO_RED_BLUE:
      valid = compositor->RedBlue(expected, reference.Right);
      break;
    case VTK_STEREO_ANAGLYPH:
    {
      const int* masks = window->GetAnaglyphColorMask();
      valid = compositor->Anaglyph(
        expected, reference.Right, window->GetAnaglyphColorSaturation(), masks);
      // Core leaves channels outside both masks uninitialized; WebGPU defines
      // them as black.
      for (int channel = 0; channel < 3; ++channel)
      {
        if (((masks[0] | masks[1]) & (4 >> channel)) == 0)
        {
          for (vtkIdType pixel = 0; pixel < expected->GetNumberOfTuples(); ++pixel)
          {
            expected->SetValue(3 * pixel + channel, 0);
          }
        }
      }
      break;
    }
    case VTK_STEREO_INTERLACED:
      valid = compositor->Interlaced(expected, reference.Right, reference.Size);
      break;
    case VTK_STEREO_DRESDEN:
      valid = compositor->Dresden(expected, reference.Right, reference.Size);
      break;
    case VTK_STEREO_CHECKERBOARD:
      valid = compositor->Checkerboard(expected, reference.Right, reference.Size);
      break;
    case VTK_STEREO_SPLITVIEWPORT_HORIZONTAL:
      valid = compositor->SplitViewportHorizontal(expected, reference.Right, reference.Size);
      break;
    default:
      return false;
  }
  auto actual = Capture(window, mode);
  if (!valid || window->GetSize()[0] != reference.Size[0] ||
    window->GetSize()[1] != reference.Size[1])
  {
    std::cerr << "Invalid reference or changing window size for mode " << mode << '\n';
    return false;
  }
  return Equal(actual, expected, reference.Size, mode);
}
} // namespace

int TestStereoCompositorModes(int, char*[])
{
  vtkNew<vtkRenderer> renderer;
  AddScene(renderer);
  vtkNew<vtkRenderWindow> window;
  if (!vtkWebGPURenderWindow::SafeDownCast(window))
  {
    std::cerr << "This test requires the WebGPU backend.\n";
    return EXIT_FAILURE;
  }
  window->AddRenderer(renderer);
  bool passed = true;
  constexpr int sizes[][2] = { { 300, 200 }, { 301, 201 }, { 301, 200 }, { 300, 201 } };
  constexpr int modes[] = { VTK_STEREO_RED_BLUE, VTK_STEREO_ANAGLYPH, VTK_STEREO_INTERLACED,
    VTK_STEREO_DRESDEN, VTK_STEREO_CHECKERBOARD, VTK_STEREO_SPLITVIEWPORT_HORIZONTAL };
  for (const auto& size : sizes)
  {
    const auto reference = MakeReferences(window, size[0], size[1]);
    if (Equal(reference.Left, reference.Right, reference.Size, VTK_STEREO_RIGHT, false))
    {
      std::cerr << "The scene must have stereo parallax.\n";
      passed = false;
    }
    for (const int mode : modes)
    {
      passed &= Check(window, reference, mode);
    }
  }

  const auto reference = MakeReferences(window, 300, 200);
  constexpr float saturations[] = { 0.0f, 0.37f, 0.65f, 1.0f };
  constexpr int masks[][2] = { { 4, 3 }, { 2, 5 }, { 6, 3 }, { 4, 1 } };
  for (const auto& mask : masks)
  {
    window->SetAnaglyphColorMask(mask[0], mask[1]);
    for (const float saturation : saturations)
    {
      window->SetAnaglyphColorSaturation(saturation);
      passed &= Check(window, reference, VTK_STEREO_ANAGLYPH);
    }
  }
  window->SetAnaglyphColorMask(4, 3);
  window->SetAnaglyphColorSaturation(0.65f);

  const auto resized = MakeReferences(window, 257, 193);
  window->SetSize(reference.Size[0], reference.Size[1]);
  for (const int mode : { 0, VTK_STEREO_RED_BLUE, 0, VTK_STEREO_INTERLACED })
  {
    passed &= Check(window, reference, mode);
    passed &= Check(window, reference, mode);
  }
  window->SetSize(resized.Size[0], resized.Size[1]);
  for (const int mode : { VTK_STEREO_INTERLACED, VTK_STEREO_CHECKERBOARD, VTK_STEREO_ANAGLYPH, 0 })
  {
    passed &= Check(window, resized, mode);
    passed &= Check(window, resized, mode);
  }

  vtkNew<vtkRenderer> overlay;
  AddScene(overlay);
  overlay->SetLayer(1);
  overlay->SetViewport(0.0, 0.0, 0.5, 1.0);
  window->SetNumberOfLayers(2);
  window->AddRenderer(overlay);
  const auto layered = MakeReferences(window, 300, 200);
  passed &= Check(window, layered, VTK_STEREO_RED_BLUE);
  return passed ? EXIT_SUCCESS : EXIT_FAILURE;
}
