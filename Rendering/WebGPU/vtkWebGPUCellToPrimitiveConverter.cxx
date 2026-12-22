// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
// Hide VTK_DEPRECATED_IN_9_7_0() warnings for this class.
#define VTK_DEPRECATION_LEVEL 0

#include "vtkWebGPUCellToPrimitiveConverter.h"
#include "Private/vtkWebGPUComputeBufferInternals.h"
#include "Private/vtkWebGPUEdgeFlags.h"
#include "Private/vtkWebGPUHandle.h"
#include "Private/vtkWebGPUHelpersPrivate.h"
#include "Private/vtkWebGPUSlangInternals.h"
#include "VTKCellToGraphicsPrimitive.h"
#include "vtkABINamespace.h"
#include "vtkCellArray.h"
#include "vtkCellArrayIterator.h"
#include "vtkCellType.h"
#include "vtkDataArray.h"
#include "vtkFloatArray.h"
#include "vtkObjectFactory.h"
#include "vtkPointData.h"
#include "vtkPoints.h"
#include "vtkPolyData.h"
#include "vtkStringFormatter.h"
#include "vtkUnsignedCharArray.h"
#include "vtkWebGPUComputeBuffer.h"
#include "vtkWebGPUComputePipeline.h"

#include "vtkCellToGraphicsPrimitiveSlang.h"

#include <algorithm>
#include <unordered_map>

VTK_ABI_NAMESPACE_BEGIN

namespace
{
const std::array<std::string, vtkWebGPUCellToPrimitiveConverter::NUM_TOPOLOGY_SOURCE_TYPES>
  TopologyConversionShaderEntrypoints = { "poly_vertex_to_vertex", "poly_line_to_line",
    "cell_to_points", "polygon_to_triangle", "cell_to_points", "polygon_edges_to_lines" };

// Whether polygon_to_triangle ear-clips a cell, which it does for polygons of 5 to MAX_POLY points
// in VTKCellToGraphicsPrimitive.wgsl.
bool IsEarClipped(int topologySourceType, vtkIdType cellSize, bool triangleStrip)
{
  return topologySourceType == vtkWebGPUCellToPrimitiveConverter::TOPOLOGY_SOURCE_POLYGONS &&
    !triangleStrip && cellSize >= 5 && cellSize <= 32;
}

vtkIdType CountVisibleEdges(vtkIdType size, const vtkIdType* points, vtkUnsignedCharArray* flags)
{
  if (size < 2)
  {
    return 0;
  }
  if (!flags)
  {
    return size;
  }
  vtkIdType count = 0;
  for (vtkIdType i = 0; i < size; ++i)
  {
    count += flags->GetValue(points[i]) != 0;
  }
  return count;
}

vtkIdType GetPrimitiveCount(vtkIdType cellSize, const vtkIdType* cellPts, int representation,
  int cellType, vtkIdType primitiveSizeOffset, bool triangleStrip, vtkUnsignedCharArray* edgeFlags)
{
  if (representation == VTK_POINTS)
  {
    return cellSize;
  }
  if (triangleStrip)
  {
    return cellSize < 3 ? 0 : (representation == VTK_WIREFRAME ? 2 * cellSize - 3 : cellSize - 2);
  }
  if (representation == VTK_WIREFRAME && cellType == VTK_POLYGON)
  {
    // Only visible polygon edges occupy output connectivity slots.
    return CountVisibleEdges(cellSize, cellPts, edgeFlags);
  }
  return std::max<vtkIdType>(0, cellSize - primitiveSizeOffset);
}

// The strip flag of each cell and the edge flag of each point share the buffer at binding 8,
// whose layout is described in VTKCellToGraphicsPrimitive.wgsl. `flags` starts with a
// placeholder for the header, followed by one strip flag per cell. This completes the header so
// that the edge flags can follow. Without strips, the per-cell flags are dropped.
void EndStripFlags(std::vector<vtkTypeUInt32>& flags)
{
  if (std::all_of(flags.begin() + 1, flags.end(), [](vtkTypeUInt32 flag) { return flag == 0; }))
  {
    flags.resize(1);
  }
  flags[0] = static_cast<vtkTypeUInt32>(flags.size() - 1);
}

// `flags` must outlive the call that adds the buffer to a compute pass.
vtkSmartPointer<vtkWebGPUComputeBuffer> MakeTopologyFlagsBuffer(
  const std::vector<vtkTypeUInt32>& flags)
{
  auto buffer = vtkSmartPointer<vtkWebGPUComputeBuffer>::New();
  buffer->SetGroup(0);
  buffer->SetBinding(8);
  buffer->SetLabel("TopologyFlags");
  buffer->SetMode(vtkWebGPUComputeBuffer::BufferMode::READ_ONLY_COMPUTE_STORAGE);
  buffer->SetData(flags);
  return buffer;
}

const vtkTypeUInt32 MAX_WORKGROUPS_PER_DIM = 65535;

// Function to factor the number into three multiples
int Factorize(vtkTypeUInt32 n, std::array<vtkTypeUInt32, 3>& result)
{
  if (n > MAX_WORKGROUPS_PER_DIM)
  {
    result[0] = MAX_WORKGROUPS_PER_DIM;
  }
  else
  {
    result[0] = n;
    result[1] = 1;
    result[2] = 1;
    return 0;
  }
  if (n > (result[0] * MAX_WORKGROUPS_PER_DIM))
  {
    result[1] = MAX_WORKGROUPS_PER_DIM;
  }
  else
  {
    result[1] = std::ceil(n / static_cast<double>(result[0]));
    result[2] = 1;
    return 0;
  }
  if (n > (result[0] * result[1] * MAX_WORKGROUPS_PER_DIM))
  {
    return -1;
  }
  else
  {
    result[2] = std::ceil(n / static_cast<double>(result[0] * result[1]));
    return 0;
  }
}
}

//------------------------------------------------------------------------------
vtkStandardNewMacro(vtkWebGPUCellToPrimitiveConverter);

//------------------------------------------------------------------------------
bool vtkWebGPUCellToPrimitiveConverter::RetainRegisteredBuffer(
  vtkWebGPUComputePipeline* pipeline, vtkWebGPUComputeBuffer* computeBuffer, WGPUBuffer& output)
{
  WGPUBuffer buffer = nullptr;
  if (!pipeline->GetRegisteredBuffer(computeBuffer, buffer))
  {
    return false;
  }
  auto retained = vtkWebGPU::Buffer::Reference(buffer);
  output = retained.Release();
  return true;
}

//------------------------------------------------------------------------------
class vtkWebGPUCellToPrimitiveConverter::vtkInternals
{
  struct SurfaceCellArray
  {
    vtkSmartPointer<vtkCellArray> Polys;
    vtkSmartPointer<vtkCellArray> Strips;
    vtkSmartPointer<vtkCellArray> Cells;
    vtkTimeStamp BuildTime;
  };
  std::vector<SurfaceCellArray> SurfaceCellArrays;
  std::unordered_map<vtkCellArray*, vtkIdType> PolygonCounts;

public:
  void Resize(std::size_t size)
  {
    for (std::size_t i = size; i < this->SurfaceCellArrays.size(); ++i)
    {
      this->PolygonCounts.erase(this->SurfaceCellArrays[i].Cells);
    }
    this->SurfaceCellArrays.resize(size);
  }

  // Returns the polygons of `mesh` followed by its triangle strips. Only a mesh with strips pays
  // for a merged copy of its polygons.
  vtkCellArray* GetSurfaceCells(vtkPolyData* mesh, std::size_t index,
    vtkTimeStamp (&topologyBuildTimestamps)[NUM_TOPOLOGY_SOURCE_TYPES])
  {
    auto& entry = this->SurfaceCellArrays[index];
    auto* polys = mesh->GetPolys();
    auto* strips = mesh->GetStrips();
    if (strips->GetNumberOfCells() == 0)
    {
      if (entry.Cells)
      {
        // The strips were removed, so drop the merged copy. The polygons can be older than the
        // topology built from that copy, so their MTime alone would not trigger a rebuild.
        this->PolygonCounts.erase(entry.Cells);
        entry = SurfaceCellArray{};
        topologyBuildTimestamps[TOPOLOGY_SOURCE_POLYGONS] = vtkTimeStamp();
        topologyBuildTimestamps[TOPOLOGY_SOURCE_POLYGON_POINTS] = vtkTimeStamp();
        topologyBuildTimestamps[TOPOLOGY_SOURCE_POLYGON_EDGES] = vtkTimeStamp();
      }
      return polys;
    }
    if (entry.Polys != polys || entry.Strips != strips || polys->GetMTime() > entry.BuildTime ||
      strips->GetMTime() > entry.BuildTime)
    {
      if (!entry.Cells)
      {
        entry.Cells = vtkSmartPointer<vtkCellArray>::New();
      }
      entry.Cells->DeepCopy(polys);
      entry.Cells->Append(strips);
      entry.Polys = polys;
      entry.Strips = strips;
      this->PolygonCounts[entry.Cells] = polys->GetNumberOfCells();
      entry.BuildTime.Modified();
    }
    return entry.Cells;
  }

