// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#include "vtkInformationKeyText.h"

#include "vtkLogger.h"
#include "vtkStringFormatter.h" // For vtk::to_string
#include "vtkStringScanner.h"
#include "vtkType.h"

VTK_ABI_NAMESPACE_BEGIN
namespace vtkInformationKeyText
{
//------------------------------------------------------------------------------
std::string Encode(const std::string& text)
{
  static const char* hex = "0123456789ABCDEF";
  std::string encoded;
  for (const char c : text)
  {
    const auto byte = static_cast<unsigned char>(c);
    if (byte > ' ' && byte < 127 && byte != '%')
    {
      encoded += c;
    }
    else
    {
      encoded += '%';
      encoded += hex[byte >> 4];
      encoded += hex[byte & 15];
    }
  }
  return encoded;
}

//------------------------------------------------------------------------------
std::string Decode(const std::string& text)
{
  std::string decoded;
  for (size_t i = 0; i < text.size(); ++i)
  {
    if (text[i] == '%' && i + 2 < text.size())
    {
      unsigned int byte = 0;
      VTK_FROM_CHARS_WITH_PARAM_IF_ERROR_RETURN(
        std::string_view(text.data() + i + 1, 2), byte, 16, decoded);
      decoded += static_cast<char>(byte);
      i += 2;
    }
    else
    {
      decoded += text[i];
    }
  }
  return decoded;
}

//------------------------------------------------------------------------------
std::vector<std::string> Split(const std::string& text)
{
  std::vector<std::string> values;
  if (text.empty())
  {
    return values;
  }
  size_t first = 0;
  while (true)
  {
    const size_t end = text.find(' ', first);
    values.push_back(text.substr(first, end == std::string::npos ? end : end - first));
    if (end == std::string::npos)
    {
      return values;
    }
    first = end + 1;
  }
}

//------------------------------------------------------------------------------
template <typename T>
T ParseValue(const std::string& text)
{
  T value{};
  VTK_FROM_CHARS_IF_ERROR_RETURN(text, value, T{});
  return value;
}

template VTKCOMMONCORE_EXPORT char ParseValue<char>(const std::string&);
template VTKCOMMONCORE_EXPORT signed char ParseValue<signed char>(const std::string&);
template VTKCOMMONCORE_EXPORT unsigned char ParseValue<unsigned char>(const std::string&);
template VTKCOMMONCORE_EXPORT short ParseValue<short>(const std::string&);
template VTKCOMMONCORE_EXPORT unsigned short ParseValue<unsigned short>(const std::string&);
template VTKCOMMONCORE_EXPORT int ParseValue<int>(const std::string&);
template VTKCOMMONCORE_EXPORT unsigned int ParseValue<unsigned int>(const std::string&);
template VTKCOMMONCORE_EXPORT long ParseValue<long>(const std::string&);
template VTKCOMMONCORE_EXPORT unsigned long ParseValue<unsigned long>(const std::string&);
template VTKCOMMONCORE_EXPORT long long ParseValue<long long>(const std::string&);
template VTKCOMMONCORE_EXPORT unsigned long long ParseValue<unsigned long long>(const std::string&);
template VTKCOMMONCORE_EXPORT float ParseValue<float>(const std::string&);
template VTKCOMMONCORE_EXPORT double ParseValue<double>(const std::string&);

//------------------------------------------------------------------------------
namespace
{
bool IsLarge(int type)
{
  return type == VTK_UNSIGNED_LONG || type == VTK_UNSIGNED_LONG_LONG;
}
}

//------------------------------------------------------------------------------
bool GetVariantText(const vtkVariant& value, std::string& text)
{
  if (value.IsString())
  {
    text = vtkInformationKeyText::Encode(value.ToString());
  }
  else if (value.IsFloat() || value.IsDouble())
  {
    text = vtk::to_string(value.ToDouble());
  }
  else if (value.IsNumeric() && IsLarge(static_cast<int>(value.GetType())))
  {
    text = vtk::to_string(value.ToTypeUInt64());
  }
  else if (value.IsNumeric())
  {
    text = vtk::to_string(value.ToTypeInt64());
  }
  else
  {
    return false;
  }
  return true;
}

//------------------------------------------------------------------------------
vtkVariant ParseVariant(const std::string& text, int type)
{
  if (type == VTK_STRING)
  {
    return vtkVariant(vtkInformationKeyText::Decode(text));
  }
  if (type == VTK_FLOAT || type == VTK_DOUBLE)
  {
    return vtkVariant(vtkInformationKeyText::ParseValue<double>(text));
  }
  if (IsLarge(type))
  {
    return vtkVariant(vtkInformationKeyText::ParseValue<unsigned long long>(text));
  }
  return vtkVariant(vtkInformationKeyText::ParseValue<long long>(text));
}

//------------------------------------------------------------------------------
std::string GetTypedVariantText(const vtkVariant& value)
{
  std::string text;
  return vtkInformationKeyText::GetVariantText(value, text)
    ? vtk::to_string(value.GetType()) + ":" + text
    : "x";
}

//------------------------------------------------------------------------------
vtkVariant GetTypedVariant(const std::string& text)
{
  const size_t colon = text.find(':');
  if (colon == std::string::npos)
  {
    return vtkVariant();
  }
  const int type = vtkInformationKeyText::ParseValue<int>(text.substr(0, colon));
  const vtkVariant value = vtkInformationKeyText::ParseVariant(text.substr(colon + 1), type);
  return type == VTK_STRING ? value : vtkVariant(value, type);
}
}
VTK_ABI_NAMESPACE_END
