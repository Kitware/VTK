// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#include "vtkColorTransferFunction.h"
#include "vtkContourValues.h"
#include "vtkDeserializer.h"
#include "vtkImageData.h"
#include "vtkImplicitFunction.h"
#include "vtkMarshalContext.h"
#include "vtkPiecewiseFunction.h"
#include "vtkSerializer.h"
#include "vtkVolumeProperty.h"

// clang-format off
#include "vtk_nlohmannjson.h"
#include VTK_NLOHMANN_JSON(json.hpp)
// clang-format on

#include <limits>
#include <vector>

extern "C"
{
  /**
   * Register the (de)serialization handlers of vtkVolumeProperty
   * @param ser   a vtkSerializer instance
   * @param deser a vtkDeserializer instance
   */
  int RegisterHandlers_vtkVolumePropertySerDesHelper(void* ser, void* deser, void* invoker);
}

namespace
{
using json = nlohmann::json;

// Marks the entry of the transfer function that colors a component. An entry without an "Id"
// selects no function.
constexpr const char* ActiveKey = "Active";

const json* GetEntry(const json& state, const char* key, int component)
{
  const auto iter = state.find(key);
  const bool found = iter != state.end() && iter->is_array() && component < int(iter->size());
  return found ? &(*iter)[component] : nullptr;
}

bool IsActive(const json& state, const char* key, int component)
{
  const json* item = GetEntry(state, key, component);
  return item && item->is_object() && item->value(ActiveKey, json()) == true;
}

// What an entry of a list of transfer functions refers to. A Missing entry has an "Id" without a
// state, which may be registered later. The values after Object cannot be applied.
enum class Reference
{
  None,
  Object,
  Missing,
  Invalid,
};

// Deserializes the object an entry refers to. The result holds a reference: the object may not
// be owned by anything else yet.
template <typename T>
Reference Resolve(const json* item, vtkDeserializer* deserializer, vtkSmartPointer<T>& result)
{
  result = nullptr;
  if (!item || item->is_null() || (item->is_object() && !item->contains("Id")))
  {
    return Reference::None;
  }
  const json id = item->is_object() ? item->at("Id") : json();
  if (!id.is_number_integer() || id <= 0 || id > std::numeric_limits<vtkTypeUInt32>::max())
  {
    vtkErrorWithObjectMacro(deserializer, << "Invalid transfer function entry " << item->dump());
    return Reference::Invalid;
  }
  const auto identifier = id.get<vtkTypeUInt32>();
  auto subObject = deserializer->GetContext()->GetObjectAtId(identifier);
  if (!deserializer->DeserializeJSON(identifier, subObject))
  {
    return Reference::Invalid; // The deserializer reported the error.
  }
  result = T::SafeDownCast(subObject);
  if (subObject != nullptr && result == nullptr)
  {
    vtkErrorWithObjectMacro(deserializer, << "Object " << identifier << " is a "
                                          << subObject->GetClassName()
                                          << ", which cannot be used here");
    return Reference::Invalid;
  }
  return subObject != nullptr ? Reference::Object : Reference::Missing;
}

// Applies the functions a state lists for a component. The context only holds weak references
// and deserializes an object once per update, so `resolved` keeps a color function shared by
// several components alive even when this component does not use it.
bool DeserializeComponent(const json& state, vtkVolumeProperty* object, int component,
  vtkDeserializer* deserializer, std::vector<vtkSmartPointer<vtkObjectBase>>& resolved)
{
  bool success = true;
  auto resolve = [&](const char* key, auto& result)
  {
    const Reference reference = Resolve(GetEntry(state, key, component), deserializer, result);
    success &= reference != Reference::Invalid;
    return reference;
  };
  vtkSmartPointer<vtkPiecewiseFunction> gray, scalar, gradient;
  vtkSmartPointer<vtkColorTransferFunction> rgb;
  vtkSmartPointer<vtkImageData> table;
  const Reference grayReference = resolve("GrayTransferFunction", gray);
  const Reference rgbReference = resolve("RGBTransferFunction", rgb);
  resolved.insert(resolved.end(), { gray, rgb });
  if (resolve("ScalarOpacityFunction", scalar) == Reference::Object)
  {
    object->SetScalarOpacityFunction(component, scalar);
  }
  if (resolve("GradientOpacityFunction", gradient) == Reference::Object)
  {
    object->SetGradientOpacityFunction(component, gradient);
  }
  if (resolve("TransferFunction2D", table) == Reference::Object)
  {
    object->SetTransferFunction2D(component, table);
  }
  const bool grayMarked = IsActive(state, "GrayTransferFunction", component);
  const bool rgbMarked = IsActive(state, "RGBTransferFunction", component);
  // Leave the color as it is until the functions it refers to are available.
  if (grayReference > Reference::Object || rgbReference > Reference::Object ||
    (!grayMarked && !rgbMarked && !gray && !rgb))
  {
    return success;
  }
  // The RGB function wins when both are marked, as when a partial state is merged into a saved
  // one, and when none is, as in states written by earlier versions.
  bool useThreeChannels;
  if (grayMarked || rgbMarked)
  {
    useThreeChannels = rgbMarked;
  }
  else
  {
    useThreeChannels = (rgb != nullptr);
  }
  const int channels = useThreeChannels ? 3 : 1;
  // Call the setters only for what changes so that reapplying a state leaves the property
  // unmodified. A null function leaves the stored one in place: a state saved before a function
  // was created through a method call must not delete it when applied again.
  if (gray && object->GetStoredGrayTransferFunction(component) != gray)
  {
    object->SetColor(component, gray);
  }
  if (rgb && object->GetStoredRGBTransferFunction(component) != rgb)
  {
    object->SetColor(component, rgb);
  }
  if (object->GetColorChannels(component) != channels)
  {
    channels == 1 ? object->SetColor(component, object->GetStoredGrayTransferFunction(component))
                  : object->SetColor(component, object->GetStoredRGBTransferFunction(component));
  }
  return success;
}
}

