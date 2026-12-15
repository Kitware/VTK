// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * Check that vtkObjectManager::UpdateStateFromObject puts the properties of an object in its state.
 */

#include "vtkCamera.h"
#include "vtkNew.h"
#include "vtkObjectManager.h"

// clang-format off
#include "vtk_nlohmannjson.h"
#include VTK_NLOHMANN_JSON(json.hpp)
// clang-format on

#include <array>
#include <cstdlib>
#include <iostream>

namespace
{
#define CHECK(condition)                                                                           \
  if (!(condition))                                                                                \
  {                                                                                                \
    std::cerr << "Line " << __LINE__ << ": check failed: " #condition << std::endl;                \
    return false;                                                                                  \
  }

bool TestUpdate(vtkObjectManager* manager, vtkCamera* camera)
{
  camera->SetPosition(0, 0.2, 1.3);
  camera->SetViewAngle(60);
  const auto identifier = manager->GetId(camera);
  manager->UpdateStateFromObject(identifier);
  const auto state = nlohmann::json::parse(manager->GetState(identifier));
  CHECK((state.at("Position") == std::array<double, 3>{ 0, 0.2, 1.3 }));
  CHECK(state.at("ViewAngle") == 60);
  // The new state must still say that the manager owns the object.
  CHECK(state.contains("vtk-object-manager-kept-alive"));
  return true;
}

bool TestRegisteredObject()
{
  vtkNew<vtkObjectManager> manager;
  CHECK(manager->Initialize());
  vtkNew<vtkCamera> camera;
  manager->RegisterObject(camera);
  manager->UpdateStatesFromObjects();
  return TestUpdate(manager, camera);
}

bool TestDeserializedObject()
{
  vtkNew<vtkObjectManager> manager;
  CHECK(manager->Initialize());
  const nlohmann::json state = { { "Id", 1u }, { "ClassName", "vtkCamera" },
    { "SuperClassNames", nlohmann::json::array({ "vtkObject" }) },
    { "vtk-object-manager-kept-alive", true } };
  CHECK(manager->RegisterState(state));
  manager->UpdateObjectsFromStates();
  auto camera = vtkCamera::SafeDownCast(manager->GetObjectAtId(1));
  CHECK(camera);
  return TestUpdate(manager, camera);
}
}

int TestUpdateStateFromObject(int, char*[])
{
  bool success = true;
  success &= TestRegisteredObject();
  success &= TestDeserializedObject();
  return success ? EXIT_SUCCESS : EXIT_FAILURE;
}
