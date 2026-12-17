// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#include "vtkHDFWriter.h"

#include "vtkAbstractArray.h"
#include "vtkBitArray.h"
#include "vtkCellData.h"
#include "vtkCommunicator.h"
#include "vtkDataAssembly.h"
#include "vtkDataAssemblyUtilities.h"
#include "vtkDataObjectTree.h"
#include "vtkDataObjectTreeIterator.h"
#include "vtkDataSet.h"
#include "vtkDataSetAttributes.h"
#include "vtkDoubleArray.h"
#include "vtkDummyController.h"
#include "vtkFieldData.h"
#include "vtkHDF5ScopedHandle.h"
#include "vtkHDFUtilities.h"
#include "vtkHDFWriterImplementation.h"
#include "vtkHDFWriterImplementationPaths.h"
#include "vtkHyperTree.h"
#include "vtkHyperTreeGrid.h"
#include "vtkIdList.h"
#include "vtkIdTypeArray.h"
#include "vtkImageData.h"
#include "vtkInformation.h"
#include "vtkInformationVector.h"
#include "vtkMatrix3x3.h"
#include "vtkMultiBlockDataSet.h"
#include "vtkMultiProcessController.h"
#include "vtkObjectFactory.h"
#include "vtkPartitionedDataSet.h"
#include "vtkPartitionedDataSetCollection.h"
#include "vtkPolyData.h"
#include "vtkRectilinearGrid.h"
#include "vtkSetGet.h"
#include "vtkSmartPointer.h"
#include "vtkStreamingDemandDrivenPipeline.h"
#include "vtkStringFormatter.h"
#include "vtkStructuredGrid.h"
#include "vtkTable.h"
#include "vtkType.h"
#include "vtkTypeInt64Array.h"
#include "vtkTypeUInt32Array.h"
#include "vtkUnstructuredGrid.h"

#include <algorithm>
#include <cstddef>
#include <functional>
#include <map>
#include <string>

VTK_ABI_NAMESPACE_BEGIN
namespace PATH = vtkHDFWriterPaths;
vtkStandardNewMacro(vtkHDFWriter);
vtkCxxSetObjectMacro(vtkHDFWriter, Controller, vtkMultiProcessController);

namespace
{

/**
 * Return the name of a partitioned dataset in a pdc given its index.
 * If not set, generate a name based on the id.
 */
std::string getBlockName(vtkPartitionedDataSetCollection* pdc, unsigned int datasetId)
{
  std::string name;
  if (pdc->GetMetaData(datasetId) && pdc->GetMetaData(datasetId)->Has(vtkCompositeDataSet::NAME()))
  {
    name = pdc->GetMetaData(datasetId)->Get(vtkCompositeDataSet::NAME());
  }
  if (name.empty())
  {
    name = "Block" + vtk::to_string(datasetId);
  }
  return name;
}

/**
 * Return the filename for an external file containing <blockname>, made from
 * the original <filename>.
 */
std::string GetExternalBlockFileName(const std::string& filename, const std::string& blockname)
{
  size_t lastDotPos = filename.find_last_of('.');
  if (lastDotPos != std::string::npos)
  {
    // <FileStem>_<BlockName>.<extension>
    const std::string rawName = filename.substr(0, lastDotPos);
    const std::string extension = filename.substr(lastDotPos);
    return rawName + "_" + blockname + extension;
  }
  // <FileName>_<BlockName>.vtkhdf
  return filename + "_" + blockname + ".vtkhdf";
}

/**
 * Check if the given unstructured grid has polyhedron topology, including
 * empty topology added to keep partition datasets aligned.
 */
bool HasPolyhedra(vtkUnstructuredGrid* input)
{
  return input && input->GetOrientedPolyhedronFaces() != nullptr;
}

/**
 * Return true if any of the input data objects are UG and have polyhedrons.
 */
bool AnyPartHasPolyhedra(
  const std::vector<vtkSmartPointer<vtkDataObject>> parts, vtkMultiProcessController* controller)
{
  int hasPolyhedra = 0;
  for (const auto& part : parts)
  {
    hasPolyhedra |= HasPolyhedra(vtkUnstructuredGrid::SafeDownCast(part)) ? 1 : 0;
  }
  if (controller)
  {
    int globalHasPolyhedra = 0;
    controller->AllReduce(&hasPolyhedra, &globalHasPolyhedra, 1, vtkCommunicator::MAX_OP);
    hasPolyhedra = globalHasPolyhedra;
  }
  return hasPolyhedra != 0;
}

/**
 * Add empty polyhedron topology when needed without modifying the input grids.
 * This is used as a normalization step to make sure all parts are coherent polyhedron-wise
 */
void AddEmptyPolyhedrons(std::vector<vtkSmartPointer<vtkDataObject>>& grids)
{
  for (size_t i = 0; i < grids.size(); i++)
  {
    auto* grid = vtkUnstructuredGrid::SafeDownCast(grids[i]);
    if (grid && !::HasPolyhedra(grid))
    {
      vtkNew<vtkUnstructuredGrid> normalized;
      normalized->ShallowCopy(grid);
      vtkNew<vtkCellArray> faces;
      vtkNew<vtkCellArray> locations;

      // Input does not actually has faces, so just allocate an empty offset array
      vtkNew<vtkIdTypeArray> offsets;
      offsets->SetNumberOfValues(grid->GetNumberOfCells() + 1);
      offsets->FillValue(0);
      vtkNew<vtkIdTypeArray> connectivity;
      locations->SetData(offsets, connectivity);
      normalized->SetPolyhedralCells(grid->GetCellTypes(), grid->GetCells(), locations, faces);
      grids[i] = normalized;
    }
  }
}

/**
 * @struct PolyDataTopos
 * @brief Stores a group name and the corresponding cell array.
 *
 * Use this structure to avoid maintaining two arrays which is error prone (AOS instead of SOA)
 */
struct PolyDataTopos
{
  const char* hdfGroupName;
  vtkCellArray* cellArray;
};

/**
 * Get cell array associated to each topology type
 */
std::vector<::PolyDataTopos> GetCellArraysForTopos(vtkPolyData* polydata)
{
  return {
    { "Vertices", polydata->GetVerts() },
    { "Lines", polydata->GetLines() },
    { "Polygons", polydata->GetPolys() },
    { "Strips", polydata->GetStrips() },
  };
}

/**
 * Determine if the distributed single file mode works for the given input.
 * Fallback on distributed multi-file.
 */
bool IsDistributedSingleFileSupported(vtkDataObject* input, vtkMultiProcessController* controller)
{
  auto isSupportedType = [](vtkDataObject* obj)
  { return vtkUnstructuredGrid::SafeDownCast(obj) || vtkPolyData::SafeDownCast(obj); };
  int supported = !input || isSupportedType(input);
  int hasInput = input != nullptr;
  if (auto* tree = vtkDataObjectTree::SafeDownCast(input))
  {
    supported = 1;
    hasInput = 0;
    vtkSmartPointer<vtkDataObjectTreeIterator> iterator;
    iterator.TakeReference(tree->NewTreeIterator());
    iterator->VisitOnlyLeavesOn();
    iterator->SetSkipEmptyNodes(false);
    for (iterator->InitTraversal(); !iterator->IsDoneWithTraversal(); iterator->GoToNextItem())
    {
      hasInput = 1;
      auto* obj = iterator->GetCurrentDataObject();
      if (obj && !isSupportedType(obj))
      {
        vtkDebugWithObjectMacro(nullptr,
          << "Unsupported distributed single-file type "
          << (iterator->GetCurrentDataObject() ? iterator->GetCurrentDataObject()->GetClassName()
                                               : ""));
        supported = 0;
        break;
      }
    }
  }
  int allSupported = 0;
  int anyInput = 0;
  controller->AllReduce(&supported, &allSupported, 1, vtkCommunicator::MIN_OP);
  controller->AllReduce(&hasInput, &anyInput, 1, vtkCommunicator::MAX_OP);
  return allSupported && anyInput;
}
}

//------------------------------------------------------------------------------
vtkHDFWriter::vtkHDFWriter()
  : Impl(new Implementation(this))
{
  this->SetController(vtkMultiProcessController::GetGlobalController());
  if (this->Controller == nullptr)
  {
    // No multi-process controller has been set, use a dummy one.
    // Mark that it has been created by this process so we can destroy it
    // After the filter execution.
    this->UsesDummyController = true;
    vtkNew<vtkDummyController> controller;
    this->SetController(controller);
  }
}

//------------------------------------------------------------------------------
vtkHDFWriter::~vtkHDFWriter()
{
  this->SetFileName(nullptr);
  this->SetController(nullptr);
}

//------------------------------------------------------------------------------
vtkTypeBool vtkHDFWriter::ProcessRequest(
  vtkInformation* request, vtkInformationVector** inputVector, vtkInformationVector* outputVector)
{
  if (request->Has(vtkDemandDrivenPipeline::REQUEST_INFORMATION()))
  {
    return this->RequestInformation(request, inputVector, outputVector);
  }
  else if (request->Has(vtkStreamingDemandDrivenPipeline::REQUEST_UPDATE_EXTENT()))
  {
    return this->RequestUpdateExtent(request, inputVector, outputVector);
  }
  else if (request->Has(vtkDemandDrivenPipeline::REQUEST_DATA()))
  {
    return this->RequestData(request, inputVector, outputVector);
  }

  return this->Superclass::ProcessRequest(request, inputVector, outputVector);
}

//------------------------------------------------------------------------------
int vtkHDFWriter::RequestInformation(vtkInformation* vtkNotUsed(request),
  vtkInformationVector** inputVector, vtkInformationVector* vtkNotUsed(outputVector))
{
  this->NbPieces = this->Controller ? this->Controller->GetNumberOfProcesses() : 1;
  this->CurrentPiece = this->Controller ? this->Controller->GetLocalProcessId() : 0;

  vtkInformation* inInfo = inputVector[0]->GetInformationObject(0);
  if (this->AppendTimeStep)
  {
    this->IsTemporal = true;
    this->NumberOfTimeSteps = 1;
    this->CurrentTimeIndex = 0;
    this->timeSteps.clear();
    return 1;
  }
  if (inInfo->Has(vtkStreamingDemandDrivenPipeline::TIME_STEPS()))
  {
    this->NumberOfTimeSteps = inInfo->Length(vtkStreamingDemandDrivenPipeline::TIME_STEPS());
    this->timeSteps.resize(this->NumberOfTimeSteps);
    this->IsTemporal = this->WriteAllTimeSteps;
  }
  else
  {
    this->NumberOfTimeSteps = 0;
    this->IsTemporal = false;
    this->timeSteps.clear();
  }

  return 1;
}

//------------------------------------------------------------------------------
int vtkHDFWriter::RequestUpdateExtent(vtkInformation* vtkNotUsed(request),
  vtkInformationVector** inputVector, vtkInformationVector* vtkNotUsed(outputVector))
{
  if (this->Controller)
  {
    vtkInformation* info = inputVector[0]->GetInformationObject(0);
    info->Set(vtkStreamingDemandDrivenPipeline::UPDATE_PIECE_NUMBER(), this->CurrentPiece);
    info->Set(vtkStreamingDemandDrivenPipeline::UPDATE_NUMBER_OF_PIECES(), this->NbPieces);
  }

  vtkInformation* inInfo = inputVector[0]->GetInformationObject(0);
  if (!this->AppendTimeStep && this->WriteAllTimeSteps &&
    inInfo->Has(vtkStreamingDemandDrivenPipeline::TIME_STEPS()))
  {
    inInfo->Get(vtkStreamingDemandDrivenPipeline::TIME_STEPS(), this->timeSteps.data());
    double timeReq = this->timeSteps[this->CurrentTimeIndex];

    inputVector[0]->GetInformationObject(0)->Set(
      vtkStreamingDemandDrivenPipeline::UPDATE_TIME_STEP(), timeReq);
  }
  return 1;
}

//------------------------------------------------------------------------------
int vtkHDFWriter::RequestData(vtkInformation* request,
  vtkInformationVector** vtkNotUsed(inputVector), vtkInformationVector* vtkNotUsed(outputVector))
{
  if (!this->FileName)
  {
    return 1;
  }

  // Compute external flags based on user-defined options
  this->ExternalFlags = (this->UseExternalComposite ? ExternalComposite : ExternalNone) |
    (this->UseExternalTimeSteps ? ExternalTimeSteps : ExternalNone) |
    (this->UseExternalPartitions ? ExternalPartitions : ExternalNone) |
    (this->UseExternalDistributed ? ExternalDistributed : ExternalNone);

  bool ret = this->WriteDataAndReturn();

  if (!ret)
  {
    request->Remove(vtkStreamingDemandDrivenPipeline::CONTINUE_EXECUTING());
    this->CurrentTimeIndex = 0;
    this->Impl->CloseFile();
    return 0;
  }

  if (this->IsTemporal && !this->AppendTimeStep)
  {
    // Tell the pipeline to start looping in order to write all the timesteps
    request->Set(vtkStreamingDemandDrivenPipeline::CONTINUE_EXECUTING(), 1);

    this->CurrentTimeIndex++;
    if (this->CurrentTimeIndex >= this->NumberOfTimeSteps)
    {
      // Tell the pipeline to stop looping.
      request->Set(vtkStreamingDemandDrivenPipeline::CONTINUE_EXECUTING(), 0);
      this->CurrentTimeIndex = 0;
      this->Impl->CloseFile();
    }
  }
  else
  {
    this->CurrentTimeIndex = 0;
    this->Impl->CloseFile();
  }

  if (this->CurrentTimeIndex == 0 && this->NbPieces > 1)
  {
    // In distributed, synchronize all ranks before exiting,
    // so that all files in all ranks are closed before the next operation
    this->Controller->Barrier();
  }

  return ret ? 1 : 0;
}

