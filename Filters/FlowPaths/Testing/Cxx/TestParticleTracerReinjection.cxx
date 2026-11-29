// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// Particles reinjected from the same seeds must get their own ParticleId, and
// vtkParticlePathFilter must give each of them its own path. The flow is uniform, so a path
// advances by exactly one unit per time step.

#include "vtkCellArray.h"
#include "vtkDataArray.h"
#include "vtkDoubleArray.h"
#include "vtkIdList.h"
#include "vtkImageAlgorithm.h"
#include "vtkImageData.h"
#include "vtkInformation.h"
#include "vtkInformationVector.h"
#include "vtkLogger.h"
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

// A velocity of (1, 0, 0) on [0, 16] x [0, 4], at time steps 0 to NumberOfSteps - 1.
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
    for (vtkIdType i = 0; i < output->GetNumberOfPoints(); ++i)
    {
      velocity->SetTuple3(i, 1.0, 0.0, 0.0);
    }
    output->GetPointData()->SetVectors(velocity);
    return 1;
  }
};
vtkStandardNewMacro(UniformFlowSource);

template <class FilterT>
vtkSmartPointer<vtkPolyData> Run(FilterT* filter)
{
  for (int t = 0; t < NumberOfSteps; ++t)
  {
    filter->UpdateTimeStep(t);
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

std::multiset<int> ParticleIds(vtkPolyData* output)
{
  std::multiset<int> ids;
  vtkDataArray* array = output->GetPointData()->GetArray("ParticleId");
  for (vtkIdType i = 0; array && i < array->GetNumberOfTuples(); ++i)
  {
    ids.insert(static_cast<int>(array->GetTuple1(i)));
  }
  return ids;
}

bool CheckTracer(vtkPolyData* output, const char* label)
{
  std::multiset<int> ids = ParticleIds(output);
  std::multiset<int> expected;
  for (int id = 0; id < NumberOfParticles; ++id)
  {
    expected.insert(id);
  }
  if (ids != expected)
  {
    vtkLog(ERROR, << label << ": expected ParticleIds 0 to " << NumberOfParticles - 1
                  << ", each once, got " << ids.size() << " ids");
    for (int id : ids)
    {
      vtkLog(ERROR, << "  " << id);
    }
    return false;
  }
  return true;
}

// Every path belongs to one particle, has one point per time step since its injection, and
// advances one unit per step.
bool CheckPaths(vtkPolyData* output)
{
  vtkDataArray* ids = output->GetPointData()->GetArray("ParticleId");
  vtkDataArray* steps = output->GetPointData()->GetArray("InjectionStepId");
  if (!ids || !steps)
  {
    vtkLog(ERROR, "Paths without ParticleId or InjectionStepId");
    return false;
  }
  if (output->GetNumberOfVerts() != 0 || output->GetNumberOfLines() != NumberOfParticles)
  {
    vtkLog(ERROR,
      "Expected " << NumberOfParticles << " paths, got " << output->GetNumberOfLines()
                  << " lines and " << output->GetNumberOfVerts() << " vertices");
    return false;
  }
  bool ok = true;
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

int TestParticleTracerReinjection(int, char*[])
{
  vtkNew<UniformFlowSource> source;
  vtkNew<vtkPolyData> seeds;
  vtkNew<vtkPoints> points;
  for (int i = 0; i < NumberOfSeeds; ++i)
  {
    points->InsertNextPoint(0.5, 1.0 + i, 0.0);
  }
  seeds->SetPoints(points);

  bool ok = true;

  vtkNew<vtkParticleTracer> tracer;
  ::Setup(tracer.Get(), source, seeds);
  ok &= ::CheckTracer(::Run(tracer.Get()), "vtkParticleTracer");
  // A second run numbers the particles the same way.
  tracer->Modified();
  ok &= ::CheckTracer(::Run(tracer.Get()), "vtkParticleTracer, second run");

  vtkNew<vtkParticlePathFilter> pathFilter;
  ::Setup(pathFilter.Get(), source, seeds);
  ok &= ::CheckPaths(::Run(pathFilter.Get()));

  return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
