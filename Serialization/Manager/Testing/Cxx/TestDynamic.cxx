// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * Keep a client up to date by only sending the states of the objects that were modified since the
 * last update, and check that it gets each new input of a mapper.
 */

#include "vtkActor.h"
#include "vtkCellArray.h"
#include "vtkMath.h"
#include "vtkNew.h"
#include "vtkObjectManager.h"
#include "vtkPoints.h"
#include "vtkPolyData.h"
#include "vtkPolyDataMapper.h"
#include "vtkRenderWindow.h"
#include "vtkRenderWindowInteractor.h"
#include "vtkRenderer.h"
#include "vtkTypeUInt8Array.h"

#include <cmath>
#include <cstdlib>
#include <iostream>
#include <map>

namespace
{
vtkSmartPointer<vtkPolyData> MakePolygon(int numberOfSides)
{
  vtkNew<vtkPoints> points;
  vtkNew<vtkCellArray> polys;
  polys->InsertNextCell(numberOfSides);
  for (int i = 0; i < numberOfSides; ++i)
  {
    const double angle = 2 * vtkMath::Pi() * i / numberOfSides;
    polys->InsertCellPoint(points->InsertNextPoint(std::cos(angle), std::sin(angle), 0));
  }
  auto polygon = vtkSmartPointer<vtkPolyData>::New();
  polygon->SetPoints(points);
  polygon->SetPolys(polys);
  return polygon;
}

void Synchronize(vtkObjectManager* server, vtkObjectManager* client,
  std::map<vtkTypeUInt32, vtkMTimeType>& lastMTimes)
{
  server->UpdateStatesFromObjects();
  const auto identifiers = server->GetAllDependencies(vtkObjectManager::ROOT());
  client->PruneUnusedBlobs();
  for (const auto& identifier : identifiers)
  {
    const auto mtime = vtkObject::SafeDownCast(server->GetObjectAtId(identifier))->GetMTime();
    const auto iter = lastMTimes.find(identifier);
    if (iter == lastMTimes.end() || iter->second < mtime)
    {
      client->UnRegisterState(identifier);
      client->RegisterState(server->GetState(identifier));
      lastMTimes[identifier] = mtime;
    }
  }
  for (const auto& hash : server->GetBlobHashes(identifiers))
  {
    client->RegisterBlob(hash, server->GetBlob(hash));
  }
  client->UpdateObjectsFromStates();
}
}

int TestDynamic(int, char*[])
{
  vtkNew<vtkPolyDataMapper> mapper;
  vtkNew<vtkActor> actor;
  actor->SetMapper(mapper);
  vtkNew<vtkRenderer> renderer;
  renderer->AddActor(actor);
  vtkNew<vtkRenderWindow> window;
  window->AddRenderer(renderer);
  vtkNew<vtkRenderWindowInteractor> interactor;
  interactor->SetRenderWindow(window);

  vtkNew<vtkObjectManager> server;
  vtkNew<vtkObjectManager> client;
  if (!server->Initialize() || !client->Initialize())
  {
    return EXIT_FAILURE;
  }
  const auto interactorId = server->RegisterObject(interactor);

  std::map<vtkTypeUInt32, vtkMTimeType> lastMTimes;
  for (int numberOfSides : { 4, 5, 6, 7, 6, 5, 4 })
  {
    mapper->SetInputData(MakePolygon(numberOfSides));
    window->Render();
    Synchronize(server, client, lastMTimes);

    auto clientInteractor =
      vtkRenderWindowInteractor::SafeDownCast(client->GetObjectAtId(interactorId));
    auto clientMapper =
      vtkPolyDataMapper::SafeDownCast(client->GetObjectAtId(server->GetId(mapper.Get())));
    if (!clientInteractor || !clientMapper || !clientMapper->GetInput())
    {
      std::cerr << "The client does not have the scene" << std::endl;
      return EXIT_FAILURE;
    }
    clientInteractor->GetRenderWindow()->Render();
    if (clientMapper->GetInput()->GetNumberOfPoints() != numberOfSides)
    {
      std::cerr << "Expected " << numberOfSides << " points, got "
                << clientMapper->GetInput()->GetNumberOfPoints() << std::endl;
      return EXIT_FAILURE;
    }
  }
  return EXIT_SUCCESS;
}
