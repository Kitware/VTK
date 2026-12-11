// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "vtkActor.h"
#include "vtkCellArray.h"
#include "vtkCommand.h"
#include "vtkFloatArray.h"
#include "vtkMultiBlockDataSet.h"
#include "vtkNew.h"
#include "vtkObjectFactory.h"
#include "vtkOpenGLBufferObject.h"
#include "vtkOpenGLIndexBufferObject.h"
#include "vtkOpenGLPointGaussianMapper.h"
#include "vtkOpenGLPointGaussianMapperHelper.h"
#include "vtkOpenGLVertexBufferObject.h"
#include "vtkOpenGLVertexBufferObjectGroup.h"
#include "vtkPiecewiseFunction.h"
#include "vtkPointData.h"
#include "vtkPoints.h"
#include "vtkPolyData.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkTestErrorObserver.h"
#include "vtkUnsignedCharArray.h"
#include "vtk_glad.h" // for GLES3 detection support

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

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

class ColorHelper : public vtkOpenGLPointGaussianMapperHelper
{
public:
  static ColorHelper* New();
  vtkTypeMacro(ColorHelper, vtkOpenGLPointGaussianMapperHelper);
  // The RGBA colors uploaded for drawing, with opacity in alpha.
  std::vector<unsigned char> GetColors(vtkIdType count)
  {
    std::vector<unsigned char> colors(4 * count);
    auto* vbo = this->VBOs->GetVBO("scalarColor");
    if (!vbo || !vbo->Download(colors.data(), colors.size()))
    {
      colors.clear();
    }
    return colors;
  }
  bool HasVBO(const char* name) { return this->VBOs->GetVBO(name) != nullptr; }
  vtkIdType GetIndexCount() { return this->Primitives[PrimitivePoints].IBO->IndexCount; }
};
vtkStandardNewMacro(ColorHelper);

