// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
// Test reading a CGNS file in which the zones change with time, as described
// by BaseIterativeData_t/NumberOfZones and BaseIterativeData_t/ZonePointers.
// The file contains 4 zones and 3 time steps:
//   t=0.0 : "Interface_0"            (1 triangle)
//   t=0.5 : "Interface_1"            (2 triangles)
//   t=1.0 : "Interface_2", "Drop_2"  (3 and 1 triangles)
// Only the zones listed in ZonePointers for the requested time must be read.
#include "vtkCGNSReader.h"
#include "vtkCompositeDataSet.h"
#include "vtkInformation.h"
#include "vtkMultiBlockDataSet.h"
#include "vtkNew.h"
#include "vtkStreamingDemandDrivenPipeline.h"
#include "vtkTestUtilities.h"
#include "vtkUnstructuredGrid.h"

#include <iostream>
#include <string>
#include <utility>
#include <vector>

namespace
{
bool CheckTimeStep(vtkCGNSReader* reader, double time,
  const std::vector<std::pair<std::string, vtkIdType>>& expectedZones)
{
  reader->UpdateTimeStep(time);
  vtkMultiBlockDataSet* base = vtkMultiBlockDataSet::SafeDownCast(reader->GetOutput()->GetBlock(0));
  if (!base)
  {
    std::cerr << "Missing base block at time " << time << std::endl;
    return false;
  }
  if (base->GetNumberOfBlocks() != expectedZones.size())
  {
    std::cerr << "Expected " << expectedZones.size() << " zones at time " << time << ", got "
              << base->GetNumberOfBlocks() << std::endl;
    return false;
  }
  for (unsigned int i = 0; i < base->GetNumberOfBlocks(); ++i)
  {
    const char* name = base->GetMetaData(i)->Get(vtkCompositeDataSet::NAME());
    auto ug = vtkUnstructuredGrid::SafeDownCast(base->GetBlock(i));
    if (!name || expectedZones[i].first != name || !ug ||
      ug->GetNumberOfCells() != expectedZones[i].second)
    {
      std::cerr << "Unexpected zone #" << i << " at time " << time << ": expected "
                << expectedZones[i].first << " with " << expectedZones[i].second << " cells"
                << std::endl;
      return false;
    }
  }
  return true;
}
}

int TestCGNSReaderZonePointers(int argc, char* argv[])
{
  char* fname = vtkTestUtilities::ExpandDataFileName(argc, argv, "Data/ZonePointers.cgns");
  std::string filename = fname ? fname : "";
  delete[] fname;

  vtkNew<vtkCGNSReader> reader;
  reader->SetFileName(filename.c_str());
  reader->UpdateInformation();

  vtkInformation* outInfo = reader->GetOutputInformation(0);
  if (outInfo->Length(vtkStreamingDemandDrivenPipeline::TIME_STEPS()) != 3)
  {
    std::cerr << "Expected 3 time steps." << std::endl;
    return EXIT_FAILURE;
  }

  if (!CheckTimeStep(reader, 0.0, { { "Interface_0", 1 } }) ||
    !CheckTimeStep(reader, 0.5, { { "Interface_1", 2 } }) ||
    !CheckTimeStep(reader, 1.0, { { "Interface_2", 3 }, { "Drop_2", 1 } }) ||
    // Going back in time must work as well
    !CheckTimeStep(reader, 0.0, { { "Interface_0", 1 } }))
  {
    return EXIT_FAILURE;
  }

  return EXIT_SUCCESS;
}
