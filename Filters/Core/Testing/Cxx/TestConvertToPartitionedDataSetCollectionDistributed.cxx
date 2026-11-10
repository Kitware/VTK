// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
// Converts a distributed vtkMultiBlockDataSet, where each block is non-null on
// one rank only, and checks that the vtkPartitionedDataSetCollection has the
// same structure on all ranks.
#include "vtkCommunicator.h"
#include "vtkConvertToPartitionedDataSetCollection.h"
#include "vtkMPIController.h"
#include "vtkMultiBlockDataSet.h"
#include "vtkMultiPieceDataSet.h"
#include "vtkNew.h"
#include "vtkPartitionedDataSetCollection.h"
#include "vtkPolyData.h"
#include "vtkSmartPointer.h"

#include <cstdlib>
#include <iostream>
#include <vector>

namespace
{
// Leaf blocks, a nested multiblock with leaf blocks, a multipiece with one
// piece per rank, and an empty multipiece. Each leaf block and each piece is
// non-null on one rank only.
vtkSmartPointer<vtkMultiBlockDataSet> MakeDistributedMultiBlock(int rank, int numRanks)
{
  auto mb = vtkSmartPointer<vtkMultiBlockDataSet>::New();
  unsigned int index = 0;
  for (int i = 0; i < 2 * numRanks; ++i, ++index)
  {
    mb->SetBlock(index, i % numRanks == rank ? vtkNew<vtkPolyData>().GetPointer() : nullptr);
  }

  vtkNew<vtkMultiBlockDataSet> nested;
  for (int i = 0; i < numRanks; ++i)
  {
    nested->SetBlock(i, i == rank ? vtkNew<vtkPolyData>().GetPointer() : nullptr);
  }
  mb->SetBlock(index++, nested);

  vtkNew<vtkMultiPieceDataSet> pieces;
  pieces->SetNumberOfPieces(numRanks);
  pieces->SetPiece(rank, vtkNew<vtkPolyData>());
  mb->SetBlock(index++, pieces);

  vtkNew<vtkMultiPieceDataSet> emptyPieces;
  mb->SetBlock(index, emptyPieces);
  return mb;
}

// The number of partitioned datasets, followed by the number of partitions of
// each one.
std::vector<int> GetStructure(vtkPartitionedDataSetCollection* pdc)
{
  std::vector<int> structure{ static_cast<int>(pdc->GetNumberOfPartitionedDataSets()) };
  for (unsigned int i = 0; i < pdc->GetNumberOfPartitionedDataSets(); ++i)
  {
    structure.push_back(static_cast<int>(pdc->GetNumberOfPartitions(i)));
  }
  return structure;
}

bool IsSameOnAllRanks(vtkMultiProcessController* controller, const std::vector<int>& structure)
{
  int size = static_cast<int>(structure.size());
  int minSize = 0;
  int maxSize = 0;
  controller->AllReduce(&size, &minSize, 1, vtkCommunicator::MIN_OP);
  controller->AllReduce(&size, &maxSize, 1, vtkCommunicator::MAX_OP);
  if (minSize != maxSize)
  {
    return false;
  }
  std::vector<int> minValues(size);
  std::vector<int> maxValues(size);
  controller->AllReduce(structure.data(), minValues.data(), size, vtkCommunicator::MIN_OP);
  controller->AllReduce(structure.data(), maxValues.data(), size, vtkCommunicator::MAX_OP);
  return minValues == maxValues;
}

// Expected structure: 2 * numRanks leaf blocks and numRanks nested leaf
// blocks with one partition each, the multipiece with numRanks partitions,
// and the empty multipiece without partitions.
std::vector<int> GetExpectedStructure(int numRanks)
{
  std::vector<int> structure{ 3 * numRanks + 2 };
  structure.insert(structure.end(), 3 * numRanks, 1);
  structure.push_back(numRanks);
  structure.push_back(0);
  return structure;
}
}

int TestConvertToPartitionedDataSetCollectionDistributed(int argc, char* argv[])
{
  vtkNew<vtkMPIController> controller;
  controller->Initialize(&argc, &argv);
  vtkMultiProcessController::SetGlobalController(controller);

  const int rank = controller->GetLocalProcessId();
  const int numRanks = controller->GetNumberOfProcesses();

  vtkNew<vtkConvertToPartitionedDataSetCollection> converter;
  converter->SetInputDataObject(::MakeDistributedMultiBlock(rank, numRanks));
  converter->Update();
  const std::vector<int> structure = ::GetStructure(converter->GetOutput());

  int errors = 0;
  if (!::IsSameOnAllRanks(controller, structure))
  {
    std::cerr << "Rank " << rank << ": the structure differs between ranks" << std::endl;
    ++errors;
  }
  if (structure != ::GetExpectedStructure(numRanks))
  {
    std::cerr << "Rank " << rank << ": unexpected structure" << std::endl;
    ++errors;
  }

  int globalErrors = 0;
  controller->AllReduce(&errors, &globalErrors, 1, vtkCommunicator::SUM_OP);
  controller->Finalize();
  return globalErrors == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
