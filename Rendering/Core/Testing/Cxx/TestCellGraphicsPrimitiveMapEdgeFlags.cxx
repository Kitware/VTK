// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// vtkCellGraphicsPrimitiveMap triangulates polygons for the low-memory OpenGL mappers. Before
// ear clipping, it drops the vertices that coincide with the one before them. An edge takes its
// flag from the point it starts at, and the edge that follows a run of such vertices starts at
// the last of them. This test compares the visible edges of polygons with repeated vertices with
// those of the same polygons without them.

#include "vtkCellArray.h"
#include "vtkCellGraphicsPrimitiveMap.h"
#include "vtkDataSetAttributes.h"
#include "vtkMath.h"
#include "vtkNew.h"
#include "vtkPointData.h"
#include "vtkPoints.h"
#include "vtkPolyData.h"
#include "vtkSmartPointer.h"
#include "vtkTypeInt32Array.h"
#include "vtkTypeUInt8Array.h"
#include "vtkUnsignedCharArray.h"

#include <array>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <set>
#include <vector>

namespace
{
struct Corner
{
  int Vertex; // which of the six hexagon vertices
  unsigned char Flag;
};

// Polygons side by side. Each lists its corners in order; a corner can repeat a vertex.
vtkSmartPointer<vtkPolyData> MakePolygons(const std::vector<std::vector<Corner>>& polygons)
{
  vtkNew<vtkPoints> points;
  vtkNew<vtkCellArray> cells;
  vtkNew<vtkUnsignedCharArray> edgeFlags;
  edgeFlags->SetName("EdgeFlags");
  for (std::size_t h = 0; h < polygons.size(); ++h)
  {
    std::vector<vtkIdType> ids;
    for (const auto& corner : polygons[h])
    {
      const double angle = vtkMath::Pi() / 3 * corner.Vertex;
      ids.push_back(points->InsertNextPoint(2.5 * h + std::cos(angle), std::sin(angle), 0));
      edgeFlags->InsertNextValue(corner.Flag);
    }
    cells->InsertNextCell(static_cast<vtkIdType>(ids.size()), ids.data());
  }
  auto mesh = vtkSmartPointer<vtkPolyData>::New();
  mesh->SetPoints(points);
  mesh->SetPolys(cells);
  mesh->GetPointData()->AddArray(edgeFlags);
  mesh->GetPointData()->SetActiveAttribute("EdgeFlags", vtkDataSetAttributes::EDGEFLAG);
  return mesh;
}

// The visible triangle edges, from start to end coordinates.
std::set<std::array<double, 6>> VisibleEdges(vtkPolyData* mesh)
{
  const auto primitives = vtkCellGraphicsPrimitiveMap::ProcessPolygons(mesh);
  std::set<std::array<double, 6>> edges;
  for (vtkIdType t = 0; t < primitives.EdgeArray->GetNumberOfValues(); ++t)
  {
    const int mask = primitives.EdgeArray->GetValue(t);
    for (int e = 0; e < 3; ++e)
    {
      if (mask & (1 << e))
      {
        std::array<double, 6> edge;
        mesh->GetPoint(primitives.VertexIDs->GetValue(3 * t + e), edge.data());
        mesh->GetPoint(primitives.VertexIDs->GetValue(3 * t + (e + 1) % 3), edge.data() + 3);
        edges.insert(edge);
      }
    }
  }
  return edges;
}
}

int TestCellGraphicsPrimitiveMapEdgeFlags(int, char*[])
{
  // 1. The edge after a repeated vertex is visible although the first copy hides its edge.
  // 2. The edge after a repeated vertex is hidden although the first copy shows its edge.
  // 3. The closing edge follows a repeated vertex, then a copy of the first vertex.
  // 4. A pentagon without repeated vertices whose visible edge has a flag of 255.
  const auto repeated = MakePolygons({
    { { 0, 1 }, { 1, 1 }, { 2, 0 }, { 2, 1 }, { 3, 0 }, { 4, 1 }, { 5, 1 } },
    { { 0, 1 }, { 1, 1 }, { 2, 1 }, { 2, 0 }, { 3, 0 }, { 4, 1 }, { 5, 1 } },
    { { 0, 1 }, { 1, 1 }, { 2, 1 }, { 3, 0 }, { 4, 1 }, { 5, 0 }, { 5, 1 }, { 0, 0 } },
    { { 0, 0 }, { 1, 255 }, { 2, 0 }, { 3, 0 }, { 4, 0 } },
  });
  const auto expected = MakePolygons({
    { { 0, 1 }, { 1, 1 }, { 2, 1 }, { 3, 0 }, { 4, 1 }, { 5, 1 } },
    { { 0, 1 }, { 1, 1 }, { 2, 0 }, { 3, 0 }, { 4, 1 }, { 5, 1 } },
    { { 0, 1 }, { 1, 1 }, { 2, 1 }, { 3, 0 }, { 4, 1 }, { 5, 1 } },
    { { 0, 0 }, { 1, 1 }, { 2, 0 }, { 3, 0 }, { 4, 0 } },
  });

  const auto reference = VisibleEdges(expected);
  // One visible edge per point whose flag is set.
  if (reference.size() != 15)
  {
    std::cerr << "Expected 15 visible edges, got " << reference.size() << "\n";
    return EXIT_FAILURE;
  }
  if (VisibleEdges(repeated) != reference)
  {
    std::cerr << "Repeated vertices change the visible edges\n";
    return EXIT_FAILURE;
  }
  return EXIT_SUCCESS;
}
