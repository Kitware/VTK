// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * Check that a texture is restored with its input image.
 */

#include "vtkFloatArray.h"
#include "vtkImageData.h"
#include "vtkNew.h"
#include "vtkPointData.h"
#include "vtkTestSerDesSession.h"
#include "vtkTestUtilities.h"
#include "vtkTexture.h"

#include <cstdlib>
#include <iostream>

int TestTextureSerDes(int, char*[])
{
  vtkNew<vtkFloatArray> scalars;
  scalars->SetName("scalars");
  scalars->SetNumberOfComponents(4);
  scalars->SetNumberOfTuples(8);
  scalars->FillComponent(0, 0.2);
  scalars->FillComponent(1, 0.4);
  scalars->FillComponent(2, 0.6);
  scalars->FillComponent(3, 1);
  vtkNew<vtkImageData> image;
  image->SetDimensions(2, 2, 2);
  image->GetPointData()->SetScalars(scalars);
  vtkNew<vtkTexture> texture;
  texture->SetInputData(image);

  auto received = vtkTestSerDesSession().Send(texture.Get());
  if (!received || !received->GetInput())
  {
    std::cerr << "The texture or its input was not restored" << std::endl;
    return EXIT_FAILURE;
  }
  return vtkTestUtilities::CompareDataObjects(image, received->GetInput()) ? EXIT_SUCCESS
                                                                           : EXIT_FAILURE;
}
