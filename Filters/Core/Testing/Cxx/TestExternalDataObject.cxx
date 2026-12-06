// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
// Tests vtkExternalDataObject, vtkDataObjectSummary and vtkExternalDataToDataObject
// with a data object whose contents VTK does not see: points kept in a vector,
// shared by shallow copies. Also tests data types that are not C++ classes, as a
// Python subclass's are, in the executives and in a filter that keeps its input's type.

#include "vtkAlgorithm.h"
#include "vtkCommand.h"
#include "vtkDataArray.h"
#include "vtkDataObjectSummary.h"
#include "vtkDataObjectTypes.h"
#include "vtkDemandDrivenPipeline.h"
#include "vtkDoubleArray.h"
#include "vtkExecutive.h"
#include "vtkExternalDataObject.h"
#include "vtkExternalDataToDataObject.h"
#include "vtkInformation.h"
#include "vtkInformationVector.h"
#include "vtkMultiBlockDataSet.h"
#include "vtkNew.h"
#include "vtkObjectFactory.h"
#include "vtkPassThrough.h"
#include "vtkPointData.h"
#include "vtkPoints.h"
#include "vtkPolyData.h"
#include "vtkSmartPointer.h"
#include "vtkTestErrorObserver.h"
#include "vtkTrivialProducer.h"

#include <algorithm>
#include <cstring>
#include <iostream>
#include <memory>
#include <string>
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

// A data object whose type is not a C++ class, as a Python subclass's is: the type
// name is data, so objects of one C++ class can be of different types. NewInstance(),
// ShallowCopy() and DeepCopy() keep the type.
class vtkTestExternalTyped : public vtkExternalDataObject
{
public:
  static vtkTestExternalTyped* New();
  // vtkTypeMacro without NewInstanceInternal(), which this class defines.
  vtkAbstractTypeMacro(vtkTestExternalTyped, vtkExternalDataObject);

  std::string TypeName;

  const char* GetDataTypeName() override
  {
    return this->TypeName.empty() ? this->GetClassName() : this->TypeName.c_str();
  }

  bool IsDataType(const char* name) override
  {
    return (name && !this->TypeName.empty() && this->TypeName == name) ||
      this->Superclass::IsDataType(name);
  }

  void ShallowCopy(vtkDataObject* source) override
  {
    this->Superclass::ShallowCopy(source);
    if (auto* other = vtkTestExternalTyped::SafeDownCast(source))
    {
      this->TypeName = other->TypeName;
    }
  }

  void DeepCopy(vtkDataObject* source) override
  {
    this->Superclass::DeepCopy(source);
    if (auto* other = vtkTestExternalTyped::SafeDownCast(source))
    {
      this->TypeName = other->TypeName;
    }
  }

protected:
  vtkObjectBase* NewInstanceInternal() const override
  {
    vtkTestExternalTyped* made = vtkTestExternalTyped::New();
    made->TypeName = this->TypeName;
    return made;
  }

  vtkTestExternalTyped() = default;
  ~vtkTestExternalTyped() override = default;

private:
  vtkTestExternalTyped(const vtkTestExternalTyped&) = delete;
  void operator=(const vtkTestExternalTyped&) = delete;
};
vtkStandardNewMacro(vtkTestExternalTyped);

// A filter that requires and makes data of type "test.mesh". vtkDataObjectTypes cannot
// make that type, so the filter makes its output in REQUEST_DATA_OBJECT.
class vtkTestMeshFilter : public vtkAlgorithm
{
public:
  static vtkTestMeshFilter* New();
  vtkTypeMacro(vtkTestMeshFilter, vtkAlgorithm);

  vtkTypeBool ProcessRequest(
    vtkInformation* request, vtkInformationVector** inInfo, vtkInformationVector* outInfo) override
  {
    if (request->Has(vtkDemandDrivenPipeline::REQUEST_DATA_OBJECT()))
    {
      vtkInformation* info = outInfo->GetInformationObject(0);
      vtkDataObject* output = info->Get(vtkDataObject::DATA_OBJECT());
      if (!output || !output->IsDataType("test.mesh"))
      {
        vtkNew<vtkTestExternalTyped> made;
        made->TypeName = "test.mesh";
        info->Set(vtkDataObject::DATA_OBJECT(), made);
      }
      return 1;
    }
    if (request->Has(vtkDemandDrivenPipeline::REQUEST_DATA()))
    {
      vtkDataObject::GetData(outInfo)->ShallowCopy(vtkDataObject::GetData(inInfo[0]));
      return 1;
    }
    return this->Superclass::ProcessRequest(request, inInfo, outInfo);
  }

protected:
  vtkTestMeshFilter()
  {
    this->SetNumberOfInputPorts(1);
    this->SetNumberOfOutputPorts(1);
  }
  ~vtkTestMeshFilter() override = default;

  int FillInputPortInformation(int, vtkInformation* info) override
  {
    info->Set(vtkAlgorithm::INPUT_REQUIRED_DATA_TYPE(), "test.mesh");
    return 1;
  }

