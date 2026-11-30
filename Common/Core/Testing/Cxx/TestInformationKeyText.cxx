// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "vtkAbstractArray.h"
#include "vtkDataArray.h"
#include "vtkInformation.h"
#include "vtkInformationDoubleKey.h"
#include "vtkInformationDoubleVectorKey.h"
#include "vtkInformationIdTypeKey.h"
#include "vtkInformationInformationKey.h"
#include "vtkInformationIntegerKey.h"
#include "vtkInformationIntegerVectorKey.h"
#include "vtkInformationKeyVectorKey.h"
#include "vtkInformationObjectBaseKey.h"
#include "vtkInformationStringKey.h"
#include "vtkInformationStringVectorKey.h"
#include "vtkInformationUnsignedLongKey.h"
#include "vtkInformationVariantKey.h"
#include "vtkInformationVariantVectorKey.h"
#include "vtkNew.h"
#include "vtkVariant.h"

#include <iostream>
#include <limits>
#include <string>

namespace
{
vtkInformationStringKey* StringKey = vtkInformationStringKey::MakeKey("String", "TestText");
vtkInformationIntegerKey* IntegerKey = vtkInformationIntegerKey::MakeKey("Integer", "TestText");
vtkInformationIdTypeKey* IdTypeKey = vtkInformationIdTypeKey::MakeKey("IdType", "TestText");
vtkInformationUnsignedLongKey* UnsignedLongKey =
  vtkInformationUnsignedLongKey::MakeKey("UnsignedLong", "TestText");
vtkInformationDoubleKey* DoubleKey = vtkInformationDoubleKey::MakeKey("Double", "TestText");
vtkInformationVariantKey* VariantKey = vtkInformationVariantKey::MakeKey("Variant", "TestText");
vtkInformationIntegerVectorKey* IntegerVectorKey =
  vtkInformationIntegerVectorKey::MakeKey("IntegerVector", "TestText");
vtkInformationDoubleVectorKey* DoubleVectorKey =
  vtkInformationDoubleVectorKey::MakeKey("DoubleVector", "TestText");
vtkInformationVariantVectorKey* VariantVectorKey =
  vtkInformationVariantVectorKey::MakeKey("VariantVector", "TestText");
vtkInformationStringVectorKey* StringVectorKey =
  vtkInformationStringVectorKey::MakeKey("StringVector", "TestText");
vtkInformationKeyVectorKey* KeyVectorKey =
  vtkInformationKeyVectorKey::MakeKey("KeyVector", "TestText");
vtkInformationInformationKey* InformationKey =
  vtkInformationInformationKey::MakeKey("Information", "TestText");
vtkInformationObjectBaseKey* ObjectBaseKey =
  vtkInformationObjectBaseKey::MakeKey("ObjectBase", "TestText");

// Writes the value of a key, reads it into another information, writes it
// again and expects the same text.
bool RoundTrip(vtkInformationKey* key, vtkInformation* source, std::string& text)
{
  vtkNew<vtkInformation> copy;
  std::string again;
  if (!key->GetValueAsString(source, text) || !key->SetValueFromString(copy, text) ||
    !key->Has(copy) || !key->GetValueAsString(copy, again) || again != text)
  {
    std::cerr << "Round trip failed for " << key->GetName() << ": '" << text << "' then '" << again
              << "'\n";
    return false;
  }
  return true;
}
}

