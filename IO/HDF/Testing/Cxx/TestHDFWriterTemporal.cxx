// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "vtkAppendDataSets.h"
#include "vtkCleanUnstructuredGrid.h"
#include "vtkDataAssemblyUtilities.h"
#include "vtkDataObject.h"
#include "vtkDataObjectTree.h"
#include "vtkDataSet.h"
#include "vtkFieldData.h"
#include "vtkForceStaticMesh.h"
#include "vtkGenerateTimeSteps.h"
#include "vtkGeometryFilter.h"
#include "vtkGroupDataSetsFilter.h"
#include "vtkHDFReader.h"
#include "vtkHDFWriter.h"
#include "vtkInformation.h"
#include "vtkInformationVector.h"
#include "vtkLogger.h"
#include "vtkMergeBlocks.h"
#include "vtkNew.h"
#include "vtkPartitionedDataSet.h"
#include "vtkPartitionedDataSetCollection.h"
#include "vtkPointData.h"
#include "vtkPointDataToCellData.h"
#include "vtkPolyData.h"
#include "vtkSpatioTemporalHarmonicsAttribute.h"
#include "vtkSpatioTemporalHarmonicsSource.h"
#include "vtkSphereSource.h"
#include "vtkStreamingDemandDrivenPipeline.h"
#include "vtkStringFormatter.h"
#include "vtkTestUtilities.h"
#include "vtkTesting.h"
#include "vtkType.h"
#include "vtkUnstructuredGrid.h"
#include "vtkWarpScalar.h"

namespace
{
struct WriterConfigOptions
{
  bool UseExternalTimeSteps;
  bool UseExternalPartitions;
  std::string FileNameSuffix;
};
}

