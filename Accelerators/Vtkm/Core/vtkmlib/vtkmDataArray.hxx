// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-FileCopyrightText: Copyright (c) Kitware, Inc.
// SPDX-FileCopyrightText: Copyright 2019 Sandia Corporation.
// SPDX-FileCopyrightText: Copyright 2019 UT-Battelle, LLC.
// SPDX-FileCopyrightText: Copyright 2019 Los Alamos National Security.
// SPDX-License-Identifier: LicenseRef-BSD-3-Clause-Sandia-LANL-USGov
#ifndef vtkmDataArray_hxx
#define vtkmDataArray_hxx

#include "vtkAOSDataArrayTemplate.h"
#include "vtkAffineArray.h"
#include "vtkCollection.h"
#include "vtkConstantArray.h"
#include "vtkMemoryDescriptor.h"
#include "vtkObjectFactory.h"
#include "vtkSOADataArrayTemplate.h"
#include "vtkStringFormatter.h"
#include "vtkmDataArrayUtilities.h"

#include <viskores/cont/ArrayCopy.h>
#include <viskores/cont/ArrayHandleConstant.h>
#include <viskores/cont/ArrayHandleCounting.h>
#include <viskores/cont/ArrayHandleIndex.h>
#include <viskores/cont/ArrayHandleRecombineVec.h>
#include <viskores/cont/ArrayHandleRuntimeVec.h>
#include <viskores/cont/ArrayHandleSOA.h>
#include <viskores/cont/ArrayHandleTransform.h>
#include <viskores/cont/ArrayRangeCompute.h>
#include <viskores/cont/RuntimeDeviceTracker.h>
#include <viskores/cont/UnknownArrayHandle.h>

#include <algorithm>
#include <cassert>
#include <string>
#include <type_traits>

#ifndef vtkmDataArray_h
#error "vtkmDataArray.hxx should only be included from vtkmDataArray.h."
#include <vtkmDataArray.h> // For IDEs
#endif

namespace fromvtkm
{
VTK_ABI_NAMESPACE_BEGIN

//-----------------------------------------------------------------------------
struct NotMaskValue
{
  viskores::UInt8 MaskValue;

  VISKORES_EXEC_CONT viskores::UInt8 operator()(viskores::UInt8 value) const
  {
    return static_cast<viskores::UInt8>(value != this->MaskValue);
  }
};

//-----------------------------------------------------------------------------
template <typename T>
class ArrayHandleHelperBase
{
public:
  using ValueType = T;

  ArrayHandleHelperBase(const viskores::cont::UnknownArrayHandle& vtkmArray)
    : VtkmArray(vtkmArray)
  {
    assert(vtkmArray.IsBaseComponentType<T>());
  }

  virtual ~ArrayHandleHelperBase() = default;

  enum class HelperType
  {
    Unknown,
    Read,
    Write
  };
  virtual HelperType GetHelperType() const = 0;

  viskores::IdComponent GetNumberOfComponents() const
  {
    return this->VtkmArray.GetNumberOfComponentsFlat();
  }

  void Reallocate(const vtkmDataArray<T>* self, viskores::Id numberOfTuples)
  {
    this->VtkmArray.Allocate(numberOfTuples, viskores::CopyFlag::On);
    this->ResetHelper(self);
  }

  bool ComputeScalarRange(const vtkmDataArray<T>* self, double* ranges, const unsigned char* ghosts,
    viskores::UInt8 ghostValueToSkip, bool finitesOnly);
  bool ComputeVectorRange(const vtkmDataArray<T>* self, double range[2],
    const unsigned char* ghosts, viskores::UInt8 ghostValueToSkip, bool finitesOnly);

  viskores::cont::UnknownArrayHandle GetArrayHandle() const { return this->VtkmArray; }

  virtual void GetTuple(
    const vtkmDataArray<T>* self, viskores::Id valIdx, ValueType* values) const = 0;
  virtual void SetTuple(
    const vtkmDataArray<T>* self, viskores::Id valIdx, const ValueType* values) = 0;
  virtual ValueType GetComponent(
    const vtkmDataArray<T>* self, viskores::Id valIdx, viskores::IdComponent compIdx) const = 0;
  virtual void SetComponent(const vtkmDataArray<T>* self, viskores::Id valIdx,
    viskores::IdComponent compIdx, const ValueType& value) = 0;

protected:
  viskores::cont::UnknownArrayHandle VtkmArray;

private:
  // Some operations might invalidate portals and other information pulled from the ArrayHandle,
  // so reset the helper registered with the vtkmDataArray so that they get re-pulled if necessary.
  void ResetHelper(const vtkmDataArray<T>* self);
};

template <typename T>
class ArrayHandleHelperUnknown : public ArrayHandleHelperBase<T>
{
public:
  ArrayHandleHelperUnknown(const viskores::cont::UnknownArrayHandle& array)
    : ArrayHandleHelperBase<T>(array)
  {
  }
  using typename ArrayHandleHelperBase<T>::HelperType;

  HelperType GetHelperType() const override { return HelperType::Unknown; }

