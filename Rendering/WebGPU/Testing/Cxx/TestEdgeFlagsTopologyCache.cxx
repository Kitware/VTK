// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
// Checks when vtkWebGPUCellToPrimitiveConverter rebuilds the topology of polygons with edge
// flags. Ear clipping drops coincident points, so the edges of flagged polygons that are ear
// clipped follow the point coordinates. Triangles, quads and polygons too large to ear clip
// are fanned, and their edges do not depend on the points. It also checks when the composite
// mapper synchronizes such blocks. TestEdgeFlagsCoincidentPoints and
// TestTriangleEdgeFlagsCoincidentPoints check the rendered edges.
#include "vtkActor.h"
#include "vtkCellArray.h"
#include "vtkCompositePolyDataMapper.h"
#include "vtkDataSetAttributes.h"
#include "vtkLogger.h"
#include "vtkNew.h"
#include "vtkPartitionedDataSetCollection.h"
#include "vtkPointData.h"
#include "vtkPoints.h"
#include "vtkPolyData.h"
#include "vtkProperty.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkSmartPointer.h"
#include "vtkUnsignedCharArray.h"
#include "vtkWebGPUCellToPrimitiveConverter.h"
#include "vtkWebGPUConfiguration.h"

#include "vtk_wgpu.h" // for WebGPU C API

#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

namespace
{
using Converter = vtkWebGPUCellToPrimitiveConverter;
constexpr int NumTypes = Converter::NUM_TOPOLOGY_SOURCE_TYPES;

// Adds a regular polygon of `size` points around `center` to `mesh`.
void AddPolygon(vtkPolyData* mesh, int size, double center)
{
  auto* points = mesh->GetPoints();
  std::vector<vtkIdType> ids;
  for (int i = 0; i < size; ++i)
  {
    const double angle = 2.0 * 3.141592653589793 * i / size;
    ids.push_back(points->InsertNextPoint(center + std::cos(angle), std::sin(angle), 0));
  }
  mesh->GetPolys()->InsertNextCell(static_cast<vtkIdType>(ids.size()), ids.data());
}

vtkSmartPointer<vtkUnsignedCharArray> MakeFlags(const char* name, vtkIdType count, bool hideFirst)
{
  auto flags = vtkSmartPointer<vtkUnsignedCharArray>::New();
  flags->SetName(name);
  flags->SetNumberOfTuples(count);
  flags->Fill(1);
  if (hideFirst)
  {
    flags->SetValue(0, 0);
  }
  return flags;
}

// A mesh with the given polygon sizes, and edge flags unless `flagged` is false.
vtkSmartPointer<vtkPolyData> MakeMesh(const std::vector<int>& sizes, bool flagged)
{
  auto mesh = vtkSmartPointer<vtkPolyData>::New();
  vtkNew<vtkPoints> points;
  vtkNew<vtkCellArray> polys;
  mesh->SetPoints(points);
  mesh->SetPolys(polys);
  for (std::size_t i = 0; i < sizes.size(); ++i)
  {
    AddPolygon(mesh, sizes[i], 3.0 * i);
  }
  if (flagged)
  {
    auto flags = MakeFlags("flags", points->GetNumberOfPoints(), true);
    mesh->GetPointData()->AddArray(flags);
    mesh->GetPointData()->SetActiveAttribute("flags", vtkDataSetAttributes::EDGEFLAG);
  }
  return mesh;
}

void MovePoint(vtkPolyData* mesh)
{
  double point[3];
  mesh->GetPoint(1, point);
  point[1] += 0.25;
  mesh->GetPoints()->SetPoint(1, point);
  mesh->GetPoints()->Modified();
}

// The output buffers of the converter. The converter hands the caller a reference to each buffer
// it creates, so a replaced buffer is released here.
struct Buffers
{
  std::array<vtkTypeUInt32, NumTypes> VertexCounts{};
  std::array<std::vector<std::pair<vtkTypeUInt32, vtkTypeUInt32>>, NumTypes> OffsetsAndCounts;
  std::array<std::array<WGPUBuffer, NumTypes>, 4> Handles{};

