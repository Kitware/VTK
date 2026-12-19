// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * Check that sending a scene again only touches what changed: an unchanged array keeps its state,
 * and a new opacity does not modify the mapper, its lookup table or its input on the client.
 */

#include "vtkActor.h"
#include "vtkCellArray.h"
#include "vtkColorTransferFunction.h"
#include "vtkFloatArray.h"
#include "vtkImageData.h"
#include "vtkImageSlice.h"
#include "vtkImageSliceMapper.h"
#include "vtkNew.h"
#include "vtkPointData.h"
#include "vtkPoints.h"
#include "vtkPolyData.h"
#include "vtkPolyDataMapper.h"
#include "vtkProperty.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkTestSerDesSession.h"
#include "vtkTypeInt64Array.h"
#include "vtkUnsignedCharArray.h"

#include <array>
#include <cstdlib>
#include <iostream>
#include <set>
#include <string>
#include <vector>

namespace
{
#define CHECK(condition)                                                                           \
  if (!(condition))                                                                                \
  {                                                                                                \
    std::cerr << "Line " << __LINE__ << ": check failed: " #condition << std::endl;                \
    return false;                                                                                  \
  }

vtkSmartPointer<vtkPolyData> MakeQuad()
{
  vtkNew<vtkPoints> points;
  points->InsertNextPoint(0, 0, 0);
  points->InsertNextPoint(1, 0, 0);
  points->InsertNextPoint(1, 1, 0);
  points->InsertNextPoint(0, 1, 0);
  vtkNew<vtkCellArray> polys;
  polys->InsertNextCell({ 0, 1, 2, 3 });
  auto quad = vtkSmartPointer<vtkPolyData>::New();
  quad->SetPoints(points);
  quad->SetPolys(polys);
  return quad;
}

// The arrays are reached through datasets and mappers, and have different types.
bool TestUnchangedArrays()
{
  vtkNew<vtkUnsignedCharArray> colors;
  colors->SetName("colors");
  colors->SetNumberOfComponents(3);
  colors->SetNumberOfTuples(4);
  colors->Fill(100);
  vtkNew<vtkTypeInt64Array> labels;
  labels->SetName("labels");
  labels->SetNumberOfTuples(4);
  labels->Fill(10);
  auto quad = MakeQuad();
  quad->GetPointData()->SetScalars(colors);
  quad->GetPointData()->AddArray(labels);
  vtkNew<vtkPolyDataMapper> mapper;
  mapper->SetInputData(quad);
  vtkNew<vtkActor> actor;
  actor->SetMapper(mapper);

  vtkNew<vtkFloatArray> weights;
  weights->SetName("weights");
  weights->SetNumberOfTuples(12);
  weights->Fill(0.5);
  vtkNew<vtkImageData> image;
  image->SetDimensions(4, 3, 1);
  image->GetPointData()->SetScalars(weights);
  vtkNew<vtkImageSliceMapper> sliceMapper;
  sliceMapper->SetInputData(image);
  vtkNew<vtkImageSlice> slice;
  slice->SetMapper(sliceMapper);

  vtkNew<vtkRenderer> renderer;
  renderer->AddActor(actor);
  renderer->AddViewProp(slice);
  vtkNew<vtkRenderWindow> window;
  window->AddRenderer(renderer);

  const std::vector<vtkDataArray*> arrays = { colors, labels, weights,
    quad->GetPoints()->GetData() };
  vtkTestSerDesSession session;
  CHECK(session.Send(window.Get()));
  std::vector<nlohmann::json> states;
  for (auto* array : arrays)
  {
    states.emplace_back(session.GetState(array));
    CHECK(!states.back().empty());
    const auto& names = states.back().at("SuperClassNames");
    CHECK(names.get<std::set<std::string>>().size() == names.size());
  }
  for (int pass = 0; pass < 2; ++pass)
  {
    CHECK(session.Send(window.Get()));
    for (std::size_t i = 0; i < arrays.size(); ++i)
    {
      CHECK(session.GetState(arrays[i]) == states[i]);
    }
  }
  return true;
}

bool TestUnrelatedObjects()
{
  vtkNew<vtkColorTransferFunction> colors;
  colors->AddRGBPoint(0, 0.5, 0.5, 0.5);
  colors->AddRGBPoint(1, 0.8, 0.8, 0.2);
  vtkNew<vtkPolyDataMapper> mapper;
  mapper->SetInputData(MakeQuad());
  mapper->SetLookupTable(colors);
  vtkNew<vtkActor> actor;
  actor->SetMapper(mapper);

  vtkTestSerDesSession session;
  auto received = session.Send(actor.Get());
  CHECK(received && received->GetMapper());
  auto* receivedMapper = received->GetMapper();
  CHECK(receivedMapper->GetLookupTable() && receivedMapper->GetInputDataObject(0, 0));
  auto getMTimes = [receivedMapper]()
  {
    return std::array<vtkMTimeType, 3>{ receivedMapper->GetMTime(),
      receivedMapper->GetLookupTable()->GetMTime(),
      receivedMapper->GetInputDataObject(0, 0)->GetMTime() };
  };
  const auto before = getMTimes();
  actor->GetProperty()->SetOpacity(0.4);
  CHECK(session.Send(actor.Get()) == received);
  CHECK(received->GetProperty()->GetOpacity() == 0.4);
  CHECK(getMTimes() == before);
  return true;
}
}

int TestSceneUpdateSerDes(int, char*[])
{
  bool success = true;
  success &= TestUnchangedArrays();
  success &= TestUnrelatedObjects();
  return success ? EXIT_SUCCESS : EXIT_FAILURE;
}
