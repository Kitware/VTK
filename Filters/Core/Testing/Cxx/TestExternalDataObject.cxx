// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
// Tests vtkExternalDataObject, vtkDataObjectSummary and vtkExternalDataToDataObject
// with a data object whose contents VTK does not see: points kept in a vector,
// shared by shallow copies.

#include "vtkDataArray.h"
#include "vtkDataObjectSummary.h"
#include "vtkDataObjectTypes.h"
#include "vtkDoubleArray.h"
#include "vtkExternalDataObject.h"
#include "vtkExternalDataToDataObject.h"
#include "vtkNew.h"
#include "vtkObjectFactory.h"
#include "vtkPassThrough.h"
#include "vtkPointData.h"
#include "vtkPoints.h"
#include "vtkPolyData.h"
#include "vtkTrivialProducer.h"

#include <algorithm>
#include <cstring>
#include <iostream>
#include <memory>
#include <vector>

namespace
{
#define CHECK(condition)                                                                           \
  do                                                                                               \
  {                                                                                                \
    if (!(condition))                                                                              \
    {                                                                                              \
      std::cerr << "Failed at line " << __LINE__ << ": " #condition << std::endl;                  \
      return false;                                                                                \
    }                                                                                              \
  } while (false)
}

// Points as x, y, z triples, owned outside VTK's arrays; each point's value is its x.
class vtkTestExternalPoints : public vtkExternalDataObject
{
public:
  static vtkTestExternalPoints* New();
  vtkTypeMacro(vtkTestExternalPoints, vtkExternalDataObject);

  std::shared_ptr<std::vector<double>> Points;

  void ShallowCopy(vtkDataObject* source) override
  {
    this->Superclass::ShallowCopy(source);
    if (auto* other = vtkTestExternalPoints::SafeDownCast(source))
    {
      this->Points = other->Points;
    }
  }

  void Initialize() override
  {
    this->Superclass::Initialize();
    this->Points.reset();
  }

  vtkIdType GetNumberOfPoints() const
  {
    return this->Points ? static_cast<vtkIdType>(this->Points->size() / 3) : 0;
  }

  bool Describe(vtkDataObjectSummary* summary) override
  {
    if (!this->Points)
    {
      return false;
    }
    summary->SetKind("test.points");
    double bounds[6] = { 1e300, -1e300, 1e300, -1e300, 1e300, -1e300 };
    for (vtkIdType i = 0; i < this->GetNumberOfPoints(); ++i)
    {
      for (int k = 0; k < 3; ++k)
      {
        const double v = (*this->Points)[3 * i + k];
        bounds[2 * k] = std::min(bounds[2 * k], v);
        bounds[2 * k + 1] = std::max(bounds[2 * k + 1], v);
      }
    }
    summary->SetBounds(bounds);
    summary->SetNumberOfElements(
      vtkDataObject::FIELD_ASSOCIATION_POINTS, this->GetNumberOfPoints());
    summary->AddArray("x", vtkDataObject::FIELD_ASSOCIATION_POINTS, 1, VTK_DOUBLE);
    return true;
  }

  bool ComputeRange(const char* name, int association, int component, double range[2]) override
  {
    if (!this->Points || !name || std::strcmp(name, "x") != 0 ||
      association != vtkDataObject::FIELD_ASSOCIATION_POINTS || component > 0)
    {
      return false;
    }
    range[0] = 1e300;
    range[1] = -1e300;
    for (vtkIdType i = 0; i < this->GetNumberOfPoints(); ++i)
    {
      range[0] = std::min(range[0], (*this->Points)[3 * i]);
      range[1] = std::max(range[1], (*this->Points)[3 * i]);
    }
    return true;
  }

  int GetConvertedDataObjectType() override { return VTK_POLY_DATA; }