  void GetTuple(const vtkmDataArray<T>* self, viskores::Id valIdx, T* values) const override;
  void SetTuple(const vtkmDataArray<T>* self, viskores::Id valIdx, const T* values) override;
  T GetComponent(const vtkmDataArray<T>* self, viskores::Id valIdx,
    viskores::IdComponent compIdx) const override;
  void SetComponent(const vtkmDataArray<T>* self, viskores::Id valIdx,
    viskores::IdComponent compIdx, const T& value) override;

private:
  ArrayHandleHelperBase<T>* SwapReadHelper(const vtkmDataArray<T>* self) const;
  ArrayHandleHelperBase<T>* SwapWriteHelper(const vtkmDataArray<T>* self) const;
};

template <typename T>
std::unique_ptr<ArrayHandleHelperBase<T>> MakeArrayHandleHelperUnknown(
  const viskores::cont::UnknownArrayHandle& array)
{
  return std::unique_ptr<ArrayHandleHelperBase<T>>{ new ArrayHandleHelperUnknown<T>(array) };
}

template <typename ArrayHandleType>
class ArrayHandleHelperWrite
  : public ArrayHandleHelperBase<
      typename viskores::VecTraits<typename ArrayHandleType::ValueType>::BaseComponentType>
{
  using T = typename viskores::VecTraits<typename ArrayHandleType::ValueType>::BaseComponentType;

public:
  ArrayHandleHelperWrite(const viskores::cont::UnknownArrayHandle& array);

  using typename ArrayHandleHelperBase<T>::HelperType;

  HelperType GetHelperType() const override { return HelperType::Write; }

  void GetTuple(const vtkmDataArray<T>* self, viskores::Id valIdx, T* values) const override;
  void SetTuple(const vtkmDataArray<T>* self, viskores::Id valIdx, const T* values) override;
  T GetComponent(const vtkmDataArray<T>* self, viskores::Id valIdx,
    viskores::IdComponent compIdx) const override;
  void SetComponent(const vtkmDataArray<T>* self, viskores::Id valIdx,
    viskores::IdComponent compIdx, const T& value) override;

private:
  ArrayHandleType TypedArray;
  typename ArrayHandleType::WritePortalType WritePortal;
};

template <typename ArrayHandleType>
std::unique_ptr<ArrayHandleHelperBase<
  typename viskores::VecTraits<typename ArrayHandleType::ValueType>::BaseComponentType>>
MakeArrayHandleHelperWrite(const ArrayHandleType& array)
{
  return std::unique_ptr<ArrayHandleHelperBase<
    typename viskores::VecTraits<typename ArrayHandleType::ValueType>::BaseComponentType>>{
    new ArrayHandleHelperWrite<ArrayHandleType>(array)
  };
}

template <typename ArrayHandleType>
class ArrayHandleHelperRead
  : public ArrayHandleHelperBase<
      typename viskores::VecTraits<typename ArrayHandleType::ValueType>::BaseComponentType>
{
  using T = typename viskores::VecTraits<typename ArrayHandleType::ValueType>::BaseComponentType;

public:
  ArrayHandleHelperRead(const viskores::cont::UnknownArrayHandle& array);

  using typename ArrayHandleHelperBase<T>::HelperType;

  HelperType GetHelperType() const override { return HelperType::Read; }

  void GetTuple(const vtkmDataArray<T>* self, viskores::Id valIdx, T* values) const override;
  void SetTuple(const vtkmDataArray<T>* self, viskores::Id valIdx, const T* values) override;
  T GetComponent(const vtkmDataArray<T>* self, viskores::Id valIdx,
    viskores::IdComponent compIdx) const override;
  void SetComponent(const vtkmDataArray<T>* self, viskores::Id valIdx,
    viskores::IdComponent compIdx, const T& value) override;

private:
  ArrayHandleType TypedArray;
  typename ArrayHandleType::ReadPortalType ReadPortal;
};

template <typename ArrayHandleType>
std::unique_ptr<ArrayHandleHelperBase<
  typename viskores::VecTraits<typename ArrayHandleType::ValueType>::BaseComponentType>>
MakeArrayHandleHelperRead(const ArrayHandleType& array)
{
  return std::unique_ptr<ArrayHandleHelperBase<
    typename viskores::VecTraits<typename ArrayHandleType::ValueType>::BaseComponentType>>{
    new ArrayHandleHelperRead<ArrayHandleType>(array)
  };
}

//-----------------------------------------------------------------------------
template <typename T>
bool ArrayHandleHelperBase<T>::ComputeScalarRange(const vtkmDataArray<T>* self, double* ranges,
  const unsigned char* ghosts, viskores::UInt8 ghostValueToSkip, bool finitesOnly)
{
  if (this->VtkmArray.GetNumberOfValues() < 1)
  {
    for (int i = 0; i < this->GetNumberOfComponents(); ++i)
    {
      ranges[(2 * i) + 0] = VTK_DOUBLE_MAX;
      ranges[(2 * i) + 1] = VTK_DOUBLE_MIN;
    }
    return false;
  }

  viskores::cont::ArrayHandle<viskores::UInt8> ghostArray;
  if (ghosts)
  {
    ghostArray = viskores::cont::make_ArrayHandle(
      ghosts, this->VtkmArray.GetNumberOfValues(), viskores::CopyFlag::Off);
    if (ghostValueToSkip != 0)
    {
      auto transform =
        viskores::cont::make_ArrayHandleTransform(ghostArray, NotMaskValue{ ghostValueToSkip });
      viskores::cont::ArrayHandle<viskores::UInt8> newGhostArray;
      viskores::cont::ArrayCopy(transform, newGhostArray);
      ghostArray = newGhostArray;
    }
  }

  viskores::cont::ArrayHandle<viskores::Range> rangeArray =
    viskores::cont::ArrayRangeCompute(this->VtkmArray, ghostArray, finitesOnly);

  auto rangePortal = rangeArray.ReadPortal();
  for (viskores::IdComponent index = 0; index < rangePortal.GetNumberOfValues(); ++index)
  {
    viskores::Range r = rangePortal.Get(index);
    ranges[(2 * index) + 0] = r.Min;
    ranges[(2 * index) + 1] = r.Max;
  }

  this->ResetHelper(self);
  return true;
}

template <typename T>
bool ArrayHandleHelperBase<T>::ComputeVectorRange(const vtkmDataArray<T>* self, double range[2],
  const unsigned char* ghosts, viskores::UInt8 ghostValueToSkip, bool finitesOnly)
{
  if (this->VtkmArray.GetNumberOfValues() < 1)
  {
    range[0] = VTK_DOUBLE_MAX;
    range[1] = VTK_DOUBLE_MIN;
    return false;
  }

  viskores::cont::ArrayHandle<viskores::UInt8> ghostArray;
  if (ghosts)
  {
    ghostArray = viskores::cont::make_ArrayHandle(
      ghosts, this->VtkmArray.GetNumberOfValues(), viskores::CopyFlag::Off);
    if (ghostValueToSkip != 0)
    {
      auto transform =
        viskores::cont::make_ArrayHandleTransform(ghostArray, NotMaskValue{ ghostValueToSkip });
      viskores::cont::ArrayHandle<viskores::UInt8> newGhostArray;
      viskores::cont::ArrayCopy(transform, newGhostArray);
      ghostArray = newGhostArray;
    }
  }

  viskores::Range r =
    viskores::cont::ArrayRangeComputeMagnitude(this->VtkmArray, ghostArray, finitesOnly);

  range[0] = r.Min;
  range[1] = r.Max;

  this->ResetHelper(self);
  return true;
}

template <typename T>
void ArrayHandleHelperBase<T>::ResetHelper(const vtkmDataArray<T>* self)
{
  // Only Reallocate and the range computations call this. Both are reached through vtkDataArray
  // methods that are not thread-safe (resizing, GetRange/ComputeRange), so no other thread
  // accesses self here and the replaced helpers can be freed. `this` is kept because it is the
  // current helper (Helpers.back()) and is still running.
  self->Helpers.erase(self->Helpers.begin(), self->Helpers.end() - 1);
  self->SetHelper(MakeArrayHandleHelperUnknown<T>(this->VtkmArray));
}

//-----------------------------------------------------------------------------
template <typename T>
void ArrayHandleHelperUnknown<T>::GetTuple(
  const vtkmDataArray<T>* self, viskores::Id valIdx, T* values) const
{
  std::scoped_lock<std::mutex> lock(self->Mutex);
  // Check if we already have a suitable helper for reading
  auto* helper = self->Helper.load(std::memory_order_relaxed);
  if (helper->GetHelperType() != HelperType::Read && helper->GetHelperType() != HelperType::Write)
  {
    helper = this->SwapReadHelper(self);
  }
  helper->GetTuple(self, valIdx, values);
}

template <typename T>
void ArrayHandleHelperUnknown<T>::SetTuple(
  const vtkmDataArray<T>* self, viskores::Id valIdx, const T* values)
{
  std::scoped_lock<std::mutex> lock(self->Mutex);
  // Check if we already have a suitable helper for writing
  auto* helper = self->Helper.load(std::memory_order_relaxed);
  if (helper->GetHelperType() != HelperType::Write)
  {
    helper = this->SwapWriteHelper(self);
  }
  helper->SetTuple(self, valIdx, values);
}

template <typename T>
T ArrayHandleHelperUnknown<T>::GetComponent(
  const vtkmDataArray<T>* self, viskores::Id valIdx, viskores::IdComponent compIdx) const
{
  std::scoped_lock<std::mutex> lock(self->Mutex);
  // Check if we already have a suitable helper for reading
  auto* helper = self->Helper.load(std::memory_order_relaxed);
  if (helper->GetHelperType() != HelperType::Read && helper->GetHelperType() != HelperType::Write)
  {
    helper = this->SwapReadHelper(self);
  }
  return helper->GetComponent(self, valIdx, compIdx);
}

template <typename T>
void ArrayHandleHelperUnknown<T>::SetComponent(
  const vtkmDataArray<T>* self, viskores::Id valIdx, viskores::IdComponent compIdx, const T& value)
{
  std::scoped_lock<std::mutex> lock(self->Mutex);
  // Check if we already have a suitable helper for writing
  auto* helper = self->Helper.load(std::memory_order_relaxed);
  if (helper->GetHelperType() != HelperType::Write)
  {
    helper = this->SwapWriteHelper(self);
  }
  helper->SetComponent(self, valIdx, compIdx, value);
}

template <typename T>
ArrayHandleHelperBase<T>* ArrayHandleHelperUnknown<T>::SwapReadHelper(
  const vtkmDataArray<T>* self) const
{
  std::unique_ptr<ArrayHandleHelperBase<T>> newHelper;
  if (this->VtkmArray.template CanConvert<viskores::cont::ArrayHandleRuntimeVec<T>>())
  {
    newHelper = MakeArrayHandleHelperRead(
      this->VtkmArray.template AsArrayHandle<viskores::cont::ArrayHandleRuntimeVec<T>>());
  }
  else if (this->VtkmArray.template CanConvert<viskores::cont::ArrayHandleConstant<T>>())
  {
    newHelper = MakeArrayHandleHelperRead(
      this->VtkmArray.template AsArrayHandle<viskores::cont::ArrayHandleConstant<T>>());
  }
  else if (this->VtkmArray.template CanConvert<viskores::cont::ArrayHandleCounting<T>>())
  {
    newHelper = MakeArrayHandleHelperRead(
      this->VtkmArray.template AsArrayHandle<viskores::cont::ArrayHandleCounting<T>>());
  }
  else
  {
    if constexpr (std::is_same_v<T, viskores::Id>)
    {
      if (this->VtkmArray.template CanConvert<viskores::cont::ArrayHandleIndex>())
      {
        newHelper = MakeArrayHandleHelperRead(
          this->VtkmArray.template AsArrayHandle<viskores::cont::ArrayHandleIndex>());
      }
      else
      {
        newHelper =
          MakeArrayHandleHelperRead(this->VtkmArray.template ExtractArrayFromComponents<T>());
      }
    }
    else
    {
      newHelper =
        MakeArrayHandleHelperRead(this->VtkmArray.template ExtractArrayFromComponents<T>());
    }
  }
  self->SetHelper(std::move(newHelper));
  return self->Helper.load(std::memory_order_relaxed);
}

template <typename T>
ArrayHandleHelperBase<T>* ArrayHandleHelperUnknown<T>::SwapWriteHelper(
  const vtkmDataArray<T>* self) const
{
  std::unique_ptr<ArrayHandleHelperBase<T>> newHelper;
  if (this->VtkmArray.template CanConvert<viskores::cont::ArrayHandleRuntimeVec<T>>())
  {
    newHelper = MakeArrayHandleHelperWrite(
      this->VtkmArray.template AsArrayHandle<viskores::cont::ArrayHandleRuntimeVec<T>>());
  }
  else
  {
    newHelper =
      MakeArrayHandleHelperWrite(this->VtkmArray.template ExtractArrayFromComponents<T>());
  }
  self->SetHelper(std::move(newHelper));
  return self->Helper.load(std::memory_order_relaxed);
}

//-----------------------------------------------------------------------------
template <typename ArrayHandleType>
ArrayHandleHelperWrite<ArrayHandleType>::ArrayHandleHelperWrite(
  const viskores::cont::UnknownArrayHandle& array)
  : ArrayHandleHelperBase<T>(array)
  , TypedArray(array.AsArrayHandle<ArrayHandleType>())
  , WritePortal(TypedArray.WritePortal())
{
}

template <typename ArrayHandleType>
void ArrayHandleHelperWrite<ArrayHandleType>::GetTuple(
  const vtkmDataArray<T>*, viskores::Id valIdx, T* values) const
{
  auto tuple = this->WritePortal.Get(valIdx);
  using VTraits = viskores::VecTraits<decltype(tuple)>;
  for (viskores::IdComponent cIndex = 0; cIndex < VTraits::GetNumberOfComponents(tuple); ++cIndex)
  {
    values[cIndex] = VTraits::GetComponent(tuple, cIndex);
  }
}

namespace detail
{
template <typename ArrayPortal, typename T>
void SetTupleImpl(const ArrayPortal& portal, viskores::Id valIdx, const T* values, std::true_type)
{
  // It's a little weird to get a value to set it, but these arrays with variable length Vecs
  // actually return a reference back to the array, so you are actually just setting values
  // into the array.
  auto tuple = portal.Get(valIdx);
  using VTraits = viskores::VecTraits<decltype(tuple)>;
  for (viskores::IdComponent cIndex = 0; cIndex < VTraits::GetNumberOfComponents(tuple); ++cIndex)
  {
    VTraits::SetComponent(tuple, cIndex, values[cIndex]);
  }
  portal.Set(valIdx, tuple);
}
template <typename ArrayPortal, typename T>
void SetTupleImpl(const ArrayPortal&, viskores::Id, const T*, std::false_type)
{
  assert(0 && "Attempted to write to read-only Viskores array.");
}
} // namespace detail

template <typename ArrayHandleType>
void ArrayHandleHelperWrite<ArrayHandleType>::SetTuple(
  const vtkmDataArray<T>* vtkNotUsed(self), viskores::Id valIdx, const T* values)
{
  detail::SetTupleImpl(this->WritePortal, valIdx, values,
    viskores::internal::PortalSupportsSets<decltype(this->WritePortal)>{});
}

template <typename ArrayHandleType>
auto ArrayHandleHelperWrite<ArrayHandleType>::GetComponent(const vtkmDataArray<T>* vtkNotUsed(self),
  viskores::Id valIdx, viskores::IdComponent compIdx) const -> T
{
  auto tuple = this->WritePortal.Get(valIdx);
  using VTraits = viskores::VecTraits<decltype(tuple)>;
  return VTraits::GetComponent(tuple, compIdx);
}

namespace detail
{
template <typename ArrayPortal, typename T>
void SetComponentImpl(const ArrayPortal& portal, viskores::Id valIdx, viskores::IdComponent compIdx,
  const T& value, std::true_type)
{
  // It's a little weird to get a value to set it, but these arrays with variable length Vecs
  // actually return a reference back to the array, so you are actually just setting values
  // into the array.
  auto tuple = portal.Get(valIdx);
  using VTraits = viskores::VecTraits<decltype(tuple)>;
  VTraits::SetComponent(tuple, compIdx, value);
  portal.Set(valIdx, tuple);
}
template <typename ArrayPortal, typename T>
void SetComponentImpl(
  const ArrayPortal&, viskores::Id, viskores::IdComponent, const T&, std::false_type)
{
  assert(0 && "Attempted to write to read-only Viskores array.");
}
} // namespace detail

template <typename ArrayHandleType>
void ArrayHandleHelperWrite<ArrayHandleType>::SetComponent(const vtkmDataArray<T>* vtkNotUsed(self),
  viskores::Id valIdx, viskores::IdComponent compIdx, const T& value)
{
  detail::SetComponentImpl(this->WritePortal, valIdx, compIdx, value,
    viskores::internal::PortalSupportsSets<decltype(this->WritePortal)>{});
}

//-----------------------------------------------------------------------------
// The write helper does all that the read helper does and more. However, we have a separate
// read helper because the construction of the write helper will delete any data on the
// device, so we have a read subset that allows leaving the data on the device.
template <typename ArrayHandleType>
ArrayHandleHelperRead<ArrayHandleType>::ArrayHandleHelperRead(
  const viskores::cont::UnknownArrayHandle& array)
  : ArrayHandleHelperBase<T>(array)
  , TypedArray(array.AsArrayHandle<ArrayHandleType>())
  , ReadPortal(TypedArray.ReadPortal())
{
}

template <typename ArrayHandleType>
void ArrayHandleHelperRead<ArrayHandleType>::GetTuple(
  const vtkmDataArray<T>*, viskores::Id valIdx, T* values) const
{
  auto tuple = this->ReadPortal.Get(valIdx);
  using VTraits = viskores::VecTraits<decltype(tuple)>;
  for (viskores::IdComponent cIndex = 0; cIndex < VTraits::GetNumberOfComponents(tuple); ++cIndex)
  {
    values[cIndex] = VTraits::GetComponent(tuple, cIndex);
  }
}

template <typename ArrayHandleType>
void ArrayHandleHelperRead<ArrayHandleType>::SetTuple(
  const vtkmDataArray<T>* self, viskores::Id valIdx, const T* values)
{
  std::scoped_lock<std::mutex> lock(self->Mutex);
  // Check if we already have a suitable helper for writing
  auto* helper = self->Helper.load(std::memory_order_relaxed);
  if (helper->GetHelperType() != HelperType::Write)
  {
    self->SetHelper(MakeArrayHandleHelperWrite(this->TypedArray));
    helper = self->Helper.load(std::memory_order_relaxed);
  }
  helper->SetTuple(self, valIdx, values);
}

template <typename ArrayHandleType>
auto ArrayHandleHelperRead<ArrayHandleType>::GetComponent(const vtkmDataArray<T>* vtkNotUsed(self),
  viskores::Id valIdx, viskores::IdComponent compIdx) const -> T
{
  auto tuple = this->ReadPortal.Get(valIdx);
  using VTraits = viskores::VecTraits<decltype(tuple)>;
  return VTraits::GetComponent(tuple, compIdx);
}

template <typename ArrayHandleType>
void ArrayHandleHelperRead<ArrayHandleType>::SetComponent(
  const vtkmDataArray<T>* self, viskores::Id valIdx, viskores::IdComponent compIdx, const T& value)
{
  std::scoped_lock<std::mutex> lock(self->Mutex);
  // Check if we already have a suitable helper for writing
  auto* helper = self->Helper.load(std::memory_order_relaxed);
  if (helper->GetHelperType() != HelperType::Write)
  {
    self->SetHelper(MakeArrayHandleHelperWrite(this->TypedArray));
    helper = self->Helper.load(std::memory_order_relaxed);
  }
  helper->SetComponent(self, valIdx, compIdx, value);
}

VTK_ABI_NAMESPACE_END
} // fromvtkm

