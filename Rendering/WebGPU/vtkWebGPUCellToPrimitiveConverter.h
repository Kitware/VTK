// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * @class   vtkWebGPUCellToPrimitiveConverter
 * @brief   Converts VTK cell connectivity arrays into webgpu primitives using compute shaders.
 *
 * When given only vertices, lines and triangles and using 32-bit integer IDs, this class opts into
 * low memory code paths, i.e, does not copy indices into new arrays.
 *
 * When input has poly-vertices, poly-lines and polygons or triangle strips or uses 64-bit integer
 * IDs, this class converts the underlying cell array storage to 32-bit. Itmakes an additional copy
 * of the indices.
 *
 * This class can process millions of polygons, lines, vertices very quickly in parallel.
 *
 * The dispatch methods write WebGPU buffers into the caller's `WGPUBuffer` slots. The caller owns
 * a reference to every buffer written into a slot and must release it. A slot is overwritten
 * without releasing the buffer it held, so the caller must release the previous buffer whenever a
 * slot changes.
 *
 * @sa
 * vtkPolyDataMapper2D
 */

#ifndef vtkWebGPUCellToPrimitiveConverter_h
#define vtkWebGPUCellToPrimitiveConverter_h

#include "vtkObject.h"

#include "vtkDeprecation.h"           // for VTK_DEPRECATED_IN_9_7_0
#include "vtkProperty.h"              // for VTK_SURFACE
#include "vtkRenderingWebGPUModule.h" // for export macro
#include "vtkSmartPointer.h"          // for vtkSmartPointer
#include "vtkTimeStamp.h"             // for vtkTimeStamp

#include "vtk_wgpu.h" // for webgpu C API

#include <array>   // for std::array
#include <memory>  // for std::unique_ptr
#include <string>  // for the Slang error already reported
#include <utility> // for std::pair

VTK_ABI_NAMESPACE_BEGIN
class vtkWebGPUConfiguration;
class vtkPolyData;
class vtkCellArray;
class vtkDataArray;
class vtkUnsignedCharArray;
class vtkWebGPUComputeBuffer;
class vtkWebGPUComputePass;
class vtkWebGPUComputePipeline;

class VTKRENDERINGWEBGPU_EXPORT vtkWebGPUCellToPrimitiveConverter : public vtkObject
{
public:
  static vtkWebGPUCellToPrimitiveConverter* New();
  vtkTypeMacro(vtkWebGPUCellToPrimitiveConverter, vtkObject);
  void PrintSelf(ostream& os, vtkIndent indent) override;

  /**
   * Release any graphics resources that are being consumed by this mapper.
   * The parameter window could be used to determine which graphic
   * resources to release.
   */
  void ReleaseGraphicsResources(vtkWindow*);

  /**
   * All supported types of topology. These describe the kinds of cells
   * found in a `vtkPolyData`.
   */
  enum TopologySourceType : int
  {
    // Used to draw VTK_VERTEX and VTK_POLY_VERTEX cell types
    TOPOLOGY_SOURCE_VERTS = 0,
    // Used to draw VTK_LINE and VTK_POLY_LINE cell types.
    TOPOLOGY_SOURCE_LINES,
    // Used to draw only the points of each line segment.
    // Activated when `vtkProperty::Representation` == `VTK_POINTS`
    TOPOLOGY_SOURCE_LINE_POINTS,
    // Used to draw VTK_QUAD, VTK_TRIANGLE, VTK_POLYGON and VTK_TRIANGLE_STRIP cell types.
    TOPOLOGY_SOURCE_POLYGONS,
    // Used to draw only the corner points of each face.
    // Activated when `vtkProperty::Representation` == `VTK_POINTS`
    TOPOLOGY_SOURCE_POLYGON_POINTS,
    // Used to draw only the edges of each face.
    // Activated when `vtkProperty::Representation` == `VTK_WIREFRAME`
    TOPOLOGY_SOURCE_POLYGON_EDGES,
    NUM_TOPOLOGY_SOURCE_TYPES
  };

