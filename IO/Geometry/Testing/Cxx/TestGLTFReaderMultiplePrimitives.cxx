// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#include "vtkDataArray.h"
#include "vtkFieldData.h"
#include "vtkGLTFReader.h"
#include "vtkMemoryResourceStream.h"
#include "vtkMultiBlockDataSet.h"
#include "vtkNew.h"
#include "vtkPolyData.h"
#include "vtkTestUtilities.h"

#include <cstdlib>
#include <fstream>
#include <iostream>
#include <string>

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
// Check each primitive at two time steps, with and without applying the node transform.
int CheckAnimatedOutput(vtkGLTFReader* reader)
{
  reader->UpdateInformation();
  CHECK(reader->GetNumberOfAnimations() == 1);
  reader->EnableAnimation(0);

  for (bool applyDeformations : { false, true })
  {
    reader->SetApplyDeformationsToGeometry(applyDeformations);
    for (double time : { 0.0, 1.0 })
    {
      std::cout << "Apply deformations: " << applyDeformations << ", time: " << time << std::endl;
      reader->UpdateTimeStep(time);
      auto* node = vtkMultiBlockDataSet::SafeDownCast(reader->GetOutput()->GetBlock(0));
      CHECK(node);
      auto* mesh = vtkMultiBlockDataSet::SafeDownCast(node->GetBlock(0));
      CHECK(mesh && mesh->GetNumberOfBlocks() == 2);
      for (unsigned int primitive = 0; primitive < 2; ++primitive)
      {
        auto* data = vtkPolyData::SafeDownCast(mesh->GetBlock(primitive));
        CHECK(data && data->GetNumberOfPoints() == 1);
        double point[3];
        data->GetPoint(0, point);
        CHECK(point[0] == primitive + 1.0);
        CHECK(point[1] == (applyDeformations ? time : 0.0));
        // The y translation is element (1, 3) of the row-major matrix.
        auto* transform = data->GetFieldData()->GetArray("globalTransform");
        CHECK(transform && transform->GetNumberOfValues() == 16);
        CHECK(transform->GetVariantValue(7).ToDouble() == time);
      }
    }
  }
  return EXIT_SUCCESS;
}
}

// Check that every primitive of a mesh gets its own geometry and field data, both when the output
// is first built and when it is updated for another time step.
int TestGLTFReaderMultiplePrimitives(int argc, char* argv[])
{
  // One mesh with two single-point primitives at (1, 0, 0) and (2, 0, 0). The node moves from
  // (0, 0, 0) to (0, 1, 0) between times 0 and 1.
  const std::string gltf =
    R"({
    "asset": { "version": "2.0" },
    "scene": 0,
    "scenes": [{ "nodes": [0] }],
    "nodes": [{ "mesh": 0, "translation": [0, 0, 0] }],
    "meshes": [{ "primitives": [
      { "mode": 0, "attributes": { "POSITION": 0 } },
      { "mode": 0, "attributes": { "POSITION": 1 } }
    ] }],
    "animations": [{
      "samplers": [{ "input": 2, "output": 3, "interpolation": "LINEAR" }],
      "channels": [{ "sampler": 0, "target": { "node": 0, "path": "translation" } }]
    }],
    "accessors": [
      { "bufferView": 0, "componentType": 5126, "count": 1, "type": "VEC3",
        "min": [1, 0, 0], "max": [1, 0, 0] },
      { "bufferView": 1, "componentType": 5126, "count": 1, "type": "VEC3",
        "min": [2, 0, 0], "max": [2, 0, 0] },
      { "bufferView": 2, "componentType": 5126, "count": 2, "type": "SCALAR",
        "min": [0], "max": [1] },
      { "bufferView": 3, "componentType": 5126, "count": 2, "type": "VEC3" }
    ],
    "bufferViews": [
      { "buffer": 0, "byteOffset": 0, "byteLength": 12 },
      { "buffer": 0, "byteOffset": 12, "byteLength": 12 },
      { "buffer": 0, "byteOffset": 24, "byteLength": 8 },
      { "buffer": 0, "byteOffset": 32, "byteLength": 24 }
    ],
    "buffers": [{ "byteLength": 56, "uri": "data:application/octet-stream;base64,)"
    "AACAPwAAAAAAAAAAAAAAQAAAAAAAAAAAAAAAAAAAgD8AAAAAAAAAAAAAAAAAAAAAAACAPwAAAAA="
    R"(" }]
  })";
  char* tempDir =
    vtkTestUtilities::GetArgOrEnvOrDefault("-T", argc, argv, "VTK_TEMP_DIR", "Testing/Temporary");
  const std::string fileName = std::string(tempDir) + "/TestGLTFReaderMultiplePrimitives.gltf";
  delete[] tempDir;
  {
    std::ofstream file(fileName);
    file << gltf;
    CHECK(file.good());
  }

  vtkNew<vtkGLTFReader> reader;
  reader->SetFileName(fileName.c_str());
  CHECK(CheckAnimatedOutput(reader) == EXIT_SUCCESS);

  // Reading from a stream must keep the enabled animation and the loaded model between updates.
  vtkNew<vtkMemoryResourceStream> stream;
  stream->SetBuffer(gltf.data(), gltf.size());
  vtkNew<vtkGLTFReader> streamReader;
  streamReader->SetStream(stream);
  CHECK(CheckAnimatedOutput(streamReader) == EXIT_SUCCESS);
  return EXIT_SUCCESS;
}