VTK_ABI_NAMESPACE_BEGIN
//=============================================================================
template <typename T>
vtkmDataArray<T>::vtkmDataArray() = default;

template <typename T>
vtkmDataArray<T>::~vtkmDataArray() = default;

template <typename T>
vtkmDataArray<T>* vtkmDataArray<T>::New()
{
  VTK_STANDARD_NEW_BODY(vtkmDataArray<T>);
}

template <typename T>
void vtkmDataArray<T>::SetHelper(std::unique_ptr<fromvtkm::ArrayHandleHelperBase<T>> helper) const
{
  this->Helper.store(helper.get(), std::memory_order_release);
  this->Helpers.push_back(std::move(helper));
}

template <typename T>
void vtkmDataArray<T>::SetVtkmArrayHandle(const viskores::cont::UnknownArrayHandle& ah)
{
  this->Helpers.clear();
  this->SetHelper(fromvtkm::MakeArrayHandleHelperUnknown<T>(ah));

  this->SetNumberOfComponents(
    this->Helper.load(std::memory_order_acquire)->GetNumberOfComponents());
  this->Capacity = ah.GetNumberOfValues() * this->GetNumberOfComponents();
  this->MaxId = this->Capacity - 1;
}

template <typename T>
viskores::cont::UnknownArrayHandle vtkmDataArray<T>::GetVtkmUnknownArrayHandle() const
{
  auto* helper = this->Helper.load(std::memory_order_acquire);
  if (helper)
  {
    return helper->GetArrayHandle();
  }
  return {};
}

