// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * Check that vtkObjectManager::UpdateStatesFromObjects, when it is given identifiers, updates only
 * those objects and their dependencies, and serializes each of them once.
 */

#include "vtkActor.h"
#include "vtkLogger.h"
#include "vtkNew.h"
#include "vtkObjectManager.h"
#include "vtkPolyDataMapper.h"
#include "vtkProperty.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkSerializer.h"

// clang-format off
#include "vtk_nlohmannjson.h"
#include VTK_NLOHMANN_JSON(json.hpp)
// clang-format on

#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

namespace
{
#define CHECK(condition)                                                                           \
  if (!(condition))                                                                                \
  {                                                                                                \
    std::cerr << "Line " << __LINE__ << ": check failed: " #condition << std::endl;                \
    return false;                                                                                  \
  }

// A render window with one actor
struct Scene
{
  Scene()
  {
    this->Actor->SetMapper(this->Mapper);
    this->Renderer->AddActor(this->Actor);
    this->Window->AddRenderer(this->Renderer);
  }
  vtkNew<vtkPolyDataMapper> Mapper;
  vtkNew<vtkActor> Actor;
  vtkNew<vtkRenderer> Renderer;
  vtkNew<vtkRenderWindow> Window;
};

bool TestOnlyGivenObjects()
{
  Scene scene1;
  Scene scene2;
  vtkNew<vtkObjectManager> manager;
  CHECK(manager->Initialize());
  const auto window1 = manager->RegisterObject(scene1.Window);
  const auto window2 = manager->RegisterObject(scene2.Window);
  manager->UpdateStatesFromObjects();
  const auto property1 = manager->GetId(scene1.Actor->GetProperty());
  const auto property2 = manager->GetId(scene2.Actor->GetProperty());
  auto getState = [&manager](vtkTypeUInt32 identifier)
  { return nlohmann::json::parse(manager->GetState(identifier)); };

  scene1.Actor->GetProperty()->SetOpacity(0.5);
  manager->UpdateStatesFromObjects({ window1 });
  CHECK(getState(window1).contains("vtk-object-manager-kept-alive"));
  CHECK(getState(property1).at("Opacity") == 0.5);

  scene1.Actor->GetProperty()->SetOpacity(1.0);
  scene2.Actor->GetProperty()->SetOpacity(0.3);
  manager->UpdateStatesFromObjects({ window2 });
  CHECK(getState(window2).contains("vtk-object-manager-kept-alive"));
  CHECK(getState(property2).at("Opacity") == 0.3);
  // the first window was not updated
  CHECK(getState(property1).at("Opacity") == 0.5);
  return true;
}

// The actor is given and is also a dependency of the window.
bool TestSerializedOnce(bool windowFirst)
{
  Scene scene;
  vtkNew<vtkObjectManager> manager;
  CHECK(manager->Initialize());
  const auto window = manager->RegisterObject(scene.Window);
  const auto actor = manager->RegisterObject(scene.Actor);

  struct Counter
  {
    std::string Text;
    int Count = 0;
  } counter;
  counter.Text = std::string("Serialize objectBase=") + scene.Actor->GetClassName();
  vtkLogger::AddCallback(
    "TestSerializedOnce",
    [](void* data, const vtkLogger::Message& message)
    {
      auto* self = static_cast<Counter*>(data);
      // the prefix tells the start of a scope from its end
      if (std::string(message.prefix) == "{ " &&
        std::string(message.message).find(self->Text) != std::string::npos)
      {
        ++self->Count;
      }
    },
    &counter, vtkLogger::VERBOSITY_INFO);
  manager->GetSerializer()->SetSerializerLogVerbosity(vtkLogger::VERBOSITY_INFO);
  manager->UpdateStatesFromObjects(windowFirst ? std::vector<vtkTypeUInt32>{ window, actor }
                                               : std::vector<vtkTypeUInt32>{ actor, window });
  vtkLogger::RemoveCallback("TestSerializedOnce");

  CHECK(counter.Count == 1);
  const auto dependencies = manager->GetAllDependencies(window);
  CHECK(
    std::count(dependencies.begin(), dependencies.end(), manager->GetId(scene.Mapper.Get())) == 1);
  return true;
}
}

int TestUpdateStatesFromObjects(int, char*[])
{
  bool success = true;
  success &= TestOnlyGivenObjects();
  success &= TestSerializedOnce(true);
  success &= TestSerializedOnce(false);
  return success ? EXIT_SUCCESS : EXIT_FAILURE;
}
