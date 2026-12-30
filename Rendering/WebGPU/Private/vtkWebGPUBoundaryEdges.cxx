// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#include "vtkWebGPUBoundaryEdges.h"

#include "BoundaryEdgesProject.h"
#include "Private/vtkWebGPUBindGroupInternals.h"
#include "Private/vtkWebGPUBindGroupLayoutInternals.h"
#include "Private/vtkWebGPUEdgeFlags.h"
#include "Private/vtkWebGPUPipelineLayoutInternals.h"
#include "Private/vtkWebGPUShaderModuleInternals.h"
#include "vtkActor.h"
#include "vtkCamera.h"
#include "vtkCellArray.h"
#include "vtkCellArrayIterator.h"
#include "vtkIdTypeArray.h"
#include "vtkInformation.h"
#include "vtkInformationStringKey.h"
#include "vtkMatrix4x4.h"
#include "vtkNew.h"
#include "vtkPointData.h"
#include "vtkPoints.h"
#include "vtkPolyData.h"
#include "vtkProperty.h"
#include "vtkRenderer.h"
#include "vtkUnsignedCharArray.h"
#include "vtkWebGPUConfiguration.h"
#include "vtkWebGPURenderWindow.h"
#include "vtkWebGPURenderer.h"

#include <algorithm>
#include <cstring>
#include <limits>
#include <numeric>
#include <unordered_map>

VTK_ABI_NAMESPACE_BEGIN
namespace
{
struct Edge
{
  vtkIdType A;
  vtkIdType B;
  Edge(vtkIdType a, vtkIdType b)
    : A(std::min(a, b))
    , B(std::max(a, b))
  {
  }
  bool operator==(const Edge& other) const { return this->A == other.A && this->B == other.B; }
};
struct EdgeHash
{
  std::size_t operator()(const Edge& edge) const
  {
    return std::hash<vtkIdType>{}(edge.A) ^ (std::hash<vtkIdType>{}(edge.B) << 1);
  }
};

vtkIdTypeArray* GetOriginalPoints(vtkPolyData* mesh, vtkUnsignedCharArray* flags)
{
  const char* name = flags
    ? flags->GetInformation()->Get(vtkDataSetAttributes::EDGEFLAG_ORIGINAL_POINT_IDS())
    : nullptr;
  auto* ids = name ? vtkIdTypeArray::SafeDownCast(mesh->GetPointData()->GetArray(name)) : nullptr;
  return ids && ids->GetNumberOfComponents() == 1 &&
      ids->GetNumberOfTuples() >= mesh->GetNumberOfPoints()
    ? ids
    : nullptr;
}
}

bool vtkWebGPUBoundaryEdges::InputState::operator==(const InputState& other) const
{
  return this->Objects == other.Objects && this->Times == other.Times &&
    this->Points == other.Points && this->Cells == other.Cells &&
    this->PolygonOffset == other.PolygonOffset;
}

