// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#include "vtkHDFWriterImplementationData.h"
#include "vtkHDFWriterImplementationPaths.h"

#include "H5public.h"
#include "vtkBitArray.h"
#include "vtkCellData.h"
#include "vtkDataSetAttributes.h"
#include "vtkFieldData.h"
#include "vtkHDFUtilities.h"
#include "vtkHyperTreeGrid.h"
#include "vtkLogger.h"
#include "vtkMultiProcessController.h"
#include "vtkPartitionedDataSet.h"
#include "vtkPointData.h"
#include "vtkPointSet.h"
#include "vtkPolyData.h"
#include "vtkSetGet.h"
#include "vtkStringArray.h"
#include "vtkType.h"
#include "vtkUnstructuredGrid.h"

#include <algorithm>
#include <cstdint>
#include <map>
#include <numeric>
#include <string_view>
#include <vector>

VTK_ABI_NAMESPACE_BEGIN
namespace PATH = vtkHDFWriterPaths;

namespace vtkHDFWriterImplementationData
{
/**
 * Collect partitioned information for the current time step, append to existing temporal data
 */
static PartitionedOffsets CollectPartitionOffsets(vtkDataObject* input,
  const GeometryOffset& temporalOffsets, vtkMultiProcessController* controller);
/**
 * Print offsets as debug info.
 */
static void PrintOffsetInformation(
  const PartitionedOffsets& offsets, vtkMultiProcessController* controller);
/**
 * Add mappings for the given subfile
 */
static bool MapSubfile(const Subfiles& subfiles, const VirtualDataset& dataset, std::size_t file,
  const SubfilePartRange& range, bool staticMesh, hsize_t& sourceOffset,
  hsize_t& destinationOffset);
/**
 * Add a virtual mapping to the HDF5 space, given size, source & dest offset
 */
static bool AddVirtualMapping(const Subfiles& subfiles, const VirtualDataset& dataset,
  std::size_t file, hsize_t sourceOffset, hsize_t destinationOffset,
  const std::vector<hsize_t>& size);

namespace
{
/**
 * Copy field array attributes from source to destination
 */
void CopyAttributeSchema(vtkFieldData* source, vtkFieldData* destination)
{
  for (int index = 0; index < source->GetNumberOfArrays(); ++index)
  {
    auto* array = source->GetAbstractArray(index);
    auto schema = vtk::TakeSmartPointer(array->NewInstance());
    schema->SetName(array->GetName());
    schema->SetNumberOfComponents(array->GetNumberOfComponents());
    // A tuple ensures the schema survives the communicator's serialization.
    schema->SetNumberOfTuples(1);
    destination->AddArray(schema);
  }
  auto* sourceAttributes = vtkDataSetAttributes::SafeDownCast(source);
  auto* destinationAttributes = vtkDataSetAttributes::SafeDownCast(destination);
  if (sourceAttributes && destinationAttributes)
  {
    std::array<int, vtkDataSetAttributes::NUM_ATTRIBUTES> indices;
    sourceAttributes->GetAttributeIndices(indices.data());
    for (int attribute = 0; attribute < vtkDataSetAttributes::NUM_ATTRIBUTES; ++attribute)
    {
      if (indices[attribute] >= 0)
      {
        destinationAttributes->SetActiveAttribute(indices[attribute], attribute);
      }
    }
  }
}
}

//------------------------------------------------------------------------------
GeometryOffset& GeometryOffset::operator+=(const GeometryOffset& other)
{
  this->PartOffset += other.PartOffset;
  this->PointOffset += other.PointOffset;
  this->CellOffset += other.CellOffset;
  this->PointDataOffset += other.PointDataOffset;
  this->CellDataOffset += other.CellDataOffset;
  this->ConnectivityOffset += other.ConnectivityOffset;
  this->FaceOffset += other.FaceOffset;
  this->FaceConnectivityOffset += other.FaceConnectivityOffset;
  this->PolyhedronToFaceOffset += other.PolyhedronToFaceOffset;
  for (std::size_t topology = 0; topology < this->PrimitiveCellOffsets.size(); ++topology)
  {
    this->PrimitiveCellOffsets[topology] += other.PrimitiveCellOffsets[topology];
    this->PrimitiveConnectivityOffsets[topology] += other.PrimitiveConnectivityOffsets[topology];
  }
  return *this;
}

//------------------------------------------------------------------------------
bool CollectOffsets(hid_t group, vtkDataObject* input, vtkMultiProcessController* controller,
  bool distributed, PartitionedOffsets& offsets)
{
  offsets = {};
  if (!distributed)
  {
    return true;
  }
  GeometryOffset temporalOffsets{};
  if (!CollectTemporalOffsets(group, temporalOffsets))
  {
    return false;
  }
  offsets = CollectPartitionOffsets(input, temporalOffsets, controller);
  return true;
}

//------------------------------------------------------------------------------
bool CollectTemporalOffsets(hid_t group, GeometryOffset& offsets)
{
  offsets = {};
  auto readRows = [](hid_t dataGroup, std::string_view name, vtkIdType& offset)
  {
    offset = 0;
    if (H5Lexists(dataGroup, std::string(name).c_str(), H5P_DEFAULT) > 0)
    {
      const auto dimensions = vtkHDFUtilities::GetDimensions(dataGroup, std::string(name).c_str());
      if (dimensions.empty())
      {
        return false;
      }
      offset = static_cast<vtkIdType>(dimensions[0]);
    }
    return true;
  };

  // Fill offsets based on the number of existing entries in the current file
  if (!readRows(group, PATH::NUMBER_OF_POINTS, offsets.PartOffset) ||
    !readRows(group, PATH::POINTS, offsets.PointOffset) ||
    !readRows(group, PATH::TYPES, offsets.CellOffset) ||
    !readRows(group, PATH::CONNECTIVITY, offsets.ConnectivityOffset) ||
    !readRows(group, PATH::FACE_CONNECTIVITY, offsets.FaceConnectivityOffset) ||
    !readRows(group, PATH::FACE_OFFSETS, offsets.FaceOffset) ||
    !readRows(group, PATH::POLYHEDRON_TO_FACES, offsets.PolyhedronToFaceOffset))
  {
    vtkLog(ERROR, "Could not find existing partitions in file while collecting temporal offsets.");
    return false;
  }

  // Offset arrays have one more entry per part
  // NOLINTNEXTLINE(bugprone-suspicious-stringview-data-usage): NUL-terminated
  if (H5Lexists(group, PATH::FACE_OFFSETS.data(), H5P_DEFAULT) > 0)
  {
    offsets.FaceOffset -= offsets.PartOffset;
  }

  // Collect polydata information
  for (std::size_t topology = 0; topology < vtkHDFUtilities::NUM_POLY_DATA_TOPOS; ++topology)
  {
    const auto& name = vtkHDFUtilities::POLY_DATA_TOPOS[topology];
    if (H5Lexists(group, name.c_str(), H5P_DEFAULT) > 0)
    {
      vtkHDF::ScopedH5GHandle primitive = H5Gopen(group, name.c_str(), H5P_DEFAULT);
      if (!readRows(primitive, "Offsets", offsets.PrimitiveCellOffsets[topology]) ||
        !readRows(primitive, "Connectivity", offsets.PrimitiveConnectivityOffsets[topology]))
      {
        return false;
      }
      offsets.PrimitiveCellOffsets[topology] -= offsets.PartOffset;
    }
  }

  // Field arrays: offsets should be identical, use the first array (if any) to get the offset
  for (int association : { vtkDataObject::POINT, vtkDataObject::CELL })
  {
    const char* name = association == vtkDataObject::POINT ? "PointData" : "CellData";
    if (H5Lexists(group, name, H5P_DEFAULT) > 0)
    {
      vtkHDF::ScopedH5GHandle dataGroup = H5Gopen(group, name, H5P_DEFAULT);
      if (dataGroup == H5I_INVALID_HID)
      {
        vtkLog(ERROR, "Could not find existing field data group " << name << " in existing file.");
        return false;
      }
      const std::map<int, hid_t> groups{ { association, dataGroup } };
      const auto arrays = vtkHDFUtilities::GetArrayNames(groups, association);
      if (!arrays.empty())
      {
        if (!readRows(dataGroup, arrays.front(),
              association == vtkDataObject::POINT ? offsets.PointDataOffset
                                                  : offsets.CellDataOffset))
        {
          return false;
        }
      }
    }
  }
  return true;
}

//------------------------------------------------------------------------------
static PartitionedOffsets CollectPartitionOffsets(vtkDataObject* input,
  const GeometryOffset& temporalOffsets, vtkMultiProcessController* controller)
{
  // Collect local partitions. vtkPointSet covers both supported types, PD and UG
  std::vector<vtkPointSet*> localPartitions;
  auto pds = vtkPartitionedDataSet::SafeDownCast(input);
  if (pds)
  {
    localPartitions.reserve(pds->GetNumberOfPartitions());
    for (unsigned int partition = 0; partition < pds->GetNumberOfPartitions(); ++partition)
    {
      if (auto ptSet = vtkPointSet::SafeDownCast(pds->GetPartitionAsDataObject(partition)))
      {
        localPartitions.emplace_back(ptSet);
      }
    }
  }
  else if (auto ptSet = vtkPointSet::SafeDownCast(input))
  {
    localPartitions.emplace_back(ptSet);
  }

  // Share number of partitions in each rank
  const int numRanks = controller->GetNumberOfProcesses();
  const vtkIdType localNumberOfPartitions = static_cast<vtkIdType>(localPartitions.size());
  std::vector<vtkIdType> numberOfPartitions(numRanks);
  controller->AllGather(&localNumberOfPartitions, numberOfPartitions.data(), 1);

  PartitionedOffsets result;
  result.PartOffsets.assign(numRanks + 1, 0);
  for (int rank = 0; rank < numRanks; ++rank)
  {
    result.PartOffsets[rank + 1] = result.PartOffsets[rank] + numberOfPartitions[rank];
  }

  // Share size attributes using the UnstructuredGridOffset structure to store sizes
  std::vector<GeometryOffset> localSizes(localNumberOfPartitions);
  for (vtkIdType partition = 0; partition < localNumberOfPartitions; ++partition)
  {
    localSizes[partition].PartOffset = 1;
    localSizes[partition].PointOffset = localPartitions[partition]->GetNumberOfPoints();
    localSizes[partition].CellOffset = localPartitions[partition]->GetNumberOfCells();
    localSizes[partition].PointDataOffset = localSizes[partition].PointOffset;
    localSizes[partition].CellDataOffset = localSizes[partition].CellOffset;

    if (auto* ug = vtkUnstructuredGrid::SafeDownCast(localPartitions[partition]))
    {
      vtkCellArray* cells = ug->GetCells();
      localSizes[partition].ConnectivityOffset = cells ? cells->GetNumberOfConnectivityIds() : 0;
      auto* faces = ug->GetOrientedPolyhedronFaces();
      auto* polyhedra = ug->GetOrientedPolyhedronFaceLocations();
      localSizes[partition].FaceOffset = faces ? faces->GetNumberOfCells() : 0;
      localSizes[partition].FaceConnectivityOffset =
        faces ? faces->GetNumberOfConnectivityIds() : 0;
      localSizes[partition].PolyhedronToFaceOffset =
        polyhedra ? polyhedra->GetNumberOfConnectivityIds() : 0;
    }
    else if (auto* pd = vtkPolyData::SafeDownCast(localPartitions[partition]))
    {
      const std::array<vtkCellArray*, 4> primitives{ pd->GetVerts(), pd->GetLines(), pd->GetPolys(),
        pd->GetStrips() };
      for (std::size_t topology = 0; topology < primitives.size(); ++topology)
      {
        localSizes[partition].PrimitiveCellOffsets[topology] =
          primitives[topology]->GetNumberOfCells();
        localSizes[partition].PrimitiveConnectivityOffsets[topology] =
          primitives[topology]->GetNumberOfConnectivityIds();
      }
    }
  }

  result.GeoOffsets.resize(result.PartOffsets.back() + 1);
  const vtkIdType recordSize = static_cast<vtkIdType>(sizeof(GeometryOffset));
  std::vector<vtkIdType> receiveLengths(numRanks);
  std::vector<vtkIdType> receiveOffsets(numRanks);
  for (int rank = 0; rank < numRanks; ++rank)
  {
    receiveLengths[rank] = recordSize * numberOfPartitions[rank];
    receiveOffsets[rank] = recordSize * result.PartOffsets[rank];
  }
  controller->GetCommunicator()->AllGatherVVoidArray(localSizes.data(), result.GeoOffsets.data(),
    recordSize * localNumberOfPartitions, receiveLengths.data(), receiveOffsets.data(),
    VTK_UNSIGNED_CHAR);

  // Add partition sizes to the temporal base
  GeometryOffset current = temporalOffsets;
  for (std::size_t partition = 0; partition + 1 < result.GeoOffsets.size(); ++partition)
  {
    const auto sizes = result.GeoOffsets[partition];
    result.GeoOffsets[partition] = current;
    current += sizes;
  }
  result.GeoOffsets.back() = current;
  PrintOffsetInformation(result, controller);
  return result;
}

static void PrintOffsetInformation(
  const PartitionedOffsets& offsets, vtkMultiProcessController* controller)
{
  if (controller && controller->GetLocalProcessId() != 0)
  {
    return;
  }
  for (std::size_t i = 0; i < offsets.PartOffsets.size(); ++i)
  {
    vtkLog(TRACE, "PartOffset[" << i << "]" << "=" << offsets.PartOffsets[i]);
  }
  for (std::size_t i = 0; i < offsets.GeoOffsets.size(); ++i)
  {
    [[maybe_unused]] const auto& o = offsets.GeoOffsets[i];
    vtkLog(TRACE,
      "GeoOffset[" << i << "]"
                   << " Part=" << o.PartOffset << " Point=" << o.PointOffset
                   << " Cell=" << o.CellOffset << " PointData=" << o.PointDataOffset
                   << " CellData=" << o.CellDataOffset << " Connectivity=" << o.ConnectivityOffset
                   << " Face=" << o.FaceOffset << " FaceConnectivity=" << o.FaceConnectivityOffset
                   << " PolyhedronToFace=" << o.PolyhedronToFaceOffset
                   << " Vertex=" << o.PrimitiveCellOffsets.at(0)
                   << " VertexConnectivity=" << o.PrimitiveConnectivityOffsets.at(0)
                   << " Lines=" << o.PrimitiveCellOffsets.at(1)
                   << " LinesConnectivity=" << o.PrimitiveConnectivityOffsets.at(1)
                   << " Polygons=" << o.PrimitiveCellOffsets.at(2)
                   << " PolygonsConnectivity=" << o.PrimitiveConnectivityOffsets.at(2)
                   << " Strips=" << o.PrimitiveCellOffsets.at(3)
                   << " StripsConnectivity=" << o.PrimitiveConnectivityOffsets.at(3));
  }
}

//------------------------------------------------------------------------------
vtkSmartPointer<vtkDataObject> CreateEmptyPartition(
  vtkSmartPointer<vtkDataObject> input, vtkMultiProcessController* controller)
{
  const int numParts = controller->GetNumberOfProcesses();
  const int localPart = controller->GetLocalProcessId();
  auto* pointSet = vtkPointSet::SafeDownCast(input);
  int nonNullPart = pointSet && pointSet->GetNumberOfPoints() > 0 ? localPart : numParts;
  int referenceRank = 0;
  controller->AllReduce(&nonNullPart, &referenceRank, 1, vtkCommunicator::MIN_OP);
  if (referenceRank == numParts)
  {
    // No parts have no null points, fall back on finding the non-nullptr part
    nonNullPart = pointSet ? localPart : numParts;
    controller->AllReduce(&nonNullPart, &referenceRank, 1, vtkCommunicator::MIN_OP);
    if (referenceRank == numParts)
    {
      // No non-null parts
      return input;
    }
  }

  int dataType = pointSet ? pointSet->GetDataObjectType() : -1;
  controller->Broadcast(&dataType, 1, referenceRank);

  // Exchange schemas with one dummy value  so it is sent properly
  vtkNew<vtkUnstructuredGrid> localSchema;
  vtkNew<vtkPoints> points;
  if (pointSet && pointSet->GetPoints())
  {
    points->SetDataType(pointSet->GetPoints()->GetDataType());
  }
  points->InsertNextPoint(0, 0, 0);
  localSchema->SetPoints(points);
  localSchema->Allocate(1);
  const vtkIdType point = 0;
  localSchema->InsertNextCell(VTK_VERTEX, 1, &point);
  if (pointSet)
  {
    CopyAttributeSchema(pointSet->GetPointData(), localSchema->GetPointData());
    CopyAttributeSchema(pointSet->GetCellData(), localSchema->GetCellData());
    CopyAttributeSchema(pointSet->GetFieldData(), localSchema->GetFieldData());
  }
  std::vector<vtkSmartPointer<vtkDataObject>> schemas;
  if (!controller->GetCommunicator()->AllGather(localSchema, schemas))
  {
    vtkLog(ERROR, "Could not synchronize point/cell/field array names");
    return nullptr;
  }

  vtkSmartPointer<vtkPointSet> partition = pointSet;
  if (!partition)
  {
    if (dataType == VTK_UNSTRUCTURED_GRID)
    {
      partition = vtkSmartPointer<vtkUnstructuredGrid>::New();
    }
    else if (dataType == VTK_POLY_DATA)
    {
      partition = vtkSmartPointer<vtkPolyData>::New();
    }
    else
    {
      return nullptr;
    }
    vtkNew<vtkPoints> emptyPoints;
    emptyPoints->SetDataType(
      vtkPointSet::SafeDownCast(schemas[referenceRank])->GetPoints()->GetDataType());
    partition->SetPoints(emptyPoints);
    // Null ranks need the representative's field schema for collective participation only.
    CopyAttributeSchema(schemas[referenceRank]->GetFieldData(), partition->GetFieldData());
    for (int index = 0; index < partition->GetFieldData()->GetNumberOfArrays(); ++index)
    {
      partition->GetFieldData()->GetAbstractArray(index)->SetNumberOfTuples(0);
    }
  }
  vtkSmartPointer<vtkPointSet> normalized = partition;
  for (int association : { vtkDataObject::POINT, vtkDataObject::CELL })
  {
    std::map<std::string, vtkSmartPointer<vtkAbstractArray>> arraysByName;
    std::map<int, std::string> activeNames;
    for (const auto& schema : schemas)
    {
      auto* attributes = schema->GetAttributes(association);
      for (int index = 0; index < attributes->GetNumberOfArrays(); ++index)
      {
        auto* array = attributes->GetAbstractArray(index);
        if (array->GetName())
        {
          arraysByName.emplace(array->GetName(), array);
          const int role = attributes->IsArrayAnAttribute(index);
          if (role >= 0)
          {
            activeNames.emplace(role, array->GetName());
          }
        }
      }
    }

    auto* source = partition->GetAttributes(association);
    bool needsNormalization =
      static_cast<std::size_t>(source->GetNumberOfArrays()) != arraysByName.size();
    int index = 0;
    for (const auto& entry : arraysByName)
    {
      const char* localName = source->GetArrayName(index++);
      needsNormalization |= !localName || entry.first != localName;
    }
    for (const auto& active : activeNames)
    {
      auto* attribute = source->GetAbstractAttribute(active.first);
      needsNormalization |=
        !attribute || !attribute->GetName() || active.second != attribute->GetName();
    }
    if (!needsNormalization)
    {
      continue;
    }
    if (normalized == partition)
    {
      normalized.TakeReference(partition->NewInstance());
      normalized->ShallowCopy(partition);
    }
    auto* destination = normalized->GetAttributes(association);
    destination->Initialize();
    const vtkIdType tuples = association == vtkDataObject::POINT ? partition->GetNumberOfPoints()
                                                                 : partition->GetNumberOfCells();
    for (const auto& entry : arraysByName)
    {
      vtkSmartPointer<vtkAbstractArray> array = source->GetAbstractArray(entry.first.c_str());
      if (!array)
      {
        array.TakeReference(entry.second->NewInstance());
        array->SetName(entry.first.c_str());
        array->SetNumberOfComponents(entry.second->GetNumberOfComponents());
        array->SetNumberOfTuples(tuples);
        if (auto* numeric = vtkDataArray::SafeDownCast(array))
        {
          numeric->Fill(0);
        }
      }
      destination->AddArray(array);
    }
    for (const auto& active : activeNames)
    {
      destination->SetActiveAttribute(active.second.c_str(), active.first);
    }
  }
  return normalized;
}

//------------------------------------------------------------------------------
int GetFirstNonNullRank(vtkDataObject* input, vtkMultiProcessController* controller)
{
  bool nonNull = input != nullptr;
  auto* partitions = vtkPartitionedDataSet::SafeDownCast(input);
  if (partitions)
  {
    nonNull = false;
    for (unsigned int part = 0; part < partitions->GetNumberOfPartitions(); ++part)
    {
      if (partitions->GetPartitionAsDataObject(part))
      {
        nonNull = true;
        break;
      }
    }
  }
  const int candidate =
    nonNull ? controller->GetLocalProcessId() : controller->GetNumberOfProcesses();
  int rank = 0;
  controller->AllReduce(&candidate, &rank, 1, vtkCommunicator::MIN_OP);
  return rank;
}

//------------------------------------------------------------------------------
bool CollectSubfileAttributes(
  const Subfiles& subfiles, const std::string& basePath, vtkDataObject* data)
{
  for (int association : { vtkDataObject::POINT, vtkDataObject::CELL })
  {
    const std::string attributePath = basePath + "/" +
      std::string(association == vtkDataObject::POINT ? PATH::POINT_DATA : PATH::CELL_DATA);
    auto* attributes = data->GetAttributes(association);
    for (const auto& file : subfiles)
    {
      if (!vtkHDFUtilities::PathExists(file.Handle, attributePath))
      {
        continue;
      }
      vtkHDF::ScopedH5GHandle sourceGroup =
        H5Gopen(file.Handle, attributePath.c_str(), H5P_DEFAULT);
      const std::map<int, hid_t> groups{ { association, sourceGroup } };
      for (const auto& name : vtkHDFUtilities::GetArrayNames(groups, association))
      {
        if (attributes->GetAbstractArray(name.c_str()))
        {
          continue;
        }
        auto array = vtk::TakeSmartPointer(
          vtkHDFUtilities::NewArrayForGroup(sourceGroup, name.c_str(), { 0, 0 }));
        if (!array)
        {
          return false;
        }
        array->SetName(name.c_str());
        attributes->AddArray(array);
        vtkHDF::ScopedH5DHandle source = H5Dopen(sourceGroup, name.c_str(), H5P_DEFAULT);
        if (H5Aexists(source, "Attribute") > 0)
        {
          std::string role;
          if (!vtkHDFUtilities::GetStringAttribute(source, "Attribute", role))
          {
            return false;
          }
          for (int attribute = 0; attribute < vtkDataSetAttributes::NUM_ATTRIBUTES; ++attribute)
          {
            if (role == vtkDataSetAttributes::GetAttributeTypeAsString(attribute))
            {
              attributes->SetActiveAttribute(name.c_str(), attribute);
              break;
            }
          }
        }
      }
    }
  }
  return true;
}

//------------------------------------------------------------------------------
bool HasDataset(const Subfiles& subfiles, const std::string& path)
{
  return std::any_of(subfiles.begin(), subfiles.end(),
    [&](const auto& file) { return vtkHDFUtilities::PathExists(file.Handle, path); });
}

//------------------------------------------------------------------------------
bool IsMissingPartition(
  const PartitionedOffsets& offsets, unsigned int partId, int rank, bool distributed)
{
  if (!distributed || offsets.PartOffsets.empty())
  {
    return false;
  }
  const vtkIdType currentRankNumParts = offsets.PartOffsets[rank + 1] - offsets.PartOffsets[rank];
  return static_cast<vtkIdType>(partId) >= currentRankNumParts;
}

//------------------------------------------------------------------------------
bool UsesDistributedOffsets(
  const PartitionedOffsets& offsets, const std::string& path, bool distributed)
{
  const auto& parts = offsets.PartOffsets;
  if (!distributed || PATH::ContainsAny(path, { PATH::STEPS }) || parts.empty() ||
    parts.back() == parts.front())
  {
    return false;
  }
  const auto mode = GetDatasetIndexationMode(path);
  return mode == IndexingMode::Points || mode == IndexingMode::Cells ||
    mode == IndexingMode::Connectivity || mode == IndexingMode::MetaData ||
    mode == IndexingMode::FaceConnectivity || mode == IndexingMode::FaceOffsets ||
    mode == IndexingMode::PolyhedronToFaces || mode == IndexingMode::PolyhedronOffsets;
}

//------------------------------------------------------------------------------
vtkHDF::ScopedH5THandle GetSubfileDataType(const Subfiles& subfiles, const std::string& datasetPath)
{
  for (const auto& subfile : subfiles)
  {
    if (vtkHDFUtilities::PathExists(subfile.Handle, datasetPath))
    {
      vtkHDF::ScopedH5DHandle source = H5Dopen(subfile.Handle, datasetPath.c_str(), H5P_DEFAULT);
      if (source == H5I_INVALID_HID)
      {
        return H5I_INVALID_HID;
      }
      return H5Dget_type(source);
    }
  }
  return H5I_INVALID_HID;
}

//------------------------------------------------------------------------------
bool GetSubfileFieldArrayRange(const Subfiles& subfiles, const std::string& path, std::size_t file,
  hsize_t step, FieldArrayRange& range)
{
  range = {};
  range.File = file;
  if (!vtkHDFUtilities::PathExists(subfiles[file].Handle, path))
  {
    return true;
  }
  const std::string name = path.substr(path.find_last_of('/') + 1);
  const std::string basePath = PATH::GetBasePath(path);
  const std::string sizesPath = basePath + "/" + std::string(PATH::STEPS) + "/" +
    std::string(PATH::FIELD_DATA_SIZES) + "/" + name;
  vtkHDF::ScopedH5DHandle source = H5Dopen(subfiles[file].Handle, path.c_str(), H5P_DEFAULT);
  const auto dimensions = vtkHDFUtilities::GetDimensions(source);
  if (dimensions.empty())
  {
    return false;
  }
  range.Tuples = dimensions[0];
  range.Components = dimensions.size() > 1 ? dimensions[1] : 1;
  if (vtkHDFUtilities::PathExists(subfiles[file].Handle, sizesPath))
  {
    const auto sizes = vtkHDFUtilities::GetDimensions(subfiles[file].Handle, sizesPath.c_str());
    if (sizes.size() != 2 || sizes[1] != 2)
    {
      return false;
    }
    if (step >= sizes[0])
    {
      range.Tuples = 0;
      range.Components = 0;
      return true;
    }
    vtkIdType tuples = 0;
    vtkIdType offset = 0;
    if (!vtkHDFUtilities::ReadMetadataValue(subfiles[file].Handle, sizesPath, step, tuples, 1) ||
      !vtkHDFUtilities::ReadMetadataValue(subfiles[file].Handle,
        basePath + "/" + std::string(PATH::STEPS) + "/" + std::string(PATH::FIELD_DATA_OFFSETS) +
          "/" + name,
        step, offset))
    {
      return false;
    }
    range.Tuples = tuples;
    range.Offset = offset;
  }
  else if (step > 0)
  {
    range.Tuples = 0;
    range.Components = 0;
  }
  return true;
}

//------------------------------------------------------------------------------
bool GetFieldArrayRange(
  const Subfiles& subfiles, const std::string& path, hsize_t step, FieldArrayRange& range)
{
  range = {};
  const std::string basePath = PATH::GetBasePath(path);
  for (std::size_t file = 0; file < subfiles.size(); ++file)
  {
    if (!vtkHDFUtilities::PathExists(subfiles[file].Handle, basePath))
    {
      continue;
    }
    vtkHDF::ScopedH5GHandle leaf = H5Gopen(subfiles[file].Handle, basePath.c_str(), H5P_DEFAULT);
    if (H5Aexists(leaf, "Type") <= 0)
    {
      continue;
    }
    SubfilePartRange parts;
    if (GetSubfilePartRange(subfiles, basePath, file, step, parts) && parts.Count == 0)
    {
      continue;
    }
    // For a given step, return the first non-null subfile containing data
    return GetSubfileFieldArrayRange(subfiles, path, file, step, range);
  }
  return true;
}

//------------------------------------------------------------------------------
bool GetFieldDatasetSize(const Subfiles& subfiles, const std::string& path, hsize_t numberOfSteps,
  bool subfilesAreTimeSteps, hsize_t& size)
{
  size = 0;
  hsize_t steps = numberOfSteps;
  if (subfilesAreTimeSteps)
  {
    steps = subfiles.size();
  }
  for (hsize_t step = 0; step < steps; ++step)
  {
    FieldArrayRange range;
    bool rangeValid;
    if (subfilesAreTimeSteps)
    {
      rangeValid = GetSubfileFieldArrayRange(subfiles, path, step, 0, range);
    }
    else
    {
      rangeValid = GetFieldArrayRange(subfiles, path, step, range);
    }
    if (!rangeValid)
    {
      return false;
    }
    size += range.Tuples;
  }
  return true;
}

//------------------------------------------------------------------------------
static bool BuildFieldVirtualMappings(
  const Subfiles& subfiles, const VirtualDataset& dataset, hsize_t numberOfSteps)
{
  hsize_t destinationOffset = 0;
  hsize_t steps = numberOfSteps;
  if (dataset.SubfilesAreTimeSteps)
  {
    steps = subfiles.size();
  }
  for (hsize_t step = 0; step < steps; ++step)
  {
    FieldArrayRange range;
    bool rangeValid;
    if (dataset.SubfilesAreTimeSteps)
    {
      rangeValid = GetSubfileFieldArrayRange(subfiles, dataset.Path, step, 0, range);
    }
    else
    {
      rangeValid = GetFieldArrayRange(subfiles, dataset.Path, step, range);
    }
    if (!rangeValid)
    {
      return false;
    }
    if (range.Tuples == 0)
    {
      continue;
    }
    std::vector<hsize_t> size{ range.Tuples };
    if (dataset.Components > 1)
    {
      size.push_back(dataset.Components);
    }
    if (!AddVirtualMapping(subfiles, dataset, range.File, range.Offset, destinationOffset, size))
    {
      return false;
    }
    destinationOffset += range.Tuples;
  }
  return true;
}

//------------------------------------------------------------------------------
bool BuildVirtualMappings(
  const Subfiles& subfiles, const VirtualDataset& dataset, hsize_t numberOfSteps)
{
  if (PATH::ContainsAny(dataset.Path, { PATH::FIELD_DATA }))
  {
    return BuildFieldVirtualMappings(subfiles, dataset, numberOfSteps);
  }
  const std::string basePath =
    PATH::GetBasePath(dataset.Path.substr(0, dataset.Path.find_last_of('/')));
  // Keep track of offsets in the destination, and in each of the source datasets.
  hsize_t mappingOffset = 0;
  std::vector<hsize_t> sourceOffsets(subfiles.size(), 0);

  // Build virtual dataset mappings from sub-files, based on time steps and parts
  for (hsize_t step = 0; step < numberOfSteps; step++)
  {
    for (hsize_t file = 0; file < subfiles.size(); file++)
    {
      SubfilePartRange range;
      if (!GetSubfilePartRange(subfiles, basePath, file, step, range))
      {
        continue;
      }

      range.Count = range.Temporal ? std::max<hsize_t>(1, range.Count) : range.Count;

      // Handle static mesh
      bool isStaticMesh = false;
      if (step > 0)
      {
        hsize_t previousPartOffset =
          GetSubfileNumberOf(subfiles, basePath, PATH::STEPS_PART_OFFSETS, file, step - 1);
        isStaticMesh = range.Offset == previousPartOffset;
      }

      if (!MapSubfile(
            subfiles, dataset, file, range, isStaticMesh, sourceOffsets[file], mappingOffset))
      {
        return false;
      }
    }
  }

  return true;
}

//------------------------------------------------------------------------------
static bool MapSubfile(const Subfiles& subfiles, const VirtualDataset& dataset, std::size_t file,
  const SubfilePartRange& range, bool staticMesh, hsize_t& sourceOffset, hsize_t& destinationOffset)
{
  if (range.Count == 0)
  {
    return true;
  }
  if (!vtkHDFUtilities::PathExists(subfiles[file].Handle, dataset.Path))
  {
    if (PATH::ContainsAny(dataset.Path, { PATH::POINT_DATA, PATH::CELL_DATA }))
    {
      // Unmapped attributes keep their zero fill and occupy the full partition extent.
      destinationOffset +=
        GetSubfileFieldSize(subfiles, dataset.Path, file, range.Offset, range.Count);
    }
    else if (dataset.Path.substr(dataset.Path.find_last_of('/') + 1) == PATH::OFFSETS ||
      (dataset.PadEmptyPolyhedronParts && !staticMesh))
    {
      destinationOffset += range.Count;
    }
    return true;
  }
  if (staticMesh && !dataset.IsAttribute)
  {
    return true;
  }
  vtkHDF::ScopedH5DHandle source =
    H5Dopen(subfiles[file].Handle, dataset.Path.c_str(), H5P_DEFAULT);
  if (source == H5I_INVALID_HID)
  {
    vtkLog(ERROR, "Could not open source dataset " << dataset.Path);
    return false;
  }
  const auto dimensions = vtkHDFUtilities::GetDimensions(source);
  if (dimensions.empty() || (dataset.Components > 1 && dimensions.size() < 2))
  {
    vtkLog(ERROR, "Invalid source dimensions for " << dataset.Path);
    return false;
  }
  for (hsize_t part = 0; part < range.Count; ++part)
  {
    std::vector<hsize_t> size{ GetSubfileDatasetSize(
      subfiles, dataset.Path, file, range.Offset + part, dataset.IsPolyData, dimensions[0]) };
    if (size[0] == 0)
    {
      continue;
    }
    if (dataset.Components > 1)
    {
      size.push_back(dimensions[1]);
    }
    if (!AddVirtualMapping(subfiles, dataset, file, sourceOffset, destinationOffset, size))
    {
      return false;
    }
    sourceOffset += size[0];
    destinationOffset += size[0];
  }
  return true;
}

//------------------------------------------------------------------------------
static bool AddVirtualMapping(const Subfiles& subfiles, const VirtualDataset& dataset,
  std::size_t file, hsize_t sourceOffset, hsize_t destinationOffset,
  const std::vector<hsize_t>& size)
{
  std::vector<hsize_t> sourceStart(size.size(), 0), destinationStart(size.size(), 0);
  sourceStart[0] = sourceOffset;
  destinationStart[0] = destinationOffset;
  if (H5Sselect_hyperslab(
        dataset.Space, H5S_SELECT_SET, destinationStart.data(), nullptr, size.data(), nullptr) < 0)
  {
    return false;
  }
  vtkHDF::ScopedH5SHandle mappedSpace =
    H5Screate_simple(static_cast<int>(size.size()), size.data(), nullptr);
  if (mappedSpace == H5I_INVALID_HID)
  {
    return false;
  }
  if (H5Sselect_hyperslab(
        mappedSpace, H5S_SELECT_SET, sourceStart.data(), nullptr, size.data(), nullptr) < 0)
  {
    return false;
  }
  return H5Pset_virtual(dataset.Properties, dataset.Space, subfiles[file].Name.c_str(),
           dataset.Path.c_str(), mappedSpace) >= 0;
}

//------------------------------------------------------------------------------
hsize_t GetDatasetPadding(const std::string& datasetPath, IndexingMode mode, hsize_t partitions)
{
  const std::string name = datasetPath.substr(datasetPath.find_last_of('/') + 1);
  // Offset arrays have 1 more value per partition
  return mode == IndexingMode::FaceOffsets || mode == IndexingMode::PolyhedronOffsets ||
      (mode == IndexingMode::Cells && name == PATH::OFFSETS)
    ? partitions
    : 0;
}

//------------------------------------------------------------------------------
hsize_t GetSubfileDatasetSize(const Subfiles& subfiles, const std::string& datasetPath,
  std::size_t file, hsize_t part, bool isPolyData, hsize_t defaultSize)
{
  const std::string groupPath = datasetPath.substr(0, datasetPath.find_last_of('/'));
  const std::string basePath = PATH::GetBasePath(groupPath);
  const std::string name = datasetPath.substr(datasetPath.find_last_of('/') + 1);
  const IndexingMode mode = GetDatasetIndexationMode(datasetPath);
  auto readCount = [&](std::string_view count)
  { return GetSubfileNumberOf(subfiles, basePath, count, file, part); };
  hsize_t size = defaultSize;
  switch (mode)
  {
    case IndexingMode::MetaData:
      return 1;
    case IndexingMode::Points:
      return readCount(PATH::NUMBER_OF_POINTS);
    case IndexingMode::Cells:
      size = GetNumberOfCellsSubfile(subfiles, basePath, file, part, isPolyData, groupPath);
      if (name == PATH::MASK)
      {
        return (size + 7) / 8;
      }
      break;
    case IndexingMode::Connectivity:
      return GetSubfileNumberOf(subfiles, groupPath, PATH::NUMBER_OF_CONNECTIVITY_IDS, file, part);
    case IndexingMode::FaceConnectivity:
      return readCount(PATH::NUMBER_OF_FACE_CONNECTIVITY_IDS);
    case IndexingMode::FaceOffsets:
      size = readCount(PATH::NUMBER_OF_FACES);
      break;
    case IndexingMode::PolyhedronToFaces:
      return readCount(PATH::NUMBER_OF_POLYHEDRON_TO_FACE_IDS);
    case IndexingMode::PolyhedronOffsets:
      size = readCount(PATH::NUMBER_OF_CELLS);
      if (size == 0)
      {
        return 0;
      }
      break;
    case IndexingMode::Trees:
      return readCount(PATH::NUMBER_OF_TREES);
    case IndexingMode::TreeDepths:
      return readCount(PATH::NUMBER_OF_DEPTHS);
    case IndexingMode::Descriptor:
      return (readCount(PATH::DESCRIPTORS_SIZE) + 7) / 8;
    case IndexingMode::HTGCoords:
    {
      std::array<unsigned int, 3> dimensions{};
      vtkHDF::ScopedH5GHandle group = H5Gopen(subfiles[file].Handle, basePath.c_str(), H5P_DEFAULT);
      vtkHDFUtilities::GetAttribute(group, "Dimensions", dimensions.size(), dimensions.data());
      if (name == PATH::XCOORDS)
      {
        return dimensions[0];
      }
      if (name == PATH::YCOORDS)
      {
        return dimensions[1];
      }
      if (name == PATH::ZCOORDS)
      {
        return dimensions[2];
      }
      return defaultSize;
    }
    default:
      vtkLog(ERROR, "Unknown indexing mode for " << datasetPath);
      return defaultSize;
  }
  return size + GetDatasetPadding(datasetPath, mode, 1);
}

//------------------------------------------------------------------------------
hsize_t GetNumberOfCellsSubfile(const Subfiles& subfiles, const std::string& basePath,
  std::size_t subfileId, hsize_t part, bool isPolyData, const std::string& groupName)
{
  if (!isPolyData)
  {
    return GetSubfileNumberOf(subfiles, basePath, PATH::NUMBER_OF_CELLS, subfileId, part);
  }

  if (isPolyData && groupName.find(PATH::CELL_DATA) != std::string::npos)
  {
    // Sum up the number of cells for each primitive type
    return std::accumulate(PATH::PRIMITIVE_TYPES.begin(), PATH::PRIMITIVE_TYPES.end(),
      vtkIdType{ 0 },
      [&subfiles, subfileId, part, basePath](vtkIdType sum, std::string_view prim)
      {
        return sum +
          GetSubfileNumberOf(subfiles, basePath,
            std::string(prim) + "/" + std::string(PATH::NUMBER_OF_CELLS), subfileId, part);
      });
  }
  else
  {
    const int topology = PATH::GetPolyDataTopology(groupName + "/");
    const std::string topologyPath =
      topology >= 0 ? basePath + "/" + vtkHDFUtilities::POLY_DATA_TOPOS[topology] : groupName;
    return GetSubfileNumberOf(subfiles, topologyPath, PATH::NUMBER_OF_CELLS, subfileId, part);
  }
}

//------------------------------------------------------------------------------
bool CreateRepresentativeFromSubfile(const Subfiles& subfiles, const std::string& blockPath,
  vtkSmartPointer<vtkDataObject>& representative)
{
  representative = nullptr;
  int type = -1;
  vtkHDF::ScopedH5GHandle part = GetSubfileNonNullPart(subfiles, blockPath, type);
  if (part == H5I_INVALID_HID)
  {
    return true;
  }
  if (type == VTK_UNSTRUCTURED_GRID)
  {
    vtkNew<vtkUnstructuredGrid> ug;
    vtkNew<vtkCellArray> cells;
    vtkNew<vtkUnsignedCharArray> types;
    // NOLINTNEXTLINE(bugprone-suspicious-stringview-data-usage): NUL-terminated
    if (H5Lexists(part, PATH::FACE_CONNECTIVITY.data(), H5P_DEFAULT) > 0)
    {
      // Init polyhedron-related arrays for dispatch
      vtkNew<vtkCellArray> faces;
      vtkNew<vtkCellArray> faceLocations;
      const vtkIdType point = 0;
      faces->InsertNextCell(1, &point);
      ug->SetPolyhedralCells(types, cells, faceLocations, faces);
    }
    else
    {
      ug->SetCells(types, cells);
    }
    representative = ug;
  }
  else if (type == VTK_POLY_DATA)
  {
    representative = vtkSmartPointer<vtkPolyData>::New();
  }
  else if (type == VTK_HYPER_TREE_GRID)
  {
    vtkNew<vtkHyperTreeGrid> htg;
    htg->Initialize();
    if (H5Lexists(part, "Mask", H5P_DEFAULT) > 0)
    {
      vtkNew<vtkBitArray> mask;
      mask->SetNumberOfTuples(1);
      htg->SetMask(mask);
    }
    int branchFactor = 0;
    vtkHDFUtilities::GetAttribute(part, "BranchFactor", 1, &branchFactor);
    htg->SetBranchFactor(branchFactor);
    int transposedRoot = 0;
    vtkHDFUtilities::GetAttribute(part, "TransposedRootIndexing", 1, &transposedRoot);
    htg->SetTransposedRootIndexing(transposedRoot);
    std::array<int, 3> dimensions;
    vtkHDFUtilities::GetAttribute(part, "Dimensions", 3, dimensions.data());
    htg->SetDimensions(dimensions.data());
    if (H5Aexists(part, "InterfaceNormalsName") > 0)
    {
      std::string name;
      vtkHDFUtilities::GetStringAttribute(part, "InterfaceInterceptsName", name);
      htg->SetInterfaceInterceptsName(name.c_str());
      vtkHDFUtilities::GetStringAttribute(part, "InterfaceNormalsName", name);
      htg->SetInterfaceNormalsName(name.c_str());
      htg->SetHasInterface(true);
    }
    representative = htg;
  }
  else
  {
    vtkLog(ERROR, "Unsupported subfile type " << type);
    return false;
  }
  if (auto* pointSet = vtkPointSet::SafeDownCast(representative))
  {
    std::vector<hsize_t> extent{ 0, 0 };
    auto coordinates =
      vtk::TakeSmartPointer(vtkHDFUtilities::NewArrayForGroup(part, "Points", extent));
    if (!coordinates)
    {
      return false;
    }
    vtkNew<vtkPoints> points;
    points->SetData(coordinates);
    pointSet->SetPoints(points);
  }
  return CreateArraysFromNonNullPart(part, representative);
}

//------------------------------------------------------------------------------
int ReadNumberOfTimeSteps(hid_t root, double& lastTimeValue)
{
  struct TimeStepInfo
  {
    int Count = -1;
    double LastTimeValue = 0.0;
  } info;
  auto readValues = [](hid_t location, const char* name, const H5O_info_t* object,
                      void* context) -> herr_t
  {
    const std::string path = "/" + std::string(name);
    const std::string suffix = "/Steps/Values";
    if (object->type != H5O_TYPE_DATASET || path.size() < suffix.size() ||
      path.compare(path.size() - suffix.size(), suffix.size(), suffix) != 0)
    {
      return 0;
    }
    vtkHDF::ScopedH5DHandle dataset = H5Dopen(location, name, H5P_DEFAULT);
    const auto dimensions = vtkHDFUtilities::GetDimensions(dataset);
    if (dimensions.size() != 1)
    {
      return -1;
    }
    auto& timeInfo = *static_cast<TimeStepInfo*>(context);
    if (dimensions[0] > 0)
    {
      auto values = vtk::TakeSmartPointer(vtkHDFUtilities::NewArrayForGroup(location, name, {}));
      if (!values)
      {
        return -1;
      }
      timeInfo.LastTimeValue = values->GetComponent(values->GetNumberOfTuples() - 1, 0);
    }
    timeInfo.Count = static_cast<int>(dimensions[0]);
    return 1;
  };

  // Iterate recursively datasets, find Steps/Values in composite leaves to get the number of steps
  if (H5Ovisit(root, H5_INDEX_NAME, H5_ITER_NATIVE, readValues, &info) != 1)
  {
    return -1;
  }
  if (info.Count > 0)
  {
    lastTimeValue = info.LastTimeValue;
  }
  return info.Count;
}

//------------------------------------------------------------------------------
bool GetSubfilePartRange(const Subfiles& subfiles, const std::string& basePath, std::size_t file,
  hsize_t step, SubfilePartRange& range)
{
  range = {};
  if (!vtkHDFUtilities::PathExists(subfiles[file].Handle, basePath))
  {
    return false;
  }
  vtkHDF::ScopedH5GHandle leaf = H5Gopen(subfiles[file].Handle, basePath.c_str(), H5P_DEFAULT);
  if (H5Lexists(leaf, "Steps", H5P_DEFAULT) > 0)
  {
    range.Temporal = true;
    vtkIdType count = 1, offset = 0;
    if (!vtkHDFUtilities::ReadMetadataValue(
          leaf, std::string(PATH::STEPS_NUMBER_OF_PARTS), step, count))
    {
      return false;
    }
    if (!vtkHDFUtilities::ReadMetadataValue(
          leaf, std::string(PATH::STEPS_PART_OFFSETS), step, offset))
    {
      return false;
    }
    range.Count = static_cast<hsize_t>(count);
    range.Offset = static_cast<hsize_t>(offset);
    return true;
  }
  if (step > 0)
  {
    return false;
  }
  for (const auto name : { PATH::NUMBER_OF_POINTS, PATH::NUMBER_OF_CELLS })
  {
    if (vtkHDFUtilities::PathExists(leaf, std::string(name)))
    {
      const auto dimensions = vtkHDFUtilities::GetDimensions(leaf, std::string(name).c_str());
      if (dimensions.empty())
      {
        return false;
      }
      range.Count = dimensions[0];
      return true;
    }
  }
  return false;
}

//------------------------------------------------------------------------------
hsize_t GetSubfileNumberOf(const Subfiles& subfiles, const std::string& base,
  const std::string_view& qualifier, std::size_t subfileId, hsize_t part, int primitive)
{
  const std::string fullPath = base + "/" + std::string(qualifier);
  vtkIdType value = 0;
  if (!vtkHDFUtilities::ReadMetadataValue(
        subfiles[subfileId].Handle, fullPath, part, value, primitive))
  {
    return 0;
  }
  return static_cast<hsize_t>(value);
}

//------------------------------------------------------------------------------
hsize_t GetSubfileFieldSize(const Subfiles& subfiles, const std::string& datasetPath,
  std::size_t file, hsize_t partOffset, hsize_t parts)
{
  const std::string basePath = PATH::GetBasePath(datasetPath);
  if (!vtkHDFUtilities::PathExists(
        subfiles[file].Handle, basePath + "/" + std::string(PATH::NUMBER_OF_POINTS)))
  {
    return 0;
  }
  int type = -1;
  vtkHDF::ScopedH5GHandle sourceGroup =
    H5Gopen(subfiles[file].Handle, basePath.c_str(), H5P_DEFAULT);
  if (!vtkHDFUtilities::ReadDataSetType(sourceGroup, type))
  {
    return 0;
  }
  hsize_t tuples = 0;
  for (hsize_t part = 0; part < parts; ++part)
  {
    tuples +=
      GetSubfileDatasetSize(subfiles, datasetPath, file, partOffset + part, type == VTK_POLY_DATA);
  }
  return tuples;
}

//------------------------------------------------------------------------------
bool GetSubFilesDatasetSize(const Subfiles& subfiles, const std::string& datasetPath,
  const std::string& groupName, hsize_t& totalSize, const std::string& fallbackPath)
{
  totalSize = 0;
  for (std::size_t file = 0; file < subfiles.size(); ++file)
  {
    const auto& fileRoot = subfiles[file].Handle;
    if (H5Lexists(fileRoot, groupName.c_str(), H5P_DEFAULT) <= 0 ||
      H5Lexists(fileRoot, datasetPath.c_str(), H5P_DEFAULT) <= 0)
    {
      if (PATH::ContainsAny(groupName, { PATH::POINT_DATA, PATH::CELL_DATA }))
      {
        const std::string pointsPath =
          PATH::GetBasePath(groupName) + "/" + std::string(PATH::NUMBER_OF_POINTS);
        if (vtkHDFUtilities::PathExists(fileRoot, pointsPath))
        {
          const auto dimensions = vtkHDFUtilities::GetDimensions(fileRoot, pointsPath.c_str());
          if (dimensions.empty())
          {
            return false;
          }
          totalSize += GetSubfileFieldSize(subfiles, datasetPath, file, 0, dimensions[0]);
        }
        continue;
      }
      if (!fallbackPath.empty() && vtkHDFUtilities::PathExists(fileRoot, fallbackPath))
      {
        const auto dimensions = vtkHDFUtilities::GetDimensions(fileRoot, fallbackPath.c_str());
        if (dimensions.empty())
        {
          return false;
        }
        totalSize += dimensions[0];
        continue;
      }
      if (PATH::ContainsAny(datasetPath, { PATH::OFFSETS }))
      {
        totalSize++; // For 0 cells, Offset is still [0]
      }
      continue;
    }
    vtkHDF::ScopedH5DHandle sourceDataset = H5Dopen(fileRoot, datasetPath.c_str(), H5P_DEFAULT);
    const auto sourceDims = vtkHDFUtilities::GetDimensions(sourceDataset);
    if (sourceDims.empty())
    {
      return false;
    }
    totalSize += sourceDims[0];
  }
  return true;
}

//------------------------------------------------------------------------------
vtkHDF::ScopedH5GHandle GetSubfileNonNullPart(
  const Subfiles& subfiles, const std::string& blockPath, int& type)
{
  vtkHDF::ScopedH5GHandle emptyPart;
  int emptyType = -1;
  for (const auto& subfile : subfiles)
  {
    vtkHDF::ScopedH5GHandle blockG = H5Gopen(subfile.Handle, blockPath.c_str(), H5P_DEFAULT);
    if (blockG == H5I_INVALID_HID)
    {
      continue;
    }

    // Look for a non-empty Type, and for vtkPointSet types, a non empty Points dataset if possible
    if (H5Aexists(blockG, "Type") > 0 && vtkHDFUtilities::ReadDataSetType(blockG, type))
    {
      if (H5Lexists(blockG, "Points", H5P_DEFAULT) > 0)
      {
        const auto dimensions = vtkHDFUtilities::GetDimensions(blockG, "Points");
        if (!dimensions.empty() && dimensions[0] == 0)
        {
          if (emptyPart == H5I_INVALID_HID)
          {
            emptyPart = std::move(blockG);
            emptyType = type;
          }
          continue;
        }
      }
      return blockG;
    }
  }

  type = emptyType;
  return emptyPart;
}

//------------------------------------------------------------------------------
hsize_t GetDatasetValueOffset(const PartitionedOffsets& offsets, std::size_t partition,
  const std::string& datasetPath, IndexingMode mode)
{
  vtkIdType offset = 0;
  const auto& geometry = offsets.GeoOffsets[partition];
  const int topology = PATH::GetPolyDataTopology(datasetPath);
  switch (mode)
  {
    case IndexingMode::Points:
      offset = PATH::ContainsAny(datasetPath, { PATH::POINT_DATA }) ? geometry.PointDataOffset
                                                                    : geometry.PointOffset;
      break;
    case IndexingMode::Cells:
    {
      offset = PATH::ContainsAny(datasetPath, { PATH::CELL_DATA }) ? geometry.CellDataOffset
                                                                   : geometry.CellOffset;
      if (topology >= 0)
      {
        offset = geometry.PrimitiveCellOffsets[topology];
      }
      break;
    }
    case IndexingMode::Connectivity:
      offset = topology >= 0 ? geometry.PrimitiveConnectivityOffsets[topology]
                             : geometry.ConnectivityOffset;
      break;
    case IndexingMode::FaceConnectivity:
      offset = geometry.FaceConnectivityOffset;
      break;
    case IndexingMode::FaceOffsets:
      offset = geometry.FaceOffset;
      break;
    case IndexingMode::PolyhedronToFaces:
      offset = geometry.PolyhedronToFaceOffset;
      break;
    case IndexingMode::PolyhedronOffsets:
      offset = geometry.CellOffset;
      break;
    case IndexingMode::MetaData:
      offset = geometry.PartOffset;
      break;
    default:
      vtkLog(ERROR,
        "Cannot get offset for " << datasetPath << " with mode " << static_cast<uint8_t>(mode)
                                 << " partition " << partition);
      return 0;
  }

  offset += GetDatasetPadding(datasetPath, mode, geometry.PartOffset);
  vtkLog(TRACE,
    "Offset for " << datasetPath << " with mode " << static_cast<uint8_t>(mode) << " partition "
                  << partition << " is " << offset);
  return static_cast<hsize_t>(offset);
}

//------------------------------------------------------------------------------
hsize_t GetDistributedDatasetSize(const PartitionedOffsets& offsets, const std::string& datasetPath)
{
  const IndexingMode indexMode = GetDatasetIndexationMode(datasetPath);
  size_t partition = offsets.PartOffsets.back() - offsets.PartOffsets.front();
  const hsize_t datasetSize = GetDatasetValueOffset(offsets, partition, datasetPath, indexMode);
  vtkLog(TRACE, "Dataset " << datasetPath << " has size: " << datasetSize);
  return datasetSize;
}

//------------------------------------------------------------------------------
IndexingMode GetDatasetIndexationMode(const std::string& path)
{
  if (PATH::ContainsAny(path,
        { PATH::NUMBER_OF_FACES, PATH::NUMBER_OF_FACE_CONNECTIVITY_IDS,
          PATH::NUMBER_OF_POLYHEDRON_TO_FACE_IDS }))
  {
    return IndexingMode::MetaData;
  }
  if (PATH::ContainsAny(path, { PATH::FACE_CONNECTIVITY }))
  {
    return IndexingMode::FaceConnectivity;
  }
  if (PATH::ContainsAny(path, { PATH::FACE_OFFSETS }))
  {
    return IndexingMode::FaceOffsets;
  }
  if (PATH::ContainsAny(path, { PATH::POLYHEDRON_TO_FACES }))
  {
    return IndexingMode::PolyhedronToFaces;
  }
  if (PATH::ContainsAny(path, { PATH::POLYHEDRON_OFFSETS }))
  {
    return IndexingMode::PolyhedronOffsets;
  }
  if (PATH::ContainsAny(path, { PATH::NUMBER_OF_CELLS_PER_TREE_DEPTH }))
  {
    return IndexingMode::TreeDepths;
  }
  if (PATH::ContainsAny(path, PATH::COUNT_VALUES) || PATH::ContainsAny(path, { PATH::FIELD_DATA }))
  {
    return IndexingMode::MetaData;
  }
  if (PATH::ContainsAny(path, { PATH::POINT_DATA, PATH::POINTS }))
  {
    return IndexingMode::Points;
  }
  if (PATH::ContainsAny(path, { PATH::CELL_DATA, PATH::OFFSETS, PATH::TYPES, PATH::MASK }))
  {
    return IndexingMode::Cells;
  }
  if (PATH::ContainsAny(path, { PATH::CONNECTIVITY }))
  {
    return IndexingMode::Connectivity;
  }
  if (PATH::ContainsAny(path, { PATH::TREE_IDS, PATH::DEPTH_PER_TREE }))
  {
    return IndexingMode::Trees;
  }
  if (PATH::ContainsAny(path, { PATH::DESCRIPTORS }))
  {
    return IndexingMode::Descriptor;
  }
  if (PATH::ContainsAny(path, { PATH::XCOORDS, PATH::YCOORDS, PATH::ZCOORDS }))
  {
    return IndexingMode::HTGCoords;
  }

  return IndexingMode::Undefined;
}

//------------------------------------------------------------------------------
bool CreateArraysFromNonNullPart(hid_t group, vtkDataObject* data)
{
  std::map<int, hid_t> attributeDataGroup;
  attributeDataGroup[vtkDataObject::POINT] = H5I_INVALID_HID;
  attributeDataGroup[vtkDataObject::CELL] = H5I_INVALID_HID;
  attributeDataGroup[vtkDataObject::FIELD] = H5I_INVALID_HID;
  std::array attributeGroupNames = { PATH::POINT_DATA, PATH::CELL_DATA, PATH::FIELD_DATA };

  for (int i = 0; i < 3; i++)
  {
    // NOLINTNEXTLINE(bugprone-suspicious-stringview-data-usage): static data is NUL-terminated
    if (H5Lexists(group, attributeGroupNames[i].data(), H5P_DEFAULT) > 0)
    {
      vtkHDF::ScopedH5GHandle pointDataGroup =
        // NOLINTNEXTLINE(bugprone-suspicious-stringview-data-usage): static data is NUL-terminated
        H5Gopen(group, attributeGroupNames[i].data(), H5P_DEFAULT);
      attributeDataGroup[i] = pointDataGroup;
      for (const std::string& name : vtkHDFUtilities::GetArrayNames(attributeDataGroup, i))
      {
        std::vector<hsize_t> extent = { 0, 0 };
        auto array = vtk::TakeSmartPointer(
          vtkHDFUtilities::NewArrayForGroup(attributeDataGroup[i], name.c_str(), extent));
        if (!array)
        {
          return false;
        }
        array->SetName(name.c_str());
        if (i == vtkDataObject::AttributeTypes::FIELD)
        {
          data->GetAttributesAsFieldData(i)->AddArray(array);
        }
        else
        {
          data->GetAttributes(i)->AddArray(array);
        }
      }
    }
  }
  return true;
}

} // namespace vtkHDFWriterImplementationData
VTK_ABI_NAMESPACE_END