  vtkIdType GetPolygonCount(vtkCellArray* cells, int cellType) const
  {
    if (cellType == VTK_TRIANGLE_STRIP)
    {
      return 0;
    }
    const auto it = this->PolygonCounts.find(cells);
    return it == this->PolygonCounts.end() ? cells->GetNumberOfCells() : it->second;
  }
};

//------------------------------------------------------------------------------
vtkWebGPUCellToPrimitiveConverter::vtkWebGPUCellToPrimitiveConverter()
  : Internals(new vtkInternals())
{
}

//------------------------------------------------------------------------------
vtkWebGPUCellToPrimitiveConverter::~vtkWebGPUCellToPrimitiveConverter() = default;

//------------------------------------------------------------------------------
void vtkWebGPUCellToPrimitiveConverter::PrintSelf(ostream& os, vtkIndent indent)
{
  this->Superclass::PrintSelf(os, indent);
}

//------------------------------------------------------------------------------
void vtkWebGPUCellToPrimitiveConverter::ReleaseGraphicsResources(vtkWindow*)
{
  this->Internals->Resize(0);
  // Release topology conversion pipelines and reset their build timestamps.
  for (int i = 0; i < vtkWebGPUCellToPrimitiveConverter::NUM_TOPOLOGY_SOURCE_TYPES; ++i)
  {
    this->TopologyBuildTimestamp[i] = vtkTimeStamp();
    this->CellIdOffsets[i] = 0;
    this->CellIdOffsetsValid[i] = false;
    this->EdgeFlagsBuildState[i].clear();
    this->NumberOfPointsBuildState[i].clear();
    this->ComputePipelines[i] = nullptr;
    this->ComputePasses[i] = nullptr;
  }
}

//------------------------------------------------------------------------------
vtkIdType vtkWebGPUCellToPrimitiveConverter::GetTessellatedPrimitiveSizeOffsetForCellType(
  int cellType)
{
  switch (cellType)
  {
    case VTK_POLYGON:
    case VTK_QUAD:
    case VTK_TRIANGLE_STRIP:
      return 2;
    case VTK_TRIANGLE:
      return 0;
    case VTK_POLY_LINE:
      return 1;
    case VTK_LINE:
      return 0;
    case VTK_POLY_VERTEX:
      return 0;
    case VTK_VERTEX:
      return 0;
    default:
      return 0;
  }
}

//------------------------------------------------------------------------------
bool vtkWebGPUCellToPrimitiveConverter::GetNeedToRebuildCellToPrimitiveComputePipeline(
  vtkCellArray* cellArray, TopologySourceType topologySourceType)
{
  const vtkMTimeType built = this->TopologyBuildTimestamp[topologySourceType].GetMTime();
  return cellArray->GetMTime() > built || vtkWebGPUSlangInternals::GetRequestMTime(nullptr) > built;
}

//------------------------------------------------------------------------------
void vtkWebGPUCellToPrimitiveConverter::UpdateCellToPrimitiveComputePipelineTimestamp(
  TopologySourceType topologySourceType)
{
  this->TopologyBuildTimestamp[topologySourceType].Modified();
}

//------------------------------------------------------------------------------
const char* vtkWebGPUCellToPrimitiveConverter::GetTopologySourceTypeAsString(
  TopologySourceType topologySourceType)
{
  switch (topologySourceType)
  {
    case TOPOLOGY_SOURCE_VERTS:
      return "TOPOLOGY_SOURCE_VERTS";
    case TOPOLOGY_SOURCE_LINES:
      return "TOPOLOGY_SOURCE_LINES";
    case TOPOLOGY_SOURCE_LINE_POINTS:
      return "TOPOLOGY_SOURCE_LINE_POINTS";
    case TOPOLOGY_SOURCE_POLYGONS:
      return "TOPOLOGY_SOURCE_POLYGONS";
    case TOPOLOGY_SOURCE_POLYGON_POINTS:
      return "TOPOLOGY_SOURCE_POLYGON_POINTS";
    case TOPOLOGY_SOURCE_POLYGON_EDGES:
      return "TOPOLOGY_SOURCE_POLYGON_EDGES";
    default:
      return "";
  }
}

//------------------------------------------------------------------------------
const char* vtkWebGPUCellToPrimitiveConverter::GetCellTypeAsString(int cellType)
{
  switch (cellType)
  {
    case VTK_POLYGON:
      return "polygon";
    case VTK_QUAD:
      return "quad";
    case VTK_TRIANGLE_STRIP:
      return "triangle-strip";
    case VTK_TRIANGLE:
      return "triangle";
    case VTK_POLY_LINE:
      return "polyline";
    case VTK_LINE:
      return "line";
    case VTK_POLY_VERTEX:
      return "polyvertex";
    case VTK_VERTEX:
      return "vertex";
    default:
      return "";
  }
}

//------------------------------------------------------------------------------
const char* vtkWebGPUCellToPrimitiveConverter::GetTessellatedPrimitiveTypeAsString(
  TopologySourceType topologySourceType)
{
  switch (topologySourceType)
  {
    case TOPOLOGY_SOURCE_VERTS:
      return "point-list";
    case TOPOLOGY_SOURCE_LINES:
      return "line-list";
    case TOPOLOGY_SOURCE_LINE_POINTS:
      return "point-list";
    case TOPOLOGY_SOURCE_POLYGONS:
      return "triangle-list";
    case TOPOLOGY_SOURCE_POLYGON_POINTS:
      return "point-list";
    case TOPOLOGY_SOURCE_POLYGON_EDGES:
    default:
      return "line-list";
  }
}

//------------------------------------------------------------------------------
std::size_t vtkWebGPUCellToPrimitiveConverter::GetTessellatedPrimitiveSize(
  TopologySourceType topologySourceType)
{
  switch (topologySourceType)
  {
    case TOPOLOGY_SOURCE_VERTS:
      return 1;
    case TOPOLOGY_SOURCE_LINES:
      return 2;
    case TOPOLOGY_SOURCE_LINE_POINTS:
      return 1;
    case TOPOLOGY_SOURCE_POLYGONS:
      return 3;
    case TOPOLOGY_SOURCE_POLYGON_POINTS:
      return 1;
    case TOPOLOGY_SOURCE_POLYGON_EDGES:
    default:
      return 2;
  }
}
//------------------------------------------------------------------------------
vtkWebGPUCellToPrimitiveConverter::TopologySourceType
vtkWebGPUCellToPrimitiveConverter::GetTopologySourceTypeForCellType(
  int cellType, int representation)
{
  switch (cellType)
  {
    case VTK_POLYGON:
    case VTK_QUAD:
    case VTK_TRIANGLE_STRIP:
    case VTK_TRIANGLE:
      switch (representation)
      {
        case VTK_SURFACE:
          return TOPOLOGY_SOURCE_POLYGONS;
        case VTK_WIREFRAME:
          return TOPOLOGY_SOURCE_POLYGON_EDGES;
        case VTK_POINTS:
        default:
          return TOPOLOGY_SOURCE_POLYGON_POINTS;
      }
    case VTK_POLY_LINE:
    case VTK_LINE:
      switch (representation)
      {
        case VTK_SURFACE:
        case VTK_WIREFRAME:
          return TOPOLOGY_SOURCE_LINES;
        case VTK_POINTS:
        default:
          return TOPOLOGY_SOURCE_LINE_POINTS;
      }
    case VTK_POLY_VERTEX:
    case VTK_VERTEX:
    default:
      return TOPOLOGY_SOURCE_VERTS;
  }
}

//------------------------------------------------------------------------------
std::pair<vtkSmartPointer<vtkWebGPUComputePass>, vtkSmartPointer<vtkWebGPUComputePipeline>>
vtkWebGPUCellToPrimitiveConverter::CreateCellToPrimitiveComputePassForCellType(
  vtkSmartPointer<vtkWebGPUConfiguration> wgpuConfiguration, TopologySourceType topologySourceType)
{
  vtkSmartPointer<vtkWebGPUComputePass> pass;
  vtkSmartPointer<vtkWebGPUComputePipeline> pipeline;

  // Create compute pipeline.
  this->ComputePipelines[topologySourceType] =
    vtk::TakeSmartPointer(vtkWebGPUComputePipeline::New());
  pipeline = this->ComputePipelines[topologySourceType];
  pipeline->SetWGPUConfiguration(wgpuConfiguration);
  // Create compute pass.
  this->ComputePasses[topologySourceType] = pipeline->CreateComputePass();
  pass = this->ComputePasses[topologySourceType];
  pass->SetLabel(TopologyConversionShaderEntrypoints[topologySourceType]);
  static const vtkWebGPUSlangInternals::Program program{ vtkCellToGraphicsPrimitiveSlang,
    { "polygon_to_triangle", "poly_line_to_line", "poly_vertex_to_vertex", "polygon_edges_to_lines",
      "cell_to_points" } };
  pass->SetShaderSource(vtkWebGPUSlangInternals::GetPassSource(this, program,
    { { "VTK_MAX_WORKGROUPS_PER_DIMENSION", vtk::to_string(MAX_WORKGROUPS_PER_DIM) + "u" } },
    VTKCellToGraphicsPrimitive, vtkWebGPUSlangInternals::GetGlobalRequest(), this->SlangError,
    "CellToGraphicsPrimitive"));
  pass->SetShaderEntryPoint(::TopologyConversionShaderEntrypoints[topologySourceType]);
  return std::make_pair(pass, pipeline);
}

