// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * @namespace vtkHDFWriterImplementationData
 * @brief VTKHDF Writer helpers for partition offsets, subfile metadata, and virtual mappings.
 */
#ifndef vtkHDFWriterImplementationData_h
#define vtkHDFWriterImplementationData_h

#include "vtkHDF5ScopedHandle.h"
#include "vtkSmartPointer.h"
#include "vtkType.h"

#include <array>
#include <string>
#include <string_view>
#include <vector>

VTK_ABI_NAMESPACE_BEGIN

class vtkDataObject;
class vtkMultiProcessController;

namespace vtkHDFWriterImplementationData
{
/**
 * Store absolute file offsets for a partition in the current time step.
 * This is used to allocate HDF5 dataset sizes and collective writes.
 * This structure is common to UG and PD.
 */
struct GeometryOffset
{
  // Common to UG & PD
  vtkIdType PartOffset;
  vtkIdType PointOffset;
  vtkIdType CellOffset;
  vtkIdType PointDataOffset;
  vtkIdType CellDataOffset;

  // UG & Polyhedron specific
  vtkIdType ConnectivityOffset;
  vtkIdType FaceOffset;
  vtkIdType FaceConnectivityOffset;
  vtkIdType PolyhedronToFaceOffset;

  // PolyData specific
  std::array<vtkIdType, 4> PrimitiveCellOffsets;
  std::array<vtkIdType, 4> PrimitiveConnectivityOffsets;

