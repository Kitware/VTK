// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#include "vtkCommunicator.h"
#include "vtkDataAssembly.h"
#include "vtkDataObjectTreeRange.h"
#include "vtkDistributedDataFilter.h"
#include "vtkImageData.h"
#include "vtkMPIController.h"
#include "vtkMultiBlockDataSet.h"
#include "vtkMultiProcessController.h"
#include "vtkNew.h"
#include "vtkPartitionedDataSet.h"
#include "vtkPartitionedDataSetCollection.h"
#include "vtkSmartPointer.h"
#include "vtkTestUtilities.h"
#include "vtkUnstructuredGrid.h"
#include "vtkXMLUnstructuredGridReader.h"

#include <string>

void AbortTest(vtkMPIController* controller, const std::string& message)
{
  if (controller->GetLocalProcessId() == 0)
  {
    vtkErrorWithObjectMacro(nullptr, << message);
  }
  controller->Finalize();
  exit(EXIT_FAILURE);
}

namespace
{
vtkSmartPointer<vtkImageData> MakeGrid(int rank, int index)
{
  auto grid = vtkSmartPointer<vtkImageData>::New();
  grid->SetDimensions(4, 4, 4);
  grid->SetOrigin(4.0 * index, 4.0 * rank, 0.0);
  return grid;
}

vtkSmartPointer<vtkDataObject> Redistribute(vtkDataObject* input)
{
  vtkNew<vtkDistributedDataFilter> d3;
  d3->SetInputData(input);
  d3->Update();
  return d3->GetOutputDataObject(0);
}

vtkIdType CountCells(vtkMultiProcessController* controller, vtkDataObjectTree* tree)
{
  vtkIdType local = 0;
  using Opts = vtk::DataObjectTreeOptions;
  for (vtkDataObject* leaf :
    vtk::Range(tree, Opts::SkipEmptyNodes | Opts::VisitOnlyLeaves | Opts::TraverseSubTree))
  {
    local += vtkDataSet::SafeDownCast(leaf)->GetNumberOfCells();
  }
  vtkIdType global = 0;
  controller->AllReduce(&local, &global, 1, vtkCommunicator::SUM_OP);
  return global;
}

// A vtkPartitionedDataSetCollection keeps its type and assembly, and each entry gets the
// same number of partitions on all ranks. Entry 0 has rank + 1 partitions, entry 1 has one.
bool CheckPartitionedDataSetCollection(vtkMultiProcessController* controller)
{
  const int rank = controller->GetLocalProcessId();
  vtkNew<vtkPartitionedDataSetCollection> input;
  input->SetNumberOfPartitionedDataSets(2);
  for (int index = 0; index <= rank; ++index)
  {
    input->SetPartition(0, index, ::MakeGrid(rank, index));
  }
  input->SetPartition(1, 0, ::MakeGrid(rank, 0));
  vtkNew<vtkDataAssembly> assembly;
  const int node = assembly->AddNode("first");
  assembly->AddDataSetIndex(node, 0);
  input->SetDataAssembly(assembly);

  auto redistributed = ::Redistribute(input);
  auto output = vtkPartitionedDataSetCollection::SafeDownCast(redistributed);
  if (!output || output->GetNumberOfPartitionedDataSets() != 2 || !output->GetDataAssembly() ||
    output->GetDataAssembly()->FindFirstNodeWithName("first") == -1)
  {
    return false;
  }
  const unsigned int counts[2] = { output->GetNumberOfPartitions(0),
    output->GetNumberOfPartitions(1) };
  unsigned int maxCounts[2];
  controller->AllReduce(counts, maxCounts, 2, vtkCommunicator::MAX_OP);
  return counts[0] == static_cast<unsigned int>(controller->GetNumberOfProcesses()) &&
    counts[0] == maxCounts[0] && counts[1] == maxCounts[1] &&
    ::CountCells(controller, input) == ::CountCells(controller, output);
}

// A vtkMultiBlockDataSet stays one.
bool CheckMultiBlockDataSet(vtkMultiProcessController* controller)
{
  const int rank = controller->GetLocalProcessId();
  vtkNew<vtkMultiBlockDataSet> input;
  input->SetBlock(0, ::MakeGrid(rank, 0));
  input->SetBlock(1, ::MakeGrid(rank, 1));
  auto redistributed = ::Redistribute(input);
  auto output = vtkMultiBlockDataSet::SafeDownCast(redistributed);
  return output && output->GetNumberOfBlocks() == 2 &&
    ::CountCells(controller, input) == ::CountCells(controller, output);
}

// A vtkPartitionedDataSet becomes the only entry of a vtkPartitionedDataSetCollection.
bool CheckPartitionedDataSet(vtkMultiProcessController* controller)
{
  vtkNew<vtkPartitionedDataSet> input;
  input->SetPartition(0, ::MakeGrid(controller->GetLocalProcessId(), 0));
  auto redistributed = ::Redistribute(input);
  auto output = vtkPartitionedDataSetCollection::SafeDownCast(redistributed);
  return output && output->GetNumberOfPartitionedDataSets() == 1 &&
    ::CountCells(controller, input) == ::CountCells(controller, output);
}
}

