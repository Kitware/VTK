// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
// Tests custom vertex fields in ASCII and binary PLY, numbered-field grouping,
// the fallback for fields that cannot be grouped, and copying grouped fields
// across texture seams.
#include "vtkByteSwap.h"
#include "vtkDataArray.h"
#include "vtkExecutive.h"
#include "vtkNew.h"
#include "vtkPLY.h"
#include "vtkPLYReader.h"
#include "vtkPointData.h"
#include "vtkPolyData.h"
#include "vtkStringFormatter.h"
#include "vtkTestErrorObserver.h"

#include <cstddef>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <memory>
#include <string>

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

// Append a scalar as ASCII, little-endian binary, or big-endian binary.
template <typename T>
void Append(std::string& data, T value, int format)
{
  if (format == 0)
  {
    data += vtk::format("{:.17g} ", static_cast<double>(value));
  }
  else
  {
    if (format == 1)
    {
      vtkByteSwap::SwapLE(&value);
    }
    else
    {
      vtkByteSwap::SwapBE(&value);
    }
    data.append(reinterpret_cast<const char*>(&value), sizeof(value));
  }
}

// Check a scalar array's type, tuple count, and two expected values.
int CheckArray(vtkPointData* data, const char* name, int type, double first, double second)
{
  auto* array = data->GetArray(name);
  CHECK(array);
  CHECK(array->GetDataType() == type);
  CHECK(array->GetNumberOfComponents() == 1);
  CHECK(array->GetNumberOfTuples() == 2);
  CHECK(array->GetTuple1(0) == first);
  CHECK(array->GetTuple1(1) == second);
  return EXIT_SUCCESS;
}

/**
 * Check custom scalar types, type aliases, and numeric ordering of grouped
 * properties in ASCII, little-endian binary, and big-endian binary PLY input.
 */