//------------------------------------------------------------------------------
int vtkHDFWriter::FillInputPortInformation(int port, vtkInformation* info)
{
  if (port != 0)
  {
    return 0;
  }

  info->Set(vtkAlgorithm::INPUT_REQUIRED_DATA_TYPE(), "vtkPolyData");
  info->Append(vtkAlgorithm::INPUT_REQUIRED_DATA_TYPE(), "vtkHyperTreeGrid");
  info->Append(vtkAlgorithm::INPUT_REQUIRED_DATA_TYPE(), "vtkImageData");
  info->Append(vtkAlgorithm::INPUT_REQUIRED_DATA_TYPE(), "vtkRectilinearGrid");
  info->Append(vtkAlgorithm::INPUT_REQUIRED_DATA_TYPE(), "vtkStructuredGrid");
  info->Append(vtkAlgorithm::INPUT_REQUIRED_DATA_TYPE(), "vtkTable");
  info->Append(vtkAlgorithm::INPUT_REQUIRED_DATA_TYPE(), "vtkUnstructuredGrid");
  info->Append(vtkAlgorithm::INPUT_REQUIRED_DATA_TYPE(), "vtkPartitionedDataSetCollection");
  info->Append(vtkAlgorithm::INPUT_REQUIRED_DATA_TYPE(), "vtkPartitionedDataSet");
  info->Append(vtkAlgorithm::INPUT_REQUIRED_DATA_TYPE(), "vtkMultiBlockDataSet");
  return 1;
}