  ~Buffers()
  {
    for (auto& handles : this->Handles)
    {
      for (auto& handle : handles)
      {
        if (handle)
        {
          wgpuBufferRelease(handle);
        }
      }
    }
  }

  template <typename Dispatch>
  bool Update(Dispatch&& dispatch)
  {
    const auto previous = this->Handles;
    const bool updated = dispatch();
    for (std::size_t i = 0; i < previous.size(); ++i)
    {
      for (std::size_t j = 0; j < previous[i].size(); ++j)
      {
        if (previous[i][j] && previous[i][j] != this->Handles[i][j])
        {
          wgpuBufferRelease(previous[i][j]);
        }
      }
    }
    return updated;
  }

  std::array<WGPUBuffer*, NumTypes> Pointers(std::size_t which)
  {
    std::array<WGPUBuffer*, NumTypes> pointers;
    for (int i = 0; i < NumTypes; ++i)
    {
      pointers[i] = &this->Handles[which][i];
    }
    return pointers;
  }
};

// Converts one mesh with the single-mesh or the batch entry point.
class Conversion
{
public:
  Conversion(vtkWebGPUConfiguration* configuration, bool batch)
    : Configuration(configuration)
    , Batch(batch)
  {
  }

  // Converts several meshes with the batch entry point.
  bool DispatchBatch(const std::vector<vtkPolyData*>& meshes)
  {
    return this->Output.Update(
      [&]()
      {
        std::vector<std::pair<vtkTypeUInt32, vtkTypeUInt32>>* offsetsAndCounts[NumTypes];
        for (int i = 0; i < NumTypes; ++i)
        {
          this->Output.OffsetsAndCounts[i].resize(meshes.size());
          offsetsAndCounts[i] = &this->Output.OffsetsAndCounts[i];
        }
        auto connectivity = this->Output.Pointers(0);
        auto cellIds = this->Output.Pointers(1);
        auto edges = this->Output.Pointers(2);
        return this->TopologyConverter->DispatchMeshesToPrimitiveComputePipeline(
          this->Configuration, meshes, VTK_SURFACE, offsetsAndCounts, connectivity, cellIds, edges);
      });
  }

