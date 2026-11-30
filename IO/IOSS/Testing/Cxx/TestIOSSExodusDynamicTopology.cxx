// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * Reads Exodus files with dynamic topology, where the mesh changes between topology epochs. The
 * epochs are stored as groups of a single file, as a series of files and as a limited number of
 * files that are reused.
 *
 * The files have the element blocks block_1, block_2 and block_3, and these epochs:
 *   epoch 1: {1}        elements per block, times 0, 1
 *   epoch 2: {2, 1}     times 2, 3, 4
 *   epoch 3: {1, 3, 2}  times 5, 6
 *   epoch 4: {2}        time 7
 * The cell array "elem_field" is the element id + 100 * time.
 *
 * The files were generated with the dynamic topology output of the Ioss library, with a program
 * based on seacas' UnitTestDynamicTopology.C.
 *
 * The test also runs in parallel. The files have fewer cells than ranks, so some ranks do not own
 * any cell of a block, and the cells are counted over all the ranks.
 */
#include <vtkCellData.h>
#include <vtkCommunicator.h>
#include <vtkDataArray.h>
#include <vtkDataSet.h>
#include <vtkIOSSReader.h>
#include <vtkInformation.h>
#include <vtkLogger.h>
#include <vtkMultiProcessController.h>
#include <vtkNew.h>
#include <vtkPartitionedDataSet.h>
#include <vtkPartitionedDataSetCollection.h>
#include <vtkStreamingDemandDrivenPipeline.h>
#include <vtkTestUtilities.h>

#include <array>
#include <cmath>
#include <string>
#include <vector>

#if VTK_MODULE_ENABLE_VTK_ParallelMPI
#include <vtkMPIController.h>
#else
#include <vtkDummyController.h>
#endif

