// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * @file   vtkInformationKeyText.h
 * @brief  Text helpers for vtkInformationKey::GetValueAsString and
 * vtkInformationKey::SetValueFromString.
 *
 * Several values of a key are written on one line, separated by spaces.
 * Strings may hold any byte, so Encode() turns every byte that is not printable
 * ASCII, and '%' and ' ', into "%XX". A vtkVariant whose type is not known
 * from its owner is written as "type:value", where type is the VTK type id.
 */

#ifndef vtkInformationKeyText_h
#define vtkInformationKeyText_h

#include "vtkCommonCoreModule.h" // For export macro
#include "vtkVariant.h"

#include <string>
#include <vector>

VTK_ABI_NAMESPACE_BEGIN
namespace vtkInformationKeyText
{
/**
 * Encode text that may hold any byte so that it has no space.
 */
VTKCOMMONCORE_EXPORT std::string Encode(const std::string& text);

/**
 * Undo Encode().
 */
VTKCOMMONCORE_EXPORT std::string Decode(const std::string& text);

/**
 * Split at every space, keeping empty values. An empty text gives no value.
 */
VTKCOMMONCORE_EXPORT std::vector<std::string> Split(const std::string& text);

/**
 * Write a string or a number: a string encoded, a number as decimal text.
 * Returns false for a variant that is invalid or holds an object.
 */
VTKCOMMONCORE_EXPORT bool GetVariantText(const vtkVariant& value, std::string& text);

/**
 * Read what GetVariantText wrote, for a value of the given VTK type id. The
 * number is read in the widest type of its kind; the owner converts it.
 */
VTKCOMMONCORE_EXPORT vtkVariant ParseVariant(const std::string& text, int type);

/**
 * Write a variant as "type:value", or "x" if GetVariantText fails.
 */
VTKCOMMONCORE_EXPORT std::string GetTypedVariantText(const vtkVariant& value);

/**
 * Read what GetTypedVariantText wrote; an invalid variant for "x".
 */
VTKCOMMONCORE_EXPORT vtkVariant GetTypedVariant(const std::string& text);

/**
 * Read a number. An error is logged, and a zero returned, for a text that is
 * not a number of type T or is out of its range. Defined for char, signed
 * and unsigned integer types up to long long, float and double.
 */
template <typename T>
VTKCOMMONCORE_EXPORT T ParseValue(const std::string& text);

template <typename T>
std::vector<T> ParseValues(const std::string& text)
{
  std::vector<T> values;
  for (const std::string& value : vtkInformationKeyText::Split(text))
  {
    values.push_back(vtkInformationKeyText::ParseValue<T>(value));
  }
  return values;
}
}
VTK_ABI_NAMESPACE_END
#endif
