// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// Checks that a composite prop follows the alpha of its actor's texture when the image of the
// texture changes in place: its block is drawn with the opaque or the translucent geometry, and
// was left out of both when the mapper kept what it knew of the texture.

#include "vtkActor.h"
#include "vtkCompositePolyDataMapper.h"
#include "vtkImageData.h"
#include "vtkMultiBlockDataSet.h"
#include "vtkNew.h"
#include "vtkPlaneSource.h"
#include "vtkPointData.h"
#include "vtkProperty.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkTexture.h"
#include "vtkUnsignedCharArray.h"

#include <algorithm>
#include <cstdlib>
#include <iostream>

int TestCompositePolyDataMapperTextureAlpha(int, char*[])
{
  vtkNew<vtkPlaneSource> plane;
  plane->Update();
  vtkNew<vtkMultiBlockDataSet> blocks;
  blocks->SetBlock(0, plane->GetOutput());
  vtkNew<vtkCompositePolyDataMapper> mapper;
  mapper->SetInputDataObject(blocks);

  // A white image, of two texels on a side so that it is a 2D texture.
  vtkNew<vtkImageData> image;
  image->SetDimensions(2, 2, 1);
  image->AllocateScalars(VTK_UNSIGNED_CHAR, 4);
  auto* texels = static_cast<unsigned char*>(image->GetScalarPointer());
  auto setAlpha = [&](unsigned char alpha)
  {
    for (int texel = 0; texel < 4; ++texel)
    {
      const unsigned char white[4] = { 255, 255, 255, alpha };
      std::copy_n(white, 4, texels + 4 * texel);
    }
    image->GetPointData()->GetScalars()->Modified();
  };
  setAlpha(128);
  vtkNew<vtkTexture> texture;
  texture->SetInputData(image);
  texture->InterpolateOff();

  vtkNew<vtkActor> actor;
  actor->SetMapper(mapper);
  actor->SetTexture(texture);
  actor->GetProperty()->LightingOff();
  vtkNew<vtkRenderer> renderer;
  renderer->AddActor(actor);
  renderer->SetBackground(0.0, 0.0, 0.0);
  vtkNew<vtkRenderWindow> window;
  window->SetSize(100, 100);
  window->SetMultiSamples(0);
  window->AddRenderer(renderer);

  // The white plane over the black background shows the alpha of its texture.
  bool success = true;
  auto check = [&](const char* name, int expected)
  {
    window->Render();
    vtkNew<vtkUnsignedCharArray> pixel;
    window->GetRGBACharPixelData(50, 50, 50, 50, 0, pixel);
    const int value = pixel->GetValue(0);
    if (std::abs(value - expected) > 3)
    {
      std::cerr << name << ": the plane is " << value << " instead of " << expected << "."
                << std::endl;
      success = false;
    }
  };
  check("With a translucent texture", 128);
  setAlpha(255);
  check("With a texture that became opaque", 255);
  check("With an opaque texture, in the next frame", 255);
  setAlpha(128);
  check("With a texture that became translucent again", 128);
  return success ? EXIT_SUCCESS : EXIT_FAILURE;
}
