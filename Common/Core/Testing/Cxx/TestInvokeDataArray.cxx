// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "vtkAffineTypeFloat32Array.h"
#include "vtkBitArray.h"
#include "vtkConstantTypeFloat32Array.h"
#include "vtkDeserializer.h"
#include "vtkFloatArray.h"
#include "vtkInvoker.h"
#include "vtkLogger.h"
#include "vtkMarshalContext.h"
#include "vtkNew.h"
#include "vtkSerializer.h"

// clang-format off
#include "vtkType.h"
#include "vtk_nlohmannjson.h"
#include VTK_NLOHMANN_JSON(json.hpp)
// clang-format on

#include <cstdint>
#include <cstdlib>

namespace
{
using json = nlohmann::json;

bool CheckEqual(const json& actual, const json& expected, const std::string& what)
{
  if (actual != expected)
  {
    vtkLog(ERROR, << what << ": got " << actual.dump() << ", expected " << expected.dump());
    return false;
  }
  return true;
}

/**
 * Invoke a method that is expected to succeed and compare the returned value.
 */
bool CheckInvoke(vtkInvoker* invoker, vtkTypeUInt32 identifier, const char* methodName,
  const json& args, const json& expected)
{
  const auto result = invoker->Invoke(identifier, methodName, args);
  return CheckEqual(result.value("Value", json()), expected, std::string(methodName) + args.dump());
}

/**
 * Invoke a method that is expected to succeed and ignore the returned value.
 */
bool CheckInvoke(
  vtkInvoker* invoker, vtkTypeUInt32 identifier, const char* methodName, const json& args)
{
  const auto result = invoker->Invoke(identifier, methodName, args);
  if (!result.value("Success", false))
  {
    vtkLog(ERROR, << "Expected " << methodName << args.dump() << " to succeed: " << result.dump());
    return false;
  }
  return true;
}

/**
 * Invoke a method that is expected to fail with a message.
 */
bool CheckInvokeFails(
  vtkInvoker* invoker, vtkTypeUInt32 identifier, const char* methodName, const json& args)
{
  const auto result = invoker->Invoke(identifier, methodName, args);
  if (result.value("Success", false))
  {
    vtkLog(ERROR, << "Expected " << methodName << args.dump() << " to fail: " << result.dump());
    return false;
  }
  if (result.value("Message", std::string()).empty())
  {
    vtkLog(ERROR, << "Expected " << methodName << args.dump() << " to report a message");
    return false;
  }
  return true;
}

bool TestAOSDataArray(vtkInvoker* invoker)
{
  bool success = true;
  vtkNew<vtkFloatArray> array;
  array->SetNumberOfComponents(3);
  array->SetNumberOfTuples(2);
  array->Fill(0.f);
  vtkTypeUInt32 id = 0;
  invoker->GetContext()->RegisterObject(array, id);

  // typed value accessors
  success &= CheckInvoke(invoker, id, "SetValue", json::array({ 0, 42.5 }));
  success &= CheckInvoke(invoker, id, "GetValue", json::array({ 0 }), 42.5);

  // typed component accessors
  success &= CheckInvoke(invoker, id, "SetTypedComponent", json::array({ 1, 2, -1.25 }));
  success &= CheckInvoke(invoker, id, "GetTypedComponent", json::array({ 1, 2 }), -1.25);
  success &= CheckInvoke(invoker, id, "GetValue", json::array({ 5 }), -1.25);

  // typed tuple accessors
  success &= CheckInvoke(invoker, id, "SetTypedTuple", json::array({ 0, { 1.5, 2.5, 3.5 } }));
  success &=
    CheckInvoke(invoker, id, "GetTypedTuple", json::array({ 0 }), json::array({ 1.5, 2.5, 3.5 }));

  // the address of the array. The type of the elements behind it is in the type manifest.
  success &= CheckInvoke(invoker, id, "GetPointer", json::array({ 0 }),
    reinterpret_cast<std::uintptr_t>(array->GetPointer(0)));

  // hand a foreign buffer over to the array without transferring ownership.
  std::vector<float> foreignStore = { 10.f, 11.f, 12.f, 13.f };
  const auto address = reinterpret_cast<std::uintptr_t>(foreignStore.data());
  success &= CheckInvoke(invoker, id, "SetArray", json::array({ address, 4, 1 }));
  success &= CheckInvoke(invoker, id, "GetValue", json::array({ 3 }), 13.0);
  if (array->GetPointer(0) != foreignStore.data())
  {
    vtkLog(ERROR, << "SetArray did not take the supplied buffer");
    success = false;
  }

  // an index that the method does not expect is rejected instead of corrupting memory. The array
  // holds 4 values at this point, so the second tuple is out of reach.
  success &= CheckInvokeFails(invoker, id, "GetTypedTuple", json::array({ 2 }));
  success &= CheckInvokeFails(invoker, id, "SetTypedTuple", json::array({ 2, { 0.f, 0.f, 0.f } }));
  success &= CheckInvokeFails(invoker, id, "GetValue", json::array({ 4 }));
  success &= CheckInvokeFails(invoker, id, "SetValue", json::array({ 4, 0.f }));
  // arguments that do not match the signature are rejected.
  success &= CheckInvokeFails(invoker, id, "GetValue", json::array({ 0, 0 }));
  success &= CheckInvokeFails(invoker, id, "GetValue", json::array({ "zero" }));
  success &= CheckInvokeFails(invoker, id, "SetValue", json::array({ 0, "one" }));
  success &= CheckInvokeFails(invoker, id, "SetTypedTuple", json::array({ 0, { 1.5, 2.5 } }));
  success &= CheckInvokeFails(invoker, id, "SetArray", json::array({ 0, 4, 1 }));
  success &= CheckInvokeFails(invoker, id, "GetPointer", json::array({}));
  success &= CheckInvokeFails(invoker, id, "NoSuchMethodOnAnArray", json::array({}));

  // methods of vtkDataArray are still reachable through the same handler.
  success &= CheckInvoke(invoker, id, "GetNumberOfComponents", json::array({}), 3);
  return success;
}

bool TestBitArray(vtkInvoker* invoker)
{
  bool success = true;
  vtkNew<vtkBitArray> array;
  array->SetNumberOfComponents(1);
  array->SetNumberOfTuples(8);
  for (vtkIdType i = 0; i < array->GetNumberOfValues(); ++i)
  {
    array->SetValue(i, 0);
  }
  vtkTypeUInt32 id = 0;
  invoker->GetContext()->RegisterObject(array, id);

  // a bit value is an integer, as in the signature of the method.
  success &= CheckInvoke(invoker, id, "SetValue", json::array({ 0, 1 }));
  success &= CheckInvoke(invoker, id, "GetValue", json::array({ 0 }), 1);
  success &= CheckInvoke(invoker, id, "SetValue", json::array({ 1, 0 }));
  success &= CheckInvoke(invoker, id, "GetValue", json::array({ 1 }), 0);
  success &= CheckInvoke(invoker, id, "SetTypedComponent", json::array({ 2, 0, 1 }));
  success &= CheckInvoke(invoker, id, "GetTypedComponent", json::array({ 2, 0 }), 1);
  // a tuple travels as an array of as many elements as the array has components.
  success &= CheckInvoke(invoker, id, "SetTypedTuple", json::array({ 3, { 0 } }));
  success &= CheckInvoke(invoker, id, "GetTypedTuple", json::array({ 3 }), json::array({ 0 }));

  // LookupValue finds the first set bit.
  success &= CheckInvoke(invoker, id, "LookupValue", json::array({ 1 }), 0);

  // insertion grows the array.
  success &= CheckInvoke(invoker, id, "InsertNextValue", json::array({ 1 }), 8);
  success &= CheckInvoke(invoker, id, "GetValue", json::array({ 8 }), 1);
  success &= CheckInvoke(invoker, id, "InsertValue", json::array({ 15, 1 }));
  success &= CheckInvoke(invoker, id, "GetValue", json::array({ 15 }), 1);

  success &= CheckInvoke(invoker, id, "GetPointer", json::array({ 0 }),
    reinterpret_cast<std::uintptr_t>(array->GetPointer(0)));

  // hand a foreign buffer of 8 bits over to the array without transferring ownership.
  std::vector<unsigned char> foreignStore = { 0xa0, 0, 0, 0, 0, 0, 0, 0 };
  const auto address = reinterpret_cast<std::uintptr_t>(foreignStore.data());
  success &= CheckInvoke(invoker, id, "SetArray", json::array({ address, 8, 1 }));
  success &= CheckInvoke(invoker, id, "GetValue", json::array({ 0 }), 1);
  success &= CheckInvoke(invoker, id, "GetValue", json::array({ 1 }), 0);
  success &= CheckInvoke(invoker, id, "GetValue", json::array({ 2 }), 1);

  success &= CheckInvokeFails(invoker, id, "SetValue", json::array({ 0, "one" }));
  success &= CheckInvokeFails(invoker, id, "SetTypedTuple", json::array({ 0, { 1, 1 } }));
  success &= CheckInvokeFails(invoker, id, "GetTypedTuple", json::array({ 8 }));
  success &= CheckInvokeFails(invoker, id, "NoSuchMethodOnABitArray", json::array({}));
  return success;
}

bool TestImplicitArrays(vtkInvoker* invoker)
{
  bool success = true;
  vtkNew<vtkAffineTypeFloat32Array> affine;
  affine->ConstructBackend(2.f, 3.f);
  affine->SetNumberOfComponents(1);
  affine->SetNumberOfTuples(4);
  vtkTypeUInt32 affineId = 0;
  invoker->GetContext()->RegisterObject(affine, affineId);

  success &= CheckInvoke(invoker, affineId, "GetSlope", json::array({}), 2.0);
  success &= CheckInvoke(invoker, affineId, "GetIntercept", json::array({}), 3.0);
  success &= CheckInvokeFails(invoker, affineId, "GetSlope", json::array({ 0 }));
  success &= CheckInvokeFails(invoker, affineId, "NoSuchMethodOnAnAffineArray", json::array({}));
  // the backend of an implicit array is parameterized through the invoker. The values that the
  // array reports follow from it.
  success &= CheckInvoke(invoker, affineId, "ConstructBackend", json::array({ 4.0, 5.0 }));
  success &= CheckInvoke(invoker, affineId, "GetSlope", json::array({}), 4.0);
  success &= CheckInvoke(invoker, affineId, "GetIntercept", json::array({}), 5.0);
  success &= CheckInvoke(invoker, affineId, "GetValue", json::array({ 2 }), 13.0);
  success &= CheckInvokeFails(invoker, affineId, "ConstructBackend", json::array({ 4.0 }));

  vtkNew<vtkConstantTypeFloat32Array> constant;
  constant->ConstructBackend(7.5f);
  constant->SetNumberOfComponents(1);
  constant->SetNumberOfTuples(4);
  vtkTypeUInt32 constantId = 0;
  invoker->GetContext()->RegisterObject(constant, constantId);

  success &= CheckInvoke(invoker, constantId, "GetConstantValue", json::array({}), 7.5);
  success &= CheckInvokeFails(invoker, constantId, "GetConstantValue", json::array({ 0 }));
  success &= CheckInvokeFails(invoker, constantId, "NoSuchMethodOnAConstantArray", json::array({}));
  // the backend of an implicit array is parameterized through the invoker. The values that the
  // array reports follow from it.
  success &= CheckInvoke(invoker, constantId, "ConstructBackend", json::array({ 8.5 }));
  success &= CheckInvoke(invoker, constantId, "GetConstantValue", json::array({}), 8.5);
  success &= CheckInvoke(invoker, constantId, "GetValue", json::array({ 3 }), 8.5);
  success &= CheckInvokeFails(invoker, constantId, "ConstructBackend", json::array({ 8.5, 9.5 }));
  return success;
}
} // namespace

int TestInvokeDataArray(int, char*[])
{
  vtkNew<vtkMarshalContext> context;
  vtkNew<vtkSerializer> serializer;     // only needed to call the registrars
  vtkNew<vtkDeserializer> deserializer; // same as above
  vtkNew<vtkInvoker> invoker;
  invoker->SetContext(context);
  const char* error = nullptr;
  if (!vtkMarshalContext::CallRegistrars(serializer, deserializer, invoker, &error))
  {
    vtkLog(ERROR, << "Failed to register the handlers: " << error);
    return EXIT_FAILURE;
  }

  bool success = true;
  success &= TestAOSDataArray(invoker);
  success &= TestBitArray(invoker);
  success &= TestImplicitArrays(invoker);
  return success ? EXIT_SUCCESS : EXIT_FAILURE;
}
