// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// Converts two boxes that share a face, described as Blueprint polyhedra whose subelements store
// each face once with an arbitrary winding, and checks that the grid stores each face once and
// that both polyhedra are closed and wound outward. The mesh is given as polyhedral and as mixed
// elements, with 32-bit indices, which the grid uses as they are, and with unsigned indices, which
// it copies.

#include "vtkConduitSource.h"
#include "vtkDataObject.h"
#include "vtkDummyController.h"
#include "vtkIdList.h"
#include "vtkLogger.h"
#include "vtkMath.h"
#include "vtkMultiProcessController.h"
#include "vtkNew.h"
#include "vtkPartitionedDataSet.h"
#include "vtkPolyhedronCellArray.h"
#include "vtkUnstructuredGrid.h"

#include <catalyst_conduit.hpp>

#include <cstdlib>
#include <map>
#include <string>
#include <utility>
#include <vector>

#define VERIFY(x, ...)                                                                             \
  if ((x) == false)                                                                                \
  {                                                                                                \
    vtkLogF(ERROR, __VA_ARGS__);                                                                   \
    return false;                                                                                  \
  }

namespace
{
// Two unit boxes side by side along x.
const std::vector<double> X = { 0, 1, 2, 0, 1, 2, 0, 1, 2, 0, 1, 2 };
const std::vector<double> Y = { 0, 0, 0, 1, 1, 1, 0, 0, 0, 1, 1, 1 };
const std::vector<double> Z = { 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1 };

// Each face once. The front and left faces of the first box and the top face of the second are
// wound inward, the others outward from the box they belong to; face 5 is shared.
const std::vector<std::vector<int>> Faces = {
  { 0, 3, 4, 1 },   // 0: bottom of the first box
  { 6, 7, 10, 9 },  // 1: top
  { 0, 6, 7, 1 },   // 2: front, inward
  { 3, 9, 10, 4 },  // 3: back
  { 0, 3, 9, 6 },   // 4: left, inward
  { 1, 4, 10, 7 },  // 5: shared, pointing into the second box
  { 1, 4, 5, 2 },   // 6: bottom of the second box
  { 7, 10, 11, 8 }, // 7: top, inward
  { 1, 2, 8, 7 },   // 8: front
  { 4, 10, 11, 5 }, // 9: back
  { 2, 5, 11, 8 },  // 10: right
};
const std::vector<std::vector<int>> Cells = { { 0, 1, 2, 3, 4, 5 }, { 5, 6, 7, 8, 9, 10 } };

template <typename T>
struct O2M
{
  std::vector<T> Connectivity, Sizes, Offsets;

  explicit O2M(const std::vector<std::vector<int>>& lists)
  {
    for (const auto& list : lists)
    {
      this->Offsets.push_back(static_cast<T>(this->Connectivity.size()));
      this->Sizes.push_back(static_cast<T>(list.size()));
      this->Connectivity.insert(this->Connectivity.end(), list.begin(), list.end());
    }
  }

