// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * Check that null can be passed to a method and returned from one.
 */

#include "vtkActor.h"
#include "vtkNew.h"
#include "vtkObjectManager.h"
#include "vtkPolyDataMapper.h"

// clang-format off
#include "vtk_nlohmannjson.h"
#include VTK_NLOHMANN_JSON(json.hpp)
// clang-format on

#include <cstdlib>
#include <iostream>

int TestInvokeNull(int, char*[])
{
  vtkNew<vtkActor> actor;
  vtkNew<vtkPolyDataMapper> mapper;
  actor->SetMapper(mapper);
  vtkNew<vtkObjectManager> manager;
  if (!manager->Initialize())
  {
    return EXIT_FAILURE;
  }
  const auto identifier = manager->RegisterObject(actor);
  manager->UpdateStatesFromObjects();

  const auto noArguments = nlohmann::json::array();
  if (manager->Invoke(identifier, "GetMapper", noArguments).is_null())
  {
    std::cerr << "GetMapper did not return the mapper" << std::endl;
    return EXIT_FAILURE;
  }
  manager->Invoke(identifier, "SetMapper", nlohmann::json::array({ nullptr }));
  if (actor->GetMapper())
  {
    std::cerr << "SetMapper did not remove the mapper" << std::endl;
    return EXIT_FAILURE;
  }
  if (!manager->Invoke(identifier, "GetMapper", noArguments).is_null())
  {
    std::cerr << "GetMapper did not return null" << std::endl;
    return EXIT_FAILURE;
  }
  return EXIT_SUCCESS;
}