bool vtkWebGPUBoundaryEdges::UpdateTopology(const std::vector<vtkPolyData*>& meshes)
{
  std::vector<InputState> inputs;
  this->PointsTimes.clear();
  for (auto* mesh : meshes)
  {
    auto* flags = vtkWebGPUGetEdgeFlags(mesh);
    auto* originalPoints = GetOriginalPoints(mesh, flags);
    // The resolved identity array captures changes to EDGEFLAG_ORIGINAL_POINT_IDS.
    // Do not watch all array information: GetRange() updates its cached range there.
    inputs.push_back({ { mesh, mesh->GetPolys(), flags, originalPoints },
      { mesh->GetPolys()->GetMTime(), flags ? flags->GetMTime() : 0,
        originalPoints ? originalPoints->GetMTime() : 0 },
      mesh->GetNumberOfPoints(), mesh->GetNumberOfCells(),
      mesh->GetNumberOfVerts() + mesh->GetNumberOfLines() });
    this->PointsTimes.push_back(mesh->GetPoints() ? mesh->GetPoints()->GetMTime() : 0);
  }
  if (inputs == this->Inputs)
  {
    return false;
  }
  this->Inputs = std::move(inputs);
  this->SegmentCount = 0;
  std::vector<Segment> segments;
  this->Topology.clear();
  this->TopologyDirty = true;
  this->Valid = true;
  this->ResourcesValid = true;
  ++this->Generation;
  // Only explicit hidden edges require coverage across cells. Unflagged
  // polygons retain their analytic path without boundary tables or view buffers.
  const bool needsBoundaries = std::any_of(meshes.begin(), meshes.end(),
    [](vtkPolyData* mesh)
    {
      auto* flags = vtkWebGPUGetEdgeFlags(mesh);
      return mesh->GetNumberOfPolys() > 0 && flags && flags->GetRange()[0] == 0;
    });
  if (!needsBoundaries)
  {
    return true;
  }
  std::vector<std::uint32_t> cellOwners;
  std::uint32_t nextOwner = 1;
  std::uint64_t pointOffset = 0;
  for (auto* mesh : meshes)
  {
    const std::size_t cellOffset = cellOwners.size();
    // Match the cell ids of the mappers, which number every cell of a mesh: its
    // vertices, lines, polygons and triangle strips. Strips keep owner zero.
    const vtkIdType numberOfCells = mesh->GetNumberOfCells();
    if (cellOffset + numberOfCells >= std::numeric_limits<std::uint32_t>::max() ||
      pointOffset + mesh->GetNumberOfPoints() >= std::numeric_limits<std::uint32_t>::max())
    {
      vtkGenericWarningMacro(
        "Boundary geometry exceeds 32-bit indexing limits; using triangle-local edges.");
      this->Valid = false;
      return true;
    }
    cellOwners.resize(cellOffset + numberOfCells, 0);
    auto* flags = vtkWebGPUGetEdgeFlags(mesh);
    auto* originals = GetOriginalPoints(mesh, flags);
    auto* polygons = mesh->GetPolys();
    if (polygons->GetNumberOfCells() == 0 || !flags || flags->GetRange()[0] > 0)
    {
      pointOffset += mesh->GetNumberOfPoints();
      continue;
    }

    // Hidden shared edges connect the triangles belonging to a surface patch.
    // Use preserved identity after recovery; never merge by position.
    const auto numberOfPolygons = polygons->GetNumberOfCells();
    std::vector<vtkIdType> parent(numberOfPolygons);
    std::iota(parent.begin(), parent.end(), 0);
    auto root = [&parent](vtkIdType cell)
    {
      while (parent[cell] != cell)
      {
        parent[cell] = parent[parent[cell]];
        cell = parent[cell];
      }
      return cell;
    };
    std::vector<bool> needsBoundary(numberOfPolygons, false);
    std::unordered_map<Edge, vtkIdType, EdgeHash> hiddenEdges;
    auto iterator = vtk::TakeSmartPointer(polygons->NewIterator());
    for (iterator->GoToFirstCell(); !iterator->IsDoneWithTraversal(); iterator->GoToNextCell())
    {
      vtkIdType count;
      const vtkIdType* points;
      iterator->GetCurrentCell(count, points);
      const auto cell = iterator->GetCurrentCellId();
      for (vtkIdType corner = 0; corner < count; ++corner)
      {
        if (flags->GetValue(points[corner]) != 0)
        {
          continue;
        }
        needsBoundary[cell] = true;
        const vtkIdType a = points[corner];
        const vtkIdType b = points[(corner + 1) % count];
        const Edge edge(
          originals ? originals->GetValue(a) : a, originals ? originals->GetValue(b) : b);
        const auto inserted = hiddenEdges.emplace(edge, cell);
        if (!inserted.second)
        {
          parent[root(cell)] = root(inserted.first->second);
        }
      }
    }
    std::unordered_map<vtkIdType, std::uint32_t> owners;
    const auto polygonOffset = cellOffset + mesh->GetNumberOfVerts() + mesh->GetNumberOfLines();
    for (iterator->GoToFirstCell(); !iterator->IsDoneWithTraversal(); iterator->GoToNextCell())
    {
      const auto cell = iterator->GetCurrentCellId();
      if (!needsBoundary[cell])
      {
        continue;
      }
      auto inserted = owners.emplace(root(cell), nextOwner);
      if (inserted.second)
      {
        ++nextOwner;
      }
      const auto owner = inserted.first->second;
      cellOwners[polygonOffset + cell] = owner;
      vtkIdType count;
      const vtkIdType* points;
      iterator->GetCurrentCell(count, points);
      for (vtkIdType corner = 0; corner < count; ++corner)
      {
        const vtkIdType a = points[corner];
        const vtkIdType b = points[(corner + 1) % count];
        if (flags->GetValue(a) == 0 || a == b)
        {
          continue;
        }
        // Keep both incidences when a visible edge separates triangles in the
        // same patch. Their facing can differ; union coverage blends them once.
        segments.push_back({ static_cast<std::uint32_t>(pointOffset + a),
          static_cast<std::uint32_t>(pointOffset + b), owner,
          count == 3 ? static_cast<std::uint32_t>(pointOffset + points[(corner + 2) % count])
                     : std::numeric_limits<std::uint32_t>::max() });
      }
    }
    pointOffset += mesh->GetNumberOfPoints();
  }
  // Contiguous per-owner ranges provide an exact fallback if a screen tile fills.
  std::stable_sort(segments.begin(), segments.end(),
    [](const Segment& a, const Segment& b) { return a.Owner < b.Owner; });
  // Bound the dense-tile fallback's per-fragment search. Larger patches retain
  // their analytic edges as a whole, rather than silently truncating a stroke.
  // 256 segments cover a quad boundary through six levels of subdivision.
  static constexpr std::uint32_t maximumOwnerSegments = 256;
  std::vector<std::uint32_t> ownerSizes(nextOwner, 0);
  for (const auto& segment : segments)
  {
    auto& size = ownerSizes[segment.Owner];
    size = std::min(size + 1, maximumOwnerSegments + 1);
  }
  for (auto& owner : cellOwners)
  {
    if (ownerSizes[owner] > maximumOwnerSegments)
    {
      owner = 0;
    }
  }
  segments.erase(
    std::remove_if(segments.begin(), segments.end(), [&ownerSizes](const Segment& segment)
      { return ownerSizes[segment.Owner] > maximumOwnerSegments; }),
    segments.end());
  if (segments.empty())
  {
    return true;
  }
  // Projected segments keep their facing in the two high bits of the owner.
  if (nextOwner >= (1u << 30))
  {
    vtkGenericWarningMacro(
      "Boundary patches exceed 30-bit indexing limits; using triangle-local edges.");
    this->Valid = false;
    return true;
  }
  const std::uint64_t rangesOffset = 4 + cellOwners.size();
  const std::uint64_t segmentsOffset = rangesOffset + 2ull * nextOwner;
  if (segmentsOffset + 4ull * segments.size() >= std::numeric_limits<std::uint32_t>::max())
  {
    vtkGenericWarningMacro(
      "Boundary topology exceeds 32-bit indexing limits; using triangle-local edges.");
    this->Valid = false;
    return true;
  }
  this->Topology = { static_cast<std::uint32_t>(cellOwners.size()),
    static_cast<std::uint32_t>(rangesOffset), static_cast<std::uint32_t>(segmentsOffset),
    nextOwner };
  this->Topology.insert(this->Topology.end(), cellOwners.begin(), cellOwners.end());
  this->Topology.resize(segmentsOffset, 0);
  for (std::size_t i = 0; i < segments.size(); ++i)
  {
    const auto& segment = segments[i];
    auto* range = &this->Topology[rangesOffset + 2ull * segment.Owner];
    if (range[1] == 0)
    {
      range[0] = static_cast<std::uint32_t>(i);
    }
    ++range[1];
    this->Topology.insert(
      this->Topology.end(), { segment.Start, segment.End, segment.Owner, segment.ThirdPoint });
  }
  this->SegmentCount = static_cast<std::uint32_t>(segments.size());
  return true;
}

