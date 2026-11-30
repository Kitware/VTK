// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "vtkDataAssembly.h"
#include "vtkLocatorRepresentationFilter.h"
#include "vtkLogger.h"
#include "vtkNew.h"
#include "vtkOBBTree.h"
#include "vtkPartitionedDataSet.h"
#include "vtkPartitionedDataSetCollection.h"
#include "vtkPointLocator.h"
#include "vtkPolyData.h"
#include "vtkSphereSource.h"

#include <string>

namespace
{
// The polydata of an entry, null if it has none.
vtkPolyData* GetRepresentation(vtkPartitionedDataSetCollection* output, unsigned int entry)
{
  return vtkPolyData::SafeDownCast(output->GetPartition(entry, 0));
}

// The entry of the node with the given name, -1 if there is none.
int GetEntry(vtkPartitionedDataSetCollection* output, const char* name)
{
  vtkDataAssembly* assembly = output->GetDataAssembly();
  const int node = assembly->GetFirstNodeByPath((std::string("/Root/") + name).c_str());
  if (node < 0)
  {
    return -1;
  }
  const auto indices = assembly->GetDataSetIndices(node, false);
  return indices.size() != 1 ? -1 : static_cast<int>(indices[0]);
}

bool TestOBBTree()
{
  vtkNew<vtkSphereSource> sphere;
  sphere->SetThetaResolution(40);
  sphere->SetPhiResolution(40);

  vtkNew<vtkOBBTree> obb;
  obb->SetMaxLevel(4);
  obb->SetNumberOfCellsPerNode(10);
  obb->AutomaticOff();

  vtkNew<vtkLocatorRepresentationFilter> filter;
  filter->SetInputConnection(sphere->GetOutputPort());
  filter->SetLocator(obb);
  filter->AddLevel(0);
  filter->AddLevel(2);
  filter->AddLevel(1000); // deeper than the tree, so skipped
  filter->GenerateLeavesOn();
  filter->Update();

  auto* output = filter->GetOutput();
  if (filter->GetMaximumLevel() != obb->GetLevel() || obb->GetLevel() <= 2)
  {
    vtkLog(ERROR, "The maximum level is not the level of the locator.");
    return false;
  }
  if (output->GetNumberOfPartitionedDataSets() != 3)
  {
    vtkLog(ERROR,
      "Expected the levels 0 and 2 and the leaves, not " << output->GetNumberOfPartitionedDataSets()
                                                         << " entries.");
    return false;
  }
  if (GetEntry(output, "Level0") != 0 || GetEntry(output, "Level2") != 1 ||
    GetEntry(output, "Leaves") != 2 || GetEntry(output, "Level1000") != -1)
  {
    vtkLog(ERROR, "The assembly does not name the entries.");
    return false;
  }

  // Each entry holds what the locator generates for its level.
  const int levels[] = { 0, 2, -1 };
  for (unsigned int entry = 0; entry < 3; ++entry)
  {
    vtkPolyData* representation = GetRepresentation(output, entry);
    vtkNew<vtkPolyData> expected;
    obb->GenerateRepresentation(levels[entry], expected);
    if (output->GetNumberOfPartitions(entry) != 1 || !representation ||
      representation->GetNumberOfPoints() == 0 ||
      representation->GetNumberOfPoints() != expected->GetNumberOfPoints() ||
      representation->GetNumberOfCells() != expected->GetNumberOfCells())
    {
      vtkLog(
        ERROR, "Entry " << entry << " is not the representation of level " << levels[entry] << ".");
      return false;
    }
  }

  // A new level, then no leaves, change the output.
  filter->AddLevel(1);
  filter->GenerateLeavesOff();
  filter->Update();
  if (output->GetNumberOfPartitionedDataSets() != 3 || GetEntry(output, "Level1") != 1 ||
    GetEntry(output, "Level2") != 2 || GetEntry(output, "Leaves") != -1)
  {
    vtkLog(ERROR, "The output did not follow AddLevel and GenerateLeaves.");
    return false;
  }

  filter->RemoveAllLevels();
  filter->Update();
  const bool success = output->GetNumberOfPartitionedDataSets() == 0;
  vtkLogIf(ERROR, !success, "RemoveAllLevels left entries.");
  return success;
}

bool TestPointLocator()
{
  vtkNew<vtkSphereSource> sphere;
  vtkNew<vtkPointLocator> locator;

  vtkNew<vtkLocatorRepresentationFilter> filter;
  filter->SetInputConnection(sphere->GetOutputPort());
  filter->SetLocator(locator);
  filter->GenerateLeavesOn();
  filter->Update();

  auto* output = filter->GetOutput();
  vtkPolyData* leaves = GetRepresentation(output, 0);
  const bool success = output->GetNumberOfPartitionedDataSets() == 1 &&
    GetEntry(output, "Leaves") == 0 && leaves && leaves->GetNumberOfPoints() > 0;
  vtkLogIf(ERROR, !success, "A point locator gave no leaves.");
  return success;
}
}

int TestLocatorRepresentationFilter(int, char*[])
{
  bool success = ::TestOBBTree();
  success &= ::TestPointLocator();
  return success ? EXIT_SUCCESS : EXIT_FAILURE;
}