  bool ConvertTo(vtkDataObject* output) override
  {
    auto* polyData = vtkPolyData::SafeDownCast(output);
    if (!polyData || !this->Points)
    {
      return false;
    }
    vtkNew<vtkPoints> points;
    vtkNew<vtkDoubleArray> x;
    x->SetName("x");
    for (vtkIdType i = 0; i < this->GetNumberOfPoints(); ++i)
    {
      points->InsertNextPoint(this->Points->data() + 3 * i);
      x->InsertNextValue((*this->Points)[3 * i]);
    }
    polyData->SetPoints(points);
    polyData->GetPointData()->AddArray(x);
    return true;
  }

protected:
  vtkTestExternalPoints() = default;
  ~vtkTestExternalPoints() override = default;

private:
  vtkTestExternalPoints(const vtkTestExternalPoints&) = delete;
  void operator=(const vtkTestExternalPoints&) = delete;
};
vtkStandardNewMacro(vtkTestExternalPoints);

namespace
{
bool TestTypes()
{
  vtkNew<vtkTestExternalPoints> data;
  CHECK(data->GetDataObjectType() == VTK_EXTERNAL_DATA_OBJECT);
  CHECK(std::strcmp(vtkDataObjectTypes::GetClassNameFromTypeId(VTK_EXTERNAL_DATA_OBJECT),
          "vtkExternalDataObject") == 0);
  CHECK(vtkDataObjectTypes::GetTypeIdFromClassName("vtkExternalDataObject") ==
    VTK_EXTERNAL_DATA_OBJECT);
  CHECK(vtkDataObjectTypes::TypeIdIsA(VTK_EXTERNAL_DATA_OBJECT, VTK_DATA_OBJECT));
  // Abstract: made only by the library that defines a subclass.
  CHECK(vtkDataObjectTypes::NewDataObject(VTK_EXTERNAL_DATA_OBJECT) == nullptr);
  CHECK(data->IsDataType("vtkExternalDataObject"));
  CHECK(data->IsDataType("vtkTestExternalPoints"));
  CHECK(!data->IsDataType("vtkDataSet"));
  CHECK(std::strcmp(data->GetDataTypeName(), "vtkTestExternalPoints") == 0);
  return true;
}

bool TestDescribe()
{
  vtkNew<vtkTestExternalPoints> data;
  vtkNew<vtkDataObjectSummary> summary;
  CHECK(!data->Describe(summary)); // nothing yet
  data->Points = std::make_shared<std::vector<double>>(
    std::vector<double>{ 0.0, 1.0, 2.0, 3.0, -1.0, 5.0, -2.0, 4.0, 0.5 });
  CHECK(data->Describe(summary));
  CHECK(std::strcmp(summary->GetKind(), "test.points") == 0);
  double bounds[6];
  summary->GetBounds(bounds);
  CHECK(bounds[0] == -2.0 && bounds[1] == 3.0 && bounds[2] == -1.0 && bounds[3] == 4.0);
  CHECK(bounds[4] == 0.5 && bounds[5] == 5.0);
  CHECK(summary->GetNumberOfElements(vtkDataObject::FIELD_ASSOCIATION_POINTS) == 3);
  CHECK(summary->GetNumberOfElements(vtkDataObject::FIELD_ASSOCIATION_CELLS) == -1);
  CHECK(summary->FindArray("x", vtkDataObject::FIELD_ASSOCIATION_POINTS) == 0);
  CHECK(summary->FindArray("x", vtkDataObject::FIELD_ASSOCIATION_CELLS) == -1);
  double range[2];
  CHECK(!summary->GetArrayRange(0, 0, range)); // the object computes ranges on request
  CHECK(data->ComputeRange("x", vtkDataObject::FIELD_ASSOCIATION_POINTS, 0, range));
  CHECK(range[0] == -2.0 && range[1] == 3.0);
  CHECK(!data->ComputeRange("y", vtkDataObject::FIELD_ASSOCIATION_POINTS, 0, range));
  return true;
}

bool TestMerge()
{
  const int points = vtkDataObject::FIELD_ASSOCIATION_POINTS;
  vtkNew<vtkDataObjectSummary> a;
  a->SetKind("test.points");
  a->SetBounds(0, 1, 0, 1, 0, 1);
  a->SetNumberOfElements(points, 10);
  a->SetArrayRange(a->AddArray("x", points, 1, VTK_DOUBLE), 0, 0.0, 1.0);

  vtkNew<vtkDataObjectSummary> b;
  b->SetKind("test.points");
  b->SetBounds(-1, 0.5, 0, 2, 0, 1);
  b->SetNumberOfElements(points, 5);
  b->SetArrayRange(b->AddArray("x", points, 1, VTK_DOUBLE), 0, -1.0, 0.5);
  b->SetArrayRange(b->AddArray("v", points, 3, VTK_FLOAT), -1, 0.0, 2.0);

  // An empty summary is where a merge across pieces starts.
  vtkNew<vtkDataObjectSummary> whole;
  whole->Merge(a);
  whole->Merge(b);
  CHECK(std::strcmp(whole->GetKind(), "test.points") == 0);
  double bounds[6];
  whole->GetBounds(bounds);
  CHECK(bounds[0] == -1 && bounds[1] == 1 && bounds[2] == 0 && bounds[3] == 2);
  CHECK(whole->GetNumberOfElements(points) == 15);
  CHECK(whole->GetNumberOfArrays() == 2);
  double range[2];
  CHECK(whole->GetArrayRange(whole->FindArray("x", points), 0, range));
  CHECK(range[0] == -1.0 && range[1] == 1.0);
  const int v = whole->FindArray("v", points);
  CHECK(v >= 0 && whole->GetArrayNumberOfComponents(v) == 3);
  CHECK(whole->GetArrayDataType(v) == VTK_FLOAT);
  CHECK(whole->GetArrayRange(v, -1, range) && range[1] == 2.0);

  // A summary without a kind leaves the kind; another kind empties it.
  vtkNew<vtkDataObjectSummary> unnamed;
  whole->Merge(unnamed);
  CHECK(std::strcmp(whole->GetKind(), "test.points") == 0);
  vtkNew<vtkDataObjectSummary> other;
  other->SetKind("test.lines");
  whole->Merge(other);
  CHECK(whole->GetKind() && whole->GetKind()[0] == '\0');

  // Adding an array again replaces its description and forgets its range.
  CHECK(a->AddArray("x", points, 1, VTK_FLOAT) == 0);
  CHECK(!a->GetArrayRange(0, 0, range));
  CHECK(a->GetArrayDataType(0) == VTK_FLOAT);
  a->Initialize();
  CHECK(!a->GetKind() && !a->HasBounds() && a->GetNumberOfArrays() == 0);
  return true;
}

bool TestPipeline()
{
  vtkNew<vtkTestExternalPoints> data;
  data->Points = std::make_shared<std::vector<double>>(
    std::vector<double>{ 0.0, 1.0, 2.0, 3.0, -1.0, 5.0, -2.0, 4.0, 0.5 });
  vtkNew<vtkTrivialProducer> producer;
  producer->SetOutput(data);

  // A filter that keeps its input's type makes a vtkTestExternalPoints, and its
  // shallow copy shares the points.
  vtkNew<vtkPassThrough> pass;
  pass->SetInputConnection(producer->GetOutputPort());
  pass->Update();
  auto* passed = vtkTestExternalPoints::SafeDownCast(pass->GetOutputDataObject(0));
  CHECK(passed != nullptr && passed != data.Get());
  CHECK(passed->Points == data->Points);

  vtkNew<vtkExternalDataToDataObject> convert;
  convert->SetInputConnection(pass->GetOutputPort());
  convert->Update();
  auto* polyData = vtkPolyData::SafeDownCast(convert->GetOutputDataObject(0));
  CHECK(polyData != nullptr);
  CHECK(polyData->GetNumberOfPoints() == 3);
  vtkDataArray* x = polyData->GetPointData()->GetArray("x");
  CHECK(x && x->GetTuple1(2) == -2.0);
  return true;
}
}

int TestExternalDataObject(int, char*[])
{
  const bool passed = TestTypes() && TestDescribe() && TestMerge() && TestPipeline();
  return passed ? EXIT_SUCCESS : EXIT_FAILURE;
}
