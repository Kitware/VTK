// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * Check that an object that one vtkObjectManager exports to bytes can be imported by another.
 */

#include "vtkCellArray.h"
#include "vtkFloatArray.h"
#include "vtkNew.h"
#include "vtkObjectManager.h"
#include "vtkPointData.h"
#include "vtkPoints.h"
#include "vtkPolyData.h"
#include "vtkTestUtilities.h"
#include "vtkUnsignedCharArray.h"

#include <cstdlib>
#include <iostream>

int TestExportToBytes(int, char*[])
{
  vtkNew<vtkPoints> points;
  points->InsertNextPoint(0, 0, 0);
  points->InsertNextPoint(1, 0, 0);
  points->InsertNextPoint(0, 1, 0);
  vtkNew<vtkCellArray> polys;
  polys->InsertNextCell({ 0, 1, 2 });
  vtkNew<vtkFloatArray> scalars;
  scalars->SetName("scalars");
  for (float value : { 0.5f, 1.5f, 2.5f })
  {
    scalars->InsertNextValue(value);
  }
  vtkNew<vtkPolyData> triangle;
  triangle->SetPoints(points);
  triangle->SetPolys(polys);
  triangle->GetPointData()->SetScalars(scalars);

  vtkNew<vtkObjectManager> exporter;
  vtkNew<vtkObjectManager> importer;
  if (!exporter->Initialize() || !importer->Initialize())
  {
    return EXIT_FAILURE;
  }
  exporter->RegisterObject(triangle);
  exporter->UpdateStatesFromObjects();
  const auto objects = importer->ImportFromBytes(exporter->ExportToBytes());
  if (objects.size() != 1 || !vtkPolyData::SafeDownCast(objects[0]))
  {
    std::cerr << "Expected one vtkPolyData, got " << objects.size() << " objects" << std::endl;
    return EXIT_FAILURE;
  }
  return vtkTestUtilities::CompareDataObjects(triangle, vtkPolyData::SafeDownCast(objects[0]))
    ? EXIT_SUCCESS
    : EXIT_FAILURE;
}