//----------------------------------------------------------------------------
bool TestTemporalData(const std::string& tempDir, const std::string& dataRoot,
  const std::string& baseName, const WriterConfigOptions& config, int datatype)
{
  // Open original temporal HDF data
  const std::string basePath = dataRoot + "/Data/vtkHDF/" + baseName;
  vtkNew<vtkHDFReader> baseHDFReader;
  baseHDFReader->SetFileName(basePath.c_str());
  baseHDFReader->Update();

  vtkNew<vtkMergeBlocks> mergeBlocks;
  mergeBlocks->SetInputConnection(baseHDFReader->GetOutputPort());
  mergeBlocks->SetMergePoints(false);
  mergeBlocks->SetMergePartitionsOnly(true);
  mergeBlocks->SetOutputDataSetType(datatype);

  // Write the data to a file using the vtkHDFWriter
  vtkNew<vtkHDFWriter> HDFWriter;
  HDFWriter->SetInputConnection(
    datatype > 0 ? mergeBlocks->GetOutputPort() : baseHDFReader->GetOutputPort());
  std::string tempPath = tempDir + "/HDFWriter_";
  tempPath += baseName + config.FileNameSuffix + ".vtkhdf";
  HDFWriter->SetFileName(tempPath.c_str());
  HDFWriter->SetUseExternalTimeSteps(config.UseExternalTimeSteps);
  HDFWriter->SetUseExternalPartitions(config.UseExternalPartitions);
  HDFWriter->SetWriteAllTimeSteps(true);
  HDFWriter->SetChunkSize(10);
  HDFWriter->SetCompressionLevel(4);
  HDFWriter->Write();

  vtkLog(INFO,
    "Testing " << tempPath << " with options Ext time steps: " << config.UseExternalTimeSteps
               << " ext partitions: " << config.UseExternalPartitions);
  // Read the data just written
  vtkNew<vtkHDFReader> HDFReader;
  if (!HDFReader->CanReadFile(tempPath.c_str()))
  {
    vtkLog(ERROR, "vtkHDFReader can not read file: " << tempPath);
    return false;
  }
  HDFReader->SetFileName(tempPath.c_str());
  HDFReader->Update();
  // Read the original data from the beginning
  vtkNew<vtkHDFReader> HDFReaderBaseline;
  HDFReaderBaseline->SetFileName(basePath.c_str());
  HDFReaderBaseline->Update();
  // Make sure both have the same number of timesteps
  int totalTimeStepsXML = HDFReaderBaseline->GetNumberOfSteps();
  int totalTimeStepsHDF = HDFReader->GetNumberOfSteps();
  if (totalTimeStepsXML != totalTimeStepsHDF)
  {
    vtkLog(ERROR,
      "total time steps in both HDF files do not match: " << totalTimeStepsHDF << " instead of "
                                                          << totalTimeStepsXML);
    return false;
  }

  // Compare the data at each timestep from both readers
  for (int step = 0; step < totalTimeStepsXML; step++)
  {
    HDFReaderBaseline->SetStep(step);
    HDFReaderBaseline->Update();

    HDFReader->SetStep(step);
    HDFReader->Update();

    // Time values must be the same
    if (HDFReader->GetTimeValue() != HDFReaderBaseline->GetTimeValue())
    {
      vtkLog(ERROR,
        "timestep value does not match : " << HDFReader->GetTimeValue() << " instead of "
                                           << HDFReaderBaseline->GetTimeValue());
      return false;
    }

    if (datatype > 0) // Working with a partitioned dataset
    {
      vtkPartitionedDataSet* baselineData =
        vtkPartitionedDataSet::SafeDownCast(HDFReaderBaseline->GetOutput());

      mergeBlocks->Update();
      vtkNew<vtkAppendDataSets> appendParts;
      appendParts->SetOutputDataSetType(datatype);
      for (unsigned int iPiece = 0; iPiece < baselineData->GetNumberOfPartitions(); ++iPiece)
      {
        appendParts->AddInputData(baselineData->GetPartition(iPiece));
      }
      appendParts->Update();

      // Original object does not have a "Time" field
      vtkDataObject* readerOutput = HDFReader->GetOutput();
      readerOutput->GetFieldData()->RemoveArray("Time");
      if (!vtkTestUtilities::CompareDataObjects(appendParts->GetOutput(), HDFReader->GetOutput()))
      {
        vtkLog(ERROR, "data objects do not match");
        return false;
      }
    }
    else
    {
      if (!vtkTestUtilities::CompareDataObjects(
            HDFReaderBaseline->GetOutput(), HDFReader->GetOutput()))
      {
        vtkLog(ERROR, "data objects do not match");
        return false;
      }
    }
  }
  return true;
}