  bool Dispatch(vtkPolyData* mesh)
  {
    return this->Output.Update(
      [&]()
      {
        if (this->Batch)
        {
          std::vector<std::pair<vtkTypeUInt32, vtkTypeUInt32>>* offsetsAndCounts[NumTypes];
          for (int i = 0; i < NumTypes; ++i)
          {
            this->Output.OffsetsAndCounts[i].resize(1);
            offsetsAndCounts[i] = &this->Output.OffsetsAndCounts[i];
          }
          auto connectivity = this->Output.Pointers(0);
          auto cellIds = this->Output.Pointers(1);
          auto edges = this->Output.Pointers(2);
          return this->TopologyConverter->DispatchMeshesToPrimitiveComputePipeline(
            this->Configuration, { mesh }, VTK_SURFACE, offsetsAndCounts, connectivity, cellIds,
            edges);
        }
        std::array<vtkTypeUInt32*, NumTypes> counts;
        for (int i = 0; i < NumTypes; ++i)
        {
          counts[i] = &this->Output.VertexCounts[i];
        }
        return this->TopologyConverter->DispatchMeshToPrimitiveComputePipeline(this->Configuration,
          mesh, VTK_SURFACE, counts, this->Output.Pointers(0), this->Output.Pointers(1),
          this->Output.Pointers(2), this->Output.Pointers(3));
      });
  }

private:
  vtkWebGPUConfiguration* Configuration;
  bool Batch;
  vtkNew<vtkWebGPUCellToPrimitiveConverter> TopologyConverter;
  Buffers Output;
};

// Counts how often the composite mapper synchronizes its buffers, which it logs as a scope.
void CountSyncs(void* count, const vtkLogger::Message& message)
{
  if (std::strstr(message.message, "SyncDeviceResources"))
  {
    ++*static_cast<int*>(count);
  }
}

// The composite mapper synchronizes when the points of a block move or are replaced, and not on
// unchanged frames.
bool CheckCompositeSyncs()
{
  if (!vtkLogger::IsEnabled())
  {
    std::cout << "Logging is disabled; the composite synchronizations are not counted.\n";
    return true;
  }
  auto pentagon = MakeMesh({ 5 }, true);
  auto fans = MakeMesh({ 3, 4, 33 }, true);
  vtkNew<vtkPoints> older;
  older->DeepCopy(pentagon->GetPoints());
  vtkNew<vtkPartitionedDataSetCollection> blocks;
  blocks->SetPartition(0, 0, pentagon);
  blocks->SetPartition(1, 0, fans);
  vtkNew<vtkCompositePolyDataMapper> mapper;
  mapper->SetInputDataObject(blocks);
  vtkNew<vtkActor> actor;
  actor->SetMapper(mapper);
  actor->GetProperty()->EdgeVisibilityOn();
  vtkNew<vtkRenderer> renderer;
  renderer->AddActor(actor);
  vtkNew<vtkRenderWindow> renWin;
  renWin->AddRenderer(renderer);
  renWin->SetSize(200, 100);
  renWin->Render();

  int count = 0;
  vtkLogger::AddCallback("CountSyncs", CountSyncs, &count, vtkLogger::VERBOSITY_TRACE);
  bool success = true;
  const auto expect = [&](bool synchronized, const char* what)
  {
    count = 0;
    renWin->Render();
    if ((count > 0) != synchronized)
    {
      std::cerr << "composite, " << what << ": expected " << (synchronized ? "a" : "no")
                << " synchronization, counted " << count << '\n';
      success = false;
    }
  };
  expect(false, "unchanged");
  MovePoint(fans);
  expect(true, "fan-only block, moved point");
  expect(false, "fan-only block, unchanged");
  MovePoint(pentagon);
  expect(true, "pentagon, moved point");
  expect(false, "pentagon, unchanged");
  pentagon->SetPoints(older);
  expect(true, "pentagon, older points array");
  expect(false, "pentagon, unchanged after older points");

  // A point moved while the wireframe shows synchronizes in that frame.
  actor->GetProperty()->SetRepresentationToWireframe();
  renWin->Render();
  MovePoint(pentagon);
  expect(true, "pentagon, moved in wireframe");
  actor->GetProperty()->SetRepresentationToSurface();
  renWin->Render();
  expect(false, "pentagon, unchanged surface");

  // Once no block has polygons, the converter keeps no dependency on the points.
  vtkNew<vtkCellArray> lines;
  const vtkIdType line[] = { 0, 1, 2, 3, 4 };
  lines->InsertNextCell(5, line);
  pentagon->SetPolys(vtkNew<vtkCellArray>());
  pentagon->SetLines(lines);
  pentagon->GetPointData()->RemoveArray("flags");
  fans->SetPolys(vtkNew<vtkCellArray>());
  renWin->Render();
  MovePoint(pentagon);
  expect(true, "lines only, moved point");
  for (int i = 0; i < 3; ++i)
  {
    expect(false, "lines only, unchanged");
  }
  vtkLogger::RemoveCallback("CountSyncs");
  return success;
}

bool Expect(bool actual, bool expected, const std::string& what)
{
  if (actual == expected)
  {
    return true;
  }
  std::cerr << what << ": expected the topology to be " << (expected ? "rebuilt" : "reused")
            << '\n';
  return false;
}
}

