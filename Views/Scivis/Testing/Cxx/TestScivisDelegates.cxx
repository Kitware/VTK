// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// Geometry and mapper delegates: a surface representation draws what its geometry
// delegate gives, with its mapper delegate following the coloring; a volume
// representation draws with its mapper delegate, given the array to draw.

#include "ScivisTestUtilities.h"
#include "vtkAbstractVolumeMapper.h"
#include "vtkActor.h"
#include "vtkCallbackCommand.h"
#include "vtkCellData.h"
#include "vtkDataObject.h"
#include "vtkElevationFilter.h"
#include "vtkExecutive.h"
#include "vtkIdTypeArray.h"
#include "vtkInformation.h"
#include "vtkNew.h"
#include "vtkObjectFactory.h"
#include "vtkPlaneSource.h"
#include "vtkPointData.h"
#include "vtkPolyData.h"
#include "vtkPolyDataMapper.h"
#include "vtkRTAnalyticSource.h"
#include "vtkRenderWindow.h"
#include "vtkScivisView.h"
#include "vtkSelection.h"
#include "vtkSelectionNode.h"
#include "vtkSphereSource.h"
#include "vtkSurfaceRepresentation.h"
#include "vtkTriangleFilter.h"
#include "vtkVolume.h"
#include "vtkVolumeRepresentation.h"

#include <cstring>