  ///@{
  /**
   * Tessellates the cells in a mesh into graphics primitives.
   * This function calls DispatchCellToPrimitiveComputePipeline() for
   * - vtkPolyData::GetVerts()
   * - vtkPolyData::GetLines()
   * - vtkPolyData::GetPolys() and vtkPolyData::GetStrips()
   * This method will initialize the vertexCounts, connectivityBuffers and edgeArrayBuffers
   * after dispatching the compute pipelines.
   * Returns false if no buffers have changed, else returns true.
   */
  VTK_DEPRECATED_IN_9_7_0("Use DispatchMeshToPrimitiveComputePipeline() that accepts const "
                          "std::array<T*, N> parameters instead.")
  bool DispatchMeshToPrimitiveComputePipeline(vtkWebGPUConfiguration* wgpuConfiguration,
    vtkPolyData* mesh, int representation, vtkTypeUInt32* vertexCounts[NUM_TOPOLOGY_SOURCE_TYPES],
    WGPUBuffer* connectivityBuffers[NUM_TOPOLOGY_SOURCE_TYPES],
    WGPUBuffer* cellIdBuffers[NUM_TOPOLOGY_SOURCE_TYPES],
    WGPUBuffer* edgeArrayBuffers[NUM_TOPOLOGY_SOURCE_TYPES],
    WGPUBuffer* cellIdOffsetUniformBuffers[NUM_TOPOLOGY_SOURCE_TYPES]);
  bool DispatchMeshToPrimitiveComputePipeline(vtkWebGPUConfiguration* wgpuConfiguration,
    vtkPolyData* mesh, int representation,
    const std::array<vtkTypeUInt32*, NUM_TOPOLOGY_SOURCE_TYPES>& vertexCounts,
    const std::array<WGPUBuffer*, NUM_TOPOLOGY_SOURCE_TYPES>& connectivityBuffers,
    const std::array<WGPUBuffer*, NUM_TOPOLOGY_SOURCE_TYPES>& cellIdBuffers,
    const std::array<WGPUBuffer*, NUM_TOPOLOGY_SOURCE_TYPES>& edgeArrayBuffers,
    const std::array<WGPUBuffer*, NUM_TOPOLOGY_SOURCE_TYPES>& cellIdOffsetUniformBuffers);
  ///@}

  /**
   * Tessellates the cells in a collection of meshes into graphics primitives.
   * This function calls DispatchCellArraysToPrimitiveComputePipeline() for
   * - vtkPolyData::GetVerts()
   * - vtkPolyData::GetLines()
   * - vtkPolyData::GetPolys() and vtkPolyData::GetStrips()
   * This method will initialize the vertexOffsetAndCounts, connectivityBuffers and
   * edgeArrayBuffers after dispatching the compute pipelines. Returns false if no buffers have
   * changed, else returns true.
   */
  bool DispatchMeshesToPrimitiveComputePipeline(vtkWebGPUConfiguration* wgpuConfiguration,
    std::vector<vtkPolyData*> meshes, int representation,
    std::vector<std::pair<vtkTypeUInt32, vtkTypeUInt32>>*
      vertexOffsetAndCounts[NUM_TOPOLOGY_SOURCE_TYPES],
    std::array<WGPUBuffer*, NUM_TOPOLOGY_SOURCE_TYPES>& connectivityBuffers,
    std::array<WGPUBuffer*, NUM_TOPOLOGY_SOURCE_TYPES>& cellIdBuffers,
    std::array<WGPUBuffer*, NUM_TOPOLOGY_SOURCE_TYPES>& edgeArrayBuffers);

  /**
   * Tessellates each cell into primitives.
   * This function splits polygons, quads and triangle-strips into separate triangles.
   * It splits polylines into line segments and polyvertices into individual vertices.
   * This method will initialize the vertexCounts, connectivityBuffers and edgeArrayBuffers
   * after dispatching the compute pipelines.
   * Returns false if no buffers have changed, else returns true.
   */
  VTK_DEPRECATED_IN_9_7_0("Use DispatchCellArrayToPrimitiveComputePipeline() instead.")
  bool DispatchCellToPrimitiveComputePipeline(vtkWebGPUConfiguration* wgpuConfiguration,
    vtkCellArray* cells, int representation, int cellType, vtkTypeUInt32 cellIdOffset,
    vtkTypeUInt32* vertexCount, WGPUBuffer* connectivityBuffer, WGPUBuffer* cellIdBuffer,
    WGPUBuffer* edgeArrayBuffer, WGPUBuffer* cellIdOffsetUniformBuffer);

