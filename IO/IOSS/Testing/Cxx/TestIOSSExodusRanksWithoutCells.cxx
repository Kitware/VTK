// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * Reads a single Exodus file that IOSS decomposes across the ranks, where some ranks do not own
 * any cell of a block. surface.exo has four element blocks of 56, 144, 1336 and 512 cells, in this
 * order. The cells are split among the ranks in contiguous parts, so with four ranks the first
 * block is only on the first rank, and the reading used to hang. See paraview/paraview#23475.
 */
#include <vtkCommunicator.h>
#include <vtkDataSet.h>
#include <vtkIOSSReader.h>
#include <vtkInformation.h>
#include <vtkLogger.h>
#include <vtkMPIController.h>
#include <vtkNew.h>
#include <vtkPartitionedDataSet.h>
#include <vtkPartitionedDataSetCollection.h>
#include <vtkStreamingDemandDrivenPipeline.h>
#include <vtkStringFormatter.h>
#include <vtkTestUtilities.h>

#include <string>
#include <vector>

namespace
{
const std::vector<long long> BlockCellCounts = { 56, 144, 1336, 512 };

// Counts the cells of every entry of the output, over all the ranks. The cells of this rank are
// also returned.
std::vector<long long> GetCellCounts(
  vtkIOSSReader* reader, vtkMultiProcessController* contr, std::vector<long long>& localCounts)
{
  auto pdc = vtkPartitionedDataSetCollection::SafeDownCast(reader->GetOutputDataObject(0));
  const unsigned int numberOfEntries = pdc ? pdc->GetNumberOfPartitionedDataSets() : 0;

  // The ranks agree on the number of entries, since they all read the same blocks.
  localCounts.assign(numberOfEntries, 0);
  std::vector<long long> counts(numberOfEntries, 0);
  for (unsigned int cc = 0; cc < numberOfEntries; ++cc)
  {
    auto pd = pdc->GetPartitionedDataSet(cc);
    for (unsigned int part = 0; pd && part < pd->GetNumberOfPartitions(); ++part)
    {
      auto ds = pd->GetPartition(part);
      localCounts[cc] += ds ? ds->GetNumberOfCells() : 0;
    }
  }
  if (numberOfEntries > 0)
  {
    contr->AllReduce(localCounts.data(), counts.data(), numberOfEntries, vtkCommunicator::SUM_OP);
  }
  return counts;
}

bool CheckTimeSteps(vtkIOSSReader* reader, vtkMultiProcessController* contr,
  const std::vector<long long>& expectedCounts, const std::string& what)
{
  reader->UpdateInformation();
  auto timeSteps =
    reader->GetOutputInformation(0)->Get(vtkStreamingDemandDrivenPipeline::TIME_STEPS());
  const int numberOfTimeSteps =
    reader->GetOutputInformation(0)->Length(vtkStreamingDemandDrivenPipeline::TIME_STEPS());

  // The first and the last time steps, since the fields are read in each of them.
  std::vector<double> times = { numberOfTimeSteps > 0 ? timeSteps[0] : 0. };
  if (numberOfTimeSteps > 1)
  {
    times.push_back(timeSteps[numberOfTimeSteps - 1]);
  }
  for (const double time : times)
  {
    // Every rank asks for its own piece, as it does in a parallel pipeline.
    reader->UpdateTimeStep(time, contr->GetLocalProcessId(), contr->GetNumberOfProcesses());
    std::vector<long long> localCounts;
    const auto counts = GetCellCounts(reader, contr, localCounts);
    if (counts != expectedCounts)
    {
      // Every rank reports its own cells, to see how they are spread.
      std::string local;
      for (const auto count : localCounts)
      {
        local += (local.empty() ? "" : ", ") + vtk::to_string(count);
      }
      vtkLogF(ERROR,
        "%s: the cells of the entries at time %g are not the expected ones. Rank %d has {%s}.",
        what.c_str(), time, contr->GetLocalProcessId(), local.c_str());
      return false;
    }
  }
  return true;
}
}

int TestIOSSExodusRanksWithoutCells(int argc, char* argv[])
{
  vtkNew<vtkMPIController> contr;
  contr->Initialize(&argc, &argv);
  vtkMultiProcessController::SetGlobalController(contr);

  char* fnameC = vtkTestUtilities::ExpandDataFileName(argc, argv, "Data/Exodus/surface.exo");
  const std::string fname(fnameC);
  delete[] fnameC;

  bool ok = true;
  {
    vtkNew<vtkIOSSReader> reader;
    reader->SetFileName(fname.c_str());
    reader->SetController(contr);
    ok = CheckTimeSteps(reader, contr, BlockCellCounts, "element blocks");
    reader->SetController(nullptr);
  }

  // The element blocks merged in one entry, where the ranks without cells of a block can have no
  // cells at all.
  if (ok)
  {
    long long total = 0;
    for (const auto count : BlockCellCounts)
    {
      total += count;
    }
    vtkNew<vtkIOSSReader> reader;
    reader->SetFileName(fname.c_str());
    reader->SetController(contr);
    reader->SetMergeExodusEntityBlocks(true);
    ok = CheckTimeSteps(reader, contr, { total }, "merged element blocks");
    reader->SetController(nullptr);
  }

  vtkMultiProcessController::SetGlobalController(nullptr);
  contr->Finalize();
  return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
