// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// Particles reinjected from the same seeds must get their own ParticleId, and
// vtkParticlePathFilter must give each of them its own path, when particles move between ranks.
// The flow is uniform, so a path advances by exactly one unit per time step. The domain is split
// between the ranks along x, and the older particles cross into the next rank while younger
// particles from the same seeds are still behind. With 3 ranks, the middle rank also receives paths
// after sending some away.
//
// The flow also carries an X array, the x coordinate, added before the velocity. Serializing a
// polydata puts the attribute arrays first, so the paths sent between ranks get their arrays in
// another order, and X must still match the path points.

#include "vtkCellArray.h"
#include "vtkCommunicator.h"
#include "vtkDataArray.h"
#include "vtkDoubleArray.h"
#include "vtkIdList.h"
#include "vtkImageAlgorithm.h"
#include "vtkImageData.h"
#include "vtkInformation.h"
#include "vtkInformationVector.h"
#include "vtkIntArray.h"
#include "vtkLogger.h"
#include "vtkMPIController.h"
#include "vtkMath.h"
#include "vtkNew.h"
#include "vtkObjectFactory.h"
#include "vtkParticlePathFilter.h"
#include "vtkParticleTracer.h"
#include "vtkPointData.h"
#include "vtkPoints.h"
#include "vtkPolyData.h"
#include "vtkSmartPointer.h"
#include "vtkStreamingDemandDrivenPipeline.h"

#include <cmath>
#include <cstdlib>
#include <set>
#include <vector>

namespace
{
constexpr int NumberOfSteps = 14;
constexpr int ReinjectionInterval = 4;
constexpr int NumberOfSeeds = 3;
// Particles are injected at steps 0, 4, 8 and 12, and none leaves the domain.
constexpr int NumberOfParticles = NumberOfSeeds * 4;

// A velocity of (1, 0, 0) on [0, 16] x [0, 4], at time steps 0 to NumberOfSteps - 1, and X, the
// x coordinate.
class UniformFlowSource : public vtkImageAlgorithm
{
public:
  static UniformFlowSource* New();
  vtkTypeMacro(UniformFlowSource, vtkImageAlgorithm);

protected:
  UniformFlowSource() { this->SetNumberOfInputPorts(0); }

  int RequestInformation(
    vtkInformation*, vtkInformationVector**, vtkInformationVector* outputVector) override
  {
    vtkInformation* outInfo = outputVector->GetInformationObject(0);
    int extent[6] = { 0, 16, 0, 4, 0, 0 };
    outInfo->Set(vtkStreamingDemandDrivenPipeline::WHOLE_EXTENT(), extent, 6);
    outInfo->Set(vtkAlgorithm::CAN_PRODUCE_SUB_EXTENT(), 1);
    std::vector<double> times(NumberOfSteps);
    for (int t = 0; t < NumberOfSteps; ++t)
    {
      times[t] = t;
    }
    outInfo->Set(vtkStreamingDemandDrivenPipeline::TIME_STEPS(), times.data(), NumberOfSteps);
    double range[2] = { times.front(), times.back() };
    outInfo->Set(vtkStreamingDemandDrivenPipeline::TIME_RANGE(), range, 2);
    return 1;
  }

