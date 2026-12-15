// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * Check that the values of data arrays are restored, and that the state of an unchanged array stays
 * the same each time it is sent.
 */

#include "vtkFloatArray.h"
#include "vtkNew.h"
#include "vtkTestSerDesSession.h"
#include "vtkTypeFloat32Array.h"
#include "vtkUnsignedIntArray.h"

#include <cstdlib>
#include <iostream>
#include <set>
#include <string>

namespace
{
#define CHECK(condition)                                                                           \
  if (!(condition))                                                                                \
  {                                                                                                \
    std::cerr << "Line " << __LINE__ << ": check failed: " #condition << std::endl;                \
    return false;                                                                                  \
  }

bool TestValues()
{
  vtkNew<vtkTypeFloat32Array> floats;
  vtkNew<vtkUnsignedIntArray> integers;
  for (int i = 0; i < 10; ++i)
  {
    floats->InsertNextValue(10.5f - i);
    integers->InsertNextValue(20 + i);
  }
  vtkTestSerDesSession session;
  auto receivedFloats = session.Send(floats.Get());
  auto receivedIntegers = session.Send(integers.Get());
  CHECK(receivedFloats && receivedFloats->GetNumberOfValues() == 10);
  CHECK(receivedIntegers && receivedIntegers->GetNumberOfValues() == 10);
  for (int i = 0; i < 10; ++i)
  {
    CHECK(receivedFloats->GetValue(i) == floats->GetValue(i));
    CHECK(receivedIntegers->GetValue(i) == integers->GetValue(i));
  }
  return true;
}

bool TestUnchangedState()
{
  vtkNew<vtkFloatArray> array;
  array->SetNumberOfComponents(3);
  array->SetNumberOfTuples(4);
  array->Fill(1.0);
  vtkTestSerDesSession session;
  CHECK(session.Send(array.Get()));
  const auto state = session.GetState(array);
  for (int i = 0; i < 2; ++i)
  {
    CHECK(session.Send(array.Get()));
    CHECK(session.GetState(array) == state);
  }
  const auto& names = state.at("SuperClassNames");
  CHECK(names.get<std::set<std::string>>().size() == names.size());
  return true;
}
}

int TestDataArraySerDes(int, char*[])
{
  return TestValues() && TestUnchangedState() ? EXIT_SUCCESS : EXIT_FAILURE;
}
