// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#include "math.h"
#include "vtkPoints.h"
#include "vtkSmartPointer.h"

#include <iostream>

int TestPoints(int, char*[])
{
  vtkNew<vtkPoints> sourcePoints;
  sourcePoints->SetDataTypeToDouble();
  sourcePoints->InsertNextPoint(sqrt(2.0), sqrt(3.0), sqrt(5.0));

  vtkNew<vtkPoints> copyPoints;
  copyPoints->DeepCopyWithoutTypeConversion(sourcePoints);
  if (copyPoints->GetDataType() != VTK_DOUBLE)
  {
    std::cerr
      << "DeepCopyWithoutTypeConversion(sourcePoints) should preserve data type of source points."
      << std::endl;
    return EXIT_FAILURE;
  }
  if (copyPoints->GetNumberOfPoints() != 1)
  {
    std::cerr << "DeepCopy() does not preserve number of points." << std::endl;
    return EXIT_FAILURE;
  }
  if ((copyPoints->GetPoint(0)[0] != sqrt(2.0)) || (copyPoints->GetPoint(0)[1] != sqrt(3.0)) ||
    (copyPoints->GetPoint(0)[2] != sqrt(5.0)))
  {
    std::cerr << "DeepCopy() does not preserve data." << std::endl;
    return EXIT_FAILURE;
  }

  return EXIT_SUCCESS;
}