  int FillOutputPortInformation(int, vtkInformation* info) override
  {
    info->Set(vtkDataObject::DATA_TYPE_NAME(), "test.mesh");
    return 1;
  }

private:
  vtkTestMeshFilter(const vtkTestMeshFilter&) = delete;
  void operator=(const vtkTestMeshFilter&) = delete;
};
vtkStandardNewMacro(vtkTestMeshFilter);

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

  // An array with more components in one piece than in another gets the larger
  // number; its data type stays the first piece's.
  vtkNew<vtkDataObjectSummary> one;
  one->SetArrayRange(one->AddArray("w", points, 1, VTK_DOUBLE), 0, 0.0, 1.0);
  vtkNew<vtkDataObjectSummary> three;
  three->SetArrayRange(three->AddArray("w", points, 3, VTK_FLOAT), 0, -1.0, 0.5);
  one->Merge(three);
  CHECK(one->GetArrayNumberOfComponents(0) == 3 && one->GetArrayDataType(0) == VTK_DOUBLE);
  CHECK(one->GetArrayRange(0, 0, range) && range[0] == -1.0 && range[1] == 1.0);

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

  // A multiblock of external objects converts block by block.
  vtkNew<vtkMultiBlockDataSet> blocks;
  blocks->SetNumberOfBlocks(2);
  for (unsigned int i = 0; i < 2; ++i)
  {
    vtkNew<vtkTestExternalPoints> piece;
    piece->Points = data->Points;
    blocks->SetBlock(i, piece);
  }
  vtkNew<vtkExternalDataToDataObject> convertBlocks;
  convertBlocks->SetInputDataObject(blocks);
  convertBlocks->Update();
  auto* converted = vtkMultiBlockDataSet::SafeDownCast(convertBlocks->GetOutputDataObject(0));
  CHECK(converted != nullptr && converted->GetNumberOfBlocks() == 2);
  for (unsigned int i = 0; i < 2; ++i)
  {
    auto* block = vtkPolyData::SafeDownCast(converted->GetBlock(i));
    CHECK(block != nullptr && block->GetNumberOfPoints() == 3);
  }
  return true;
}

bool TestDataTypes()
{
  vtkNew<vtkTestExternalTyped> mesh;
  mesh->TypeName = "test.mesh";
  CHECK(mesh->IsDataType("test.mesh"));
  CHECK(mesh->IsDataType("vtkExternalDataObject"));
  CHECK(!mesh->IsDataType("test.lines"));
  CHECK(!mesh->IsA("test.mesh"));
  CHECK(std::strcmp(mesh->GetDataTypeName(), "test.mesh") == 0);
  vtkSmartPointer<vtkDataObject> made = vtkSmartPointer<vtkDataObject>::Take(mesh->NewInstance());
  CHECK(made->IsDataType("test.mesh"));
  vtkNew<vtkTestExternalTyped> deep;
  deep->DeepCopy(mesh);
  CHECK(deep->IsDataType("test.mesh"));

  // The executive accepts an input of the required type and the output the filter
  // made, though neither type is a C++ class.
  vtkNew<vtkTrivialProducer> producer;
  producer->SetOutput(mesh);
  vtkNew<vtkTestMeshFilter> filter;
  filter->SetInputConnection(producer->GetOutputPort());
  vtkNew<vtkTest::ErrorObserver> errors;
  filter->AddObserver(vtkCommand::ErrorEvent, errors);
  filter->GetExecutive()->AddObserver(vtkCommand::ErrorEvent, errors);
  filter->Update();
  CHECK(!errors->GetError());
  vtkDataObject* output = filter->GetOutputDataObject(0);
  CHECK(output != nullptr && output->IsDataType("test.mesh"));

  // It rejects an input of another type of the same C++ class, and names that type.
  vtkNew<vtkTestExternalTyped> lines;
  lines->TypeName = "test.lines";
  producer->SetOutput(lines);
  filter->Update();
  CHECK(errors->GetError());
  CHECK(errors->GetErrorMessage().find("is of type test.lines") != std::string::npos);

  // A filter that keeps its input's type makes a new output when the type changes,
  // though the C++ class does not.
  producer->SetOutput(mesh);
  vtkNew<vtkPassThrough> pass;
  pass->SetInputConnection(producer->GetOutputPort());
  pass->Update();
  vtkSmartPointer<vtkDataObject> first = pass->GetOutputDataObject(0);
  CHECK(first != nullptr && first->IsDataType("test.mesh"));
  producer->SetOutput(lines);
  pass->Update();
  vtkDataObject* second = pass->GetOutputDataObject(0);
  CHECK(second != first.Get());
  CHECK(second->IsDataType("test.lines") && !second->IsDataType("test.mesh"));

  // The type survives a filter that makes its output with NewInstance(): the next
  // filter checks it before the ShallowCopy() that would set it.
  producer->SetOutput(mesh);
  vtkNew<vtkTestMeshFilter> after;
  after->SetInputConnection(pass->GetOutputPort());
  vtkNew<vtkTest::ErrorObserver> chainErrors;
  after->AddObserver(vtkCommand::ErrorEvent, chainErrors);
  after->GetExecutive()->AddObserver(vtkCommand::ErrorEvent, chainErrors);
  after->Update();
  CHECK(!chainErrors->GetError());
  CHECK(after->GetOutputDataObject(0)->IsDataType("test.mesh"));
  return true;
}
}

int TestExternalDataObject(int, char*[])
{
  const bool passed =
    TestTypes() && TestDescribe() && TestMerge() && TestPipeline() && TestDataTypes();
  return passed ? EXIT_SUCCESS : EXIT_FAILURE;
}
