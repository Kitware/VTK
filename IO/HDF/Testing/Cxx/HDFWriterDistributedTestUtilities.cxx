// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "HDFWriterDistributedTestUtilities.h"

#include "vtkCommunicator.h"
#include "vtkDataArray.h"
#include "vtkDataObjectTree.h"
#include "vtkDataSet.h"
#include "vtkFieldData.h"
#include "vtkForceStaticMesh.h"
#include "vtkHDFReader.h"
#include "vtkHDFWriter.h"
#include "vtkInformation.h"
#include "vtkLogger.h"
#include "vtkMPIController.h"
#include "vtkMultiBlockDataSet.h"
#include "vtkNew.h"
#include "vtkPartitionedDataSet.h"
#include "vtkPartitionedDataSetCollection.h"
#include "vtkPointSet.h"
#include "vtkStringFormatter.h"
#include "vtkTestUtilities.h"
#include "vtksys/SystemTools.hxx"

#include <cstdlib>
#include <iostream>
#include <numeric>
#include <utility>

namespace HDFWriterDistributedTestUtilities
{
bool WriteToFile(vtkHDFWriter* writer, vtkDataObjectAlgorithm* source, const Configuration& config,
  vtkMPIController* controller, const std::string& filebase)
{
  const std::string filename = filebase + ".vtkhdf";
  writer->SetFileName(filename.c_str());
  writer->SetUseExternalComposite(config.External & ExternalType::Composite);
  writer->SetUseExternalPartitions(config.External & ExternalType::Partitions);
  writer->SetUseExternalTimeSteps(config.External & ExternalType::Time);
  writer->SetUseExternalDistributed(
    controller->GetNumberOfProcesses() > 1 && (config.External & ExternalType::Distributed));
  const bool appendTimeStep = config.Temporal == TemporalType::AddTemporal;
  writer->SetWriteAllTimeSteps(!appendTimeStep);
  writer->SetAppendTimeStep(appendTimeStep);
  writer->SetController(controller);
  // Compressed collective writes can hang with the CI's MPICH
  writer->SetCompressionLevel(0);
  if (config.StaticMesh == StaticMeshType::Static)
  {
    // Could be done in the source, but much easier to force meshmtime here
    vtkNew<vtkForceStaticMesh> forceStatic;
    forceStatic->SetInputConnection(source->GetOutputPort());
    writer->SetInputConnection(forceStatic->GetOutputPort(0));
  }
  else
  {
    writer->SetInputConnection(source->GetOutputPort(0));
  }
  if (config.Temporal == TemporalType::AddTemporal)
  {
    if (controller->GetLocalProcessId() == 0)
    {
      vtksys::SystemTools::RemoveFile(filename);
    }
    controller->Barrier();
    vtkSmartPointer<vtkAlgorithm> inputSource = writer->GetInputAlgorithm();

    // Loop on time steps, append them one by one
    for (int step = 0; step < NumberOfSteps; ++step)
    {
      inputSource->UpdateTimeStep(
        step, controller->GetLocalProcessId(), controller->GetNumberOfProcesses(), 0);
      auto* output = inputSource->GetOutputDataObject(0);
      auto input = vtk::TakeSmartPointer(output->NewInstance());
      input->ShallowCopy(output);
      input->GetInformation()->Set(vtkDataObject::DATA_TIME_STEP(),
        config.StaticMesh == StaticMeshType::Static ? 2.0 * step : static_cast<double>(step));
      writer->SetInputDataObject(input);
      if (!writer->Write())
      {
        return false;
      }
    }
    return true;
  }
  return writer->Write() != 0;
}

vtkDataObject* GetReadPartition(vtkDataObject* actual, unsigned int partition)
{
  if (auto* partitions = vtkPartitionedDataSet::SafeDownCast(actual))
  {
    return partition < partitions->GetNumberOfPartitions()
      ? partitions->GetPartitionAsDataObject(partition)
      : nullptr;
  }
  return partition == 0 ? actual : nullptr;
}

vtkFieldData* GetReadFieldData(vtkDataObject* actual, vtkDataObject* piece)
{
  auto* fields = actual ? actual->GetFieldData() : nullptr;
  if (fields && fields->HasArray("FieldValues"))
  {
    return fields;
  }
  return piece ? piece->GetFieldData() : nullptr;
}

bool CompareFieldData(vtkFieldData* actual, vtkFieldData* expected)
{
  auto* reference = expected ? expected->GetArray("FieldValues") : nullptr;
  if (!reference)
  {
    return true;
  }
  auto* fields = actual ? actual->GetArray("FieldValues") : nullptr;
  return fields && fields->GetNumberOfComponents() == 2 &&
    fields->GetNumberOfTuples() == reference->GetNumberOfTuples() &&
    fields->GetComponent(fields->GetNumberOfTuples() - 1, 1) ==
    reference->GetComponent(reference->GetNumberOfTuples() - 1, 1);
}

bool ComparePointSet(vtkPointSet* actual, vtkPointSet* expected)
{
  if (!actual || !expected || actual->GetDataObjectType() != expected->GetDataObjectType())
  {
    return false;
  }
  if (expected->GetNumberOfPoints() == 0)
  {
    return actual->GetNumberOfPoints() == 0 && actual->GetNumberOfCells() == 0;
  }
  // Field arrays come from the first partition, so normalize field data for comparisons to succeed
  vtkSmartPointer<vtkPointSet> comparison = vtk::TakeSmartPointer(actual->NewInstance());
  comparison->ShallowCopy(actual);
  comparison->GetFieldData()->Initialize();
  vtkSmartPointer<vtkPointSet> reference = vtk::TakeSmartPointer(expected->NewInstance());
  reference->ShallowCopy(expected);
  reference->GetFieldData()->Initialize();
  return vtkTestUtilities::CompareDataObjects(comparison, reference);
}

bool ComparePDS(vtkPartitionedDataSet* actual, vtkPartitionedDataSet* expected, unsigned int offset,
  unsigned int total)
{
  if (!actual || !expected || actual->GetNumberOfPartitions() != total ||
    total < offset + expected->GetNumberOfPartitions())
  {
    return false;
  }
  for (unsigned int part = 0; part < expected->GetNumberOfPartitions(); ++part)
  {
    auto* readDO = actual->GetPartitionAsDataObject(offset + part);
    auto* refDO = expected->GetPartitionAsDataObject(part);
    if (!readDO || !refDO)
    {
      // Both need to be null
      if (readDO != refDO)
      {
        return false;
      }
      continue;
    }
    // Added by the reader
    readDO->GetFieldData()->RemoveArray("Time");
    auto* expectedData = vtkDataSet::SafeDownCast(refDO);
    if (expectedData && expectedData->GetNumberOfPoints() == 0 &&
      expectedData->GetNumberOfCells() == 0)
    {
      auto* actualData = vtkDataSet::SafeDownCast(readDO);
      if (!actualData || !actualData->IsA(expectedData->GetClassName()) ||
        actualData->GetNumberOfPoints() != 0 || actualData->GetNumberOfCells() != 0)
      {
        return false;
      }
      continue;
    }

    if (!CompareFieldData(GetReadFieldData(actual, readDO), refDO->GetFieldData()))
    {
      return false;
    }
    if (!ComparePointSet(vtkPointSet::SafeDownCast(readDO), vtkPointSet::SafeDownCast(refDO)))
    {
      return false;
    }
  }
  return true;
}

bool CompareReadOutput(vtkDataObject* actual, vtkDataObject* expected, const Configuration& config,
  int rank, bool mainFile);

bool CompareComposite(vtkDataObject* actual, vtkDataObjectTree* expected,
  const Configuration& config, int rank, bool mainFile)
{
  // Compare block by block, because we may need to remove some metadata for accurate comparisons
  if (auto* blocks = vtkMultiBlockDataSet::SafeDownCast(expected))
  {
    auto* output = vtkMultiBlockDataSet::SafeDownCast(actual);
    if (!output || output->GetNumberOfBlocks() != blocks->GetNumberOfBlocks())
    {
      return false;
    }
    for (unsigned int block = 0; block < blocks->GetNumberOfBlocks(); ++block)
    {
      if (!CompareReadOutput(
            output->GetBlock(block), blocks->GetBlock(block), config, rank, mainFile))
      {
        return false;
      }
    }
    return true;
  }
  auto* collections = vtkPartitionedDataSetCollection::SafeDownCast(expected);
  auto* output = vtkPartitionedDataSetCollection::SafeDownCast(actual);
  if (!collections || !output ||
    output->GetNumberOfPartitionedDataSets() != collections->GetNumberOfPartitionedDataSets())
  {
    return false;
  }
  for (unsigned int block = 0; block < collections->GetNumberOfPartitionedDataSets(); ++block)
  {
    if (!CompareReadOutput(output->GetPartitionedDataSet(block),
          collections->GetPartitionedDataSet(block), config, rank, mainFile))
    {
      return false;
    }
  }
  return true;
}

bool CompareReadOutput(vtkDataObject* actual, vtkDataObject* expected, const Configuration& config,
  int rank, bool mainFile)
{
  if (!expected)
  {
    // Null leaf is an empty placeholder in the shared file.
    auto* piece = GetReadPartition(actual, mainFile ? rank : 0);
    auto* data = vtkDataSet::SafeDownCast(piece);
    return !piece || (data && data->GetNumberOfPoints() == 0 && data->GetNumberOfCells() == 0);
  }
  if (auto* partitions = vtkPartitionedDataSet::SafeDownCast(expected))
  {
    // The reader re-balances partition counts, so we need to re-map pieces manually for comparison
    const unsigned int offset = mainFile
      ? std::accumulate(config.PartitionCounts.begin(), config.PartitionCounts.begin() + rank, 0u)
      : 0;
    const unsigned int total = mainFile
      ? std::accumulate(config.PartitionCounts.begin(), config.PartitionCounts.end(), 0u)
      : partitions->GetNumberOfPartitions();
    vtkNew<vtkPartitionedDataSet> singlePartition;
    auto* actualPartitions = vtkPartitionedDataSet::SafeDownCast(actual);
    if (actual && !actualPartitions)
    {
      singlePartition->SetPartition(0, actual);
      actualPartitions = singlePartition;
    }
    return ComparePDS(actualPartitions, partitions, offset, total);
  }
  const unsigned int partition = mainFile ? rank : 0;
  if (auto* pointSet = vtkPointSet::SafeDownCast(expected))
  {
    auto* readPointSet = vtkPointSet::SafeDownCast(GetReadPartition(actual, partition));
    return CompareFieldData(GetReadFieldData(actual, readPointSet), pointSet->GetFieldData()) &&
      ComparePointSet(readPointSet, pointSet);
  }
  return CompareComposite(
    actual, vtkDataObjectTree::SafeDownCast(expected), config, rank, mainFile);
}

bool ReadAndCompareStep(vtkDataObjectAlgorithm* source, const Configuration& config,
  vtkMPIController* controller, const std::string& filebase, int step, int numberOfSteps)
{
  int myRank = controller->GetLocalProcessId();
  int nbRanks = controller->GetNumberOfProcesses();

  const std::string mainFilename = filebase + ".vtkhdf";
  vtkNew<vtkHDFReader> reader;
  reader->SetFileName(mainFilename.c_str());
  reader->UpdateInformation();
  if (reader->GetNumberOfSteps() != numberOfSteps)
  {
    vtkLog(ERROR, << "Wrong timestep count for " << mainFilename);
    return false;
  }
  reader->SetStep(step);

  reader->UpdatePiece(0, 1, 0);
  vtkDataObject* mainReaderOutput = reader->GetOutputDataObject(0);

  source->UpdateTimeStep(step, myRank, nbRanks, 0);
  vtkDataObject* mainSourceOutput = source->GetOutputDataObject(0);

  const double expectedTime =
    config.Temporal == TemporalType::AddTemporal && config.StaticMesh == StaticMeshType::Static
    ? 2.0 * step
    : step;
  if ((numberOfSteps > 1 && reader->GetTimeValue() != expectedTime) ||
    !CompareReadOutput(mainReaderOutput, mainSourceOutput, config, myRank, true))
  {
    vtkLog(ERROR, << "Failed comparison for " << mainFilename << " at step " << step);
    return false;
  }

  // Compare _partX.vtkhdf files from external distributed
  if (nbRanks > 1 && (config.External & ExternalType::Distributed) &&
    (config.PartitionCounts.empty() || config.PartitionCounts[myRank] > 0))
  {
    const std::string partFilename = filebase + "_part" + vtk::to_string(myRank) + ".vtkhdf";
    vtkNew<vtkHDFReader> partReader;
    partReader->SetFileName(partFilename.c_str());
    partReader->UpdateInformation();
    if (partReader->GetNumberOfSteps() != numberOfSteps)
    {
      vtkLog(ERROR, << "Wrong timestep count for " << partFilename);
      return false;
    }
    partReader->SetStep(step);
    partReader->Update();
    vtkDataObject* partOutput = partReader->GetOutputDataObject(0);
    if ((numberOfSteps > 1 && partReader->GetTimeValue() != step) ||
      !CompareReadOutput(partOutput, mainSourceOutput, config, myRank, false))
    {
      vtkLog(ERROR, << "Failed comparison for " << partFilename << " at step " << step);
      return false;
    }
  }

  return true;
}

bool ReadAndCompareAllSteps(vtkDataObjectAlgorithm* source, const Configuration& config,
  vtkMPIController* controller, const std::string& filebase)
{
  const int numberOfSteps = config.Temporal != TemporalType::NoTemporal ? NumberOfSteps : 1;
  bool success = true;
  for (int step = 0; step < numberOfSteps; ++step)
  {
    success &= ReadAndCompareStep(source, config, controller, filebase, step, numberOfSteps);
  }
  return success;
}

/**
 * Write, read and assert on result for a given configuration
 */
bool RunTestConfig(const Configuration& config, std::size_t id, vtkMPIController* controller,
  const std::string& tmpDir)
{
  auto source = MakeConfigurationSource(config);

  const std::string prefix = controller->GetNumberOfProcesses() == 1 ? "serial_" : "distributed_";
  std::string filebase =
    tmpDir + "/" + prefix + "hdfwriter_config_" + vtk::to_string(id) + "_" + config.Name;

  vtkNew<vtkHDFWriter> writer;
  if (!WriteToFile(writer, source, config, controller, filebase))
  {
    return false;
  }
  controller->Barrier();

  return ReadAndCompareAllSteps(source, config, controller, filebase);
}

/**
 * Run all configurations, return the number of failures
 */
std::size_t RunAllConfigs(vtkMPIController* controller, const std::string& tmpDir,
  std::vector<Configuration> configs, const std::string& caseName)
{
  std::size_t numFailed = 0;
  for (std::size_t i = 0; i < configs.size(); ++i)
  {
    if (!caseName.empty() && configs[i].Name != caseName)
    {
      continue;
    }
    if (controller->GetLocalProcessId() == 0)
    {
      vtkLog(INFO, << i + 1 << "/" << configs.size() << " " << configs[i].Name << ": running");
    }

    const int localResult = RunTestConfig(configs[i], i, controller, tmpDir) ? 1 : 0;
    int result = 0;
    controller->AllReduce(&localResult, &result, 1, vtkCommunicator::MIN_OP);
    numFailed += result ? 0 : 1;
    if (controller->GetLocalProcessId() == 0)
    {
      vtkLog(INFO, << i + 1 << "/" << configs.size() << " " << configs[i].Name
                   << (result ? ": PASS " : ": FAIL"));
    }
  }
  if (controller->GetLocalProcessId() == 0)
  {
    std::cout << "Failed: " << numFailed << " / " << configs.size() << '\n' << std::flush;
  }

  return numFailed;
}
}

