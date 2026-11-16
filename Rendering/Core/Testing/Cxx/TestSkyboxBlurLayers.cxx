// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// Checks that the blurred skybox of a renderer in an upper layer covers its viewport. The OpenGL
// renderer draws the skybox to blur without a depth buffer, so the geometry of the layer below must
// not hide it, neither when the upper renderer preserves the depth buffer nor when it does not
// erase its viewport.

#include "vtkActor.h"
#include "vtkImageData.h"
#include "vtkNew.h"
#include "vtkPolyDataMapper.h"
#include "vtkProperty.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkSkybox.h"
#include "vtkSphereSource.h"
#include "vtkTexture.h"
#include "vtkUnsignedCharArray.h"

#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

namespace
{
std::vector<unsigned char> Capture(vtkRenderWindow* window)
{
  window->Render();
  const int* size = window->GetSize();
  vtkNew<vtkUnsignedCharArray> pixels;
  window->GetRGBACharPixelData(0, 0, size[0] - 1, size[1] - 1, 0, pixels);
  return std::vector<unsigned char>(
    pixels->GetPointer(0), pixels->GetPointer(0) + pixels->GetNumberOfValues());
}

// Largest difference over the color channels, in levels.
int MaxDifference(const std::vector<unsigned char>& a, const std::vector<unsigned char>& b)
{
  int difference = 0;
  for (std::size_t i = 0; i < a.size(); ++i)
  {
    if (i % 4 != 3)
    {
      difference = std::max(difference, std::abs(int(a[i]) - int(b[i])));
    }
  }
  return difference;
}

bool Check(const std::string& name, const std::vector<unsigned char>& value,
  const std::vector<unsigned char>& expected, int tolerance)
{
  const int difference = MaxDifference(value, expected);
  if (difference > tolerance)
  {
    std::cerr << name << ": the image differs by " << difference << " levels." << std::endl;
    return false;
  }
  return true;
}
}

int TestSkyboxBlurLayers(int, char*[])
{
  // A checkerboard, which the blur turns into an almost uniform color.
  vtkNew<vtkImageData> image;
  image->SetDimensions(256, 128, 1);
  image->AllocateScalars(VTK_UNSIGNED_CHAR, 3);
  auto* texels = static_cast<unsigned char*>(image->GetScalarPointer());
  for (int j = 0; j < 128; ++j)
  {
    for (int i = 0; i < 256; ++i)
    {
      const bool dark = ((i / 16) + (j / 16)) % 2 != 0;
      unsigned char* texel = texels + 3 * (j * 256 + i);
      texel[0] = dark ? 40 : 230;
      texel[1] = dark ? 90 : 60;
      texel[2] = dark ? 220 : 40;
    }
  }
  vtkNew<vtkTexture> texture;
  texture->SetInputData(image);
  texture->InterpolateOn();
  texture->RepeatOn();
  vtkNew<vtkSkybox> skybox;
  skybox->SetTexture(texture);
  skybox->SetProjectionToSphere();

  vtkNew<vtkRenderWindow> window;
  window->SetMultiSamples(0);
  window->SetSize(300, 300);
  window->SetNumberOfLayers(2);

  vtkNew<vtkSphereSource> sphere;
  vtkNew<vtkPolyDataMapper> mapper;
  mapper->SetInputConnection(sphere->GetOutputPort());
  vtkNew<vtkActor> actor;
  actor->SetMapper(mapper);
  actor->GetProperty()->SetColor(1.0, 1.0, 1.0);
  vtkNew<vtkRenderer> lower;
  lower->AddActor(actor);
  lower->ResetCamera();
  window->AddRenderer(lower);

  vtkNew<vtkRenderer> upper;
  upper->SetLayer(1);
  upper->AddActor(skybox);
  upper->SetSkyboxBlurRadius(40.0f);
  upper->SkyboxBlurEnabledOn();
  upper->PreserveDepthBufferOn();
  window->AddRenderer(upper);

  bool success = true;
  for (const bool erase : { true, false })
  {
    upper->SetErase(erase);
    actor->VisibilityOff();
    const std::vector<unsigned char> expected = Capture(window);
    actor->VisibilityOn();
    success &= Check(erase ? "Preserving the depth buffer" : "Without erasing the viewport",
      Capture(window), expected, 1);
  }
  return success ? EXIT_SUCCESS : EXIT_FAILURE;
}