bool vtkWebGPUBoundaryEdges::Initialize()
{
  if (this->ComputeLayout)
  {
    return true;
  }
  this->ComputeLayout = vtkWebGPU::BindGroupLayout::Acquire(
    vtkWebGPUBindGroupLayoutInternals::MakeBindGroupLayout(this->Device,
      { { 0, WGPUShaderStage_Compute, WGPUBufferBindingType_ReadOnlyStorage },
        { 1, WGPUShaderStage_Compute, WGPUBufferBindingType_ReadOnlyStorage },
        { 2, WGPUShaderStage_Compute, WGPUBufferBindingType_Storage },
        { 3, WGPUShaderStage_Compute, WGPUBufferBindingType_Uniform } },
      "BoundaryEdgesLayout"));
  auto layout =
    vtkWebGPU::PipelineLayout::Acquire(vtkWebGPUPipelineLayoutInternals::MakePipelineLayout(
      this->Device, { this->ComputeLayout.Get() }, "BoundaryEdgesPipelineLayout"));
  auto module = vtkWebGPU::ShaderModule::Acquire(
    vtkWebGPUShaderModuleInternals::CreateFromWGSL(this->Device, BoundaryEdgesProject));
  WGPUComputePipelineDescriptor descriptor = WGPU_COMPUTE_PIPELINE_DESCRIPTOR_INIT;
  descriptor.layout = layout;
  descriptor.compute.module = module;
  descriptor.compute.entryPoint = { "clear_tiles", WGPU_STRLEN };
  this->ClearPipeline =
    vtkWebGPU::ComputePipeline::Acquire(wgpuDeviceCreateComputePipeline(this->Device, &descriptor));
  descriptor.compute.entryPoint = { "project_edges", WGPU_STRLEN };
  this->ProjectPipeline =
    vtkWebGPU::ComputePipeline::Acquire(wgpuDeviceCreateComputePipeline(this->Device, &descriptor));
  return this->ClearPipeline && this->ProjectPipeline;
}