//------------------------------------------------------------------------------
bool vtkWebGPUCellToPrimitiveConverter::DispatchMeshesToPrimitiveComputePipeline(
  vtkWebGPUConfiguration* wgpuConfiguration, std::vector<vtkPolyData*> meshes, int representation,
  std::vector<std::pair<vtkTypeUInt32, vtkTypeUInt32>>*
    vertexOffsetAndCounts[NUM_TOPOLOGY_SOURCE_TYPES],
  std::array<WGPUBuffer*, NUM_TOPOLOGY_SOURCE_TYPES>& connectivityBuffers,
  std::array<WGPUBuffer*, NUM_TOPOLOGY_SOURCE_TYPES>& cellIdBuffers,
  std::array<WGPUBuffer*, NUM_TOPOLOGY_SOURCE_TYPES>& edgeArrayBuffers)
{
  bool buffersUpdated = false;
  std::array<int, 3> cellTypes{ VTK_POLY_VERTEX, VTK_POLY_LINE, VTK_POLYGON };
  std::vector<vtkCellArray*> cellArrayGroups[3]; // verts, lines, polys
  std::vector<vtkIdType> numberOfPoints;
  std::vector<vtkDataArray*> pointCoordinates; // per-mesh, for polygon ear clipping
  this->Internals->Resize(meshes.size());
  std::vector<vtkUnsignedCharArray*> edgeFlags;
  for (std::size_t i = 0; i < meshes.size(); ++i)
  {
    auto& mesh = meshes[i];
    cellArrayGroups[0].emplace_back(mesh->GetVerts());
    cellArrayGroups[1].emplace_back(mesh->GetLines());
    cellArrayGroups[2].emplace_back(
      this->Internals->GetSurfaceCells(mesh, i, this->TopologyBuildTimestamp));
    numberOfPoints.emplace_back(mesh->GetNumberOfPoints());
    edgeFlags.emplace_back(representation != VTK_POINTS ? vtkWebGPUGetEdgeFlags(mesh) : nullptr);
    pointCoordinates.emplace_back(mesh->GetPoints() ? mesh->GetPoints()->GetData() : nullptr);
  }
  for (int i = 0; i < 3; ++i)
  {
    const auto& cellArrays = cellArrayGroups[i];
    const int& vtkcellType = cellTypes[i];
    const auto sourceTopologyType =
      this->GetTopologySourceTypeForCellType(vtkcellType, representation);

    // point coordinates are only consumed by the polygon->triangle path; passing
    // them for other cell types is harmless (ignored unless idx is polygons).
    buffersUpdated |= this->DispatchCellArraysToPrimitiveComputePipelineWithEdgeFlags(
      wgpuConfiguration, cellArrays, representation, vtkcellType, numberOfPoints,
      vertexOffsetAndCounts[sourceTopologyType], connectivityBuffers[sourceTopologyType],
      cellIdBuffers[sourceTopologyType], edgeArrayBuffers[sourceTopologyType], pointCoordinates,
      vtkcellType == VTK_POLYGON ? edgeFlags : std::vector<vtkUnsignedCharArray*>{});
  }
  return buffersUpdated;
}

//------------------------------------------------------------------------------
bool vtkWebGPUCellToPrimitiveConverter::DispatchMeshToPrimitiveComputePipeline(
  vtkWebGPUConfiguration* wgpuConfiguration, vtkPolyData* mesh, int representation,
  const std::array<vtkTypeUInt32*, NUM_TOPOLOGY_SOURCE_TYPES>& vertexCounts,
  const std::array<WGPUBuffer*, NUM_TOPOLOGY_SOURCE_TYPES>& connectivityBuffers,
  const std::array<WGPUBuffer*, NUM_TOPOLOGY_SOURCE_TYPES>& cellIdBuffers,
  const std::array<WGPUBuffer*, NUM_TOPOLOGY_SOURCE_TYPES>& edgeArrayBuffers,
  const std::array<WGPUBuffer*, NUM_TOPOLOGY_SOURCE_TYPES>& cellIdOffsetUniformBuffers)
{
  bool buffersUpdated = false;
  vtkTypeUInt32 cellIdOffset = 0;
  this->Internals->Resize(1);
  {
    const auto idx = this->GetTopologySourceTypeForCellType(VTK_POLY_VERTEX, representation);
    buffersUpdated = this->DispatchCellArrayToPrimitiveComputePipeline(wgpuConfiguration,
      mesh ? mesh->GetVerts() : nullptr, representation, VTK_POLY_VERTEX, cellIdOffset,
      vertexCounts[idx], connectivityBuffers[idx], cellIdBuffers[idx], edgeArrayBuffers[idx],
      cellIdOffsetUniformBuffers[idx]);
    cellIdOffset += static_cast<vtkTypeUInt32>(mesh->GetNumberOfVerts());
  }
  // dispatch compute pipeline that converts polyline to lines.
  {
    const auto idx = this->GetTopologySourceTypeForCellType(VTK_POLY_LINE, representation);
    buffersUpdated |= this->DispatchCellArrayToPrimitiveComputePipeline(wgpuConfiguration,
      mesh ? mesh->GetLines() : nullptr, representation, VTK_POLY_LINE, cellIdOffset,
      vertexCounts[idx], connectivityBuffers[idx], cellIdBuffers[idx], edgeArrayBuffers[idx],
      cellIdOffsetUniformBuffers[idx]);
    cellIdOffset += static_cast<vtkTypeUInt32>(mesh->GetNumberOfLines());
  }
  // dispatch compute pipeline that converts polygon to triangles.
  {
    const auto idx = this->GetTopologySourceTypeForCellType(VTK_POLYGON, representation);
    // Supply point coordinates so polygon_to_triangle can ear-clip non-convex
    // polygons (binding 7). Connectivity indices on this single-mesh path are
    // mesh-local, so they index this mesh's point coordinates directly.
    vtkDataArray* pointCoordinates =
      (mesh && mesh->GetPoints()) ? mesh->GetPoints()->GetData() : nullptr;
    buffersUpdated |= this->DispatchCellArrayToPrimitiveComputePipelineWithEdgeFlags(
      wgpuConfiguration,
      mesh ? this->Internals->GetSurfaceCells(mesh, 0, this->TopologyBuildTimestamp) : nullptr,
      representation, VTK_POLYGON, cellIdOffset, vertexCounts[idx], connectivityBuffers[idx],
      cellIdBuffers[idx], edgeArrayBuffers[idx], cellIdOffsetUniformBuffers[idx], pointCoordinates,
      mesh && representation != VTK_POINTS ? vtkWebGPUGetEdgeFlags(mesh) : nullptr);
  }
  return buffersUpdated;
}

//------------------------------------------------------------------------------
bool vtkWebGPUCellToPrimitiveConverter::DispatchMeshToPrimitiveComputePipeline(
  vtkWebGPUConfiguration* wgpuConfiguration, vtkPolyData* mesh, int representation,
  vtkTypeUInt32* vertexCounts[NUM_TOPOLOGY_SOURCE_TYPES],
  WGPUBuffer* connectivityBuffers[NUM_TOPOLOGY_SOURCE_TYPES],
  WGPUBuffer* cellIdBuffers[NUM_TOPOLOGY_SOURCE_TYPES],
  WGPUBuffer* edgeArrayBuffers[NUM_TOPOLOGY_SOURCE_TYPES],
  WGPUBuffer* cellIdOffsetUniformBuffers[NUM_TOPOLOGY_SOURCE_TYPES])
{
  std::array<vtkTypeUInt32*, NUM_TOPOLOGY_SOURCE_TYPES> vertexCountsArr;
  std::copy_n(vertexCounts, NUM_TOPOLOGY_SOURCE_TYPES, vertexCountsArr.begin());

  // Convert WGPUBuffer* arrays to std::array<WGPUBuffer*> for the other overload
  std::array<WGPUBuffer*, NUM_TOPOLOGY_SOURCE_TYPES> connectivityBuffersArr;
  std::array<WGPUBuffer*, NUM_TOPOLOGY_SOURCE_TYPES> cellIdBuffersArr;
  std::array<WGPUBuffer*, NUM_TOPOLOGY_SOURCE_TYPES> edgeArrayBuffersArr;
  std::array<WGPUBuffer*, NUM_TOPOLOGY_SOURCE_TYPES> cellIdOffsetUniformBuffersArr;

  std::copy_n(connectivityBuffers, NUM_TOPOLOGY_SOURCE_TYPES, connectivityBuffersArr.begin());
  std::copy_n(cellIdBuffers, NUM_TOPOLOGY_SOURCE_TYPES, cellIdBuffersArr.begin());
  std::copy_n(edgeArrayBuffers, NUM_TOPOLOGY_SOURCE_TYPES, edgeArrayBuffersArr.begin());
  std::copy_n(
    cellIdOffsetUniformBuffers, NUM_TOPOLOGY_SOURCE_TYPES, cellIdOffsetUniformBuffersArr.begin());

  return this->DispatchMeshToPrimitiveComputePipeline(wgpuConfiguration, mesh, representation,
    vertexCountsArr, connectivityBuffersArr, cellIdBuffersArr, edgeArrayBuffersArr,
    cellIdOffsetUniformBuffersArr);
}