//----------------------------------------------------------------------------
bool TestTemporalStaticMesh(const std::string& tempDir, const std::string& baseName,
  int dataSetType, bool useExternalTimeSteps = false)
{
  // Custom static mesh source
  vtkNew<vtkSpatioTemporalHarmonicsSource> harmonics;
  harmonics->ClearHarmonics();
  harmonics->AddHarmonic(1, 1, 0.6283, 0.6283, 0.6283, 0);
  harmonics->AddHarmonic(3, 1, 0.6283, 0, 0, 1.5708);
  harmonics->AddHarmonic(2, 1, 0, 0.6283, 0, 3.1416);
  harmonics->AddHarmonic(1, 2, 0, 0, 0.6283, 4.1724);

  vtkNew<vtkCleanUnstructuredGrid> cleanUG;
  vtkNew<vtkGeometryFilter> geom;
  vtkNew<vtkPointDataToCellData> pointDataToCellData;
  pointDataToCellData->SetPassPointData(true);
  vtkNew<vtkForceStaticMesh> staticMesh;

  if (dataSetType == VTK_UNSTRUCTURED_GRID)
  {
    cleanUG->SetInputConnection(harmonics->GetOutputPort());
    pointDataToCellData->SetInputConnection(0, cleanUG->GetOutputPort(0));
    staticMesh->SetInputConnection(0, pointDataToCellData->GetOutputPort(0));
  }
  else
  {
    geom->SetInputConnection(harmonics->GetOutputPort(0));
    staticMesh->SetInputConnection(0, geom->GetOutputPort(0));
  }

  // Write the data to a file using the vtkHDFWriter
  vtkNew<vtkHDFWriter> HDFWriter;
  HDFWriter->SetInputConnection(staticMesh->GetOutputPort());
  const std::string suffix = useExternalTimeSteps ? "_external" : "";
  std::string staticPath = tempDir + "/HDFWriter_" + baseName + suffix + "_static.vtkhdf";
  std::string nonStaticPath = tempDir + "/HDFWriter_" + baseName + suffix + "_nostatic.vtkhdf";
  HDFWriter->SetFileName(staticPath.c_str());
  HDFWriter->SetWriteAllTimeSteps(true);
  HDFWriter->SetUseExternalTimeSteps(useExternalTimeSteps);
  HDFWriter->SetCompressionLevel(1);

  if (!HDFWriter->Write())
  {
    vtkLog(ERROR, "An error occurred while writing the static mesh HDF file");
    return false;
  }

  if (dataSetType == VTK_UNSTRUCTURED_GRID)
  {
    HDFWriter->SetInputConnection(pointDataToCellData->GetOutputPort());
  }
  else
  {
    HDFWriter->SetInputConnection(geom->GetOutputPort());
  }
  HDFWriter->SetFileName(nonStaticPath.c_str());
  if (!HDFWriter->Write())
  {
    vtkLog(ERROR, "An error occurred while writing the non static mesh HDF file");
    return false;
  }

  vtkNew<vtkHDFReader> readerStatic;
  readerStatic->SetFileName(staticPath.c_str());
  vtkNew<vtkHDFReader> readerNonStatic;
  readerNonStatic->SetFileName(nonStaticPath.c_str());

  for (int step = 0; step < 20; step++)
  {
    readerStatic->SetStep(step);
    readerStatic->Update();
    readerNonStatic->SetStep(step);
    readerNonStatic->Update();

    vtkAlgorithm* source = dataSetType == VTK_UNSTRUCTURED_GRID
      ? static_cast<vtkAlgorithm*>(pointDataToCellData)
      : static_cast<vtkAlgorithm*>(geom);
    source->UpdateTimeStep(readerStatic->GetTimeValue());
    auto* expectedScalars =
      vtkDataSet::SafeDownCast(source->GetOutputDataObject(0))->GetPointData()->GetScalars();
    for (auto* reader : { readerStatic.GetPointer(), readerNonStatic.GetPointer() })
    {
      auto* output = reader->GetOutputAsDataSet();
      auto* scalars = output ? output->GetPointData()->GetScalars() : nullptr;
      if (std::string(scalars->GetName()) != expectedScalars->GetName() ||
        !vtkTestUtilities::CompareAbstractArray(scalars, expectedScalars))
      {
        vtkLog(ERROR, "Active point scalars do not match the source at time step " << step);
        return false;
      }
    }

    if (dataSetType == VTK_UNSTRUCTURED_GRID)
    {
      vtkUnstructuredGrid* staticUG =
        vtkUnstructuredGrid::SafeDownCast(readerStatic->GetOutputAsDataSet());
      vtkUnstructuredGrid* nonStaticUG =
        vtkUnstructuredGrid::SafeDownCast(readerNonStatic->GetOutputAsDataSet());

      if (!vtkTestUtilities::CompareDataObjects(staticUG, nonStaticUG))
      {
        vtkLog(ERROR, "Static and non static files do not have the same data");
        return false;
      }
    }
    else
    {
      vtkPolyData* staticPD = vtkPolyData::SafeDownCast(readerStatic->GetOutputAsDataSet());
      vtkPolyData* nonStaticPD = vtkPolyData::SafeDownCast(readerNonStatic->GetOutputAsDataSet());

      if (!vtkTestUtilities::CompareDataObjects(staticPD, nonStaticPD))
      {
        vtkLog(
          ERROR, "Static and non static files do not have the same data for time step " << step);
        return false;
      }
    }
  }

  return true;
}