static json Serialize_vtkVolumeProperty(vtkObjectBase* objectBase, vtkSerializer* serializer)
{
  json state;
  auto object = vtkVolumeProperty::SafeDownCast(objectBase);
  if (auto f = serializer->GetHandler(typeid(vtkVolumeProperty::Superclass)))
  {
    state = f(object, serializer);
  }
  state["SuperClassNames"].push_back("vtkObject");
  state["IndependentComponents"] = object->GetIndependentComponents();
  state["InterpolationType"] = object->GetInterpolationType();
  auto append = [&](const char* key, vtkObjectBase* function) -> json&
  { return state[key].emplace_back(serializer->SerializeJSON(function)); };
  for (int component = 0; component < VTK_MAX_VRCOMP; ++component)
  {
    // Read the stored functions: GetGrayTransferFunction() and GetRGBTransferFunction() would
    // create missing ones and change the color channels.
    json& gray = append("GrayTransferFunction", object->GetStoredGrayTransferFunction(component));
    json& rgb = append("RGBTransferFunction", object->GetStoredRGBTransferFunction(component));
    // A component with no function keeps the default gray selection, which needs no mark.
    const bool grayActive = object->GetColorChannels(component) == 1;
    if (!grayActive || !gray.is_null() || !rgb.is_null())
    {
      (grayActive ? gray : rgb)[ActiveKey] = true;
    }
    append("ScalarOpacityFunction", object->GetScalarOpacityFunction(component));
    append("GradientOpacityFunction", object->GetGradientOpacityFunction(component));
    append("TransferFunction2D", object->GetTransferFunction2D(component));
  }
  state["ScalarOpacityUnitDistance"] = object->GetScalarOpacityUnitDistance();
  state["TransferFunctionMode"] = object->GetTransferFunctionMode();
  state["DisableGradientOpacity"] = object->GetDisableGradientOpacity();
  state["Shade"] = object->GetShade();
  state["Ambient"] = object->GetAmbient();
  state["Diffuse"] = object->GetDiffuse();
  state["Specular"] = object->GetSpecular();
  state["SpecularPower"] = object->GetSpecularPower();
  state["IsoSurfaceValues"] = serializer->SerializeJSON(object->GetIsoSurfaceValues());
  state["SliceFunction"] = serializer->SerializeJSON(object->GetSliceFunction());
  state["ScatteringAnisotropy"] = object->GetScatteringAnisotropy();
  state["UseClippedVoxelIntensity"] = object->GetUseClippedVoxelIntensity();
  state["ClippedVoxelIntensity"] = object->GetClippedVoxelIntensity();
  return state;
}