  /**
   * Tessellates each cell into primitives.
   * This function splits polygons, quads and triangle-strips into separate triangles.
   * It splits polylines into line segments and polyvertices into individual vertices.
   * This method will initialize the vertexCount, connectivityBuffer, cellIdBuffer,
   * edgeArrayBuffer and cellIdOffsetUniformBuffer after dispatching the compute pipelines.
   * Returns false if no buffers have changed, else returns true.
   */
  bool DispatchCellArrayToPrimitiveComputePipeline(vtkWebGPUConfiguration* wgpuConfiguration,
    vtkCellArray* cells, int representation, int cellType, vtkTypeUInt32 cellIdOffset,
    vtkTypeUInt32* vertexCount, WGPUBuffer* connectivityBuffer, WGPUBuffer* cellIdBuffer,
    WGPUBuffer* edgeArrayBuffer, WGPUBuffer* cellIdOffsetUniformBuffer,
    vtkDataArray* pointCoordinates = nullptr);

  /**
   * Tessellates the a collection of cell arrays into graphics primitives.
   * This function calls DispatchCellToPrimitiveComputePipeline() for
   * - vtkPolyData::GetVerts()
   * - vtkPolyData::GetLines()
   * - vtkPolyData::GetPolys() and vtkPolyData::GetStrips()
   * This method will initialize the vertexOffsetAndCounts, connectivityBuffers and edgeArrayBuffers
   * after dispatching the compute pipelines.
   * Returns false if no buffers have changed, else returns true.
   */
  bool DispatchCellArraysToPrimitiveComputePipeline(vtkWebGPUConfiguration* wgpuConfiguration,
    const std::vector<vtkCellArray*>& cellArrays, int representation, int cellType,
    const std::vector<vtkIdType>& numberOfPoints,
    std::vector<std::pair<vtkTypeUInt32, vtkTypeUInt32>>* vertexOffsetAndCounts,
    WGPUBuffer* connectivityBuffer, WGPUBuffer* cellIdBuffer, WGPUBuffer* edgeArrayBuffer,
    const std::vector<vtkDataArray*>& pointCoordinates = {});

  /**
   * Get whether the Cell-to-Primitive compute pipeline needs rebuilt.
   * This method checks MTime of the vtkCellArray against the build timestamp of the relevant
   * compute pipeline.
   */
  bool GetNeedToRebuildCellToPrimitiveComputePipeline(
    vtkCellArray* cells, vtkWebGPUCellToPrimitiveConverter::TopologySourceType topologySourceType);

  /**
   * Brings the build timestamp of the compute pipeline associated with `cellType` up to date.
   */
  void UpdateCellToPrimitiveComputePipelineTimestamp(
    vtkWebGPUCellToPrimitiveConverter::TopologySourceType topologySourceType);

  /**
   * Query the integer that, when subtracted from the no. of vertices of a polygon gives
   * the number of sub primitives.
   *
   * Example: there are n - 2 triangles in a n-sided polygon, so this function returns '2' for
   * `VTK_POLYGON`
   */
  static vtkIdType GetTessellatedPrimitiveSizeOffsetForCellType(int cellType);

  /**
   * Get the name of the topology source type as a string.
   */
  static const char* GetTopologySourceTypeAsString(TopologySourceType topologySourceType);

  /**
   * Get the name of the VTK cell type as a string.
   */
  static const char* GetCellTypeAsString(int cellType);

  /**
   * Get the name of the sub primitive of a VTK cell type as a string. Ex: "vertex", "line",
   * "triangle"
   */
  static const char* GetTessellatedPrimitiveTypeAsString(TopologySourceType topologySourceType);

  /**
   * Get the number of points in the sub primitive of a VTK cell type.
   */
  static std::size_t GetTessellatedPrimitiveSize(TopologySourceType topologySourceType);

  /**
   * A convenient method to get the relevant `TopologyRenderInfo` instance for a `cellType`.
   */
  static TopologySourceType GetTopologySourceTypeForCellType(
    int cellType, int representation = VTK_SURFACE);

protected:
  vtkWebGPUCellToPrimitiveConverter();
  ~vtkWebGPUCellToPrimitiveConverter() override;

private:
  // Gives the caller its own reference to a buffer owned by the compute pipeline, which is
  // replaced on every rebuild. A member so that it can use the pipeline's friendship.
  static bool RetainRegisteredBuffer(
    vtkWebGPUComputePipeline* pipeline, vtkWebGPUComputeBuffer* computeBuffer, WGPUBuffer& output);

  class vtkInternals;
  std::unique_ptr<vtkInternals> Internals;

  vtkWebGPUCellToPrimitiveConverter(const vtkWebGPUCellToPrimitiveConverter&) = delete;
  void operator=(const vtkWebGPUCellToPrimitiveConverter&) = delete;

