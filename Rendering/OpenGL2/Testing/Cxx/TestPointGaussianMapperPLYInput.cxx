// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "vtkCommand.h"
#include "vtkFloatArray.h"
#include "vtkNew.h"
#include "vtkObjectFactory.h"
#include "vtkOpenGLPointGaussianMapper.h"
#include "vtkOpenGLPointGaussianMapperHelper.h"
#include "vtkPointData.h"
#include "vtkPoints.h"
#include "vtkPolyData.h"
#include "vtkTestErrorObserver.h"
#include "vtkUnsignedCharArray.h"

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iostream>

namespace
{
#define CHECK(condition)                                                                           \
  do                                                                                               \
  {                                                                                                \
    if (!(condition))                                                                              \
    {                                                                                              \
      std::cerr << "Line " << __LINE__ << ": check failed: " #condition << std::endl;              \
      return EXIT_FAILURE;                                                                         \
    }                                                                                              \
  } while (false)

class InputMapper : public vtkOpenGLPointGaussianMapper
{
public:
  static InputMapper* New();
  vtkTypeMacro(InputMapper, vtkOpenGLPointGaussianMapper);
  using vtkOpenGLPointGaussianMapper::CopyMapperValuesToHelper;
  using vtkOpenGLPointGaussianMapper::PrepareInput;
};
vtkStandardNewMacro(InputMapper);

vtkSmartPointer<vtkFloatArray> MakeArray(const char* name, int components)
{
  auto array = vtkSmartPointer<vtkFloatArray>::New();
  array->SetName(name);
  array->SetNumberOfComponents(components);
  array->SetNumberOfTuples(2);
  array->FillValue(0);
  return array;
}

/**
 * Check raw PLY decoding, SH coefficient ordering, input immutability, schema
 * errors, and copying automatic/manual array selections without a graphics context.
 */
int TestRawInput()
{
  vtkNew<vtkPoints> points;
  points->InsertNextPoint(0, 0, 0);
  points->InsertNextPoint(0, 0, 1);
  vtkNew<vtkPolyData> input;
  input->SetPoints(points);
  auto scales = MakeArray("scale", 3);
  scales->SetTuple3(1, std::log(2.0), std::log(3.0), std::log(4.0));
  auto rotations = MakeArray("rot", 4);
  rotations->SetComponent(0, 0, 1);
  rotations->SetComponent(1, 0, 1);
  auto opacities = MakeArray("opacity", 1);
  opacities->SetValue(1, std::log(3.0));
  auto dc = MakeArray("f_dc", 3);
  dc->SetTuple3(1, -2, 1, 2);
  input->GetPointData()->AddArray(scales);
  input->GetPointData()->AddArray(rotations);
  input->GetPointData()->AddArray(opacities);
  input->GetPointData()->AddArray(dc);

  vtkNew<InputMapper> mapper;
  CHECK(!mapper->GetUseKnownArrays());
  CHECK(mapper->PrepareInput(input) == input.GetPointer());
  mapper->SetSHDegree1Array("customSH1");
  mapper->SetSHDegree2Array("customSH2");
  mapper->SetSHDegree3Array("customSH3");
  mapper->UseKnownArraysOn();
  vtkNew<vtkOpenGLPointGaussianMapper> copy;
  copy->ShallowCopy(mapper);
  CHECK(copy->GetUseKnownArrays());
  CHECK(copy->GetSHDegree1Array());
  CHECK(std::strcmp(copy->GetSHDegree1Array(), "customSH1") == 0);
  CHECK(copy->GetSHDegree2Array());
  CHECK(std::strcmp(copy->GetSHDegree2Array(), "customSH2") == 0);
  CHECK(copy->GetSHDegree3Array());
  CHECK(std::strcmp(copy->GetSHDegree3Array(), "customSH3") == 0);
  const char* names[] = { "sh_degree_1", "sh_degree_2", "sh_degree_3" };
  constexpr double values[] = { -1, -0.5, 0, 0.5, 1 };
  constexpr int encoded[] = { 0, 63, 127, 191, 255 };
  for (const int count : { 0, 3, 8, 15 })
  {
    if (count)
    {
      auto rest = MakeArray("f_rest", count * 3);
      for (int i = 0; i < 2; ++i)
      {
        for (int c = 0; c < 3; ++c)
        {
          for (int coefficient = 0; coefficient < count; ++coefficient)
          {
            rest->SetComponent(i, coefficient + count * c, values[(coefficient + c + i) % 5]);
          }
        }
      }
      input->GetPointData()->AddArray(rest);
    }
    const vtkMTimeType inputTime = input->GetMTime();
    // Converting twice must not exponentiate or sigmoid the source arrays twice.
    for (int repeat = 0; repeat < 2; ++repeat)
    {
      auto output = mapper->PrepareInput(input);
      CHECK(output);
      CHECK(output != input.GetPointer());
      CHECK(output->GetPoints() == input->GetPoints());
      CHECK(input->GetMTime() == inputTime);
      CHECK(input->GetPointData()->HasArray("color") == 0);
      CHECK(input->GetPointData()->HasArray("sh_degree_1") == 0);
      CHECK(input->GetPointData()->HasArray("rotation") == 0);
      CHECK(std::strcmp(rotations->GetName(), "rot") == 0);
      CHECK(scales->GetComponent(0, 0) == 0);
      CHECK(opacities->GetValue(0) == 0);
      auto* attributes = output->GetPointData();
      auto* color = vtkUnsignedCharArray::SafeDownCast(attributes->GetScalars());
      constexpr int secondColor[] = { 0, 199, 255 };
      for (int c = 0; c < 3; ++c)
      {
        CHECK(color);
        CHECK(color->GetComponent(0, c) == 127);
        CHECK(color->GetComponent(1, c) == secondColor[c]);
        CHECK(attributes->GetArray("scale")->GetComponent(0, c) == 1);
        CHECK(std::abs(attributes->GetArray("scale")->GetComponent(1, c) - (c + 2)) <= 1.e-6);
        CHECK(attributes->GetArray("opacity")->GetComponent(0, 0) == 0.5);
        CHECK(std::abs(attributes->GetArray("opacity")->GetComponent(1, 0) - 0.75) <= 1.e-6);
        CHECK(attributes->GetArray("rot") == rotations.GetPointer());
        CHECK(attributes->GetArray("rotation"));
        CHECK(
          attributes->GetArray("rotation")->GetComponent(1, c) == rotations->GetComponent(1, c));
      }
      for (int degree = 1; degree <= 3; ++degree)
      {
        auto* array = attributes->GetArray(names[degree - 1]);
        if (count < degree * (degree + 2))
        {
          CHECK(array == nullptr);
          continue;
        }
        const int coefficients = 2 * degree + 1;
        CHECK(array);
        CHECK(array->GetDataType() == VTK_UNSIGNED_CHAR);
        CHECK(array->GetNumberOfComponents() == 3 * coefficients);
        CHECK(array->GetNumberOfTuples() == 2);
        for (int i = 0; i < 2; ++i)
        {
          for (int coefficient = 0; coefficient < coefficients; ++coefficient)
          {
            for (int c = 0; c < 3; ++c)
            {
              const int index = degree * degree - 1 + coefficient;
              CHECK(array->GetComponent(i, 3 * coefficient + c) == encoded[(index + c + i) % 5]);
            }
          }
        }
      }
      mapper->UseKnownArraysOff();
      CHECK(mapper->PrepareInput(output) == output);
      mapper->UseKnownArraysOn();
    }
  }

  vtkNew<vtkTest::ErrorObserver> errors;
  mapper->AddObserver(vtkCommand::ErrorEvent, errors);
  auto badRest = MakeArray("f_rest", 12);
  input->GetPointData()->AddArray(badRest);
  CHECK(mapper->PrepareInput(input) == nullptr);
  CHECK(errors->CheckErrorMessage("f_rest") == 0);
  input->GetPointData()->RemoveArray("f_rest");
  scales->SetNumberOfTuples(1);
  CHECK(mapper->PrepareInput(input) == nullptr);
  CHECK(errors->CheckErrorMessage("scale") == 0);
  input->GetPointData()->RemoveArray("f_dc");
  CHECK(mapper->PrepareInput(input) == nullptr);
  CHECK(errors->CheckErrorMessage("f_dc") == 0);
  return EXIT_SUCCESS;
}

/**
 * Check decoded SPZ/SPLAT input, automatic color selection, schema validation,
 * and preservation of manual settings when automatic selection is toggled.
 */
int TestDecodedInput()
{
  vtkNew<vtkPoints> points;
  points->InsertNextPoint(0, 0, 0);
  points->InsertNextPoint(0, 0, 1);
  vtkNew<InputMapper> mapper;
  mapper->UseKnownArraysOn();
  vtkNew<vtkOpenGLPointGaussianMapper> copy;
  vtkNew<vtkTest::ErrorObserver> errors;
  mapper->AddObserver(vtkCommand::ErrorEvent, errors);
  // Decoded SPZ/SPLAT values must pass through without exponentiation, sigmoid,
  // or changing active scalars. Auto selection uses the named RGBA array even
  // when another array is active and manual mapper settings select other names.
  vtkNew<vtkPolyData> decoded;
  decoded->SetPoints(points);
  auto linearScales = MakeArray("scale", 3);
  linearScales->FillValue(0.25);
  auto decodedRotations = MakeArray("rotation", 4);
  decodedRotations->SetComponent(0, 0, 1);
  decodedRotations->SetComponent(1, 0, 1);
  vtkNew<vtkUnsignedCharArray> rgba;
  rgba->SetName("color");
  rgba->SetNumberOfComponents(4);
  rgba->InsertNextTuple4(80, 120, 160, 64);
  rgba->InsertNextTuple4(160, 120, 80, 192);
  auto otherColor = MakeArray("customColor", 1);
  decoded->GetPointData()->AddArray(linearScales);
  decoded->GetPointData()->AddArray(decodedRotations);
  decoded->GetPointData()->AddArray(rgba);
  decoded->GetPointData()->SetScalars(otherColor);
  mapper->SetScaleArray("customScale");
  mapper->SetRotationArray("customRotation");
  mapper->SetOpacityArray("customOpacity");
  mapper->SetScalarModeToUsePointFieldData();
  mapper->SelectColorArray("customColor");
  mapper->SetColorModeToMapScalars();
  mapper->ScalarVisibilityOff();
  mapper->AnisotropicOff();
  const vtkMTimeType decodedTime = decoded->GetMTime();
  vtkNew<vtkOpenGLPointGaussianMapperHelper> helper;
  helper->Owner = mapper;
  for (int repeat = 0; repeat < 2; ++repeat)
  {
    CHECK(mapper->PrepareInput(decoded) == decoded.GetPointer());
    CHECK(decoded->GetMTime() == decodedTime);
    CHECK(decoded->GetPointData()->GetScalars() == otherColor);
    CHECK(linearScales->GetComponent(0, 0) == 0.25);
    CHECK(rgba->GetComponent(0, 3) == 64);
    mapper->CopyMapperValuesToHelper(helper);
    CHECK(helper->GetScalarMode() == VTK_SCALAR_MODE_USE_POINT_FIELD_DATA);
    CHECK(helper->GetColorMode() == VTK_COLOR_MODE_DIRECT_SCALARS);
    CHECK(helper->GetScalarVisibility());
    CHECK(helper->GetArrayName());
    CHECK(std::strcmp(helper->GetArrayName(), "color") == 0);
    CHECK(std::strcmp(mapper->GetScaleArray(), "customScale") == 0);
    CHECK(std::strcmp(mapper->GetRotationArray(), "customRotation") == 0);
    CHECK(std::strcmp(mapper->GetOpacityArray(), "customOpacity") == 0);
    CHECK(std::strcmp(mapper->GetArrayName(), "customColor") == 0);
    CHECK(!mapper->GetAnisotropic());
    CHECK(mapper->GetColorMode() == VTK_COLOR_MODE_MAP_SCALARS);
    CHECK(!mapper->GetScalarVisibility());
    mapper->UseKnownArraysOff();
    mapper->CopyMapperValuesToHelper(helper);
    copy->ShallowCopy(mapper);
    CHECK(!copy->GetUseKnownArrays());
    CHECK(mapper->PrepareInput(decoded) == decoded.GetPointer());
    CHECK(helper->GetArrayName());
    CHECK(std::strcmp(helper->GetArrayName(), "customColor") == 0);
    CHECK(helper->GetColorMode() == VTK_COLOR_MODE_MAP_SCALARS);
    CHECK(!helper->GetScalarVisibility());
    mapper->UseKnownArraysOn();
  }

  // Validate decoded array shapes and types only in automatic mode. Manual
  // mode may use arbitrary names and must not reject a missing known array.
  for (const char* name : { "scale", "rotation", "color" })
  {
    vtkNew<vtkPolyData> bad;
    bad->ShallowCopy(decoded);
    bad->GetPointData()->RemoveArray(name);
    CHECK(mapper->PrepareInput(bad) == nullptr);
    CHECK(errors->CheckErrorMessage(name) == 0);
    mapper->UseKnownArraysOff();
    CHECK(mapper->PrepareInput(bad) == bad.GetPointer());
    mapper->UseKnownArraysOn();
  }
  auto floatColor = MakeArray("color", 4);
  decoded->GetPointData()->AddArray(floatColor);
  CHECK(mapper->PrepareInput(decoded) == nullptr);
  CHECK(errors->CheckErrorMessage("unsigned-char RGBA") == 0);
  return EXIT_SUCCESS;
}
}

int TestPointGaussianMapperPLYInput(int, char*[])
{
  CHECK(TestRawInput() == EXIT_SUCCESS);
  CHECK(TestDecodedInput() == EXIT_SUCCESS);
  return EXIT_SUCCESS;
}
