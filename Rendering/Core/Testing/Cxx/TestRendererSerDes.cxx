// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * Check that the props of a restored renderer follow the ones that are added to and removed from
 * the original.
 */

#include "vtkActor.h"
#include "vtkNew.h"
#include "vtkPropCollection.h"
#include "vtkRenderer.h"
#include "vtkTestSerDesSession.h"

#include <cstdlib>
#include <iostream>
#include <set>

namespace
{
// Sends the renderer and compares the x origins of the actors that the client has.
bool CheckActors(
  vtkTestSerDesSession& session, vtkRenderer* renderer, const std::set<double>& expected)
{
  auto received = session.Send(renderer);
  if (!received)
  {
    std::cerr << "The round trip failed" << std::endl;
    return false;
  }
  std::set<double> origins;
  auto* props = received->GetViewProps();
  for (int i = 0; i < props->GetNumberOfItems(); ++i)
  {
    if (auto* actor = vtkActor::SafeDownCast(props->GetItemAsObject(i)))
    {
      origins.insert(actor->GetOrigin()[0]);
    }
  }
  if (origins != expected || props->GetNumberOfItems() != static_cast<int>(expected.size()))
  {
    std::cerr << "Expected " << expected.size() << " actors, got " << props->GetNumberOfItems()
              << " props with " << origins.size() << " distinct actors" << std::endl;
    return false;
  }
  return true;
}
}

int TestRendererSerDes(int, char*[])
{
  vtkNew<vtkRenderer> renderer;
  vtkNew<vtkActor> actor1;
  vtkNew<vtkActor> actor2;
  actor1->SetOrigin(1, 2, 3);
  actor2->SetOrigin(4, 5, 6);

  vtkTestSerDesSession session;
  bool success = CheckActors(session, renderer, {});
  // the second pass adds actors that the client has already seen
  for (int pass = 0; pass < 2; ++pass)
  {
    renderer->AddActor(actor1);
    renderer->AddActor(actor2);
    success &= CheckActors(session, renderer, { 1, 4 });
    renderer->RemoveActor(actor1);
    success &= CheckActors(session, renderer, { 4 });
    renderer->RemoveActor(actor2);
    success &= CheckActors(session, renderer, {});
  }
  return success ? EXIT_SUCCESS : EXIT_FAILURE;
}