//-----------------------------------------------------------------------------
template <typename T>
T* vtkmDataArray<T>::GetPointer(vtkIdType valueIdx)
{
  viskores::cont::ArrayHandleRuntimeVec<T> array{ this->GetNumberOfComponents() };
  if (this->GetVtkmUnknownArrayHandle().template CanConvert<decltype(array)>())
  {
    this->GetVtkmUnknownArrayHandle().AsArrayHandle(array);
  }
  else
  {
    // Data does not appear to be in a basic layout. Copy array.
    viskores::cont::ArrayCopy(this->GetVtkmUnknownArrayHandle(), array);
    this->SetVtkmArrayHandle(array);
  }

  // Get the write pointer to the data (since there is no way to know whether
  // this array will be written to).
  T* pointer = array.GetComponentsArray().GetWritePointer();
  return &pointer[valueIdx];
}

//-----------------------------------------------------------------------------
template <typename T>
void* vtkmDataArray<T>::GetVoidPointer(vtkIdType valueIdx)
{
  return this->GetPointer(valueIdx);
}

//-----------------------------------------------------------------------------
template <typename T>
T* vtkmDataArray<T>::GetDevicePointer(vtkIdType valueIdx)
{
  viskores::cont::ArrayHandleRuntimeVec<T> array{ this->GetNumberOfComponents() };
  if (this->GetVtkmUnknownArrayHandle().template CanConvert<decltype(array)>())
  {
    this->GetVtkmUnknownArrayHandle().AsArrayHandle(array);
  }
  else
  {
    // Data does not appear to be in a basic layout. Copy array.
    viskores::cont::ArrayCopy(this->GetVtkmUnknownArrayHandle(), array);
    this->SetVtkmArrayHandle(array);
  }

  // Get the write pointer to the data (since there is no way to know whether
  // this array will be written to).
  auto& tracker = viskores::cont::GetRuntimeDeviceTracker();
  viskores::cont::Token token;
  if (tracker.CanRunOn(viskores::cont::DeviceAdapterTagCuda{}))
  {
    T* pointer = array.GetComponentsArray().GetWritePointer(viskores::cont::DeviceAdapterTagCuda{});
    return &(pointer[valueIdx]);
  }
  if (tracker.CanRunOn(viskores::cont::DeviceAdapterTagKokkos{}))
  {
    T* pointer =
      array.GetComponentsArray().GetWritePointer(viskores::cont::DeviceAdapterTagKokkos{});
    return &(pointer[valueIdx]);
  }
  return nullptr;
}