namespace
{
struct Step
{
  double Time;
  // Number of cells of block_1, block_2 and block_3.
  std::array<int, 3> CellCounts;
};

// Cells of every block at each time of the files.
const std::vector<Step> Steps = { { 0, { 1, 0, 0 } }, { 1, { 1, 0, 0 } }, { 2, { 2, 1, 0 } },
  { 3, { 2, 1, 0 } }, { 4, { 2, 1, 0 } }, { 5, { 1, 3, 2 } }, { 6, { 1, 3, 2 } },
  { 7, { 2, 0, 0 } } };

// Every rank returns the same result, so that they all go on to the same collective calls.
bool CheckStep(vtkIOSSReader* reader, vtkMultiProcessController* contr, const Step& step,
  const std::string& fname)
{
  // Every rank asks for its own piece, as it does in a parallel pipeline.
  reader->UpdateTimeStep(step.Time, contr->GetLocalProcessId(), contr->GetNumberOfProcesses());
  auto pdc = vtkPartitionedDataSetCollection::SafeDownCast(reader->GetOutputDataObject(0));

  int localOk = 1;
  std::array<long long, 3> localCellCounts = { 0, 0, 0 };
  if (!pdc || pdc->GetNumberOfPartitionedDataSets() != 3)
  {
    vtkLogF(ERROR, "%s: the output at time %g should have the 3 element blocks of all epochs",
      fname.c_str(), step.Time);
    localOk = 0;
  }
  else
  {
    for (unsigned int block = 0; block < 3; ++block)
    {
      auto pd = pdc->GetPartitionedDataSet(block);
      for (unsigned int part = 0; pd && part < pd->GetNumberOfPartitions(); ++part)
      {
        auto ds = pd->GetPartition(part);
        if (!ds)
        {
          continue;
        }
        localCellCounts[block] += ds->GetNumberOfCells();

        auto field = ds->GetCellData()->GetArray("elem_field");
        auto ids = ds->GetCellData()->GetArray("ids");
        if (ds->GetNumberOfCells() > 0 && (!field || !ids))
        {
          vtkLogF(ERROR, "%s: block_%u at time %g has no field or ids", fname.c_str(), block + 1,
            step.Time);
          localOk = 0;
          continue;
        }
        for (vtkIdType cc = 0; cc < ds->GetNumberOfCells(); ++cc)
        {
          const double expected = ids->GetComponent(cc, 0) + 100 * step.Time;
          if (std::fabs(field->GetComponent(cc, 0) - expected) > 1e-6)
          {
            vtkLogF(ERROR,
              "%s: block_%u at time %g, cell %lld has the wrong field value %g, not %g",
              fname.c_str(), block + 1, step.Time, static_cast<long long>(cc),
              field->GetComponent(cc, 0), expected);
            localOk = 0;
            break;
          }
        }
      }
    }
  }

  int ok = 1;
  contr->AllReduce(&localOk, &ok, 1, vtkCommunicator::MIN_OP);
  std::array<long long, 3> cellCounts = { 0, 0, 0 };
  contr->AllReduce(localCellCounts.data(), cellCounts.data(), 3, vtkCommunicator::SUM_OP);
  if (!ok)
  {
    return false;
  }
  for (unsigned int block = 0; block < 3; ++block)
  {
    if (cellCounts[block] != step.CellCounts[block])
    {
      vtkLogF(ERROR, "%s: block_%u at time %g has %lld cells, not %d. Rank %d has %lld.",
        fname.c_str(), block + 1, step.Time, cellCounts[block], step.CellCounts[block],
        contr->GetLocalProcessId(), localCellCounts[block]);
      return false;
    }
  }
  return true;
}

bool CheckReader(vtkIOSSReader* reader, vtkMultiProcessController* contr, const std::string& fname,
  const std::vector<double>& times)
{
  reader->UpdateInformation();

  auto timeSteps =
    reader->GetOutputInformation(0)->Get(vtkStreamingDemandDrivenPipeline::TIME_STEPS());
  const int numberOfTimeSteps =
    reader->GetOutputInformation(0)->Length(vtkStreamingDemandDrivenPipeline::TIME_STEPS());
  if (numberOfTimeSteps != static_cast<int>(times.size()))
  {
    vtkLogF(ERROR, "%s: %d time steps found, not %d", fname.c_str(), numberOfTimeSteps,
      static_cast<int>(times.size()));
    return false;
  }
  for (int cc = 0; cc < numberOfTimeSteps; ++cc)
  {
    if (timeSteps[cc] != times[cc])
    {
      vtkLogF(
        ERROR, "%s: the time step %d is %g, not %g", fname.c_str(), cc, timeSteps[cc], times[cc]);
      return false;
    }
  }

  // Read the times in an order that goes through the epochs forward and backward, and that
  // repeats times, to check that the right epoch is read each time.
  std::vector<double> order = times;
  order.insert(order.end(), times.rbegin(), times.rend());
  order.push_back(times.front());
  for (const double time : order)
  {
    for (const auto& step : Steps)
    {
      if (step.Time == time && !CheckStep(reader, contr, step, fname))
      {
        return false;
      }
    }
  }
  return true;
}

bool CheckFile(int argc, char* argv[], vtkMultiProcessController* contr, const std::string& name,
  const std::vector<double>& times)
{
  char* fnameC = vtkTestUtilities::ExpandDataFileName(argc, argv, name.c_str());
  const std::string fname(fnameC);
  delete[] fnameC;

  vtkNew<vtkIOSSReader> reader;
  reader->SetFileName(fname.c_str());
  reader->SetController(contr);
  const bool ok = CheckReader(reader, contr, fname, times);
  reader->SetController(nullptr);
  return ok;
}
}

int TestIOSSExodusDynamicTopology(int argc, char* argv[])
{
#if VTK_MODULE_ENABLE_VTK_ParallelMPI
  vtkMPIController* contr = vtkMPIController::New();
#else
  vtkDummyController* contr = vtkDummyController::New();
#endif
  contr->Initialize(&argc, &argv);
  vtkMultiProcessController::SetGlobalController(contr);

  // The epochs are the groups of a single file.
  bool ok = CheckFile(
    argc, argv, contr, "Data/Exodus/DynamicTopology/dtio_groups.g", { 0, 1, 2, 3, 4, 5, 6, 7 });

  // The epochs are in a series of files, which are found from the first one.
  ok &= CheckFile(
    argc, argv, contr, "Data/Exodus/DynamicTopology/dtio_linear.g", { 0, 1, 2, 3, 4, 5, 6, 7 });

  // Four files are reused for the epochs: the file -A keeps epoch 1 (times 0 and 1), -C keeps
  // epoch 4 (time 7) after overwriting epoch 2, and -D keeps epoch 3 (times 5 and 6). The files
  // are found from any of them, and their times are not in the order of their names.
  ok &=
    CheckFile(argc, argv, contr, "Data/Exodus/DynamicTopology/dtio_cyclic.g-C", { 0, 1, 5, 6, 7 });

  vtkMultiProcessController::SetGlobalController(nullptr);
  contr->Finalize();
  contr->Delete();
  return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