//----------------------------------------------------------------------------
bool TestTemporalComposite(const std::string& tempDir, const std::string& dataRoot,
  const std::vector<std::string>& baseNames, int compositeType)
{
  std::vector<vtkSmartPointer<vtkHDFReader>> baselineReaders;
  std::vector<vtkSmartPointer<vtkMergeBlocks>> baselineReadersMerged;
  for (const auto& baseName : baseNames)
  {
    const std::string filePath = dataRoot + "/Data/vtkHDF/" + baseName + ".vtkhdf";
    vtkNew<vtkHDFReader> baseHDFReader;
    baseHDFReader->SetFileName(filePath.c_str());

    vtkNew<vtkMergeBlocks> mergeBlocks;
    mergeBlocks->SetInputConnection(baseHDFReader->GetOutputPort());
    mergeBlocks->SetMergePartitionsOnly(true);
    mergeBlocks->SetMergePoints(false);
    mergeBlocks->SetOutputDataSetType(VTK_UNSTRUCTURED_GRID);

    baselineReaders.emplace_back(baseHDFReader);
    baselineReadersMerged.emplace_back(mergeBlocks);
  }

  // Create a composite structure
  vtkNew<vtkGroupDataSetsFilter> groupDataSets;
  groupDataSets->SetOutputType(compositeType);
  for (int i = 0; i < static_cast<int>(baseNames.size()); i++)
  {
    if (baseNames[i] == "temporal_sphere")
    {
      groupDataSets->AddInputConnection(baselineReadersMerged[i]->GetOutputPort());
    }
    else
    {
      groupDataSets->AddInputConnection(baselineReaders[i]->GetOutputPort());
    }
    groupDataSets->SetInputName(i, baseNames[i].c_str());
  }

  // Write out the composite temporal dataset
  vtkNew<vtkHDFWriter> HDFWriterGrouped;
  HDFWriterGrouped->SetInputConnection(groupDataSets->GetOutputPort());

  std::string tempPath = tempDir + "/HDFWriter_";
  tempPath += "composite" + vtk::to_string(compositeType) + ".vtkhdf";
  HDFWriterGrouped->SetFileName(tempPath.c_str());
  HDFWriterGrouped->SetWriteAllTimeSteps(true);
  HDFWriterGrouped->Write();

  // Read back the grouped dataset
  vtkNew<vtkHDFReader> readerGrouped;
  readerGrouped->SetFileName(tempPath.c_str());
  readerGrouped->Update();

  // Make sure the number of timesteps match for all readers
  int totalTimeStepsGrouped = readerGrouped->GetNumberOfSteps();

  for (auto& readerPart : baselineReaders)
  {
    int totalTimeStepsPart = readerPart->GetNumberOfSteps();
    if (totalTimeStepsGrouped != totalTimeStepsPart)
    {
      vtkLog(ERROR,
        "total time steps in both HDF files do not match: "
          << totalTimeStepsPart << " instead of " << totalTimeStepsGrouped << " for dataset "
          << readerPart->GetFileName());
      return false;
    }
  }

  // Make sure we now control time manually using SetStep, don't let the pipeline handle it anymore
  for (auto& reader : baselineReaders)
  {
    reader->GetOutputInformation(0)->Remove(vtkStreamingDemandDrivenPipeline::UPDATE_TIME_STEP());
  }

  // Compare the data at each timestep
  for (int step = 0; step < totalTimeStepsGrouped; step++)
  {
    readerGrouped->SetStep(step);
    readerGrouped->Update();

    auto composite = vtkCompositeDataSet::SafeDownCast(readerGrouped->GetOutputDataObject(0));
    vtkCompositeDataIterator* iter = vtkCompositeDataSet::SafeDownCast(composite)->NewIterator();
    iter->SkipEmptyNodesOn();
    iter->GoToFirstItem();

    for (int compositeID = 0; compositeID < static_cast<int>(baseNames.size()); compositeID++)
    {
      if (iter->IsDoneWithTraversal())
      {
        vtkLog(ERROR, "Wrong number of datasets in composite output");
        return false;
      }

      baselineReaders[compositeID]->SetStep(step);
      baselineReaders[compositeID]->Update();
      baselineReadersMerged[compositeID]->Update();

      auto currentGroupedDO = vtkDataSet::SafeDownCast(iter->GetCurrentDataObject());
      vtkDataSet* baselineDO = nullptr;
      if (baseNames[compositeID] == "temporal_sphere")
      {
        baselineDO =
          vtkDataSet::SafeDownCast(baselineReadersMerged[compositeID]->GetOutputDataObject(0));
      }
      else
      {
        baselineDO = vtkDataSet::SafeDownCast(baselineReaders[compositeID]->GetOutputDataObject(0));
      }

      // After grouping datasets, field data (time values) are not expected to match with the
      // original dataset field values. Copy them to avoid failing comparison.
      currentGroupedDO->SetFieldData(baselineDO->GetFieldData());
      currentGroupedDO->GetPointData()->RemoveArray(0);
      currentGroupedDO->GetPointData()->AddArray(baselineDO->GetPointData()->GetArray(0));

      if (!vtkTestUtilities::CompareDataObjects(currentGroupedDO, baselineDO))
      {
        vtkLog(ERROR, << "data objects do not match for time step " << step);
        return false;
      }

      iter->GoToNextItem();
    }
    iter->Delete();
  }

  return true;
}