//-----------------------------------------------------------------------------
template <typename T>
void* vtkmDataArray<T>::GetDeviceVoidPointer(vtkIdType valueIdx)
{
  return this->GetDevicePointer(valueIdx);
}

//-----------------------------------------------------------------------------
template <typename T>
T* vtkmDataArray<T>::WritePointer(vtkIdType valueIdx, vtkIdType numValues)
{
  vtkIdType numTuples = (numValues + this->NumberOfComponents - 1) / this->NumberOfComponents;
  this->ReallocateTuples(numTuples);
  return this->GetPointer(valueIdx);
}

//-----------------------------------------------------------------------------
template <typename T>
void* vtkmDataArray<T>::WriteVoidPointer(vtkIdType valueIdx, vtkIdType numValues)
{
  return this->WritePointer(valueIdx, numValues);
}

//-----------------------------------------------------------------------------
template <typename T>
auto vtkmDataArray<T>::GetValue(vtkIdType valueIdx) const -> ValueType
{
  auto* helper = this->Helper.load(std::memory_order_acquire);
  assert(helper);
  auto idx = valueIdx / this->GetNumberOfComponents();
  auto comp = valueIdx % this->GetNumberOfComponents();
  return helper->GetComponent(this, idx, comp);
}

template <typename T>
void vtkmDataArray<T>::SetValue(vtkIdType valueIdx, ValueType value)
{
  auto* helper = this->Helper.load(std::memory_order_acquire);
  assert(helper);

  auto idx = valueIdx / this->GetNumberOfComponents();
  auto comp = valueIdx % this->GetNumberOfComponents();
  try
  {
    helper->SetComponent(this, idx, comp, value);
  }
  catch (viskores::cont::Error)
  {
    vtkErrorMacro(<< "Underlying ArrayHandle (" << helper->GetArrayHandle().GetArrayTypeName()
                  << ") does not support writes through vtkmDataArray");
  }
}