//------------------------------------------------------------------------------
bool vtkWebGPUCellToPrimitiveConverter::DispatchCellToPrimitiveComputePipeline(
  vtkWebGPUConfiguration* wgpuConfiguration, vtkCellArray* cells, int representation, int cellType,
  vtkTypeUInt32 cellIdOffset, vtkTypeUInt32* vertexCount, WGPUBuffer* connectivityBuffer,
  WGPUBuffer* cellIdBuffer, WGPUBuffer* edgeArrayBuffer, WGPUBuffer* cellIdOffsetUniformBuffer)
{
  return this->DispatchCellArrayToPrimitiveComputePipeline(wgpuConfiguration, cells, representation,
    cellType, cellIdOffset, vertexCount, connectivityBuffer, cellIdBuffer, edgeArrayBuffer,
    cellIdOffsetUniformBuffer);
}

//------------------------------------------------------------------------------
bool vtkWebGPUCellToPrimitiveConverter::DispatchCellArraysToPrimitiveComputePipeline(
  vtkWebGPUConfiguration* wgpuConfiguration, const std::vector<vtkCellArray*>& cellArrays,
  int representation, int cellType, const std::vector<vtkIdType>& numberOfPoints,
  std::vector<std::pair<vtkTypeUInt32, vtkTypeUInt32>>* vertexOffsetAndCounts,
  WGPUBuffer* connectivityBuffer, WGPUBuffer* cellIdBuffer, WGPUBuffer* edgeArrayBuffer,
  const std::vector<vtkDataArray*>& pointCoordinates)
{
  return this->DispatchCellArraysToPrimitiveComputePipelineWithEdgeFlags(wgpuConfiguration,
    cellArrays, representation, cellType, numberOfPoints, vertexOffsetAndCounts, connectivityBuffer,
    cellIdBuffer, edgeArrayBuffer, pointCoordinates, {});
}

//------------------------------------------------------------------------------
bool vtkWebGPUCellToPrimitiveConverter::GetEdgeFlagsChanged(int topologySourceType,
  const std::vector<vtkUnsignedCharArray*>& edgeFlags,
  const std::vector<vtkDataArray*>& pointCoordinates) const
{
  const auto& built = this->EdgeFlagsBuildState[topologySourceType];
  if (built.size() != edgeFlags.size())
  {
    return true;
  }
  for (std::size_t i = 0; i < built.size(); ++i)
  {
    if ((edgeFlags[i] ? edgeFlags[i]->GetMTime() : 0) != built[i].FlagsTime)
    {
      return true;
    }
    auto* points = i < pointCoordinates.size() ? pointCoordinates[i] : nullptr;
    if (built[i].FollowsPoints && (points ? points->GetMTime() : 0) != built[i].PointsTime)
    {
      return true;
    }
  }
  return false;
}

//------------------------------------------------------------------------------
std::vector<vtkWebGPUCellToPrimitiveConverter::EdgeFlagsSource>
vtkWebGPUCellToPrimitiveConverter::GetEdgeFlagsSources(
  const std::vector<vtkUnsignedCharArray*>& edgeFlags,
  const std::vector<vtkDataArray*>& pointCoordinates, const std::vector<bool>& followsPoints)
{
  std::vector<EdgeFlagsSource> sources(edgeFlags.size());
  for (std::size_t i = 0; i < edgeFlags.size(); ++i)
  {
    auto* points = i < pointCoordinates.size() ? pointCoordinates[i] : nullptr;
    sources[i].FlagsTime = edgeFlags[i] ? edgeFlags[i]->GetMTime() : 0;
    sources[i].FollowsPoints = followsPoints[i];
    sources[i].PointsTime = followsPoints[i] && points ? points->GetMTime() : 0;
  }
  return sources;
}

