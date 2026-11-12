// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
// Test that vtkExodusIIWriter writes the element blocks, node sets and side sets of a
// vtkPartitionedDataSetCollection converted from the vtkExodusIIReader output.

#include "vtkDataAssembly.h"
#include "vtkDataAssemblyUtilities.h"
#include "vtkExodusIIReader.h"
#include "vtkExodusIIWriter.h"
#include "vtkMultiBlockDataSet.h"
#include "vtkNew.h"
#include "vtkPartitionedDataSetCollection.h"
#include "vtkTestUtilities.h"

#include <iostream>
#include <string>

namespace
{
void ReadWithSets(vtkExodusIIReader* reader, const char* fileName)
{
  reader->SetFileName(fileName);
  reader->UpdateInformation();
  for (int type : { vtkExodusIIReader::NODE_SET, vtkExodusIIReader::SIDE_SET })
  {
    for (int i = 0; i < reader->GetNumberOfObjects(type); ++i)
    {
      reader->SetObjectStatus(type, i, 1);
    }
  }
  reader->GenerateGlobalNodeIdArrayOn();
  reader->GenerateGlobalElementIdArrayOn();
  reader->Update();
}

bool CheckCount(const char* what, int expected, int actual)
{
  if (expected != actual)
  {
    std::cerr << "Expected " << expected << " " << what << ", got " << actual << std::endl;
    return false;
  }
  return true;
}
}

int TestExodusWriterPartitioned(int argc, char* argv[])
{
  char* inputFile = vtkTestUtilities::ExpandDataFileName(argc, argv, "Data/can.ex2");
  vtkNew<vtkExodusIIReader> reader;
  ReadWithSets(reader, inputFile);
  delete[] inputFile;

  vtkNew<vtkDataAssembly> hierarchy;
  vtkNew<vtkPartitionedDataSetCollection> pdc;
  if (!vtkDataAssemblyUtilities::GenerateHierarchy(reader->GetOutput(), hierarchy, pdc))
  {
    std::cerr << "Cannot convert the reader output to a vtkPartitionedDataSetCollection"
              << std::endl;
    return EXIT_FAILURE;
  }

  char* tempDir =
    vtkTestUtilities::GetArgOrEnvOrDefault("-T", argc, argv, "VTK_TEMP_DIR", "Testing/Temporary");
  const std::string outputFile = std::string(tempDir) + "/TestExodusWriterPartitioned.ex2";
  delete[] tempDir;

  vtkNew<vtkExodusIIWriter> writer;
  writer->SetInputData(pdc);
  writer->SetFileName(outputFile.c_str());
  writer->Write();

  vtkNew<vtkExodusIIReader> outputReader;
  ReadWithSets(outputReader, outputFile.c_str());

  bool ok = CheckCount("element blocks", reader->GetNumberOfElementBlockArrays(),
    outputReader->GetNumberOfElementBlockArrays());
  ok &= CheckCount(
    "node sets", reader->GetNumberOfNodeSetArrays(), outputReader->GetNumberOfNodeSetArrays());
  ok &= CheckCount(
    "side sets", reader->GetNumberOfSideSetArrays(), outputReader->GetNumberOfSideSetArrays());
  ok &= CheckCount("cells", static_cast<int>(reader->GetOutput()->GetNumberOfCells()),
    static_cast<int>(outputReader->GetOutput()->GetNumberOfCells()));
  return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