int TestCustomFields()
{
  const char* formats[] = { "ascii", "binary_little_endian", "binary_big_endian" };
  for (int format = 0; format < 3; ++format)
  {
    for (bool aliases : { false, true })
    {
      // Two vertices with positions, custom numeric scalars, numbered scale components,
      // a skipped neighbors list, opacity, and RGB colors. Vary the file format and
      // numeric type aliases; declare scale components out of order to test numeric grouping.
      std::string input = vtk::format("ply\n"
                                      "format {} 1.0\n"
                                      "element vertex 2\n"
                                      "property float x\n"
                                      "property float y\n"
                                      "property float z\n",
        formats[format]);
      input += aliases ? "property int8 signed_byte\n"
                         "property uint8 unsigned_byte\n"
                         "property int16 signed_short\n"
                         "property uint16 unsigned_short\n"
                         "property int32 signed_int\n"
                         "property uint32 unsigned_int\n"
                         "property float32 scale_0\n"
                         "property float64 precise\n"
                       : "property char signed_byte\n"
                         "property uchar unsigned_byte\n"
                         "property short signed_short\n"
                         "property ushort unsigned_short\n"
                         "property int signed_int\n"
                         "property uint unsigned_int\n"
                         "property float scale_0\n"
                         "property double precise\n";
      input += "property float scale_10\n"
               "property float scale_2\n"
               "property float scale_1\n"
               "property list uchar int neighbors\n"
               "property float opacity\n"
               "property uchar red\n"
               "property uchar green\n"
               "property uchar blue\n"
               "end_header\n";
      for (int i = 0; i < 2; ++i)
      {
        Append(input, static_cast<float>(i), format); // x
        Append(input, 2.f, format);                   // y
        Append(input, 3.f, format);                   // z
        Append(input, static_cast<signed char>(-128 + i),
          format); // signed_byte
        Append(input, static_cast<unsigned char>(255 - i),
          format); // unsigned_byte
        Append(input, static_cast<short>(-32768 + i),
          format); // signed_short
        Append(input, static_cast<unsigned short>(65535 - i),
          format);                                    // unsigned_short
        Append(input, -2147483647 - 1 + i, format);   // signed_int
        Append(input, 4294967295u - i, format);       // unsigned_int
        Append(input, -1.5f + i, format);             // scale_0
        Append(input, 1.000000000000001 + i, format); // precise
        Append(input, 10.5f + i, format);             // scale_10
        Append(input, 2.5f + i, format);              // scale_2
        Append(input, 1.5f + i, format);              // scale_1
        Append(input, static_cast<unsigned char>(i),
          format); // neighbors count
        if (i)
        {
          Append(input, 42, format); // neighbors item
        }
        Append(input, 0.25f + i, format); // opacity
        Append(input, static_cast<unsigned char>(10 + i),
          format); // red
        Append(input, static_cast<unsigned char>(20 + i),
          format); // green
        Append(input, static_cast<unsigned char>(30 + i),
          format); // blue
        if (format == 0)
        {
          input += '\n';
        }
      }

      vtkNew<vtkPLYReader> reader;
      CHECK(reader->GetGroupNumberedProperties());
      reader->GroupNumberedPropertiesOff();
      reader->ReadFromInputStringOn();
      reader->SetInputString(input);
      reader->Update();
      auto* output = reader->GetOutput();
      auto* data = output->GetPointData();
      CHECK(output->GetNumberOfPoints() == 2);
      CHECK(output->GetPoint(1)[0] == 1);
      CHECK(data->GetNumberOfArrays() == 13);
      CHECK(data->GetScalars());
      CHECK(std::string(data->GetScalars()->GetName()) == "RGB");
      CHECK(data->GetScalars()->GetComponent(1, 2) == 31);
      CHECK(CheckArray(data, "signed_byte", VTK_TYPE_INT8, -128, -127) == EXIT_SUCCESS);
      CHECK(CheckArray(data, "unsigned_byte", VTK_TYPE_UINT8, 255, 254) == EXIT_SUCCESS);
      CHECK(CheckArray(data, "signed_short", VTK_TYPE_INT16, -32768, -32767) == EXIT_SUCCESS);
      CHECK(CheckArray(data, "unsigned_short", VTK_TYPE_UINT16, 65535, 65534) == EXIT_SUCCESS);
      CHECK(
        CheckArray(data, "signed_int", VTK_TYPE_INT32, -2147483648., -2147483647.) == EXIT_SUCCESS);
      CHECK(CheckArray(data, "unsigned_int", VTK_TYPE_UINT32, 4294967295., 4294967294.) ==
        EXIT_SUCCESS);
      CHECK(CheckArray(data, "scale_0", VTK_FLOAT, -1.5, -0.5) == EXIT_SUCCESS);
      CHECK(CheckArray(data, "scale_1", VTK_FLOAT, 1.5, 2.5) == EXIT_SUCCESS);
      CHECK(CheckArray(data, "scale_2", VTK_FLOAT, 2.5, 3.5) == EXIT_SUCCESS);
      CHECK(CheckArray(data, "scale_10", VTK_FLOAT, 10.5, 11.5) == EXIT_SUCCESS);
      CHECK(CheckArray(data, "precise", VTK_DOUBLE, 1.000000000000001, 2.000000000000001) ==
        EXIT_SUCCESS);
      CHECK(CheckArray(data, "opacity", VTK_FLOAT, 0.25, 1.25) == EXIT_SUCCESS);

      reader->GroupNumberedPropertiesOn();
      reader->Update();
      data = reader->GetOutput()->GetPointData();
      auto* scale = data->GetArray("scale");
      CHECK(data->GetNumberOfArrays() == 10);
      CHECK(data->HasArray("scale_0") == 0);
      CHECK(scale);
      CHECK(scale->GetDataType() == VTK_FLOAT);
      CHECK(scale->GetNumberOfComponents() == 4);
      CHECK(scale->GetNumberOfTuples() == 2);
      const double values[] = { -1.5, 1.5, 2.5, 10.5 };
      const char* names[] = { "scale_0", "scale_1", "scale_2", "scale_10" };
      for (int component = 0; component < 4; ++component)
      {
        CHECK(scale->GetComponent(0, component) == values[component]);
        CHECK(scale->GetComponent(1, component) == values[component] + 1);
        CHECK(std::string(scale->GetComponentName(component)) == names[component]);
      }
    }
  }

  return EXIT_SUCCESS;
}