bool vtkWebGPUBoundaryEdges::SelectView(vtkRenderer* renderer, vtkActor* actor)
{
  auto found = this->Views.find({ renderer, actor });
  this->CurrentView = found == this->Views.end() ? nullptr : &found->second;
  return this->CurrentView != nullptr;
}

bool vtkWebGPUBoundaryEdges::SelectAnyView()
{
  this->CurrentView = nullptr;
  for (auto& item : this->Views)
  {
    if (item.second.Buffer)
    {
      this->CurrentView = &item.second;
      break;
    }
  }
  return this->CurrentView != nullptr;
}

bool vtkWebGPUBoundaryEdges::Update(vtkRenderer* renderer, vtkActor* actor, WGPUBuffer positions,
  const float (*clippingPlanes)[4], std::uint32_t numberOfClippingPlanes,
  const double coordinateShift[3], bool positionsComputedOnGPU,
  const std::array<std::uint32_t, 2>& storageBufferCounts)
{
  if (!this->HasTopology() || !positions)
  {
    return false;
  }
  // A changed mapper layout (for example, removing clipping planes) can make
  // the boundary path available again. Preserve the cached failure otherwise.
  if (storageBufferCounts != this->LastStorageBufferCounts)
  {
    this->ResourcesValid = true;
    this->LastStorageBufferCounts = storageBufferCounts;
  }
  if (!this->ResourcesValid)
  {
    return false;
  }
  auto* window = vtkWebGPURenderWindow::SafeDownCast(renderer->GetRenderWindow());
  auto* configuration = window->GetWGPUConfiguration();
  if (this->Device.Get() != configuration->GetDevice())
  {
    this->ReleaseGraphicsResources();
    this->Device = vtkWebGPU::Device::Reference(configuration->GetDevice());
    wgpuDeviceGetLimits(this->Device, &this->Limits);
  }
  const auto& limits = this->Limits;
  // Match the view buffer layout in BoundaryEdgesProject.wgsl.
  constexpr std::uint32_t capacity = 32;
  constexpr std::uint64_t headerWords = 8;
  constexpr std::uint64_t segmentWords = 5;
  const auto maximumStorageBuffers =
    std::min(limits.maxStorageBuffersPerShaderStage, this->MaximumStorageBuffersPerShaderStage);
  if (storageBufferCounts[0] > maximumStorageBuffers ||
    storageBufferCounts[1] > maximumStorageBuffers)
  {
    vtkGenericWarningMacro("Boundary edges exceed the per-stage storage-buffer binding limit; "
                           "using triangle-local edges.");
    this->ReleaseGraphicsResources();
    this->ResourcesValid = false;
    return true;
  }
  // Shaders index the view buffer with 32-bit word offsets.
  const std::uint64_t maximumBufferSize =
    std::min<std::uint64_t>({ limits.maxBufferSize, limits.maxStorageBufferBindingSize,
      this->MaximumBufferSize, 4ull * std::numeric_limits<std::uint32_t>::max() });
  const std::uint64_t topologyBytes = this->Topology.size() * sizeof(std::uint32_t);
  const std::uint64_t segmentBytes = 4 * (headerWords + segmentWords * this->SegmentCount);
  // The smallest view buffer has a single tile.
  if (topologyBytes > maximumBufferSize || segmentBytes + 4ull * (capacity + 1) > maximumBufferSize)
  {
    vtkGenericWarningMacro(
      "Boundary edge buffers exceed the storage-buffer limit; using triangle-local edges.");
    this->ReleaseGraphicsResources();
    this->ResourcesValid = false;
    return true;
  }
  if (!this->Initialize())
  {
    vtkGenericWarningMacro("Cannot initialize boundary projection; using triangle-local edges.");
    this->ReleaseGraphicsResources();
    this->ResourcesValid = false;
    return true;
  }
  if (this->TopologyDirty || !this->TopologyBuffer)
  {
    this->TopologyBuffer = vtkWebGPU::Buffer::Acquire(configuration->CreateBuffer(
      topologyBytes, WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst, false, "BoundaryTopology"));
    configuration->WriteBuffer(
      this->TopologyBuffer, 0, this->Topology.data(), topologyBytes, "BoundaryTopologyUpload");
    this->TopologyDirty = false;
    this->InvalidateRenderBindGroups();
  }
  for (auto it = this->Views.begin(); it != this->Views.end();)
  {
    if (!it->second.Renderer || !it->second.Actor)
    {
      it = this->Views.erase(it);
    }
    else
    {
      ++it;
    }
  }
  auto& view = this->Views[{ renderer, actor }];
  view.Renderer = renderer;
  view.Actor = actor;
  this->CurrentView = &view;
  Parameters parameters{};
  vtkNew<vtkMatrix4x4> model;
  actor->GetModelToWorldMatrix(model);
  // Add the shift back in double precision, as vtkWebGPUActor does for the surface.
  const std::array<double, 3> shift = { coordinateShift[0], coordinateShift[1],
    coordinateShift[2] };
  for (int i = 0; i < 4; ++i)
  {
    model->SetElement(i, 3,
      model->GetElement(i, 3) + model->GetElement(i, 0) * shift[0] +
        model->GetElement(i, 1) * shift[1] + model->GetElement(i, 2) * shift[2]);
  }
  auto* camera = renderer->GetActiveCamera();
  auto* cameraView = camera->GetModelViewTransformMatrix();
  auto* projection = camera->GetProjectionTransformMatrix(renderer->GetTiledAspectRatio(), 0, 1);
  for (int i = 0; i < 4; ++i)
  {
    for (int j = 0; j < 4; ++j)
    {
      parameters.Model[4 * i + j] = static_cast<float>(model->GetElement(j, i));
      parameters.View[4 * i + j] = static_cast<float>(cameraView->GetElement(j, i));
      parameters.Projection[4 * i + j] = static_cast<float>(projection->GetElement(j, i));
    }
  }
  int width, height, originX, originY;
  renderer->GetTiledSizeAndOrigin(&width, &height, &originX, &originY);
  width = std::max(width, 1);
  height = std::max(height, 1);
  parameters.Viewport[0] = static_cast<float>(originX);
  parameters.Viewport[1] = static_cast<float>(window->GetActualSize()[1] - originY - height);
  parameters.Viewport[2] = static_cast<float>(width);
  parameters.Viewport[3] = static_cast<float>(height);
  auto* property = actor->GetProperty();
  // The stroke covers half a pixel more than its half width. The shaders also take the derivative
  // of the distance, from neighboring pixels that can lie in the next tile: reach a pixel further.
  parameters.Radius = 0.5f *
      static_cast<float>(property->GetUseLineWidthForEdgeThickness() ? property->GetLineWidth()
                                                                     : property->GetEdgeWidth()) +
    1.5f;
  parameters.ClipCount = std::min(numberOfClippingPlanes, 6u);
  for (std::uint32_t i = 0; i < parameters.ClipCount; ++i)
  {
    std::copy_n(clippingPlanes[i], 4, parameters.ClippingPlanes[i]);
  }
  parameters.Counts[0] = static_cast<std::uint32_t>(this->SegmentCount);
  parameters.Counts[1] = this->Topology[0];
  parameters.Counts[2] = this->Topology[1];
  parameters.Counts[3] = this->Topology[2];
  std::uint32_t tileSize = 16;
  std::uint64_t viewBytes;
  do
  {
    parameters.Grid[0] = (width + tileSize - 1) / tileSize;
    parameters.Grid[1] = (height + tileSize - 1) / tileSize;
    parameters.Grid[2] = tileSize;
    parameters.Grid[3] = capacity;
    viewBytes = segmentBytes + 4ull * parameters.Grid[0] * parameters.Grid[1] * (capacity + 1);
    tileSize *= 2;
  } while (viewBytes > maximumBufferSize);

  bool resourcesChanged = false;
  if (view.Generation != this->Generation || !view.Buffer || view.BufferBytes != viewBytes)
  {
    view.Buffer = vtkWebGPU::Buffer::Acquire(
      configuration->CreateBuffer(viewBytes, WGPUBufferUsage_Storage, false, "BoundaryEdgeView"));
    view.Generation = this->Generation;
    view.BufferBytes = viewBytes;
    resourcesChanged = true;
  }
  if (!view.Uniforms)
  {
    view.Uniforms = vtkWebGPU::Buffer::Acquire(configuration->CreateBuffer(sizeof(parameters),
      WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst, false, "BoundaryEdgeParameters"));
    resourcesChanged = true;
  }
  if (resourcesChanged || view.LastPositions != positions || !view.ComputeBindGroup)
  {
    view.ComputeBindGroup = vtkWebGPU::BindGroup::Acquire(
      vtkWebGPUBindGroupInternals::MakeBindGroup(this->Device, this->ComputeLayout,
        { { 0, positions }, { 1, this->TopologyBuffer.Get() }, { 2, view.Buffer.Get() },
          { 3, view.Uniforms.Get() } },
        "BoundaryEdgesCompute"));
    view.LastPositions = positions;
    view.ProjectedValid = false;
    view.RenderBindGroup = nullptr;
    resourcesChanged = true;
  }
  if (property->GetRepresentation() != VTK_SURFACE || !property->GetEdgeVisibility() ||
    property->GetEdgeOpacity() == 0)
  {
    return resourcesChanged;
  }
  if (!positionsComputedOnGPU && view.ProjectedValid && view.LastPointsTimes == this->PointsTimes &&
    view.LastCoordinateShift == shift &&
    std::memcmp(&parameters, &view.LastParameters, sizeof(parameters)) == 0)
  {
    return resourcesChanged;
  }
  configuration->WriteBuffer(
    view.Uniforms, 0, &parameters, sizeof(parameters), "BoundaryViewUpdate");
  auto encoder = window->GetCommandEncoder();
  WGPUComputePassDescriptor passDescriptor = WGPU_COMPUTE_PASS_DESCRIPTOR_INIT;
  passDescriptor.label = { "BoundaryEdges", WGPU_STRLEN };
  auto pass = vtkWebGPU::ComputePassEncoder::Acquire(
    wgpuCommandEncoderBeginComputePass(encoder, &passDescriptor));
  wgpuComputePassEncoderSetBindGroup(pass, 0, view.ComputeBindGroup, 0, nullptr);
  const auto dispatch = [&limits, &pass](std::uint64_t count)
  {
    const auto groups = (count + 63) / 64;
    const auto x = std::min<std::uint64_t>(groups, limits.maxComputeWorkgroupsPerDimension);
    const auto y = (groups + x - 1) / x;
    wgpuComputePassEncoderDispatchWorkgroups(
      pass, static_cast<std::uint32_t>(x), static_cast<std::uint32_t>(y), 1);
  };
  wgpuComputePassEncoderSetPipeline(pass, this->ClearPipeline);
  dispatch(static_cast<std::uint64_t>(parameters.Grid[0]) * parameters.Grid[1]);
  wgpuComputePassEncoderSetPipeline(pass, this->ProjectPipeline);
  dispatch(this->SegmentCount);
  wgpuComputePassEncoderEnd(pass);
  view.LastParameters = parameters;
  view.LastPointsTimes = this->PointsTimes;
  view.LastCoordinateShift = shift;
  view.ProjectedValid = true;
  return resourcesChanged;
}

