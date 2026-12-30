// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#ifndef vtkWebGPUBoundaryEdges_h
#define vtkWebGPUBoundaryEdges_h

#include "Private/vtkWebGPUHandle.h"
#include "vtkRenderingWebGPUModule.h"
#include "vtkType.h"
#include "vtkWeakPointer.h"

#include <array>
#include <cstdint>
#include <limits>
#include <map>
#include <vector>

VTK_ABI_NAMESPACE_BEGIN
class vtkActor;
class vtkPolyData;
class vtkRenderer;

/**
 * Cached cell-boundary topology and per-actor, per-renderer screen-space bins.
 * Geometry identity is topological; coincident coordinates are never welded.
 */
class VTKRENDERINGWEBGPU_NO_EXPORT vtkWebGPUBoundaryEdges
{
public:
  bool UpdateTopology(const std::vector<vtkPolyData*>& meshes);
  // The coordinate shift is what the mapper subtracted from the points in the positions buffer.
  bool Update(vtkRenderer* renderer, vtkActor* actor, WGPUBuffer positions,
    const float (*clippingPlanes)[4], std::uint32_t numberOfClippingPlanes,
    const double coordinateShift[3], bool positionsComputedOnGPU,
    const std::array<std::uint32_t, 2>& storageBufferCounts);
  void ReleaseGraphicsResources();
  void InvalidateRenderBindGroups();
  bool HasTopology() const { return this->SegmentCount != 0 && this->Valid; }
  bool IsActive() const { return this->HasTopology() && this->ResourcesValid; }

  // Optional internal budget, still subject to the device's storage-buffer limit.
  // A rejected allocation is retried when topology, layout or device changes.
  void SetMaximumBufferSize(std::uint64_t size) { this->MaximumBufferSize = size; }
  void SetMaximumStorageBuffersPerShaderStage(std::uint32_t count)
  {
    this->MaximumStorageBuffersPerShaderStage = count;
  }

  // Select an already synchronized view when recording an actor's draw commands.
  // Returns false when the renderer and actor have none.
  bool SelectView(vtkRenderer* renderer, vtkActor* actor);
  // Select any synchronized view, for bindings whose shaders do not read it.
  // Returns false when there is none.
  bool SelectAnyView();
  WGPUBuffer GetTopologyBuffer() const { return this->TopologyBuffer; }
  // Projected segments and screen tiles of the selected view, in one buffer.
  WGPUBuffer GetViewBuffer() const;
  WGPUBindGroup GetRenderBindGroup() const;
  void SetRenderBindGroup(WGPUBindGroup group);

private:
  struct Segment
  {
    std::uint32_t Start;
    std::uint32_t End;
    std::uint32_t Owner;
    // Third vertex of an incident triangle, or UINT32_MAX for a planar polygon.
    std::uint32_t ThirdPoint;
  };
  struct InputState
  {
    std::array<const void*, 4> Objects{};
    std::array<vtkMTimeType, 3> Times{};
    vtkIdType Points = 0;
    vtkIdType Cells = 0;
    vtkIdType PolygonOffset = 0;
    bool operator==(const InputState& other) const;
  };
  struct Parameters
  {
    float Projection[16]{};
    float View[16]{};
    float Model[16]{};
    float Viewport[4]{};
    std::uint32_t Grid[4]{};
    std::uint32_t Counts[4]{};
    std::uint32_t ClipCount = 0;
    float Radius = 0;
    std::uint32_t Padding[2]{};
    float ClippingPlanes[6][4]{};
  };
  static_assert(sizeof(Parameters) == 352, "Match BoundaryEdgesProject.wgsl");
  struct ViewResources
  {
    vtkWeakPointer<vtkRenderer> Renderer;
    vtkWeakPointer<vtkActor> Actor;
    vtkWebGPU::Buffer Uniforms;
    vtkWebGPU::Buffer Buffer;
    vtkWebGPU::BindGroup ComputeBindGroup;
    vtkWebGPU::BindGroup RenderBindGroup;
    Parameters LastParameters{};
    WGPUBuffer LastPositions = nullptr;
    std::vector<vtkMTimeType> LastPointsTimes;
    std::array<double, 3> LastCoordinateShift{};
    std::uint64_t Generation = 0;
    std::uint64_t BufferBytes = 0;
    bool ProjectedValid = false;
  };

  bool Initialize();
  std::vector<InputState> Inputs;
  std::uint32_t SegmentCount = 0;
  std::vector<std::uint32_t> Topology;
  std::uint64_t MaximumBufferSize = std::numeric_limits<std::uint64_t>::max();
  std::uint32_t MaximumStorageBuffersPerShaderStage = std::numeric_limits<std::uint32_t>::max();
  std::array<std::uint32_t, 2> LastStorageBufferCounts{};
  std::uint64_t Generation = 0;
  // The points MTime of each mesh. A maximum would miss points replaced by an older array.
  std::vector<vtkMTimeType> PointsTimes;
  bool Valid = true;
  bool ResourcesValid = true;
  bool TopologyDirty = false;
  vtkWebGPU::Device Device;
  WGPULimits Limits = WGPU_LIMITS_INIT;
  vtkWebGPU::Buffer TopologyBuffer;
  vtkWebGPU::BindGroupLayout ComputeLayout;
  vtkWebGPU::ComputePipeline ClearPipeline;
  vtkWebGPU::ComputePipeline ProjectPipeline;
  std::map<std::pair<vtkRenderer*, vtkActor*>, ViewResources> Views;
  ViewResources* CurrentView = nullptr;
};
VTK_ABI_NAMESPACE_END
#endif
// VTK-HeaderTest-Exclude: vtkWebGPUBoundaryEdges.h
