// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// Reads two prisms stacked along z, sharing their middle triangle, and checks that both are read
// as wedges right side out: each encloses a volume of +0.5 from its faces, and the point at its
// center is inside it. The reader builds the lower wedge from the triangle it owns and the upper
// one from the triangle it neighbours.

#include "vtkCell.h"
#include "vtkCellType.h"
#include "vtkCompositeDataIterator.h"
#include "vtkCompositeDataSet.h"
#include "vtkDataObject.h"
#include "vtkMath.h"
#include "vtkNew.h"
#include "vtkOpenFOAMReader.h"
#include "vtkPoints.h"
#include "vtkSmartPointer.h"
#include "vtkTestUtilities.h"
#include "vtkUnstructuredGrid.h"
#include <vtksys/SystemTools.hxx>

#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace
{
// A right triangle at z = 0, 1 and 2: point i + 3 k at corner i of level k.
const double PrismPoints[9][3] = { { 0, 0, 0 }, { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 }, { 1, 0, 1 },
  { 0, 1, 1 }, { 0, 0, 2 }, { 1, 0, 2 }, { 0, 1, 2 } };

// OpenFOAM faces, wound out of their owner: the shared triangle first, then the boundary.
const std::vector<std::vector<int>> PrismFaces = { { 3, 4, 5 },
  // lower prism: bottom, y = 0, x = 0, slanted side
  { 0, 2, 1 }, { 0, 1, 4, 3 }, { 0, 3, 5, 2 }, { 1, 2, 5, 4 },
  // upper prism: top, y = 0, x = 0, slanted side
  { 6, 7, 8 }, { 3, 4, 7, 6 }, { 3, 6, 8, 5 }, { 4, 5, 8, 7 } };
const int PrismFaceOwner[9] = { 0, 0, 0, 0, 0, 1, 1, 1, 1 };

void WriteFoamFile(const std::string& path, const std::string& cls, const std::string& object,
  const std::string& content)
{
  std::ofstream out(path);
  out << "FoamFile\n{\n    version 2.0;\n    format ascii;\n    class " << cls << ";\n    object "
      << object << ";\n}\n"
      << content;
}

// Writes the two prisms as an OpenFOAM case, returns the .foam file name.
std::string WriteCase(const std::string& dir)
{
  const std::string mesh = dir + "/constant/polyMesh";
  vtksys::SystemTools::MakeDirectory(mesh);
  vtksys::SystemTools::MakeDirectory(dir + "/system");
  vtksys::SystemTools::MakeDirectory(dir + "/0");

  std::ostringstream points;
  points << "9\n(\n";
  for (const auto& p : PrismPoints)
  {
    points << "(" << p[0] << " " << p[1] << " " << p[2] << ")\n";
  }
  points << ")\n";
  WriteFoamFile(mesh + "/points", "vectorField", "points", points.str());

  std::ostringstream faces, owner;
  faces << PrismFaces.size() << "\n(\n";
  owner << PrismFaces.size() << "\n(\n";
  for (std::size_t f = 0; f < PrismFaces.size(); ++f)
  {
    faces << PrismFaces[f].size() << "(";
    for (std::size_t i = 0; i < PrismFaces[f].size(); ++i)
    {
      faces << (i ? " " : "") << PrismFaces[f][i];
    }
    faces << ")\n";
    owner << PrismFaceOwner[f] << "\n";
  }
  faces << ")\n";
  owner << ")\n";
  WriteFoamFile(mesh + "/faces", "faceList", "faces", faces.str());
  WriteFoamFile(mesh + "/owner", "labelList", "owner", owner.str());
  WriteFoamFile(mesh + "/neighbour", "labelList", "neighbour", "1\n(\n1\n)\n");
  WriteFoamFile(mesh + "/boundary", "polyBoundaryMesh", "boundary",
    "1\n(\n    walls\n    {\n        type wall;\n        nFaces 8;\n        startFace 1;\n    "
    "}\n)\n");
  WriteFoamFile(dir + "/system/controlDict", "dictionary", "controlDict",
    "application none;\nstartFrom startTime;\nstartTime 0;\nstopAt endTime;\nendTime 1;\n"
    "deltaT 1;\nwriteControl timeStep;\nwriteInterval 1;\n");
  const std::string foam = dir + "/prisms.foam";
  std::ofstream(foam).close();
  return foam;
}

// The first unstructured grid of the reader's output: the internal mesh.
vtkUnstructuredGrid* InternalMesh(vtkDataObject* output)
{
  if (auto grid = vtkUnstructuredGrid::SafeDownCast(output))
  {
    return grid;
  }
  if (auto composite = vtkCompositeDataSet::SafeDownCast(output))
  {
    vtkSmartPointer<vtkCompositeDataIterator> it;
    it.TakeReference(composite->NewIterator());
    for (it->InitTraversal(); !it->IsDoneWithTraversal(); it->GoToNextItem())
    {
      if (auto grid = vtkUnstructuredGrid::SafeDownCast(it->GetCurrentDataObject()))
      {
        return grid;
      }
    }
  }
  return nullptr;
}

// The volume a 3D cell encloses with its faces, positive when they point out of it.
double FaceVolume(vtkCell* cell)
{
  double volume = 0.0;
  for (int face = 0; face < cell->GetNumberOfFaces(); ++face)
  {
    vtkPoints* points = cell->GetFace(face)->GetPoints();
    double p0[3], p1[3], p2[3];
    points->GetPoint(0, p0);
    for (vtkIdType i = 1; i + 1 < points->GetNumberOfPoints(); ++i)
    {
      points->GetPoint(i, p1);
      points->GetPoint(i + 1, p2);
      volume += vtkMath::Determinant3x3(p0, p1, p2) / 6.0;
    }
  }
  return volume;
}
}

