// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
// Test reading in parallel a CGNS file in which the zones change with time, as
// described by BaseIterativeData_t/NumberOfZones and BaseIterativeData_t/ZonePointers.
// The file contains 4 zones and 3 time steps (see TestCGNSReaderZonePointers):
//   t=0.0 : "Interface_0"            (1 triangle)
//   t=0.5 : "Interface_1"            (2 triangles)
//   t=1.0 : "Interface_2", "Drop_2"  (3 and 1 triangles)
// On every rank, the output must only contain the zones active at the requested
// time, with the same block structure. Each active zone must be read by exactly
// one rank, and the active zones must be distributed over the ranks.
#include "vtkCGNSReader.h"
#include "vtkCompositeDataSet.h"
#include "vtkDataSet.h"
#include "vtkInformation.h"
#include "vtkMPIController.h"
#include "vtkMultiBlockDataSet.h"
#include "vtkNew.h"
#include "vtkStreamingDemandDrivenPipeline.h"
#include "vtkTesting.h"

#include <iostream>
#include <string>
#include <utility>
#include <vector>

namespace
{
bool CheckTimeStep(vtkCGNSReader* reader, vtkMultiProcessController* controller, double time,
  const std::vector<std::pair<std::string, vtkIdType>>& expectedZones)
{
  const int rank = controller->GetLocalProcessId();
  const int nbRanks = controller->GetNumberOfProcesses();

  reader->UpdateTimeStep(time, rank, nbRanks, 0);

  // The block structure must be the same on all ranks
  int ok = 1;
  vtkMultiBlockDataSet* base = vtkMultiBlockDataSet::SafeDownCast(reader->GetOutput()->GetBlock(0));
  if (!base || base->GetNumberOfBlocks() != expectedZones.size())
  {
    std::cerr << "Rank " << rank << ": expected " << expectedZones.size() << " zones at time "
              << time << std::endl;
    ok = 0;
  }

  // Number of cells read locally for each zone, and number of ranks reading it
  std::vector<vtkIdType> localCells(expectedZones.size(), 0);
  std::vector<int> localReaders(expectedZones.size(), 0);
  vtkIdType localTotal = 0;
  for (unsigned int i = 0; ok && i < base->GetNumberOfBlocks(); ++i)
  {
    const char* name =
      base->HasMetaData(i) ? base->GetMetaData(i)->Get(vtkCompositeDataSet::NAME()) : nullptr;
    if (!name || expectedZones[i].first != name)
    {
      std::cerr << "Rank " << rank << ": unexpected zone #" << i << " at time " << time
                << ", expected " << expectedZones[i].first << std::endl;
      ok = 0;
      break;
    }
    auto ds = vtkDataSet::SafeDownCast(base->GetBlock(i));
    if (ds && ds->GetNumberOfCells() > 0)
    {
      localCells[i] = ds->GetNumberOfCells();
      localReaders[i] = 1;
      localTotal += localCells[i];
    }
  }

  int allOk = 0;
  controller->AllReduce(&ok, &allOk, 1, vtkCommunicator::MIN_OP);
  if (!allOk)
  {
    return false;
  }

  std::vector<vtkIdType> globalCells(expectedZones.size(), 0);
  std::vector<int> globalReaders(expectedZones.size(), 0);
  controller->AllReduce(localCells.data(), globalCells.data(),
    static_cast<vtkIdType>(localCells.size()), vtkCommunicator::SUM_OP);
  controller->AllReduce(localReaders.data(), globalReaders.data(),
    static_cast<vtkIdType>(localReaders.size()), vtkCommunicator::SUM_OP);
  for (size_t i = 0; i < expectedZones.size(); ++i)
  {
    if (globalReaders[i] != 1 || globalCells[i] != expectedZones[i].second)
    {
      if (rank == 0)
      {
        std::cerr << "Zone " << expectedZones[i].first << " at time " << time << ": read by "
                  << globalReaders[i] << " rank(s) with " << globalCells[i]
                  << " cells in total, expected 1 rank with " << expectedZones[i].second << " cells"
                  << std::endl;
      }
      return false;
    }
  }

  // With at least as many active zones as ranks, every rank must read something
  if (expectedZones.size() >= static_cast<size_t>(nbRanks))
  {
    int hasData = localTotal > 0 ? 1 : 0;
    int allHaveData = 0;
    controller->AllReduce(&hasData, &allHaveData, 1, vtkCommunicator::MIN_OP);
    if (!allHaveData)
    {
      if (rank == 0)
      {
        std::cerr << "Zones at time " << time << " are not distributed over all ranks" << std::endl;
      }
      return false;
    }
  }
  return true;
}
}

int TestCGNSReaderZonePointersMPI(int argc, char* argv[])
{
  vtkNew<vtkMPIController> controller;
  controller->Initialize(&argc, &argv);
  vtkMultiProcessController::SetGlobalController(controller);

  vtkNew<vtkTesting> testHelper;
  testHelper->AddArguments(argc, argv);
  if (!testHelper->IsFlagSpecified("-D"))
  {
    std::cerr << "Error: -D /path/to/data was not specified." << std::endl;
    controller->Finalize();
    return EXIT_FAILURE;
  }
  const std::string filename = std::string(testHelper->GetDataRoot()) + "/Data/ZonePointers.cgns";

  bool res = true;
  {
    vtkNew<vtkCGNSReader> reader;
    reader->SetController(controller);
    reader->SetFileName(filename.c_str());
    reader->UpdateInformation();

    vtkInformation* outInfo = reader->GetOutputInformation(0);
    if (outInfo->Length(vtkStreamingDemandDrivenPipeline::TIME_STEPS()) != 3)
    {
      std::cerr << "Expected 3 time steps." << std::endl;
      res = false;
    }

    res = res && CheckTimeStep(reader, controller, 0.0, { { "Interface_0", 1 } }) &&
      CheckTimeStep(reader, controller, 0.5, { { "Interface_1", 2 } }) &&
      CheckTimeStep(reader, controller, 1.0, { { "Interface_2", 3 }, { "Drop_2", 1 } }) &&
      // Going back in time must work as well
      CheckTimeStep(reader, controller, 0.0, { { "Interface_0", 1 } });
  }

  vtkMultiProcessController::SetGlobalController(nullptr);
  controller->Finalize();
  return res ? EXIT_SUCCESS : EXIT_FAILURE;
}
