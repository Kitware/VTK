// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#ifndef vtkHDFWriterImplementationPaths_h
#define vtkHDFWriterImplementationPaths_h

#include "vtkHDFUtilities.h"
#include <initializer_list>
#include <string_view>

VTK_ABI_NAMESPACE_BEGIN
namespace vtkHDFWriterPaths
{
// VTKHDF Group & Dataset paths definitions, used to create virtual datasets properly in meta-files.

// vtkPointSet
constexpr std::string_view POINTS = "Points";
constexpr std::string_view OFFSETS = "Offsets";
constexpr std::string_view TYPES = "Types";
constexpr std::string_view CONNECTIVITY = "Connectivity";
constexpr std::string_view NUMBER_OF_POINTS = "NumberOfPoints";
constexpr std::string_view NUMBER_OF_CELLS = "NumberOfCells";
constexpr std::string_view NUMBER_OF_CONNECTIVITY_IDS = "NumberOfConnectivityIds";

// Polyhedron topology
constexpr std::string_view NUMBER_OF_FACES = "NumberOfFaces";
constexpr std::string_view NUMBER_OF_FACE_CONNECTIVITY_IDS = "NumberOfFaceConnectivityIds";
constexpr std::string_view NUMBER_OF_POLYHEDRON_TO_FACE_IDS = "NumberOfPolyhedronToFaceIds";
constexpr std::string_view FACE_OFFSETS = "FaceOffsets";
constexpr std::string_view FACE_CONNECTIVITY = "FaceConnectivity";
constexpr std::string_view POLYHEDRON_OFFSETS = "PolyhedronOffsets";
constexpr std::string_view POLYHEDRON_TO_FACES = "PolyhedronToFaces";

// vtkHyperTreeGrid
constexpr std::string_view DEPTH_PER_TREE = "DepthPerTree";
constexpr std::string_view NUMBER_OF_CELLS_PER_TREE_DEPTH = "NumberOfCellsPerTreeDepth";
constexpr std::string_view DESCRIPTORS = "Descriptors";
constexpr std::string_view TREE_IDS = "TreeIds";
constexpr std::string_view MASK = "Mask";
constexpr std::string_view NUMBER_OF_TREES = "NumberOfTrees";
constexpr std::string_view NUMBER_OF_DEPTHS = "NumberOfDepths";
constexpr std::string_view DESCRIPTORS_SIZE = "DescriptorsSize";
constexpr std::string_view XCOORDS = "XCoordinates";
constexpr std::string_view YCOORDS = "YCoordinates";
constexpr std::string_view ZCOORDS = "ZCoordinates";

constexpr std::string_view CELL_DATA = "CellData";
constexpr std::string_view POINT_DATA = "PointData";
constexpr std::string_view FIELD_DATA = "FieldData";
constexpr std::string_view ROW_DATA = "RowData";

constexpr std::string_view STEPS = "Steps";
constexpr std::string_view PART_OFFSETS = "PartOffsets";
constexpr std::string_view POINT_OFFSETS = "PointOffsets";
constexpr std::string_view CELL_OFFSETS = "CellOffsets";
constexpr std::string_view CONNECTIVITY_ID_OFFSETS = "ConnectivityIdOffsets";
constexpr std::string_view FACE_CONNECTIVITY_OFFSETS = "FaceConnectivityOffsets";
constexpr std::string_view FACE_OFFSETS_OFFSETS = "FaceOffsetsOffsets";
constexpr std::string_view POLYHEDRON_TO_FACE_ID_OFFSETS = "PolyhedronToFaceIdOffsets";
constexpr std::string_view FIELD_DATA_SIZES = "FieldDataSizes";
constexpr std::string_view FIELD_DATA_OFFSETS = "FieldDataOffsets";
constexpr std::string_view STEPS_PART_OFFSETS = "Steps/PartOffsets";
constexpr std::string_view STEPS_NUMBER_OF_PARTS = "Steps/NumberOfParts";

using namespace std::literals::string_view_literals;

constexpr std::initializer_list<std::string_view> COUNT_VALUES = {
  NUMBER_OF_POINTS,
  NUMBER_OF_CELLS,
  NUMBER_OF_CONNECTIVITY_IDS,
  NUMBER_OF_TREES,
  NUMBER_OF_DEPTHS,
  DESCRIPTORS_SIZE,
};
constexpr std::initializer_list<std::string_view> PRIMITIVE_TYPES = {
  "Strips"sv,
  "Polygons"sv,
  "Vertices"sv,
  "Lines"sv,
};

/**
 * Return true if `path` contains one of the given `subpath`.
 */
inline bool ContainsAny(const std::string& path, std::initializer_list<std::string_view> subpath)
{
  for (auto& sub : subpath)
  {
    if (path.find(sub) != std::string::npos)
    {
      return true;
    }
  }
  return false;
}

/**
 * Get base path for the dataset: either /VTKHDF/ or /VTKHDF/XXX/YYY... for composite types
 */
inline std::string GetBasePath(const std::string& fullPath)
{
  auto removePrefix = [](std::string& path, const std::string_view& suffix)
  {
    if (path.find(suffix) != std::string::npos)
    {
      path = path.substr(0, path.find(suffix) - 1);
    }
  };

  std::string basePath = fullPath;
  for (const std::string_view& suffix : vtkHDFWriterPaths::PRIMITIVE_TYPES)
  {
    removePrefix(basePath, suffix);
  }

  for (const std::string_view& suffix : { vtkHDFWriterPaths::STEPS, vtkHDFWriterPaths::CELL_DATA,
         vtkHDFWriterPaths::POINT_DATA, vtkHDFWriterPaths::FIELD_DATA })
  {
    removePrefix(basePath, suffix);
  }
  return basePath;
}

inline int GetPolyDataTopology(const std::string& path)
{
  for (std::size_t topology = 0; topology < vtkHDFUtilities::NUM_POLY_DATA_TOPOS; ++topology)
  {
    if (path.find("/" + vtkHDFUtilities::POLY_DATA_TOPOS[topology] + "/") != std::string::npos)
    {
      return static_cast<int>(topology);
    }
  }
  return -1;
}

}

VTK_ABI_NAMESPACE_END
#endif
