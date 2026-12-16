// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#include "vtkDeserializer.h"
#include "vtkMarshalContext.h"
#include "vtkObjectBase.h"
#include "vtkSerializer.h"
#include "vtkSmartPointer.h"
#include "vtkStringFormatter.h"
#include "vtkStringScanner.h"
#include "vtkVolumeProperty.h"
#include "vtkWebGPUVolumeRayCastMapper.h"

// clang-format off
#include "vtk_nlohmannjson.h"
#include VTK_NLOHMANN_JSON(json.hpp)
// clang-format on

#include <map>
#include <string>
#include <system_error>

extern "C"
{
  /**
   * Register the (de)serialization handlers of vtkWebGPUVolumeRayCastMapper
   * @param ser   a vtkSerializer instance
   * @param deser a vtkDeserializer instance
   * @param invoker a vtkInvoker instance
   */
  int RegisterHandlers_vtkWebGPUVolumeRayCastMapperSerDesHelper(
    void* ser, void* deser, void* invoker);
}

// The mapper is marshalled by hand because the property of each input port is set by index,
// which the generated code cannot do. The other settings are written as it would write them.
static nlohmann::json Serialize_vtkWebGPUVolumeRayCastMapper(
  vtkObjectBase* objectBase, vtkSerializer* serializer)
{
  using json = nlohmann::json;
  json state;
  auto* object = vtkWebGPUVolumeRayCastMapper::SafeDownCast(objectBase);
  if (auto f = serializer->GetHandler(typeid(vtkWebGPUVolumeRayCastMapper::Superclass)))
  {
    state = f(object, serializer);
  }
  state["SuperClassNames"].push_back("vtkGPUVolumeRayCastMapper");
  state["AdaptiveSampling"] = object->GetAdaptiveSampling();
  state["EmptySpaceSkipping"] = object->GetEmptySpaceSkipping();
  state["BrickSize"] = object->GetBrickSize();
  state["MinimumSampleDistanceFactor"] = object->GetMinimumSampleDistanceFactor();
  state["MaximumSampleDistanceFactor"] = object->GetMaximumSampleDistanceFactor();
  state["EmptySpaceOpacityThreshold"] = object->GetEmptySpaceOpacityThreshold();
  state["InteractiveMaximumNumberOfSamples"] = object->GetInteractiveMaximumNumberOfSamples();
  state["StreamingThresholdMB"] = object->GetStreamingThresholdMB();

  auto& properties = state["VolumeProperties"] = json::object();
  for (int port = 0; port < object->GetNumberOfInputPorts(); ++port)
  {
    if (auto* property = object->GetVolumeProperty(port))
    {
      properties[vtk::to_string(port)] = serializer->SerializeJSON(property);
    }
  }
  return state;
}