  int RequestData(
    vtkInformation*, vtkInformationVector**, vtkInformationVector* outputVector) override
  {
    vtkInformation* outInfo = outputVector->GetInformationObject(0);
    vtkImageData* output = vtkImageData::GetData(outInfo);
    output->SetExtent(outInfo->Get(vtkStreamingDemandDrivenPipeline::UPDATE_EXTENT()));
    vtkNew<vtkDoubleArray> velocity;
    velocity->SetName("Velocity");
    velocity->SetNumberOfComponents(3);
    velocity->SetNumberOfTuples(output->GetNumberOfPoints());
    vtkNew<vtkDoubleArray> x;
    x->SetName("X");
    x->SetNumberOfTuples(output->GetNumberOfPoints());
    for (vtkIdType i = 0; i < output->GetNumberOfPoints(); ++i)
    {
      velocity->SetTuple3(i, 1.0, 0.0, 0.0);
      double point[3];
      output->GetPoint(i, point);
      x->SetValue(i, point[0]);
    }
    output->GetPointData()->AddArray(x);
    output->GetPointData()->SetVectors(velocity);
    return 1;
  }
};
vtkStandardNewMacro(UniformFlowSource);

template <class FilterT>
vtkSmartPointer<vtkPolyData> Run(FilterT* filter, vtkMultiProcessController* controller)
{
  for (int t = 0; t < NumberOfSteps; ++t)
  {
    filter->UpdateTimeStep(
      t, controller->GetLocalProcessId(), controller->GetNumberOfProcesses(), 0);
  }
  auto output = vtkSmartPointer<vtkPolyData>::New();
  output->ShallowCopy(filter->GetOutput());
  return output;
}

template <class FilterT>
void Setup(FilterT* filter, UniformFlowSource* source, vtkPolyData* seeds)
{
  filter->SetInputConnection(0, source->GetOutputPort());
  filter->SetInputData(1, seeds);
  filter->SetInputArrayToProcess(0, 0, 0, vtkDataObject::FIELD_ASSOCIATION_POINTS, "Velocity");
  filter->SetStaticSeeds(true);
  filter->SetForceReinjectionEveryNSteps(ReinjectionInterval);
}

// The ParticleIds of all ranks must be 0 to NumberOfParticles - 1, each once, and every rank
// must hold some particles, so that the test does move particles between ranks.
bool CheckTracer(vtkPolyData* output, vtkMultiProcessController* controller, const char* label)
{
  vtkNew<vtkIntArray> localIds;
  vtkDataArray* array = output->GetPointData()->GetArray("ParticleId");
  for (vtkIdType i = 0; array && i < array->GetNumberOfTuples(); ++i)
  {
    localIds->InsertNextValue(static_cast<int>(array->GetTuple1(i)));
  }
  vtkNew<vtkIntArray> allIds;
  controller->AllGatherV(localIds, allIds);
  int localCount = static_cast<int>(localIds->GetNumberOfValues());
  int minCount = 0;
  controller->AllReduce(&localCount, &minCount, 1, vtkCommunicator::MIN_OP);

  std::multiset<int> ids;
  for (vtkIdType i = 0; i < allIds->GetNumberOfValues(); ++i)
  {
    ids.insert(allIds->GetValue(i));
  }
  std::multiset<int> expected;
  for (int id = 0; id < NumberOfParticles; ++id)
  {
    expected.insert(id);
  }
  bool ok = true;
  if (ids != expected)
  {
    vtkLog(ERROR, << label << ": expected ParticleIds 0 to " << NumberOfParticles - 1
                  << ", each once, on all ranks, got " << ids.size() << " ids");
    ok = false;
  }
  if (minCount == 0)
  {
    vtkLog(ERROR, << label << ": a rank has no particles");
    ok = false;
  }
  return ok;
}

// Every path belongs to one particle, has one point per time step since its injection, and
// advances one unit per step. Together, the ranks hold one path per particle. X, interpolated from
// a linear field, is the x coordinate of every point.
bool CheckPaths(vtkPolyData* output, vtkMultiProcessController* controller)
{
  bool ok = true;
  vtkIdType localPaths = output->GetNumberOfLines() + output->GetNumberOfVerts();
  vtkIdType allPaths = 0;
  controller->AllReduce(&localPaths, &allPaths, 1, vtkCommunicator::SUM_OP);
  if (allPaths != NumberOfParticles || output->GetNumberOfVerts() != 0)
  {
    vtkLog(ERROR,
      "Expected " << NumberOfParticles << " paths on all ranks, got " << allPaths << ", "
                  << output->GetNumberOfVerts() << " of them vertices here");
    ok = false;
  }
  if (!output->GetNumberOfLines())
  {
    return ok;
  }
  vtkDataArray* ids = output->GetPointData()->GetArray("ParticleId");
  vtkDataArray* steps = output->GetPointData()->GetArray("InjectionStepId");
  vtkDataArray* x = output->GetPointData()->GetArray("X");
  if (!ids || !steps || !x || x->GetNumberOfComponents() != 1)
  {
    vtkLog(ERROR, "Paths without ParticleId, InjectionStepId or a one-component X");
    return false;
  }
  for (vtkIdType i = 0; i < output->GetNumberOfPoints(); ++i)
  {
    double point[3];
    output->GetPoint(i, point);
    if (std::abs(x->GetTuple1(i) - point[0]) > 1e-6)
    {
      vtkLog(ERROR, "Point " << i << " at x = " << point[0] << " has X = " << x->GetTuple1(i));
      ok = false;
      break;
    }
  }
  vtkNew<vtkIdList> path;
  for (vtkIdType cell = 0; cell < output->GetNumberOfLines(); ++cell)
  {
    output->GetLines()->GetCellAtId(cell, path);
    const vtkIdType first = path->GetId(0);
    const int id = static_cast<int>(ids->GetTuple1(first));
    const int injectionStep = static_cast<int>(steps->GetTuple1(first));
    if (path->GetNumberOfIds() != NumberOfSteps - injectionStep)
    {
      vtkLog(ERROR,
        "Path of particle " << id << " injected at step " << injectionStep << " has "
                            << path->GetNumberOfIds() << " points");
      ok = false;
    }
    for (vtkIdType i = 1; i < path->GetNumberOfIds(); ++i)
    {
      double p0[3], p1[3];
      output->GetPoint(path->GetId(i - 1), p0);
      output->GetPoint(path->GetId(i), p1);
      const double step = std::sqrt(vtkMath::Distance2BetweenPoints(p0, p1));
      if (static_cast<int>(ids->GetTuple1(path->GetId(i))) != id || std::abs(step - 1.0) > 1e-6)
      {
        vtkLog(ERROR,
          "Path of particle " << id << " joins particle " << ids->GetTuple1(path->GetId(i))
                              << " with a step of " << step);
        ok = false;
        break;
      }
    }
  }
  return ok;
}
} // anonymous namespace

