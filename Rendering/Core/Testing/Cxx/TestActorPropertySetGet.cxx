// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// Checks that vtkActor always owns a property: one exists right after
// construction, SetProperty(nullptr) installs a fresh one, and GetProperty()
// never modifies the actor.

#include "vtkActor.h"
#include "vtkNew.h"
#include "vtkProperty.h"
#include "vtkStringFormatter.h"

#include <cstdlib>

int TestActorPropertySetGet(int, char*[])
{
  int status = EXIT_SUCCESS;

  // A property exists right after construction.
  {
    vtkNew<vtkActor> actor;
    if (actor->GetProperty() == nullptr)
    {
      vtk::println(stderr, "GetProperty() returned nullptr after construction.");
      status = EXIT_FAILURE;
    }
  }

  // GetProperty() does not change the actor's MTime.
  {
    vtkNew<vtkActor> actor;
    const vtkMTimeType before = actor->GetMTime();
    actor->GetProperty();
    actor->GetProperty();
    const vtkMTimeType after = actor->GetMTime();
    if (before != after)
    {
      vtk::println(stderr, "GetProperty() changed the actor MTime from {} to {}.", before, after);
      status = EXIT_FAILURE;
    }
  }

  // SetProperty(nullptr) installs a fresh property, and GetProperty() returns it.
  {
    vtkNew<vtkActor> actor;
    vtkNew<vtkProperty> custom;
    actor->SetProperty(custom);
    if (actor->GetProperty() != custom.GetPointer())
    {
      vtk::println(stderr, "GetProperty() did not return the property passed to SetProperty().");
      status = EXIT_FAILURE;
    }

    const vtkMTimeType beforeReset = actor->GetMTime();
    actor->SetProperty(nullptr);
    vtkProperty* fresh = actor->GetProperty();
    if (fresh == nullptr)
    {
      vtk::println(stderr, "GetProperty() returned nullptr after SetProperty(nullptr).");
      status = EXIT_FAILURE;
    }
    else if (fresh == custom.GetPointer())
    {
      vtk::println(stderr, "SetProperty(nullptr) kept the previous property.");
      status = EXIT_FAILURE;
    }
    if (actor->GetMTime() <= beforeReset)
    {
      vtk::println(stderr, "SetProperty(nullptr) did not modify the actor.");
      status = EXIT_FAILURE;
    }
    if (custom->GetReferenceCount() != 1)
    {
      vtk::println(stderr, "The previous property is still referenced by the actor (count {}).",
        custom->GetReferenceCount());
      status = EXIT_FAILURE;
    }

    // Reading the fresh property again does not modify the actor.
    const vtkMTimeType beforeGet = actor->GetMTime();
    if (actor->GetProperty() != fresh || actor->GetMTime() != beforeGet)
    {
      vtk::println(stderr, "GetProperty() after SetProperty(nullptr) is not stable.");
      status = EXIT_FAILURE;
    }
  }

  return status;
}