class ColorMapper : public vtkOpenGLPointGaussianMapper
{
public:
  static ColorMapper* New();
  vtkTypeMacro(ColorMapper, vtkOpenGLPointGaussianMapper);
  std::vector<unsigned char> GetColors(vtkIdType count)
  {
    return this->Helpers.empty() ? std::vector<unsigned char>{}
                                 : static_cast<ColorHelper*>(this->Helpers[0])->GetColors(count);
  }
  size_t GetNumberOfHelpers() const { return this->Helpers.size(); }
  ColorHelper* GetHelper()
  {
    return this->Helpers.empty() ? nullptr : static_cast<ColorHelper*>(this->Helpers[0]);
  }
  // Warnings reported by the rendering helpers.
  vtkNew<vtkTest::ErrorObserver> HelperWarnings;

protected:
  vtkOpenGLPointGaussianMapperHelper* CreateHelper() override
  {
    auto* helper = ColorHelper::New();
    helper->Owner = this;
    helper->AddObserver(vtkCommand::WarningEvent, this->HelperWarnings);
    return helper;
  }
};
vtkStandardNewMacro(ColorMapper);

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
    auto cachedOutput = mapper->PrepareInput(input);
    // Converting twice must not exponentiate or sigmoid the source arrays twice.
    for (int repeat = 0; repeat < 2; ++repeat)
    {
      auto output = mapper->PrepareInput(input);
      CHECK(output);
      CHECK(output == cachedOutput);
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
      // Opacity logits 0 and log(3) decode to 0.5 and 0.75 in the color alpha,
      // truncated to 127 and 191. The raw logits are not replaced.
      CHECK(color && color->GetNumberOfComponents() == 4);
      CHECK(color->GetComponent(0, 3) == 127);
      CHECK(color->GetComponent(1, 3) == 191);
      CHECK(attributes->GetArray("opacity") == opacities.GetPointer());
      for (int c = 0; c < 3; ++c)
      {
        CHECK(color);
        CHECK(color->GetComponent(0, c) == 127);
        CHECK(color->GetComponent(1, c) == secondColor[c]);
        CHECK(attributes->GetArray("scale")->GetComponent(0, c) == 1);
        CHECK(std::abs(attributes->GetArray("scale")->GetComponent(1, c) - (c + 2)) <= 1.e-6);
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

  // Mapper changes rebuild rendering helpers but must not decode unchanged PLY
  // arrays again. Distinct leaves retain independent cached copies.
  auto cachedOutput = mapper->PrepareInput(input);
  mapper->UseInstancingOn();
  mapper->UseDepthSortingOn();
  mapper->SetScaleFactor(0.25);
  CHECK(mapper->PrepareInput(input) == cachedOutput);
  vtkNew<vtkPolyData> otherLeaf;
  otherLeaf->ShallowCopy(input);
  auto otherOutput = mapper->PrepareInput(otherLeaf);
  CHECK(otherOutput);
  CHECK(otherOutput != cachedOutput);
  CHECK(mapper->PrepareInput(input) == cachedOutput);
  CHECK(mapper->PrepareInput(otherLeaf) == otherOutput);

  // Array modifications contribute to the input MTime even when the dataset
  // itself is not explicitly modified. Shared arrays invalidate both leaves.
  scales->SetComponent(0, 0, std::log(5.0));
  scales->Modified();
  auto updatedOutput = mapper->PrepareInput(input);
  CHECK(updatedOutput != cachedOutput);
  CHECK(std::abs(updatedOutput->GetPointData()->GetArray("scale")->GetComponent(0, 0) - 5) < 1.e-6);
  CHECK(cachedOutput->GetPointData()->GetArray("scale")->GetComponent(0, 0) == 1);
  auto updatedOther = mapper->PrepareInput(otherLeaf);
  CHECK(updatedOther != otherOutput);
  CHECK(std::abs(updatedOther->GetPointData()->GetArray("scale")->GetComponent(0, 0) - 5) < 1.e-6);

  cachedOutput = updatedOutput;
  opacities->SetValue(0, std::log(3.0));
  opacities->Modified();
  updatedOutput = mapper->PrepareInput(input);
  CHECK(updatedOutput != cachedOutput);
  CHECK(updatedOutput->GetPointData()->GetScalars()->GetComponent(0, 3) == 191);

  cachedOutput = updatedOutput;
  dc->SetComponent(0, 0, 2);
  dc->Modified();
  updatedOutput = mapper->PrepareInput(input);
  CHECK(updatedOutput != cachedOutput);
  CHECK(updatedOutput->GetPointData()->GetScalars()->GetComponent(0, 0) == 255);

  cachedOutput = updatedOutput;
  auto* rest = input->GetPointData()->GetArray("f_rest");
  rest->SetComponent(0, 0, 1);
  rest->Modified();
  updatedOutput = mapper->PrepareInput(input);
  CHECK(updatedOutput != cachedOutput);
  CHECK(updatedOutput->GetPointData()->GetArray("sh_degree_1")->GetComponent(0, 0) == 255);

  // Replacing an array or changing connectivity refreshes the shallow copy too.
  cachedOutput = updatedOutput;
  auto newRotations = MakeArray("rot", 4);
  newRotations->SetComponent(0, 1, 1);
  input->GetPointData()->AddArray(newRotations);
  updatedOutput = mapper->PrepareInput(input);
  CHECK(updatedOutput != cachedOutput);
  CHECK(updatedOutput->GetPointData()->GetArray("rotation")->GetComponent(0, 1) == 1);
  cachedOutput = updatedOutput;
  vtkNew<vtkCellArray> vertices;
  vtkIdType id = 1;
  vertices->InsertNextCell(1, &id);
  input->SetVerts(vertices);
  updatedOutput = mapper->PrepareInput(input);
  CHECK(updatedOutput != cachedOutput);
  CHECK(updatedOutput->GetVerts() == vertices.GetPointer());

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

/**
 * Check that manual scale and rotation arrays with fewer tuples than points are
 * ignored with a warning instead of being read past their end, for isotropic
 * and anisotropic splats, drawn with and without instancing.
 */
int TestShortManualArrays(bool instancing)
{
  vtkNew<vtkPoints> points;
  for (int i = 0; i < 64; ++i)
  {
    points->InsertNextPoint(0, 0, i * 0.01);
  }
  vtkNew<vtkPolyData> input;
  input->SetPoints(points);
  vtkNew<vtkFloatArray> scales;
  scales->SetName("shortScale");
  scales->SetNumberOfComponents(3);
  scales->InsertNextTuple3(0.1, 0.1, 0.1);
  input->GetPointData()->AddArray(scales);
  vtkNew<vtkFloatArray> rotations;
  rotations->SetName("shortRotation");
  rotations->SetNumberOfComponents(4);
  rotations->InsertNextTuple4(1, 0, 0, 0);
  input->GetPointData()->AddArray(rotations);

  vtkNew<ColorMapper> mapper;
  mapper->SetInputData(input);
  mapper->SetUseInstancing(instancing);
  mapper->SetScaleArray("shortScale");
  mapper->SetRotationArray("shortRotation");
  vtkNew<vtkActor> actor;
  actor->SetMapper(mapper);
  vtkNew<vtkRenderer> renderer;
  renderer->AddActor(actor);
  vtkNew<vtkRenderWindow> window;
  window->AddRenderer(renderer);
  window->SetSize(64, 64);
  window->Render();
  CHECK(mapper->HelperWarnings->HasWarningMessage("Ignoring scale array 'shortScale'"));
  // Isotropic splats do not use the rotation array, so they do not warn about it.
  CHECK(mapper->HelperWarnings->GetWarningMessage().find("rotation") == std::string::npos);
  mapper->HelperWarnings->Clear();

  mapper->AnisotropicOn();
  window->Render();
  CHECK(mapper->HelperWarnings->HasWarningMessage("Ignoring scale array 'shortScale'"));
  CHECK(mapper->HelperWarnings->HasWarningMessage("Ignoring rotation array 'shortRotation'"));
  return EXIT_SUCCESS;
}

/**
 * Check that a leaf with invalid known arrays is reported once and skipped,
 * while the other leaves of a composite input are still drawn, and that an
 * invalid polydata input is not decoded again on every render. Also check that
 * composite bounds include leaves that have points but no cells.
 */
int TestInvalidKnownLeaf()
{
  auto makeLeaf = [](bool valid)
  {
    vtkNew<vtkPoints> points;
    points->InsertNextPoint(0, 0, 0);
    points->InsertNextPoint(0, 0, 1);
    auto leaf = vtkSmartPointer<vtkPolyData>::New();
    leaf->SetPoints(points);
    auto scales = MakeArray("scale", 3);
    scales->FillValue(0.25);
    leaf->GetPointData()->AddArray(scales);
    auto rotations = MakeArray("rotation", 4);
    rotations->SetComponent(0, 0, 1);
    rotations->SetComponent(1, 0, 1);
    leaf->GetPointData()->AddArray(rotations);
    if (valid)
    {
      vtkNew<vtkUnsignedCharArray> rgba;
      rgba->SetName("color");
      rgba->SetNumberOfComponents(4);
      rgba->InsertNextTuple4(80, 120, 160, 64);
      rgba->InsertNextTuple4(160, 120, 80, 192);
      leaf->GetPointData()->AddArray(rgba);
    }
    return leaf;
  };
  // The leaves have points but no cells, like 3DGS PLY files. Composite
  // bounds must still include them, or the actor is culled.
  vtkNew<vtkMultiBlockDataSet> blocks;
  blocks->SetNumberOfBlocks(3);
  blocks->SetBlock(0, makeLeaf(true));
  blocks->SetBlock(1, makeLeaf(false));
  blocks->SetBlock(2, makeLeaf(true));
  auto* leaf = vtkPolyData::SafeDownCast(blocks->GetBlock(2));
  leaf->GetPoints()->SetPoint(1, 3, 4, 5);
  leaf->GetPoints()->Modified();

  vtkNew<ColorMapper> mapper;
  mapper->SetInputDataObject(blocks);
  mapper->UseKnownArraysOn();
  // Instancing also works on WebGL2, which has no geometry shaders.
  mapper->UseInstancingOn();
  vtkNew<vtkTest::ErrorObserver> errors;
  mapper->AddObserver(vtkCommand::ErrorEvent, errors);
  vtkNew<vtkActor> actor;
  actor->SetMapper(mapper);
  vtkNew<vtkRenderer> renderer;
  renderer->AddActor(actor);
  vtkNew<vtkRenderWindow> window;
  window->AddRenderer(renderer);
  window->SetSize(64, 64);
  const double* bounds = mapper->GetBounds();
  const double expectedBounds[] = { 0, 3, 0, 4, 0, 5 };
  CHECK(std::equal(bounds, bounds + 6, expectedBounds));
  window->Render();
  CHECK(mapper->GetNumberOfHelpers() == 2);
  CHECK(errors->GetNumberOfErrors() == 1);
  CHECK(errors->CheckErrorMessage("color") == 0);
  window->Render();
  CHECK(mapper->GetNumberOfHelpers() == 2);
  CHECK(!errors->GetError());

  mapper->SetInputData(makeLeaf(false));
  window->Render();
  CHECK(mapper->GetNumberOfHelpers() == 0);
  CHECK(errors->GetNumberOfErrors() == 1);
  errors->Clear();
  window->Render();
  CHECK(!errors->GetError());
  return EXIT_SUCCESS;
}

// WebGL2 cannot read the color buffer back.
#if !VTK_MODULE_vtkglad_GLES3
/**
 * Check that known opacities are drawn as decoded. A manual opacity array and
 * ScalarOpacityFunction must not remap them while UseKnownArrays is on.
 */
int TestKnownOpacityIgnoresOpacityFunction()
{
  vtkNew<vtkPoints> points;
  points->InsertNextPoint(0, 0, 0);
  points->InsertNextPoint(0, 0, 1);
  vtkNew<vtkPolyData> input;
  input->SetPoints(points);
  input->GetPointData()->AddArray(MakeArray("scale", 3));
  auto rotations = MakeArray("rot", 4);
  rotations->SetComponent(0, 0, 1);
  rotations->SetComponent(1, 0, 1);
  input->GetPointData()->AddArray(rotations);
  // Opacity logits 0 and log(3) decode to 0.5 and 0.75.
  auto opacities = MakeArray("opacity", 1);
  opacities->SetValue(1, std::log(3.0));
  input->GetPointData()->AddArray(opacities);
  input->GetPointData()->AddArray(MakeArray("f_dc", 3));

  // A manual opacity function that would map every opacity to 0.1.
  vtkNew<vtkPiecewiseFunction> opacityFunction;
  opacityFunction->AddPoint(0, 0.1);
  opacityFunction->AddPoint(1, 0.1);
  vtkNew<ColorMapper> mapper;
  mapper->SetInputData(input);
  mapper->SetOpacityArray("opacity");
  mapper->SetScalarOpacityFunction(opacityFunction);
  mapper->UseKnownArraysOn();
  vtkNew<vtkActor> actor;
  actor->SetMapper(mapper);
  vtkNew<vtkRenderer> renderer;
  renderer->AddActor(actor);
  vtkNew<vtkRenderWindow> window;
  window->AddRenderer(renderer);
  window->SetSize(64, 64);
  window->Render();

  // Alpha is opacity * 255, truncated.
  auto colors = mapper->GetColors(2);
  CHECK(colors.size() == 8);
  CHECK(colors[3] == 127);
  CHECK(colors[7] == 191);
  return EXIT_SUCCESS;
}

/**
 * Check that decoded known input takes opacity only from the "color" alpha,
 * ignoring an unrelated "opacity" array, and that manual mode ignores an
 * opacity array with fewer tuples than points instead of reading past its end.
 */
int TestOpacityArraySelection()
{
  vtkNew<vtkPoints> points;
  points->InsertNextPoint(0, 0, 0);
  points->InsertNextPoint(0, 0, 1);
  vtkNew<vtkPolyData> input;
  input->SetPoints(points);
  auto scales = MakeArray("scale", 3);
  scales->FillValue(0.25);
  input->GetPointData()->AddArray(scales);
  auto rotations = MakeArray("rotation", 4);
  rotations->SetComponent(0, 0, 1);
  rotations->SetComponent(1, 0, 1);
  input->GetPointData()->AddArray(rotations);
  vtkNew<vtkUnsignedCharArray> rgba;
  rgba->SetName("color");
  rgba->SetNumberOfComponents(4);
  rgba->InsertNextTuple4(80, 120, 160, 64);
  rgba->InsertNextTuple4(160, 120, 80, 192);
  input->GetPointData()->AddArray(rgba);
  input->GetPointData()->SetScalars(rgba);
  // One tuple for two points: reading it per point would go out of bounds.
  vtkNew<vtkFloatArray> opacity;
  opacity->SetName("opacity");
  opacity->InsertNextValue(1.0);
  input->GetPointData()->AddArray(opacity);

  vtkNew<ColorMapper> mapper;
  mapper->SetInputData(input);
  mapper->UseKnownArraysOn();
  vtkNew<vtkActor> actor;
  actor->SetMapper(mapper);
  vtkNew<vtkRenderer> renderer;
  renderer->AddActor(actor);
  vtkNew<vtkRenderWindow> window;
  window->AddRenderer(renderer);
  window->SetSize(64, 64);
  window->Render();
  auto colors = mapper->GetColors(2);
  CHECK(colors.size() == 8);
  CHECK(colors[3] == 64);
  CHECK(colors[7] == 192);
  CHECK(!mapper->HelperWarnings->GetWarning());

  mapper->UseKnownArraysOff();
  mapper->SetColorModeToDirectScalars();
  mapper->SetOpacityArray("opacity");
  window->Render();
  CHECK(mapper->HelperWarnings->CheckWarningMessage("Ignoring opacity array 'opacity'") == 0);
  colors = mapper->GetColors(2);
  CHECK(colors.size() == 8);
  CHECK(colors[3] == 64);
  CHECK(colors[7] == 192);
  return EXIT_SUCCESS;
}

/**
 * Check that instancing uploads only the point IDs and colors as VBOs, with the
 * other Gaussian attributes read from the instance texture, and no index buffer.
 */
int TestInstancedBuffers()
{
  vtkNew<vtkPoints> points;
  points->InsertNextPoint(0, 0, 0);
  points->InsertNextPoint(0, 0, 1);
  points->InsertNextPoint(0, 0, 2);
  vtkNew<vtkPolyData> input;
  input->SetPoints(points);
  // Draw points 2 and 0 only, so the instance count comes from Verts.
  vtkNew<vtkCellArray> vertices;
  const vtkIdType ids[] = { 2, 0 };
  vertices->InsertNextCell(2, ids);
  input->SetVerts(vertices);
  auto scales = vtkSmartPointer<vtkFloatArray>::New();
  scales->SetName("scale");
  scales->SetNumberOfComponents(3);
  scales->SetNumberOfTuples(3);
  scales->FillValue(0.25);
  input->GetPointData()->AddArray(scales);
  auto rotations = vtkSmartPointer<vtkFloatArray>::New();
  rotations->SetName("rotation");
  rotations->SetNumberOfComponents(4);
  rotations->SetNumberOfTuples(3);
  rotations->FillValue(0);
  for (vtkIdType i = 0; i < 3; ++i)
  {
    rotations->SetComponent(i, 0, 1);
  }
  input->GetPointData()->AddArray(rotations);
  vtkNew<vtkUnsignedCharArray> rgba;
  rgba->SetName("color");
  rgba->SetNumberOfComponents(4);
  rgba->InsertNextTuple4(80, 120, 160, 64);
  rgba->InsertNextTuple4(160, 120, 80, 128);
  rgba->InsertNextTuple4(10, 20, 30, 192);
  input->GetPointData()->AddArray(rgba);

  vtkNew<ColorMapper> mapper;
  mapper->SetInputData(input);
  mapper->UseKnownArraysOn();
  mapper->UseInstancingOn();
  vtkNew<vtkActor> actor;
  actor->SetMapper(mapper);
  vtkNew<vtkRenderer> renderer;
  renderer->AddActor(actor);
  vtkNew<vtkRenderWindow> window;
  window->AddRenderer(renderer);
  window->SetSize(64, 64);
  window->Render();
  auto* helper = mapper->GetHelper();
  CHECK(helper);
  CHECK(helper->HasVBO("pointIdMC"));
  CHECK(helper->HasVBO("scalarColor"));
  CHECK(!helper->HasVBO("vertexMC"));
  CHECK(!helper->HasVBO("radiusMC"));
  CHECK(!helper->HasVBO("rotationMC"));
  CHECK(helper->GetIndexCount() == 2);
  auto colors = helper->GetColors(3);
  CHECK(colors.size() == 12);
  CHECK(colors[3] == 64);
  CHECK(colors[11] == 192);

  // Switching back uploads every attribute and the index buffer again.
  mapper->UseInstancingOff();
  window->Render();
  helper = mapper->GetHelper();
  CHECK(helper);
  CHECK(helper->HasVBO("vertexMC"));
  CHECK(helper->HasVBO("radiusMC"));
  CHECK(helper->HasVBO("rotationMC"));
  CHECK(!helper->HasVBO("pointIdMC"));
  CHECK(helper->GetIndexCount() == 2);
  return EXIT_SUCCESS;
}
#endif
}

int TestPointGaussianMapperPLYInput(int, char*[])
{
  CHECK(TestRawInput() == EXIT_SUCCESS);
  CHECK(TestDecodedInput() == EXIT_SUCCESS);
  CHECK(TestInvalidKnownLeaf() == EXIT_SUCCESS);
  // WebGL2 has no geometry shaders, so it only draws instanced splats.
#if VTK_MODULE_vtkglad_GLES3
  CHECK(TestShortManualArrays(true) == EXIT_SUCCESS);
#else
  for (const bool instancing : { false, true })
  {
    CHECK(TestShortManualArrays(instancing) == EXIT_SUCCESS);
  }
#endif
#if !VTK_MODULE_vtkglad_GLES3
  CHECK(TestKnownOpacityIgnoresOpacityFunction() == EXIT_SUCCESS);
  CHECK(TestOpacityArraySelection() == EXIT_SUCCESS);
  CHECK(TestInstancedBuffers() == EXIT_SUCCESS);
#endif
  return EXIT_SUCCESS;
}