  GeometryOffset& operator+=(const GeometryOffset& other);
};

struct PartitionedOffsets
{
  std::vector<vtkIdType> PartOffsets;     // offset per rank,       size = nRanks + 1
  std::vector<GeometryOffset> GeoOffsets; // absolute file offsets, size = nParts + 1
};

struct Subfile
{
  std::string Name;
  vtkHDF::ScopedH5FHandle Handle;
};
using Subfiles = std::vector<Subfile>;

enum class IndexingMode
{
  Points,
  Cells,
  Connectivity,
  FaceConnectivity,
  FaceOffsets,
  PolyhedronToFaces,
  PolyhedronOffsets,
  TreeDepths,
  Trees,
  Descriptor,
  HTGCoords,
  MetaData,
  Undefined,
};

struct SubfilePartRange
{
  hsize_t Offset = 0;
  hsize_t Count = 0;
  bool Temporal = false;
};

/**
 * Collect temporal file extents, then add the current partition offsets.
 * Return false on failure.
 */
bool CollectOffsets(hid_t group, vtkDataObject* input, vtkMultiProcessController* controller,
  bool distributed, PartitionedOffsets& offsets);

/**
 * Collect temporal offsets from the file currently open.
 * Return false on failure.
 */
bool CollectTemporalOffsets(hid_t group, GeometryOffset& offsets);

/**
 * Create placeholders for empty inputs to make sure all ranks have the same data type,
 * and synchronize point/cell/field array names on all ranks.
 * This is used to make sure that all ranks share the same structure before collective writes.
 * At least 1 rank should have a non null partition.
 */
vtkSmartPointer<vtkDataObject> CreateEmptyPartition(
  vtkSmartPointer<vtkDataObject> input, vtkMultiProcessController* controller);

/**
 * Find the lowest rank with at least one non-null partition.
 */
int GetFirstNonNullRank(vtkDataObject* input, vtkMultiProcessController* controller);

/**
 * Add schemas for point/cell arrays found in any subfile during metafile assembly.
 */
bool CollectSubfileAttributes(
  const Subfiles& subfiles, const std::string& basePath, vtkDataObject* data);

/** Return true if at least one registered subfile contains the given path. */
bool HasDataset(const Subfiles& subfiles, const std::string& path);

/**
 * Find the first non null part for the given path in all subfiles.
 */
vtkHDF::ScopedH5GHandle GetSubfileNonNullPart(
  const Subfiles& subfiles, const std::string& blockPath, int& type);

/**
 * Recover a block type, attributes, and field arrays from subfiles.
 * Null when no subfiles have the dataset.
 */
bool CreateRepresentativeFromSubfile(const Subfiles& subfiles, const std::string& blockPath,
  vtkSmartPointer<vtkDataObject>& representative);

/**
 * Initialize empty data object array structures from a base group.
 * Used to get meta information for composite subfiles when all subfiles do not have non-null
 * data.
 */
bool CreateArraysFromNonNullPart(hid_t group, vtkDataObject* data);

/**
 * Read the existing timestep count and last time value, including composite leaves.
 * Return -1 on failure.
 */
int ReadNumberOfTimeSteps(hid_t root, double& lastTimeValue);

/**
 * Return true if the current partition in the current rank is a placeholder used only for
 * collective writing.
 * This happens when a rank has more non-null partitions than others, but all write must be
 * collective. Ranks with a "missing partition" participate in collective operations but don't
 * write anything.
 */
bool IsMissingPartition(
  const PartitionedOffsets& offsets, unsigned int partId, int rank, bool distributed);

/**
 * Return true if a given path can use distributed offsets and writing. Temporary utility while
 * everything does not support distributed writing.
 */
bool UsesDistributedOffsets(
  const PartitionedOffsets& offsets, const std::string& path, bool distributed);

/**
 * Get offset value from a file-absolute partition number and path, using computed offsets from
 * the collective offset pass.
 */
hsize_t GetDatasetValueOffset(const PartitionedOffsets& offsets, std::size_t partition,
  const std::string& datasetPath, IndexingMode mode);

/**
 * Return the total number of rows for the given dataset.
 * This is computed using collected offsets from all ranks.
 */
hsize_t GetDistributedDatasetSize(
  const PartitionedOffsets& offsets, const std::string& datasetPath);

/**
 * Return the indexation mode of dataset at the given path: when the dataset adds 1 component for
 * every new time step or part, return `Single`. If we add a number of values equivalent to the
 * number of points of the dataset every step/part, return `Points`. The same goes for `Cells` and
 * `Connectivity`. This is used when creating virtual datasets from different parts, to know how
 * to interleave virtual mappings.
 */
IndexingMode GetDatasetIndexationMode(const std::string& path);

/**
 * Number of extra offset entries stored for the given partitions.
 * 1 for offset arrays, 0 for others
 */
hsize_t GetDatasetPadding(const std::string& datasetPath, IndexingMode mode, hsize_t partitions);

/** Locate the partitions belonging to a subfile timestep. */
bool GetSubfilePartRange(const Subfiles& subfiles, const std::string& basePath, std::size_t file,
  hsize_t step, SubfilePartRange& range);

/**
 * Look into subfile `subfileId` and return the number of cells in part `part`.
 * Supports UnstructuredGrid and PolyData subfiles.
 */
hsize_t GetNumberOfCellsSubfile(const Subfiles& subfiles, const std::string& basePath,
  std::size_t subfileId, hsize_t part, bool isPolyData, const std::string& groupName);

/**
 * Retrieve a single value from the 1-dimensional (usually meta-data)
 * group `name` in a given subfile `subfileId`.
 * `part` indicates the line (dimension 0) offset to read in the group.
 * `primitive` is the column offset to use when reading into a 2-D meta-data array for Poly Data.
 * Unless `primitive` is specified, assume that the array is 1-D.
 */
hsize_t GetSubfileNumberOf(const Subfiles& subfiles, const std::string& base,
  const std::string_view& qualifier, std::size_t subfileId, hsize_t part, int primitive = -1);

/**
 * Read the extent contributed by one subfile partition.
 */
hsize_t GetSubfileDatasetSize(const Subfiles& subfiles, const std::string& datasetPath,
  std::size_t file, hsize_t part, bool isPolyData, hsize_t defaultSize = 0);

/**
 * Set `totalSize` as the the sum of the subfiles dataset's size given a path to the dataset.
 * If provided, use fallbackPath's row count for missing datasets.
 * Return false on failure (dataset does not exist on every subfile). `totalSize` value should not
 * be used in this case.
 */
bool GetSubFilesDatasetSize(const Subfiles& subfiles, const std::string& datasetPath,
  const std::string& groupName, hsize_t& totalSize, const std::string& fallbackPath = "");

/**
 * Return the number of tuples for all a given number of parts in a subfile,
 * starting at offset `partOffset`
 */
hsize_t GetSubfileFieldSize(const Subfiles& subfiles, const std::string& datasetPath,
  std::size_t file, hsize_t partOffset, hsize_t parts);

/**
 * Copy the datatype from dataset in subfile
 */
vtkHDF::ScopedH5THandle GetSubfileDataType(
  const Subfiles& subfiles, const std::string& datasetPath);

struct VirtualDataset
{
  std::string Path;
  hid_t Space;
  hid_t Properties;
  int Components;
  bool IsAttribute;
  bool PadEmptyPolyhedronParts;
  bool IsPolyData;
  bool SubfilesAreTimeSteps = false;
};

struct FieldArrayRange
{
  std::size_t File = 0;
  hsize_t Offset = 0;
  hsize_t Tuples = 0;
  hsize_t Components = 0;
};

/** Read a field array's extent for one timestep in a subfile. */
bool GetSubfileFieldArrayRange(const Subfiles& subfiles, const std::string& path, std::size_t file,
  hsize_t step, FieldArrayRange& range);

/** Read field metadata from the first non-null subfile for the requested timestep. */
bool GetFieldArrayRange(
  const Subfiles& subfiles, const std::string& path, hsize_t step, FieldArrayRange& range);

/** Total field tuples after selecting one subfile per timestep. */
bool GetFieldDatasetSize(const Subfiles& subfiles, const std::string& path, hsize_t numberOfSteps,
  bool subfilesAreTimeSteps, hsize_t& size);

/**
 * Build HDF5 virtual dataset mappings from a VirtualDataset description
 */
bool BuildVirtualMappings(
  const Subfiles& subfiles, const VirtualDataset& dataset, hsize_t numberOfSteps);
}

VTK_ABI_NAMESPACE_END
#endif