  /**
   * This method creates a compute pass and a compute pipeline for breaking down composite
   * VTK cells into graphics primitives. It selects the correct shader entry point
   * based on the `cellType`
   */
  std::pair<vtkSmartPointer<vtkWebGPUComputePass>, vtkSmartPointer<vtkWebGPUComputePipeline>>
  CreateCellToPrimitiveComputePassForCellType(
    vtkSmartPointer<vtkWebGPUConfiguration> wgpuConfiguration,
    TopologySourceType topologySourceType);

  bool DispatchCellArraysToPrimitiveComputePipelineWithEdgeFlags(
    vtkWebGPUConfiguration* wgpuConfiguration, const std::vector<vtkCellArray*>& cellArrays,
    int representation, int cellType, const std::vector<vtkIdType>& numberOfPoints,
    std::vector<std::pair<vtkTypeUInt32, vtkTypeUInt32>>* vertexOffsetAndCounts,
    WGPUBuffer* connectivityBuffer, WGPUBuffer* cellIdBuffer, WGPUBuffer* edgeArrayBuffer,
    const std::vector<vtkDataArray*>& pointCoordinates,
    const std::vector<vtkUnsignedCharArray*>& edgeFlags);
  bool DispatchCellArrayToPrimitiveComputePipelineWithEdgeFlags(
    vtkWebGPUConfiguration* wgpuConfiguration, vtkCellArray* cellArray, int representation,
    int cellType, vtkTypeUInt32 cellIdOffset, vtkTypeUInt32* vertexCount,
    WGPUBuffer* connectivityBuffer, WGPUBuffer* cellIdBuffer, WGPUBuffer* edgeArrayBuffer,
    WGPUBuffer* cellIdOffsetUniformBuffer, vtkDataArray* pointCoordinates,
    vtkUnsignedCharArray* edgeFlags);

  // What the edge array of one mesh was built from.
  struct EdgeFlagsSource
  {
    vtkMTimeType FlagsTime = 0;
    // Ear clipping drops coincident points, and the flag of the edge after them depends on which
    // ones coincide. Meshes with flagged ear-clipped polygons therefore follow their points.
    bool FollowsPoints = false;
    vtkMTimeType PointsTime = 0;
  };
  // Whether the edge flags or, where they matter, the points of a mesh changed since the build.
  bool GetEdgeFlagsChanged(int topologySourceType,
    const std::vector<vtkUnsignedCharArray*>& edgeFlags,
    const std::vector<vtkDataArray*>& pointCoordinates) const;
  // The sources of a build. `followsPoints` tells which meshes have flagged ear-clipped polygons.
  static std::vector<EdgeFlagsSource> GetEdgeFlagsSources(
    const std::vector<vtkUnsignedCharArray*>& edgeFlags,
    const std::vector<vtkDataArray*>& pointCoordinates, const std::vector<bool>& followsPoints);

  // Includes entries without flags so removing an edge-flag attribute also rebuilds topology.
  std::vector<EdgeFlagsSource> EdgeFlagsBuildState[NUM_TOPOLOGY_SOURCE_TYPES];
  // The number of points of each mesh of a batch, which sets the point offsets that the
  // connectivity of the meshes after it includes.
  std::vector<vtkIdType> NumberOfPointsBuildState[NUM_TOPOLOGY_SOURCE_TYPES];

  // Timestamps help reuse previous resources as much as possible.
  vtkTimeStamp TopologyBuildTimestamp[vtkWebGPUCellToPrimitiveConverter::NUM_TOPOLOGY_SOURCE_TYPES];
  // Preceding vertex/line cells can change a topology's global cell IDs without
  // modifying that topology's cell array.
  vtkTypeUInt32 CellIdOffsets[vtkWebGPUCellToPrimitiveConverter::NUM_TOPOLOGY_SOURCE_TYPES] = {};
  bool CellIdOffsetsValid[vtkWebGPUCellToPrimitiveConverter::NUM_TOPOLOGY_SOURCE_TYPES] = {};
  std::string SlangError;
  // compute pass speeds up cell to primitive conversions.
  vtkSmartPointer<vtkWebGPUComputePass>
    ComputePasses[vtkWebGPUCellToPrimitiveConverter::NUM_TOPOLOGY_SOURCE_TYPES];
  // compute pipeline to execute the compute pass.
  vtkSmartPointer<vtkWebGPUComputePipeline>
    ComputePipelines[vtkWebGPUCellToPrimitiveConverter::NUM_TOPOLOGY_SOURCE_TYPES];
};

VTK_ABI_NAMESPACE_END

#endif
