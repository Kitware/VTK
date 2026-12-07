// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * Clipping planes can be added, removed or replaced without modifying any plane,
 * and moving the actor moves them in data coordinates. Each change must reach the
 * shaders: the image after the change must match a fresh render of the result.
 * Actors sharing a mapper keep their own transforms, also when only one of them
 * shows edges, and the composite mapper follows the same rules.
 */
#include "vtkActor.h"
#include "vtkCamera.h"
#include "vtkCellData.h"
#include "vtkCompositePolyDataMapper.h"
#include "vtkIdTypeArray.h"
#include "vtkImageData.h"
#include "vtkImageDifference.h"
#include "vtkLogger.h"
#include "vtkNew.h"
#include "vtkPartitionedDataSet.h"
#include "vtkPlane.h"
#include "vtkPolyData.h"
#include "vtkPolyDataMapper.h"
#include "vtkProperty.h"
#include "vtkRecoverGeometryWireframe.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkSmartPointer.h"
#include "vtkSphereSource.h"
#include "vtkWindowToImageFilter.h"

#include <cstdlib>
#include <functional>
#include <vector>

namespace
{
using Planes = std::vector<vtkPlane*>;
using Change = std::function<void(vtkMapper*, vtkActor*)>;

enum class Scene
{
  Single,
  SharedMapper,
  SeparateMappers,
  Composite
};

vtkSmartPointer<vtkMapper> MakeMapper(vtkSphereSource* sphere, const Planes& planes, Scene scene)
{
  vtkSmartPointer<vtkMapper> mapper;
  if (scene == Scene::Composite)
  {
    sphere->Update();
    vtkNew<vtkPartitionedDataSet> partitions;
    partitions->SetPartition(0, sphere->GetOutput());
    mapper = vtkSmartPointer<vtkCompositePolyDataMapper>::New();
    mapper->SetInputDataObject(partitions);
  }
  else
  {
    mapper = vtkSmartPointer<vtkPolyDataMapper>::New();
    mapper->SetInputConnection(sphere->GetOutputPort());
  }
  for (auto* plane : planes)
  {
    mapper->AddClippingPlane(plane);
  }
  return mapper;
}

// A sphere whose triangle pairs show as quads: boundary edges need hidden edges.
vtkSmartPointer<vtkPolyData> MakeQuadSphere()
{
  vtkNew<vtkSphereSource> sphere;
  sphere->SetThetaResolution(64);
  sphere->SetPhiResolution(64);
  sphere->Update();
  vtkNew<vtkPolyData> mesh;
  mesh->ShallowCopy(sphere->GetOutput());
  vtkNew<vtkIdTypeArray> faces;
  faces->SetName("faces");
  for (vtkIdType cell = 0; cell < mesh->GetNumberOfCells(); ++cell)
  {
    faces->InsertNextValue(cell / 2);
  }
  mesh->GetCellData()->AddArray(faces);
  vtkNew<vtkRecoverGeometryWireframe> recover;
  recover->SetInputData(mesh);
  recover->SetCellIdsAttribute("faces");
  recover->Update();
  return recover->GetOutput();
}

// Render once with `planes`, apply `change` to the first actor and render again.
// Without a change, render the expected result directly, after `setup`.
// `setupOther` applies to the second actor of two-actor scenes.
vtkSmartPointer<vtkImageData> Render(Scene scene, const Planes& planes, const Change& change,
  const Change& setup = nullptr, const Change& setupOther = nullptr)
{
  vtkNew<vtkSphereSource> sphere;
  sphere->SetThetaResolution(64);
  sphere->SetPhiResolution(64);
  vtkNew<vtkRenderer> renderer;
  auto mapper = MakeMapper(sphere, planes, scene);
  vtkNew<vtkActor> actor;
  actor->SetMapper(mapper);
  renderer->AddActor(actor);
  vtkNew<vtkActor> other;
  if (scene == Scene::SharedMapper || scene == Scene::SeparateMappers)
  {
    // The second actor stays put. Draw it last, so a shared buffer holds its
    // planes when the first actor draws.
    actor->SetPosition(-0.6, 0, 0);
    other->SetPosition(0.6, 0, 0);
    other->SetMapper(scene == Scene::SharedMapper ? mapper : MakeMapper(sphere, planes, scene));
    renderer->AddActor(other);
    if (setupOther)
    {
      setupOther(other->GetMapper(), other);
    }
  }
  renderer->SetBackground(0.2, 0.2, 0.2);
  renderer->GetActiveCamera()->SetPosition(0, 0, 5);
  renderer->GetActiveCamera()->SetFocalPoint(0, 0, 0);
  vtkNew<vtkRenderWindow> window;
  window->SetSize(200, 200);
  window->SetMultiSamples(0);
  window->AddRenderer(renderer);
  if (setup)
  {
    setup(mapper, actor);
  }
  window->Render();
  if (change)
  {
    change(mapper, actor);
    window->Render();
  }
  vtkNew<vtkWindowToImageFilter> grab;
  grab->SetInput(window);
  // Capture the last frame as drawn, without rendering it again.
  grab->ShouldRerenderOff();
  grab->Update();
  vtkSmartPointer<vtkImageData> image = grab->GetOutput();
  return image;
}

bool Matches(const char* name, vtkImageData* changed, vtkImageData* expected)
{
  vtkNew<vtkImageDifference> difference;
  difference->SetInputData(changed);
  difference->SetImageData(expected);
  difference->Update();
  if (difference->GetThresholdedError() > 1.0)
  {
    vtkLog(ERROR, << name << ": image differs from a fresh render, error "
                  << difference->GetThresholdedError());
    return false;
  }
  return true;
}
}