template <typename T>
void vtkmDataArray<T>::GetTypedTuple(vtkIdType tupleIdx, ValueType* tuple) const
{
  auto* helper = this->Helper.load(std::memory_order_acquire);
  assert(helper);
  helper->GetTuple(this, tupleIdx, tuple);
}

template <typename T>
void vtkmDataArray<T>::SetTypedTuple(vtkIdType tupleIdx, const ValueType* tuple)
{
  auto* helper = this->Helper.load(std::memory_order_acquire);
  assert(helper);

  try
  {
    helper->SetTuple(this, tupleIdx, tuple);
  }
  catch (viskores::cont::Error)
  {
    vtkErrorMacro(<< "Underlying ArrayHandle (" << helper->GetArrayHandle().GetArrayTypeName()
                  << ") is read-only");
  }
}

template <typename T>
auto vtkmDataArray<T>::GetTypedComponent(vtkIdType tupleIdx, int compIdx) const -> ValueType
{
  auto* helper = this->Helper.load(std::memory_order_acquire);
  assert(helper);
  return helper->GetComponent(this, tupleIdx, compIdx);
}

template <typename T>
void vtkmDataArray<T>::SetTypedComponent(vtkIdType tupleIdx, int compIdx, ValueType value)
{
  auto* helper = this->Helper.load(std::memory_order_acquire);
  assert(helper);

  try
  {
    helper->SetComponent(this, tupleIdx, compIdx, value);
  }
  catch (viskores::cont::Error)
  {
    vtkErrorMacro(<< "Underlying ArrayHandle (" << helper->GetArrayHandle().GetArrayTypeName()
                  << ") is read-only");
  }
}

//-----------------------------------------------------------------------------
template <typename T>
bool vtkmDataArray<T>::ComputeScalarRange(
  double* ranges, const unsigned char* ghosts, unsigned char ghostsToSkip)
{
  auto* helper = this->Helper.load(std::memory_order_acquire);
  if (helper)
  {
    return helper->ComputeScalarRange(this, ranges, ghosts, ghostsToSkip, false);
  }
  return false;
}

template <typename T>
bool vtkmDataArray<T>::ComputeVectorRange(
  double range[2], const unsigned char* ghosts, unsigned char ghostsToSkip)
{
  auto* helper = this->Helper.load(std::memory_order_acquire);
  if (helper)
  {
    return helper->ComputeVectorRange(this, range, ghosts, ghostsToSkip, false);
  }
  return false;
}

template <typename T>
bool vtkmDataArray<T>::ComputeFiniteScalarRange(
  double* ranges, const unsigned char* ghosts, unsigned char ghostsToSkip)
{
  auto* helper = this->Helper.load(std::memory_order_acquire);
  if (helper)
  {
    return helper->ComputeScalarRange(this, ranges, ghosts, ghostsToSkip, true);
  }
  return false;
}

template <typename T>
bool vtkmDataArray<T>::ComputeFiniteVectorRange(
  double range[2], const unsigned char* ghosts, unsigned char ghostsToSkip)
{
  auto* helper = this->Helper.load(std::memory_order_acquire);
  if (helper)
  {
    return helper->ComputeVectorRange(this, range, ghosts, ghostsToSkip, true);
  }
  return false;
}

//-----------------------------------------------------------------------------
template <typename T>
bool vtkmDataArray<T>::AllocateTuples(vtkIdType numberOfTuples)
{
  viskores::cont::ArrayHandleRuntimeVec<T> arrayHandle(this->NumberOfComponents);
  arrayHandle.Allocate(numberOfTuples);
  // Reset helper since any held portals have been invalidated.
  this->Helpers.clear();
  this->SetHelper(fromvtkm::MakeArrayHandleHelperUnknown<T>(arrayHandle));

  // Capacity and MaxId are updated by the caller
  return true;
}

//-----------------------------------------------------------------------------
template <typename T>
bool vtkmDataArray<T>::ReallocateTuples(vtkIdType numberOfTuples)
{
  auto* helper = this->Helper.load(std::memory_order_acquire);
  if (helper)
  {
    // Capacity and MaxId are updated by the caller
    try
    {
      helper->Reallocate(this, numberOfTuples);
      return true;
    }
    catch (viskores::cont::Error)
    {
      vtkErrorMacro(<< "Underlying ArrayHandle (" << helper->GetArrayHandle().GetArrayTypeName()
                    << ") does not support reallocation through vtkmDataArray");
      return false;
    }
  }
  return this->AllocateTuples(numberOfTuples);
}

