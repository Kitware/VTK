// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
// .NAME Test of removing observers during an event.
// .SECTION Description
// Tests that an event calls each observer at most once, in the usual order, when callbacks remove
// observers.

#include "vtkCallbackCommand.h"
#include "vtkCommand.h"
#include "vtkNew.h"
#include "vtkObject.h"

#include <cstdlib>
#include <functional>
#include <iostream>
#include <utility>
#include <vector>

namespace
{
using Tags = std::vector<unsigned long>;
using Action = std::function<void(vtkObject*)>;

constexpr unsigned long Event = vtkCommand::UserEvent;
constexpr unsigned long OtherEvent = vtkCommand::UserEvent + 1;

struct Observer
{
  Action FirstCall; // What the observer does the first time it is called.
  unsigned long ObservedEvent = Event;
};

class RecordCommand : public vtkCommand
{
public:
  static RecordCommand* New() { return new RecordCommand; }
  vtkTypeMacro(RecordCommand, vtkCommand);

  void Execute(vtkObject* caller, unsigned long, void*) override
  {
    this->Calls->push_back(this->Tag);
    if (Action action = std::exchange(this->FirstCall, nullptr))
    {
      action(caller);
    }
  }

  Action FirstCall;
  Tags* Calls = nullptr;
  unsigned long Tag = 0;
};

Action Invoke(unsigned long event)
{
  return [event](vtkObject* object) { object->InvokeEvent(event); };
}

Action Remove(const Tags& tags)
{
  return [tags](vtkObject* object)
  {
    for (unsigned long tag : tags)
    {
      object->RemoveObserver(tag);
    }
  };
}

// Add observers to an object, which get the tags 1, 2, 3 and so on. Then invoke an event and check
// which of them it calls.
bool Check(const char* name, const std::vector<Observer>& observers, const Tags& expected)
{
  Tags calls;
  vtkNew<vtkObject> object;
  for (const Observer& observer : observers)
  {
    vtkNew<RecordCommand> command;
    command->FirstCall = observer.FirstCall;
    command->Calls = &calls;
    command->Tag = object->AddObserver(observer.ObservedEvent, command);
  }
  object->InvokeEvent(Event);

  if (calls == expected)
  {
    return true;
  }
  std::cerr << name << "\n  Expected:";
  for (unsigned long tag : expected)
  {
    std::cerr << " " << tag;
  }
  std::cerr << "\n  Actual:  ";
  for (unsigned long tag : calls)
  {
    std::cerr << " " << tag;
  }
  std::cerr << std::endl;
  return false;
}
}

int TestObserversRemoval(int, char*[])
{
  bool ok = true;

  // Four observers with the same priority are called in the order 2 3 4 1.
  ok &= Check("1 removes itself", { { Remove({ 1 }) }, {}, {}, {} }, { 2, 3, 4, 1 });
  ok &= Check("3 removes 2, an earlier one", { {}, {}, { Remove({ 2 }) }, {} }, { 2, 3, 4, 1 });
  ok &= Check("2 removes 3, a later one", { {}, { Remove({ 3 }) }, {}, {} }, { 2, 4, 1 });
  ok &= Check("4 removes 1, the last one", { {}, {}, {}, { Remove({ 1 }) } }, { 2, 3, 4 });
  ok &= Check("3 removes 3, 4 and 1", { {}, {}, { Remove({ 3, 4, 1 }) }, {} }, { 2, 3 });
  ok &= Check("1 removes 1, 4 and 3", { { Remove({ 1, 4, 3 }) }, {}, {}, {} }, { 2, 3, 4, 1 });

  // Other ways to remove an observer.
  const Action removeEvent = [](vtkObject* object) { object->RemoveObservers(Event); };
  ok &= Check("1 removes all observers of the event, 4 observes any event",
    { { removeEvent }, {}, {}, { {}, vtkCommand::AnyEvent } }, { 2, 3, 4, 1 });
  const Action removeCommand = [](vtkObject* object)
  { object->RemoveObservers(Event, object->GetCommand(1)); };
  ok &= Check("4 removes the command of 1", { {}, {}, {}, { removeCommand } }, { 2, 3, 4 });
  const Action addAndRemove = [](vtkObject* object)
  {
    vtkNew<vtkCallbackCommand> command;
    object->RemoveObserver(object->AddObserver(Event, command, -1.0f));
  };
  ok &= Check("1 adds and removes one with a lower priority", { { addAndRemove } }, { 1 });

  // Nested events.
  ok &= Check("3 invokes the event again, where 1 removes itself",
    { { Remove({ 1 }) }, {}, { Invoke(Event) }, {} },
    { 2, 3, /* nested */ 2, 3, 4, 1, /* outer */ 4 });
  ok &= Check("1 invokes another event, where 2 removes 1",
    { { Invoke(OtherEvent) }, { Remove({ 1 }), OtherEvent }, {}, {} }, { 3, 4, 1, /* nested */ 2 });

  return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
