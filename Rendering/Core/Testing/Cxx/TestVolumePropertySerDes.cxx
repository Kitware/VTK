// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "vtkColorTransferFunction.h"
#include "vtkContourValues.h"
#include "vtkNew.h"
#include "vtkPiecewiseFunction.h"
#include "vtkSmartPointer.h"
#include "vtkTestErrorObserver.h"
#include "vtkTestSerDesSession.h"
#include "vtkVolumeProperty.h"

#include <cstdlib>
#include <iostream>

namespace
{
using json = nlohmann::json;

#define EXPECT(cond)                                                                               \
  do                                                                                               \
  {                                                                                                \
    if (!(cond))                                                                                   \
    {                                                                                              \
      std::cerr << "FAIL (" << __func__ << "): " #cond << std::endl;                               \
      return false;                                                                                \
    }                                                                                              \
  } while (false)

vtkSmartPointer<vtkPiecewiseFunction> MakeGray()
{
  auto function = vtkSmartPointer<vtkPiecewiseFunction>::New();
  function->AddPoint(0, 0.2);
  function->AddPoint(100, 0.8);
  return function;
}

vtkSmartPointer<vtkColorTransferFunction> MakeRGB()
{
  auto function = vtkSmartPointer<vtkColorTransferFunction>::New();
  function->AddRGBPoint(0, 1.0, 0.0, 0.0);
  function->AddRGBPoint(100, 0.0, 0.0, 1.0);
  return function;
}

bool HasGray(vtkVolumeProperty* property, int component = 0)
{
  auto* function = property->GetStoredGrayTransferFunction(component);
  return function && function->GetSize() == 2 && function->GetValue(100) == 0.8;
}

bool HasRGB(vtkVolumeProperty* property, int component = 0)
{
  auto* function = property->GetStoredRGBTransferFunction(component);
  return function && function->GetSize() == 2 && function->GetColor(100)[2] == 1.0;
}

bool TestColorSelection()
{
  vtkNew<vtkVolumeProperty> defaults;
  vtkNew<vtkVolumeProperty> rgbOnly;
  rgbOnly->SetColor(0, MakeRGB());
  vtkNew<vtkVolumeProperty> grayOnly;
  grayOnly->SetColor(0, MakeGray());
  vtkNew<vtkVolumeProperty> both;
  both->SetColor(0, MakeRGB());
  both->SetColor(0, MakeGray());
  vtkNew<vtkVolumeProperty> mixed;
  mixed->SetColor(0, MakeGray());
  mixed->SetColor(1, MakeRGB());

  vtkTestSerDesSession session;
  auto restored = session.Send(defaults.Get());
  EXPECT(restored);
  for (int c = 0; c < 4; ++c)
  {
    EXPECT(restored->GetColorChannels(c) == 1);
    EXPECT(!restored->GetStoredGrayTransferFunction(c));
    EXPECT(!restored->GetStoredRGBTransferFunction(c));
  }

  restored = session.Send(rgbOnly.Get());
  EXPECT(restored && HasRGB(restored) && restored->GetColorChannels(0) == 3);
  EXPECT(!restored->GetStoredGrayTransferFunction(0));

  restored = session.Send(grayOnly.Get());
  EXPECT(restored && HasGray(restored) && restored->GetColorChannels(0) == 1);
  EXPECT(!restored->GetStoredRGBTransferFunction(0));

  restored = session.Send(both.Get());
  EXPECT(restored && HasGray(restored) && HasRGB(restored) && restored->GetColorChannels(0) == 1);

  restored = session.Send(mixed.Get());
  EXPECT(restored && HasGray(restored, 0) && restored->GetColorChannels(0) == 1);
  EXPECT(HasRGB(restored, 1) && restored->GetColorChannels(1) == 3);

  // Saving the state must not create or change functions of the source.
  for (int c = 0; c < 4; ++c)
  {
    EXPECT(defaults->GetColorChannels(c) == 1);
    EXPECT(!defaults->GetStoredGrayTransferFunction(c));
    EXPECT(!defaults->GetStoredRGBTransferFunction(c));
  }
  EXPECT(rgbOnly->GetColorChannels(0) == 3 && !rgbOnly->GetStoredGrayTransferFunction(0));
  EXPECT(grayOnly->GetColorChannels(0) == 1 && !grayOnly->GetStoredRGBTransferFunction(0));
  return true;
}

// A function shared by components must reach all of them, even when one of them does not use it.
bool TestSharedFunction()
{
  auto rgb = MakeRGB();
  vtkNew<vtkVolumeProperty> property;
  property->SetColor(0, rgb);
  property->SetColor(1, rgb);
  property->SetColor(0, MakeGray());

  vtkTestSerDesSession session;
  // The same holds when the component is left alone because its gray function is missing.
  const auto unknownGray = [](json& state)
  { state["GrayTransferFunction"][0] = { { "Id", 0xFFFFFF }, { "Active", true } }; };
  auto restored = session.Send(property.Get(), unknownGray);
  EXPECT(restored && !HasGray(restored, 0) && HasRGB(restored, 1));

  restored = session.Send(property.Get());
  EXPECT(restored && HasGray(restored, 0) && HasRGB(restored, 1));
  EXPECT(restored->GetStoredRGBTransferFunction(0) == restored->GetStoredRGBTransferFunction(1));
  return true;
}

bool TestSelectedWithoutFunction()
{
  vtkNew<vtkVolumeProperty> property;
  property->SetColor(0, MakeGray());
  property->SetRGBTransferFunction(0, nullptr);

  vtkTestSerDesSession session;
  auto restored = session.Send(property.Get());
  EXPECT(restored && restored->GetColorChannels(0) == 3);
  EXPECT(!HasRGB(restored) && HasGray(restored));
  return true;
}

bool TestStateKeepsStoredFunctions()
{
  vtkNew<vtkVolumeProperty> property;
  property->SetColor(0, MakeGray());
  property->SetColor(0, MakeRGB());

  vtkTestSerDesSession session;
  auto restored = session.Send(property.Get());
  EXPECT(restored);

  // Applying an identical state leaves the property unmodified.
  const auto mtime = restored->GetMTime();
  EXPECT(session.Send(property.Get()) == restored);
  EXPECT(restored->GetMTime() == mtime);

  // A state does not delete a function: it may predate one created through a method call. A
  // component without functions saves no selection, so the color is left alone too.
  property->SetRGBTransferFunction(0, nullptr);
  property->SetGrayTransferFunction(0, nullptr);
  EXPECT(session.Send(property.Get()) == restored);
  EXPECT(HasGray(restored) && HasRGB(restored) && restored->GetColorChannels(0) == 3);
  return true;
}

// The RGB function wins when no entry is marked, as in states written before the selection was
// saved, and when both are, as when a partial state is merged into a saved one.
bool TestAmbiguousSelection()
{
  auto withoutSelection = [](json& state)
  {
    for (const char* key : { "GrayTransferFunction", "RGBTransferFunction" })
    {
      for (auto& item : state[key])
      {
        if (item.is_object())
        {
          item.erase("Active");
        }
      }
    }
  };
  vtkNew<vtkVolumeProperty> both;
  both->SetColor(0, MakeRGB());
  both->SetColor(0, MakeGray());
  vtkNew<vtkVolumeProperty> grayOnly;
  grayOnly->SetColor(0, MakeGray());

  auto bothSelected = [](json& state) { state["RGBTransferFunction"][0]["Active"] = true; };

  vtkTestSerDesSession session;
  auto restored = session.Send(both.Get(), withoutSelection);
  EXPECT(restored && HasGray(restored) && HasRGB(restored) && restored->GetColorChannels(0) == 3);
  restored = session.Send(grayOnly.Get(), withoutSelection);
  EXPECT(restored && HasGray(restored) && restored->GetColorChannels(0) == 1);

  // Applied to an object that colors with its gray function.
  vtkTestSerDesSession replay;
  restored = replay.Send(both.Get());
  EXPECT(restored && restored->GetColorChannels(0) == 1);
  EXPECT(replay.Send(both.Get(), withoutSelection) == restored);
  EXPECT(restored->GetColorChannels(0) == 3);
  EXPECT(replay.Send(both.Get()) == restored && restored->GetColorChannels(0) == 1);
  EXPECT(replay.Send(both.Get(), bothSelected) == restored);
  EXPECT(restored->GetColorChannels(0) == 3);
  return true;
}

// A component is left alone until the functions it refers to are available.
bool TestMissingFunction()
{
  vtkNew<vtkVolumeProperty> property;
  property->SetColor(0, MakeRGB());

  vtkTestSerDesSession session;
  auto restored = session.Send(property.Get());
  EXPECT(restored && HasRGB(restored));

  property->SetColor(0, MakeGray());
  const auto unknownGray = [](json& state)
  { state["GrayTransferFunction"][0] = { { "Id", 0xFFFFFF }, { "Active", true } }; };
  EXPECT(session.Send(property.Get(), unknownGray) == restored);
  EXPECT(HasRGB(restored) && restored->GetColorChannels(0) == 3);
  EXPECT(session.Send(property.Get()) == restored);
  EXPECT(HasGray(restored) && HasRGB(restored) && restored->GetColorChannels(0) == 1);
  return true;
}

bool TestWrongFunctionType()
{
  vtkNew<vtkVolumeProperty> property;
  property->SetColor(0, MakeRGB());
  property->SetColor(0, MakeGray());

  vtkTestSerDesSession session;
  auto restored = session.Send(property.Get());
  EXPECT(restored);

  vtkNew<vtkTest::ErrorObserver> observer;
  session.GetDeserializer()->AddObserver(vtkCommand::ErrorEvent, observer);
  const auto grayAsRGB = [](json& state)
  { state["RGBTransferFunction"][0] = { { "Id", state["GrayTransferFunction"][0]["Id"] } }; };
  EXPECT(session.Send(property.Get(), grayAsRGB) == nullptr);
  EXPECT(observer->GetNumberOfErrors() == 1);
  EXPECT(observer->GetErrorMessage().find("vtkPiecewiseFunction") != std::string::npos);
  EXPECT(HasGray(restored) && HasRGB(restored) && restored->GetColorChannels(0) == 1);
  return true;
}

// Identifiers may be stored as signed integers, as JSON parsers in other languages write them.
bool TestSignedIdentifiers()
{
  vtkNew<vtkVolumeProperty> property;
  property->SetColor(0, MakeRGB());
  property->SetScalarOpacity(0, MakeGray());
  property->GetIsoSurfaceValues()->SetValue(0, 42.0);

  vtkTestSerDesSession session;
  const auto signedIds = [](json& state)
  {
    for (const char* key : { "RGBTransferFunction", "ScalarOpacityFunction" })
    {
      auto& id = state[key][0]["Id"];
      id = id.get<int>();
    }
    auto& isoId = state["IsoSurfaceValues"]["Id"];
    isoId = isoId.get<int>();
  };
  auto restored = session.Send(property.Get(), signedIds);
  EXPECT(restored && HasRGB(restored) && restored->GetColorChannels(0) == 3);
  EXPECT(restored->GetScalarOpacity(0)->GetSize() == 2);
  EXPECT(restored->GetIsoSurfaceValues()->GetValue(0) == 42.0);
  return true;
}
}

int TestVolumePropertySerDes(int, char*[])
{
  bool success = true;
  success &= TestColorSelection();
  success &= TestSharedFunction();
  success &= TestSelectedWithoutFunction();
  success &= TestStateKeepsStoredFunctions();
  success &= TestAmbiguousSelection();
  success &= TestMissingFunction();
  success &= TestWrongFunctionType();
  success &= TestSignedIdentifiers();
  return success ? EXIT_SUCCESS : EXIT_FAILURE;
}
