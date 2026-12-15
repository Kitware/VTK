// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * Check that composite datasets are restored with their blocks, block names and data assembly.
 */

#include "vtkCompositeDataSet.h"
#include "vtkConvertToMultiBlockDataSet.h"
#include "vtkDataAssembly.h"
#include "vtkInformation.h"
#include "vtkMultiBlockDataSet.h"
#include "vtkNew.h"
#include "vtkPartitionedDataSetCollection.h"
#include "vtkPartitionedDataSetCollectionSource.h"
#include "vtkTestSerDesSession.h"
#include "vtkTestUtilities.h"

#include <cstdlib>
#include <iostream>
#include <string>

namespace
{
#define CHECK(condition)                                                                           \
  if (!(condition))                                                                                \
  {                                                                                                \
    std::cerr << "Line " << __LINE__ << ": check failed: " #condition << std::endl;                \
    return false;                                                                                  \
  }

template <typename T>
bool TestRoundTrip(T* dataSet, unsigned int numberOfBlocks)
{
  auto received = vtkTestSerDesSession().Send(dataSet);
  CHECK(received);
  CHECK(vtkTestUtilities::CompareDataObjects(dataSet, received));
  // CompareDataObjects does not look at the names.
  for (unsigned int i = 0; i < numberOfBlocks; ++i)
  {
    CHECK(received->HasMetaData(i));
    const char* name = received->GetMetaData(i)->Get(vtkCompositeDataSet::NAME());
    CHECK(name && std::string(name) == dataSet->GetMetaData(i)->Get(vtkCompositeDataSet::NAME()));
  }
  return true;
}
}

int TestCompositeDataSetSerDes(int, char*[])
{
  const int numberOfShapes = 12;
  vtkNew<vtkPartitionedDataSetCollectionSource> source;
  source->SetNumberOfShapes(numberOfShapes);
  vtkNew<vtkConvertToMultiBlockDataSet> converter;
  converter->SetInputConnection(source->GetOutputPort());
  converter->Update();

  auto* collection = vtkPartitionedDataSetCollection::SafeDownCast(source->GetOutputDataObject(0));
  auto* multiBlock = vtkMultiBlockDataSet::SafeDownCast(converter->GetOutputDataObject(0));
  bool success = true;
  success &= TestRoundTrip(collection, numberOfShapes);
  success &= TestRoundTrip(multiBlock, numberOfShapes);
  return success ? EXIT_SUCCESS : EXIT_FAILURE;
}