int TestPolyhedralMeshDistributedDataFilter(int argc, char* argv[])
{
  vtkNew<vtkMPIController> controller;
  controller->Initialize(&argc, &argv, 0);

  const int rank = controller->GetLocalProcessId();

  vtkMultiProcessController::SetGlobalController(controller);

  vtkSmartPointer<vtkUnstructuredGrid> ug;
  // Load a full polyhedral mesh on rank 0, others have an empty piece
  if (rank == 0)
  {
    vtkNew<vtkXMLUnstructuredGridReader> r;
    char* fname = vtkTestUtilities::ExpandDataFileName(argc, argv, "Data/voronoiMesh.vtu");
    r->SetFileName(fname);
    r->Update();
    ug = r->GetOutput();
    delete[] fname;
  }
  else
  {
    ug = vtkSmartPointer<vtkUnstructuredGrid>::New();
  }

  // Fetch number of cells of the full distributed mesh
  vtkIdType allNbCells = 0;
  vtkIdType localNbCells = ug->GetNumberOfCells();
  controller->AllReduce(&localNbCells, &allNbCells, 1, vtkCommunicator::SUM_OP);
  if (allNbCells == 0)
  {
    AbortTest(controller, "ERROR: Check grid failed!");
  }

  // Distribute the mesh with the D3 filter
  vtkNew<vtkDistributedDataFilter> d3;
  d3->SetInputData(ug);
  d3->SetController(controller);
  d3->SetBoundaryMode(0);
  d3->SetUseMinimalMemory(0);
  d3->SetMinimumGhostLevel(0);
  d3->Update();

  ug = vtkUnstructuredGrid::SafeDownCast(d3->GetOutput());

  // Check that each rank own a piece of the full mesh
  int success = ug->GetNumberOfCells() != 0 ? 1 : 0;
  int allsuccess = 0;
  controller->AllReduce(&success, &allsuccess, 1, vtkCommunicator::MIN_OP);
  if (allsuccess == 0)
  {
    AbortTest(controller, "ERROR: Invalid mesh distribution - some ranks have 0 cell.");
  }

  // Check that input and output distributed meshes have same number of cells
  vtkIdType allOutNbCells = 0;
  vtkIdType localOutNbCells = ug->GetNumberOfCells();
  controller->AllReduce(&localOutNbCells, &allOutNbCells, 1, vtkCommunicator::SUM_OP);
  if (allNbCells != allOutNbCells)
  {
    AbortTest(controller,
      "ERROR: Invalid mesh distribution - input and output mesh have different number of cells.");
  }

  // Check the output type and structure for composite inputs
  success = ::CheckPartitionedDataSetCollection(controller) &&
      ::CheckMultiBlockDataSet(controller) && ::CheckPartitionedDataSet(controller)
    ? 1
    : 0;
  controller->AllReduce(&success, &allsuccess, 1, vtkCommunicator::MIN_OP);
  if (allsuccess == 0)
  {
    AbortTest(controller, "ERROR: Invalid output for a composite input.");
  }

  controller->Finalize();

  return EXIT_SUCCESS;
}