int TestPParticleTracerReinjection(int argc, char* argv[])
{
  vtkNew<vtkMPIController> controller;
  controller->Initialize(&argc, &argv);
  vtkMultiProcessController::SetGlobalController(controller);

  vtkNew<UniformFlowSource> source;
  // The seeds need vertex cells: the tracer gathers them from all ranks into an unstructured
  // grid, and vtkAppendFilter does not accept one without cells.
  vtkNew<vtkPolyData> seeds;
  vtkNew<vtkPoints> points;
  vtkNew<vtkCellArray> verts;
  for (int i = 0; i < NumberOfSeeds; ++i)
  {
    verts->InsertNextCell(1);
    verts->InsertCellPoint(points->InsertNextPoint(0.5, 1.0 + i, 0.0));
  }
  seeds->SetPoints(points);
  seeds->SetVerts(verts);

  bool ok = true;

  vtkNew<vtkParticleTracer> tracer;
  ::Setup(tracer.Get(), source, seeds);
  ok &= ::CheckTracer(::Run(tracer.Get(), controller), controller, "vtkParticleTracer");

  vtkNew<vtkParticlePathFilter> pathFilter;
  ::Setup(pathFilter.Get(), source, seeds);
  vtkSmartPointer<vtkPolyData> paths = ::Run(pathFilter.Get(), controller);
  ok &= ::CheckPaths(paths, controller);
  // A second run must give the same output: nothing may carry over from the first run.
  pathFilter->Modified();
  vtkSmartPointer<vtkPolyData> rerunPaths = ::Run(pathFilter.Get(), controller);
  ok &= ::CheckPaths(rerunPaths, controller);
  if (rerunPaths->GetNumberOfPoints() != paths->GetNumberOfPoints())
  {
    vtkLog(ERROR,
      "The second run of vtkParticlePathFilter has "
        << rerunPaths->GetNumberOfPoints() << " points instead of " << paths->GetNumberOfPoints());
    ok = false;
  }

  int localFailure = ok ? 0 : 1;
  int failures = 0;
  controller->AllReduce(&localFailure, &failures, 1, vtkCommunicator::SUM_OP);

  vtkMultiProcessController::SetGlobalController(nullptr);
  controller->Finalize();
  return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
