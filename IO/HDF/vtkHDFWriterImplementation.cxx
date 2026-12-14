// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#include "vtkHDFWriterImplementation.h"
#include "vtkHDFWriterImplementationPaths.h"

#include "H5public.h"
#include "vtkHDF5ScopedHandle.h"
#include "vtkHDFUtilities.h"
#include "vtkHDFVersion.h"
#include "vtkHyperTreeGrid.h"
#include "vtkMultiProcessController.h"
#include "vtkPolyData.h"
#include "vtkSetGet.h"
#include "vtkStringArray.h"
#include "vtkType.h"
#include "vtkUnstructuredGrid.h"

#include <algorithm>
#include <initializer_list>
#include <map>
#include <sstream>
#include <string_view>
#include <vector>

VTK_ABI_NAMESPACE_BEGIN
namespace PATH = vtkHDFWriterPaths;
namespace DATA = vtkHDFWriterImplementationData;
namespace
{
constexpr int SMALL_CHUNK = 100;

bool IsPolyhedronCountOrOffset(std::string_view name)
{
  return name == PATH::NUMBER_OF_FACES || name == PATH::NUMBER_OF_FACE_CONNECTIVITY_IDS ||
    name == PATH::NUMBER_OF_POLYHEDRON_TO_FACE_IDS || name == PATH::FACE_OFFSETS ||
    name == PATH::POLYHEDRON_OFFSETS;
}
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::Implementation::CreateVirtualDataset(
  hid_t group, const char* name, hid_t type, int numComp)
{
  if (group == this->StepsGroup)
  {
    return this->WriteSumSteps(group, name, numComp);
  }

  if (H5Lexists(group, name, H5P_DEFAULT))
  {
    // Virtual dataset has already been created
    return true;
  }

  vtkDebugWithObjectMacro(
    this->Writer, "Creating virtual dataset " << name << " in " << this->GetGroupName(group));

  // Initialize Virtual Dataset property
  vtkHDF::ScopedH5PHandle virtualSourceP = H5Pcreate(H5P_DATASET_CREATE);
  if (virtualSourceP == H5I_INVALID_HID)
  {
    vtkErrorWithObjectMacro(
      this->Writer, << "Could not create virtual source property for " << name);
    return false;
  }

  // Collect total dataset size
  const std::string groupPath = this->GetGroupName(group);
  const std::string datasetPath = groupPath + "/" + name;
  const bool isAttribute =
    PATH::ContainsAny(groupPath, { PATH::POINT_DATA, PATH::CELL_DATA, PATH::FIELD_DATA });

  // Empty subfiles may not have polyhedron-related datasets, check if any do.
  const bool hasPolyhedra =
    DATA::HasDataset(this->Subfiles, groupPath + "/" + std::string(PATH::NUMBER_OF_FACES));
  const bool padEmptyPolyhedronParts = hasPolyhedra && ::IsPolyhedronCountOrOffset(name);
  const std::string fallbackPath =
    padEmptyPolyhedronParts ? groupPath + "/" + std::string(PATH::NUMBER_OF_CELLS) : "";
  hsize_t numberOfSteps = 1;
  if (this->Writer->IsTemporal && this->Writer->NbPieces != 1 && !this->GetSubfilesAreTimeSteps())
  {
    numberOfSteps = this->Writer->NumberOfTimeSteps;
  }
  hsize_t totalSize = 0;
  bool sizeValid;
  if (PATH::ContainsAny(groupPath, { PATH::FIELD_DATA }))
  {
    sizeValid = DATA::GetFieldDatasetSize(
      this->Subfiles, datasetPath, numberOfSteps, this->GetSubfilesAreTimeSteps(), totalSize);
  }
  else
  {
    sizeValid =
      DATA::GetSubFilesDatasetSize(this->Subfiles, datasetPath, groupPath, totalSize, fallbackPath);
  }
  if (!sizeValid)
  {
    vtkDebugWithObjectMacro(
      this->Writer, << "Ignoring dataset " << datasetPath << " not present in every sub-file.");
    if (groupPath.find(PATH::CELL_DATA) != std::string::npos ||
      groupPath.find(PATH::POINT_DATA) != std::string::npos)
    {
      return group; // Partial field, no error
    }
    return false;
  }

  // Copy stored data type
  auto sourceType = DATA::GetSubfileDataType(this->Subfiles, datasetPath);
  if (sourceType == H5I_INVALID_HID)
  {
    return false;
  }
  type = sourceType;

  vtkDebugWithObjectMacro(
    this->Writer, "Total Virtual Dataset Size: " << totalSize << "x" << numComp);

  // Create destination dataspace with the final size
  std::vector<hsize_t> dspaceDims{ totalSize };
  const int numDim = numComp == 1 ? 1 : 2;
  if (numDim == 2)
  {
    dspaceDims.emplace_back(numComp);
  }
  vtkHDF::ScopedH5SHandle destSpace = H5Screate_simple(numDim, dspaceDims.data(), nullptr);
  if (destSpace == H5I_INVALID_HID)
  {
    vtkErrorWithObjectMacro(
      this->Writer, << "Could not create virtual destination dataspace for " << name);
    return false;
  }

  std::string basePath = PATH::GetBasePath(groupPath);

  // Find primitive type for PolyData
  bool isPolyData = H5Lexists(this->OpenExistingGroup(this->Root, basePath.c_str()),
                      // NOLINTNEXTLINE(bugprone-suspicious-stringview-data-usage): NUL-terminated
                      PATH::PRIMITIVE_TYPES.begin()->data(), H5P_DEFAULT) > 0;

  const DATA::VirtualDataset dataset{ datasetPath, destSpace, virtualSourceP, numComp, isAttribute,
    padEmptyPolyhedronParts, isPolyData, this->GetSubfilesAreTimeSteps() };
  if (!DATA::BuildVirtualMappings(this->Subfiles, dataset, numberOfSteps))
  {
    return false;
  }
  vtkHDF::ScopedH5DHandle result =
    H5Dcreate(group, name, type, destSpace, H5P_DEFAULT, virtualSourceP, H5P_DEFAULT);
  return result != H5I_INVALID_HID;
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::Implementation::WriteSumFieldSteps(hid_t group, const char* name)
{
  const std::string namePath(name);
  const bool sizes = namePath.find(std::string(PATH::FIELD_DATA_SIZES) + "/") == 0;
  const std::string path = PATH::GetBasePath(this->GetGroupName(group)) + "/FieldData/" +
    namePath.substr(namePath.find('/') + 1);
  hsize_t numberOfSteps = this->Writer->NumberOfTimeSteps;
  if (this->SubfilesAreTimeSteps)
  {
    numberOfSteps = this->Subfiles.size();
  }
  std::vector<hsize_t> dimensions{ numberOfSteps };
  std::vector<hsize_t> chunks{ SMALL_CHUNK };
  if (sizes)
  {
    dimensions.push_back(2);
    chunks.push_back(2);
  }
  auto initialDimensions = dimensions;
  initialDimensions[0] = 0;
  if (!this->InitDynamicDataset(group, name, H5T_STD_I64LE, initialDimensions, chunks))
  {
    return false;
  }
  auto dataset = this->OpenDataset(group, name);
  if (dataset == H5I_INVALID_HID || H5Dset_extent(dataset, dimensions.data()) < 0)
  {
    return false;
  }
  vtkIdType offset = 0;
  for (hsize_t step = 0; step < numberOfSteps; ++step)
  {
    DATA::FieldArrayRange range;
    bool rangeValid;
    if (this->SubfilesAreTimeSteps)
    {
      rangeValid = DATA::GetSubfileFieldArrayRange(this->Subfiles, path, step, 0, range);
    }
    else
    {
      rangeValid = DATA::GetFieldArrayRange(this->Subfiles, path, step, range);
    }
    if (!rangeValid)
    {
      return false;
    }
    std::vector<vtkIdType> values{ offset };
    if (sizes)
    {
      values = { static_cast<vtkIdType>(range.Components), static_cast<vtkIdType>(range.Tuples) };
    }
    if (!this->WriteOneRowDataset(dataset, values, step, false, false))
    {
      return false;
    }
    offset += range.Tuples;
  }
  return true;
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::Implementation::WriteSumSteps(hid_t group, const char* name, int components)
{
  if (std::string(name).find(std::string(PATH::FIELD_DATA_SIZES) + "/") == 0 ||
    std::string(name).find(std::string(PATH::FIELD_DATA_OFFSETS) + "/") == 0)
  {
    return this->WriteSumFieldSteps(group, name);
  }
  vtkDebugWithObjectMacro(this->Writer,
    "Creating steps sum " << name << " in " << this->GetGroupName(group) << "with base "
                          << PATH::GetBasePath(this->GetGroupName(group)));

  std::vector<hsize_t> dimensions{ static_cast<hsize_t>(this->Writer->NumberOfTimeSteps) };
  std::vector<hsize_t> chunks{ SMALL_CHUNK };
  if (components > 1)
  {
    dimensions.push_back(components);
    chunks.push_back(components);
  }
  auto initialDimensions = dimensions;
  initialDimensions[0] = 0;
  if (!this->InitDynamicDataset(group, name, H5T_STD_I64LE, initialDimensions, chunks))
  {
    return false;
  }
  vtkHDF::ScopedH5DHandle dataset = this->OpenDataset(group, name);
  if (dataset == H5I_INVALID_HID)
  {
    return false;
  }

  // For each timestep, collect the sum of values in subfiles,
  // and append it to the meta-file array.
  if (H5Dset_extent(dataset, dimensions.data()) < 0)
  {
    return false;
  }
  const std::string basePath = PATH::GetBasePath(this->GetGroupName(group));
  const std::string namePath(name);
  bool paddedAttributes = this->Writer->NbPieces > 1 &&
    (namePath.find(std::string(PATH::POINT_DATA) + "Offsets/") == 0 ||
      namePath.find(std::string(PATH::CELL_DATA) + "Offsets/") == 0);
  if (paddedAttributes)
  {
    int type = -1;
    auto representative = this->GetSubfileNonNullPart(basePath, type);
    paddedAttributes =
      representative != H5I_INVALID_HID && (type == VTK_UNSTRUCTURED_GRID || type == VTK_POLY_DATA);
  }
  vtkIdType attributeOffset = 0;
  for (int step = 0; step < this->Writer->NumberOfTimeSteps; step++)
  {
    std::vector<vtkIdType> totals(components, 0);
    for (std::size_t file = 0; file < this->Subfiles.size(); file++)
    {
      if (paddedAttributes)
      {
        SubfilePartRange range;
        if (step > 0 &&
          DATA::GetSubfilePartRange(this->Subfiles, basePath, file, step - 1, range) &&
          range.Temporal)
        {
          attributeOffset += DATA::GetSubfileFieldSize(
            this->Subfiles, basePath + "/" + namePath, file, range.Offset, range.Count);
        }
      }
      else
      {
        for (int component = 0; component < components; ++component)
        {
          totals[component] += DATA::GetSubfileNumberOf(this->Subfiles, basePath,
            std::string(PATH::STEPS) + "/" + name, file, step, components == 1 ? -1 : component);
        }
      }
    }
    if (paddedAttributes)
    {
      totals[0] = attributeOffset;
    }

    if (!this->WriteOneRowDataset(dataset, totals, step, false, false))
    {
      return false;
    }
  }

  return true;
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::Implementation::CollectOffsets(hid_t group, vtkDataObject* input)
{
  return DATA::CollectOffsets(
    group, input, this->Writer->GetController(), this->GetUseDistributedWriting(), this->Offsets);
}

//------------------------------------------------------------------------------
vtkSmartPointer<vtkDataObject> vtkHDFWriter::Implementation::CreateEmptyPartition(
  vtkSmartPointer<vtkDataObject> input)
{
  return DATA::CreateEmptyPartition(input, this->Writer->GetController());
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::Implementation::OpenSubfile(const std::string& filename)
{
  vtkDebugWithObjectMacro(
    this->Writer, << "Opening sub file on rank " << this->Writer->CurrentPiece << ": " << filename);
  vtkHDF::ScopedH5FHandle file{ H5Fopen(filename.c_str(), H5F_ACC_RDONLY, H5P_DEFAULT) };
  if (file == H5I_INVALID_HID)
  {
    return false;
  }
  this->Subfiles.push_back({ filename, std::move(file) });
  return true;
}

//------------------------------------------------------------------------------
void vtkHDFWriter::Implementation::ClearSubfiles()
{
  this->Subfiles.clear();
  this->SubFilesReady = false;
  this->SubfilesAreTimeSteps = false;
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::Implementation::IsMissingPartition(unsigned int partId) const
{
  return DATA::IsMissingPartition(
    this->Offsets, partId, this->Writer->CurrentPiece, this->GetUseDistributedWriting());
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::Implementation::InitializeAppendOffsets(hid_t group, vtkDataObject* input)
{
  if (!vtkUnstructuredGrid::SafeDownCast(input) && !vtkPolyData::SafeDownCast(input))
  {
    return false;
  }
  GeometryOffset geometry{};
  if (!DATA::CollectTemporalOffsets(group, geometry))
  {
    return false;
  }
  const hid_t steps = this->GetStepsGroup(group);
  std::map<std::string_view, std::vector<vtkIdType>> offsets;
  offsets[PATH::PART_OFFSETS] = { geometry.PartOffset };
  offsets[PATH::POINT_OFFSETS] = { geometry.PointOffset };
  offsets[PATH::CELL_OFFSETS] = { geometry.CellOffset };
  offsets[PATH::CONNECTIVITY_ID_OFFSETS] = { geometry.ConnectivityOffset };
  offsets[PATH::FACE_CONNECTIVITY_OFFSETS] = { geometry.FaceConnectivityOffset };
  offsets[PATH::FACE_OFFSETS_OFFSETS] = { geometry.FaceOffset };
  offsets[PATH::POLYHEDRON_TO_FACE_ID_OFFSETS] = { geometry.PolyhedronToFaceOffset };
  if (vtkPolyData::SafeDownCast(input))
  {
    offsets[PATH::CELL_OFFSETS].clear();
    offsets[PATH::CONNECTIVITY_ID_OFFSETS].clear();
    for (std::size_t topology = 0; topology < vtkHDFUtilities::NUM_POLY_DATA_TOPOS; ++topology)
    {
      offsets[PATH::CELL_OFFSETS].push_back(geometry.PrimitiveCellOffsets[topology]);
      offsets[PATH::CONNECTIVITY_ID_OFFSETS].push_back(
        geometry.PrimitiveConnectivityOffsets[topology]);
    }
  }
  for (const auto& [name, values] : offsets)
  {
    const std::string datasetName(name);
    if (H5Lexists(steps, datasetName.c_str(), H5P_DEFAULT) <= 0)
    {
      continue;
    }
    auto dataset = this->OpenDataset(steps, datasetName.c_str());
    auto dimensions = vtkHDFUtilities::GetDimensions(dataset);
    if (dimensions.empty() || dimensions[0] != static_cast<hsize_t>(this->Writer->CurrentTimeIndex))
    {
      vtkErrorWithObjectMacro(this->Writer, "Invalid timestep offset array " << name);
      return false;
    }
    if (!this->AppendStepsRow(dataset, values, false, false))
    {
      return false;
    }
  }
  return true;
}

//------------------------------------------------------------------------------
hsize_t vtkHDFWriter::Implementation::GetDatasetWriteOffset(
  hid_t dataset, unsigned int partId, hsize_t localRows, bool trim)
{
  const std::string path = this->GetGroupName(dataset);
  const auto extent = vtkHDFUtilities::GetDimensions(dataset);
  if (extent.empty())
  {
    return H5S_UNLIMITED;
  }
  if (trim || extent.size() > 2 || !this->UsesDistributedOffsets(path))
  {
    const hsize_t rows = trim ? 1 : localRows;
    return extent[0] >= rows ? extent[0] - rows : H5S_UNLIMITED;
  }
  const auto& parts = this->Offsets.PartOffsets;
  const int rank = this->Writer->CurrentPiece;
  if (rank < 0 || static_cast<std::size_t>(rank) + 1 >= parts.size() ||
    static_cast<vtkIdType>(partId) >= parts[rank + 1] - parts[rank])
  {
    return H5S_UNLIMITED;
  }
  const auto partition = parts[rank] - parts.front() + partId;
  return DATA::GetDatasetValueOffset(
    this->Offsets, partition, path, DATA::GetDatasetIndexationMode(path));
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::Implementation::AddStepsRow(hid_t group, unsigned int partId, const char* name,
  const std::vector<vtkIdType>& values, bool offset, bool trim)
{
  // Each timestep has one global row, not one row per rank.
  // Collect values from all ranks, and add to the current value.
  std::vector<vtkIdType> globalValues(values);
  std::vector<vtkIdType> localValues(values);
  const bool nonOwningField = PATH::ContainsAny(name, { PATH::FIELD_DATA_SIZES }) &&
    this->Writer->CurrentPiece != this->FirstNonNullRankForBlock;
  if (this->IsMissingPartition(partId) || nonOwningField)
  {
    // Only the representative contributes field components and tuples.
    std::fill(localValues.begin(), localValues.end(), 0);
  }
  this->Writer->Controller->AllReduce(localValues.data(), globalValues.data(),
    static_cast<vtkIdType>(values.size()), vtkCommunicator::SUM_OP);
  if (std::string(name) == "NumberOfParts")
  {
    // Special case for NumberOfParts: use the part count from collected offsets
    const auto& parts = this->Offsets.PartOffsets;
    globalValues[0] = parts.back() - parts.front();
  }

  std::vector<hsize_t> dimensions{ 0 };
  std::vector<hsize_t> chunks{ SMALL_CHUNK };
  if (values.size() > 1)
  {
    dimensions.push_back(values.size());
    chunks.push_back(values.size());
  }
  if (!this->InitDynamicDataset(group, name, H5T_STD_I64LE, dimensions, chunks))
  {
    return false;
  }
  auto dataset = this->OpenDataset(group, name);
  return this->AppendStepsRow(dataset, globalValues, offset, trim);
}

//------------------------------------------------------------------------------
void vtkHDFWriter::Implementation::SetUseDistributedWriting(bool distributedFile)
{
#ifdef H5_HAVE_PARALLEL
  this->UseDistributedWriting = distributedFile;
#else
  this->UseDistributedWriting = false;
  if (distributedFile)
  {
    vtkErrorWithObjectMacro(
      this->Writer, "Distributed single-file writing requires HDF5 built with MPI support");
  }
#endif
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::Implementation::WriteHeader(hid_t group, const char* hdfType)
{
  if (H5Aexists(group, "Type") > 0)
  {
    // Header has already been written
    return true;
  }

  // Write type attribute to root
  if (this->CreateStringAttribute(group, "Type", hdfType) <= 0)
  {
    return false;
  }

  // Write version attribute to root
  hsize_t versionDimensions[1] = { 2 };
  vtkIdType versionBuffer[2] = { vtkHDFMajorVersion, vtkHDFMinorVersion };
  vtkHDF::ScopedH5SHandle versionDataspace{ H5Screate(H5S_SIMPLE) };
  if (versionDataspace == H5I_INVALID_HID)
  {
    return false;
  }
  if (H5Sset_extent_simple(versionDataspace, 1, versionDimensions, versionDimensions) < 0)
  {
    return false;
  }
  vtkHDF::ScopedH5AHandle versionAttribute =
    H5Acreate(group, "Version", H5T_STD_I64LE, versionDataspace, H5P_DEFAULT, H5P_DEFAULT);
  if (versionAttribute == H5I_INVALID_HID)
  {
    return false;
  }
  if (H5Awrite(versionAttribute, H5T_STD_I64LE, versionBuffer) < 0)
  {
    return false;
  }

  return true;
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::Implementation::CreateFile(bool overwrite, const std::string& filename)
{
  // Create file
  vtkDebugWithObjectMacro(
    this->Writer, << "Creating file " << this->Writer->CurrentPiece << ": " << filename);

  vtkHDF::ScopedH5PHandle fileAccessProperties;
  hid_t fileAccessPropertiesId = H5P_DEFAULT;
  if (this->GetUseDistributedWriting())
  {
#ifdef H5_HAVE_PARALLEL
    fileAccessProperties = H5Pcreate(H5P_FILE_ACCESS);
    if (fileAccessProperties == H5I_INVALID_HID ||
      H5Pset_fapl_mpio(fileAccessProperties, MPI_COMM_WORLD, MPI_INFO_NULL) < 0 ||
      H5Pset_coll_metadata_write(fileAccessProperties, true) < 0)
    {
      vtkErrorWithObjectMacro(this->Writer, "Could not configure parallel HDF5 file access");
      return false;
    }
    fileAccessPropertiesId = fileAccessProperties;
#else
    vtkErrorWithObjectMacro(
      this->Writer, "Parallel HDF5 is required for distributed single-file output");
    return false;
#endif
  }

  vtkHDF::ScopedH5FHandle file{ H5Fcreate(filename.c_str(),
    overwrite ? H5F_ACC_TRUNC : H5F_ACC_EXCL, H5P_DEFAULT, fileAccessPropertiesId) };
  if (file == H5I_INVALID_HID)
  {
    return false;
  }

  // Create the root group
  vtkHDF::ScopedH5GHandle root = this->CreateHdfGroupWithLinkOrder(file, "VTKHDF");
  if (root == H5I_INVALID_HID)
  {
    return false;
  }

  this->File = std::move(file);
  this->Root = std::move(root);

  return true;
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::Implementation::OpenFile(const std::string& filename)
{
  vtkDebugWithObjectMacro(
    this->Writer, << "Opening file on rank" << this->Writer->CurrentPiece << ": " << filename);

  vtkHDF::ScopedH5PHandle fileAccessProperties;
  hid_t fileAccessPropertiesId = H5P_DEFAULT;
  if (this->GetUseDistributedWriting())
  {
#ifdef H5_HAVE_PARALLEL
    fileAccessProperties = H5Pcreate(H5P_FILE_ACCESS);
    if (fileAccessProperties == H5I_INVALID_HID ||
      H5Pset_fapl_mpio(fileAccessProperties, MPI_COMM_WORLD, MPI_INFO_NULL) < 0 ||
      H5Pset_coll_metadata_write(fileAccessProperties, true) < 0)
    {
      vtkErrorWithObjectMacro(this->Writer, "Could not configure parallel HDF5 file access");
      return false;
    }
    fileAccessPropertiesId = fileAccessProperties;
#else
    vtkErrorWithObjectMacro(
      this->Writer, "Parallel HDF5 is required for distributed single-file output");
    return false;
#endif
  }

  vtkHDF::ScopedH5FHandle file{ H5Fopen(filename.c_str(), H5F_ACC_RDWR, fileAccessPropertiesId) };
  if (file == H5I_INVALID_HID)
  {
    return false;
  }

  this->File = std::move(file);
  this->Root = this->OpenExistingGroup(this->File, "VTKHDF");

  return this->Root != H5I_INVALID_HID;
}

//------------------------------------------------------------------------------
hid_t vtkHDFWriter::Implementation::GetTransferPropertyList()
{
  // Only the distributed single-file case requires collective I/O. In serial or external-file
  // mode, the default (independent) transfer is used.
  if (!this->GetUseDistributedWriting())
  {
    return H5P_DEFAULT;
  }

  if (this->TransferPropertyList == H5I_INVALID_HID)
  {
#ifdef H5_HAVE_PARALLEL
    this->TransferPropertyList = H5Pcreate(H5P_DATASET_XFER);
    if (this->TransferPropertyList == H5I_INVALID_HID ||
      H5Pset_dxpl_mpio(this->TransferPropertyList, H5FD_MPIO_COLLECTIVE) < 0)
    {
      vtkErrorWithObjectMacro(
        this->Writer, "Could not create collective data transfer property list");
      this->TransferPropertyList = H5I_INVALID_HID;
      return H5P_DEFAULT;
    }
#else
    vtkErrorWithObjectMacro(
      this->Writer, "Parallel HDF5 is required for distributed single-file output");
    return H5P_DEFAULT;
#endif
  }
  return this->TransferPropertyList;
}

//------------------------------------------------------------------------------
void vtkHDFWriter::Implementation::CloseFile()
{
  vtkDebugWithObjectMacro(this->Writer,
    "Closing current file " << this->File << " " << this->Writer->FileName << " on rank "
                            << this->Writer->CurrentPiece);

  // Setting to H5I_INVALID_HID closes the group/file using RAII
  this->StepsGroup = H5I_INVALID_HID;
  this->Root = H5I_INVALID_HID;
  this->File = H5I_INVALID_HID;
}

//------------------------------------------------------------------------------
void vtkHDFWriter::Implementation::InitializeFieldData(vtkDataObject* input)
{
  this->FirstNonNullRankForBlock = 0;
  if (this->GetUseDistributedWriting())
  {
    this->FirstNonNullRankForBlock =
      DATA::GetFirstNonNullRank(input, this->Writer->GetController());
  }
}

//------------------------------------------------------------------------------
vtkSmartPointer<vtkAbstractArray> vtkHDFWriter::Implementation::SelectFieldArray(
  vtkAbstractArray* array)
{
  if (!this->GetUseDistributedWriting() ||
    this->Writer->GetController()->GetLocalProcessId() == this->FirstNonNullRankForBlock)
  {
    return array;
  }
  vtkSmartPointer<vtkAbstractArray> empty;
  empty.TakeReference(array->NewInstance());
  empty->SetName(array->GetName());
  empty->SetNumberOfComponents(array->GetNumberOfComponents());
  return empty;
}

//------------------------------------------------------------------------------
vtkHDF::ScopedH5GHandle vtkHDFWriter::Implementation::OpenExistingGroup(
  hid_t group, const char* name)
{
  vtkDebugWithObjectMacro(this->Writer, << "Opening group " << name);
  return H5Gopen(group, name, H5P_DEFAULT);
}

//------------------------------------------------------------------------------
vtkHDF::ScopedH5DHandle vtkHDFWriter::Implementation::OpenDataset(hid_t group, const char* name)
{
  return H5Dopen(group, name, H5P_DEFAULT);
}

//------------------------------------------------------------------------------
hsize_t vtkHDFWriter::Implementation::GetDataSetSize(hid_t group, const char* name)
{
  if (H5Lexists(group, name, H5P_DEFAULT) <= 0)
  {
    return 0;
  }

  vtkHDF::ScopedH5DHandle ds = this->OpenDataset(group, name);
  const auto dimensions = vtkHDFUtilities::GetDimensions(ds);
  return !dimensions.empty() ? dimensions[0] : 0;
}

//------------------------------------------------------------------------------
std::string vtkHDFWriter::Implementation::GetGroupName(hid_t group)
{
  size_t len = H5Iget_name(group, nullptr, 0);
  if (len == 0)
  {
    return std::string("");
  }
  std::string buffer;
  buffer.resize(len);
  H5Iget_name(group, &buffer.front(), len + 1);
  return buffer;
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::Implementation::CreateStepsGroup(hid_t group)
{
  // NOLINTNEXTLINE(bugprone-suspicious-stringview-data-usage): static data is NUL-terminated
  if (H5Lexists(group, PATH::STEPS.data(), H5P_DEFAULT) <= 0)
  {
    vtkHDF::ScopedH5GHandle stepsGroup{ H5Gcreate(
      // NOLINTNEXTLINE(bugprone-suspicious-stringview-data-usage): static data is NUL-terminated
      group, PATH::STEPS.data(), H5P_DEFAULT, H5P_DEFAULT, H5P_DEFAULT) };
    return stepsGroup != H5I_INVALID_HID;
  }
  return this->StepsGroup != H5I_INVALID_HID;
}

//------------------------------------------------------------------------------
hid_t vtkHDFWriter::Implementation::GetStepsGroup(hid_t currentGroup)
{
  // NOLINTNEXTLINE(bugprone-suspicious-stringview-data-usage): static data is NUL-terminated
  if (H5Lexists(currentGroup, PATH::STEPS.data(), H5P_DEFAULT))
  {
    // Store the last steps group accessed. There can be multiple for a given file
    // if it composite. This Steps group is only used internally.
    // NOLINTNEXTLINE(bugprone-suspicious-stringview-data-usage): static data is NUL-terminated
    this->StepsGroup = H5Gopen(currentGroup, PATH::STEPS.data(), H5P_DEFAULT);
    return this->StepsGroup;
  }
  return H5I_INVALID_HID;
}

//------------------------------------------------------------------------------
vtkHDF::ScopedH5SHandle vtkHDFWriter::Implementation::CreateSimpleDataspace(
  const std::vector<hsize_t>& dimensions)
{
  return H5Screate_simple(
    static_cast<int>(dimensions.size()), dimensions.data(), dimensions.data());
}

//------------------------------------------------------------------------------
vtkHDF::ScopedH5AHandle vtkHDFWriter::Implementation::CreateVectorAttribute(
  hid_t group, const char* name, hid_t type, hsize_t size, const void* data)
{
  if (H5Aexists(group, name))
  {
    return H5Aopen_name(group, name);
  }

  vtkHDF::ScopedH5SHandle vectorSpaceAttribute = H5Screate_simple(1, &size, nullptr);
  if (vectorSpaceAttribute == H5I_INVALID_HID)
  {
    return H5I_INVALID_HID;
  }

  vtkHDF::ScopedH5AHandle attribute{ H5Acreate(
    group, name, type, vectorSpaceAttribute, H5P_DEFAULT, H5P_DEFAULT) };
  if (attribute == H5I_INVALID_HID)
  {
    return H5I_INVALID_HID;
  }

  if (H5Awrite(attribute, type, data) < 0)
  {
    return H5I_INVALID_HID;
  }

  return attribute;
}

//------------------------------------------------------------------------------
vtkHDF::ScopedH5AHandle vtkHDFWriter::Implementation::CreateScalarAttribute(
  hid_t group, const char* name, int value)
{
  if (H5Aexists(group, name))
  {
    return H5Aopen_name(group, name);
  }

  vtkHDF::ScopedH5SHandle scalarSpaceAttribute{ H5Screate(H5S_SCALAR) };

  vtkHDF::ScopedH5AHandle attribute{ H5Acreate(
    group, name, H5T_STD_I64LE, scalarSpaceAttribute, H5P_DEFAULT, H5P_DEFAULT) };
  if (attribute == H5I_INVALID_HID)
  {
    return H5I_INVALID_HID;
  }

  if (H5Awrite(attribute, H5T_NATIVE_INT, &value) < 0)
  {
    return H5I_INVALID_HID;
  }

  return attribute;
}

//------------------------------------------------------------------------------
vtkHDF::ScopedH5AHandle vtkHDFWriter::Implementation::CreateStringAttribute(
  hid_t group, const char* name, const std::string& value)
{
  if (H5Aexists(group, name))
  {
    return H5Aopen_name(group, name);
  }

  vtkHDF::ScopedH5SHandle scalarSpaceAttribute{ H5Screate(H5S_SCALAR) };
  vtkHDF::ScopedH5PHandle utf8PropertyList{ H5Pcreate(H5P_ATTRIBUTE_CREATE) };
  H5Pset_char_encoding(utf8PropertyList, H5T_CSET_UTF8);
  vtkHDF::ScopedH5THandle typeOfTypeAttr = H5Tcreate(H5T_STRING, value.length());
  if (typeOfTypeAttr == H5I_INVALID_HID)
  {
    return H5I_INVALID_HID;
  }
  vtkHDF::ScopedH5AHandle attribute{ H5Acreate(
    group, name, typeOfTypeAttr, scalarSpaceAttribute, utf8PropertyList, H5P_DEFAULT) };
  if (attribute == H5I_INVALID_HID)
  {
    return H5I_INVALID_HID;
  }
  if (H5Awrite(attribute, typeOfTypeAttr, value.c_str()) < 0)
  {
    return H5I_INVALID_HID;
  }

  return attribute;
}

//------------------------------------------------------------------------------
vtkHDF::ScopedH5GHandle vtkHDFWriter::Implementation::CreateHdfGroup(hid_t group, const char* name)
{
  if (H5Lexists(group, name, H5P_DEFAULT) <= 0)
  {
    return H5Gcreate(group, name, H5P_DEFAULT, H5P_DEFAULT, H5P_DEFAULT);
  }
  return this->OpenExistingGroup(group, name);
}

//------------------------------------------------------------------------------
vtkHDF::ScopedH5GHandle vtkHDFWriter::Implementation::CreateHdfGroupWithLinkOrder(
  hid_t group, const char* name)
{
  if (H5Lexists(group, name, H5P_DEFAULT) <= 0)
  {
    vtkHDF::ScopedH5PHandle plist = H5Pcreate(H5P_GROUP_CREATE);
    H5Pset_link_creation_order(plist, H5P_CRT_ORDER_TRACKED | H5P_CRT_ORDER_INDEXED);
    return H5Gcreate(group, name, H5P_DEFAULT, plist, H5P_DEFAULT);
  }
  return this->OpenExistingGroup(group, name);
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::Implementation::CreateSoftLink(
  hid_t group, const char* groupName, const char* targetLink)
{
  if (H5Lexists(group, groupName, H5P_DEFAULT) <= 0)
  {
    return H5Lcreate_soft(targetLink, group, groupName, H5P_DEFAULT, H5P_DEFAULT) >= 0;
  }
  return true; // Ignore if already exists
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::Implementation::CreateExternalLink(
  hid_t group, const char* filename, const char* source, const char* targetLink)
{
  if (H5Lexists(group, targetLink, H5P_DEFAULT) <= 0)
  {
    return H5Lcreate_external(filename, source, group, targetLink, H5P_DEFAULT, H5P_DEFAULT) >= 0;
  }
  return true;
}

//------------------------------------------------------------------------------
vtkHDF::ScopedH5DHandle vtkHDFWriter::Implementation::CreateHdfDataset(
  hid_t group, const char* name, hid_t type, hid_t dataspace)
{
  return H5Dcreate(group, name, type, dataspace, H5P_DEFAULT, H5P_DEFAULT, H5P_DEFAULT);
}

//------------------------------------------------------------------------------
vtkHDF::ScopedH5DHandle vtkHDFWriter::Implementation::CreateHdfDataset(
  hid_t group, const char* name, hid_t type, const std::vector<hsize_t>& dimensions)
{
  vtkHDF::ScopedH5SHandle dataspace = this->CreateSimpleDataspace(dimensions);
  if (dataspace == H5I_INVALID_HID)
  {
    return H5I_INVALID_HID;
  }
  return this->CreateHdfDataset(group, name, type, dataspace);
}

//------------------------------------------------------------------------------
vtkHDF::ScopedH5SHandle vtkHDFWriter::Implementation::CreateDataspaceFromArray(
  vtkAbstractArray* dataArray, const std::vector<hsize_t>& dims)
{
  const int nComp = dataArray ? dataArray->GetNumberOfComponents() : 0;
  std::vector<hsize_t> dspaceDims;
  if (dims.empty())
  {
    const hsize_t nTuples = dataArray ? dataArray->GetNumberOfTuples() : 0;
    dspaceDims.emplace_back(nTuples);
  }
  else
  {
    dspaceDims = dims;
  }

  if (nComp > 1)
  {
    dspaceDims.emplace_back(static_cast<hsize_t>(nComp));
  }

  return this->CreateSimpleDataspace(dspaceDims);
}

//------------------------------------------------------------------------------
vtkHDF::ScopedH5DHandle vtkHDFWriter::Implementation::CreateHdfDatasetFromDataArray(hid_t group,
  const char* name, hid_t type, vtkAbstractArray* dataArray, const std::vector<hsize_t>& dims)
{
  // Create dataspace from array
  vtkHDF::ScopedH5SHandle dataspace = this->CreateDataspaceFromArray(dataArray, dims);
  if (dataspace == H5I_INVALID_HID)
  {
    vtkErrorWithObjectMacro(this->Writer, "Could not create dataspace for array " << name);
    return H5I_INVALID_HID;
  }
  // Create dataset from dataspace and other arguments
  vtkHDF::ScopedH5DHandle dataset = this->CreateHdfDataset(group, name, type, dataspace);
  if (dataset == H5I_INVALID_HID)
  {
    vtkErrorWithObjectMacro(this->Writer, "Could not create Dataset");
    return H5I_INVALID_HID;
  }

  auto da = vtkDataArray::FastDownCast(dataArray);
  // If it is not a vtkDataArray, return either an invalid id or the dataset depending on the number
  // of values in the dataArray
  if (da == nullptr)
  {
    if (dataArray->GetNumberOfValues() == 0)
    {
      return dataset;
    }
    else
    {
      vtkErrorWithObjectMacro(this->Writer, "Dataset " << name << " is null");
      return H5I_INVALID_HID;
    }
  }
  // Find which HDF type corresponds to the dataArray type
  // It is different from the `type` in the argument list which defines which type should be used to
  // store the data in the HDF file
  hid_t source_type = vtkHDFUtilities::getH5TypeFromVtkType(dataArray->GetDataType());
  if (source_type == H5I_INVALID_HID)
  {
    vtkErrorWithObjectMacro(this->Writer, "Source type " << source_type << " is invalid");
    return H5I_INVALID_HID;
  }
  // Write vtkAbstractArray data to the HDF dataset
  auto aos = da->ToAOSDataArray();
  if (H5Dwrite(dataset, source_type, H5S_ALL, dataspace, this->GetTransferPropertyList(),
        aos->GetVoidPointer(0)) < 0) // NOLINT(bugprone-unsafe-functions)
  {
    vtkErrorWithObjectMacro(this->Writer, "Could not write dataset " << name);
    return H5I_INVALID_HID;
  }
  return dataset;
}

//------------------------------------------------------------------------------
vtkHDF::ScopedH5DHandle vtkHDFWriter::Implementation::AllocateDataset(
  hid_t group, const char* name, std::vector<hsize_t> dimensions)
{
  vtkHDF::ScopedH5DHandle dataset = this->OpenDataset(group, name);
  if (dataset == H5I_INVALID_HID)
  {
    return H5I_INVALID_HID;
  }
  const auto current = vtkHDFUtilities::GetDimensions(dataset);
  if (current.empty())
  {
    return H5I_INVALID_HID;
  }
  const std::string path = this->GetGroupName(group) + "/" + name;
  hsize_t rows = current[0] + dimensions[0];
  if (dimensions.size() <= 2 && this->UsesDistributedOffsets(path))
  {
    const hsize_t scale = PATH::ContainsAny(path, { PATH::FIELD_DATA }) ? dimensions[0] : 1;
    rows = this->GetDistributedDatasetSize(path) * scale;
  }
  dimensions[0] = rows;
  vtkDebugWithObjectMacro(this->Writer, "Resizing dataset " << name << " to " << rows << " rows");
  if (H5Dset_extent(dataset, dimensions.data()) < 0)
  {
    return H5I_INVALID_HID;
  }
  return dataset;
}

//------------------------------------------------------------------------------
vtkHDF::ScopedH5DHandle vtkHDFWriter::Implementation::CreateAndAllocateDataSet(hid_t group,
  const char* name, hid_t type, unsigned int partId, const std::vector<hsize_t>& dimensions,
  const std::vector<hsize_t>& chunkSize, hsize_t& rowOffset, bool trim)
{
  auto initialDimensions = dimensions;
  initialDimensions[0] = 0;
  if (!this->InitDynamicDataset(group, name, type, initialDimensions, chunkSize))
  {
    return H5I_INVALID_HID;
  }
  if (this->GetUseDistributedWriting() && !trim &&
    PATH::ContainsAny(this->GetGroupName(group), { PATH::FIELD_DATA }) &&
    !PATH::ContainsAny(this->GetGroupName(group), { PATH::STEPS }))
  {
    return this->AllocateFieldDataset(group, name, partId, dimensions[0], rowOffset);
  }
  auto dataset =
    trim ? this->OpenDataset(group, name) : this->AllocateDataset(group, name, dimensions);
  if (dataset == H5I_INVALID_HID)
  {
    return H5I_INVALID_HID;
  }
  rowOffset = this->IsMissingPartition(partId)
    ? 0
    : this->GetDatasetWriteOffset(dataset, partId, dimensions[0], trim);
  if (rowOffset == H5S_UNLIMITED)
  {
    return H5I_INVALID_HID;
  }
  return dataset;
}

//------------------------------------------------------------------------------
vtkHDF::ScopedH5DHandle vtkHDFWriter::Implementation::AllocateFieldDataset(
  hid_t group, const char* name, unsigned int partId, hsize_t localRows, hsize_t& rowOffset)
{
  // All ranks extend the dataset by the selected owner's tuple count.
  auto dataset = this->OpenDataset(group, name);
  auto extent = vtkHDFUtilities::GetDimensions(dataset);
  if (extent.empty())
  {
    return H5I_INVALID_HID;
  }
  const vtkIdType rowsToWrite = this->IsMissingPartition(partId) ? 0 : localRows;
  auto* controller = this->Writer->GetController();
  vtkIdType totalRows = 0;
  controller->AllReduce(&rowsToWrite, &totalRows, 1, vtkCommunicator::SUM_OP);
  rowOffset = extent[0];
  extent[0] += totalRows;
  if (H5Dset_extent(dataset, extent.data()) < 0)
  {
    return H5I_INVALID_HID;
  }
  return dataset;
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::Implementation::WriteDataset(hid_t dataset, hid_t memoryType,
  const std::vector<hsize_t>& start, const std::vector<hsize_t>& count, const void* data)
{
  vtkHDF::ScopedH5SHandle fileSpace = H5Dget_space(dataset);
  if (fileSpace == H5I_INVALID_HID || start.size() != count.size() ||
    static_cast<int>(count.size()) != H5Sget_simple_extent_ndims(fileSpace))
  {
    return false;
  }
  const bool empty = std::find(count.begin(), count.end(), hsize_t{ 0 }) != count.end();
  vtkHDF::ScopedH5SHandle memorySpace = empty
    ? H5Screate(H5S_NULL)
    : H5Screate_simple(static_cast<int>(count.size()), count.data(), nullptr);
  if (memorySpace == H5I_INVALID_HID)
  {
    return false;
  }
  if (empty ? H5Sselect_none(fileSpace) < 0
            : H5Sselect_hyperslab(
                fileSpace, H5S_SELECT_SET, start.data(), nullptr, count.data(), nullptr) < 0)
  {
    return false;
  }
  // Copy type for empty ranks, to not trigger conversion in collective writes.
  vtkHDF::ScopedH5THandle emptyType;
  if (empty)
  {
    emptyType = H5Dget_type(dataset);
    if (emptyType == H5I_INVALID_HID)
    {
      return false;
    }
    memoryType = emptyType;
  }
  // Collective flush before writing to avoid desynchronisations between ranks
  if (this->GetUseDistributedWriting() && H5Fflush(dataset, H5F_SCOPE_LOCAL) < 0)
  {
    return false;
  }
  return H5Dwrite(dataset, memoryType, memorySpace, fileSpace, this->GetTransferPropertyList(),
           empty ? nullptr : data) >= 0;
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::Implementation::WriteOneRowDataset(
  hid_t dataset, const std::vector<vtkIdType>& values, hsize_t rowOffset, bool offset, bool trim)
{
  vtkDebugWithObjectMacro(this->Writer,
    "Writing 1 row to " << this->GetGroupName(dataset) << " at row " << rowOffset
                        << (trim ? " with trimming" : ""));
  if (values.empty())
  {
    return false;
  }
  const hsize_t rowSize = values.size();
  const auto dimensions = vtkHDFUtilities::GetDimensions(dataset);
  const int rank = static_cast<int>(dimensions.size());
  std::vector<hsize_t> startPos(rank, 0);
  std::vector<hsize_t> count(rank, 1);
  if (rank == 2)
  {
    count[1] = rowSize;
  }
  std::vector<vtkIdType> addedValues(values);
  if (offset && (trim || rowOffset > 0))
  {
    vtkHDF::ScopedH5SHandle newDataspace = H5Screate_simple(1, &rowSize, nullptr);
    vtkHDF::ScopedH5SHandle currentDataspace = H5Dget_space(dataset);
    if (newDataspace == H5I_INVALID_HID || currentDataspace == H5I_INVALID_HID)
    {
      return false;
    }
    startPos[0] = trim ? rowOffset : rowOffset - 1;
    std::vector<vtkIdType> previousValues(rowSize);
    if (H5Sselect_hyperslab(
          currentDataspace, H5S_SELECT_SET, startPos.data(), nullptr, count.data(), nullptr) < 0 ||
      H5Dread(dataset, H5T_STD_I64LE, newDataspace, currentDataspace, H5P_DEFAULT,
        previousValues.data()) < 0)
    {
      return false;
    }
    for (hsize_t i = 0; i < rowSize; ++i)
    {
      addedValues[i] += previousValues[i];
    }
  }
  startPos[0] = rowOffset;
  return this->WriteDataset(dataset, H5T_STD_I64LE, startPos, count, addedValues.data());
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::Implementation::AppendStepsRow(
  hid_t dataset, const std::vector<vtkIdType>& values, bool offset, bool trim)
{
  auto dimensions = vtkHDFUtilities::GetDimensions(dataset);
  if (dimensions.empty() || (trim && dimensions[0] == 0))
  {
    return false;
  }
  if (!trim)
  {
    ++dimensions[0];
    if (H5Dset_extent(dataset, dimensions.data()) < 0)
    {
      return false;
    }
  }
  return this->WriteOneRowDataset(dataset, values, dimensions[0] - 1, offset, trim);
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::Implementation::AddOrCreateSingleRowDataset(hid_t group, unsigned int partId,
  const std::string& name, const std::vector<vtkIdType>& values, bool offset, bool trim)
{
  vtkDebugWithObjectMacro(this->Writer, "Preparing " << name << " for partition " << partId);
  const std::string fieldSizesPrefix = std::string(PATH::FIELD_DATA_SIZES) + "/";
  if (this->SubFilesReady && this->SubfilesAreTimeSteps &&
    std::string(name).find(fieldSizesPrefix) == 0)
  {
    return this->WriteSumFieldSteps(group, name.c_str());
  }
  if (this->GetUseDistributedWriting() && group == this->StepsGroup)
  {
    return this->AddStepsRow(group, partId, name.c_str(), values, offset, trim);
  }
  // Assume that when subfiles are set, we don't need to write data unless
  // SubFilesReady is set, which means all subfiles have been written.
  if (!this->Subfiles.empty() &&
    (group != this->StepsGroup || (this->Writer->NbPieces > 1 && !this->GetSubfilesAreTimeSteps())))
  {
    if (this->GetSubFilesReady())
    {
      return this->CreateVirtualDataset(
        group, name.c_str(), H5T_STD_I64LE, static_cast<int>(values.size()));
    }
    return true;
  }

  std::vector<hsize_t> small_chunk = { SMALL_CHUNK, values.size() };
  std::vector<hsize_t> dimensions{ 1 };
  if (values.size() > 1)
  {
    dimensions.push_back(values.size());
  }
  hsize_t rowOffset = 0;
  auto dataset = this->CreateAndAllocateDataSet(
    group, name.c_str(), H5T_STD_I64LE, partId, dimensions, small_chunk, rowOffset, trim);
  if (dataset == H5I_INVALID_HID)
  {
    return false;
  }
  if (this->IsMissingPartition(partId))
  {
    // Participate in collective write without actually writing data
    dimensions[0] = 0;
    return this->WriteDataset(
      dataset, H5T_STD_I64LE, std::vector<hsize_t>(dimensions.size(), 0), dimensions, nullptr);
  }
  return this->WriteOneRowDataset(dataset, values, rowOffset, offset, trim);
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::Implementation::AddArrayToDataset(
  hid_t dataset, vtkAbstractArray* dataArray, hsize_t rowOffset, const std::vector<hsize_t>& dims)
{
  if (dataArray == nullptr)
  {
    return true;
  }

  if (dataset == -1)
  {
    return false;
  }

  hid_t source_type = vtkHDFUtilities::getH5TypeFromVtkType(dataArray->GetDataType());
  if (source_type == H5I_INVALID_HID)
  {
    return false;
  }

  const bool isStructured = !dims.empty();

  // Determine dimensions of the data to be added
  const int nComp = dataArray->GetNumberOfComponents();
  std::vector<hsize_t> addedDims;
  if (!isStructured)
  {
    const vtkIdType nTuples = dataArray->GetNumberOfTuples();
    addedDims.emplace_back(static_cast<hsize_t>(nTuples));
  }
  else
  {
    addedDims = dims;
  }
  if (nComp > 1)
  {
    addedDims.emplace_back(static_cast<hsize_t>(nComp));
  }
  const int rank = static_cast<int>(addedDims.size()) + (isStructured ? 1 : 0);

  // Debug output
  std::ostringstream addedDimsStr;
  addedDimsStr << addedDims[0];
  for (std::size_t i = 1; i < addedDims.size(); ++i)
  {
    addedDimsStr << ", " << addedDims[i];
  }
  vtkDebugWithObjectMacro(this->Writer, << "Adding dims [" << addedDimsStr.str() << "] with "
                                        << nComp << " components"
                                        << " at row " << rowOffset);

  // Retrieve current dataspace dimensions
  const auto currentDims = vtkHDFUtilities::GetDimensions(dataset);
  if (currentDims.size() != static_cast<std::size_t>(rank))
  {
    return false;
  }
  for (int i = 1; i < rank; ++i)
  {
    const int j = isStructured ? (i - 1) : i;
    if (currentDims[i] != addedDims[j])
    {
      vtkErrorWithObjectMacro(this->Writer, << "Number of dimensions or components mismatched: "
                                            << currentDims[i] << " != " << addedDims[j]);
      return false;
    }
  }

  const hsize_t rows = isStructured ? 1 : addedDims[0];
  if (rowOffset > currentDims[0] || rows > currentDims[0] - rowOffset)
  {
    return false;
  }

  std::vector<hsize_t> start(rank, 0);
  start[0] = rowOffset;
  std::vector<hsize_t> count;
  if (!isStructured)
  {
    count = addedDims;
  }
  else
  {
    count = { 1 };
    count.insert(count.end(), addedDims.begin(), addedDims.end());
  }

  if (auto sa = vtkStringArray::SafeDownCast(dataArray))
  {
    auto datatype = vtkHDFUtilities::CreateVariableLengthStringType();

    std::vector<const char*> strArray;
    strArray.resize(sa->GetNumberOfValues());
    for (vtkIdType i = 0; i < sa->GetNumberOfValues(); i++)
    {
      strArray[i] = sa->GetPointer(i)->c_str();
    }

    // NOLINTNEXTLINE(bugprone-multi-level-implicit-pointer-conversion)
    return this->WriteDataset(dataset, datatype, start, count, strArray.data());
  }
  else if (auto da = vtkDataArray::SafeDownCast(dataArray))
  {
    auto aos = da->ToAOSDataArray();
    // NOLINTNEXTLINE(bugprone-unsafe-functions)
    const void* data = dataArray->GetNumberOfValues() == 0 ? nullptr : aos->GetVoidPointer(0);
    return this->WriteDataset(dataset, source_type, start, count, data);
  }
  else
  {
    vtkErrorWithObjectMacro(this->Writer, << "Unsupported array type" << dataArray->GetClassName());
    return false;
  }
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::Implementation::AddOrCreateDataset(hid_t group, unsigned int partId,
  const std::string& name, hid_t type, vtkAbstractArray* dataArray,
  const std::vector<hsize_t>& dims)
{
  vtkDebugWithObjectMacro(this->Writer, "Preparing " << name << " for partition " << partId);
  if (!dataArray)
  {
    vtkWarningWithObjectMacro(this->Writer, "Skipping null array " << name);
    return true;
  }

  if (!this->Subfiles.empty())
  {
    if (this->GetSubFilesReady())
    {
      return this->CreateVirtualDataset(
        group, name.c_str(), type, dataArray->GetNumberOfComponents());
    }
    return true;
  }

  if (this->Writer->CurrentTimeIndex > 0 && H5Lexists(group, name.c_str(), H5P_DEFAULT) <= 0)
  {
    vtkErrorWithObjectMacro(this->Writer,
      "Cannot append array " << this->GetGroupName(group) << "/" << name
                             << ": it does not exist in the file");
    return false;
  }

  if (!dims.empty() && H5Lexists(group, name.c_str(), H5P_DEFAULT) <= 0)
  {
    // Dataset needs to be created
    return this->CreateHdfDatasetFromDataArray(group, name.c_str(), type, dataArray, dims) !=
      H5I_INVALID_HID;
  }
  std::vector<hsize_t> dimensions;
  if (dims.empty())
  {
    dimensions.push_back(dataArray->GetNumberOfTuples());
  }
  else
  {
    dimensions.push_back(1);
    dimensions.insert(dimensions.end(), dims.begin(), dims.end());
  }
  if (dataArray->GetNumberOfComponents() > 1)
  {
    dimensions.push_back(dataArray->GetNumberOfComponents());
  }
  const std::vector<hsize_t> chunkSize = {
    this->GetUseDistributedWriting() ? static_cast<hsize_t>(this->ChunkSize)
                                     : std::clamp<hsize_t>(dataArray->GetNumberOfTuples(),
                                         std::min(SMALL_CHUNK, this->ChunkSize), this->ChunkSize),
    static_cast<hsize_t>(dataArray->GetNumberOfComponents()),
  };
  hsize_t rowOffset = 0;
  auto prepared = this->CreateAndAllocateDataSet(
    group, name.c_str(), type, partId, dimensions, chunkSize, rowOffset);
  if (prepared == H5I_INVALID_HID)
  {
    return false;
  }
  if (this->IsMissingPartition(partId))
  {
    // Participate in collective write without actually writing data
    dimensions[0] = 0;
    return this->WriteDataset(
      prepared, type, std::vector<hsize_t>(dimensions.size(), 0), dimensions, nullptr);
  }
  return this->AddArrayToDataset(prepared, dataArray, rowOffset, dims);
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::Implementation::AppendTimeValue(
  hid_t group, hid_t numberOfSteps, int count, double value)
{
  if (!this->InitDynamicDataset(
        group, "Values", H5T_IEEE_F64LE, 1, { static_cast<hsize_t>(this->ChunkSize) }))
  {
    return false;
  }
  const hsize_t size = count;
  auto dataset = this->OpenDataset(group, "Values");
  if (dataset == H5I_INVALID_HID || H5Dset_extent(dataset, &size) < 0 ||
    !this->WriteDataset(dataset, H5T_NATIVE_DOUBLE, { size - 1 }, { 1 }, &value))
  {
    return false;
  }
  return H5Awrite(numberOfSteps, H5T_NATIVE_INT, &count) >= 0;
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::Implementation::WriteTimeValues(hid_t group, const std::vector<double>& values)
{
  if (!this->InitDynamicDataset(
        group, "Values", H5T_IEEE_F64LE, 1, { static_cast<hsize_t>(this->ChunkSize) }))
  {
    return false;
  }
  auto dataset = this->OpenDataset(group, "Values");
  const hsize_t size = values.size();
  return dataset != H5I_INVALID_HID && H5Dset_extent(dataset, &size) >= 0 &&
    this->WriteDataset(dataset, H5T_NATIVE_DOUBLE, { 0 }, { size }, values.data());
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::Implementation::InitDynamicDataset(hid_t group, const std::string& name,
  hid_t type, hsize_t cols, const std::vector<hsize_t>& chunkSize)
{
  std::vector<hsize_t> dims = { 0 };
  if (cols > 1)
  {
    dims.push_back(cols);
  }

  return this->InitDynamicDataset(group, name, type, dims, chunkSize);
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::Implementation::InitDynamicDataset(hid_t group, const std::string& name,
  hid_t type, const std::vector<hsize_t>& dims, const std::vector<hsize_t>& chunkSize)
{
  // When writing data externally, don't create a dynamic dataset,
  // But create a virtual one based on the subfiles on the last step or partition.
  if (!this->Subfiles.empty() && group != this->StepsGroup)
  {
    return true;
  }

  // Skip if dataset already exists
  if (H5Lexists(group, name.c_str(), H5P_DEFAULT) > 0)
  {
    return true;
  }

  if (dims.empty())
  {
    vtkErrorWithObjectMacro(this->Writer, "dims must not be empty for InitDynamicDataset");
    return false;
  }

  std::vector<hsize_t> maxDims = dims;
  maxDims[0] = H5S_UNLIMITED;

  vtkHDF::ScopedH5SHandle emptyDataspace =
    H5Screate_simple(static_cast<int>(dims.size()), dims.data(), maxDims.data());
  if (emptyDataspace == H5I_INVALID_HID)
  {
    return false;
  }

  vtkHDF::ScopedH5PHandle plist = H5Pcreate(H5P_DATASET_CREATE);
  if (plist == H5I_INVALID_HID)
  {
    return false;
  }
  H5Pset_layout(plist, H5D_CHUNKED);
  H5Pset_chunk(plist, static_cast<int>(dims.size()), chunkSize.data());
  if (this->CompressionLevel != 0)
  {
    H5Pset_deflate(plist, this->CompressionLevel);
  }

  vtkHDF::ScopedH5DHandle dataset =
    H5Dcreate(group, name.c_str(), type, emptyDataspace, H5P_DEFAULT, plist, H5P_DEFAULT);
  return dataset != H5I_INVALID_HID;
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::Implementation::CollectSubfileAttributes(hid_t group, vtkDataObject* input)
{
  return DATA::CollectSubfileAttributes(this->Subfiles, this->GetGroupName(group), input);
}

//------------------------------------------------------------------------------
vtkHDF::ScopedH5GHandle vtkHDFWriter::Implementation::GetSubfileNonNullPart(
  const std::string& path, int& type)
{
  return DATA::GetSubfileNonNullPart(this->Subfiles, path, type);
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::Implementation::CreateRepresentativeFromSubfile(
  const std::string& path, vtkSmartPointer<vtkDataObject>& representative)
{
  return DATA::CreateRepresentativeFromSubfile(this->Subfiles, path, representative);
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::Implementation::CreateArraysFromNonNullPart(hid_t group, vtkDataObject* input)
{
  return DATA::CreateArraysFromNonNullPart(group, input);
}

//------------------------------------------------------------------------------
int vtkHDFWriter::Implementation::ReadNumberOfTimeSteps(double& lastTimeValue)
{
  if (this->Root == H5I_INVALID_HID)
  {
    return 0;
  }
  return DATA::ReadNumberOfTimeSteps(this->Root, lastTimeValue);
}

//------------------------------------------------------------------------------
bool vtkHDFWriter::Implementation::UsesDistributedOffsets(const std::string& path)
{
  return DATA::UsesDistributedOffsets(this->Offsets, path, this->GetUseDistributedWriting());
}

//------------------------------------------------------------------------------
hsize_t vtkHDFWriter::Implementation::GetDistributedDatasetSize(const std::string& path)
{
  return DATA::GetDistributedDatasetSize(this->Offsets, path);
}

//------------------------------------------------------------------------------
vtkHDFWriter::Implementation::Implementation(vtkHDFWriter* writer)
  : Writer(writer)
  , File(H5I_INVALID_HID)
  , Root(H5I_INVALID_HID)
{
}

//------------------------------------------------------------------------------
vtkHDFWriter::Implementation::~Implementation() = default;

VTK_ABI_NAMESPACE_END
