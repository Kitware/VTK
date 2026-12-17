// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * @class vtkTestSerDesSession
 * @brief Sends objects from one marshal context to another, like a server and its client.
 *
 * The two contexts share nothing, so the client only gets what is in the states and the blobs.
 * Use it in tests that are added when VTK_WRAP_SERIALIZATION is on.
 */

#ifndef vtkTestSerDesSession_h
#define vtkTestSerDesSession_h

#include "vtkDeserializer.h"
#include "vtkInvoker.h"
#include "vtkLogger.h"
#include "vtkMarshalContext.h"
#include "vtkNew.h"
#include "vtkSerializer.h"
#include "vtkSmartPointer.h"
#include "vtkTypeUInt8Array.h"

// clang-format off
#include "vtk_nlohmannjson.h"
#include VTK_NLOHMANN_JSON(json.hpp)
// clang-format on

#include <functional>
#include <string>

VTK_ABI_NAMESPACE_BEGIN
class vtkTestSerDesSession
{
public:
  vtkTestSerDesSession()
  {
    this->Serializer->SetContext(this->ServerContext);
    this->Deserializer->SetContext(this->ClientContext);
    const char* error = nullptr;
    if (!vtkMarshalContext::CallRegistrars(
          this->Serializer, this->Deserializer, this->Invoker, &error))
    {
      vtkLog(ERROR, << "Failed to register the handlers: " << error);
    }
  }

  /**
   * Serialize an object and deserialize it on the client. Sending the same object again updates
   * the client object.
   * @param object the T* to send
   * @param edit optional function that changes the state of `object` before the client receives
   *        it, to send a state that differs from what the serializer writes
   * @return a vtkSmartPointer<T> to the client object, which is null when a step failed
   */
  template <typename T>
  vtkSmartPointer<T> Send(T* object, const std::function<void(nlohmann::json&)>& edit = nullptr)
  {
    this->ServerContext->ResetDirectDependencies();
    const auto result = this->Serializer->SerializeJSON(object);
    if (!result.contains("Id"))
    {
      return nullptr;
    }
    const auto identifier = result["Id"].template get<vtkTypeUInt32>();
    for (const auto& state : this->ServerContext->States())
    {
      nlohmann::json received = state;
      if (edit && received.value("Id", 0u) == identifier)
      {
        edit(received);
      }
      this->ClientContext->RegisterState(received);
    }
    for (const auto& blob : this->ServerContext->Blobs().items())
    {
      std::string hash = blob.key();
      this->ClientContext->RegisterBlob(this->ServerContext->GetBlob(hash), hash);
    }
    this->ClientContext->ResetDirectDependencies();
    auto received = this->ClientContext->GetObjectAtId(identifier);
    return this->Deserializer->DeserializeJSON(identifier, received) ? T::SafeDownCast(received)
                                                                     : nullptr;
  }

  /**
   * Get the state that the server saved for an object.
   * @param object the vtkObjectBase* that was sent, or one that it refers to
   * @return the nlohmann::json state, which is empty when the object was not serialized
   */
  nlohmann::json GetState(vtkObjectBase* object) const
  {
    return this->ServerContext->GetState(this->ServerContext->GetId(object));
  }

  /**
   * @return the vtkDeserializer of the client, to observe its errors
   */
  vtkDeserializer* GetDeserializer() { return this->Deserializer; }

private:
  vtkNew<vtkMarshalContext> ServerContext;
  vtkNew<vtkMarshalContext> ClientContext;
  vtkNew<vtkSerializer> Serializer;
  vtkNew<vtkDeserializer> Deserializer;
  vtkNew<vtkInvoker> Invoker;
};
VTK_ABI_NAMESPACE_END

#endif
// VTK-HeaderTest-Exclude: vtkTestSerDesSession.h
