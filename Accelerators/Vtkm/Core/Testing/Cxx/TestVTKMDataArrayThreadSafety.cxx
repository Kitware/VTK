// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
// Checks that the first accesses to a vtkmDataArray can be made from several threads at once.
#include "vtkmDataArray.h"

#include "vtkNew.h"
#include "vtkSMPTools.h"

#include <viskores/cont/ArrayCopy.h>
#include <viskores/cont/ArrayHandle.h>
#include <viskores/cont/ArrayHandleIndex.h>

#include <atomic>
#include <iostream>

namespace
{
constexpr vtkIdType NumberOfValues = 1 << 20;
constexpr int NumberOfRounds = 100;

//------------------------------------------------------------------------------
bool TestConcurrentFirstReads()
{
  viskores::cont::ArrayHandle<vtkIdType> handle;
  viskores::cont::ArrayCopy(viskores::cont::ArrayHandleIndex(NumberOfValues), handle);

  vtkNew<vtkmDataArray<vtkIdType>> array;
  std::atomic<bool> failed{ false };
  for (int round = 0; round < NumberOfRounds && !failed; ++round)
  {
    // Setting the handle again resets the helper, so the threads below make the first read.
    array->SetVtkmArrayHandle(handle);
    vtkSMPTools::For(0, NumberOfValues,
      [&](vtkIdType begin, vtkIdType end)
      {
        for (vtkIdType i = begin; i < end; ++i)
        {
          if (array->GetTypedComponent(i, 0) != i)
          {
            failed = true;
          }
        }
      });
  }
  if (failed)
  {
    std::cerr << "Concurrent first reads returned wrong values.\n";
  }
  return !failed;
}

//------------------------------------------------------------------------------
bool TestConcurrentReadWrite()
{
  viskores::cont::ArrayHandle<vtkIdType> handle;
  handle.AllocateAndFill(NumberOfValues, 0);

  vtkNew<vtkmDataArray<vtkIdType>> array;
  for (int round = 0; round < NumberOfRounds; ++round)
  {
    // Each thread reads before it writes, so the writer is made while other threads read.
    array->SetVtkmArrayHandle(handle);
    vtkSMPTools::For(0, NumberOfValues,
      [&](vtkIdType begin, vtkIdType end)
      {
        for (vtkIdType i = begin; i < end; ++i)
        {
          array->SetTypedComponent(i, 0, array->GetTypedComponent(i, 0) + 1);
        }
      });
  }
  for (vtkIdType i = 0; i < NumberOfValues; ++i)
  {
    if (array->GetTypedComponent(i, 0) != NumberOfRounds)
    {
      std::cerr << "Value " << i << " is " << array->GetTypedComponent(i, 0) << " instead of "
                << NumberOfRounds << " after concurrent reads and writes.\n";
      return false;
    }
  }
  return true;
}
} // anonymous namespace

//------------------------------------------------------------------------------
int TestVTKMDataArrayThreadSafety(int, char*[])
{
  bool success = TestConcurrentFirstReads();
  success &= TestConcurrentReadWrite();
  return success ? EXIT_SUCCESS : EXIT_FAILURE;
}
