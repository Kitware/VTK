// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "vtkLogger.h"
#include "vtkMultiBlockDataSet.h"
#include "vtkNew.h"
#include "vtkPartitionedDataSet.h"
#include "vtkPolyData.h"
#include "vtkTable.h"

namespace
{
// A partition that is not a vtkDataSet, such as a vtkTable, is not null.
bool TestRemoveNullPartitions()
{
  vtkNew<vtkTable> table;
  vtkNew<vtkPolyData> polyData;
  vtkNew<vtkPartitionedDataSet> pd;
  pd->SetPartition(0, table);
  pd->SetPartition(1, nullptr);
  pd->SetPartition(2, polyData);
  pd->RemoveNullPartitions();
  if (pd->GetNumberOfPartitions() != 2 || pd->GetPartitionAsDataObject(0) != table ||
    pd->GetPartitionAsDataObject(1) != polyData)
  {
    vtkLog(ERROR, "RemoveNullPartitions removed a partition that is not null");
    return false;
  }
  return true;
}
}

//------------------------------------------------------------------------------
int TestCompositeDataSets(int, char*[])
{
  vtkNew<vtkMultiBlockDataSet> mb;
  if (!mb->SupportsGhostArray(vtkDataObject::POINT) || !mb->SupportsGhostArray(vtkDataObject::CELL))
  {
    vtkLog(ERROR, "Unexpected results on SupportsGhostArray");
    return EXIT_FAILURE;
  }

  return ::TestRemoveNullPartitions() ? EXIT_SUCCESS : EXIT_FAILURE;
}