/**
 * Read a float64 list, whose item size comes from the last entry of the
 * PLY type-size table.
 */
int TestFloat64List()
{
  int numberOfElements = 0;
  char** elementNames = nullptr;
  const std::string input = "ply\n"
                            "format ascii 1.0\n"
                            "element vertex 1\n"
                            "property list uchar float64 values\n"
                            "end_header\n"
                            "3 1.5 2.5 3.5\n";
  std::unique_ptr<PlyFile, decltype(&vtkPLY::ply_close)> ply(
    vtkPLY::ply_open_for_reading_from_string(input, &numberOfElements, &elementNames),
    vtkPLY::ply_close);
  CHECK(ply);
  for (int i = 0; i < numberOfElements; ++i)
  {
    free(elementNames[i]);
  }
  free(static_cast<void*>(elementNames));

  struct Vertex
  {
    int count;
    double* values;
  };
  PlyProperty valuesProperty = { "values", PLY_FLOAT64, PLY_FLOAT64,
    static_cast<int>(offsetof(Vertex, values)), 1, PLY_UCHAR, PLY_INT,
    static_cast<int>(offsetof(Vertex, count)) };
  vtkPLY::ply_get_property(ply.get(), "vertex", &valuesProperty);

  Vertex vertex = { 0, nullptr };
  CHECK(vtkPLY::ascii_get_element(ply.get(), reinterpret_cast<char*>(&vertex)));
  std::unique_ptr<double, decltype(&free)> values(vertex.values, free);
  CHECK(vertex.count == 3);
  CHECK(values);
  CHECK(values.get()[0] == 1.5);
  CHECK(values.get()[1] == 2.5);
  CHECK(values.get()[2] == 3.5);
  return EXIT_SUCCESS;
}

/**
 * Skip ASCII lists without inspecting their unused storage metadata. Poison
 * those fields explicitly so this does not depend on the allocator's contents.
 */
int TestUnstoredList()
{
  int numberOfElements = 0;
  char** elementNames = nullptr;
  // Three vertices with neighbor lists of lengths 0, 2, and 1, followed by scalar
  // values 11, 22, and 33. Only the scalar values are requested; the lists are skipped.
  const std::string input = "ply\n"
                            "format ascii 1.0\n"
                            "element vertex 3\n"
                            "property list uchar int neighbors\n"
                            "property int value\n"
                            "end_header\n"
                            "0 11\n"
                            "2 42 43 22\n"
                            "1 44 33\n";
  std::unique_ptr<PlyFile, decltype(&vtkPLY::ply_close)> ply(
    vtkPLY::ply_open_for_reading_from_string(input, &numberOfElements, &elementNames),
    vtkPLY::ply_close);
  CHECK(ply);
  for (int i = 0; i < numberOfElements; ++i)
  {
    free(elementNames[i]);
  }
  free(static_cast<void*>(elementNames));

  // Request only the value property, stored as an int at offset zero in the destination.
  PlyProperty valueProperty = { "value", PLY_INT, PLY_INT, 0, 0, 0, 0, 0 };
  vtkPLY::ply_get_property(ply.get(), "vertex", &valueProperty);

  // Find the neighbors list and verify that it is marked to be skipped.
  auto* element = vtkPLY::find_element(ply.get(), "vertex");
  CHECK(element);
  int propertyIndex = -1;
  auto* neighbors = vtkPLY::find_property(element, "neighbors", &propertyIndex);
  CHECK(neighbors);
  CHECK(element->store_prop[propertyIndex] == 0);

  // Set unused storage metadata to invalid values so the test does not depend on
  // uninitialized memory contents. Skipping the list must never use these fields.
  neighbors->internal_type = std::numeric_limits<int>::max();
  neighbors->offset = std::numeric_limits<int>::max();
  neighbors->count_internal = std::numeric_limits<int>::max();
  neighbors->count_offset = std::numeric_limits<int>::max();

  for (int expected : { 11, 22, 33 })
  {
    int value = -1;
    CHECK(vtkPLY::ascii_get_element(ply.get(), reinterpret_cast<char*>(&value)));
    CHECK(value == expected);
  }
  return EXIT_SUCCESS;
}