static bool Deserialize_vtkVolumeProperty(
  const json& state, vtkObjectBase* objectBase, vtkDeserializer* deserializer)
{
  auto object = vtkVolumeProperty::SafeDownCast(objectBase);
  if (object == nullptr)
  {
    vtkErrorWithObjectMacro(deserializer, << __func__ << ": object not a vtkVolumeProperty");
    return false;
  }
  auto f = deserializer->GetHandler(typeid(vtkVolumeProperty::Superclass));
  if (f && !f(state, object, deserializer))
  {
    vtkErrorWithObjectMacro(deserializer, << "Superclass deserialization failed");
    return false;
  }
  // Setting a transfer function changes TransferFunctionMode, which is restored after them.
  VTK_DESERIALIZE_VALUE_FROM_STATE(IndependentComponents, int, state, object);
  VTK_DESERIALIZE_VALUE_FROM_STATE(InterpolationType, int, state, object);
  std::vector<vtkSmartPointer<vtkObjectBase>> resolved;
  bool success = true;
  for (int component = 0; component < VTK_MAX_VRCOMP; ++component)
  {
    success &= DeserializeComponent(state, object, component, deserializer, resolved);
  }
  VTK_DESERIALIZE_VALUE_FROM_STATE(ScalarOpacityUnitDistance, double, state, object);
  VTK_DESERIALIZE_VALUE_FROM_STATE(TransferFunctionMode, int, state, object);
  VTK_DESERIALIZE_VALUE_FROM_STATE(DisableGradientOpacity, int, state, object);
  VTK_DESERIALIZE_VALUE_FROM_STATE(Shade, int, state, object);
  VTK_DESERIALIZE_VALUE_FROM_STATE(Ambient, double, state, object);
  VTK_DESERIALIZE_VALUE_FROM_STATE(Diffuse, double, state, object);
  VTK_DESERIALIZE_VALUE_FROM_STATE(Specular, double, state, object);
  VTK_DESERIALIZE_VALUE_FROM_STATE(SpecularPower, double, state, object);
  // The property owns its contour values; restore the state into that object.
  const auto iso = state.find("IsoSurfaceValues");
  if (iso != state.end() && iso->is_object() && iso->contains("Id"))
  {
    const json& id = iso->at("Id");
    if (!id.is_number_integer() || id <= 0 || id > std::numeric_limits<vtkTypeUInt32>::max())
    {
      vtkErrorWithObjectMacro(deserializer, << "Invalid IsoSurfaceValues entry " << iso->dump());
      success = false;
    }
    else
    {
      auto identifier = id.get<vtkTypeUInt32>();
      vtkSmartPointer<vtkObjectBase> subObject = object->GetIsoSurfaceValues();
      if (deserializer->GetContext()->GetObjectAtId(identifier) != subObject)
      {
        deserializer->GetContext()->RegisterObject(subObject, identifier);
      }
      success &= deserializer->DeserializeJSON(identifier, subObject);
    }
  }
  VTK_DESERIALIZE_VTK_OBJECT_FROM_STATE(
    SliceFunction, vtkImplicitFunction, state, object, deserializer);
  const auto slice = state.find("SliceFunction");
  if (slice != state.end() && slice->is_null())
  {
    object->SetSliceFunction(nullptr);
  }
  VTK_DESERIALIZE_VALUE_FROM_STATE(ScatteringAnisotropy, float, state, object);
  VTK_DESERIALIZE_VALUE_FROM_STATE(UseClippedVoxelIntensity, int, state, object);
  VTK_DESERIALIZE_VALUE_FROM_STATE(ClippedVoxelIntensity, double, state, object);
  return success;
}

int RegisterHandlers_vtkVolumePropertySerDesHelper(
  void* ser, void* deser, void* vtkNotUsed(invoker))
{
  int success = 0;
  if (auto* serializer = vtkSerializer::SafeDownCast(static_cast<vtkObjectBase*>(ser)))
  {
    serializer->RegisterHandler(typeid(vtkVolumeProperty), Serialize_vtkVolumeProperty);
    success = 1;
  }
  if (auto* deserializer = vtkDeserializer::SafeDownCast(static_cast<vtkObjectBase*>(deser)))
  {
    deserializer->RegisterHandler(typeid(vtkVolumeProperty), Deserialize_vtkVolumeProperty);
    deserializer->RegisterConstructor(
      "vtkVolumeProperty", []() { return vtkVolumeProperty::New(); });
    success = 1;
  }
  return success;
}