namespace
{
// A volume mapper that draws nothing and counts how often it was asked to.
class CountingVolumeMapper : public vtkAbstractVolumeMapper
{
public:
  static CountingVolumeMapper* New();
  vtkTypeMacro(CountingVolumeMapper, vtkAbstractVolumeMapper);
  void Render(vtkRenderer*, vtkVolume*) override { ++this->Renders; }
  int Renders = 0;

protected:
  CountingVolumeMapper() = default;
  ~CountingVolumeMapper() override = default;
};
vtkStandardNewMacro(CountingVolumeMapper);

// Exercise an update failure after the delegate has already produced valid output.
class FailableElevation : public vtkElevationFilter
{
public:
  static FailableElevation* New();
  vtkTypeMacro(FailableElevation, vtkElevationFilter);
  vtkSetMacro(Fail, bool);

protected:
  int RequestData(
    vtkInformation* request, vtkInformationVector** in, vtkInformationVector* out) override
  {
    return this->Fail ? 0 : this->Superclass::RequestData(request, in, out);
  }

private:
  bool Fail = false;
};
vtkStandardNewMacro(FailableElevation);

bool Named(const char* a, const char* b)
{
  return a && b && std::strcmp(a, b) == 0;
}

int TestSurfaceDelegates()
{
  vtkNew<vtkSphereSource> sphere;
  vtkNew<vtkSurfaceRepresentation> surface;
  surface->SetInputConnection(sphere->GetOutputPort());

  // The geometry delegate runs in place of the geometry filter: here it adds an
  // array the input does not have, and the range comes from the surface drawn.
  vtkNew<FailableElevation> elevation;
  surface->SetGeometryDelegate(elevation);
  CHECK(surface->GetGeometryDelegate() == elevation.GetPointer(), "the delegate was not kept");
  surface->Update();
  double range[2];
  CHECK(surface->GetDataRange("Elevation", vtkDataObject::FIELD_ASSOCIATION_POINTS, range),
    "no range for an array only the delegate's surface has");
  CHECK(range[0] >= 0.0 && range[1] <= 1.0 && range[0] < range[1],
    "the delegate's range is " << range[0] << " to " << range[1]);
  auto* drawn =
    vtkPolyData::SafeDownCast(surface->GetActor()->GetMapper()->GetInputDataObject(0, 0));
  CHECK(
    drawn && drawn->GetPointData()->GetArray("Elevation"), "the delegate's surface is not drawn");

  // The mapper delegate draws in place of the built-in mapper, the same surface,
  // colored as the representation says.
  vtkNew<vtkPolyDataMapper> mapper;
  surface->SetMapperDelegate(mapper);
  CHECK(
    surface->GetActor()->GetMapper() == mapper.GetPointer(), "the actor does not use the delegate");
  surface->ColorByPointArray("Elevation");
  surface->Update();
  CHECK(mapper->GetInputDataObject(0, 0) == drawn, "the delegate is not given the surface");
  CHECK(drawn->GetPointData()->GetArray(0) != drawn->GetPointData()->GetArray("Elevation"),
    "the test needs a named array other than array zero");
  CHECK(mapper->GetArrayAccessMode() == VTK_GET_ARRAY_BY_NAME, "the delegate still selects by ID");
  CHECK(mapper->GetScalarVisibility(), "coloring by an array did not reach the delegate");
  CHECK(Named(mapper->GetArrayName(), "Elevation"), "the delegate does not draw the array");
  CHECK(mapper->GetScalarMode() == VTK_SCALAR_MODE_USE_POINT_FIELD_DATA,
    "the delegate's scalar mode is " << mapper->GetScalarMode());
  CHECK(mapper->GetLookupTable() == surface->GetColorMap(), "the delegate has another color map");
  surface->ColorBySolidColor();
  surface->Update();
  CHECK(!mapper->GetScalarVisibility(), "a solid color did not reach the delegate");

  vtkNew<vtkCallbackCommand> expectedError;
  elevation->GetExecutive()->AddObserver(vtkCommand::ErrorEvent, expectedError);
  auto tag = surface->GetExecutive()->AddObserver(vtkCommand::ErrorEvent, expectedError);
  elevation->SetFail(true);
  CHECK(!surface->Update(), "the geometry delegate's failure was lost");
  surface->GetExecutive()->RemoveObserver(tag);
  CHECK(mapper->GetNumberOfInputConnections(0) == 0, "the delegate retained stale geometry");

  // Without delegates, the built-in stages are back.
  surface->SetMapperDelegate(nullptr);
  CHECK(surface->GetActor()->GetMapper()->GetNumberOfInputConnections(0) == 0,
    "the built-in mapper retained stale geometry");
  surface->SetGeometryDelegate(nullptr);
  CHECK(surface->GetActor()->GetMapper() != mapper.GetPointer(), "the delegate is still drawing");
  surface->Update();
  CHECK(!surface->GetDataRange("Elevation", vtkDataObject::FIELD_ASSOCIATION_POINTS, range),
    "the geometry filter's surface has the delegate's array");
  return EXIT_SUCCESS;
}

int TestDelegatePick()
{
  vtkNew<vtkPlaneSource> plane;
  plane->SetXResolution(2);
  plane->Update();
  vtkNew<vtkTriangleFilter> triangles;
  vtkNew<vtkSurfaceRepresentation> surface;
  surface->SetInputDataObject(plane->GetOutput());
  surface->SetGeometryDelegate(triangles);
  surface->Update();

  // Triangle 1 belongs to input quad 0. Without a mapping it must not pick quad 1.
  vtkNew<vtkIdTypeArray> ids;
  ids->InsertNextValue(1);
  vtkNew<vtkSelectionNode> node;
  node->SetContentType(vtkSelectionNode::INDICES);
  node->SetFieldType(vtkSelectionNode::CELL);
  node->GetProperties()->Set(vtkSelectionNode::PROP(), surface->GetActor());
  node->SetSelectionList(ids);
  vtkNew<vtkSelection> pick;
  pick->AddNode(node);
  surface->Select(nullptr, pick);
  CHECK(
    surface->GetCurrentSelection()->GetNumberOfNodes() == 0, "unmapped triangle selected a quad");

  vtkNew<vtkIdTypeArray> originalIds;
  originalIds->SetName("vtkOriginalCellIds");
  originalIds->InsertNextValue(0);
  originalIds->InsertNextValue(1);
  plane->GetOutput()->GetCellData()->AddArray(originalIds);
  surface->Update();
  surface->Select(nullptr, pick);
  CHECK(surface->GetCurrentSelection()->GetNumberOfNodes() == 1, "mapped pick was discarded");
  auto* mapped =
    vtkIdTypeArray::SafeDownCast(surface->GetCurrentSelection()->GetNode(0)->GetSelectionList());
  CHECK(mapped && mapped->GetNumberOfValues() == 1 && mapped->GetValue(0) == 0,
    "triangle 1 did not select quad 0");
  return EXIT_SUCCESS;
}

int TestVolumeDelegate()
{
  vtkNew<vtkScivisView> view;
  view->GetRenderWindow()->SetOffScreenRendering(true);
  view->GetRenderWindow()->SetSize(64, 64);

  vtkNew<vtkRTAnalyticSource> wavelet;
  wavelet->SetWholeExtent(-4, 4, -4, 4, -4, 4);
  vtkNew<vtkVolumeRepresentation> volume;
  volume->SetInputConnection(wavelet->GetOutputPort());
  vtkNew<CountingVolumeMapper> mapper;
  volume->SetMapperDelegate(mapper);
  CHECK(volume->GetMapperDelegate() == mapper.GetPointer(), "the delegate was not kept");
  CHECK(volume->GetVolume()->GetMapper() == mapper.GetPointer(),
    "the volume does not use the delegate");
  CHECK(mapper->GetClippingPlanes() == volume->GetClippingPlanes(),
    "the delegate has other clipping planes");

  volume->ColorByPointArray("RTData");
  view->AddRepresentation(volume);
  view->Render();
  CHECK(mapper->GetInputDataObject(0, 0) && mapper->GetInputDataObject(0, 0)->IsA("vtkImageData"),
    "the delegate is not given the input");
  CHECK(Named(mapper->GetArrayName(), "RTData"), "the delegate does not draw the array");
  CHECK(mapper->GetScalarMode() == VTK_SCALAR_MODE_USE_POINT_FIELD_DATA,
    "the delegate's scalar mode is " << mapper->GetScalarMode());
  CHECK(mapper->Renders > 0, "the delegate was not asked to draw");

  volume->SetMapperDelegate(nullptr);
  CHECK(volume->GetVolume()->GetMapper() != mapper.GetPointer(), "the delegate is still drawing");
  return EXIT_SUCCESS;
}
}

int TestScivisDelegates(int, char*[])
{
  if (TestSurfaceDelegates() != EXIT_SUCCESS || TestDelegatePick() != EXIT_SUCCESS ||
    TestVolumeDelegate() != EXIT_SUCCESS)
  {
    return EXIT_FAILURE;
  }
  return EXIT_SUCCESS;
}