int TestClippingPlanesUpdate(int, char*[])
{
  vtkNew<vtkPlane> a;
  a->SetOrigin(0.2, 0, 0);
  a->SetNormal(-1, 0, 0);
  vtkNew<vtkPlane> b;
  b->SetOrigin(0, 0.2, 0);
  b->SetNormal(0, -1, 0);
  vtkNew<vtkPlane> c;
  c->SetOrigin(0, 0, 0.1);
  c->SetNormal(0, 0, -1);
  const auto replace = [](const Planes& planes)
  {
    return [planes](vtkMapper* mapper, vtkActor*)
    {
      mapper->RemoveAllClippingPlanes();
      for (auto* plane : planes)
      {
        mapper->AddClippingPlane(plane);
      }
    };
  };
  const Change move = [](vtkMapper*, vtkActor* actor) { actor->AddPosition(0.3, 0.2, 0); };
  auto quadSphere = MakeQuadSphere();
  const Change hideEdges = [&quadSphere](vtkMapper* mapper, vtkActor*)
  { mapper->SetInputDataObject(quadSphere); };
  const Change showEdges = [&quadSphere](vtkMapper* mapper, vtkActor* actor)
  {
    mapper->SetInputDataObject(quadSphere);
    actor->GetProperty()->EdgeVisibilityOn();
  };

  bool ok = true;
  for (Scene scene : { Scene::Single, Scene::Composite })
  {
    const bool composite = scene == Scene::Composite;
    ok &= Matches(composite ? "composite: remove a plane" : "remove a plane",
      Render(scene, { a, b }, replace({ a })), Render(scene, { a }, nullptr));
    ok &= Matches(composite ? "composite: add a plane" : "add a plane",
      Render(scene, { a }, replace({ a, b })), Render(scene, { a, b }, nullptr));
    ok &= Matches(composite ? "composite: replace a plane" : "replace a plane",
      Render(scene, { a, b }, replace({ a, c })), Render(scene, { a, c }, nullptr));
    ok &= Matches(composite ? "composite: move the actor" : "move the actor",
      Render(scene, { a }, move), Render(scene, { a }, nullptr, move));
  }
  ok &= Matches("shared mapper: initial render", Render(Scene::SharedMapper, { a }, nullptr),
    Render(Scene::SeparateMappers, { a }, nullptr));
  ok &= Matches("shared mapper: move one actor", Render(Scene::SharedMapper, { a }, move),
    Render(Scene::SeparateMappers, { a }, nullptr, move));
  // The first actor synchronizes before the second creates the boundary edges.
  ok &= Matches("shared mapper: edges on the second actor",
    Render(Scene::SharedMapper, { a }, nullptr, hideEdges, showEdges),
    Render(Scene::SeparateMappers, { a }, nullptr, hideEdges, showEdges));
  return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