static bool Deserialize_vtkWebGPUVolumeRayCastMapper(
  const nlohmann::json& state, vtkObjectBase* objectBase, vtkDeserializer* deserializer)
{
  auto* object = vtkWebGPUVolumeRayCastMapper::SafeDownCast(objectBase);
  if (!object)
  {
    vtkErrorWithObjectMacro(
      deserializer, << __func__ << ": object not a vtkWebGPUVolumeRayCastMapper");
    return false;
  }
  bool success = true;
  if (auto f = deserializer->GetHandler(typeid(vtkWebGPUVolumeRayCastMapper::Superclass)))
  {
    success &= f(state, object, deserializer);
  }
  if (!success)
  {
    vtkErrorWithObjectMacro(deserializer, << "Superclass deserialization failed");
    return false;
  }
  VTK_DESERIALIZE_VALUE_FROM_STATE(AdaptiveSampling, bool, state, object);
  VTK_DESERIALIZE_VALUE_FROM_STATE(EmptySpaceSkipping, bool, state, object);
  VTK_DESERIALIZE_VALUE_FROM_STATE(BrickSize, int, state, object);
  VTK_DESERIALIZE_VALUE_FROM_STATE(MinimumSampleDistanceFactor, double, state, object);
  VTK_DESERIALIZE_VALUE_FROM_STATE(MaximumSampleDistanceFactor, double, state, object);
  VTK_DESERIALIZE_VALUE_FROM_STATE(EmptySpaceOpacityThreshold, double, state, object);
  VTK_DESERIALIZE_VALUE_FROM_STATE(InteractiveMaximumNumberOfSamples, int, state, object);
  VTK_DESERIALIZE_VALUE_FROM_STATE(StreamingThresholdMB, int, state, object);

  const auto iter = state.find("VolumeProperties");
  if (iter == state.end() || !iter->is_object())
  {
    return success;
  }
  // Check every entry before changing a port, so the mapper keeps its properties when the
  // state is rejected.
  std::map<int, vtkTypeUInt32> identifiers;
  bool valid = true;
  for (const auto& item : iter->items())
  {
    // Accept only a whole number naming one of the ports the serializer writes.
    const std::string& key = item.key();
    int port = -1;
    const auto parsed = vtk::from_chars(key.data(), key.data() + key.size(), port);
    if (parsed.ec != std::errc() || parsed.ptr != key.data() + key.size() || port < 0 ||
      port >= object->GetNumberOfInputPorts())
    {
      vtkErrorWithObjectMacro(
        deserializer, << "'" << key << "' is not an input port of the mapper");
      valid = false;
      continue;
    }
    const auto idIter = item.value().find("Id");
    if (idIter == item.value().end() || !idIter->is_number_unsigned())
    {
      vtkErrorWithObjectMacro(
        deserializer, << "The volume property of port " << port << " has no 'Id'");
      valid = false;
      continue;
    }
    identifiers[port] = idIter->get<vtkTypeUInt32>();
  }
  const auto* context = deserializer->GetContext();
  std::map<int, vtkSmartPointer<vtkVolumeProperty>> properties;
  for (const auto& entry : identifiers)
  {
    auto subObject = context->GetObjectAtId(entry.second);
    valid &= deserializer->DeserializeJSON(entry.second, subObject);
    auto* property = vtkVolumeProperty::SafeDownCast(subObject);
    if (!property)
    {
      vtkErrorWithObjectMacro(
        deserializer, << "Object " << entry.second << " is not a vtkVolumeProperty");
      valid = false;
      continue;
    }
    properties[entry.first] = property;
  }
  if (!valid)
  {
    return false;
  }

  // A port the state leaves out has no property of its own, so one set earlier is dropped.
  for (int port = 0; port < object->GetNumberOfInputPorts(); ++port)
  {
    if (object->GetVolumeProperty(port) && properties.find(port) == properties.end())
    {
      object->SetVolumeProperty(port, nullptr);
    }
  }
  for (const auto& entry : properties)
  {
    object->SetVolumeProperty(entry.first, entry.second);
  }
  return success;
}

int RegisterHandlers_vtkWebGPUVolumeRayCastMapperSerDesHelper(
  void* ser, void* deser, void* vtkNotUsed(invoker))
{
  int success = 0;
  if (auto* asObjectBase = static_cast<vtkObjectBase*>(ser))
  {
    if (auto* serializer = vtkSerializer::SafeDownCast(asObjectBase))
    {
      serializer->RegisterHandler(
        typeid(vtkWebGPUVolumeRayCastMapper), Serialize_vtkWebGPUVolumeRayCastMapper);
      success = 1;
    }
  }
  if (auto* asObjectBase = static_cast<vtkObjectBase*>(deser))
  {
    if (auto* deserializer = vtkDeserializer::SafeDownCast(asObjectBase))
    {
      deserializer->RegisterHandler(
        typeid(vtkWebGPUVolumeRayCastMapper), Deserialize_vtkWebGPUVolumeRayCastMapper);
      deserializer->RegisterConstructor(
        "vtkWebGPUVolumeRayCastMapper", []() { return vtkWebGPUVolumeRayCastMapper::New(); });
      success = 1;
    }
  }
  return success;
}
