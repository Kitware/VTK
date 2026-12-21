// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#include "vtkCompositeDataIterator.h"
#include "vtkGLTFDocumentLoader.h"
#include "vtkGLTFReader.h"
#include "vtkMath.h"
#include "vtkMemoryResourceStream.h"
#include "vtkMultiBlockDataSet.h"
#include "vtkNew.h"
#include "vtkPointData.h"
#include "vtkPolyData.h"
#include "vtkSmartPointer.h"
#include "vtkStringFormatter.h"
#include "vtkURILoader.h"
#include "vtkUnsignedCharArray.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <string>
#include <utility>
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

namespace
{
// Read one splat: POSITION (0, 0, 0), optionally COLOR_0 (1, 0.5, 0, 1), and SH_DEGREE_0_COEF_0
// filled with zeros, using the given accessor type and count.
vtkSmartPointer<vtkPolyData> ReadSplat(const std::string& shType, int shCount, bool withColor)
{
  const std::string gltf = R"({
    "asset": { "version": "2.0" },
    "extensionsUsed": ["KHR_gaussian_splatting"],
    "scene": 0,
    "scenes": [{ "nodes": [0] }],
    "nodes": [{ "mesh": 0 }],
    "meshes": [{ "primitives": [{
      "mode": 0,
      "attributes": { "POSITION": 0, )" +
    std::string(withColor ? R"("COLOR_0": 1, )" : "") +
    R"("KHR_gaussian_splatting:SH_DEGREE_0_COEF_0": 2 },
      "extensions": { "KHR_gaussian_splatting": {
        "kernel": "ellipse", "colorSpace": "srgb_rec709_display" } }
    }] }],
    "accessors": [
      { "bufferView": 0, "componentType": 5126, "count": 1, "type": "VEC3",
        "min": [0, 0, 0], "max": [0, 0, 0] },
      { "bufferView": 1, "componentType": 5126, "count": 1, "type": "VEC4" },
      { "bufferView": 2, "componentType": 5126, "count": )" +
    vtk::to_string(shCount) + R"(, "type": ")" + shType +
    R"(" }
    ],
    "bufferViews": [
      { "buffer": 0, "byteOffset": 0, "byteLength": 12 },
      { "buffer": 0, "byteOffset": 12, "byteLength": 16 },
      { "buffer": 0, "byteOffset": 28, "byteLength": 64 }
    ],
    "buffers": [{ "byteLength": 92, "uri": "data:application/octet-stream;base64,)"
    "AAAAAAAAAAAAAAAAAACAPwAAAD8AAAAAAACAPwAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"
    "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA="
    R"(" }]
  })";
  vtkNew<vtkMemoryResourceStream> stream;
  stream->SetBuffer(gltf.data(), gltf.size());
  vtkNew<vtkURILoader> uriLoader;
  vtkNew<vtkGLTFReader> reader;
  reader->SetStream(stream);
  reader->SetURILoader(uriLoader);
  reader->Update();

  auto iterator =
    vtkSmartPointer<vtkCompositeDataIterator>::Take(reader->GetOutput()->NewIterator());
  iterator->InitTraversal();
  return iterator->IsDoneWithTraversal()
    ? nullptr
    : vtkPolyData::SafeDownCast(iterator->GetCurrentDataObject());
}

// Check that COLOR_0 is kept when the SH-derived colors become the active scalars.
int TestFallbackColor()
{
  auto data = ReadSplat("VEC3", 1, /*withColor=*/true);
  CHECK(data && data->GetNumberOfPoints() == 1);
  auto* scalars = data->GetPointData()->GetScalars();
  CHECK(scalars && scalars->GetName() && std::string(scalars->GetName()) == "color");
  auto* fallback = data->GetPointData()->GetArray("COLOR_0");
  CHECK(fallback && fallback->GetNumberOfComponents() == 4);
  const double expected[4] = { 1.0, 0.5, 0.0, 1.0 };
  for (int component = 0; component < 4; ++component)
  {
    CHECK(fallback->GetComponent(0, component) == expected[component]);
  }
  return EXIT_SUCCESS;
}

// Check that no colors are derived from SH_DEGREE_0_COEF_0 unless it has three components and one
// tuple per point. Wider types used to overflow a three-component buffer. Without COLOR_0, the SH
// array is the first point data array, so its tuple count must be compared with the point count.
int TestMalformedBaseColor()
{
  const std::pair<const char*, int> shapes[] = { { "SCALAR", 1 }, { "VEC4", 1 }, { "MAT4", 1 },
    { "VEC3", 2 } };
  for (bool withColor : { true, false })
  {
    for (const auto& [type, count] : shapes)
    {
      std::cout << "SH_DEGREE_0_COEF_0: " << type << ", count " << count
                << ", COLOR_0: " << withColor << std::endl;
      auto data = ReadSplat(type, count, withColor);
      CHECK(data && data->GetNumberOfPoints() == 1);
      CHECK(data->GetPointData()->GetArray("KHR_gaussian_splatting:SH_DEGREE_0_COEF_0"));
      CHECK(!data->GetPointData()->GetArray("color"));
      // The file's COLOR_0, if any, remains the active scalars.
      auto* scalars = data->GetPointData()->GetScalars();
      CHECK(withColor ? scalars && scalars->GetNumberOfComponents() == 4 : !scalars);
    }
  }
  return EXIT_SUCCESS;
}
}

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
      const std::string packedName = "sh_degree_" + vtk::to_string(degree);
      auto* encoded = vtkUnsignedCharArray::SafeDownCast(pointData->GetArray(packedName.c_str()));
      CHECK(encoded && encoded->GetNumberOfComponents() == 3 * (2 * degree + 1));
      CHECK(encoded->GetNumberOfTuples() == data->GetNumberOfPoints());
      for (int coefficient = 0; coefficient < 2 * degree + 1; ++coefficient)
      {
        const std::string name = "KHR_gaussian_splatting:SH_DEGREE_" + vtk::to_string(degree) +
          "_COEF_" + vtk::to_string(coefficient);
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
  CHECK(TestFallbackColor() == EXIT_SUCCESS);
  CHECK(TestMalformedBaseColor() == EXIT_SUCCESS);
  return EXIT_SUCCESS;
}