// Read a two-vertex ASCII PLY with the given extra vertex properties and values.
int ReadFallback(vtkPLYReader* reader, vtkTest::ErrorObserver* errors,
  const std::string& properties, const std::string& first, const std::string& second)
{
  std::string input = "ply\n"
                      "format ascii 1.0\n"
                      "element vertex 2\n"
                      "property float x\n"
                      "property float y\n"
                      "property float z\n";
  input += properties;
  input += "end_header\n";
  input += "0 0 0 " + first + "\n";
  input += "1 0 0 " + second + "\n";
  reader->ReadFromInputStringOn();
  reader->SetInputString(input);
  // SetInputString does not mark the reader as modified.
  reader->Modified();
  errors->Clear();
  reader->Update();
  CHECK(!errors->GetError());
  CHECK(reader->GetOutput()->GetNumberOfPoints() == 2);
  CHECK(reader->GetOutput()->GetPoint(1)[0] == 1);
  return EXIT_SUCCESS;
}

/**
 * Read properties that cannot be grouped as separate arrays, and skip
 * properties whose names are already used, instead of failing the read.
 */
int TestGroupingFallback()
{
  vtkNew<vtkPLYReader> reader;
  vtkNew<vtkTest::ErrorObserver> errors;
  reader->AddObserver(vtkCommand::ErrorEvent, errors);
  reader->AddObserver(vtkCommand::WarningEvent, errors);
  reader->GetExecutive()->AddObserver(vtkCommand::ErrorEvent, errors);
  auto* data = reader->GetOutput()->GetPointData();

  // Mixed numeric types.
  for (bool group : { true, false })
  {
    reader->SetGroupNumberedProperties(group);
    CHECK(ReadFallback(reader, errors,
            "property float scale_0\n"
            "property double scale_1\n",
            "1 2", "3 4") == EXIT_SUCCESS);
    CHECK(errors->GetWarning() == group);
    CHECK(!group || errors->HasWarningMessage("properties must have the same numeric type"));
    CHECK(!data->HasArray("scale"));
    CHECK(CheckArray(data, "scale_0", VTK_FLOAT, 1, 3) == EXIT_SUCCESS);
    CHECK(CheckArray(data, "scale_1", VTK_DOUBLE, 2, 4) == EXIT_SUCCESS);
  }
  reader->GroupNumberedPropertiesOn();

  // A plain property that shares the group's name.
  CHECK(ReadFallback(reader, errors,
          "property float scale\n"
          "property float scale_0\n"
          "property float scale_1\n",
          "1 2 3", "4 5 6") == EXIT_SUCCESS);
  CHECK(errors->HasWarningMessage("Cannot group vertex properties into 'scale'"));
  CHECK(CheckArray(data, "scale", VTK_FLOAT, 1, 4) == EXIT_SUCCESS);
  CHECK(CheckArray(data, "scale_0", VTK_FLOAT, 2, 5) == EXIT_SUCCESS);
  CHECK(CheckArray(data, "scale_1", VTK_FLOAT, 3, 6) == EXIT_SUCCESS);

  // A custom property that uses the name of a built-in array.
  CHECK(ReadFallback(reader, errors,
          "property float RGB\n"
          "property uchar red\n"
          "property uchar green\n"
          "property uchar blue\n"
          "property float opacity\n",
          "7 10 20 30 0.5", "8 11 21 31 1.5") == EXIT_SUCCESS);
  CHECK(errors->HasWarningMessage("Skipping vertex property 'RGB'"));
  CHECK(data->GetNumberOfArrays() == 2);
  CHECK(data->GetArray("RGB")->GetNumberOfComponents() == 3);
  CHECK(data->GetArray("RGB")->GetComponent(1, 2) == 31);
  CHECK(CheckArray(data, "opacity", VTK_FLOAT, 0.5, 1.5) == EXIT_SUCCESS);

  // A custom property declared twice keeps the first one.
  for (bool group : { true, false })
  {
    reader->SetGroupNumberedProperties(group);
    CHECK(ReadFallback(reader, errors,
            "property float foo\n"
            "property int foo\n",
            "1 2", "3 4") == EXIT_SUCCESS);
    CHECK(errors->HasWarningMessage("Skipping duplicate vertex property 'foo'"));
    CHECK(data->GetNumberOfArrays() == 1);
    CHECK(CheckArray(data, "foo", VTK_FLOAT, 1, 3) == EXIT_SUCCESS);
  }

  // A repeated coordinate must not change where the first one is stored.
  CHECK(ReadFallback(reader, errors,
          "property float x\n"
          "property float opacity\n",
          "7 0.5", "8 1.5") == EXIT_SUCCESS);
  CHECK(errors->HasWarningMessage("Skipping duplicate vertex property 'x'"));
  CHECK(!data->HasArray("x"));
  CHECK(CheckArray(data, "opacity", VTK_FLOAT, 0.5, 1.5) == EXIT_SUCCESS);

  return EXIT_SUCCESS;
}

