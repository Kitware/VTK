// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#include "vtkCompositeDataIterator.h"
#include "vtkGLTFDocumentLoader.h"
#include "vtkGLTFReader.h"
#include "vtkMath.h"
#include "vtkMultiBlockDataSet.h"
#include "vtkNew.h"
#include "vtkPointData.h"
#include "vtkPolyData.h"
#include "vtkSmartPointer.h"
#include "vtkUnsignedCharArray.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

#define CHECK(condition)                                                                           \
  do                                                                                               \
  {                                                                                                \
    if (!(condition))                                                                              \
    {                                                                                              \
      std::cerr << "Line " << __LINE__ << ": check failed: " #condition << std::endl;              \
      return EXIT_FAILURE;                                                                         \
    }                                                                                              \
  } while (false)

// Use the same degree-three horned-lizard GLB as the importer regression test.
// Compare the reader's mapper-ready arrays against the unconverted glTF attributes.
int TestGLTFReaderGaussianSphericalHarmonics(int argc, char* argv[])
{
  CHECK(argc > 1);
  vtkNew<vtkGLTFDocumentLoader> loader;
  CHECK(loader->LoadModelMetaDataFromFile(argv[1]));
  std::vector<char> buffer;
  CHECK(loader->LoadFileBuffer(argv[1], buffer));
  CHECK(loader->LoadModelData(buffer));
  const auto& attributes =
    loader->GetInternalModel()->Meshes.at(0).Primitives.at(0).AttributeValues;
  auto* sourceRotation = attributes.at("KHR_gaussian_splatting:ROTATION").GetPointer();
  auto* sourceColor = attributes.at("KHR_gaussian_splatting:SH_DEGREE_0_COEF_0").GetPointer();

  vtkNew<vtkGLTFReader> reader;
  reader->SetFileName(argv[1]);
  // Exercise both output paths, including rebuilding the output without loading the file again.
  for (bool applyDeformations : { false, true, false })
  {
    reader->SetApplyDeformationsToGeometry(applyDeformations);
    reader->Update();
    auto iterator =
      vtkSmartPointer<vtkCompositeDataIterator>::Take(reader->GetOutput()->NewIterator());
    iterator->InitTraversal();
    CHECK(!iterator->IsDoneWithTraversal());
    auto* data = vtkPolyData::SafeDownCast(iterator->GetCurrentDataObject());
    CHECK(data && data->GetNumberOfPoints() == 13296);
    auto* pointData = data->GetPointData();
    auto* rotation = pointData->GetArray("KHR_gaussian_splatting:ROTATION");
    CHECK(rotation && rotation->GetNumberOfComponents() == 4);
    CHECK(rotation->GetNumberOfTuples() == data->GetNumberOfPoints());
    auto* color = vtkUnsignedCharArray::SafeDownCast(pointData->GetScalars());
    CHECK(color && std::string(color->GetName()) == "color");
    CHECK(color->GetNumberOfComponents() == 3);
    CHECK(color->GetNumberOfTuples() == data->GetNumberOfPoints());
    for (vtkIdType point = 0; point < data->GetNumberOfPoints(); ++point)
    {
      for (int component = 0; component < 4; ++component)
      {
        CHECK(rotation->GetComponent(point, component) ==
          sourceRotation->GetComponent(point, (component + 3) % 4));
      }
      for (int channel = 0; channel < 3; ++channel)
      {
        const double value = sourceColor->GetComponent(point, channel);
        CHECK(color->GetTypedComponent(point, channel) ==
          static_cast<unsigned char>(
            std::clamp(0.5 + value / std::sqrt(4.0 * vtkMath::Pi()), 0.0, 1.0) * 255.0));
      }
    }
    for (const char* name : { "KHR_gaussian_splatting:SCALE", "KHR_gaussian_splatting:OPACITY",
           "KHR_gaussian_splatting:SH_DEGREE_0_COEF_0" })
    {
      auto* array = pointData->GetArray(name);
      auto* source = attributes.at(name).GetPointer();
      CHECK(array && array->GetNumberOfComponents() == source->GetNumberOfComponents());
      CHECK(array->GetNumberOfTuples() == data->GetNumberOfPoints());
      for (vtkIdType point = 0; point < data->GetNumberOfPoints(); ++point)
      {
        for (int component = 0; component < array->GetNumberOfComponents(); ++component)
        {
          CHECK(array->GetComponent(point, component) == source->GetComponent(point, component));
        }
      }
    }
    for (int degree = 1; degree <= 3; ++degree)
    {
      const std::string packedName = "sh_degree_" + std::to_string(degree);
      auto* encoded = vtkUnsignedCharArray::SafeDownCast(pointData->GetArray(packedName.c_str()));
      CHECK(encoded && encoded->GetNumberOfComponents() == 3 * (2 * degree + 1));
      CHECK(encoded->GetNumberOfTuples() == data->GetNumberOfPoints());
      for (int coefficient = 0; coefficient < 2 * degree + 1; ++coefficient)
      {
        const std::string name = "KHR_gaussian_splatting:SH_DEGREE_" + std::to_string(degree) +
          "_COEF_" + std::to_string(coefficient);
        auto* source = attributes.at(name).GetPointer();
        auto* retained = pointData->GetArray(name.c_str());
        CHECK(retained && retained->GetNumberOfComponents() == 3);
        CHECK(retained->GetNumberOfTuples() == data->GetNumberOfPoints());
        for (vtkIdType point = 0; point < data->GetNumberOfPoints(); ++point)
        {
          for (int channel = 0; channel < 3; ++channel)
          {
            const double value = source->GetComponent(point, channel);
            CHECK(retained->GetComponent(point, channel) == value);
            CHECK(encoded->GetTypedComponent(point, 3 * coefficient + channel) ==
              static_cast<unsigned char>(127.5 * (std::clamp(value, -1.0, 1.0) + 1.0)));
          }
        }
      }
    }
    iterator->GoToNextItem();
    CHECK(iterator->IsDoneWithTraversal());
  }
  return EXIT_SUCCESS;
}