void vtkWebGPUBoundaryEdges::InvalidateRenderBindGroups()
{
  for (auto& item : this->Views)
  {
    item.second.RenderBindGroup = nullptr;
  }
}

void vtkWebGPUBoundaryEdges::ReleaseGraphicsResources()
{
  this->ResourcesValid = true;
  this->CurrentView = nullptr;
  for (auto& item : this->Views)
  {
    if (auto* renderer = vtkWebGPURenderer::SafeDownCast(item.second.Renderer))
    {
      renderer->InvalidateBundle();
    }
  }
  this->Views.clear();
  this->TopologyBuffer = nullptr;
  this->ComputeLayout = nullptr;
  this->ClearPipeline = nullptr;
  this->ProjectPipeline = nullptr;
  this->Device = nullptr;
  this->TopologyDirty = true;
}

WGPUBuffer vtkWebGPUBoundaryEdges::GetViewBuffer() const
{
  return this->CurrentView ? this->CurrentView->Buffer.Get() : nullptr;
}
WGPUBindGroup vtkWebGPUBoundaryEdges::GetRenderBindGroup() const
{
  return this->CurrentView ? this->CurrentView->RenderBindGroup.Get() : nullptr;
}
void vtkWebGPUBoundaryEdges::SetRenderBindGroup(WGPUBindGroup group)
{
  if (this->CurrentView)
  {
    this->CurrentView->RenderBindGroup = vtkWebGPU::BindGroup::Acquire(group);
  }
}
VTK_ABI_NAMESPACE_END