bool HDFWriterDistributedTestUtilities::RunDistributedConfigurations(
  int argc, char* argv[], std::vector<Configuration> configs)
{
  // Initialize MPI Controller
  vtkNew<vtkMPIController> controller;
  controller->Initialize(&argc, &argv);
  vtkMultiProcessController::SetGlobalController(controller);

  std::string threadName = "rank #";
  threadName += vtk::to_string(controller->GetLocalProcessId());
  vtkLogger::SetThreadName(threadName);

  char* temp =
    vtkTestUtilities::GetArgOrEnvOrDefault("-T", argc, argv, "VTK_TEMP_DIR", "Testing/Temporary");
  const std::string tmpDir(temp);
  delete[] temp;

  // Helper: run a single test case by its name using --case <test_case>
  std::string caseName;
  bool debug = false;
  for (int arg = 1; arg < argc; ++arg)
  {
    std::string currentArg = std::string(argv[arg]);
    if (currentArg == "--debug")
    {
      debug = true;
    }
    if (currentArg == "--case")
    {
      if (arg + 1 == argc)
      {
        break;
      }
      caseName = argv[++arg];
    }
  }

  for (auto& config : configs)
  {
    config.debug = debug;
  }

  const std::size_t numFailed = RunAllConfigs(controller, tmpDir, std::move(configs), caseName);
  vtkMultiProcessController::SetGlobalController(nullptr);
  controller->Finalize();
  return numFailed == 0;
}
