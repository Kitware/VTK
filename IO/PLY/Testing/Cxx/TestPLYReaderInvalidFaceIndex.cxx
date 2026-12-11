// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
// Tests that faces referring to vertices outside the vertex element fail the
// read instead of accessing memory outside the point arrays.
#include "vtkCommand.h"
#include "vtkExecutive.h"
#include "vtkNew.h"
#include "vtkPLYReader.h"
#include "vtkPolyData.h"
#include "vtkTestErrorObserver.h"

#include <cstdlib>
#include <iostream>
#include <string>

namespace
{
#define CHECK(condition)                                                                           \
  do                                                                                               \
  {                                                                                                \
    if (!(condition))                                                                              \
    {                                                                                              \
      std::cerr << "Line " << __LINE__ << ": check failed: " #condition << std::endl;              \
      return EXIT_FAILURE;                                                                         \
    }                                                                                              \
  } while (false)

const char* VertexElement = "element vertex 3\n"
                            "property float x\n"
                            "property float y\n"
                            "property float z\n";
const char* Vertices = "0 0 0\n"
                       "1 0 0\n"
                       "0 1 0\n";

// Build a three-vertex, two-face ASCII PLY whose second face uses `index`.
std::string MakePLY(const std::string& index, bool texture, bool facesFirst = false)
{
  std::string faceElement = "element face 2\n"
                            "property list uchar int vertex_indices\n";
  std::string faces = "3 0 1 2";
  std::string badFace = "3 0 1 " + index;
  if (texture)
  {
    faceElement += "property list uchar float texcoord\n";
    faces += " 6 0 0 1 0 0 1";
    badFace += " 6 0.25 0.25 0.5 0.5 0.75 0.75";
  }
  faces += "\n" + badFace + "\n";
  std::string header = "ply\nformat ascii 1.0\n";
  if (facesFirst)
  {
    return header + faceElement + VertexElement + "end_header\n" + faces + Vertices;
  }
  return header + VertexElement + faceElement + "end_header\n" + Vertices + faces;
}

// Read `input` and check that it gives two polygons without errors, or, if
// not `expectValid`, that it fails with an empty output and an index error.
int Read(const std::string& input, bool duplicatePoints, bool expectValid)
{
  vtkNew<vtkPLYReader> reader;
  vtkNew<vtkTest::ErrorObserver> errors;
  reader->AddObserver(vtkCommand::ErrorEvent, errors);
  reader->AddObserver(vtkCommand::WarningEvent, errors);
  reader->GetExecutive()->AddObserver(vtkCommand::ErrorEvent, errors);
  reader->SetDuplicatePointsForFaceTexture(duplicatePoints);
  reader->ReadFromInputStringOn();
  reader->SetInputString(input);
  reader->Update();
  vtkPolyData* output = reader->GetOutput();
  if (expectValid)
  {
    CHECK(!errors->GetError());
    CHECK(output->GetNumberOfPoints() >= 3);
    CHECK(output->GetNumberOfPolys() == 2);
    return EXIT_SUCCESS;
  }
  CHECK(errors->GetError());
  CHECK(errors->GetErrorMessage().find("uses a vertex index outside") != std::string::npos);
  CHECK(output->GetNumberOfPoints() == 0);
  CHECK(output->GetNumberOfPolys() == 0);
  return EXIT_SUCCESS;
}
}

int TestPLYReaderInvalidFaceIndex(int, char*[])
{
  for (bool texture : { false, true })
  {
    for (bool duplicatePoints : { true, false })
    {
      CHECK(Read(MakePLY("2", texture), duplicatePoints, /*expectValid=*/true) == EXIT_SUCCESS);
      for (const char* index : { "3", "-1", "100000000", "-2147483648" })
      {
        CHECK(
          Read(MakePLY(index, texture), duplicatePoints, /*expectValid=*/false) == EXIT_SUCCESS);
      }
    }
  }
  // Faces read before the vertex element have no points to refer to.
  CHECK(Read(MakePLY("2", /*texture=*/false, /*facesFirst=*/true),
          /*duplicatePoints=*/true, /*expectValid=*/false) == EXIT_SUCCESS);
  return EXIT_SUCCESS;
}