int TestInformationKeyText(int, char*[])
{
  vtkNew<vtkInformation> info;
  // Bytes a plain text cannot hold: a space, '%', a newline, a quote, a high byte.
  const std::string odd = std::string("a b%c\n\"d") + static_cast<char>(0xE9) + "% 41";
  StringKey->Set(info, odd);
  IntegerKey->Set(info, -7);
  IdTypeKey->Set(info, 1234567890123LL);
  UnsignedLongKey->Set(info, std::numeric_limits<unsigned long>::max());
  DoubleKey->Set(info, 0.1 + 0.2);
  VariantKey->Set(info, vtkVariant(odd));
  const int integers[] = { 3, -1, 0 };
  IntegerVectorKey->Set(info, integers, 3);
  const double doubles[] = { 1.5, -2.25e-10, 1e300 };
  DoubleVectorKey->Set(info, doubles, 3);
  const vtkVariant variants[] = { vtkVariant(3), vtkVariant(odd), vtkVariant(2.5),
    vtkVariant(std::numeric_limits<unsigned long long>::max()), vtkVariant(),
    vtkVariant(std::string()), vtkVariant(static_cast<short>(-4)) };
  VariantVectorKey->Set(info, variants, 7);
  StringVectorKey->Append(info, odd);
  StringVectorKey->Append(info, std::string());
  StringVectorKey->Append(info, "plain");
  KeyVectorKey->Append(info, vtkAbstractArray::GUI_HIDE());
  KeyVectorKey->Append(info, vtkDataArray::L2_NORM_RANGE());

  int status = EXIT_SUCCESS;
  std::string text;
  vtkInformationKey* const keys[] = { StringKey, IntegerKey, IdTypeKey, UnsignedLongKey, DoubleKey,
    VariantKey, IntegerVectorKey, DoubleVectorKey, VariantVectorKey, StringVectorKey,
    KeyVectorKey };
  for (vtkInformationKey* key : keys)
  {
    if (!::RoundTrip(key, info, text))
    {
      status = EXIT_FAILURE;
    }
  }

  // The values themselves.
  vtkNew<vtkInformation> copy;
  StringKey->SetValueFromString(copy, StringKey->Get(info));
  if (odd != StringKey->Get(copy))
  {
    std::cerr << "String changed\n";
    status = EXIT_FAILURE;
  }
  copy->Remove(StringKey);
  DoubleKey->GetValueAsString(info, text);
  DoubleKey->SetValueFromString(copy, text);
  if (DoubleKey->Get(copy) != 0.1 + 0.2)
  {
    std::cerr << "Double changed\n";
    status = EXIT_FAILURE;
  }
  UnsignedLongKey->GetValueAsString(info, text);
  UnsignedLongKey->SetValueFromString(copy, text);
  if (UnsignedLongKey->Get(copy) != std::numeric_limits<unsigned long>::max())
  {
    std::cerr << "UnsignedLong changed\n";
    status = EXIT_FAILURE;
  }
  VariantVectorKey->GetValueAsString(info, text);
  VariantVectorKey->SetValueFromString(copy, text);
  bool same = VariantVectorKey->Length(copy) == 7;
  for (int i = 0; same && i < 7; ++i)
  {
    const vtkVariant& a = variants[i];
    const vtkVariant& b = VariantVectorKey->Get(copy, i);
    same = a.IsValid() == b.IsValid() && (!a.IsValid() || (a.GetType() == b.GetType() && a == b));
  }
  if (!same)
  {
    std::cerr << "VariantVector changed\n";
    status = EXIT_FAILURE;
  }
  StringVectorKey->GetValueAsString(info, text);
  StringVectorKey->SetValueFromString(copy, text);
  if (StringVectorKey->Length(copy) != 3 || odd != StringVectorKey->Get(copy, 0) ||
    !std::string(StringVectorKey->Get(copy, 1)).empty() ||
    std::string(StringVectorKey->Get(copy, 2)) != "plain")
  {
    std::cerr << "StringVector changed\n";
    status = EXIT_FAILURE;
  }
  KeyVectorKey->GetValueAsString(info, text);
  KeyVectorKey->SetValueFromString(copy, text);
  if (KeyVectorKey->Length(copy) != 2 ||
    KeyVectorKey->Get(copy, 0) != vtkAbstractArray::GUI_HIDE() ||
    KeyVectorKey->Get(copy, 1) != vtkDataArray::L2_NORM_RANGE())
  {
    std::cerr << "KeyVector changed\n";
    status = EXIT_FAILURE;
  }

  // Empty vectors differ from a missing key and from one empty string.
  vtkNew<vtkInformation> empty;
  IntegerVectorKey->Set(empty, integers, 0);
  if (!::RoundTrip(IntegerVectorKey, empty, text))
  {
    status = EXIT_FAILURE;
  }
  StringVectorKey->Append(empty, std::string());
  if (!::RoundTrip(StringVectorKey, empty, text) || text != "1 ")
  {
    std::cerr << "One empty string: '" << text << "'\n";
    status = EXIT_FAILURE;
  }

  // A key that is not there, and keys that cannot be written as text.
  vtkNew<vtkInformation> nothing;
  vtkNew<vtkInformation> nested;
  InformationKey->Set(info, nested);
  ObjectBaseKey->Set(info, nested);
  if (IntegerKey->GetValueAsString(nothing, text) || InformationKey->GetValueAsString(info, text) ||
    ObjectBaseKey->GetValueAsString(info, text) || InformationKey->SetValueFromString(copy, "x") ||
    ObjectBaseKey->SetValueFromString(copy, "x"))
  {
    std::cerr << "A key without a text form gave a text\n";
    status = EXIT_FAILURE;
  }
  return status;
}