//------------------------------------------------------------------------------
void vtkHDFWriter::PrintSelf(ostream& os, vtkIndent indent)
{
  this->Superclass::PrintSelf(os, indent);
  os << indent << "FileName: " << (this->FileName ? this->FileName : "(none)") << "\n";
  os << indent << "Overwrite: " << (this->Overwrite ? "yes" : "no") << "\n";
  os << indent << "WriteAllTimeSteps: " << (this->WriteAllTimeSteps ? "yes" : "no") << "\n";
  os << indent << "AppendTimeStep: " << (this->AppendTimeStep ? "yes" : "no") << "\n";
  os << indent << "ChunkSize: " << this->ChunkSize << "\n";
  os << indent << "CompressionLevel: " << this->CompressionLevel << "\n";

  os << indent << "UseExternalDistributed: " << (this->UseExternalDistributed ? "yes" : "no")
     << "\n";
  os << indent << "UseExternalComposite: " << (this->UseExternalComposite ? "yes" : "no") << "\n";
  os << indent << "UseExternalTimeSteps: " << (this->UseExternalTimeSteps ? "yes" : "no") << "\n";
  os << indent << "UseExternalPartitions: " << (this->UseExternalPartitions ? "yes" : "no") << "\n";
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::InitializeAppendTimeIndex()
{
  double previousTimeValue = 0.0;
  const int previousSteps = this->Impl->ReadNumberOfTimeSteps(previousTimeValue);
  if (previousSteps < 0)
  {
    vtkErrorMacro("AppendTimeStep requires an existing temporal VTKHDF file");
    return false;
  }
  vtkInformation* inputInfo = this->GetInput()->GetInformation();
  if (inputInfo->Has(vtkDataObject::DATA_TIME_STEP()))
  {
    this->AppendTimeValue = inputInfo->Get(vtkDataObject::DATA_TIME_STEP());
  }
  else
  {
    this->AppendTimeValue = previousSteps > 0 ? previousTimeValue + 1.0 : 0.0;
  }

  if (previousSteps > 0 && this->AppendTimeValue <= previousTimeValue)
  {
    vtkErrorMacro("Appended time value ("
      << this->AppendTimeValue << ") must be strictly greater than the previous time value ("
      << previousTimeValue << ")");
    return false;
  }

  this->CurrentTimeIndex = previousSteps;
  this->NumberOfTimeSteps = previousSteps + 1;
  return true;
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::CheckOptionsCompatibility(vtkDataObject* input)
{
  if (this->AppendTimeStep)
  {
    if (this->WriteAllTimeSteps)
    {
      vtkWarningMacro("AppendTimeStep overrides WriteAllTimeSteps."
                      "Only the current input timestep will be appended.");
    }
    if (this->ExternalFlags > 0)
    {
      vtkWarningMacro("AppendTimeStep disables all external-file options");
    }
    this->ExternalFlags = 0;
  }

  // For now, distributed writing is only available for (partitioned) UnstructuredGrid/PolyData.
  // And is not compatible with other external files options.
  // Other distributed inputs use external files.
  bool singleFileEnabled = !this->ExternalFlags && this->NbPieces > 1;
  const bool supportedInput = (singleFileEnabled || this->AppendTimeStep) &&
    ::IsDistributedSingleFileSupported(input, this->Controller);
  if (this->AppendTimeStep && !supportedInput)
  {
    vtkErrorMacro("AppendTimeStep supports only UnstructuredGrid and PolyData inputs, "
                  "including partitioned/composite containers with those leaf types");
    return false;
  }
  this->Impl->SetUseDistributedWriting(singleFileEnabled && supportedInput);
  vtkDebugMacro(<< "Using single file distributed mode? "
                << (this->Impl->GetUseDistributedWriting() ? "yes" : "no"));

  if (this->AppendTimeStep && this->NbPieces > 1 && !this->Impl->GetUseDistributedWriting())
  {
    vtkErrorMacro("AppendTimeStep requires supported shared-file distributed writing");
    return false;
  }
  return true;
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::WriteDataAndReturn()
{
  vtkDataObject* input = this->GetInput();

  if (this->CurrentTimeIndex == 0)
  {
    this->Impl->ClearSubfiles();
  }
  this->Impl->SetSubFilesReady(false);
  this->Impl->SetCompressionLevel(this->CompressionLevel);
  this->Impl->SetChunkSize(this->ChunkSize);

  if (!this->CheckOptionsCompatibility(input))
  {
    return false;
  }

  if (this->AppendTimeStep)
  {
    // Retrieve existing temporal data from the file
    int exists = vtksys::SystemTools::FileExists(this->FileName) ? 1 : 0;
    this->Controller->Broadcast(&exists, 1, 0);
    if ((exists && !this->Impl->OpenFile(this->FileName)) || !this->InitializeAppendTimeIndex())
    {
      this->Impl->CloseFile();
      return false;
    }
  }

  // Root file group only needs to be opened for the first timestep
  if (this->CurrentTimeIndex == 0)
  {
    // Write all pieces concurrently
    if (this->NbPieces > 1 && !this->Impl->GetUseDistributedWriting())
    {
      const std::string partitionSuffix = "part" + vtk::to_string(this->CurrentPiece);
      const std::string filePath =
        ::GetExternalBlockFileName(std::string(this->FileName), partitionSuffix);
      if (!this->Impl->CreateFile(this->Overwrite, filePath))
      {
        vtkErrorMacro(<< "Could not create file : " << filePath);
        return false;
      }
    }
    else
    {
      if (!this->Impl->CreateFile(this->Overwrite, this->FileName))
      {
        vtkErrorMacro(<< "Could not create file : " << this->FileName);
        return false;
      }
    }
  }

  // Wait for the file to be created
  this->Controller->Barrier();

  // Write the time step data in an external file
  if (this->IsTemporal &&
    (this->ExternalFlags & (ExternalTimeSteps | ExternalPartitions | ExternalComposite)))
  {
    const std::string timestepSuffix = vtk::to_string(this->CurrentTimeIndex);
    const std::string container = this->NbPieces > 1
      ? ::GetExternalBlockFileName(this->FileName, "part" + vtk::to_string(this->CurrentPiece))
      : std::string(this->FileName);
    const std::string subFilePath = ::GetExternalBlockFileName(container, timestepSuffix);
    vtkNew<vtkHDFWriter> writer;
    vtkNew<vtkDummyController> controller;
    writer->SetController(controller);
    writer->SetWriteAllTimeSteps(false);
    writer->SetInputData(input);
    writer->SetFileName(subFilePath.c_str());
    writer->SetCompressionLevel(this->CompressionLevel);
    writer->SetChunkSize(this->ChunkSize);
    writer->SetUseExternalComposite(this->ExternalFlags & ExternalComposite);
    writer->SetUseExternalPartitions(this->ExternalFlags & ExternalPartitions);
    if (!writer->Write())
    {
      vtkErrorMacro(<< "Could not write timestep file " << subFilePath);
      return false;
    }
    if (!this->Impl->OpenSubfile(subFilePath))
    {
      vtkErrorMacro(<< "Could not open subfile" << subFilePath);
      return false;
    }
    this->Impl->SetSubfilesAreTimeSteps(true);
    if (this->CurrentTimeIndex == this->NumberOfTimeSteps - 1)
    {
      // On the last timestep, the implementation creates virtual datasets referencing all
      // Subfiles. This can only be done once we know the size of all sub-datasets.
      this->Impl->SetSubFilesReady(true);
    }
  }

  this->Impl->InitializeFieldData(input);
  if (!(this->ExternalFlags & ExternalDistributed) && !this->Impl->GetSubFilesReady())
  {
    if (!this->Impl->CollectOffsets(this->Impl->GetRoot(), input))
    {
      return false;
    }
  }

  if (!this->DispatchDataObject(this->Impl->GetRoot(), input))
  {
    vtkErrorMacro(
      "Could not write " << input->GetClassName() << " to file " << this->GetFileName());
    return false;
  }

  this->UpdatePreviousStepMeshMTime(input);

  // Write the metafile for distributed datasets, gathering information from all timesteps
  if (this->NbPieces > 1 && !this->Impl->GetUseDistributedWriting() &&
    !this->WriteDistributedMetafile(input))
  {
    vtkErrorMacro("Could not write distributed metafile");
    return false;
  }

  return true;
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::WriteDistributedMetafile(vtkDataObject* input)
{
  // Only relevant on the last time step
  if (this->IsTemporal && this->CurrentTimeIndex != this->NumberOfTimeSteps - 1)
  {
    return true;
  }

  this->Impl->CloseFile();
  this->Impl->ClearSubfiles();

  // Make sure all processes have written and closed their associated subfile
  this->Controller->Barrier();

  if (this->CurrentPiece == 0)
  {
    this->Impl->CreateFile(this->Overwrite, this->FileName);
    for (int i = 0; i < this->NbPieces; i++)
    {
      const std::string partitionSuffix = "part" + vtk::to_string(i);
      const std::string subFilePath =
        ::GetExternalBlockFileName(std::string(this->FileName), partitionSuffix);
      if (!this->Impl->OpenSubfile(subFilePath))
      {
        vtkErrorMacro(<< "Could not open subfile" << subFilePath);
      }
    }
    vtkDebugMacro("Starting to write meta distributed file");

    this->Impl->SetSubFilesReady(true);
    this->CurrentTimeIndex = 0; // Reset time so that datasets are initialized properly

    /* This is a special writing pass. The dataset will be processed and go through writing
    all datasets for its type, except that write operations will be different:
    instead of writing the data actually associated to the input data object,
    write commands will instead gather information from all previously written distributed
    pieces, and create virtual datasets referencing them. */
    vtkSmartPointer<vtkDataObject> representative = input;
    auto* pointSet = vtkPointSet::SafeDownCast(input);
    if (pointSet && pointSet->GetNumberOfPoints() == 0)
    {
      if (!this->Impl->CreateRepresentativeFromSubfile(
            vtkHDFUtilities::VTKHDF_ROOT_PATH, representative))
      {
        return false;
      }
    }
    if (!this->DispatchDataObject(this->Impl->GetRoot(), representative))
    {
      vtkErrorMacro("Failed to write meta data object");
      return false;
    }
  }

  // Set the time value back to where it was, to stop executing
  this->CurrentTimeIndex = this->NumberOfTimeSteps - 1;
  return true;
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::DispatchDataObject(hid_t group, vtkDataObject* input, unsigned int partId)
{
  if (!input)
  {
    vtkErrorMacro(<< "A vtkDataObject input is required.");
    return false;
  }

  if (this->FileName == nullptr)
  {
    vtkErrorMacro(<< "Please specify FileName to use.");
    return false;
  }

  // Process composite types
  if (auto partitionedDS = vtkPartitionedDataSet::SafeDownCast(input))
  {
    return this->WriteDatasetToFile(group, partitionedDS);
  }
  if (auto dataObjectTree = vtkDataObjectTree::SafeDownCast(input))
  {
    return this->WriteDatasetToFile(group, dataObjectTree);
  }

  if (!this->UpdateStepsGroupCommon(group, input, partId))
  {
    return false;
  }
  if (!this->Impl->WriteHeader(group, std::string(input->GetClassName()).substr(3).c_str()))
  {
    return false;
  }

  // Process simple types
  if (auto imageData = vtkImageData::SafeDownCast(input))
  {
    return this->WriteDatasetToFile(group, imageData, partId);
  }
  if (auto rectiGrid = vtkRectilinearGrid::SafeDownCast(input))
  {
    return this->WriteDatasetToFile(group, rectiGrid, partId);
  }
  if (auto structuredGrid = vtkStructuredGrid::SafeDownCast(input))
  {
    return this->WriteDatasetToFile(group, structuredGrid, partId);
  }
  if (auto table = vtkTable::SafeDownCast(input))
  {
    return this->WriteDatasetToFile(group, table, partId);
  }
  if (auto polyData = vtkPolyData::SafeDownCast(input))
  {
    return this->WriteDatasetToFile(group, polyData, partId);
  }
  if (auto unstructuredGrid = vtkUnstructuredGrid::SafeDownCast(input))
  {
    return this->WriteDatasetToFile(group, unstructuredGrid, partId);
  }
  if (auto htg = vtkHyperTreeGrid::SafeDownCast(input))
  {
    return this->WriteDatasetToFile(group, htg, partId);
  }

  vtkErrorMacro(<< "Dataset type not supported: " << input->GetClassName());
  return false;
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::WriteDatasetToFile(hid_t group, vtkImageData* input, unsigned int partId)
{
  if (this->ExternalFlags & ExternalTimeSteps)
  {
    vtkErrorMacro(<< "External time steps are not supported for ImageData " << this->FileName);
    return false;
  }

  bool writeSuccess = true;

  int extent[6];
  input->GetExtent(extent);
  writeSuccess &= this->Impl->CreateVectorAttribute(
                    group, "WholeExtent", H5T_NATIVE_INT, 6, extent) != H5I_INVALID_HID;

  double origin[3];
  input->GetOrigin(origin);
  writeSuccess &= this->Impl->CreateVectorAttribute(
                    group, "Origin", H5T_NATIVE_DOUBLE, 3, origin) != H5I_INVALID_HID;

  double spacing[3];
  input->GetSpacing(spacing);
  writeSuccess &= this->Impl->CreateVectorAttribute(
                    group, "Spacing", H5T_NATIVE_DOUBLE, 3, spacing) != H5I_INVALID_HID;

  const double* direction = input->GetDirectionMatrix()->GetData();
  writeSuccess &= this->Impl->CreateVectorAttribute(
                    group, "Direction", H5T_NATIVE_DOUBLE, 9, direction) != H5I_INVALID_HID;

  std::vector<int> dims(3);
  input->GetDimensions(dims.data());

  writeSuccess &= this->AppendDataSetAttributes(group, input, partId, nullptr, dims);
  return writeSuccess;
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::WriteDatasetToFile(hid_t group, vtkRectilinearGrid* input, unsigned int partId)
{
  if (this->CurrentTimeIndex == 0 && partId == 0 && !this->InitializeTemporalRectilinearGrid(group))
  {
    vtkErrorMacro(<< "Temporal polydata initialization failed for RectilinearGrid "
                  << this->FileName);
  }

  if (!this->UpdateStepsGroup(group, input))
  {
    vtkErrorMacro(<< "Failed to update steps group for " << this->FileName);
    return false;
  }

  if (this->ExternalFlags & ExternalTimeSteps)
  {
    vtkErrorMacro(<< "External time steps are not supported for RectilinearGrid "
                  << this->FileName);
    return false;
  }

  std::vector<int> dims(3);
  input->GetDimensions(dims.data());

  bool writeSuccess = true;
  writeSuccess &= this->Impl->CreateVectorAttribute(
                    group, "Dimensions", H5T_NATIVE_INT, 3, dims.data()) != H5I_INVALID_HID;

  writeSuccess &= this->AppendRectilinearCoordinates(group, partId, input);
  writeSuccess &= this->AppendDataSetAttributes(group, input, partId, nullptr, dims);
  return writeSuccess;
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::WriteDatasetToFile(hid_t group, vtkStructuredGrid* input, unsigned int partId)
{
  if (this->CurrentTimeIndex == 0 && partId == 0 && !this->InitializeTemporalStructuredGrid(group))
  {
    vtkErrorMacro(<< "Temporal structured grid initialization failed for RectilinearGrid "
                  << this->FileName);
  }

  if (!this->UpdateStepsGroup(group, input))
  {
    vtkErrorMacro(<< "Failed to update steps group for " << this->FileName);
    return false;
  }

  if (this->ExternalFlags & ExternalTimeSteps)
  {
    vtkErrorMacro(<< "External time steps are not supported for StructuredGrid " << this->FileName);
    return false;
  }

  std::vector<int> dims(3);
  input->GetDimensions(dims.data());

  bool writeSuccess = true;
  writeSuccess &= this->Impl->CreateVectorAttribute(
                    group, "Dimensions", H5T_NATIVE_INT, 3, dims.data()) != H5I_INVALID_HID;

  if (this->IsTemporal && this->CurrentTimeIndex == 0 && partId == 0)
  {
    int components = 3;
    vtkPoints* points = input->GetPoints();
    hid_t datatype = vtkHDFUtilities::getH5TypeFromVtkType(VTK_DOUBLE);
    if (points)
    {
      vtkAbstractArray* pointArray = points->GetData();
      datatype = vtkHDFUtilities::getH5TypeFromVtkType(pointArray->GetDataType());
      components = pointArray->GetNumberOfComponents();
    }

    // Create resizeable 'Points' dataset
    // The first dimension represents time
    std::vector<hsize_t> dimensions{ 0, static_cast<hsize_t>(dims[0]),
      static_cast<hsize_t>(dims[1]), static_cast<hsize_t>(dims[2]),
      static_cast<hsize_t>(components) };

    std::vector<hsize_t> pointChunkSize{ 1,
      static_cast<hsize_t>(std::min(this->ChunkSize, dims[0])),
      static_cast<hsize_t>(std::min(this->ChunkSize, dims[1])),
      static_cast<hsize_t>(std::min(this->ChunkSize, dims[2])), static_cast<hsize_t>(components) };

    writeSuccess &= this->Impl->InitDynamicDataset(
      group, std::string(PATH::POINTS), datatype, dimensions, pointChunkSize);
  }
  writeSuccess &= this->AppendPoints(group, partId, input, dims.data());
  writeSuccess &= this->AppendDataSetAttributes(group, input, partId, nullptr, dims);
  return writeSuccess;
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::WriteDatasetToFile(hid_t group, vtkTable* input, unsigned int partId)
{
  bool writeSuccess = true;

  writeSuccess &= this->Impl->AddOrCreateSingleRowDataset(
    group, partId, "NumberOfRows", { input->GetNumberOfRows() });
  writeSuccess &= this->AppendDataSetAttributes(group, input, partId);
  return writeSuccess;
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::WriteDatasetToFile(hid_t group, vtkPolyData* input, unsigned int partId)
{
  // For each primitive type, create a group and datasets/dataspaces
  auto cellArrayTopos = ::GetCellArraysForTopos(input);
  for (const auto& cellArrayTopo : cellArrayTopos)
  {
    const char* groupName = cellArrayTopo.hdfGroupName;
    vtkHDF::ScopedH5GHandle topoGroup = this->Impl->CreateHdfGroup(group, groupName);
    if (topoGroup == H5I_INVALID_HID)
    {
      vtkErrorMacro(<< "Can not create " << groupName
                    << " group during temporal initialization when creating: " << this->FileName);
      return false;
    }
  }
  if (this->CurrentTimeIndex == 0 && partId == 0 && !this->InitializeTemporalPolyData(group))
  {
    vtkErrorMacro(<< "Temporal polydata initialization failed for PolyData " << this->FileName);
    return false;
  }
  if (!this->UpdateStepsGroup(group, input, partId))
  {
    vtkErrorMacro(<< "Failed to update steps group for " << this->FileName);
    return false;
  }

  bool writeSuccess = true;

  if (this->HasGeometryChangedFromPreviousStep(input) || this->CurrentTimeIndex == 0)
  {
    writeSuccess &= this->AppendNumberOfPoints(group, partId, input);
    writeSuccess &= this->AppendPoints(group, partId, input);
    writeSuccess &= this->AppendPrimitiveCells(group, partId, input);
  }
  writeSuccess &= this->AppendDataArrays(group, input, partId);
  return writeSuccess;
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::WriteDatasetToFile(hid_t group, vtkUnstructuredGrid* input, unsigned int partId)
{
  const bool hasPolyhedra = ::AnyPartHasPolyhedra(
    { input }, this->Impl->GetUseDistributedWriting() ? this->Controller : nullptr);

  std::vector<vtkSmartPointer<vtkDataObject>> normalized{ input };
  if (hasPolyhedra)
  {
    ::AddEmptyPolyhedrons(normalized);
    input = vtkUnstructuredGrid::SafeDownCast(normalized.front());
  }

  if (this->CurrentTimeIndex == 0 && partId == 0)
  {
    if (!this->InitializeTemporalUnstructuredGrid(group))
    {
      vtkErrorMacro(<< "Temporal initialization failed for Unstructured grid " << this->FileName);
      return false;
    }

    if (hasPolyhedra && !this->InitializeTemporalPolyhedra(group))
    {
      vtkErrorMacro(<< "Temporal initialization failed for polyhedra in Unstructured grid "
                    << this->FileName);
      return false;
    }
  }

  vtkCellArray* cells = input->GetCells();

  bool writeSuccess = true;

  if (this->HasGeometryChangedFromPreviousStep(input) || this->CurrentTimeIndex == 0)
  {
    writeSuccess &= this->AppendNumberOfPoints(group, partId, input);
    writeSuccess &= this->AppendNumberOfCells(group, partId, cells);
    writeSuccess &= this->AppendNumberOfConnectivityIds(group, partId, cells);
    writeSuccess &= this->AppendPoints(group, partId, input);
    writeSuccess &= this->AppendCellTypes(group, partId, input);
    writeSuccess &= this->AppendConnectivity(group, partId, cells);

    if (hasPolyhedra)
    {
      writeSuccess &=
        this->AppendNumberOfFaceConnectivityIds(group, partId, input->GetOrientedPolyhedronFaces());
      writeSuccess &= this->AppendNumberOfFaces(group, partId, input->GetOrientedPolyhedronFaces());
      writeSuccess &=
        this->AppendFaceConnectivity(group, partId, input->GetOrientedPolyhedronFaces());
      writeSuccess &= this->AppendFaceOffsets(group, partId, input->GetOrientedPolyhedronFaces());
      writeSuccess &=
        this->AppendPolyhedronToFaces(group, partId, input->GetOrientedPolyhedronFaceLocations());
      writeSuccess &=
        this->AppendPolyhedronOffsets(group, partId, input->GetOrientedPolyhedronFaceLocations());
      writeSuccess &= this->AppendNumberOfPolyhedronToFaceIds(
        group, partId, input->GetOrientedPolyhedronFaceLocations());
    }
    writeSuccess &= this->AppendOffsets(group, partId, cells);
  }

  writeSuccess &= this->AppendDataArrays(group, input, partId);

  if (!this->UpdateStepsGroup(group, input, partId))
  {
    vtkErrorMacro(<< "Failed to update steps group for timestep " << this->CurrentTimeIndex
                  << " for file " << this->FileName);
    return false;
  }

  return writeSuccess;
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::WriteDatasetToFile(hid_t group, vtkHyperTreeGrid* input, unsigned int partId)
{
  if (this->CurrentTimeIndex == 0 && partId == 0 && !this->InitializeTemporalHTG(group))
  {
    vtkErrorMacro(<< "Temporal initialization failed for Unstructured grid " << this->FileName);
    return false;
  }

  // Write uninitialized HTGs properly
  unsigned int branchFactor = std::max<unsigned int>(2, input->GetBranchFactor());
  this->Impl->CreateScalarAttribute(group, "BranchFactor", branchFactor);
  int dims[3];
  input->GetDimensions(dims);
  this->Impl->CreateVectorAttribute(group, "Dimensions", H5T_NATIVE_INT, 3, dims);

  this->Impl->CreateScalarAttribute(
    group, "TransposedRootIndexing", input->GetTransposedRootIndexing());
  if (input->GetHasInterface())
  {
    this->Impl->CreateStringAttribute(
      group, "InterfaceInterceptsName", input->GetInterfaceInterceptsName());
    this->Impl->CreateStringAttribute(
      group, "InterfaceNormalsName", input->GetInterfaceNormalsName());
  }

  if (input->GetMaxNumberOfTrees() > 0)
  {
    auto xcoords = input->GetXCoordinates();
    this->Impl->AddOrCreateDataset(group, partId, std::string(PATH::XCOORDS),
      vtkHDFUtilities::getH5TypeFromVtkType(xcoords->GetDataType()), xcoords);
    auto ycoords = input->GetYCoordinates();
    this->Impl->AddOrCreateDataset(group, partId, std::string(PATH::YCOORDS),
      vtkHDFUtilities::getH5TypeFromVtkType(ycoords->GetDataType()), ycoords);

    auto zcoords = input->GetZCoordinates();
    this->Impl->AddOrCreateDataset(group, partId, std::string(PATH::ZCOORDS),
      vtkHDFUtilities::getH5TypeFromVtkType(zcoords->GetDataType()), zcoords);
  }
  else
  {
    // When HTG are initialized without any trees, an empty tuple is pushed in coordinate arrays.
    // We don't want to write it to the file.
    vtkNew<vtkDoubleArray> empty;
    this->Impl->AddOrCreateDataset(group, partId, std::string(PATH::XCOORDS),
      vtkHDFUtilities::getH5TypeFromVtkType(VTK_DOUBLE), empty);
    this->Impl->AddOrCreateDataset(group, partId, std::string(PATH::YCOORDS),
      vtkHDFUtilities::getH5TypeFromVtkType(VTK_DOUBLE), empty);
    this->Impl->AddOrCreateDataset(group, partId, std::string(PATH::ZCOORDS),
      vtkHDFUtilities::getH5TypeFromVtkType(VTK_DOUBLE), empty);
  }

  vtkNew<vtkBitArray> descriptors;
  vtkNew<vtkTypeInt64Array> treeIds;
  vtkNew<vtkTypeInt64Array> numberOfCellsPerDepth;
  vtkNew<vtkTypeUInt32Array> depthPerTree;
  vtkNew<vtkIdList> breadthFirstIdMap;

  treeIds->SetNumberOfValues(input->GetNumberOfNonEmptyTrees());
  depthPerTree->SetNumberOfValues(input->GetNumberOfNonEmptyTrees());

  vtkHyperTreeGrid::vtkHyperTreeGridIterator it;
  input->InitializeTreeIterator(it);
  vtkIdType inIndex = 0;
  vtkIdType currentId = 0;
  vtkIdType numberOfDepths = 0;
  while (it.GetNextTree(inIndex))
  {
    vtkHyperTree* tree = input->GetTree(inIndex);

    vtkIdType previousSize = numberOfCellsPerDepth->GetNumberOfValues();
    tree->ComputeBreadthFirstOrderDescriptor(input->GetDepthLimiter(), input->GetMask(),
      numberOfCellsPerDepth, descriptors, breadthFirstIdMap);
    treeIds->SetValue(currentId, inIndex);
    depthPerTree->SetValue(currentId, numberOfCellsPerDepth->GetNumberOfValues() - previousSize);
    numberOfDepths += depthPerTree->GetValue(currentId++);
  }

  // Compute total number of cells
  vtkIdType numCells = 0;
  for (int i = 0; i < numberOfCellsPerDepth->GetNumberOfValues(); i++)
  {
    numCells += numberOfCellsPerDepth->GetValue(i);
  }

  // Pad descriptor byte with trailing zeroes
  vtkIdType descriptorsSize = descriptors->GetNumberOfValues();
  while (descriptors->GetNumberOfValues() % 8 != 0)
  {
    descriptors->InsertNextValue(0);
  }

  vtkNew<vtkUnsignedCharArray> packedDescriptors;
  packedDescriptors->SetNumberOfValues(descriptors->GetNumberOfValues() / 8);
  packedDescriptors->SetVoidArray( // NOLINTNEXTLINE(bugprone-unsafe-functions)
    descriptors->GetVoidPointer(0), packedDescriptors->GetNumberOfValues(), 1);

  vtkIdType maskSizeBytes = 0;
  if (input->HasMask() && input->GetMask())
  {
    vtkBitArray* mask = input->GetMask();

    vtkNew<vtkBitArray> breadthFirstReorderedMask;
    breadthFirstReorderedMask->SetNumberOfComponents(mask->GetNumberOfComponents());
    breadthFirstReorderedMask->SetNumberOfTuples(breadthFirstIdMap->GetNumberOfIds());
    mask->GetTuples(breadthFirstIdMap, breadthFirstReorderedMask);

    while (breadthFirstReorderedMask->GetNumberOfValues() % 8 != 0)
    {
      breadthFirstReorderedMask->InsertNextValue(0);
    }
    vtkNew<vtkUnsignedCharArray> packedMask;
    packedMask->SetNumberOfValues(breadthFirstReorderedMask->GetNumberOfValues() / 8);
    maskSizeBytes = packedMask->GetNumberOfValues();
    packedMask->SetVoidArray( // NOLINTNEXTLINE(bugprone-unsafe-functions)
      breadthFirstReorderedMask->GetVoidPointer(0), packedMask->GetNumberOfValues(), 1);
    this->Impl->AddOrCreateDataset(
      group, partId, std::string(PATH::MASK), H5T_STD_U8LE, packedMask);
  }

  this->Impl->AddOrCreateSingleRowDataset(
    group, partId, std::string(PATH::NUMBER_OF_DEPTHS), { numberOfDepths });
  this->Impl->AddOrCreateSingleRowDataset(
    group, partId, std::string(PATH::NUMBER_OF_TREES), { currentId });
  this->Impl->AddOrCreateSingleRowDataset(
    group, partId, std::string(PATH::NUMBER_OF_CELLS), { numCells });
  this->Impl->AddOrCreateSingleRowDataset(
    group, partId, std::string(PATH::DESCRIPTORS_SIZE), { descriptorsSize });
  this->Impl->AddOrCreateDataset(
    group, partId, std::string(PATH::TREE_IDS), H5T_STD_I64LE, treeIds);
  this->Impl->AddOrCreateDataset(
    group, partId, std::string(PATH::DEPTH_PER_TREE), H5T_STD_I64LE, depthPerTree);
  this->Impl->AddOrCreateDataset(group, partId, std::string(PATH::NUMBER_OF_CELLS_PER_TREE_DEPTH),
    H5T_STD_I64LE, numberOfCellsPerDepth);
  this->Impl->AddOrCreateDataset(
    group, partId, std::string(PATH::DESCRIPTORS), H5T_STD_U8LE, packedDescriptors);

  if (!this->UpdateStepsGroup(group, input, partId, numberOfCellsPerDepth->GetNumberOfTuples(),
        packedDescriptors->GetNumberOfTuples(), maskSizeBytes))
  {
    vtkErrorMacro(<< "Failed to update steps group for timestep " << this->CurrentTimeIndex
                  << " for file " << this->FileName);
    return false;
  }

  // Write cell arrays
  this->AppendDataSetAttributes(group, input, partId, breadthFirstIdMap);
  return true;
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::WriteDatasetToFile(hid_t group, vtkPartitionedDataSet* input)
{
  // For distributed writing all MPI ranks need to write synchronously,
  // So they need to write an equal number of partitions.
  // Find the maximum number of partitions a rank holds to loop
  std::vector<vtkSmartPointer<vtkDataObject>> nonNullParts;
  for (unsigned int i = 0; i < input->GetNumberOfPartitions(); i++)
  {
    if (auto* obj = input->GetPartitionAsDataObject(i))
    {
      nonNullParts.emplace_back(obj);
    }
  }
  vtkIdType numNonNullParts = static_cast<vtkIdType>(nonNullParts.size());
  const bool hasPolyhedra = ::AnyPartHasPolyhedra(nonNullParts,
    this->NbPieces > 1 && !this->Impl->GetSubFilesReady() ? this->Controller : nullptr);
  if (hasPolyhedra)
  {
    // In case at least 1 part in any rank has polyhedron, all parts must also have polyhedrons.
    ::AddEmptyPolyhedrons(nonNullParts);
  }

  if (numNonNullParts == 0 && this->Impl->GetSubFilesReady())
  {
    // No local non-null partitions but we need to write the meta-file,
    // build one using data from subfiles
    vtkSmartPointer<vtkDataObject> representative;
    if (!this->Impl->CreateRepresentativeFromSubfile(
          this->Impl->GetGroupName(group), representative))
    {
      return false;
    }
    return !representative || this->DispatchDataObject(group, representative);
  }
  vtkIdType maxNonNullParts = numNonNullParts;
  if (this->Impl->GetUseDistributedWriting())
  {
    this->Controller->AllReduce(&numNonNullParts, &maxNonNullParts, 1, vtkCommunicator::MAX_OP);
  }
  vtkDebugMacro(<< "Partitioned input has " << numNonNullParts
                << " maximum non null parts across ranks");

  bool success = true;
  int nonNullPartCount = 0;
  vtkSmartPointer<vtkDataObject> partition;
  for (vtkIdType partIndex = 0; partIndex < maxNonNullParts; partIndex++)
  {
    vtkDebugMacro(<< "Processing partition #" << partIndex << " at time step "
                  << this->CurrentTimeIndex);

    // Create empty placeholder partition with the same arrays as the non null part when null
    if (this->Impl->GetUseDistributedWriting())
    {
      partition = this->Impl->CreateEmptyPartition(
        partIndex < numNonNullParts ? nonNullParts[partIndex] : nullptr);
    }
    else
    {
      partition = nonNullParts[partIndex];
    }

    if (partition == nullptr)
    {
      vtkErrorMacro(
        "Unexpected null partition: at least one partition across all ranks should be non null");
      return false;
    }

    // Write individual partitions in different files
    if ((this->ExternalFlags & ExternalPartitions) && !this->Impl->GetSubFilesReady() &&
      !this->Impl->GetSubfilesAreTimeSteps())
    {
      const std::string partitionSuffix = "part" + vtk::to_string(nonNullPartCount);
      const std::string container = this->NbPieces > 1 && !this->Impl->GetUseDistributedWriting()
        ? ::GetExternalBlockFileName(this->FileName, "part" + vtk::to_string(this->CurrentPiece))
        : std::string(this->FileName);
      const std::string subFilePath = ::GetExternalBlockFileName(container, partitionSuffix);
      vtkNew<vtkHDFWriter> writer;
      // We don't want collective writes on partition files, set another controller
      vtkNew<vtkDummyController> controller;
      writer->SetController(controller);
      writer->SetInputData(partition);
      writer->SetFileName(subFilePath.c_str());
      writer->SetCompressionLevel(this->CompressionLevel);
      writer->SetChunkSize(this->ChunkSize);
      if (!writer->Write())
      {
        vtkErrorMacro(<< "Could not write partition file " << subFilePath);
        return false;
      }
      if (!this->Impl->OpenSubfile(subFilePath))
      {
        vtkErrorMacro(<< "Could not open subfile" << subFilePath);
      }
    }
    else if (!this->Impl->GetSubFilesReady())
    {
      success &= this->DispatchDataObject(group, partition, nonNullPartCount);
    }

    nonNullPartCount++;
  }

  if (partition &&
    (((this->ExternalFlags & ExternalPartitions) && !this->Impl->GetSubfilesAreTimeSteps()) ||
      this->Impl->GetSubFilesReady()))
  {
    // On the last partition, the implementation creates virtual datasets referencing all
    // Subfiles. This can only be done once we know the size of all sub-datasets.
    bool save = this->Impl->GetSubFilesReady();
    this->Impl->SetSubFilesReady(true);
    // Use partId = 0 so datasets are initialized properly before (virtual) content is added,
    // Only when no steps are added, because temporal already initializes datasets properly.
    unsigned int partId =
      this->IsTemporal && (this->NbPieces <= 1 || this->Impl->GetSubfilesAreTimeSteps())
      ? nonNullPartCount - 1
      : 0;
    success &= this->DispatchDataObject(group, partition, partId);
    this->Impl->SetSubFilesReady(save);
  }
  return success;
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::WriteDatasetToFile(hid_t group, vtkDataObjectTree* input)
{
  bool writeSuccess = true;

  if (this->ExternalFlags & ExternalPartitions)
  {
    // When writing partitions in individual files,
    // force writing each vtkPartitionedDataset in a different file.
    this->ExternalFlags |= ExternalComposite;
  }

  if (auto* pdc = vtkPartitionedDataSetCollection::SafeDownCast(input))
  {
    auto pdcCopy = vtk::TakeSmartPointer(vtkPartitionedDataSetCollection::New());
    vtkNew<vtkDataAssembly> assembly;
    if (!pdc->GetDataAssembly())
    {
      vtkDataAssemblyUtilities::GenerateHierarchy(pdc, assembly, pdcCopy);
    }
    else
    {
      pdcCopy = pdc;
    }

    writeSuccess &= this->Impl->WriteHeader(group, "PartitionedDataSetCollection");

    // Write vtkPartitionedDataSets, at the top level
    writeSuccess &= this->AppendBlocks(group, pdcCopy);

    // For PDC, the assembly is stored in the separate vtkDataAssembly structure
    if (this->CurrentTimeIndex == 0)
    {
      writeSuccess &=
        this->AppendAssembly(this->Impl->CreateHdfGroupWithLinkOrder(group, "Assembly"), pdcCopy);
    }
  }
  else if (auto* mb = vtkMultiBlockDataSet::SafeDownCast(input))
  {
    writeSuccess &= this->Impl->WriteHeader(group, "MultiBlockDataSet");
    this->Impl->CreateHdfGroupWithLinkOrder(group, "Assembly");
    int leafIndex = 0;
    writeSuccess &=
      this->AppendMultiblock(this->Impl->OpenExistingGroup(group, "Assembly"), mb, leafIndex);
  }
  else
  {
    vtkErrorMacro("Unsupported vtkDataObjectTree subclass. This writer only supports "
                  "vtkPartitionedDataSetCollection and vtkMultiBlockDataSet.");
    return false;
  }

  return writeSuccess;
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::UpdateStepsGroupCommon(hid_t group, vtkDataObject* input, unsigned int partId)
{
  if (!this->IsTemporal)
  {
    return true;
  }

  if (this->Impl->GetStepsGroup(group) < 0)
  {
    if (!this->Impl->CreateStepsGroup(group))
    {
      vtkErrorMacro("Could not create steps group");
      return false;
    }

    if (!this->AppendTimeValues(this->Impl->GetStepsGroup(group)))
    {
      vtkErrorMacro(<< "Could not initialize temporal time values for " << input->GetClassName()
                    << " in " << this->FileName);
      return false;
    }
  }

  else if (this->AppendTimeStep && partId == 0 &&
    this->Impl->GetDataSetSize(this->Impl->GetStepsGroup(group), "Values") <
      static_cast<hsize_t>(this->NumberOfTimeSteps))
  {
    if (!this->Impl->InitializeAppendOffsets(group, input) ||
      !this->AppendTimeValues(this->Impl->GetStepsGroup(group)))
    {
      return false;
    }
  }

  // Write "NumberOfParts" for datatypes that support it
  if (vtkUnstructuredGrid::SafeDownCast(input) || vtkPolyData::SafeDownCast(input) ||
    vtkHyperTreeGrid::SafeDownCast(input))
  {

    bool trim = false;
    if (!this->Impl->GetSubFilesReady())
    {
      // Override the previous NumParts value if it's not the first partition we're processing for
      // this time step
      trim = static_cast<int>(this->Impl->GetDataSetSize(
               this->Impl->GetStepsGroup(group), "NumberOfParts")) == this->CurrentTimeIndex + 1;
    }

    if (!this->Impl->AddOrCreateSingleRowDataset(this->Impl->GetStepsGroup(group), partId,
          "NumberOfParts", { static_cast<vtkIdType>(partId + 1) }, false, trim))
    {
      vtkErrorMacro(<< "Failed to write NumberOfParts in " << this->FileName);
      return false;
    }
  }

  return true;
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::UpdateStepsGroup(hid_t group, vtkRectilinearGrid* input)
{
  if (!this->IsTemporal)
  {
    return true;
  }

  hid_t stepsGroup = this->Impl->GetStepsGroup(group);
  bool result = true;

  // Don't write offsets for the last timestep
  if (this->CurrentTimeIndex >= this->NumberOfTimeSteps - 1)
  {
    return result;
  }

  result &= this->Impl->AddOrCreateSingleRowDataset(
    stepsGroup, 0, "XCoordinatesOffsets", { input->GetXCoordinates()->GetNumberOfTuples() }, true);
  result &= this->Impl->AddOrCreateSingleRowDataset(
    stepsGroup, 0, "YCoordinatesOffsets", { input->GetYCoordinates()->GetNumberOfTuples() }, true);
  result &= this->Impl->AddOrCreateSingleRowDataset(
    stepsGroup, 0, "ZCoordinatesOffsets", { input->GetZCoordinates()->GetNumberOfTuples() }, true);

  return result;
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::UpdateStepsGroup(hid_t group, vtkStructuredGrid* vtkNotUsed(input))
{
  if (!this->IsTemporal)
  {
    return true;
  }

  hid_t stepsGroup = this->Impl->GetStepsGroup(group);
  bool result = true;

  // Don't write offsets for the last timestep
  if (this->CurrentTimeIndex >= this->NumberOfTimeSteps - 1)
  {
    return result;
  }

  // No static points support yet
  this->Impl->AddOrCreateSingleRowDataset(
    stepsGroup, 0, "PointOffsets", { this->CurrentTimeIndex + 1 }, false);

  return result;
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::UpdateStepsGroup(hid_t group, vtkUnstructuredGrid* input, unsigned int partId)
{
  if (!this->IsTemporal)
  {
    return true;
  }

  hid_t stepsGroup = this->Impl->GetStepsGroup(group);
  bool result = true;

  if (this->CurrentTimeIndex > 0 && !this->HasGeometryChangedFromPreviousStep(input))
  {
    // Subtract current number of points, cells and connectivity ids from last value to nullify the
    // offset
    result &= this->Impl->AddOrCreateSingleRowDataset(
      stepsGroup, partId, "CellOffsets", { -input->GetNumberOfCells() }, true, true);
    result &= this->Impl->AddOrCreateSingleRowDataset(
      stepsGroup, partId, "PointOffsets", { -input->GetNumberOfPoints() }, true, true);
    result &= this->Impl->AddOrCreateSingleRowDataset(stepsGroup, partId, "ConnectivityIdOffsets",
      { -input->GetCells()->GetNumberOfConnectivityIds() }, true, true);
    result &= this->Impl->AddOrCreateSingleRowDataset(
      stepsGroup, partId, "PartOffsets", { -1 }, true, true);
    if (::HasPolyhedra(input))
    {
      result &=
        this->Impl->AddOrCreateSingleRowDataset(stepsGroup, partId, "FaceConnectivityOffsets",
          { -input->GetOrientedPolyhedronFaces()->GetNumberOfConnectivityIds() }, true, true);
      result &= this->Impl->AddOrCreateSingleRowDataset(stepsGroup, partId, "FaceOffsetsOffsets",
        { -input->GetOrientedPolyhedronFaces()->GetNumberOfCells() }, true, true);
      result &= this->Impl->AddOrCreateSingleRowDataset(stepsGroup, partId,
        "PolyhedronToFaceIdOffsets",
        { -input->GetOrientedPolyhedronFaceLocations()->GetNumberOfConnectivityIds() }, true, true);
    }
  }

  // Don't write offsets for the last timestep
  if (this->CurrentTimeIndex >= this->NumberOfTimeSteps - 1)
  {
    return result;
  }

  bool addToLastValue = partId > 0;
  result &= this->Impl->AddOrCreateSingleRowDataset(
    stepsGroup, partId, "CellOffsets", { input->GetNumberOfCells() }, true, addToLastValue);
  result &= this->Impl->AddOrCreateSingleRowDataset(
    stepsGroup, partId, "PointOffsets", { input->GetNumberOfPoints() }, true, addToLastValue);
  result &= this->Impl->AddOrCreateSingleRowDataset(stepsGroup, partId, "ConnectivityIdOffsets",
    { input->GetCells()->GetNumberOfConnectivityIds() }, true, addToLastValue);
  result &= this->Impl->AddOrCreateSingleRowDataset(
    stepsGroup, partId, "PartOffsets", { 1 }, true, addToLastValue);

  if (::HasPolyhedra(input))
  {
    result &= this->Impl->AddOrCreateSingleRowDataset(stepsGroup, partId, "FaceConnectivityOffsets",
      { input->GetOrientedPolyhedronFaces()->GetNumberOfConnectivityIds() }, true, addToLastValue);
    result &= this->Impl->AddOrCreateSingleRowDataset(stepsGroup, partId, "FaceOffsetsOffsets",
      { input->GetOrientedPolyhedronFaces()->GetNumberOfCells() }, true, addToLastValue);
    result &=
      this->Impl->AddOrCreateSingleRowDataset(stepsGroup, partId, "PolyhedronToFaceIdOffsets",
        { input->GetOrientedPolyhedronFaceLocations()->GetNumberOfConnectivityIds() }, true,
        addToLastValue);
  }

  return result;
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::UpdateStepsGroup(hid_t group, vtkPolyData* input, unsigned int partId)
{
  if (!this->IsTemporal)
  {
    return true;
  }

  hid_t stepsGroup = this->Impl->GetStepsGroup(group);
  bool result = true;

  // Retrieve current # of connectivity values and cells
  std::vector<vtkIdType> numConnectivityIdsByTopo(vtkHDFUtilities::NUM_POLY_DATA_TOPOS, 0);
  auto cellArrayTopos = ::GetCellArraysForTopos(input);
  for (std::size_t i = 0; i < vtkHDFUtilities::NUM_POLY_DATA_TOPOS; i++)
  {
    numConnectivityIdsByTopo[i] = cellArrayTopos[i].cellArray->GetNumberOfConnectivityIds();
  }

  const std::vector<vtkIdType> numCellsByTopo = { input->GetNumberOfVerts(),
    input->GetNumberOfLines(), input->GetNumberOfPolys(), input->GetNumberOfStrips() };

  bool staticMesh = this->CurrentTimeIndex > 0 && !this->HasGeometryChangedFromPreviousStep(input);
  vtkDebugMacro(<< "Using static mesh PD? " << (staticMesh ? "yes" : "no"));
  if (staticMesh)
  {
    // When dealing with a static mesh, points & cells from current step have not been written,
    // so we subtract current number of points/cells/etc. from last offset value to nullify the
    // offset difference compared to the previous step.
    result &= this->Impl->AddOrCreateSingleRowDataset(
      stepsGroup, partId, "PointOffsets", { -input->GetNumberOfPoints() }, true, true);
    result &= this->Impl->AddOrCreateSingleRowDataset(
      stepsGroup, partId, "PartOffsets", { -1 }, true, true);

    std::vector<vtkIdType> negateNumConn(vtkHDFUtilities::NUM_POLY_DATA_TOPOS);
    std::transform(numConnectivityIdsByTopo.begin(), numConnectivityIdsByTopo.end(),
      negateNumConn.begin(), std::negate<>());
    result &= this->Impl->AddOrCreateSingleRowDataset(
      stepsGroup, partId, "ConnectivityIdOffsets", negateNumConn, true, true);

    std::vector<vtkIdType> negateNumCells(vtkHDFUtilities::NUM_POLY_DATA_TOPOS);
    std::transform(
      numCellsByTopo.begin(), numCellsByTopo.end(), negateNumCells.begin(), std::negate<>());

    result &= this->Impl->AddOrCreateSingleRowDataset(
      stepsGroup, partId, "CellOffsets", negateNumCells, true, true);
  }

  // Don't write offsets for the last time step
  if (this->CurrentTimeIndex >= this->NumberOfTimeSteps - 1)
  {
    return result;
  }

  // When part is not 0, append values to the current offset instead of creating a new one
  bool addToLastValue = partId > 0;
  result &= this->Impl->AddOrCreateSingleRowDataset(
    stepsGroup, partId, "PointOffsets", { input->GetNumberOfPoints() }, true, addToLastValue);
  result &= this->Impl->AddOrCreateSingleRowDataset(
    stepsGroup, partId, "PartOffsets", { 1 }, true, addToLastValue);

  // Special code path when writing meta-file
  if (this->Impl->GetSubFilesReady() && this->NbPieces > 1 &&
    !this->Impl->GetSubfilesAreTimeSteps())
  {
    result &= this->Impl->WriteSumSteps(
      stepsGroup, "ConnectivityIdOffsets", vtkHDFUtilities::NUM_POLY_DATA_TOPOS);
    result &=
      this->Impl->WriteSumSteps(stepsGroup, "CellOffsets", vtkHDFUtilities::NUM_POLY_DATA_TOPOS);
  }
  else
  {
    result &= this->Impl->AddOrCreateSingleRowDataset(
      stepsGroup, partId, "CellOffsets", numCellsByTopo, true, addToLastValue);
    result &= this->Impl->AddOrCreateSingleRowDataset(
      stepsGroup, partId, "ConnectivityIdOffsets", numConnectivityIdsByTopo, true, addToLastValue);
  }

  return result;
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::UpdateStepsGroup(hid_t group, vtkHyperTreeGrid* input, unsigned int partId,
  vtkIdType numberOfCellsPerDepthSize, vtkIdType descriptorsSize, vtkIdType maskSize)
{
  if (!this->IsTemporal)
  {
    return true;
  }

  bool result = true;

  bool addToLastValue = partId > 0;
  hid_t stepsGroup = this->Impl->GetStepsGroup(group);

  // Don't write offsets for the last time step
  if (this->CurrentTimeIndex >= this->NumberOfTimeSteps - 1)
  {
    return result;
  }

  result &= this->Impl->AddOrCreateSingleRowDataset(
    stepsGroup, partId, "PartOffsets", { 1 }, true, addToLastValue);
  result &= this->Impl->AddOrCreateSingleRowDataset(stepsGroup, partId, "TreeIdsOffsets",
    { input->GetNumberOfNonEmptyTrees() }, true, addToLastValue);
  result &= this->Impl->AddOrCreateSingleRowDataset(stepsGroup, partId, "DepthPerTreeOffsets",
    { input->GetNumberOfNonEmptyTrees() }, true, addToLastValue);
  result &= this->Impl->AddOrCreateSingleRowDataset(stepsGroup, partId,
    "NumberOfCellsPerTreeDepthOffsets", { numberOfCellsPerDepthSize }, true, addToLastValue);
  result &= this->Impl->AddOrCreateSingleRowDataset(
    stepsGroup, partId, "DescriptorsOffsets", { descriptorsSize }, true, addToLastValue);
  if (input->HasMask())
  {
    result &= this->Impl->AddOrCreateSingleRowDataset(
      stepsGroup, partId, "MaskOffsets", { maskSize }, true, addToLastValue);
  }
  result &= this->Impl->AddOrCreateSingleRowDataset(stepsGroup, partId, "XCoordinatesOffsets",
    { input->GetXCoordinates()->GetNumberOfTuples() }, true, addToLastValue);
  result &= this->Impl->AddOrCreateSingleRowDataset(stepsGroup, partId, "YCoordinatesOffsets",
    { input->GetYCoordinates()->GetNumberOfTuples() }, true, addToLastValue);
  result &= this->Impl->AddOrCreateSingleRowDataset(stepsGroup, partId, "ZCoordinatesOffsets",
    { input->GetZCoordinates()->GetNumberOfTuples() }, true, addToLastValue);

  // Don't write offsets for the last timestep
  if (this->CurrentTimeIndex >= this->NumberOfTimeSteps - 1)
  {
    return result;
  }

  return result;
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::InitializeTemporalHTG(hid_t group)
{
  if (!this->IsTemporal)
  {
    return true;
  }

  hid_t stepsGroup = this->Impl->GetStepsGroup(group);

  bool initResult = true;

  // Add an initial 0 value in the offset arrays
  initResult &= this->Impl->AddOrCreateSingleRowDataset(stepsGroup, 0, "PartOffsets", { 0 });
  initResult &= this->Impl->AddOrCreateSingleRowDataset(stepsGroup, 0, "TreeIdsOffsets", { 0 });
  initResult &=
    this->Impl->AddOrCreateSingleRowDataset(stepsGroup, 0, "DepthPerTreeOffsets", { 0 });
  initResult &= this->Impl->AddOrCreateSingleRowDataset(
    stepsGroup, 0, "NumberOfCellsPerTreeDepthOffsets", { 0 });
  initResult &= this->Impl->AddOrCreateSingleRowDataset(stepsGroup, 0, "DescriptorsOffsets", { 0 });
  initResult &= this->Impl->AddOrCreateSingleRowDataset(stepsGroup, 0, "MaskOffsets", { 0 });
  initResult &=
    this->Impl->AddOrCreateSingleRowDataset(stepsGroup, 0, "XCoordinatesOffsets", { 0 });
  initResult &=
    this->Impl->AddOrCreateSingleRowDataset(stepsGroup, 0, "YCoordinatesOffsets", { 0 });
  initResult &=
    this->Impl->AddOrCreateSingleRowDataset(stepsGroup, 0, "ZCoordinatesOffsets", { 0 });

  if (!initResult)
  {
    vtkErrorMacro(<< "Could not initialize steps offset arrays when creating: " << this->FileName);
    return false;
  }

  return true;
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::InitializeTemporalRectilinearGrid(hid_t group)
{
  if (!this->IsTemporal)
  {
    return true;
  }

  hid_t stepsGroup = this->Impl->GetStepsGroup(group);

  // Add an initial 0 value in the offset arrays
  bool initResult = true;
  initResult &=
    this->Impl->AddOrCreateSingleRowDataset(stepsGroup, 0, "XCoordinatesOffsets", { 0 });
  initResult &=
    this->Impl->AddOrCreateSingleRowDataset(stepsGroup, 0, "YCoordinatesOffsets", { 0 });
  initResult &=
    this->Impl->AddOrCreateSingleRowDataset(stepsGroup, 0, "ZCoordinatesOffsets", { 0 });

  if (!initResult)
  {
    vtkErrorMacro(<< "Could not initialize steps offset arrays when creating: " << this->FileName);
    return false;
  }

  return true;
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::InitializeTemporalStructuredGrid(hid_t group)
{
  if (!this->IsTemporal)
  {
    return true;
  }

  hid_t stepsGroup = this->Impl->GetStepsGroup(group);

  bool initResult = true;
  initResult &= this->Impl->AddOrCreateSingleRowDataset(stepsGroup, 0, "PointOffsets", { 0 });
  if (!initResult)
  {
    vtkErrorMacro(<< "Could not initialize steps offset arrays when creating: " << this->FileName);
    return false;
  }

  return true;
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::InitializeTemporalUnstructuredGrid(hid_t group)
{
  if (!this->IsTemporal)
  {
    return true;
  }

  // Add an initial 0 value in the offset arrays
  bool initResult = true;
  hid_t stepsGroup = this->Impl->GetStepsGroup(group);
  initResult &= this->Impl->AddOrCreateSingleRowDataset(stepsGroup, 0, "PointOffsets", { 0 });
  initResult &= this->Impl->AddOrCreateSingleRowDataset(stepsGroup, 0, "CellOffsets", { 0 });
  initResult &=
    this->Impl->AddOrCreateSingleRowDataset(stepsGroup, 0, "ConnectivityIdOffsets", { 0 });
  initResult &= this->Impl->AddOrCreateSingleRowDataset(stepsGroup, 0, "PartOffsets", { 0 });

  if (!initResult)
  {
    vtkErrorMacro(<< "Could not initialize steps offset arrays when creating: " << this->FileName);
    return false;
  }

  return true;
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::InitializeTemporalPolyhedra(hid_t group)
{
  if (!this->IsTemporal || this->Impl->GetSubFilesReady())
  {
    return true;
  }

  hid_t stepsGroup = this->Impl->GetStepsGroup(group);
  bool initResult = true;
  initResult &=
    this->Impl->AddOrCreateSingleRowDataset(stepsGroup, 0, "FaceConnectivityOffsets", { 0 });
  initResult &= this->Impl->AddOrCreateSingleRowDataset(stepsGroup, 0, "FaceOffsetsOffsets", { 0 });
  initResult &=
    this->Impl->AddOrCreateSingleRowDataset(stepsGroup, 0, "PolyhedronToFaceIdOffsets", { 0 });

  if (!initResult)
  {
    vtkErrorMacro(<< "Could not initialize steps offset arrays for polyhedra when creating: "
                  << this->FileName);
    return false;
  }

  return true;
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::InitializeTemporalPolyData(hid_t group)
{
  if (!this->IsTemporal || this->Impl->GetSubFilesReady())
  {
    return true;
  }

  hid_t stepsGroup = this->Impl->GetStepsGroup(group);
  // Add an initial 0 value in the offset arrays
  std::vector<vtkIdType> emptyTopoArray(vtkHDFUtilities::NUM_POLY_DATA_TOPOS, 0);
  bool initResult = true;
  initResult &= this->Impl->AddOrCreateSingleRowDataset(stepsGroup, 0, "PointOffsets", { 0 });
  initResult &= this->Impl->AddOrCreateSingleRowDataset(stepsGroup, 0, "PartOffsets", { 0 });
  initResult &=
    this->Impl->AddOrCreateSingleRowDataset(stepsGroup, 0, "CellOffsets", emptyTopoArray);
  initResult &=
    this->Impl->AddOrCreateSingleRowDataset(stepsGroup, 0, "ConnectivityIdOffsets", emptyTopoArray);

  if (!initResult)
  {
    vtkErrorMacro(<< "Could not create temporal offset datasets when creating: " << this->FileName);
    return false;
  }

  return true;
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::CreatePrimitiveGroups(hid_t group, vtkPolyData* input)
{
  // For each primitive type, create a group and datasets/dataspaces
  auto cellArrayTopos = ::GetCellArraysForTopos(input);
  for (const auto& cellArrayTopo : cellArrayTopos)
  {
    const char* groupName = cellArrayTopo.hdfGroupName;
    vtkHDF::ScopedH5GHandle topoGroup = this->Impl->CreateHdfGroup(group, groupName);
    if (topoGroup == H5I_INVALID_HID)
    {
      vtkErrorMacro(<< "Can not create " << groupName
                    << " group during temporal initialization when creating: " << this->FileName);
      return false;
    }
  }

  return true;
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::AppendRectilinearCoordinates(
  hid_t group, unsigned int partId, vtkRectilinearGrid* input)
{
  auto appendCoordinates = [&](const std::string& name, vtkDataArray* array)
  {
    hid_t dataType = vtkHDFUtilities::getH5TypeFromVtkType(array->GetDataType());
    return this->Impl->AddOrCreateDataset(group, partId, name, dataType, array);
  };

  if (!appendCoordinates(std::string(PATH::XCOORDS), input->GetXCoordinates()) ||
    !appendCoordinates(std::string(PATH::YCOORDS), input->GetYCoordinates()) ||
    !appendCoordinates(std::string(PATH::ZCOORDS), input->GetZCoordinates()))
  {
    vtkErrorMacro(<< "Could not create rectilinear grid coordinate arrays for " << this->FileName);
    return false;
  }

  return true;
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::AppendNumberOfPoints(hid_t group, unsigned int partId, vtkPointSet* input)
{
  if (!this->Impl->AddOrCreateSingleRowDataset(
        group, partId, std::string(PATH::NUMBER_OF_POINTS), { input->GetNumberOfPoints() }))
  {
    vtkErrorMacro(<< "Cannot create NumberOfPoints dataset when creating: " << this->FileName);
    return false;
  }
  return true;
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::AppendNumberOfCells(hid_t group, unsigned int partId, vtkCellArray* input)
{
  vtkIdType nbCells = input ? input->GetNumberOfCells() : 0;
  if (!this->Impl->AddOrCreateSingleRowDataset(
        group, partId, std::string(PATH::NUMBER_OF_CELLS), { nbCells }))
  {
    vtkErrorMacro(<< "Cannot create NumberOfCells dataset when creating: " << this->FileName);
    return false;
  }
  return true;
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::AppendNumberOfConnectivityIds(
  hid_t group, unsigned int partId, vtkCellArray* input)
{
  vtkIdType nbConn = input ? input->GetNumberOfConnectivityIds() : 0;
  if (!this->Impl->AddOrCreateSingleRowDataset(
        group, partId, std::string(PATH::NUMBER_OF_CONNECTIVITY_IDS), { nbConn }))
  {
    vtkErrorMacro(<< "Cannot create NumberOfConnectivityIds dataset when creating: "
                  << this->FileName);
    return false;
  }
  return true;
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::AppendCellTypes(hid_t group, unsigned int partId, vtkUnstructuredGrid* input)
{
  if (!this->Impl->AddOrCreateDataset(
        group, partId, std::string(PATH::TYPES), H5T_STD_U8LE, input->GetCellTypes()))
  {
    vtkErrorMacro(<< "Can not create Types dataset when creating: " << this->FileName);
    return false;
  }
  return true;
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::AppendNumberOfFaceConnectivityIds(
  hid_t group, unsigned int partId, vtkCellArray* faces)
{
  vtkIdType nbFaceConn = faces ? faces->GetNumberOfConnectivityIds() : 0;
  if (!this->Impl->AddOrCreateSingleRowDataset(
        group, partId, std::string(PATH::NUMBER_OF_FACE_CONNECTIVITY_IDS), { nbFaceConn }))
  {
    vtkErrorMacro(<< "Cannot create NumberOfFaceConnectivityIds dataset when creating: "
                  << this->FileName);
    return false;
  }
  return true;
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::AppendNumberOfFaces(hid_t group, unsigned int partId, vtkCellArray* faces)
{
#if 1
  vtkIdType nbFaces = faces ? faces->GetNumberOfCells() : 0;
  if (!this->Impl->AddOrCreateSingleRowDataset(
        group, partId, std::string(PATH::NUMBER_OF_FACES), { nbFaces }))
  {
    vtkErrorMacro(<< "Cannot create NumberOfFaces dataset when creating: " << this->FileName);
    return false;
  }
#endif
  return true;
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::AppendOffsets(hid_t group, unsigned int partId, vtkCellArray* input)
{
  vtkSmartPointer<vtkDataArray> offsetsArray = nullptr;
  if (input && input->GetOffsetsArray())
  {
    offsetsArray = input->GetOffsetsArray();
  }
  else
  {
    offsetsArray = vtkSmartPointer<vtkIntArray>::New();
  }
  if (!this->Impl->AddOrCreateDataset(
        group, partId, std::string(PATH::OFFSETS), H5T_STD_I64LE, offsetsArray))
  {
    vtkErrorMacro(<< "Can not create Offsets dataset when creating: " << this->FileName);
    return false;
  }
  return true;
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::AppendConnectivity(hid_t group, unsigned int partId, vtkCellArray* input)
{
  vtkSmartPointer<vtkDataArray> connArray = nullptr;
  if (input && input->GetConnectivityArray())
  {
    connArray = input->GetConnectivityArray();
  }
  else
  {
    connArray = vtkSmartPointer<vtkIntArray>::New();
  }
  if (!this->Impl->AddOrCreateDataset(
        group, partId, std::string(PATH::CONNECTIVITY), H5T_STD_I64LE, connArray))
  {
    vtkErrorMacro(<< "Can not create Connectivity dataset when creating: " << this->FileName);
    return false;
  }
  return true;
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::AppendFaceConnectivity(hid_t group, unsigned int partId, vtkCellArray* faces)
{
  vtkSmartPointer<vtkDataArray> connArray = nullptr;
  if (faces && faces->GetConnectivityArray())
  {
    connArray = faces->GetConnectivityArray();
  }
  else
  {
    connArray = vtkSmartPointer<vtkIntArray>::New();
  }
  if (!this->Impl->AddOrCreateDataset(
        group, partId, std::string(PATH::FACE_CONNECTIVITY), H5T_STD_I64LE, connArray))
  {
    vtkErrorMacro(<< "Can not create FaceConnectivity dataset when creating: " << this->FileName);
    return false;
  }
  return true;
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::AppendFaceOffsets(hid_t group, unsigned int partId, vtkCellArray* faces)
{
  vtkSmartPointer<vtkDataArray> offsetsArray = nullptr;
  if (faces && faces->GetOffsetsArray())
  {
    offsetsArray = faces->GetOffsetsArray();
  }
  else
  {
    offsetsArray = vtkSmartPointer<vtkIntArray>::New();
  }
  if (!this->Impl->AddOrCreateDataset(
        group, partId, std::string(PATH::FACE_OFFSETS), H5T_STD_I64LE, offsetsArray))
  {
    vtkErrorMacro(<< "Can not create FaceOffsets dataset when creating: " << this->FileName);
    return false;
  }
  return true;
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::AppendPolyhedronToFaces(
  hid_t group, unsigned int partId, vtkCellArray* polyhedrons)
{
  vtkSmartPointer<vtkDataArray> connArray = nullptr;
  if (polyhedrons && polyhedrons->GetConnectivityArray())
  {
    connArray = polyhedrons->GetConnectivityArray();
  }
  else
  {
    connArray = vtkSmartPointer<vtkIntArray>::New();
  }
  if (!this->Impl->AddOrCreateDataset(
        group, partId, std::string(PATH::POLYHEDRON_TO_FACES), H5T_STD_I64LE, connArray))
  {
    vtkErrorMacro(<< "Can not create PolyhedronToFaces dataset when creating: " << this->FileName);
    return false;
  }
  return true;
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::AppendPolyhedronOffsets(
  hid_t group, unsigned int partId, vtkCellArray* polyhedrons)
{
  vtkSmartPointer<vtkDataArray> offsetsArray = nullptr;
  if (polyhedrons && polyhedrons->GetOffsetsArray())
  {
    offsetsArray = polyhedrons->GetOffsetsArray();
  }
  else
  {
    offsetsArray = vtkSmartPointer<vtkIntArray>::New();
  }
  if (!this->Impl->AddOrCreateDataset(
        group, partId, std::string(PATH::POLYHEDRON_OFFSETS), H5T_STD_I64LE, offsetsArray))
  {
    vtkErrorMacro(<< "Can not create PolyhedronOffsets dataset when creating: " << this->FileName);
    return false;
  }
  return true;
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::AppendNumberOfPolyhedronToFaceIds(
  hid_t group, unsigned int partId, vtkCellArray* polyhedrons)
{
  vtkIdType nbPolyToFaceIds = polyhedrons ? polyhedrons->GetNumberOfConnectivityIds() : 0;
  if (!this->Impl->AddOrCreateSingleRowDataset(
        group, partId, std::string(PATH::NUMBER_OF_POLYHEDRON_TO_FACE_IDS), { nbPolyToFaceIds }))
  {
    vtkErrorMacro(<< "Cannot create NumberOfPolyhedronToFaceIds dataset when creating: "
                  << this->FileName);
    return false;
  }
  return true;
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::AppendPoints(
  hid_t group, unsigned int partId, vtkPointSet* input, const int* dims)
{
  vtkSmartPointer<vtkPoints> points = nullptr;
  if (input && input->GetPoints())
  {
    points = input->GetPoints();
  }
  else
  {
    points = vtkSmartPointer<vtkPoints>::New();
  }

  std::vector<hsize_t> dsetDims;
  if (dims != nullptr)
  {
    dsetDims = { static_cast<hsize_t>(dims[2]), static_cast<hsize_t>(dims[1]),
      static_cast<hsize_t>(dims[0]) };
  }

  if (!this->Impl->AddOrCreateDataset(group, partId, std::string(PATH::POINTS),
        vtkHDFUtilities::getH5TypeFromVtkType(points->GetDataType()), points->GetData(), dsetDims))
  {
    vtkErrorMacro(<< "Can not create points dataset when creating: " << this->FileName);
    return false;
  }
  return true;
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::AppendPrimitiveCells(hid_t baseGroup, unsigned int partId, vtkPolyData* input)
{
  // On group per primitive: Polygons, Strips, Vertices, Lines
  auto cellArrayTopos = ::GetCellArraysForTopos(input);
  for (const auto& cellArrayTopo : cellArrayTopos)
  {
    vtkDebugMacro(<< "Adding primitive cells for type " << cellArrayTopo.hdfGroupName);
    const char* groupName = cellArrayTopo.hdfGroupName;

    vtkHDF::ScopedH5GHandle topoGroup = this->Impl->CreateHdfGroup(baseGroup, groupName);
    if (topoGroup == H5I_INVALID_HID)
    {
      vtkErrorMacro(<< "Can not create " << groupName
                    << " group during temporal initialization when creating: " << this->FileName);
      return false;
    }

    vtkCellArray* cells = cellArrayTopo.cellArray;

    vtkHDF::ScopedH5GHandle group = this->Impl->OpenExistingGroup(baseGroup, groupName);
    if (group == H5I_INVALID_HID)
    {
      vtkErrorMacro(<< "Could not find or create " << groupName
                    << " group when creating: " << this->FileName);
      return false;
    }

    if (!this->AppendNumberOfCells(group, partId, cells))
    {
      vtkErrorMacro(<< "Could not create NumberOfCells dataset in group " << groupName
                    << " when creating: " << this->FileName);
      return false;
    }

    if (!this->AppendNumberOfConnectivityIds(group, partId, cells))
    {
      vtkErrorMacro(<< "Could not create NumberOfConnectivityIds dataset in group " << groupName
                    << " when creating: " << this->FileName);
      return false;
    }

    if (this->HasGeometryChangedFromPreviousStep(input) || this->CurrentTimeIndex == 0)
    {
      if (!this->AppendOffsets(group, partId, cells))
      {
        vtkErrorMacro(<< "Could not create Offsets dataset in group " << groupName
                      << " when creating: " << this->FileName);
        return false;
      }
      if (!this->AppendConnectivity(group, partId, cells))
      {
        vtkErrorMacro(<< "Could not create Connectivity dataset in group " << groupName
                      << " when creating: " << this->FileName);
        return false;
      }
    }
  }
  return true;
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::AppendDataArrays(hid_t baseGroup, vtkDataObject* input, unsigned int partId)
{
  if (!this->AppendDataSetAttributes(baseGroup, input, partId))
  {
    vtkErrorMacro("Could not append dataset attributes to file");
    return false;
  }
  if (!this->AppendFieldDataArrays(baseGroup, input, partId))
  {
    vtkErrorMacro("Could not append field arrays to file");
    return false;
  }
  return true;
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::AppendDataSetAttributes(hid_t baseGroup, vtkDataObject* input,
  unsigned int partId, vtkIdList* cellIdMap, const std::vector<int>& dims)
{
  // Make sure that all ranks/subfiles have the same arrays to avoid possible desync
  vtkSmartPointer<vtkDataObject> synchronizedInput;
  bool isUnstructured =
    vtkUnstructuredGrid::SafeDownCast(input) || vtkPolyData::SafeDownCast(input);
  if (this->Impl->GetSubFilesReady() && isUnstructured)
  {
    synchronizedInput.TakeReference(input->NewInstance());
    synchronizedInput->ShallowCopy(input);
    if (!this->Impl->CollectSubfileAttributes(baseGroup, synchronizedInput))
    {
      return false;
    }
    input = synchronizedInput;
  }
  else if (this->Impl->GetUseDistributedWriting() && isUnstructured)
  {
    synchronizedInput = this->Impl->CreateEmptyPartition(input);
    if (!synchronizedInput)
    {
      return false;
    }
    input = synchronizedInput;
  }

  constexpr std::array<int, 3> attributeTypes = { vtkDataObject::AttributeTypes::POINT,
    vtkDataObject::AttributeTypes::CELL, vtkDataObject::AttributeTypes::ROW };
  const std::array<std::string, 3> groupNames = { std::string(PATH::POINT_DATA),
    std::string(PATH::CELL_DATA), std::string(PATH::ROW_DATA) };

  for (size_t iAttribute = 0; iAttribute < attributeTypes.size(); ++iAttribute)
  {
    vtkDataSetAttributes* attributes = input->GetAttributes(attributeTypes[iAttribute]);
    if (!attributes)
    {
      continue;
    }

    // Create the group corresponding to point, cell or field data
    const std::string& groupName = groupNames[iAttribute];
    const std::string offsetsGroupNameStr = groupName + "Offsets";
    const char* offsetsGroupName = offsetsGroupNameStr.c_str();

    if (this->Impl->CreateHdfGroup(baseGroup, groupName.c_str()) == H5I_INVALID_HID)
    {
      vtkErrorMacro(<< "Could not create " << groupName
                    << " group when creating: " << this->FileName);
      return false;
    }

    // Create the offsets group in the steps group for temporal data
    if (this->IsTemporal)
    {
      if (this->Impl->CreateHdfGroup(this->Impl->GetStepsGroup(baseGroup), offsetsGroupName) ==
        H5I_INVALID_HID)
      {
        vtkErrorMacro(<< "Could not create " << offsetsGroupName
                      << " group when creating: " << this->FileName);
        return false;
      }
    }

    int nArrays = attributes->GetNumberOfArrays();
    vtkHDF::ScopedH5GHandle attributeGroup =
      this->Impl->OpenExistingGroup(baseGroup, groupName.c_str());

    // Add the arrays data in the group
    for (int iArray = 0; iArray < nArrays; ++iArray)
    {
      vtkSmartPointer<vtkAbstractArray> array = attributes->GetAbstractArray(iArray);
      if (!array->GetName())
      {
        vtkWarningMacro("Field data contains an unnamed array, skipped");
        continue;
      }

      std::string arrayName{ array->GetName() };
      if (vtkHyperTreeGrid::SafeDownCast(input))
      {
        assert(cellIdMap && "cell id map defined for HTG");
        // Use collected cell ids to write the right cell data values given the set depth limit
        auto breadthFirstReorderedArray =
          vtkSmartPointer<vtkAbstractArray>::Take(array->NewInstance());
        breadthFirstReorderedArray->SetNumberOfComponents(array->GetNumberOfComponents());
        breadthFirstReorderedArray->SetNumberOfTuples(cellIdMap->GetNumberOfIds());
        array->GetTuples(cellIdMap, breadthFirstReorderedArray);

        // Replace original array
        array = breadthFirstReorderedArray;
      }

      vtkHDFUtilities::MakeObjectNameValid(arrayName);

      hid_t dataType = vtkHDFUtilities::getH5TypeFromVtkType(array->GetDataType());
      if (dataType == H5I_INVALID_HID)
      {
        vtkWarningMacro(<< "Could not find HDF type for VTK type: " << array->GetDataType()
                        << " when creating: " << this->FileName);
        continue;
      }

      // For temporal data, also add the offset in the steps group
      if (this->IsTemporal &&
        !this->AppendDataArrayOffset(
          baseGroup, array, arrayName, offsetsGroupName, partId, !dims.empty()))
      {
        return false;
      }

      bool writeSuccess = false;
      if (!dims.empty())
      {
        // Compute dataset dimensions from point or cell data.
        std::vector<hsize_t> fileDims;
        hsize_t cellModifier =
          iAttribute == vtkDataObject::CELL ? -1 : 0; // Cell arrays have N-1 elements for N points
        for (size_t i = 0; i < dims.size(); i++)
        {
          // More than 1 point: dimension is non-null
          if (dims[dims.size() - i - 1] > 1)
          {
            fileDims.push_back(std::max<hsize_t>(dims[dims.size() - i - 1] + cellModifier, 0));
          }
        }

        if (this->IsTemporal)
        {
          // For structured temporal data, initialize as a dynamic dataset with
          // unlimited timestep dimension before appending the current slice.
          std::vector<hsize_t> initDims = { 0 };
          initDims.insert(initDims.end(), fileDims.begin(), fileDims.end());
          if (array->GetNumberOfComponents() > 1)
          {
            initDims.push_back(static_cast<hsize_t>(array->GetNumberOfComponents()));
          }
          std::vector<hsize_t> chunkDims(initDims.size());
          chunkDims[0] = 1;
          for (hsize_t i = 1; i < chunkDims.size(); i++)
          {
            chunkDims[i] = std::min<hsize_t>(initDims[i], this->ChunkSize);
          }
          if (!this->Impl->InitDynamicDataset(
                attributeGroup, arrayName, dataType, initDims, chunkDims))
          {
            vtkErrorMacro(<< "Could not initialize temporal structured dataset for: " << arrayName
                          << " when creating: " << this->FileName);
            return false;
          }
        }

        writeSuccess = this->Impl->AddOrCreateDataset(
          attributeGroup, partId, arrayName, dataType, array, fileDims);
      }
      else
      {
        // Add actual array in the dataset
        writeSuccess =
          this->Impl->AddOrCreateDataset(attributeGroup, partId, arrayName, dataType, array);
      }

      if (!writeSuccess)
      {
        vtkErrorMacro(<< "Can not create array " << arrayName << " of attribute " << groupName
                      << " when creating: " << this->FileName);
        return false;
      }

      // Write attribute if the array is a special one
      int attrId = attributes->IsArrayAnAttribute(iArray);
      if (attrId >= 0)
      {
        if (!vtkHDFUtilities::PathExists(attributeGroup, arrayName))
        {
          continue;
        }

        const char* attrName = attributes->GetAttributeTypeAsString(attrId);
        vtkHDF::ScopedH5DHandle dataset =
          this->Impl->OpenDataset(attributeGroup, arrayName.c_str());
        if (dataset == H5I_INVALID_HID ||
          this->Impl->CreateStringAttribute(dataset, "Attribute", attrName) == H5I_INVALID_HID)
        {
          vtkErrorMacro(<< "Could not write attribute marker for " << arrayName);
          return false;
        }
      }
    }
  }
  return true;
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::AppendFieldDataArrays(hid_t baseGroup, vtkDataObject* input, unsigned int partId)
{
  // Field data is shared by all non-null partitions, so only use the first one.
  if (partId > 0 && !this->Impl->GetSubFilesReady())
  {
    return true;
  }
  // Create the group corresponding to field data
  std::string groupName{ PATH::FIELD_DATA };
  const std::string offsetsGroupName = groupName + "Offsets";
  const std::string fieldDataSizeName = std::string(PATH::FIELD_DATA_SIZES);

  vtkDebugMacro("Create fields group");
  vtkHDFUtilities::MakeObjectNameValid(groupName);
  if (this->Impl->CreateHdfGroup(baseGroup, groupName.c_str()) == H5I_INVALID_HID)
  {
    vtkErrorMacro(<< "Could not create " << groupName
                  << " group when creating: " << this->FileName);
    return false;
  }

  // Create the offsets and the sizes group in the steps group for temporal data
  if (this->IsTemporal)
  {
    if (this->Impl->CreateHdfGroup(
          this->Impl->GetStepsGroup(baseGroup), offsetsGroupName.c_str()) == H5I_INVALID_HID)
    {
      vtkErrorMacro(<< "Could not create " << offsetsGroupName
                    << " group when creating: " << this->FileName);
      return false;
    }

    if (this->Impl->CreateHdfGroup(
          this->Impl->GetStepsGroup(baseGroup), fieldDataSizeName.c_str()) == H5I_INVALID_HID)
    {
      vtkErrorMacro(<< "Could not create " << fieldDataSizeName
                    << " group when creating: " << this->FileName);
      return false;
    }
  }

  vtkHDF::ScopedH5GHandle fieldDataGroup =
    this->Impl->OpenExistingGroup(baseGroup, groupName.c_str());

  vtkFieldData* attributes = input->GetFieldData();
  int nArrays = attributes ? attributes->GetNumberOfArrays() : 0;
  for (int iArray = 0; iArray < nArrays; ++iArray)
  {
    vtkAbstractArray* array = attributes->GetAbstractArray(iArray);
    if (!array->GetName())
    {
      vtkWarningMacro("Field data contains an unnamed array, skipped");
      continue;
    }
    std::string arrayName = array->GetName();

    hid_t dataType = vtkHDFUtilities::getH5TypeFromVtkType(array->GetDataType());
    if (dataType == H5I_INVALID_HID)
    {
      vtkWarningMacro(<< "Could not find HDF type for VTK type: " << array->GetDataType()
                      << " when creating: " << this->FileName);
      return true;
    }

    vtkSmartPointer<vtkAbstractArray> selectedArray;
    if (!this->Impl->GetSubFilesReady())
    {
      selectedArray = this->Impl->SelectFieldArray(array);
      array = selectedArray;
    }

    // For temporal data, also add the offset in the steps group
    if (this->IsTemporal &&
      !this->AppendDataArrayOffset(baseGroup, array, arrayName, offsetsGroupName, 0))
    {
      vtkErrorMacro(<< "Could not append data array offset for : " << arrayName
                    << " when creating: " << this->FileName);
      return false;
    }
    if (this->IsTemporal &&
      !this->AppendDataArraySizeOffset(baseGroup, array, arrayName, fieldDataSizeName))
    {
      vtkErrorMacro(<< "Could not append data array size offset for : " << arrayName
                    << " when creating: " << this->FileName);
      return false;
    }

    vtkHDF::ScopedH5THandle stringType;
    if (dataType == H5T_C_S1)
    {
      stringType = vtkHDFUtilities::CreateVariableLengthStringType();
      dataType = stringType;
    }

    // Add actual array in the dataset
    if (!this->Impl->AddOrCreateDataset(fieldDataGroup, partId, arrayName, dataType, array))
    {
      vtkErrorMacro(<< "Can not create array " << arrayName << " of attribute " << groupName
                    << " when creating: " << this->FileName);
      return false;
    }
  }
  return true;
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::AppendBlocks(hid_t group, vtkPartitionedDataSetCollection* pdc)
{
  bool ret = true;
  for (unsigned int datasetId = 0; datasetId < pdc->GetNumberOfPartitionedDataSets(); datasetId++)
  {
    vtkHDF::ScopedH5GHandle datasetGroup;
    vtkPartitionedDataSet* currentBlock = pdc->GetPartitionedDataSet(datasetId);
    // Dataset names are not necessarily unique in the hierarchy, only the index is.
    const std::string currentName = "Block_" + vtk::to_string(datasetId);

    if ((this->ExternalFlags & ExternalComposite) && !this->Impl->GetSubfilesAreTimeSteps() &&
      !this->Impl->GetSubFilesReady())
    {
      if (!this->AppendExternalBlock(currentBlock, currentName))
      {
        return false;
      }
      datasetGroup = this->Impl->OpenExistingGroup(group, currentName.c_str());
    }
    else
    {
      datasetGroup = this->Impl->CreateHdfGroup(group, currentName.c_str());
      if (!(this->ExternalFlags & ExternalDistributed) && !this->Impl->GetSubFilesReady())
      {
        this->Impl->InitializeFieldData(currentBlock);
        if (!this->Impl->CollectOffsets(datasetGroup, currentBlock))
        {
          return false;
        }
      }

      this->PreviousStepMeshMTime = this->CompositeMeshMTime[datasetId];
      ret &= this->DispatchDataObject(datasetGroup, currentBlock);
      if (auto ds = vtkDataSet::SafeDownCast(currentBlock->GetPartition(0)))
      {
        this->CompositeMeshMTime[datasetId] = ds->GetMeshMTime();
      }
      else
      {
        this->CompositeMeshMTime[datasetId] = this->CurrentTimeIndex + 1;
      }
    }

    this->Impl->CreateScalarAttribute(datasetGroup, "Index", datasetId);
    this->Impl->CreateStringAttribute(datasetGroup, "Name", ::getBlockName(pdc, datasetId));
  }

  return ret;
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::AppendExternalBlock(vtkDataObject* block, const std::string& blockName)
{
  // Write the block data in an external file. Append data if it already exists
  const std::string container = this->NbPieces > 1 && !this->Impl->GetUseDistributedWriting()
    ? ::GetExternalBlockFileName(this->FileName, "part" + vtk::to_string(this->CurrentPiece))
    : std::string(this->FileName);
  const std::string subfileName = ::GetExternalBlockFileName(container, blockName);
  vtkNew<vtkHDFWriter> writer;
  vtkNew<vtkDummyController> controller;
  writer->SetController(controller);
  writer->SetInputData(block);
  writer->SetFileName(subfileName.c_str());
  writer->SetCompressionLevel(this->CompressionLevel);
  writer->SetChunkSize(this->ChunkSize);
  writer->SetUseExternalComposite(this->ExternalFlags & ExternalComposite);
  writer->SetUseExternalPartitions(this->ExternalFlags & ExternalPartitions);
  if (block ? !writer->Write() : !writer->Impl->CreateFile(true, subfileName))
  {
    vtkErrorMacro(<< "Could not write block file " << subfileName);
    return false;
  }

  // Create external link, only done once
  if (!this->Impl->CreateExternalLink(
        this->Impl->GetRoot(), subfileName.c_str(), "VTKHDF", blockName.c_str()))
  {
    vtkErrorMacro(<< "Could not create external link to file " << subfileName);
    return false;
  }

  return true;
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::AppendAssembly(hid_t assemblyGroup, vtkPartitionedDataSetCollection* pdc)
{
  vtkDataAssembly* assembly = pdc->GetDataAssembly();

  std::vector<int> assemblyIndices = assembly->GetChildNodes(
    assembly->GetRootNode(), true, vtkDataAssembly::TraversalOrder::DepthFirst);
  assemblyIndices.insert(assemblyIndices.begin(), assembly->GetRootNode());
  std::map<int, std::string> nodePaths;
  nodePaths[assembly->GetRootNode()] = ".";

  for (auto& nodeIndex : assemblyIndices)
  {
    // Give nodes unique names based on their id,
    // and add the 'Name' attribute for actual naming to avoid duplicates
    if (nodeIndex != assembly->GetRootNode())
    {
      nodePaths[nodeIndex] =
        nodePaths.at(assembly->GetParent(nodeIndex)) + "/Node_" + vtk::to_string(nodeIndex);
    }
    const std::string& nodePath = nodePaths.at(nodeIndex);

    // Keep track of link creation order because children order matters
    vtkHDF::ScopedH5GHandle nodeGroup = nodeIndex == assembly->GetRootNode()
      ? this->Impl->OpenExistingGroup(assemblyGroup, ".")
      : this->Impl->CreateHdfGroupWithLinkOrder(assemblyGroup, nodePath.c_str());
    if (nodeGroup < 0 ||
      this->Impl->CreateStringAttribute(nodeGroup, "Name", assembly->GetNodeName(nodeIndex)) < 0)
    {
      return false;
    }
    // Softlink all datasets associated with this node.
    for (auto& datasetId : assembly->GetDataSetIndices(nodeIndex, false))
    {
      const std::string datasetName = "Block_" + vtk::to_string(datasetId);
      const std::string linkTarget = vtkHDFUtilities::VTKHDF_ROOT_PATH + "/" + datasetName;
      if (!this->Impl->CreateSoftLink(nodeGroup, datasetName.c_str(), linkTarget.c_str()))
      {
        return false;
      }
    }
  }

  return true;
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::AppendMultiblock(hid_t assemblyGroup, vtkMultiBlockDataSet* mb, int& leafIndex)
{
  // Iterate over the children of the multiblock, recurse if needed.
  vtkSmartPointer<vtkDataObjectTreeIterator> treeIter;
  treeIter.TakeReference(mb->NewTreeIterator());
  treeIter->TraverseSubTreeOff(); // We use recursion on subtrees instead
  treeIter->SkipEmptyNodesOff();
  treeIter->VisitOnlyLeavesOff();

  for (treeIter->InitTraversal(); !treeIter->IsDoneWithTraversal(); treeIter->GoToNextItem())
  {
    leafIndex++;

    // Retrieve name from metadata or create one
    std::string uniqueSubTreeName = "Block_" + vtk::to_string(leafIndex);
    std::string originalSubTreeName;
    if (mb->HasMetaData(treeIter) && mb->GetMetaData(treeIter)->Has(vtkCompositeDataSet::NAME()))
    {
      originalSubTreeName =
        std::string(mb->GetMetaData(treeIter)->Get(vtkCompositeDataSet::NAME()));
    }
    else
    {
      originalSubTreeName = uniqueSubTreeName;
    }

    if (treeIter->GetCurrentDataObject() &&
      treeIter->GetCurrentDataObject()->GetDataObjectType() == VTK_MULTIBLOCK_DATA_SET)
    {
      // Create a subgroup and recurse
      auto subTree = vtkMultiBlockDataSet::SafeDownCast(treeIter->GetCurrentDataObject());
      vtkHDF::ScopedH5GHandle subTreeGroup =
        this->Impl->CreateHdfGroupWithLinkOrder(assemblyGroup, uniqueSubTreeName.c_str());
      if (subTreeGroup < 0 ||
        this->Impl->CreateStringAttribute(subTreeGroup, "Name", originalSubTreeName) < 0 ||
        !this->AppendMultiblock(subTreeGroup, subTree, leafIndex))
      {
        return false;
      }
    }
    else
    {
      if ((this->ExternalFlags & ExternalComposite) && !this->Impl->GetSubfilesAreTimeSteps() &&
        !this->Impl->GetSubFilesReady())
      {
        // Create the block in a separate file and link it externally
        if (!this->AppendExternalBlock(treeIter->GetCurrentDataObject(), uniqueSubTreeName))
        {
          return false;
        }
      }
      else
      {
        // Create a subgroup in root, write the data into it and softlink it to the assembly
        this->Impl->CreateHdfGroupWithLinkOrder(this->Impl->GetRoot(), uniqueSubTreeName.c_str());
        if (this->Impl->GetSubFilesReady())
        {
          if (!this->AppendCompositeSubfilesDataObject(uniqueSubTreeName))
          {
            return false;
          }
        }
        else if (treeIter->GetCurrentDataObject() || this->Impl->GetUseDistributedWriting())
        {
          if (!this->AppendIterDataObject(treeIter, leafIndex, uniqueSubTreeName))
          {
            return false;
          }
        }
      }

      auto datasetGroup =
        this->Impl->OpenExistingGroup(this->Impl->GetRoot(), uniqueSubTreeName.c_str());
      if (datasetGroup < 0 ||
        this->Impl->CreateStringAttribute(datasetGroup, "Name", originalSubTreeName) < 0)
      {
        return false;
      }

      const std::string linkTarget = vtkHDFUtilities::VTKHDF_ROOT_PATH + "/" + uniqueSubTreeName;
      const std::string linkSource =
        this->Impl->GetGroupName(assemblyGroup) + "/" + uniqueSubTreeName;

      if (!this->Impl->CreateSoftLink(
            this->Impl->GetRoot(), linkSource.c_str(), linkTarget.c_str()))
      {
        return false;
      }
    }
  }

  return true;
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::AppendIterDataObject(
  vtkDataObjectTreeIterator* treeIter, const int& leafIndex, const std::string& uniqueSubTreeName)
{
  this->PreviousStepMeshMTime = this->CompositeMeshMTime[leafIndex];
  auto group = this->Impl->OpenExistingGroup(this->Impl->GetRoot(), uniqueSubTreeName.c_str());
  vtkSmartPointer<vtkDataObject> input = treeIter->GetCurrentDataObject();
  this->Impl->InitializeFieldData(input);
  if (this->Impl->GetUseDistributedWriting() && (!input || vtkPointSet::SafeDownCast(input)))
  {
    // Null leaves must participate in the same collective operations as populated leaves.
    input = this->Impl->CreateEmptyPartition(input);
    if (!input)
    {
      // The leaf is null on every rank.
      return true;
    }
  }
  if (!(this->ExternalFlags & ExternalDistributed) && !this->Impl->GetSubFilesReady())
  {
    if (!this->Impl->CollectOffsets(group, input))
    {
      return false;
    }
  }
  if (!this->DispatchDataObject(group, input))
  {
    return false;
  }

  auto ds = vtkDataSet::SafeDownCast(input);
  auto pds = vtkPartitionedDataSet::SafeDownCast(input);
  if (ds)
  {
    this->CompositeMeshMTime[leafIndex] = ds->GetMeshMTime();
  }
  else if (pds && pds->GetNumberOfPartitions() > 0)
  {
    unsigned int part = 0;
    while (
      !vtkDataSet::SafeDownCast(pds->GetPartition(part)) && part < pds->GetNumberOfPartitions())
    {
      part++;
    }
    if (part == pds->GetNumberOfPartitions())
    {
      // No vtkDataSet found in the PDS, can't set MeshMTime
      return true;
    }
    this->CompositeMeshMTime[leafIndex] =
      vtkDataSet::SafeDownCast(pds->GetPartition(part))->GetMeshMTime();
  }
  else
  {
    this->CompositeMeshMTime[leafIndex] = this->CurrentTimeIndex + 1;
  }
  return true;
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::AppendCompositeSubfilesDataObject(const std::string& uniqueSubTreeName)
{
  // In multi-piece/distributed, it is possible that one piece is null for the rank 0
  // writing the virtual structure. We try to infer the actual type of the current
  // non-composite dataset, create array structures, and write all non-null pieces to the
  // main file.

  const std::string blockPath = vtkHDFUtilities::VTKHDF_ROOT_PATH + "/" +
    uniqueSubTreeName; // All blocks are located on root group and have the same name
                       // for all subfiles
  vtkSmartPointer<vtkDataObject> representative;
  if (!this->Impl->CreateRepresentativeFromSubfile(blockPath, representative))
  {
    return false;
  }
  return !representative ||
    this->DispatchDataObject(
      this->Impl->OpenExistingGroup(this->Impl->GetRoot(), uniqueSubTreeName.c_str()),
      representative);
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::AppendTimeValues(hid_t group)
{
  auto numberOfSteps = this->Impl->CreateScalarAttribute(group, "NSteps", this->NumberOfTimeSteps);
  if (numberOfSteps == H5I_INVALID_HID)
  {
    vtkErrorMacro(<< "Could not create steps group when creating: " << this->FileName);
    return false;
  }

  if (this->AppendTimeStep)
  {
    return this->Impl->AppendTimeValue(
      group, numberOfSteps, this->NumberOfTimeSteps, this->AppendTimeValue);
  }

  return this->Impl->WriteTimeValues(group, this->timeSteps);
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::AppendDataArrayOffset(hid_t baseGroup, vtkAbstractArray* array,
  const std::string& arrayName, const std::string& offsetsGroupName, unsigned int partId,
  bool isStructured)
{
  std::string datasetName{ offsetsGroupName + "/" + arrayName };

  if (this->CurrentTimeIndex == 0 && partId == 0)
  {
    // Push a 0 value to the offsets array
    if (!this->Impl->AddOrCreateSingleRowDataset(
          this->Impl->GetStepsGroup(baseGroup), partId, datasetName, { 0 }, false))
    {
      vtkErrorMacro(<< "Could not push a 0 value in the offsets array: " << arrayName
                    << " when creating: " << this->FileName);
      return false;
    }
  }

  if (this->CurrentTimeIndex < this->NumberOfTimeSteps && !this->Impl->GetSubFilesReady())
  {
    // Append offset to offset array
    bool appendToLastValue = partId > 0;
    vtkIdType offsetValue = isStructured ? 1 : array->GetNumberOfTuples();
    vtkDebugMacro("Add value " << offsetValue << " to offset array " << arrayName
                               << " append to last? " << appendToLastValue << " for part "
                               << partId);
    if (!this->Impl->AddOrCreateSingleRowDataset(this->Impl->GetStepsGroup(baseGroup), partId,
          datasetName, { offsetValue }, true, appendToLastValue))
    {
      vtkErrorMacro(<< "Could not insert a value in the offsets array: " << arrayName
                    << " when creating: " << this->FileName);
      return false;
    }
  }

  return true;
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::AppendDataArraySizeOffset(hid_t baseGroup, vtkAbstractArray* array,
  const std::string& arrayName, const std::string& offsetsGroupName)
{
  std::string datasetName{ offsetsGroupName + "/" + arrayName };

  if (this->CurrentTimeIndex < 0)
  {
    // silently do nothing as it could mean that there is no temporal data to write
    return true;
  }

  // Each field contributes exactly one size row per timestep.
  if (this->CurrentTimeIndex < this->NumberOfTimeSteps &&
    !this->Impl->AddOrCreateSingleRowDataset(this->Impl->GetStepsGroup(baseGroup), 0, datasetName,
      { array->GetNumberOfComponents(), array->GetNumberOfTuples() }))
  {
    vtkErrorMacro(<< "Could not insert a field-data size in the offsets array: " << arrayName
                  << " when creating: " << this->FileName);
    return false;
  }

  return true;
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::HasGeometryChangedFromPreviousStep(vtkDataSet* input)
{
  // When writing an "external" rank file, never reuse geometry
  // so the metafile does not mess up offsets
  const bool externalRankFile = this->NbPieces > 1 && !this->Impl->GetUseDistributedWriting() &&
    !this->Impl->GetSubFilesReady();
  const bool externalTimeLayout = this->IsTemporal &&
    (this->ExternalFlags & (ExternalTimeSteps | ExternalPartitions | ExternalComposite));
  int localGeometryChanged = this->AppendTimeStep || externalTimeLayout || externalRankFile ||
    input->GetMeshMTime() != this->PreviousStepMeshMTime;
  if (!this->Impl->GetUseDistributedWriting() || this->Impl->GetSubFilesReady())
  {
    return this->CurrentTimeIndex != 0 && localGeometryChanged;
  }
  int anyGeometryChanged = 0;
  this->Controller->AllReduce(
    &localGeometryChanged, &anyGeometryChanged, 1, vtkCommunicator::MAX_OP);
  return this->CurrentTimeIndex != 0 && anyGeometryChanged;
}

//------------------------------------------------------------------------------
void vtkHDFWriter::UpdatePreviousStepMeshMTime(vtkDataObject* input)
{
  if (auto dsInput = vtkDataSet::SafeDownCast(input))
  {
    this->PreviousStepMeshMTime = dsInput->GetMeshMTime();
  }
}

VTK_ABI_NAMESPACE_END