//------------------------------------------------------------------------------
bool vtkWebGPUCellToPrimitiveConverter::DispatchCellArraysToPrimitiveComputePipelineWithEdgeFlags(
  vtkWebGPUConfiguration* wgpuConfiguration, const std::vector<vtkCellArray*>& cellArrays,
  int representation, int cellType, const std::vector<vtkIdType>& numberOfPoints,
  std::vector<std::pair<vtkTypeUInt32, vtkTypeUInt32>>* vertexOffsetAndCounts,
  WGPUBuffer* connectivityBuffer, WGPUBuffer* cellIdBuffer, WGPUBuffer* edgeArrayBuffer,
  const std::vector<vtkDataArray*>& pointCoordinates,
  const std::vector<vtkUnsignedCharArray*>& edgeFlags)
{
  vtkLogScopeFunction(TRACE);
  if (cellArrays.empty())
  {
    return false;
  }
  if (wgpuConfiguration == nullptr)
  {
    vtkErrorMacro(<< "WGPUConfiguration is null!");
    return false;
  }
  if (connectivityBuffer == nullptr)
  {
    vtkErrorMacro(<< "connectivityBuffer is null!");
    return false;
  }
  if (cellIdBuffer == nullptr)
  {
    vtkErrorMacro(<< "cellIdBuffer is null!");
    return false;
  }
  if (vertexOffsetAndCounts == nullptr)
  {
    vtkErrorMacro(<< "vertexOffsetAndCounts is null!");
  }
  const auto& batchSize = cellArrays.size();
  if (vertexOffsetAndCounts->size() != batchSize)
  {
    vtkErrorMacro(<< "size of vertexOffsetAndCounts must equal batch size " << batchSize);
    return false;
  }
  const auto idx = this->GetTopologySourceTypeForCellType(cellType, representation);
  vtkIdType totalNumberOfCells = 0;
  const bool hasEdgeFlags = std::any_of(
    edgeFlags.begin(), edgeFlags.end(), [](vtkUnsignedCharArray* flags) { return flags; });
  std::vector<bool> followsPoints(edgeFlags.size(), false);
  bool needToRebuild = this->GetEdgeFlagsChanged(idx, edgeFlags, pointCoordinates) ||
    numberOfPoints != this->NumberOfPointsBuildState[idx];
  vtkIdType fixedCellSize = 0, lastHomogenousCellSize = 0;
  bool hasHomogeneousCellSize = true;
  vtkIdType totalNumberOfIndices = 0;
  for (std::size_t i = 0; i < cellArrays.size(); ++i)
  {
    const auto& cellArray = cellArrays[i];
    fixedCellSize = cellArray->IsHomogeneous();
    if (fixedCellSize == 0)
    {
      // empty cell array
      continue;
    }
    totalNumberOfCells += cellArray->GetNumberOfCells();
    needToRebuild |= (this->GetNeedToRebuildCellToPrimitiveComputePipeline(cellArray, idx));
    if (i > 0)
    {
      hasHomogeneousCellSize &= (lastHomogenousCellSize == fixedCellSize);
    }
    auto* ids = cellArray->GetConnectivityArray();
    totalNumberOfIndices += ids->GetDataSize();
    lastHomogenousCellSize = fixedCellSize;
  }
  if (totalNumberOfCells == 0)
  {
    // Nothing depends on the edge flags or the points anymore. A later dispatch rebuilds.
    this->EdgeFlagsBuildState[idx].clear();
    this->NumberOfPointsBuildState[idx].clear();
    bool changed = false;
    for (auto& count : *vertexOffsetAndCounts)
    {
      changed |= count.second != 0;
      count = { 0, 0 };
    }
    return changed;
  }
  if (!needToRebuild)
  {
    return false;
  }
  const char* cellTypeAsString = this->GetCellTypeAsString(cellType);
  const char* primitiveTypeAsString = this->GetTessellatedPrimitiveTypeAsString(idx);
  const auto primitiveSize = this->GetTessellatedPrimitiveSize(idx);
  if (hasHomogeneousCellSize && !hasEdgeFlags &&
    (primitiveSize == static_cast<std::size_t>(fixedCellSize)))
  {
    // Clear existing buffers
    if (cellIdBuffer)
    {
      *cellIdBuffer = nullptr;
    }
    if (edgeArrayBuffer)
    {
      *edgeArrayBuffer = nullptr;
    }
    auto label = std::string("Connectivity-") + primitiveTypeAsString;
    WGPUBufferDescriptor descriptor = WGPU_BUFFER_DESCRIPTOR_INIT;
    descriptor.label = vtkWebGPUMakeStringView(label);
    descriptor.mappedAtCreation = false;
    descriptor.nextInChain = nullptr;
    descriptor.usage = WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst;
    descriptor.size = totalNumberOfIndices * sizeof(vtkTypeUInt32);
    *connectivityBuffer = wgpuConfiguration->CreateBuffer(descriptor);
    vtkIdType pointOffset = 0;
    std::vector<vtkTypeUInt32> idsToUpload;
    idsToUpload.reserve(totalNumberOfCells * primitiveSize);
    for (std::size_t i = 0; i < batchSize; ++i)
    {
      auto& cellArray = cellArrays[i];
      auto* connectivityArray = cellArray->GetConnectivityArray();
#if defined(VTK_USE_64BIT_IDS)
      if (connectivityArray->GetNumberOfValues() > static_cast<vtkIdType>(VTK_TYPE_UINT32_MAX))
      {
        vtkErrorMacro(
          << "Number of connectivity ids exceeds maximum possible unsigned 32-bit integer.");
        continue;
      }
#endif
      vtkTypeUInt32 arraySize = static_cast<vtkTypeUInt32>(connectivityArray->GetNumberOfValues());
      auto& [vertexOffset, vertexCount] = (*vertexOffsetAndCounts)[i];
      vertexCount = arraySize;
      vertexOffset = static_cast<vtkTypeUInt32>(idsToUpload.size());
#if defined(VTK_USE_64BIT_IDS)
      if (pointOffset > static_cast<vtkIdType>(VTK_TYPE_UINT32_MAX))
      {
        // pointOffset will be cast to a smaller type. warn once about it.
        static bool warnOnce = false;
        if (!warnOnce)
        {
          warnOnce = true;
          vtkWarningMacro(<< "pointOffset exceeds maximum possible unsigned 32-bit integer. Please "
                             "split your dataset into more number of blocks.");
        }
      }
#endif
      const auto pointOffsetU32 = static_cast<vtkTypeUInt32>(pointOffset);
      auto ids = vtk::DataArrayValueRange(connectivityArray);
      for (auto value : ids)
      {
        idsToUpload.emplace_back(value + pointOffsetU32);
      }
      pointOffset += numberOfPoints[i];
    }
    wgpuConfiguration->WriteBuffer(*connectivityBuffer, 0, idsToUpload.data(),
      static_cast<unsigned long>(idsToUpload.size() * sizeof(vtkTypeUInt32)), "Write connectivity");
  }
  else
  {
    // extra workgroups are fine to have.
    int nRequiredWorkGroups = std::ceil(totalNumberOfCells / 64.0);
    std::array<vtkTypeUInt32, 3> nWorkGroupsPerDimension = { 1, 1, 1 };
    if (::Factorize(nRequiredWorkGroups, nWorkGroupsPerDimension) == -1)
    {
      vtkErrorMacro(<< "Number of cellArray is too large to fit in available workgroups");
      return false;
    }
    vtkDebugMacro(<< "Dispatch " << cellTypeAsString
                  << " with workgroups=" << nWorkGroupsPerDimension[0] << 'x'
                  << nWorkGroupsPerDimension[1] << 'x' << nWorkGroupsPerDimension[2]);
    const auto primitiveSizeOffset = this->GetTessellatedPrimitiveSizeOffsetForCellType(cellType);
    std::vector<vtkTypeUInt32> primitiveCounts;
    std::vector<vtkTypeUInt32> topologyFlags{ 0 };
    std::vector<vtkTypeUInt32> idsToUpload;
    std::vector<vtkTypeUInt32> offsetsToUpload{ 0 };
    vtkTypeUInt32 numberOfPrimitives = 0;
    vtkIdType pointOffset = 0;
    for (std::size_t i = 0; i < batchSize; ++i)
    {
      auto& cellArray = cellArrays[i];
      auto& [vertexOffset, vertexCount] = (*vertexOffsetAndCounts)[i];
      vertexOffset = numberOfPrimitives * static_cast<vtkTypeUInt32>(primitiveSize);
#if defined(VTK_USE_64BIT_IDS)
      if (pointOffset > static_cast<vtkIdType>(VTK_TYPE_UINT32_MAX))
      {
        // pointOffset will be cast to a smaller type. warn once about it.
        static bool warnOnce = false;
        if (!warnOnce)
        {
          warnOnce = true;
          vtkWarningMacro(<< "pointOffset exceeds maximum possible unsigned 32-bit integer. Please "
                             "split your dataset into more number of blocks.");
        }
      }
#endif
      const auto applyPointOffset = [offset = static_cast<vtkTypeUInt32>(pointOffset)](
                                      vtkIdType pointId) -> vtkTypeUInt32
      { return pointId + offset; };
      const auto polygonCount = this->Internals->GetPolygonCount(cellArray, cellType);
      auto cellIterator = vtk::TakeSmartPointer(cellArray->NewIterator());
      for (cellIterator->GoToFirstCell(); !cellIterator->IsDoneWithTraversal();
           cellIterator->GoToNextCell())
      {
        const vtkIdType* cellPts = nullptr;
        vtkIdType cellSize;
        cellIterator->GetCurrentCell(cellSize, cellPts);
        std::transform(
          cellPts, cellPts + cellSize, std::back_inserter(idsToUpload), applyPointOffset);
        offsetsToUpload.emplace_back(offsetsToUpload.back() + cellSize);
        primitiveCounts.emplace_back(numberOfPrimitives);
        const bool triangleStrip = cellIterator->GetCurrentCellId() >= polygonCount;
        topologyFlags.emplace_back(triangleStrip ? 1u : 0u);
        auto* flags = i < edgeFlags.size() ? edgeFlags[i] : nullptr;
        numberOfPrimitives += GetPrimitiveCount(
          cellSize, cellPts, representation, cellType, primitiveSizeOffset, triangleStrip, flags);
        if (flags && !followsPoints[i] && ::IsEarClipped(idx, cellSize, triangleStrip))
        {
          followsPoints[i] = true;
        }
      } // end for cell
      vertexCount = numberOfPrimitives * static_cast<vtkTypeUInt32>(primitiveSize) - vertexOffset;
      pointOffset += numberOfPoints[i];
    } // end for element in batch
    primitiveCounts.emplace_back(numberOfPrimitives);
    if (numberOfPrimitives == 0)
    {
      this->EdgeFlagsBuildState[idx] =
        GetEdgeFlagsSources(edgeFlags, pointCoordinates, followsPoints);
      this->NumberOfPointsBuildState[idx] = numberOfPoints;
      this->UpdateCellToPrimitiveComputePipelineTimestamp(idx);
      return true;
    }
    ::EndStripFlags(topologyFlags);
    if (hasEdgeFlags)
    {
      for (std::size_t i = 0; i < batchSize; ++i)
      {
        for (vtkIdType point = 0; point < numberOfPoints[i]; ++point)
        {
          // A mesh without the attribute shows all of its edges.
          topologyFlags.push_back(
            edgeFlags[i] ? (edgeFlags[i]->GetValue(point) != 0 ? 1u : 0u) : 1u);
        }
      }
    }
    auto topologyFlagsBuffer = ::MakeTopologyFlagsBuffer(topologyFlags);
    // create input buffer for connectivity ids
    vtkNew<vtkWebGPUComputeBuffer> inputConnectivityBuffer;
    inputConnectivityBuffer->SetGroup(0);
    inputConnectivityBuffer->SetBinding(0);
    inputConnectivityBuffer->SetLabel(std::string("InputConnectivity-") + cellTypeAsString);
    inputConnectivityBuffer->SetMode(vtkWebGPUComputeBuffer::BufferMode::READ_ONLY_COMPUTE_STORAGE);
    inputConnectivityBuffer->SetData(idsToUpload);

    // create input buffer for offsets
    vtkNew<vtkWebGPUComputeBuffer> offsetsBuffer;
    offsetsBuffer->SetGroup(0);
    offsetsBuffer->SetBinding(1);
    offsetsBuffer->SetLabel(std::string("Offsets") + cellTypeAsString);
    offsetsBuffer->SetMode(vtkWebGPUComputeBuffer::BufferMode::READ_ONLY_COMPUTE_STORAGE);
    offsetsBuffer->SetData(offsetsToUpload);

    // create input buffer for primitive offsets
    vtkNew<vtkWebGPUComputeBuffer> primitiveCountsBuffer;
    primitiveCountsBuffer->SetGroup(0);
    primitiveCountsBuffer->SetBinding(2);
    primitiveCountsBuffer->SetLabel(std::string("PrimitiveCounts") + primitiveTypeAsString);
    primitiveCountsBuffer->SetMode(vtkWebGPUComputeBuffer::BufferMode::READ_ONLY_COMPUTE_STORAGE);
    primitiveCountsBuffer->SetData(primitiveCounts);
    primitiveCountsBuffer->SetDataType(vtkWebGPUComputeBuffer::BufferDataType::STD_VECTOR);

    std::vector<vtkTypeUInt32> uniformData = { static_cast<unsigned int>(0) };
    vtkNew<vtkWebGPUComputeBuffer> cellIfOffsetUniformComputeBuffer;
    cellIfOffsetUniformComputeBuffer->SetGroup(0);
    cellIfOffsetUniformComputeBuffer->SetBinding(3);
    cellIfOffsetUniformComputeBuffer->SetMode(vtkWebGPUComputeBuffer::BufferMode::UNIFORM_BUFFER);
    cellIfOffsetUniformComputeBuffer->SetData(uniformData);
    cellIfOffsetUniformComputeBuffer->SetLabel(std::string("CellIdOffsets-") + cellTypeAsString);
    cellIfOffsetUniformComputeBuffer->SetDataType(
      vtkWebGPUComputeBuffer::BufferDataType::STD_VECTOR);

    vtkNew<vtkWebGPUComputeBuffer> outputConnectivityBuffer;
    outputConnectivityBuffer->SetGroup(0);
    outputConnectivityBuffer->SetBinding(4);
    outputConnectivityBuffer->SetLabel(std::string("OutputConnectivity") + primitiveTypeAsString);
    outputConnectivityBuffer->SetMode(
      vtkWebGPUComputeBuffer::BufferMode::READ_WRITE_MAP_COMPUTE_STORAGE);
    outputConnectivityBuffer->SetByteSize(
      numberOfPrimitives * primitiveSize * sizeof(vtkTypeUInt32));

    vtkNew<vtkWebGPUComputeBuffer> outputCellIdBuffer;
    outputCellIdBuffer->SetGroup(0);
    outputCellIdBuffer->SetBinding(5);
    outputCellIdBuffer->SetLabel(std::string("OutputCellId") + primitiveTypeAsString);
    outputCellIdBuffer->SetMode(vtkWebGPUComputeBuffer::BufferMode::READ_WRITE_MAP_COMPUTE_STORAGE);
    outputCellIdBuffer->SetByteSize(numberOfPrimitives * sizeof(vtkTypeUInt32));

    // handle optional edge visibility.
    // this lets fragment shader hide internal edges of a polygon
    // when edge visibility is turned on.
    vtkNew<vtkWebGPUComputeBuffer> edgeArrayComputeBuffer;
    edgeArrayComputeBuffer->SetGroup(0);
    edgeArrayComputeBuffer->SetBinding(6);
    edgeArrayComputeBuffer->SetLabel(std::string("EdgeArray-") + primitiveTypeAsString);
    edgeArrayComputeBuffer->SetMode(vtkWebGPUComputeBuffer::BufferMode::READ_WRITE_COMPUTE_STORAGE);
    if (primitiveSize == 3)
    {
      edgeArrayComputeBuffer->SetByteSize(numberOfPrimitives * sizeof(vtkTypeUInt32));
    }
    else
    {
      // placeholder must be aligned to 32-bit boundary
      edgeArrayComputeBuffer->SetByteSize(sizeof(vtkTypeUInt32));
    }

    const bool isPolygonToTriangle = (idx == TOPOLOGY_SOURCE_POLYGONS);
    vtkNew<vtkWebGPUComputeBuffer> pointCoordinatesBuffer;
    pointCoordinatesBuffer->SetGroup(0);
    pointCoordinatesBuffer->SetBinding(7);
    pointCoordinatesBuffer->SetLabel(std::string("PointCoordinates-") + primitiveTypeAsString);
    pointCoordinatesBuffer->SetMode(vtkWebGPUComputeBuffer::BufferMode::READ_ONLY_COMPUTE_STORAGE);
    static const std::vector<float> placeholderCoordsMulti = { 0.0f };
    // concatenatedCoordinates must outlive the dispatch at the end of this scope.
    vtkNew<vtkFloatArray> concatenatedCoordinates;
    if (isPolygonToTriangle && pointCoordinates.size() == cellArrays.size())
    {
      concatenatedCoordinates->SetNumberOfComponents(3);
      vtkIdType totalPoints = 0;
      for (std::size_t i = 0; i < batchSize; ++i)
      {
        totalPoints += numberOfPoints[i];
      }
      concatenatedCoordinates->SetNumberOfTuples(totalPoints);
      vtkIdType writeTuple = 0;
      double xyz[3] = { 0.0, 0.0, 0.0 };
      for (std::size_t i = 0; i < batchSize; ++i)
      {
        vtkDataArray* coords = pointCoordinates[i];
        const vtkIdType n = numberOfPoints[i];
        for (vtkIdType p = 0; p < n; ++p)
        {
          // tolerate a coordinate array shorter than numberOfPoints (defensive)
          if (coords != nullptr && p < coords->GetNumberOfTuples())
          {
            coords->GetTuple(p, xyz);
          }
          else
          {
            xyz[0] = xyz[1] = xyz[2] = 0.0;
          }
          concatenatedCoordinates->SetTuple3(writeTuple++, static_cast<float>(xyz[0]),
            static_cast<float>(xyz[1]), static_cast<float>(xyz[2]));
        }
      }
      pointCoordinatesBuffer->SetData(concatenatedCoordinates.GetPointer());
      pointCoordinatesBuffer->SetDataType(vtkWebGPUComputeBuffer::BufferDataType::DATA_ARRAY);
    }
    else
    {
      pointCoordinatesBuffer->SetData(placeholderCoordsMulti);
      pointCoordinatesBuffer->SetDataType(vtkWebGPUComputeBuffer::BufferDataType::STD_VECTOR);
    }

    // obtain a compute pass for cell type.
    vtkSmartPointer<vtkWebGPUComputePass> pass;
    vtkSmartPointer<vtkWebGPUComputePipeline> pipeline;
    std::tie(pass, pipeline) =
      this->CreateCellToPrimitiveComputePassForCellType(wgpuConfiguration, idx);
    if (!(pass || pipeline))
    {
      vtkErrorMacro(<< "Failed to create a compute pass/pipeline to convert " << cellTypeAsString
                    << "->" << primitiveTypeAsString);
      return false;
    }

    // add buffers one by one to the compute pass.
    pass->AddBuffer(inputConnectivityBuffer);
    pass->AddBuffer(offsetsBuffer);
    pass->AddBuffer(primitiveCountsBuffer);
    pass->AddBuffer(cellIfOffsetUniformComputeBuffer); // not used at all.
    pass->AddBuffer(outputConnectivityBuffer);         // not used in cpu
    pass->AddBuffer(outputCellIdBuffer);               // not used in cpu
    pass->AddBuffer(edgeArrayComputeBuffer);           // not used in cpu
    pass->AddBuffer(pointCoordinatesBuffer);           // binding 7, point coordinates
    pass->AddBuffer(topologyFlagsBuffer);              // binding 8, strip and edge flags
    // the topology and edge_array buffers are populated by compute pipeline and their contents
    // read in the graphics pipeline within the vertex and fragment shaders
    // keep reference to the output of compute pipeline, reuse it in the vertex, fragment shaders.
    if (!RetainRegisteredBuffer(pipeline, outputConnectivityBuffer, *connectivityBuffer))
    {
      vtkErrorMacro(<< "Failed to get registered buffer for output connectivity.");
    }
    if (!RetainRegisteredBuffer(pipeline, outputCellIdBuffer, *cellIdBuffer))
    {
      vtkErrorMacro(<< "Failed to get registered buffer for output cell ids.");
    }
    // do the same for the edge array buffer only when output primitives are triangles.
    if (edgeArrayBuffer)
    {
      if (primitiveSize == 3)
      {
        if (!RetainRegisteredBuffer(pipeline, edgeArrayComputeBuffer, *edgeArrayBuffer))
        {
          vtkErrorMacro(<< "edgeArray compute buffer for " << primitiveTypeAsString
                        << " is not registered!");
        }
      }
      else
      {
        *edgeArrayBuffer = nullptr;
      }
    }
    // dispatch
    pass->SetWorkgroups(
      nWorkGroupsPerDimension[0], nWorkGroupsPerDimension[1], nWorkGroupsPerDimension[2]);
    pass->Dispatch();
  }

  this->EdgeFlagsBuildState[idx] = GetEdgeFlagsSources(edgeFlags, pointCoordinates, followsPoints);
  this->NumberOfPointsBuildState[idx] = numberOfPoints;
  // update build timestamp
  this->UpdateCellToPrimitiveComputePipelineTimestamp(idx);

  return true;
}

