// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
// Check that the plane cutters orient their output cells along the plane
// normal, and that the normals they generate are the plane normal. For cuts of
// polygons, check that the plane normal points to the left of the lines.
#include "vtk3DLinearGridPlaneCutter.h"
#include "vtkCellArray.h"
#include "vtkCellType.h"
#include "vtkDataArray.h"
#include "vtkDoubleArray.h"
#include "vtkFlyingEdgesPlaneCutter.h"
#include "vtkIdList.h"
#include "vtkImageData.h"
#include "vtkMath.h"
#include "vtkNew.h"
#include "vtkPlane.h"
#include "vtkPlaneCutter.h"
#include "vtkPointData.h"
#include "vtkPoints.h"
#include "vtkPolyData.h"
#include "vtkPolyDataPlaneCutter.h"
#include "vtkStringFormatter.h"
#include "vtkStructuredDataPlaneCutter.h"
#include "vtkStructuredGrid.h"
#include "vtkUnstructuredGrid.h"

#include <array>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <string>
#include <vector>

namespace
{
struct TestCell
{
  const char* Name;
  int Type;
  std::vector<std::array<double, 3>> Points;
};

vtkSmartPointer<vtkUnstructuredGrid> MakeGrid(const TestCell& testCell)
{
  vtkNew<vtkPoints> points;
  std::vector<vtkIdType> pointIds;
  pointIds.reserve(testCell.Points.size());
  for (const auto& point : testCell.Points)
  {
    pointIds.push_back(points->InsertNextPoint(point.data()));
  }
  auto grid = vtkSmartPointer<vtkUnstructuredGrid>::New();
  grid->SetPoints(points);
  grid->InsertNextCell(testCell.Type, static_cast<vtkIdType>(pointIds.size()), pointIds.data());
  return grid;
}

void GetCenter(vtkDataSet* dataSet, double center[3])
{
  double bounds[6];
  dataSet->GetBounds(bounds);
  for (int i = 0; i < 3; ++i)
  {
    center[i] = 0.5 * (bounds[2 * i] + bounds[2 * i + 1]);
  }
}

// Plane normals: the cyclic permutations of (1, 0.32, 0.3) with every
// combination of signs, so that no plane goes through a point of the cells.
std::vector<std::array<double, 3>> GetPlaneNormals()
{
  const double base[3] = { 1.0, 0.32, 0.3 };
  std::vector<std::array<double, 3>> normals;
  normals.reserve(3 * 8);
  for (int rotation = 0; rotation < 3; ++rotation)
  {
    for (int signs = 0; signs < 8; ++signs)
    {
      std::array<double, 3> normal;
      for (int c = 0; c < 3; ++c)
      {
        normal[c] = base[(c + rotation) % 3] * (((signs >> c) & 1) ? -1.0 : 1.0);
      }
      vtkMath::Normalize(normal.data());
      normals.push_back(normal);
    }
  }
  return normals;
}

// Count the cells of the output that do not face the plane normal, and the
// points whose generated normal is not the plane normal.
bool CheckOutput(vtkPolyData* output, const double planeNormal[3], vtkIdType& numberOfCells)
{
  if (!output)
  {
    std::cerr << "The output is not a vtkPolyData." << std::endl;
    return false;
  }
  vtkDataArray* normals = output->GetPointData()->GetNormals();
  if (!normals)
  {
    std::cerr << "The output has no normals." << std::endl;
    return false;
  }
  for (vtkIdType pointId = 0; pointId < output->GetNumberOfPoints(); ++pointId)
  {
    double normal[3];
    normals->GetTuple(pointId, normal);
    if (vtkMath::Dot(normal, planeNormal) < 0.999)
    {
      std::cerr << "The normal of point " << pointId << " is not the plane normal." << std::endl;
      return false;
    }
  }
  vtkCellArray* polys = output->GetPolys();
  vtkNew<vtkIdList> pointIds;
  for (vtkIdType cellId = 0; cellId < polys->GetNumberOfCells(); ++cellId)
  {
    polys->GetCellAtId(cellId, pointIds);
    const vtkIdType numberOfPoints = pointIds->GetNumberOfIds();
    double cellNormal[3] = { 0.0, 0.0, 0.0 }; // Newell's method
    for (vtkIdType i = 0; i < numberOfPoints; ++i)
    {
      double p0[3], p1[3];
      output->GetPoint(pointIds->GetId(i), p0);
      output->GetPoint(pointIds->GetId((i + 1) % numberOfPoints), p1);
      cellNormal[0] += (p0[1] - p1[1]) * (p0[2] + p1[2]);
      cellNormal[1] += (p0[2] - p1[2]) * (p0[0] + p1[0]);
      cellNormal[2] += (p0[0] - p1[0]) * (p0[1] + p1[1]);
    }
    if (vtkMath::Dot(cellNormal, planeNormal) <= 0.0)
    {
      std::cerr << "Cell " << cellId << " does not face the plane normal." << std::endl;
      return false;
    }
  }
  numberOfCells += polys->GetNumberOfCells();
  return true;
}

using CheckFunction = std::function<bool(vtkPolyData*, const double*, vtkIdType&)>;

// Cut through `center` with every plane normal and three offsets along it.
bool TestCuts(const std::string& name, const double center[3],
  const std::function<vtkPolyData*(vtkPlane*)>& cut, const CheckFunction& check = CheckOutput)
{
  vtkIdType numberOfCells = 0;
  for (const auto& normal : GetPlaneNormals())
  {
    for (int level = -1; level <= 1; ++level)
    {
      vtkNew<vtkPlane> plane;
      plane->SetNormal(normal.data());
      plane->SetOrigin(center[0] + 0.07 * level * normal[0], center[1] + 0.07 * level * normal[1],
        center[2] + 0.07 * level * normal[2]);
      if (!check(cut(plane), normal.data(), numberOfCells))
      {
        std::cerr << "Failed: " << name << std::endl;
        return false;
      }
    }
  }
  if (numberOfCells == 0)
  {
    std::cerr << "Failed: " << name << " produced no cells." << std::endl;
    return false;
  }
  return true;
}

bool TestUnstructuredGrids()
{
  const std::vector<TestCell> testCells = {
    { "tetra", VTK_TETRA, { { 0, 0, 0 }, { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } } },
    { "hexahedron", VTK_HEXAHEDRON,
      { { 0, 0, 0 }, { 1, 0, 0 }, { 1, 1, 0 }, { 0, 1, 0 }, { 0, 0, 1 }, { 1, 0, 1 }, { 1, 1, 1 },
        { 0, 1, 1 } } },
    { "voxel", VTK_VOXEL,
      { { 0, 0, 0 }, { 1, 0, 0 }, { 0, 1, 0 }, { 1, 1, 0 }, { 0, 0, 1 }, { 1, 0, 1 }, { 0, 1, 1 },
        { 1, 1, 1 } } },
    { "wedge", VTK_WEDGE,
      { { 0, 0, 0 }, { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 }, { 1, 0, 1 }, { 0, 1, 1 } } },
    { "pyramid", VTK_PYRAMID,
      { { 0, 0, 0 }, { 1, 0, 0 }, { 1, 1, 0 }, { 0, 1, 0 }, { 0.5, 0.5, 1 } } },
    // not linear, so vtkPlaneCutter uses its generic path
    { "quadratic tetra", VTK_QUADRATIC_TETRA,
      { { 0, 0, 0 }, { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 }, { 0.5, 0, 0 }, { 0.5, 0.5, 0 },
        { 0, 0.5, 0 }, { 0, 0, 0.5 }, { 0.5, 0, 0.5 }, { 0, 0.5, 0.5 } } },
  };

  bool success = true;
  for (const auto& testCell : testCells)
  {
    auto grid = MakeGrid(testCell);
    double center[3];
    GetCenter(grid, center);
    if (testCell.Type != VTK_QUADRATIC_TETRA)
    {
      for (int generateTriangles = 0; generateTriangles < 2; ++generateTriangles)
      {
        vtkNew<vtk3DLinearGridPlaneCutter> cutter;
        cutter->SetInputData(grid);
        cutter->SetComputeNormals(true);
        cutter->SetGenerateTriangles(generateTriangles);
        success &= TestCuts(std::string("vtk3DLinearGridPlaneCutter, ") + testCell.Name +
            (generateTriangles ? ", triangles" : ", polygons"),
          center,
          [&](vtkPlane* plane)
          {
            cutter->SetPlane(plane);
            cutter->Update();
            return vtkPolyData::SafeDownCast(cutter->GetOutputDataObject(0));
          });
      }
    }
    vtkNew<vtkPlaneCutter> cutter;
    cutter->SetInputData(grid);
    cutter->SetComputeNormals(true);
    success &= TestCuts(std::string("vtkPlaneCutter, ") + testCell.Name, center,
      [&](vtkPlane* plane)
      {
        cutter->SetPlane(plane);
        cutter->Update();
        return vtkPolyData::SafeDownCast(cutter->GetOutputDataObject(0));
      });
  }
  return success;
}

bool TestStructuredData()
{
  vtkNew<vtkPoints> points;
  for (int k = 0; k < 2; ++k)
  {
    for (int j = 0; j < 2; ++j)
    {
      for (int i = 0; i < 2; ++i)
      {
        points->InsertNextPoint(i, j, k);
      }
    }
  }
  vtkNew<vtkStructuredGrid> structuredGrid;
  structuredGrid->SetDimensions(2, 2, 2);
  structuredGrid->SetPoints(points);

  vtkNew<vtkImageData> image;
  image->SetDimensions(2, 2, 2);
  vtkNew<vtkDoubleArray> scalars;
  scalars->SetName("scalars");
  scalars->SetNumberOfValues(8);
  scalars->Fill(0.0);
  image->GetPointData()->SetScalars(scalars);

  const double center[3] = { 0.5, 0.5, 0.5 };
  bool success = true;
  for (int generatePolygons = 0; generatePolygons < 2; ++generatePolygons)
  {
    for (vtkDataSet* input :
      { static_cast<vtkDataSet*>(structuredGrid), static_cast<vtkDataSet*>(image) })
    {
      vtkNew<vtkStructuredDataPlaneCutter> cutter;
      cutter->SetInputData(input);
      cutter->SetComputeNormals(true);
      cutter->SetGeneratePolygons(generatePolygons);
      success &= TestCuts(std::string("vtkStructuredDataPlaneCutter, ") + input->GetClassName() +
          (generatePolygons ? ", polygons" : ", triangles"),
        center,
        [&](vtkPlane* plane)
        {
          cutter->SetPlane(plane);
          cutter->Update();
          return vtkPolyData::SafeDownCast(cutter->GetOutputDataObject(0));
        });
    }
  }

  vtkNew<vtkFlyingEdgesPlaneCutter> cutter;
  cutter->SetInputData(image);
  cutter->SetComputeNormals(true);
  success &= TestCuts("vtkFlyingEdgesPlaneCutter", center,
    [&](vtkPlane* plane)
    {
      cutter->SetPlane(plane);
      cutter->Update();
      return cutter->GetOutput();
    });
  return success;
}

// A regular hexagon in the plane z = 0, starting at its point `firstPoint`,
// counterclockwise around +z or clockwise.
vtkSmartPointer<vtkPolyData> MakeHexagon(int firstPoint, bool counterClockwise)
{
  vtkNew<vtkPoints> points;
  std::array<vtkIdType, 6> pointIds;
  for (int i = 0; i < 6; ++i)
  {
    const int index = counterClockwise ? firstPoint + i : firstPoint - i;
    const double angle = vtkMath::Pi() / 3.0 * index;
    pointIds[i] = points->InsertNextPoint(std::cos(angle), std::sin(angle), 0.0);
  }
  vtkNew<vtkCellArray> polys;
  polys->InsertNextCell(6, pointIds.data());
  auto hexagon = vtkSmartPointer<vtkPolyData>::New();
  hexagon->SetPoints(points);
  hexagon->SetPolys(polys);
  return hexagon;
}

// Check that the plane normal points to the left of each line, when looking
// down the normal of the polygon that was cut.
bool CheckLines(vtkPolyData* output, const double planeNormal[3], const double polygonNormal[3],
  vtkIdType& numberOfLines)
{
  if (!output)
  {
    std::cerr << "The output is not a vtkPolyData." << std::endl;
    return false;
  }
  vtkCellArray* lines = output->GetLines();
  vtkNew<vtkIdList> pointIds;
  for (vtkIdType lineId = 0; lineId < lines->GetNumberOfCells(); ++lineId)
  {
    lines->GetCellAtId(lineId, pointIds);
    double p0[3], p1[3], direction[3], left[3];
    output->GetPoint(pointIds->GetId(0), p0);
    output->GetPoint(pointIds->GetId(pointIds->GetNumberOfIds() - 1), p1);
    vtkMath::Subtract(p1, p0, direction);
    vtkMath::Cross(polygonNormal, direction, left);
    if (vtkMath::Dot(left, planeNormal) <= 0.0)
    {
      std::cerr << "The plane normal is not on the left of line " << lineId << "." << std::endl;
      return false;
    }
  }
  numberOfLines += lines->GetNumberOfCells();
  return true;
}

bool TestPolyData()
{
  const double center[3] = { 0.0, 0.0, 0.0 };
  bool success = true;
  for (int counterClockwise = 0; counterClockwise < 2; ++counterClockwise)
  {
    const double polygonNormal[3] = { 0.0, 0.0, counterClockwise ? 1.0 : -1.0 };
    auto checkLines = [&](vtkPolyData* output, const double* planeNormal, vtkIdType& numberOfLines)
    { return CheckLines(output, planeNormal, polygonNormal, numberOfLines); };
    for (int firstPoint = 0; firstPoint < 6; ++firstPoint)
    {
      auto hexagon = MakeHexagon(firstPoint, counterClockwise);
      const std::string suffix = std::string(", hexagon from point ") + vtk::to_string(firstPoint) +
        (counterClockwise ? ", counterclockwise" : ", clockwise");

      vtkNew<vtkPolyDataPlaneCutter> cutter;
      cutter->SetInputData(hexagon);
      success &= TestCuts(
        "vtkPolyDataPlaneCutter" + suffix, center,
        [&](vtkPlane* plane)
        {
          cutter->SetPlane(plane);
          cutter->Update();
          return cutter->GetOutput();
        },
        checkLines);

      vtkNew<vtkPlaneCutter> planeCutter;
      planeCutter->SetInputData(hexagon);
      success &= TestCuts(
        "vtkPlaneCutter" + suffix, center,
        [&](vtkPlane* plane)
        {
          planeCutter->SetPlane(plane);
          planeCutter->Update();
          return vtkPolyData::SafeDownCast(planeCutter->GetOutputDataObject(0));
        },
        checkLines);
    }
  }
  return success;
}
}

int TestPlaneCutterOrientation(int, char*[])
{
  bool success = TestUnstructuredGrids();
  success &= TestStructuredData();
  success &= TestPolyData();
  return success ? EXIT_SUCCESS : EXIT_FAILURE;
}