  void Set(conduit_cpp::Node node)
  {
    node["connectivity"].set_external(this->Connectivity);
    node["sizes"].set_external(this->Sizes);
    node["offsets"].set_external(this->Offsets);
  }
};

vtkSmartPointer<vtkUnstructuredGrid> Convert(const conduit_cpp::Node& mesh)
{
  vtkNew<vtkConduitSource> source;
  source->SetNode(conduit_cpp::c_node(&mesh));
  source->Update();
  auto pds = vtkPartitionedDataSet::SafeDownCast(source->GetOutputDataObject(0));
  return pds && pds->GetNumberOfPartitions() == 1
    ? vtkUnstructuredGrid::SafeDownCast(pds->GetPartition(0))
    : nullptr;
}

template <typename T>
bool TestMesh(bool mixed, const std::string& name)
{
  O2M<T> elements(Cells);
  O2M<T> subelements(Faces);
  std::vector<T> elementShapes(Cells.size(), static_cast<T>(VTK_POLYHEDRON));
  std::vector<T> faceShapes(Faces.size(), static_cast<T>(VTK_QUAD));

  conduit_cpp::Node mesh;
  mesh["coordsets/coords/type"] = "explicit";
  mesh["coordsets/coords/values/x"].set_external(const_cast<double*>(X.data()), X.size());
  mesh["coordsets/coords/values/y"].set_external(const_cast<double*>(Y.data()), Y.size());
  mesh["coordsets/coords/values/z"].set_external(const_cast<double*>(Z.data()), Z.size());
  auto topology = mesh["topologies/mesh"];
  topology["type"] = "unstructured";
  topology["coordset"] = "coords";
  if (mixed)
  {
    topology["elements/shape"] = "mixed";
    topology["elements/shape_map/polyhedral"] = VTK_POLYHEDRON;
    topology["elements/shapes"].set_external(elementShapes);
    topology["subelements/shape"] = "mixed";
    topology["subelements/shape_map/quad"] = VTK_QUAD;
    topology["subelements/shapes"].set_external(faceShapes);
  }
  else
  {
    topology["elements/shape"] = "polyhedral";
    topology["subelements/shape"] = "polygonal";
  }
  elements.Set(topology["elements"]);
  subelements.Set(topology["subelements"]);

  auto grid = Convert(mesh);
  VERIFY(grid != nullptr, "%s: no unstructured grid", name.c_str());
  VERIFY(grid->GetNumberOfCells() == 2, "%s: expected 2 cells, got %lld", name.c_str(),
    static_cast<long long>(grid->GetNumberOfCells()));
  vtkPolyhedronCellArray* polyhedra = grid->GetPolyhedronCellArray();
  VERIFY(polyhedra && polyhedra->Validate(), "%s: invalid polyhedra", name.c_str());
  VERIFY(polyhedra->GetNumberOfFaces() == static_cast<vtkIdType>(Faces.size()),
    "%s: expected %zu stored faces, got %lld", name.c_str(), Faces.size(),
    static_cast<long long>(polyhedra->GetNumberOfFaces()));
  VERIFY(polyhedra->HasSharedFaces(), "%s: the faces are not shared", name.c_str());

  vtkNew<vtkIdList> facePoints;
  for (vtkIdType cellId = 0; cellId < 2; ++cellId)
  {
    VERIFY(grid->GetCellType(cellId) == VTK_POLYHEDRON, "%s: cell %lld is not a polyhedron",
      name.c_str(), static_cast<long long>(cellId));
    std::map<std::pair<vtkIdType, vtkIdType>, int> edges;
    double volume = 0.0;
    for (int face = 0; face < polyhedra->GetCellNumberOfFaces(cellId); ++face)
    {
      polyhedra->GetFacePoints(cellId, face, facePoints);
      const vtkIdType n = facePoints->GetNumberOfIds();
      double p0[3], p1[3], p2[3];
      grid->GetPoint(facePoints->GetId(0), p0);
      for (vtkIdType i = 0; i < n; ++i)
      {
        ++edges[{ facePoints->GetId(i), facePoints->GetId((i + 1) % n) }];
      }
      for (vtkIdType i = 1; i + 1 < n; ++i)
      {
        grid->GetPoint(facePoints->GetId(i), p1);
        grid->GetPoint(facePoints->GetId(i + 1), p2);
        volume += vtkMath::Determinant3x3(p0, p1, p2) / 6.0;
      }
    }
    for (const auto& edge : edges)
    {
      const auto reversed = edges.find({ edge.first.second, edge.first.first });
      VERIFY(edge.second == 1 && reversed != edges.end() && reversed->second == 1,
        "%s: polyhedron %lld is not consistently wound", name.c_str(),
        static_cast<long long>(cellId));
    }
    VERIFY(std::abs(volume - 1.0) < 1e-12, "%s: polyhedron %lld encloses %g, expected 1",
      name.c_str(), static_cast<long long>(cellId), volume);
  }
  return true;
}
}

int TestConduitSourcePolyhedronFaces(int argc, char* argv[])
{
  vtkNew<vtkDummyController> controller;
  controller->Initialize(&argc, &argv);
  vtkMultiProcessController::SetGlobalController(controller);

  bool ok = true;
  for (bool mixed : { false, true })
  {
    const std::string shape = mixed ? "mixed" : "polyhedral";
    ok &= TestMesh<vtkTypeInt32>(mixed, shape + ", int32");
    ok &= TestMesh<unsigned int>(mixed, shape + ", unsigned int");
  }
  vtkMultiProcessController::SetGlobalController(nullptr);
  return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
