// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
// Test that vtkXdmfWriter writes the block names of a vtkPartitionedDataSetCollection and of
// a nested vtkMultiBlockDataSet.

#include "vtkImageData.h"
#include "vtkInformation.h"
#include "vtkMultiBlockDataSet.h"
#include "vtkNew.h"
#include "vtkPartitionedDataSet.h"
#include "vtkPartitionedDataSetCollection.h"
#include "vtkTestUtilities.h"
#include "vtkXdmfReader.h"
#include "vtkXdmfWriter.h"

#include <iostream>
#include <string>

namespace
{
#define TEST_ASSERT(x)                                                                             \
  if (!(x))                                                                                        \
  {                                                                                                \
    std::cerr << "ERROR: failed at line " << __LINE__ << ": " #x << std::endl;                     \
    return false;                                                                                  \
  }

vtkSmartPointer<vtkImageData> MakeImage(int size)
{
  vtkNew<vtkImageData> image;
  image->SetDimensions(size, size, size);
  return image;
}

vtkSmartPointer<vtkMultiBlockDataSet> WriteAndRead(
  vtkDataObject* input, const std::string& fileName)
{
  vtkNew<vtkXdmfWriter> writer;
  writer->SetFileName(fileName.c_str());
  writer->SetInputData(input);
  writer->Write();

  vtkNew<vtkXdmfReader> reader;
  reader->SetFileName(fileName.c_str());
  reader->Update();
  return vtkMultiBlockDataSet::SafeDownCast(reader->GetOutputDataObject(0));
}

bool HasName(vtkMultiBlockDataSet* mb, unsigned int index, const char* name)
{
  return mb->HasMetaData(index) && mb->GetMetaData(index)->Has(vtkCompositeDataSet::NAME()) &&
    std::string(mb->GetMetaData(index)->Get(vtkCompositeDataSet::NAME())) == name;
}

bool TestPartitionedDataSetCollection(const std::string& prefix)
{
  vtkNew<vtkPartitionedDataSetCollection> pdc;
  pdc->SetPartition(0, 0, MakeImage(2));
  pdc->SetPartition(1, 0, MakeImage(2));
  pdc->SetPartition(1, 1, MakeImage(3));
  pdc->GetMetaData(0u)->Set(vtkCompositeDataSet::NAME(), "first");
  pdc->GetMetaData(1u)->Set(vtkCompositeDataSet::NAME(), "second");

  auto output = WriteAndRead(pdc, prefix + "PDC.xmf");
  TEST_ASSERT(output != nullptr);
  TEST_ASSERT(output->GetNumberOfBlocks() == 2);
  TEST_ASSERT(HasName(output, 0, "first"));
  TEST_ASSERT(HasName(output, 1, "second"));
  auto second = vtkMultiBlockDataSet::SafeDownCast(output->GetBlock(1));
  TEST_ASSERT(second != nullptr && second->GetNumberOfBlocks() == 2);
  TEST_ASSERT(output->GetNumberOfPoints() == pdc->GetNumberOfPoints());
  return true;
}

bool TestNestedMultiBlock(const std::string& prefix)
{
  vtkNew<vtkMultiBlockDataSet> nested;
  nested->SetBlock(0, MakeImage(2));
  nested->GetMetaData(0u)->Set(vtkCompositeDataSet::NAME(), "inner");
  vtkNew<vtkMultiBlockDataSet> mb;
  mb->SetBlock(0, nested);
  mb->SetBlock(1, MakeImage(3));
  mb->GetMetaData(0u)->Set(vtkCompositeDataSet::NAME(), "nested");
  mb->GetMetaData(1u)->Set(vtkCompositeDataSet::NAME(), "leaf");

  auto output = WriteAndRead(mb, prefix + "MB.xmf");
  TEST_ASSERT(output != nullptr);
  TEST_ASSERT(output->GetNumberOfBlocks() == 2);
  TEST_ASSERT(HasName(output, 0, "nested"));
  TEST_ASSERT(HasName(output, 1, "leaf"));
  auto outputNested = vtkMultiBlockDataSet::SafeDownCast(output->GetBlock(0));
  TEST_ASSERT(outputNested != nullptr && HasName(outputNested, 0, "inner"));
  return true;
}
}

int TestXdmfWriterBlockNames(int argc, char* argv[])
{
  char* tempDir =
    vtkTestUtilities::GetArgOrEnvOrDefault("-T", argc, argv, "VTK_TEMP_DIR", "Testing/Temporary");
  const std::string prefix = std::string(tempDir) + "/TestXdmfWriterBlockNames";
  delete[] tempDir;

  return TestPartitionedDataSetCollection(prefix) && TestNestedMultiBlock(prefix) ? EXIT_SUCCESS
                                                                                  : EXIT_FAILURE;
}