int TestEdgeFlagsTopologyCache(int, char*[])
{
  vtkNew<vtkWebGPUConfiguration> configuration;
  if (!configuration->Initialize())
  {
    return EXIT_FAILURE;
  }
  bool success = true;
  for (const bool batch : { false, true })
  {
    const std::string entry = batch ? "batch: " : "single: ";

    // Moving a point of a flagged pentagon can change which points coincide.
    {
      auto mesh = MakeMesh({ 5 }, true);
      Conversion conversion(configuration, batch);
      success &= Expect(conversion.Dispatch(mesh), true, entry + "first pentagon conversion");
      MovePoint(mesh);
      success &= Expect(conversion.Dispatch(mesh), true, entry + "flagged pentagon, moved point");
      success &= Expect(conversion.Dispatch(mesh), false, entry + "flagged pentagon, unchanged");
    }

    // Fanned cells keep their edges when points move. Polygons of up to 32 points are ear
    // clipped.
    {
      auto mesh = MakeMesh({ 3, 4, 33, 40 }, true);
      Conversion conversion(configuration, batch);
      success &= Expect(conversion.Dispatch(mesh), true, entry + "first fan conversion");
      MovePoint(mesh);
      success &= Expect(conversion.Dispatch(mesh), false, entry + "flagged fans, moved point");
    }
    {
      auto mesh = MakeMesh({ 32 }, true);
      Conversion conversion(configuration, batch);
      success &= Expect(conversion.Dispatch(mesh), true, entry + "first 32-gon conversion");
      MovePoint(mesh);
      success &= Expect(conversion.Dispatch(mesh), true, entry + "flagged 32-gon, moved point");
    }

    // Without flags, moving points keeps the topology, as before.
    {
      auto mesh = MakeMesh({ 5 }, false);
      Conversion conversion(configuration, batch);
      success &= Expect(conversion.Dispatch(mesh), true, entry + "first unflagged conversion");
      MovePoint(mesh);
      success &=
        Expect(conversion.Dispatch(mesh), false, entry + "unflagged pentagon, moved point");
    }

    // Selecting an older flag array after a point moved must still rebuild the edges.
    {
      auto mesh = MakeMesh({ 5 }, true);
      auto* pointData = mesh->GetPointData();
      pointData->AddArray(MakeFlags("all", mesh->GetNumberOfPoints(), false));
      MovePoint(mesh);
      Conversion conversion(configuration, batch);
      success &= Expect(conversion.Dispatch(mesh), true, entry + "first two-array conversion");
      pointData->SetActiveAttribute("all", vtkDataSetAttributes::EDGEFLAG);
      success &= Expect(conversion.Dispatch(mesh), true, entry + "older flag array selected");
      pointData->SetActiveAttribute("flags", vtkDataSetAttributes::EDGEFLAG);
      success &= Expect(conversion.Dispatch(mesh), true, entry + "first flag array selected");
    }

    // Replacing the points with an older array also changes which points coincide.
    {
      auto mesh = MakeMesh({ 5 }, true);
      vtkNew<vtkPoints> older;
      older->DeepCopy(mesh->GetPoints());
      older->SetPoint(4, older->GetPoint(0));
      Conversion conversion(configuration, batch);
      success &=
        Expect(conversion.Dispatch(mesh), true, entry + "first replaced-points conversion");
      mesh->SetPoints(older);
      success &= Expect(conversion.Dispatch(mesh), true, entry + "older points array set");
    }
  }

  // The connectivity of a batch includes the point offset of each mesh, which the number of
  // points of the meshes before it sets.
  {
    auto first = MakeMesh({ 3 }, false);
    auto second = MakeMesh({ 3 }, false);
    Conversion conversion(configuration, true);
    success &= Expect(conversion.DispatchBatch({ first, second }), true, "first batch conversion");
    MovePoint(first);
    success &= Expect(conversion.DispatchBatch({ first, second }), false, "batch, moved point");
    first->GetPoints()->InsertNextPoint(0, 0, 1);
    success &=
      Expect(conversion.DispatchBatch({ first, second }), true, "batch, extra point in first mesh");
    success &= Expect(conversion.DispatchBatch({ first, second }), false, "batch, unchanged");
    first->GetPoints()->SetNumberOfPoints(3);
    second->GetPoints()->InsertNextPoint(0, 0, 1);
    success &= Expect(
      conversion.DispatchBatch({ first, second }), true, "batch, point moved to second mesh");
  }

  success &= CheckCompositeSyncs();
  return success ? EXIT_SUCCESS : EXIT_FAILURE;
}