int TestOpenFOAMReaderWedge(int argc, char* argv[])
{
  char* tempDir =
    vtkTestUtilities::GetArgOrEnvOrDefault("-T", argc, argv, "VTK_TEMP_DIR", "Testing/Temporary");
  const std::string dir = std::string(tempDir) + "/TestOpenFOAMReaderWedge";
  delete[] tempDir;
  const std::string foam = WriteCase(dir);

  vtkNew<vtkOpenFOAMReader> reader;
  reader->SetFileName(foam.c_str());
  reader->Update();
  vtkUnstructuredGrid* grid = InternalMesh(reader->GetOutputDataObject(0));
  if (!grid || grid->GetNumberOfCells() != 2)
  {
    std::cerr << "expected an internal mesh of 2 cells" << std::endl;
    return EXIT_FAILURE;
  }

  bool ok = true;
  for (vtkIdType cellId = 0; cellId < 2; ++cellId)
  {
    vtkCell* cell = grid->GetCell(cellId);
    if (cell->GetCellType() != VTK_WEDGE)
    {
      std::cerr << "cell " << cellId << " is not a wedge" << std::endl;
      ok = false;
      continue;
    }
    const double volume = FaceVolume(cell);
    if (std::abs(volume - 0.5) > 1e-12)
    {
      std::cerr << "wedge " << cellId << " encloses " << volume << " instead of 0.5"
                << (volume < 0 ? ": it is inside out" : "") << std::endl;
      ok = false;
    }
    // The center of the wedge is inside it, at parametric coordinates (1/3, 1/3, 1/2).
    const double center[3] = { 1.0 / 3.0, 1.0 / 3.0, cellId + 0.5 };
    double closest[3], pcoords[3], dist2, weights[6];
    int subId;
    const int inside = cell->EvaluatePosition(center, closest, subId, pcoords, dist2, weights);
    if (inside != 1 || std::abs(pcoords[2] - 0.5) > 1e-9)
    {
      std::cerr << "the center of wedge " << cellId << " is not inside it" << std::endl;
      ok = false;
    }
  }
  return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