//------------------------------------------------------------------------------
bool vtkWebGPUCellToPrimitiveConverter::DispatchCellArrayToPrimitiveComputePipeline(
  vtkWebGPUConfiguration* wgpuConfiguration, vtkCellArray* cellArray, int representation,
  int cellType, vtkTypeUInt32 cellIdOffset, vtkTypeUInt32* vertexCount,
  WGPUBuffer* connectivityBuffer, WGPUBuffer* cellIdBuffer, WGPUBuffer* edgeArrayBuffer,
  WGPUBuffer* cellIdOffsetUniformBuffer, vtkDataArray* pointCoordinates)
{
  return this->DispatchCellArrayToPrimitiveComputePipelineWithEdgeFlags(wgpuConfiguration,
    cellArray, representation, cellType, cellIdOffset, vertexCount, connectivityBuffer,
    cellIdBuffer, edgeArrayBuffer, cellIdOffsetUniformBuffer, pointCoordinates, nullptr);
}

//------------------------------------------------------------------------------
bool vtkWebGPUCellToPrimitiveConverter::DispatchCellArrayToPrimitiveComputePipelineWithEdgeFlags(
  vtkWebGPUConfiguration* wgpuConfiguration, vtkCellArray* cellArray, int representation,
  int cellType, vtkTypeUInt32 cellIdOffset, vtkTypeUInt32* vertexCount,
  WGPUBuffer* connectivityBuffer, WGPUBuffer* cellIdBuffer, WGPUBuffer* edgeArrayBuffer,
  WGPUBuffer* cellIdOffsetUniformBuffer, vtkDataArray* pointCoordinates,
  vtkUnsignedCharArray* edgeFlags)
{
  if (wgpuConfiguration == nullptr)
  {
    vtkErrorMacro(<< "WGPUConfiguration is null!");
    return false;
  }
  if (vertexCount == nullptr)
  {
    vtkErrorMacro(<< "vertexCount is null!");
    return false;
  }
  if (connectivityBuffer == nullptr)
  {
    vtkErrorMacro(<< "connectivityBuffer is null!");
    return false;
  }
  if (cellIdBuffer == nullptr)
  {
    vtkErrorMacro(<< "cellIdBuffer is null!");
    return false;
  }
  if (cellIdOffsetUniformBuffer == nullptr)
  {
    vtkErrorMacro(<< "cellIdOffsetUniformBuffer is null!");
    return false;
  }

  const auto idx = this->GetTopologySourceTypeForCellType(cellType, representation);

  if (!cellArray || cellArray->GetNumberOfCells() == 0)
  {
    this->EdgeFlagsBuildState[idx].clear();
    *vertexCount = 0;
    return false;
  }
  const std::vector<vtkUnsignedCharArray*> edgeFlagsList{ edgeFlags };
  const std::vector<vtkDataArray*> pointCoordinatesList{ pointCoordinates };
  std::vector<bool> followsPoints{ false };
  if (!this->GetNeedToRebuildCellToPrimitiveComputePipeline(cellArray, idx) &&
    !this->GetEdgeFlagsChanged(idx, edgeFlagsList, pointCoordinatesList) &&
    this->CellIdOffsetsValid[idx] && this->CellIdOffsets[idx] == cellIdOffset)
  {
    return false;
  }

  const vtkIdType fixedCellSize = cellArray->IsHomogeneous();
  const bool convertedTo32Bit = fixedCellSize > 0 ? cellArray->ConvertToFixedSize32BitStorage()
                                                  : cellArray->ConvertTo32BitStorage();
  if (!convertedTo32Bit)
  {
    vtkErrorMacro(<< "Failed to convert cell array storage to 32-bit");
    return false;
  }
  const char* cellTypeAsString = this->GetCellTypeAsString(cellType);
  const char* primitiveTypeAsString = this->GetTessellatedPrimitiveTypeAsString(idx);
  const auto primitiveSize = this->GetTessellatedPrimitiveSize(idx);
  if (!edgeFlags && primitiveSize == static_cast<std::size_t>(fixedCellSize))
  {
    auto* ids = cellArray->GetConnectivityArray();

    *vertexCount = ids->GetNumberOfValues();

    if (cellIdBuffer)
    {
      *cellIdBuffer = nullptr;
    }
    if (edgeArrayBuffer)
    {
      *edgeArrayBuffer = nullptr;
    }

    auto label = std::string("Connectivity-") + primitiveTypeAsString + "@" +
      cellArray->GetObjectDescription();
    WGPUBufferUsage usage = WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst;
    if (idx == TOPOLOGY_SOURCE_POLYGONS)
    {
      usage |= WGPUBufferUsage_Index;
    }
    *connectivityBuffer = wgpuConfiguration->CreateBuffer(
      ids->GetDataSize() * ids->GetDataTypeSize(), usage, false, label.c_str());

    label = std::string("CellIdOffsetUniform-") + primitiveTypeAsString + "@" +
      cellArray->GetObjectDescription();
    *cellIdOffsetUniformBuffer = wgpuConfiguration->CreateBuffer(sizeof(vtkTypeUInt32),
      WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst, false, label.c_str());

    vtkWebGPUComputeBufferInternals::UploadFromDataArray(
      wgpuConfiguration, *connectivityBuffer, ids, "Write connectivity");

    wgpuConfiguration->WriteBuffer(
      *cellIdOffsetUniformBuffer, 0, &cellIdOffset, sizeof(vtkTypeUInt32), "Write cellIdOffset");
  }
  else
  {
    // extra workgroups are fine to have.
    int nRequiredWorkGroups = std::ceil(cellArray->GetNumberOfCells() / 64.0);
    std::array<vtkTypeUInt32, 3> nWorkGroupsPerDimension = { 1, 1, 1 };
    if (::Factorize(nRequiredWorkGroups, nWorkGroupsPerDimension) == -1)
    {
      vtkErrorMacro(<< "Number of cellArray is too large to fit in available workgroups");
      return false;
    }
    vtkDebugMacro(<< "Dispatch " << cellTypeAsString
                  << " with workgroups=" << nWorkGroupsPerDimension[0] << 'x'
                  << nWorkGroupsPerDimension[1] << 'x' << nWorkGroupsPerDimension[2]);

    const vtkIdType primitiveSizeOffset =
      this->GetTessellatedPrimitiveSizeOffsetForCellType(cellType);
    vtkTypeUInt32 numberOfPrimitives = 0;
    std::vector<vtkTypeUInt32> primitiveCounts;
    std::vector<vtkTypeUInt32> topologyFlags{ 0 };
    const auto polygonCount = this->Internals->GetPolygonCount(cellArray, cellType);
    auto cellIterator = vtk::TakeSmartPointer(cellArray->NewIterator());
    for (cellIterator->GoToFirstCell(); !cellIterator->IsDoneWithTraversal();
         cellIterator->GoToNextCell())
    {
      const vtkIdType* cellPts = nullptr;
      vtkIdType cellSize;
      cellIterator->GetCurrentCell(cellSize, cellPts);
      primitiveCounts.emplace_back(numberOfPrimitives);
      const bool triangleStrip = cellIterator->GetCurrentCellId() >= polygonCount;
      topologyFlags.emplace_back(triangleStrip ? 1u : 0u);
      numberOfPrimitives += GetPrimitiveCount(
        cellSize, cellPts, representation, cellType, primitiveSizeOffset, triangleStrip, edgeFlags);
      if (edgeFlags && !followsPoints[0] && ::IsEarClipped(idx, cellSize, triangleStrip))
      {
        followsPoints[0] = true;
      }
    }
    primitiveCounts.emplace_back(numberOfPrimitives);
    if (numberOfPrimitives == 0)
    {
      *vertexCount = 0;
      this->EdgeFlagsBuildState[idx] =
        GetEdgeFlagsSources(edgeFlagsList, pointCoordinatesList, followsPoints);
      this->UpdateCellToPrimitiveComputePipelineTimestamp(idx);
      return true;
    }
    ::EndStripFlags(topologyFlags);
    if (edgeFlags)
    {
      for (vtkIdType point = 0; point < edgeFlags->GetNumberOfTuples(); ++point)
      {
        topologyFlags.push_back(edgeFlags->GetValue(point) != 0 ? 1u : 0u);
      }
    }
    auto topologyFlagsBuffer = ::MakeTopologyFlagsBuffer(topologyFlags);
    // create input buffer for connectivity ids
    vtkNew<vtkWebGPUComputeBuffer> inputConnectivityBuffer;
    inputConnectivityBuffer->SetGroup(0);
    inputConnectivityBuffer->SetBinding(0);
    inputConnectivityBuffer->SetLabel(std::string("InputConnectivity-") + cellTypeAsString + "@" +
      cellArray->GetObjectDescription());
    inputConnectivityBuffer->SetMode(vtkWebGPUComputeBuffer::BufferMode::READ_ONLY_COMPUTE_STORAGE);
    inputConnectivityBuffer->SetData(cellArray->GetConnectivityArray());
    inputConnectivityBuffer->SetDataType(vtkWebGPUComputeBuffer::BufferDataType::DATA_ARRAY);

    // create input buffer for offsets
    vtkNew<vtkWebGPUComputeBuffer> offsetsBuffer;
    offsetsBuffer->SetGroup(0);
    offsetsBuffer->SetBinding(1);
    offsetsBuffer->SetLabel(
      std::string("Offsets-") + cellTypeAsString + "-" + cellArray->GetObjectDescription());
    offsetsBuffer->SetMode(vtkWebGPUComputeBuffer::BufferMode::READ_ONLY_COMPUTE_STORAGE);
    offsetsBuffer->SetData(cellArray->GetOffsetsArray());
    offsetsBuffer->SetDataType(vtkWebGPUComputeBuffer::BufferDataType::DATA_ARRAY);

    // create input buffer for primitive offsets
    vtkNew<vtkWebGPUComputeBuffer> primitiveCountsBuffer;
    primitiveCountsBuffer->SetGroup(0);
    primitiveCountsBuffer->SetBinding(2);
    primitiveCountsBuffer->SetLabel(std::string("PrimitiveCounts-") + primitiveTypeAsString + "@" +
      cellArray->GetObjectDescription());
    primitiveCountsBuffer->SetMode(vtkWebGPUComputeBuffer::BufferMode::READ_ONLY_COMPUTE_STORAGE);
    primitiveCountsBuffer->SetData(primitiveCounts);
    primitiveCountsBuffer->SetDataType(vtkWebGPUComputeBuffer::BufferDataType::STD_VECTOR);

    std::vector<vtkTypeUInt32> uniformData = { static_cast<unsigned int>(cellIdOffset) };
    vtkNew<vtkWebGPUComputeBuffer> cellIfOffsetUniformComputeBuffer;
    cellIfOffsetUniformComputeBuffer->SetGroup(0);
    cellIfOffsetUniformComputeBuffer->SetBinding(3);
    cellIfOffsetUniformComputeBuffer->SetMode(vtkWebGPUComputeBuffer::BufferMode::UNIFORM_BUFFER);
    cellIfOffsetUniformComputeBuffer->SetData(uniformData);
    cellIfOffsetUniformComputeBuffer->SetLabel(
      std::string("CellIdOffsets-") + cellTypeAsString + "-" + cellArray->GetObjectDescription());
    cellIfOffsetUniformComputeBuffer->SetDataType(
      vtkWebGPUComputeBuffer::BufferDataType::STD_VECTOR);

    vtkNew<vtkWebGPUComputeBuffer> outputConnectivityBuffer;
    outputConnectivityBuffer->SetGroup(0);
    outputConnectivityBuffer->SetBinding(4);
    outputConnectivityBuffer->SetLabel(std::string("OutputConnectivity-") + primitiveTypeAsString +
      "@" + cellArray->GetObjectDescription());
    outputConnectivityBuffer->SetMode(
      vtkWebGPUComputeBuffer::BufferMode::READ_WRITE_MAP_COMPUTE_STORAGE);
    outputConnectivityBuffer->SetByteSize(
      numberOfPrimitives * primitiveSize * sizeof(vtkTypeUInt32));

    vtkNew<vtkWebGPUComputeBuffer> outputCellIdBuffer;
    outputCellIdBuffer->SetGroup(0);
    outputCellIdBuffer->SetBinding(5);
    outputCellIdBuffer->SetLabel(std::string("OutputCellId-") + primitiveTypeAsString + "@" +
      cellArray->GetObjectDescription());
    outputCellIdBuffer->SetMode(vtkWebGPUComputeBuffer::BufferMode::READ_WRITE_MAP_COMPUTE_STORAGE);
    outputCellIdBuffer->SetByteSize(numberOfPrimitives * sizeof(vtkTypeUInt32));

    // handle optional edge visibility.
    // this lets fragment shader hide internal edges of a polygon
    // when edge visibility is turned on.
    vtkNew<vtkWebGPUComputeBuffer> edgeArrayComputeBuffer;
    edgeArrayComputeBuffer->SetGroup(0);
    edgeArrayComputeBuffer->SetBinding(6);
    edgeArrayComputeBuffer->SetLabel(
      std::string("EdgeArray-") + primitiveTypeAsString + "@" + cellArray->GetObjectDescription());
    edgeArrayComputeBuffer->SetMode(vtkWebGPUComputeBuffer::BufferMode::READ_WRITE_COMPUTE_STORAGE);
    if (primitiveSize == 3)
    {
      edgeArrayComputeBuffer->SetByteSize(numberOfPrimitives * sizeof(vtkTypeUInt32));
    }
    else
    {
      // placeholder must be aligned to 32-bit boundary
      edgeArrayComputeBuffer->SetByteSize(sizeof(vtkTypeUInt32));
    }

    // The polygon_to_triangle entry point ear-clips non-convex polygons and so
    // needs point coordinates (binding 7). Other entry points do not declare
    // this binding. The bind group layout is derived from the buffers added to
    // the pass, so we always add a binding-7 buffer here to match the shader
    // module; a 1-float placeholder is bound when coordinates are unavailable
    // (polygons of size <= 4 never dereference it).
    const bool isPolygonToTriangle = (idx == TOPOLOGY_SOURCE_POLYGONS);
    vtkNew<vtkWebGPUComputeBuffer> pointCoordinatesBuffer;
    pointCoordinatesBuffer->SetGroup(0);
    pointCoordinatesBuffer->SetBinding(7);
    pointCoordinatesBuffer->SetLabel(std::string("PointCoordinates-") + primitiveTypeAsString +
      "@" + cellArray->GetObjectDescription());
    pointCoordinatesBuffer->SetMode(vtkWebGPUComputeBuffer::BufferMode::READ_ONLY_COMPUTE_STORAGE);
    // The WGSL shader declares point_coordinates as array<f32> (4 bytes per
    // element). vtkPoints stores coordinates as doubles by default, so we must
    // convert to float before upload; uploading doubles raw would cause the
    // shader to misinterpret every 8-byte double as two 4-byte floats.
    // This local array must outlive pass->Dispatch() below.
    vtkNew<vtkFloatArray> floatCoords;
    static const std::vector<float> placeholderCoords = { 0.0f };
    if (isPolygonToTriangle && pointCoordinates != nullptr)
    {
      auto* alreadyFloat = vtkFloatArray::SafeDownCast(pointCoordinates);
      if (alreadyFloat)
      {
        pointCoordinatesBuffer->SetData(alreadyFloat);
      }
      else
      {
        const vtkIdType nTuples = pointCoordinates->GetNumberOfTuples();
        floatCoords->SetNumberOfComponents(3);
        floatCoords->SetNumberOfTuples(nTuples);
        double xyz[3] = { 0.0, 0.0, 0.0 };
        for (vtkIdType p = 0; p < nTuples; ++p)
        {
          pointCoordinates->GetTuple(p, xyz);
          floatCoords->SetTuple3(
            p, static_cast<float>(xyz[0]), static_cast<float>(xyz[1]), static_cast<float>(xyz[2]));
        }
        pointCoordinatesBuffer->SetData(floatCoords.GetPointer());
      }
      pointCoordinatesBuffer->SetDataType(vtkWebGPUComputeBuffer::BufferDataType::DATA_ARRAY);
    }
    else
    {
      pointCoordinatesBuffer->SetData(placeholderCoords);
      pointCoordinatesBuffer->SetDataType(vtkWebGPUComputeBuffer::BufferDataType::STD_VECTOR);
    }

    // obtain a compute pass for cell type.
    vtkSmartPointer<vtkWebGPUComputePass> pass;
    vtkSmartPointer<vtkWebGPUComputePipeline> pipeline;
    std::tie(pass, pipeline) =
      this->CreateCellToPrimitiveComputePassForCellType(wgpuConfiguration, idx);
    if (!(pass || pipeline))
    {
      vtkErrorMacro(<< "Failed to create a compute pass/pipeline to convert " << cellTypeAsString
                    << "->" << primitiveTypeAsString);
      return false;
    }

    // add buffers one by one to the compute pass.
    pass->AddBuffer(inputConnectivityBuffer);
    pass->AddBuffer(offsetsBuffer);
    pass->AddBuffer(primitiveCountsBuffer);
    pass->AddBuffer(cellIfOffsetUniformComputeBuffer);
    pass->AddBuffer(outputConnectivityBuffer); // not used in cpu
    pass->AddBuffer(outputCellIdBuffer);       // not used in cpu
    pass->AddBuffer(edgeArrayComputeBuffer);   // not used in cpu
    pass->AddBuffer(pointCoordinatesBuffer);   // binding 7, polygon_to_triangle only
    pass->AddBuffer(topologyFlagsBuffer);      // binding 8, strip and edge flags
    // the topology and edge_array buffers are populated by compute pipeline and their contents
    // read in the graphics pipeline within the vertex and fragment shaders
    // keep reference to the output of compute pipeline, reuse it in the vertex, fragment shaders.
    if (RetainRegisteredBuffer(pipeline, outputConnectivityBuffer, *connectivityBuffer))
    {
      *vertexCount = static_cast<vtkTypeUInt32>(numberOfPrimitives * primitiveSize);
    }
    else
    {
      *vertexCount = 0;
    }
    RetainRegisteredBuffer(pipeline, outputCellIdBuffer, *cellIdBuffer);
    // do the same for the edge array buffer only when output primitives are triangles.
    if (edgeArrayBuffer)
    {
      if (primitiveSize == 3)
      {
        if (!RetainRegisteredBuffer(pipeline, edgeArrayComputeBuffer, *edgeArrayBuffer))
        {
          vtkErrorMacro(<< "edgeArray compute buffer for " << primitiveTypeAsString
                        << " is not registered!");
        }
      }
      else
      {
        *edgeArrayBuffer = nullptr;
      }
    }
    // repeat for cellIdOffset
    if (!RetainRegisteredBuffer(
          pipeline, cellIfOffsetUniformComputeBuffer, *cellIdOffsetUniformBuffer))
    {
      vtkErrorMacro(<< "cellIdOffsetUniform compute buffer for " << primitiveTypeAsString
                    << " is not registered!");
    }
    // dispatch
    pass->SetWorkgroups(
      nWorkGroupsPerDimension[0], nWorkGroupsPerDimension[1], nWorkGroupsPerDimension[2]);
    pass->Dispatch();
  }

  this->EdgeFlagsBuildState[idx] =
    GetEdgeFlagsSources(edgeFlagsList, pointCoordinatesList, followsPoints);
  // update build timestamp
  this->UpdateCellToPrimitiveComputePipelineTimestamp(idx);
  this->CellIdOffsets[idx] = cellIdOffset;
  this->CellIdOffsetsValid[idx] = true;

  return true;
}

VTK_ABI_NAMESPACE_END