//-----------------------------------------------------------------------------
template <typename T>
vtkDataArray::MemorySpace vtkmDataArray<T>::GetMemorySpace()
{
  auto pointer = this->GetDevicePointer(0);
  if (pointer)
  {
    if (vtkmDataArrayUtilities::IsCudaDevicePointer(pointer))
    {
      return vtkDataArray::MemorySpace::CudaDeviceMemory;
    }
    if (vtkmDataArrayUtilities::IsHipDevicePointer(pointer))
    {
      return vtkDataArray::MemorySpace::HipDeviceMemory;
    }
    if (vtkmDataArrayUtilities::IsLevelZeroDevicePointer(pointer))
    {
      return vtkDataArray::MemorySpace::LevelZeroDeviceMemory;
    }
  }
  return vtkDataArray::MemorySpace::HostMemory;
}

//-----------------------------------------------------------------------------
/// Address of an ArrayHandleBasic's buffer, in whichever space it lives.
///
/// Where the data *is*, not where it could be put. Asking Viskores for a
/// device pointer to host-only data makes it allocate on the device and copy,
/// and the address of that copy describes memory the array did not have
/// until it was asked -- a description that changes what it describes. So
/// the buffer is asked first whether it already lives on the device.
///
/// The write pointer, not the read one: a descriptor says where the memory is
/// and says nothing about what will be done to it, and handing out a const
/// pointer that a consumer then writes through would be worse than useless.
template <typename ComponentType>
inline vtkTypeUInt64 vtkmDescribeBufferAddress(
  const viskores::cont::ArrayHandleBasic<ComponentType>& array, const char*& space)
{
  auto& tracker = viskores::cont::GetRuntimeDeviceTracker();
  const viskores::cont::internal::Buffer& buffer = array.GetBuffers()[0];
  if (tracker.CanRunOn(viskores::cont::DeviceAdapterTagCuda{}) &&
    buffer.IsAllocatedOnDevice(viskores::cont::DeviceAdapterTagCuda{}))
  {
    space = "cuda";
    return reinterpret_cast<vtkTypeUInt64>(
      array.GetWritePointer(viskores::cont::DeviceAdapterTagCuda{}));
  }
  if (tracker.CanRunOn(viskores::cont::DeviceAdapterTagKokkos{}) &&
    buffer.IsAllocatedOnDevice(viskores::cont::DeviceAdapterTagKokkos{}))
  {
    // Kokkos is one Viskores device over several kinds of memory; which one
    // is a property of the build. A Kokkos backend with no device memory
    // (serial, OpenMP) falls through and is described as host memory.
    if (const char* kokkosSpace = vtkmDataArrayUtilities::GetDeviceMemorySpaceName())
    {
      space = kokkosSpace;
      return reinterpret_cast<vtkTypeUInt64>(
        array.GetWritePointer(viskores::cont::DeviceAdapterTagKokkos{}));
    }
  }
  space = "host";
  return reinterpret_cast<vtkTypeUInt64>(array.GetWritePointer());
}

//------------------------------------------------------------------------------
template <typename T>
vtkCollection* vtkmDataArray<T>::NewMemoryDescriptors()
{
  auto* collection = vtkCollection::New();
  if (this->GetNumberOfValues() == 0)
  {
    return collection;
  }

  // Ask the handle what it is, and describe only what it really holds.
  //
  // An implicit or computed handle -- uniform point coordinates, a constant,
  // a cast, a transform, all ordinary filter output -- has no buffer at all,
  // and a struct-of-arrays has one per component. Asked for a flat pointer,
  // Viskores materialises a copy and returns that; a descriptor over it looks
  // like a view of the array and is a snapshot of a temporary, so writes
  // through it go nowhere and writes to the array are never seen. Silent in
  // both directions.
  //
  // Describing nothing is the honest answer for a handle whose values only
  // exist once someone asks for them, and the caller can tell the difference.
  const auto unknown = this->GetVtkmUnknownArrayHandle();
  const int numComponents = this->GetNumberOfComponents();
  const vtkIdType numTuples = this->GetNumberOfTuples();
  const char* space = "host";

  auto describe = [&](vtkTypeUInt64 address, vtkTypeInt64 bytes, const char* role)
  {
    auto* descriptor = vtkMemoryDescriptor::New();
    descriptor->Set(address, bytes, space, role);
    // Keep this array alive for as long as the descriptor lives; without it
    // the consumer holds a pointer into memory Viskores is free to release.
    descriptor->SetOwner(this);
    collection->AddItem(descriptor);
    descriptor->Delete();
  };

  // One contiguous buffer, interleaved: what the factory builds for AoS, and
  // what a plain basic handle is.
  viskores::cont::ArrayHandleRuntimeVec<T> interleaved{ numComponents };
  if (unknown.template CanConvert<decltype(interleaved)>())
  {
    unknown.AsArrayHandle(interleaved);
    const vtkTypeUInt64 address =
      vtkmDescribeBufferAddress(interleaved.GetComponentsArray(), space);
    if (address)
    {
      describe(address,
        static_cast<vtkTypeInt64>(this->GetNumberOfValues()) * static_cast<vtkTypeInt64>(sizeof(T)),
        "data");
    }
    return collection;
  }

  // A buffer per component. Viskores fixes the component count in the type,
  // so each width has to be asked for by name.
  const vtkTypeInt64 componentBytes =
    static_cast<vtkTypeInt64>(numTuples) * static_cast<vtkTypeInt64>(sizeof(T));
  auto describeSOA = [&](auto soa) -> bool
  {
    if (!unknown.template CanConvert<decltype(soa)>())
    {
      return false;
    }
    unknown.AsArrayHandle(soa);
    for (viskores::IdComponent comp = 0; comp < numComponents; ++comp)
    {
      const vtkTypeUInt64 address = vtkmDescribeBufferAddress(soa.GetArray(comp), space);
      if (!address)
      {
        // A component with no buffer makes the set incomplete, and a partial
        // description is worse than none: a consumer would wire up the
        // components that answered and silently lose the rest.
        collection->RemoveAllItems();
        return true;
      }
      describe(address, componentBytes, ("component_" + vtk::to_string(comp)).c_str());
    }
    return true;
  };

  switch (numComponents)
  {
    case 2:
      if (describeSOA(viskores::cont::ArrayHandleSOA<viskores::Vec<T, 2>>{}))
      {
        return collection;
      }
      break;
    case 3:
      if (describeSOA(viskores::cont::ArrayHandleSOA<viskores::Vec<T, 3>>{}))
      {
        return collection;
      }
      break;
    case 4:
      if (describeSOA(viskores::cont::ArrayHandleSOA<viskores::Vec<T, 4>>{}))
      {
        return collection;
      }
      break;
    default:
      break;
  }

  // Reading a value swaps in a helper that holds the array as a recombined
  // vector of per-component strided views, and that is what the handle
  // reports from then on. So the same array describes itself differently
  // before and after anyone looks at it, unless this case is handled too.
  //
  // A strided component is only a plain buffer when it is not actually
  // strided. Anything else -- an interleaved view, a modulo or a divisor --
  // is a pattern over memory rather than a run of it, and DLPack has no way
  // to say so.
  viskores::cont::ArrayHandleRecombineVec<T> recombined;
  if (unknown.template CanConvert<decltype(recombined)>())
  {
    unknown.AsArrayHandle(recombined);
    for (viskores::IdComponent comp = 0; comp < numComponents; ++comp)
    {
      auto component = recombined.GetComponentArray(comp);
      if (component.GetStride() != 1 || component.GetOffset() != 0 || component.GetModulo() != 0 ||
        component.GetDivisor() != 1)
      {
        collection->RemoveAllItems();
        return collection;
      }
      const vtkTypeUInt64 address = vtkmDescribeBufferAddress(component.GetBasicArray(), space);
      if (!address)
      {
        collection->RemoveAllItems();
        return collection;
      }
      describe(address, componentBytes, ("component_" + vtk::to_string(comp)).c_str());
    }
    return collection;
  }

  // Anything left undescribed is implicit, computed, or a layout this does not
  // know. The empty collection says so.
  return collection;
}