/**
 * Preserve custom property tuples when texture seams duplicate vertices.
 */
int TestTextureSeam()
{
  // Two triangles share vertex 0 but assign it UVs (0, 0) and (0.5, 0.5).
  // Since each point can have only one UV tuple, the reader adds a fourth
  // point; verify it copies vertex 0's grouped opacity tuple (0.25, 1).
  vtkNew<vtkPLYReader> reader;
  reader->ReadFromInputStringOn();
  reader->SetInputString("ply\n"
                         "format ascii 1.0\n"
                         "element vertex 3\n"
                         "property float x\n"
                         "property float y\n"
                         "property float z\n"
                         "property float opacity_0\n"
                         "property float opacity_1\n"
                         "element face 2\n"
                         "property list uchar int vertex_indices\n"
                         "property list uchar float texcoord\n"
                         "end_header\n"
                         "0 0 0 0.25 1\n"
                         "1 0 0 0.5 2\n"
                         "0 1 0 0.75 3\n"
                         "3 0 1 2 6 0 0 1 0 0 1\n"
                         "3 0 1 2 6 0.5 0.5 1 0 0 1\n");
  reader->Update();
  auto* output = reader->GetOutput();
  auto* opacity = output->GetPointData()->GetArray("opacity");
  CHECK(output->GetNumberOfPoints() == 4);
  CHECK(opacity);
  CHECK(opacity->GetNumberOfTuples() == 4);
  CHECK(opacity->GetNumberOfComponents() == 2);
  CHECK(opacity->GetComponent(3, 0) == 0.25);
  CHECK(opacity->GetComponent(3, 1) == 1);
  return EXIT_SUCCESS;
}
}

int TestPLYReaderCustomProperties(int, char*[])
{
  CHECK(TestUnstoredList() == EXIT_SUCCESS);
  CHECK(TestFloat64List() == EXIT_SUCCESS);
  CHECK(TestCustomFields() == EXIT_SUCCESS);
  CHECK(TestGroupingFallback() == EXIT_SUCCESS);
  CHECK(TestTextureSeam() == EXIT_SUCCESS);
  return EXIT_SUCCESS;
}
