// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// Verifies that a view's time reaches the pipelines it shows: data
// representations ask their inputs for the view time, temporal inputs
// re-execute when it changes and static ones do not, the view reports the time
// steps of its data, and resetting the time goes back to the default.

#include "ScivisTestUtilities.h"
#include "vtkCallbackCommand.h"
#include "vtkCommand.h"
#include "vtkDataObject.h"
#include "vtkInformation.h"
#include "vtkInformationVector.h"
#include "vtkNew.h"
#include "vtkObjectFactory.h"
#include "vtkPoints.h"
#include "vtkPolyData.h"
#include "vtkPolyDataAlgorithm.h"
#include "vtkRenderWindow.h"
#include "vtkScivisView.h"
#include "vtkSphereSource.h"
#include "vtkStreamingDemandDrivenPipeline.h"
#include "vtkSurfaceRepresentation.h"

#include <algorithm>
#include <vector>

namespace
{
// One point at x = the time it was asked for (or its first step when asked for
// none), with the time steps given to it.
class TemporalPointSource : public vtkPolyDataAlgorithm
{
public:
  static TemporalPointSource* New();
  vtkTypeMacro(TemporalPointSource, vtkPolyDataAlgorithm);

  std::vector<double> Steps;
  int Executions = 0;
  double LastTime = -1;

protected:
  TemporalPointSource() { this->SetNumberOfInputPorts(0); }

  int RequestInformation(
    vtkInformation*, vtkInformationVector**, vtkInformationVector* out) override
  {
    using SDDP = vtkStreamingDemandDrivenPipeline;
    vtkInformation* info = out->GetInformationObject(0);
    info->Set(SDDP::TIME_STEPS(), this->Steps.data(), static_cast<int>(this->Steps.size()));
    double range[2] = { this->Steps.front(), this->Steps.back() };
    info->Set(SDDP::TIME_RANGE(), range, 2);
    return 1;
  }

  int RequestData(vtkInformation*, vtkInformationVector**, vtkInformationVector* out) override
  {
    using SDDP = vtkStreamingDemandDrivenPipeline;
    vtkInformation* info = out->GetInformationObject(0);
    const double t =
      info->Has(SDDP::UPDATE_TIME_STEP()) ? info->Get(SDDP::UPDATE_TIME_STEP()) : this->Steps[0];
    vtkPolyData* output = vtkPolyData::GetData(out);
    vtkNew<vtkPoints> points;
    points->InsertNextPoint(t, 0, 0);
    output->SetPoints(points);
    output->GetInformation()->Set(vtkDataObject::DATA_TIME_STEP(), t);
    this->Executions++;
    this->LastTime = t;
    return 1;
  }
};
vtkStandardNewMacro(TemporalPointSource);

void CountExecutions(vtkObject*, unsigned long, void* clientData, void*)
{
  ++*static_cast<int*>(clientData);
}
}

int TestScivisViewTime(int, char*[])
{
  vtkNew<vtkScivisView> view;
  view->GetRenderWindow()->SetOffScreenRendering(true);

  vtkNew<TemporalPointSource> temporal;
  temporal->Steps = { 0, 1, 2, 3 };
  vtkNew<vtkSurfaceRepresentation> temporalRep;
  temporalRep->SetInputConnection(temporal->GetOutputPort());
  view->AddRepresentation(temporalRep);

  vtkNew<vtkSphereSource> sphere;
  int sphereExecutions = 0;
  vtkNew<vtkCallbackCommand> counter;
  counter->SetCallback(CountExecutions);
  counter->SetClientData(&sphereExecutions);
  sphere->AddObserver(vtkCommand::EndEvent, counter);
  vtkNew<vtkSurfaceRepresentation> sphereRep;
  sphereRep->SetInputConnection(sphere->GetOutputPort());
  view->AddRepresentation(sphereRep);

  // No view time: the pipeline produces its default.
  CHECK(!view->GetViewTimeValid(), "the view time is set before anything set it");
  view->Update();
  CHECK(temporal->LastTime == 0, "without a view time, got time " << temporal->LastTime);
  CHECK(temporalRep->HasTemporalInput(), "the temporal input was not recognized");
  CHECK(!sphereRep->HasTemporalInput(), "a sphere was taken for temporal data");

  // Time steps and range come from what the view shows.
  vtkNew<TemporalPointSource> other;
  other->Steps = { 2.5, 4 };
  vtkNew<vtkSurfaceRepresentation> otherRep;
  otherRep->SetInputConnection(other->GetOutputPort());
  otherRep->SetVisibility(false);
  view->AddRepresentation(otherRep);
  const std::vector<double> expected = { 0, 1, 2, 2.5, 3, 4 };
  CHECK(view->GetTimeSteps() == expected, "wrong time steps");
  double range[2];
  CHECK(view->GetTimeRange(range) && range[0] == 0 && range[1] == 4, "wrong time range");

  // Setting the time re-executes the temporal pipeline, not the static one.
  view->Update();
  const int sphereBefore = sphereExecutions;
  const int temporalBefore = temporal->Executions;
  view->SetViewTime(2);
  view->Update();
  CHECK(temporal->LastTime == 2, "asked for time 2, got " << temporal->LastTime);
  CHECK(temporal->Executions == temporalBefore + 1, "the temporal source did not run once");
  CHECK(other->LastTime == 2, "the hidden representation did not follow the view time");
  CHECK(temporalRep->GetUpdateTime() == 2 && temporalRep->GetUpdateTimeValid(),
    "the representation was not given the view time");
  CHECK(sphereExecutions == sphereBefore, "static data re-executed for a time change");
  double bounds[6];
  CHECK(temporalRep->GetBounds(bounds) && bounds[0] == 2, "the drawn data is not at time 2");

  // The same time again changes nothing.
  view->SetViewTime(2);
  view->Update();
  CHECK(temporal->Executions == temporalBefore + 1, "the same time re-executed");

  // Rendering goes through the same path.
  view->SetViewTime(3);
  view->Render();
  CHECK(temporal->LastTime == 3, "Render() did not show time 3");

  // Shortcuts that update the input directly see the requested time too.
  view->SetViewTime(1);
  view->Update();
  temporal->Update();
  CHECK(temporal->LastTime == 1, "a direct update of the input lost the view time");

  // Back to no time: the view stops asking, and the next time the pipeline
  // executes it produces its default.
  view->ResetViewTime();
  view->Update();
  CHECK(!view->GetViewTimeValid() && !temporalRep->GetUpdateTimeValid(), "time still set");
  CHECK(!temporalRep->GetInputInformation(0, 0)->Has(
          vtkStreamingDemandDrivenPipeline::UPDATE_TIME_STEP()),
    "the input is still asked for a time");
  temporal->Modified();
  view->Update();
  CHECK(temporal->LastTime == 0, "after reset, got time " << temporal->LastTime);

  // A representation used on its own takes a time too.
  vtkNew<TemporalPointSource> alone;
  alone->Steps = { 5, 6 };
  vtkNew<vtkSurfaceRepresentation> aloneRep;
  aloneRep->SetInputConnection(alone->GetOutputPort());
  aloneRep->Update();
  aloneRep->SetUpdateTime(6);
  aloneRep->Update();
  CHECK(alone->LastTime == 6, "a lone representation did not ask for its time");

  return EXIT_SUCCESS;
}