//-----------------------------------------------------------------------------
/// Copy a basic handle's values to @a destination on the host.
///
/// Reading through the host read pointer brings the handle's own host copy up
/// to date, so the vtkmDataArray this came from can be read on the host later
/// without another transfer.
template <typename T>
inline void vtkmCopyToHost(const viskores::cont::ArrayHandleBasic<T>& source, T* destination)
{
  const T* values = source.GetReadPointer();
  std::copy(values, values + source.GetNumberOfValues(), destination);
}

//-----------------------------------------------------------------------------
template <typename T>
vtkDataArray* vtkmDataArray<T>::NewVTKArray()
{
  const viskores::cont::UnknownArrayHandle handle = this->GetVtkmUnknownArrayHandle();
  if (!handle.IsValid())
  {
    return nullptr;
  }
  const int numComponents = this->GetNumberOfComponents();
  const vtkIdType numTuples = this->GetNumberOfTuples();

  // Handles that compute their values become the VTK arrays that do the same.
  if (handle.template CanConvert<viskores::cont::ArrayHandleConstant<T>>())
  {
    auto* output = vtkConstantArray<T>::New();
    output->ConstructBackend(
      handle.template AsArrayHandle<viskores::cont::ArrayHandleConstant<T>>().GetValue());
    output->SetNumberOfTuples(numTuples);
    return output;
  }
  if (handle.template CanConvert<viskores::cont::ArrayHandleCounting<T>>())
  {
    auto counting = handle.template AsArrayHandle<viskores::cont::ArrayHandleCounting<T>>();
    auto* output = vtkAffineArray<T>::New();
    output->ConstructBackend(counting.GetStep(), counting.GetStart());
    output->SetNumberOfTuples(numTuples);
    return output;
  }
  if constexpr (std::is_same_v<T, viskores::Id>)
  {
    if (handle.template CanConvert<viskores::cont::ArrayHandleIndex>())
    {
      auto* output = vtkAffineArray<T>::New();
      output->ConstructBackend(1, 0);
      output->SetNumberOfTuples(numTuples);
      return output;
    }
  }

  // A buffer per component. Reading a vtkmDataArray through the vtkDataArray
  // API replaces an SoA handle with the recombined components it extracted,
  // so the layout can arrive under either storage.
  if (numComponents > 1 &&
    (handle.template IsStorageType<viskores::cont::StorageTagSOA>() ||
      handle.template IsStorageType<viskores::cont::internal::StorageTagRecombineVec>()))
  {
    auto* output = vtkSOADataArrayTemplate<T>::New();
    output->SetNumberOfComponents(numComponents);
    output->SetNumberOfTuples(numTuples);
    bool copied = true;
    for (int c = 0; copied && c < numComponents; ++c)
    {
      auto component = handle.template ExtractComponent<T>(c);
      copied = component.GetStride() == 1 && component.GetOffset() == 0 &&
        component.GetModulo() == 0 && component.GetDivisor() == 1 &&
        component.GetBasicArray().GetNumberOfValues() == numTuples;
      if (copied)
      {
        vtkmCopyToHost(component.GetBasicArray(), output->GetComponentArrayPointer(c));
      }
    }
    if (copied)
    {
      return output;
    }
    // An SoA of a nested Vec: only the outer Vec is split. Fall back to an
    // interleaved copy below.
    output->Delete();
  }

  viskores::cont::ArrayHandleRuntimeVec<T> interleaved{ numComponents };
  if (handle.template CanConvert<decltype(interleaved)>())
  {
    handle.AsArrayHandle(interleaved);
  }
  else
  {
    // A cast, a transform, a permutation...: evaluate it where the data are.
    viskores::cont::ArrayCopy(handle, interleaved);
  }
  auto* output = vtkAOSDataArrayTemplate<T>::New();
  output->SetNumberOfComponents(numComponents);
  output->SetNumberOfTuples(numTuples);
  vtkmCopyToHost(interleaved.GetComponentsArray(), output->GetPointer(0));
  return output;
}

VTK_ABI_NAMESPACE_END
#endif // vtkmDataArray_hxx
