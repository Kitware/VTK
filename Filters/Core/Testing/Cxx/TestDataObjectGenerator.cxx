// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
// Checks the vtkPartitionedDataSetCollection that the "PDC{}" token of
// vtkDataObjectGenerator builds.

#include "vtkDataObjectGenerator.h"
#include "vtkImageData.h"
#include "vtkNew.h"
#include "vtkPartitionedDataSetCollection.h"
#include "vtkPolyData.h"

#include <iostream>

int TestDataObjectGenerator(int, char*[])
{
  vtkNew<vtkDataObjectGenerator> generator;
  generator->SetProgram("PDC{ ID1 (PD1 PD1) () }");
  generator->Update();

  auto output = vtkPartitionedDataSetCollection::SafeDownCast(generator->GetOutputDataObject(0));
  if (!output || output->GetNumberOfPartitionedDataSets() != 3)
  {
    std::cerr << "Expected a vtkPartitionedDataSetCollection with 3 entries.\n";
    return EXIT_FAILURE;
  }
  if (output->GetNumberOfPartitions(0) != 1 ||
    !vtkImageData::SafeDownCast(output->GetPartition(0, 0)))
  {
    std::cerr << "Entry 0 should be one image data.\n";
    return EXIT_FAILURE;
  }
  if (output->GetNumberOfPartitions(1) != 2 ||
    !vtkPolyData::SafeDownCast(output->GetPartition(1, 0)) ||
    !vtkPolyData::SafeDownCast(output->GetPartition(1, 1)))
  {
    std::cerr << "Entry 1 should be two poly data.\n";
    return EXIT_FAILURE;
  }
  if (output->GetNumberOfPartitions(2) != 0)
  {
    std::cerr << "Entry 2 should have no partitions.\n";
    return EXIT_FAILURE;
  }
  return EXIT_SUCCESS;
}
