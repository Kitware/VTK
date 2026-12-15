// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * Check that vtkObjectManager::UpdateObjectFromState sets the properties in the state on an object.
 */

#include "vtkCamera.h"
#include "vtkNew.h"
#include "vtkObjectManager.h"

// clang-format off
#include "vtk_nlohmannjson.h"
#include VTK_NLOHMANN_JSON(json.hpp)
// clang-format on

#include <algorithm>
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

const std::array<double, 3> Position = { 0, 0.2, 1.3 };

bool HasPosition(vtkCamera* camera)
{
  return std::equal(Position.begin(), Position.end(), camera->GetPosition());
}

// The object was created from a state.
bool TestDeserializedObject()
{
  vtkNew<vtkObjectManager> manager;
  CHECK(manager->Initialize());
  nlohmann::json state = { { "Id", 1u }, { "ClassName", "vtkCamera" },
    { "SuperClassNames", nlohmann::json::array({ "vtkObject" }) },
    { "vtk-object-manager-kept-alive", true } };
  CHECK(manager->RegisterState(state));
  manager->UpdateObjectsFromStates();
  state["Position"] = Position;
  state["ViewAngle"] = 60;
  CHECK(manager->UpdateObjectFromState(state));
  auto camera = vtkCamera::SafeDownCast(manager->GetObjectAtId(1));
  CHECK(camera && HasPosition(camera));
  CHECK(camera->GetViewAngle() == 60);
  return true;
}

// The state came from a registered object.
bool TestRegisteredObject()
{
  vtkNew<vtkObjectManager> manager;
  CHECK(manager->Initialize());
  vtkNew<vtkCamera> camera;
  const auto identifier = manager->RegisterObject(camera);
  manager->UpdateStatesFromObjects();
  auto state = nlohmann::json::parse(manager->GetState(identifier));
  state["Position"] = Position;
  state["ViewAngle"] = 60;
  CHECK(manager->UpdateObjectFromState(state));
  CHECK(HasPosition(camera));
  CHECK(camera->GetViewAngle() == 60);
  return true;
}

// The state only has the identifier and one property.
bool TestPartialState()
{
  vtkNew<vtkObjectManager> manager;
  CHECK(manager->Initialize());
  vtkNew<vtkCamera> camera;
  const auto identifier = manager->RegisterObject(camera);
  manager->UpdateStatesFromObjects();
  CHECK(manager->UpdateObjectFromState(
    nlohmann::json{ { "Id", identifier }, { "Position", Position } }));
  CHECK(HasPosition(camera));
  CHECK(
    manager->UpdateObjectFromState(nlohmann::json{ { "Id", identifier }, { "ViewAngle", 60 } }));
  CHECK(camera->GetViewAngle() == 60);
  CHECK(HasPosition(camera));
  return true;
}
}

int TestUpdateObjectFromState(int, char*[])
{
  bool success = true;
  success &= TestDeserializedObject();
  success &= TestRegisteredObject();
  success &= TestPartialState();
  return success ? EXIT_SUCCESS : EXIT_FAILURE;
}