//----------------------------------------------------------------------------
bool TestTemporalPartitioned(const std::string& tempDir)
{
  vtkNew<vtkSphereSource> sph1;
  sph1->SetRadius(2.5);

  vtkNew<vtkSphereSource> sph2;
  sph2->SetCenter(10.0, 10.0, 10.0);
  sph2->SetRadius(2.5);

  vtkNew<vtkGroupDataSetsFilter> group;
  group->AddInputConnection(sph1->GetOutputPort());
  group->AddInputConnection(sph2->GetOutputPort());
  group->SetOutputTypeToPartitionedDataSet();

  // Generate several time steps
  vtkNew<vtkGenerateTimeSteps> generateTimeSteps;
  const std::array timeValues{ 1.0, 3.0, 5.0 };
  for (const double& value : timeValues)
  {
    generateTimeSteps->AddTimeStepValue(value);
  }
  generateTimeSteps->SetInputConnection(group->GetOutputPort());

  // Generate a time-varying point field: use default ParaView weights
  vtkNew<vtkSpatioTemporalHarmonicsAttribute> harmonics;
  harmonics->AddHarmonic(1.0, 1.0, 0.6283, 0.6283, 0.6283, 0.0);
  harmonics->AddHarmonic(3.0, 1.0, 0.6283, 0.0, 0.0, 1.5708);
  harmonics->AddHarmonic(2.0, 2.0, 0.0, 0.6283, 0.0, 3.1416);
  harmonics->AddHarmonic(1.0, 3.0, 0.0, 0.0, 0.6283, 4.7124);
  harmonics->SetInputConnection(generateTimeSteps->GetOutputPort());

  // Warp by scalar
  vtkNew<vtkWarpScalar> warp;
  warp->SetInputConnection(harmonics->GetOutputPort());
  warp->SetScaleFactor(0.1);

  std::string writtenFile = tempDir + "/temporal_partitions.vtkhdf";
  vtkNew<vtkHDFWriter> writer;
  writer->SetFileName(writtenFile.c_str());
  writer->SetInputConnection(warp->GetOutputPort());
  writer->Write();

  vtkNew<vtkHDFReader> readerHDF;
  readerHDF->SetPieceDistribution(vtkHDFReader::Block);
  readerHDF->SetFileName(writtenFile.c_str());

  for (size_t step = 0; step < timeValues.size(); step++)
  {
    warp->GetOutputInformation(0)->Set(
      vtkStreamingDemandDrivenPipeline::UPDATE_TIME_STEP(), timeValues[step]);
    warp->Modified();
    warp->Update();

    readerHDF->SetStep(step);
    readerHDF->Update();

    vtkPartitionedDataSet* pds =
      vtkPartitionedDataSet::SafeDownCast(readerHDF->GetOutputDataObject(0));
    vtkPartitionedDataSet* pdsBaseline =
      vtkPartitionedDataSet::SafeDownCast(warp->GetOutputDataObject(0));

    if (!vtkTestUtilities::CompareDataObjects(pds, pdsBaseline))
    {
      vtkErrorWithObjectMacro(
        nullptr, "Expected partitionedDataSets to match for time step " << step);
      return false;
    }
  }

  return true;
}
//----------------------------------------------------------------------------
int TestHDFWriterTemporal(int argc, char* argv[])
{
  // Get temporary testing directory
  char* tempDirCStr =
    vtkTestUtilities::GetArgOrEnvOrDefault("-T", argc, argv, "VTK_TEMP_DIR", "Testing/Temporary");
  std::string tempDir{ tempDirCStr };
  delete[] tempDirCStr;

  // Get data directory
  vtkNew<vtkTesting> testHelper;
  testHelper->AddArguments(argc, argv);
  if (!testHelper->IsFlagSpecified("-D"))
  {
    vtkLog(ERROR, "-D /path/to/data was not specified.");
    return EXIT_FAILURE;
  }
  std::string dataRoot = testHelper->GetDataRoot();
  bool result = true;

  // Run tests : read data, write it, read the written data and compare to the original
  std::vector<std::string> baseNames = { "temporal_sphere.vtkhdf",
    "temporal_unstructured_grid.vtkhdf", "temporal_harmonics.vtkhdf",
    "temporal_partitioned_polydata_cache.vtkhdf" };
  std::vector<int> parallel_types{ VTK_UNSTRUCTURED_GRID,
    -1, // Not parallel
    -1, -1 };
  std::vector<WriterConfigOptions> configs{ { false, false, "_NoExtTimeNoExtPart" },
    { false, true, "_NoExtTimeExtPart" }, { true, false, "_ExtTimeNoExtPart" },
    { true, true, "_ExtTimeExtPart" } };

  // Test the whole matrix "file" x "config"
  for (const auto& config : configs)
  {
    for (int i = 0; i < static_cast<int>(baseNames.size()); i++)
    {
      result &= TestTemporalData(tempDir, dataRoot, baseNames[i], config, parallel_types[i]);
    }
  }

  // Only test single file writes for structured data
  for (const auto& baseName :
    { "temporal_image.vtkhdf", "temporal_2Dimage.vtkhdf", "temporal_1Dimage.vtkhdf",
      "temporal_rectilinear.vtkhdf", "temporal_structured.vtkhdf", "structured_coords.vtkhdf" })
  {
    result &= TestTemporalData(tempDir, dataRoot, baseName, configs[0], -1);
  }

  // Use a modified version of temporal_harmonics to make sure that the time values match
  // between both datasets
  std::vector<std::string> baseNamesComposite = { "temporal_sphere", "temporal_harmonics" };
  result &= TestTemporalComposite(tempDir, dataRoot, baseNamesComposite, VTK_MULTIBLOCK_DATA_SET);
  result &= TestTemporalComposite(
    tempDir, dataRoot, baseNamesComposite, VTK_PARTITIONED_DATA_SET_COLLECTION);
  result &= TestTemporalPartitioned(tempDir);
  for (bool useExternalTimeSteps : { false, true })
  {
    result &= TestTemporalStaticMesh(
      tempDir, "transient_static_sphere_ug_source", VTK_UNSTRUCTURED_GRID, useExternalTimeSteps);
    result &= TestTemporalStaticMesh(
      tempDir, "transient_static_sphere_polydata_source", VTK_POLY_DATA, useExternalTimeSteps);
  }
  return result ? EXIT_SUCCESS : EXIT_FAILURE;
}
