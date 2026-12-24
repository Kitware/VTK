// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "vtkVolumeRepresentation.h"

#include "vtkAbstractVolumeMapper.h"
#include "vtkActor.h"
#include "vtkAlgorithmOutput.h"
#include "vtkCellData.h"
#include "vtkColorTransferFunction.h"
#include "vtkCompositeDataIterator.h"
#include "vtkCompositeDataSet.h"
#include "vtkCompositePolyDataMapper.h"
#include "vtkDataArray.h"
#include "vtkDataObjectSummary.h"
#include "vtkDataObjectTree.h"
#include "vtkDataSet.h"
#include "vtkDataSetAttributes.h"
#include "vtkExternalDataObject.h"
#include "vtkExtractSelection.h"
#include "vtkGeometryFilterDispatcher.h"
#include "vtkImageData.h"
#include "vtkInformation.h"
#include "vtkInformationVector.h"
#include "vtkObjectFactory.h"
#include "vtkPiecewiseFunction.h"
#include "vtkPointData.h"
#include "vtkProperty.h"
#include "vtkRectilinearGrid.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkScalarsToColors.h"
#include "vtkScivisView.h"
#include "vtkSelection.h"
#include "vtkSelectionNode.h"
#include "vtkSignedCharArray.h"
#include "vtkSmartVolumeMapper.h"
#include "vtkStringFormatter.h"
#include "vtkUnsignedCharArray.h"
#include "vtkVolume.h"
#include "vtkVolumeProperty.h"

#include <algorithm>
#include <cstring>

VTK_ABI_NAMESPACE_BEGIN
vtkStandardNewMacro(vtkVolumeRepresentation);

namespace
{

// vtkAbstractMapper::GetScalars() reports where it found the scalars as 0 for
// points, 1 for cells and 2 for field data.
int AssociationForCellFlag(int cellFlag)
{
  switch (cellFlag)
  {
    case 1:
      return vtkDataObject::FIELD_ASSOCIATION_CELLS;
    case 2:
      return vtkDataObject::FIELD_ASSOCIATION_NONE;
    default:
      return vtkDataObject::FIELD_ASSOCIATION_POINTS;
  }
}

//------------------------------------------------------------------------------
bool SelectsPoints(vtkSelection* selection)
{
  for (unsigned int i = 0; i < selection->GetNumberOfNodes(); ++i)
  {
    if (selection->GetNode(i)->GetFieldType() == vtkSelectionNode::POINT)
    {
      return true;
    }
  }
  return false;
}

//------------------------------------------------------------------------------
bool IsStructured(vtkDataObject* data)
{
  auto structured = [](vtkDataObject* leaf)
  { return vtkImageData::SafeDownCast(leaf) || vtkRectilinearGrid::SafeDownCast(leaf); };
  auto* tree = vtkDataObjectTree::SafeDownCast(data);
  if (!tree)
  {
    return structured(data);
  }
  auto it = vtk::TakeSmartPointer(tree->NewIterator());
  for (it->InitTraversal(); !it->IsDoneWithTraversal(); it->GoToNextItem())
  {
    if (!structured(it->GetCurrentDataObject()))
    {
      return false;
    }
  }
  return true;
}

//------------------------------------------------------------------------------
// A shallow copy of a dataset vtkExtractSelection marked with PreserveTopology,
// its unselected cells hidden; null if none is selected.
vtkSmartPointer<vtkDataSet> HideUnselectedCells(vtkDataSet* marked)
{
  auto* inside =
    vtkSignedCharArray::SafeDownCast(marked->GetCellData()->GetArray("vtkInsidedness"));
  if (!inside)
  {
    return nullptr;
  }
  vtkUnsignedCharArray* oldGhosts = marked->GetCellGhostArray();
  const vtkIdType numberOfCells = inside->GetNumberOfTuples();
  vtkNew<vtkUnsignedCharArray> ghosts;
  ghosts->SetName(vtkDataSetAttributes::GhostArrayName());
  ghosts->SetNumberOfTuples(numberOfCells);
  bool any = false;
  for (vtkIdType i = 0; i < numberOfCells; ++i)
  {
    unsigned char ghost = oldGhosts ? oldGhosts->GetValue(i) : 0;
    if (inside->GetValue(i) > 0)
    {
      any = true;
    }
    else
    {
      ghost |= vtkDataSetAttributes::HIDDENCELL;
    }
    ghosts->SetValue(i, ghost);
  }
  if (!any)
  {
    return nullptr;
  }
  auto shown = vtk::TakeSmartPointer(marked->NewInstance());
  shown->ShallowCopy(marked);
  shown->GetCellData()->RemoveArray("vtkInsidedness");
  shown->GetCellData()->AddArray(ghosts);
  return shown;
}

//------------------------------------------------------------------------------
// The same for a dataset or a tree of them; false if nothing is selected.
bool HideUnselectedCells(vtkDataObject* marked, vtkSmartPointer<vtkDataObject>& shown)
{
  if (auto* dataSet = vtkDataSet::SafeDownCast(marked))
  {
    shown = HideUnselectedCells(dataSet);
    return shown != nullptr;
  }
  auto* tree = vtkDataObjectTree::SafeDownCast(marked);
  if (!tree)
  {
    return false;
  }
  auto copy = vtk::TakeSmartPointer(tree->NewInstance());
  copy->CopyStructure(tree);
  bool any = false;
  auto it = vtk::TakeSmartPointer(tree->NewIterator());
  for (it->InitTraversal(); !it->IsDoneWithTraversal(); it->GoToNextItem())
  {
    if (auto* leaf = vtkDataSet::SafeDownCast(it->GetCurrentDataObject()))
    {
      if (auto leafShown = HideUnselectedCells(leaf))
      {
        copy->SetDataSet(it, leafShown);
        any = true;
      }
    }
  }
  shown = copy;
  return any;
}

}

//------------------------------------------------------------------------------
vtkVolumeRepresentation::vtkVolumeRepresentation()
{
  this->SetNumberOfInputPorts(1);

  this->DefaultTransferFunctionsCreated = false;
  this->UserSetColorTransferFunction = false;
  this->UserSetScalarOpacity = false;

  this->VolumeProperty->SetInterpolationTypeToLinear();
  this->VolumeProperty->ShadeOn();
  this->VolumeProperty->SetAmbient(0.2);
  this->VolumeProperty->SetDiffuse(0.7);
  this->VolumeProperty->SetSpecular(0.2);
  this->VolumeProperty->SetSpecularPower(10.0);
  this->Volume->SetMapper(this->VolumeMapper);
  this->Volume->SetProperty(this->VolumeProperty);

  // The clipping planes belong to the contract, which owns the collection; the
  // mapper follows it from here on, and the highlight with it.
  this->VolumeMapper->SetClippingPlanes(this->GetClippingPlanes());

  // The selection's highlight: the outer surface of what is selected, as the surface
  // representation draws its own (red wireframe, or points).
  this->SelectionGeometryFilter->UseOutlineOff();
  this->SelectionMapper->ScalarVisibilityOff();
  this->SelectionMapper->SetClippingPlanes(this->GetClippingPlanes());
  this->SelectionActor->SetMapper(this->SelectionMapper);
  this->SelectionActor->GetProperty()->SetColor(1.0, 0.0, 0.0);
  this->SelectionActor->GetProperty()->SetLineWidth(2.0);
  this->SelectionActor->GetProperty()->SetPointSize(8.0);
  this->SelectionActor->GetProperty()->SetRenderPointsAsSpheres(true);
  this->SelectionActor->GetProperty()->SetRepresentationToWireframe();
  this->SelectionActor->GetProperty()->LightingOff();
  this->SelectionActor->SetVisibility(false);
  this->SelectionActor->SetPickable(false);
}

//------------------------------------------------------------------------------
vtkVolumeRepresentation::~vtkVolumeRepresentation() = default;

//------------------------------------------------------------------------------
int vtkVolumeRepresentation::RequestData(vtkInformation* vtkNotUsed(request),
  vtkInformationVector** vtkNotUsed(inputVector), vtkInformationVector* vtkNotUsed(outputVector))
{
  vtkAlgorithmOutput* inputPort = this->GetInternalOutputPort();
  if (inputPort)
  {
    // Without a delegate an external input leaves nothing to draw with, and the
    // volume is not rendered: its mapper would report the missing dataset each time.
    const bool visible = this->GetVisibility();
    this->Drawable = this->MapperDelegate || !this->GetInputExternalData();
    this->WantedVisibility = visible;
    this->Volume->SetVisibility(visible && this->Drawable);

    if (this->MapperDelegate)
    {
      this->MapperDelegate->SetInputConnection(inputPort);
    }

    // The generated transfer functions span the array being rendered, so they
    // are built for the first one and rebuilt when it changes.
    std::string rendered;
    if (this->GetInputExternalData())
    {
      // Only a delegate draws it; the built-in mapper takes datasets.
      this->VolumeMapper->RemoveAllInputConnections(0);
      rendered = this->ApplyExternalColorArray();
    }
    else
    {
      this->VolumeMapper->SetInputConnection(inputPort);
      rendered = this->ApplyColorArray();
      if (vtkAbstractVolumeMapper* delegate = this->MapperDelegate)
      {
        // The delegate draws what the built-in mapper would have.
        delegate->SetScalarMode(this->VolumeMapper->GetScalarMode());
        if (this->VolumeMapper->GetArrayAccessMode() == VTK_GET_ARRAY_BY_NAME)
        {
          delegate->SelectScalarArray(this->VolumeMapper->GetArrayName());
        }
        else
        {
          delegate->SelectScalarArray(this->VolumeMapper->GetArrayId());
        }
      }
    }
    if (!this->DefaultTransferFunctionsCreated || rendered != this->RenderedColorArray)
    {
      this->RenderedColorArray = rendered;
      this->CreateDefaultTransferFunctions();
      this->DefaultTransferFunctionsCreated = true;
    }

    // The highlight is made from the input, which may have changed.
    if (this->CurrentSelection)
    {
      this->UpdateSelectionGeometry(this->CurrentSelection);
    }
  }
  return 1;
}

//------------------------------------------------------------------------------
void vtkVolumeRepresentation::CreateDefaultTransferFunctions()
{
  // Determine the scalar range from the input data, preferring point scalars
  // but falling back to cell scalars.
  // Over the array being rendered, as the mapper resolves it, and over the
  // component or magnitude it maps.
  double range[2] = { 0.0, 1.0 };
  int fieldAssoc = vtkDataObject::FIELD_ASSOCIATION_POINTS;
  if (vtkExternalDataObject* external = this->GetInputExternalData())
  {
    std::string name;
    int components = 1;
    if (this->GetExternalRenderedArray(name, fieldAssoc, components))
    {
      const int component = components == 1 ? 0 : this->ColorArrayComponent;
      double found[2];
      if (external->ComputeRange(name.c_str(), fieldAssoc, component, found))
      {
        range[0] = found[0];
        range[1] = found[1];
      }
    }
  }
  else if (vtkDataArray* scalars = this->GetRenderedScalars(fieldAssoc))
  {
    int component = 0;
    if (scalars->GetNumberOfComponents() == 3)
    {
      component = this->ColorArrayComponent < 0 ? -1 : std::min(this->ColorArrayComponent, 2);
    }
    scalars->GetRange(range, component);
  }

  double lo = range[0];
  double hi = range[1];
  if (lo == hi)
  {
    lo -= 0.5;
    hi += 0.5;
  }
  double span = hi - lo;

  // Color: cool-to-warm diverging colormap.
  if (!this->UserSetColorTransferFunction)
  {
    vtkNew<vtkColorTransferFunction> ctf;
    ctf->AddRGBPoint(lo, 0.23, 0.30, 0.75);
    ctf->AddRGBPoint(lo + 0.25 * span, 0.0, 0.82, 0.77);
    ctf->AddRGBPoint(lo + 0.50 * span, 0.87, 0.87, 0.87);
    ctf->AddRGBPoint(lo + 0.75 * span, 0.99, 0.57, 0.05);
    ctf->AddRGBPoint(hi, 0.71, 0.02, 0.15);
    this->VolumeProperty->SetColor(ctf);
  }

  // Opacity: S-curve ramp keeping low values mostly transparent.
  if (!this->UserSetScalarOpacity)
  {
    vtkNew<vtkPiecewiseFunction> pf;
    pf->AddPoint(lo, 0.0);
    pf->AddPoint(lo + 0.15 * span, 0.001);
    pf->AddPoint(lo + 0.30 * span, 0.05);
    pf->AddPoint(lo + 0.50 * span, 0.15);
    pf->AddPoint(lo + 0.70 * span, 0.4);
    pf->AddPoint(lo + 0.85 * span, 0.7);
    pf->AddPoint(hi, 0.9);
    this->VolumeProperty->SetScalarOpacity(pf);
  }
}

//------------------------------------------------------------------------------
bool vtkVolumeRepresentation::CanRenderIn(vtkRenderWindow* window)
{
  // The volume mapper is OpenGL's; a window on another backend has nothing it
  // could draw with, and the OpenGL mapper would make calls without a context.
  const char* backend = window ? window->GetRenderingBackend() : nullptr;
  return backend && strcmp(backend, "OpenGL2") == 0;
}

//------------------------------------------------------------------------------
vtkActor* vtkVolumeRepresentation::GetSelectionActor()
{
  return this->SelectionActor;
}

//------------------------------------------------------------------------------
vtkSelection* vtkVolumeRepresentation::ConvertSelection(
  vtkScivisView* vtkNotUsed(view), vtkSelection* selection)
{
  // What applies to the volume: a frustum, or a selection in the input's ids; a
  // hardware pick names the prop it hit, never this volume (it is not drawn into the
  // id buffers), so nodes naming a prop are another representation's.
  vtkSelection* filtered = vtkSelection::New();
  if (selection)
  {
    for (unsigned int i = 0; i < selection->GetNumberOfNodes(); ++i)
    {
      vtkSelectionNode* node = selection->GetNode(i);
      if (!node->GetProperties()->Has(vtkSelectionNode::PROP()))
      {
        filtered->AddNode(node);
      }
    }
  }
  return filtered;
}

//------------------------------------------------------------------------------
void vtkVolumeRepresentation::UpdateSelection(vtkSelection* selection, bool extend)
{
  vtkNew<vtkSelection> combined;
  if (extend && this->CurrentSelection)
  {
    // Keep incoming nodes independent of the caller when merging their ID lists.
    combined->DeepCopy(selection);
    for (unsigned int i = 0; i < this->CurrentSelection->GetNumberOfNodes(); ++i)
    {
      vtkSelectionNode* node = this->CurrentSelection->GetNode(i);
      if (node->GetContentType() == vtkSelectionNode::FRUSTUM)
      {
        // Each frustum has its own eight corners. Keep it as a separate node.
        combined->AddNode(node);
      }
      else
      {
        combined->Union(node);
      }
    }
    selection = combined;
  }
  if (selection->GetNumberOfNodes() > 0)
  {
    this->SelectionActor->GetProperty()->SetRepresentation(
      SelectsPoints(selection) ? VTK_POINTS : VTK_WIREFRAME);
  }
  this->UpdateSelectionGeometry(selection);
  this->Superclass::UpdateSelection(selection, false);
}

//------------------------------------------------------------------------------
void vtkVolumeRepresentation::UpdateSelectionGeometry(vtkSelection* selection)
{
  auto show = [this](bool any)
  {
    this->HasSelectionGeometry = any;
    this->SelectionActor->SetVisibility(any && this->GetVisibility());
  };
  if (selection->GetNumberOfNodes() == 0)
  {
    show(false);
    return;
  }
  vtkAlgorithmOutput* inputPort = this->GetInternalOutputPort();
  vtkDataObject* input =
    inputPort ? inputPort->GetProducer()->GetOutputDataObject(inputPort->GetIndex()) : nullptr;
  if (!input || !(vtkDataSet::SafeDownCast(input) || vtkCompositeDataSet::SafeDownCast(input)))
  {
    show(false);
    return;
  }
  // The selected cells of a structured input can be most of a large volume, and
  // extracting them makes an unstructured grid many times its size.  Their outer
  // surface needs no more than the other cells hidden.
  const bool hideOthers = !SelectsPoints(selection) && IsStructured(input);
  this->SelectionExtractor->SetPreserveTopology(hideOthers);
  this->SelectionExtractor->SetInputConnection(0, inputPort);
  if (this->SelectionExtractor->GetInputDataObject(1, 0) != selection)
  {
    this->SelectionExtractor->SetInputData(1, selection);
  }
  // Asked for once the inputs are set: it makes the output object if there is none.
  const vtkMTimeType lastExtracted = this->SelectionExtractor->GetOutputDataObject(0)->GetMTime();
  this->SelectionExtractor->Update();
  vtkDataObject* extracted = this->SelectionExtractor->GetOutputDataObject(0);
  if (extracted && extracted->GetMTime() == lastExtracted)
  {
    // Neither the input nor the selection changed.
    return;
  }
  if (hideOthers)
  {
    vtkSmartPointer<vtkDataObject> shown;
    if (!HideUnselectedCells(extracted, shown))
    {
      show(false);
      return;
    }
    this->SelectionGeometryFilter->SetInputDataObject(shown);
    this->SelectionGeometryFilter->Update();
    this->SelectionMapper->SetInputDataObject(
      this->SelectionGeometryFilter->GetOutputDataObject(0));
    show(true);
    return;
  }
  vtkIdType count = 0;
  if (auto* ds = vtkDataSet::SafeDownCast(extracted))
  {
    count = ds->GetNumberOfPoints();
  }
  else if (auto* cds = vtkCompositeDataSet::SafeDownCast(extracted))
  {
    vtkCompositeDataIterator* it = cds->NewIterator();
    for (it->InitTraversal(); !it->IsDoneWithTraversal(); it->GoToNextItem())
    {
      if (auto* leaf = vtkDataSet::SafeDownCast(it->GetCurrentDataObject()))
      {
        count += leaf->GetNumberOfPoints();
      }
    }
    it->Delete();
  }
  if (count == 0)
  {
    show(false);
    return;
  }
  this->SelectionGeometryFilter->SetInputConnection(this->SelectionExtractor->GetOutputPort());
  this->SelectionGeometryFilter->Update();
  this->SelectionMapper->SetInputDataObject(this->SelectionGeometryFilter->GetOutputDataObject(0));
  show(true);
}

//------------------------------------------------------------------------------
bool vtkVolumeRepresentation::AddToView(vtkScivisView* view)
{
  if (!view)
  {
    return false;
  }
  // A delegate draws on the backends it supports.
  if (!this->MapperDelegate && !vtkVolumeRepresentation::CanRenderIn(view->GetRenderWindow()))
  {
    const char* backend = view->GetRenderWindow()->GetRenderingBackend();
    vtkErrorMacro("Volume rendering is not available on the "
      << (backend && *backend ? backend : "current") << " rendering backend.");
    return false;
  }
  view->GetRenderer()->AddVolume(this->Volume);
  view->GetRenderer()->AddActor(this->SelectionActor);
  return true;
}

//------------------------------------------------------------------------------
bool vtkVolumeRepresentation::RemoveFromView(vtkScivisView* view)
{
  if (!view)
  {
    return false;
  }
  view->GetRenderer()->RemoveVolume(this->Volume);
  view->GetRenderer()->RemoveActor(this->SelectionActor);
  return true;
}

//------------------------------------------------------------------------------
vtkMTimeType vtkVolumeRepresentation::GetMTime()
{
  vtkMTimeType mTime = this->Superclass::GetMTime();
  mTime = std::max(mTime, this->VolumeMapper->GetMTime());
  if (this->MapperDelegate)
  {
    mTime = std::max(mTime, this->MapperDelegate->GetMTime());
  }
  // vtkVolume::GetMTime() already accounts for the volume property, which in
  // turn accounts for the transfer functions.
  mTime = std::max(mTime, this->Volume->GetMTime());
  return mTime;
}

//------------------------------------------------------------------------------
void vtkVolumeRepresentation::SetColorTransferFunction(vtkColorTransferFunction* ctf)
{
  // Record the user's intent even when the function is unchanged, so a default
  // one is never generated over it.
  this->UserSetColorTransferFunction = true;
  if (this->GetColorTransferFunction() == ctf)
  {
    return;
  }
  this->VolumeProperty->SetColor(ctf);
  this->Modified();
}

//------------------------------------------------------------------------------
vtkColorTransferFunction* vtkVolumeRepresentation::GetColorTransferFunction()
{
  return this->VolumeProperty->GetRGBTransferFunction();
}

//------------------------------------------------------------------------------
void vtkVolumeRepresentation::SetScalarOpacity(vtkPiecewiseFunction* pf)
{
  // Record the user's intent even when the function is unchanged, so a default
  // one is never generated over it.
  this->UserSetScalarOpacity = true;
  if (this->GetScalarOpacity() == pf)
  {
    return;
  }
  this->VolumeProperty->SetScalarOpacity(pf);
  this->Modified();
}

//------------------------------------------------------------------------------
vtkPiecewiseFunction* vtkVolumeRepresentation::GetScalarOpacity()
{
  return this->VolumeProperty->GetScalarOpacity();
}

//------------------------------------------------------------------------------
void vtkVolumeRepresentation::ResetColorTransferFunction()
{
  // CreateDefaultTransferFunctions() rebuilds only the functions that are not
  // the user's, so the opacity is left alone whether or not it was set.
  this->UserSetColorTransferFunction = false;
  this->CreateDefaultTransferFunctions();
  this->Modified();
}

//------------------------------------------------------------------------------
void vtkVolumeRepresentation::ResetScalarOpacity()
{
  this->UserSetScalarOpacity = false;
  this->CreateDefaultTransferFunctions();
  this->Modified();
}

//------------------------------------------------------------------------------
void vtkVolumeRepresentation::ResetTransferFunctions()
{
  this->UserSetColorTransferFunction = false;
  this->UserSetScalarOpacity = false;
  this->CreateDefaultTransferFunctions();
  this->Modified();
}

//------------------------------------------------------------------------------
void vtkVolumeRepresentation::SetScalarOpacityUnitDistance(double distance)
{
  if (this->GetScalarOpacityUnitDistance() == distance)
  {
    return;
  }
  this->VolumeProperty->SetScalarOpacityUnitDistance(distance);
  this->Modified();
}

//------------------------------------------------------------------------------
double vtkVolumeRepresentation::GetScalarOpacityUnitDistance()
{
  return this->VolumeProperty->GetScalarOpacityUnitDistance();
}

//------------------------------------------------------------------------------
void vtkVolumeRepresentation::SetShade(bool val)
{
  if (this->GetShade() == val)
  {
    return;
  }
  this->VolumeProperty->SetShade(val ? 1 : 0);
  this->Modified();
}

//------------------------------------------------------------------------------
bool vtkVolumeRepresentation::GetShade()
{
  return this->VolumeProperty->GetShade() != 0;
}

//------------------------------------------------------------------------------
void vtkVolumeRepresentation::SetVisibility(bool val)
{
  if (this->GetVisibility() == val)
  {
    return;
  }
  this->WantedVisibility = val;
  this->Volume->SetVisibility(val && this->Drawable);
  this->SelectionActor->SetVisibility(val && this->HasSelectionGeometry);
  this->Modified();
}

//------------------------------------------------------------------------------
bool vtkVolumeRepresentation::GetVisibility()
{
  return this->Drawable ? this->Volume->GetVisibility() != 0 : this->WantedVisibility;
}

//------------------------------------------------------------------------------
vtkVolume* vtkVolumeRepresentation::GetVolume()
{
  return this->Volume;
}

//------------------------------------------------------------------------------
vtkDataSet* vtkVolumeRepresentation::GetInputDataSet()
{
  if (this->GetNumberOfInputConnections(0) < 1)
  {
    return nullptr;
  }

  // Bring the input up to date rather than this representation: this is also
  // reached from RequestData(), where updating ourselves would be re-entrant.
  this->GetInputAlgorithm(0, 0)->Update();
  return vtkDataSet::SafeDownCast(this->GetInputDataObject(0, 0));
}

//------------------------------------------------------------------------------
vtkDataArray* vtkVolumeRepresentation::GetRenderedScalars(int& fieldAssoc)
{
  vtkDataSet* dataset = this->GetInputDataSet();
  if (!dataset)
  {
    return nullptr;
  }

  // Ask the same question the mapper asks, rather than reproducing its answer:
  // in the default mode this settles on the active point scalars, or the
  // active cell scalars when there are none.
  int cellFlag = 0;
  vtkDataArray* scalars = vtkAbstractMapper::GetScalars(dataset,
    this->VolumeMapper->GetScalarMode(), this->VolumeMapper->GetArrayAccessMode(),
    this->VolumeMapper->GetArrayId(), this->VolumeMapper->GetArrayName(), cellFlag);
  fieldAssoc = ::AssociationForCellFlag(cellFlag);
  return scalars;
}

//------------------------------------------------------------------------------
const char* vtkVolumeRepresentation::GetRenderedArrayName()
{
  // Updating is what resolves the color array properties onto the mapper.
  if (this->GetNumberOfInputConnections(0) > 0)
  {
    this->Update();
  }
  if (this->GetInputExternalData())
  {
    return this->ExternalRenderedArray.empty() ? nullptr : this->ExternalRenderedArray.c_str();
  }
  int fieldAssoc = vtkDataObject::FIELD_ASSOCIATION_POINTS;
  vtkDataArray* scalars = this->GetRenderedScalars(fieldAssoc);
  return scalars ? scalars->GetName() : nullptr;
}

//------------------------------------------------------------------------------
int vtkVolumeRepresentation::GetRenderedFieldAssociation()
{
  if (this->GetNumberOfInputConnections(0) > 0)
  {
    this->Update();
  }
  int fieldAssoc = vtkDataObject::FIELD_ASSOCIATION_POINTS;
  if (this->GetInputExternalData())
  {
    std::string name;
    int components = 1;
    this->GetExternalRenderedArray(name, fieldAssoc, components);
    return fieldAssoc;
  }
  this->GetRenderedScalars(fieldAssoc);
  return fieldAssoc;
}

//------------------------------------------------------------------------------
void vtkVolumeRepresentation::ColorByPointArray(const char* arrayName)
{
  this->SetColorArrayName(arrayName);
  this->SetColorArrayAssociationToPoints();
  this->SetColorArrayComponent(-1);
}

//------------------------------------------------------------------------------
void vtkVolumeRepresentation::ColorByCellArray(const char* arrayName)
{
  this->SetColorArrayName(arrayName);
  this->SetColorArrayAssociationToCells();
  this->SetColorArrayComponent(-1);
}

//------------------------------------------------------------------------------
std::string vtkVolumeRepresentation::ApplyColorArray()
{
  using vtkDO = vtkDataObject;
  const char* name = this->ColorArrayName;
  vtkDataSet* dataset = this->GetInputDataSet();
  int scalarMode = VTK_SCALAR_MODE_DEFAULT;
  std::string missing;
  if (name && name[0] != '\0' && dataset)
  {
    const int association = this->ColorArrayAssociation;
    if ((association == vtkDO::FIELD_ASSOCIATION_POINTS ||
          association == vtkDO::FIELD_ASSOCIATION_POINTS_THEN_CELLS) &&
      dataset->GetPointData()->GetAbstractArray(name))
    {
      scalarMode = VTK_SCALAR_MODE_USE_POINT_FIELD_DATA;
    }
    else if ((association == vtkDO::FIELD_ASSOCIATION_CELLS ||
               association == vtkDO::FIELD_ASSOCIATION_POINTS_THEN_CELLS) &&
      dataset->GetCellData()->GetAbstractArray(name))
    {
      scalarMode = VTK_SCALAR_MODE_USE_CELL_FIELD_DATA;
    }
    else if (dataset->GetNumberOfPoints() > 0 || dataset->GetNumberOfCells() > 0)
    {
      missing = name;
    }
  }
  if (missing.empty())
  {
    this->MissingColorArray.clear();
  }
  else if (missing != this->MissingColorArray)
  {
    this->MissingColorArray = missing;
    if (this->ColorArrayAssociation == vtkDO::FIELD_ASSOCIATION_NONE)
    {
      vtkWarningMacro("A volume cannot color by field data ('"
        << name << "'); drawing the data's active scalars.");
    }
    else
    {
      vtkWarningMacro("Cannot color by '" << name << "': the data has no such array where "
                                          << "ColorArrayAssociation looks.  Drawing the data's "
                                          << "active scalars until it does.");
    }
  }

  if (scalarMode == VTK_SCALAR_MODE_DEFAULT)
  {
    this->VolumeMapper->SetScalarModeToDefault();
    if (this->VolumeMapper->GetArrayAccessMode() != VTK_GET_ARRAY_BY_ID ||
      this->VolumeMapper->GetArrayId() != -1)
    {
      this->VolumeMapper->SelectScalarArray(-1);
    }
  }
  else
  {
    this->VolumeMapper->SetScalarMode(scalarMode);
    const char* current = this->VolumeMapper->GetArrayName();
    if (this->VolumeMapper->GetArrayAccessMode() != VTK_GET_ARRAY_BY_NAME || !current ||
      strcmp(current, name) != 0)
    {
      this->VolumeMapper->SelectScalarArray(name);
    }
  }

  // The mapper selects a component, or the magnitude, of three-component data.
  int fieldAssoc = vtkDO::FIELD_ASSOCIATION_POINTS;
  vtkDataArray* scalars = this->GetRenderedScalars(fieldAssoc);
  if (scalars && scalars->GetNumberOfComponents() == 3)
  {
    if (this->ColorArrayComponent < 0)
    {
      this->VolumeMapper->SetVectorMode(vtkSmartVolumeMapper::MAGNITUDE);
    }
    else
    {
      this->VolumeMapper->SetVectorMode(vtkSmartVolumeMapper::COMPONENT);
      this->VolumeMapper->SetVectorComponent(std::min(this->ColorArrayComponent, 2));
    }
  }
  else
  {
    this->VolumeMapper->SetVectorMode(vtkSmartVolumeMapper::DISABLED);
  }

  if (!scalars)
  {
    return std::string();
  }
  return vtk::to_string(fieldAssoc) + ":" + (scalars->GetName() ? scalars->GetName() : "") + ":" +
    vtk::to_string(this->VolumeMapper->GetVectorMode()) + ":" +
    vtk::to_string(this->VolumeMapper->GetVectorComponent());
}

//------------------------------------------------------------------------------
bool vtkVolumeRepresentation::GetDataRange(
  const char* arrayName, int fieldAssoc, double range[2], int component)
{
  if (!arrayName || arrayName[0] == '\0')
  {
    return false;
  }

  if (vtkExternalDataObject* external = this->GetInputExternalData())
  {
    return external->ComputeRange(arrayName, fieldAssoc, component, range);
  }

  vtkDataSet* dataset = this->GetInputDataSet();
  if (!dataset)
  {
    return false;
  }

  vtkFieldData* attributes = nullptr;
  switch (fieldAssoc)
  {
    case vtkDataObject::FIELD_ASSOCIATION_POINTS:
      attributes = dataset->GetPointData();
      break;
    case vtkDataObject::FIELD_ASSOCIATION_CELLS:
      attributes = dataset->GetCellData();
      break;
    case vtkDataObject::FIELD_ASSOCIATION_NONE:
      attributes = dataset->GetFieldData();
      break;
    default:
      return false;
  }

  vtkDataArray* array = attributes->GetArray(arrayName);
  if (!array || component >= array->GetNumberOfComponents())
  {
    // vtkDataArray::GetRange() leaves the range untouched for a component the
    // array does not have, so asking would tell us nothing.
    return false;
  }

  array->GetRange(range, component);
  return true;
}

//------------------------------------------------------------------------------
bool vtkVolumeRepresentation::GetBounds(double bounds[6])
{
  if (vtkExternalDataObject* external = this->GetInputExternalData())
  {
    // The data's own account of where it is: the delegate may not know until it
    // first draws.
    vtkNew<vtkDataObjectSummary> summary;
    if (!external->Describe(summary) || !summary->HasBounds())
    {
      return false;
    }
    summary->GetBounds(bounds);
    return bounds[0] <= bounds[1];
  }
  if (!this->GetInputDataSet())
  {
    return false;
  }

  // The volume's bounds rather than the data's, so that a volume that has been
  // positioned or transformed reports where it is drawn -- which is what the
  // surface representation reports through its actor.
  const double* volumeBounds = this->Volume->GetBounds();
  if (!volumeBounds || volumeBounds[0] > volumeBounds[1])
  {
    return false;
  }
  std::copy(volumeBounds, volumeBounds + 6, bounds);
  return true;
}

//------------------------------------------------------------------------------
void vtkVolumeRepresentation::SetColorMap(vtkScalarsToColors* map)
{
  if (auto* ctf = vtkColorTransferFunction::SafeDownCast(map))
  {
    this->SetColorTransferFunction(ctf);
    return;
  }
  // Anything else cannot color a volume.  This is ignored rather than refused
  // because a view offers the same map to everything drawing an array, and a
  // volume turning one down is the expected answer rather than a mistake.
}

//------------------------------------------------------------------------------
vtkScalarsToColors* vtkVolumeRepresentation::GetColorMap()
{
  // Reporting the color transfer function is what gets a scalar bar labelled
  // with the colors actually on screen.
  return this->GetColorTransferFunction();
}

//------------------------------------------------------------------------------
vtkVolumeProperty* vtkVolumeRepresentation::GetVolumeProperty()
{
  return this->VolumeProperty;
}

//------------------------------------------------------------------------------
vtkSmartVolumeMapper* vtkVolumeRepresentation::GetVolumeMapper()
{
  return this->VolumeMapper;
}

//------------------------------------------------------------------------------
void vtkVolumeRepresentation::SetMapperDelegate(vtkAbstractVolumeMapper* mapper)
{
  if (this->MapperDelegate == mapper)
  {
    return;
  }
  if (!mapper)
  {
    for (int i = 0; i < this->Volume->GetNumberOfConsumers(); ++i)
    {
      auto* renderer = vtkRenderer::SafeDownCast(this->Volume->GetConsumer(i));
      if (renderer && !vtkVolumeRepresentation::CanRenderIn(renderer->GetRenderWindow()))
      {
        vtkErrorMacro("Cannot remove the volume mapper delegate while attached to a renderer "
                      "that requires one.");
        return;
      }
    }
  }
  this->MapperDelegate = mapper;
  if (mapper)
  {
    mapper->SetClippingPlanes(this->GetClippingPlanes());
    if (this->VolumeMapper->GetNumberOfInputConnections(0) > 0)
    {
      mapper->SetInputConnection(this->VolumeMapper->GetInputConnection(0, 0));
    }
  }
  this->Volume->SetMapper(
    mapper ? mapper : static_cast<vtkAbstractVolumeMapper*>(this->VolumeMapper.GetPointer()));
  this->Modified();
}

//------------------------------------------------------------------------------
vtkAbstractVolumeMapper* vtkVolumeRepresentation::GetMapperDelegate()
{
  return this->MapperDelegate;
}

//------------------------------------------------------------------------------
vtkExternalDataObject* vtkVolumeRepresentation::GetInputExternalData()
{
  if (this->GetNumberOfInputConnections(0) < 1)
  {
    return nullptr;
  }
  // As GetInputDataSet(): the input brought up to date, not this representation.
  this->GetInputAlgorithm(0, 0)->Update();
  return vtkExternalDataObject::SafeDownCast(this->GetInputDataObject(0, 0));
}

//------------------------------------------------------------------------------
bool vtkVolumeRepresentation::GetExternalRenderedArray(
  std::string& name, int& association, int& components)
{
  vtkExternalDataObject* external = this->GetInputExternalData();
  vtkNew<vtkDataObjectSummary> summary;
  if (!external || !external->Describe(summary) || summary->GetNumberOfArrays() == 0)
  {
    return false;
  }
  using vtkDO = vtkDataObject;
  int index = -1;
  const char* wanted = this->ColorArrayName;
  if (wanted && wanted[0] != '\0')
  {
    const int asked = this->ColorArrayAssociation;
    if (asked == vtkDO::FIELD_ASSOCIATION_POINTS ||
      asked == vtkDO::FIELD_ASSOCIATION_POINTS_THEN_CELLS)
    {
      index = summary->FindArray(wanted, vtkDO::FIELD_ASSOCIATION_POINTS);
    }
    if (index < 0 &&
      (asked == vtkDO::FIELD_ASSOCIATION_CELLS ||
        asked == vtkDO::FIELD_ASSOCIATION_POINTS_THEN_CELLS))
    {
      index = summary->FindArray(wanted, vtkDO::FIELD_ASSOCIATION_CELLS);
    }
  }
  index = std::max(index, 0);
  name = summary->GetArrayName(index);
  association = summary->GetArrayAssociation(index);
  components = summary->GetArrayNumberOfComponents(index);
  return true;
}

//------------------------------------------------------------------------------
std::string vtkVolumeRepresentation::ApplyExternalColorArray()
{
  std::string name;
  int association = vtkDataObject::FIELD_ASSOCIATION_POINTS;
  int components = 1;
  if (!this->GetExternalRenderedArray(name, association, components))
  {
    this->ExternalRenderedArray.clear();
    return std::string();
  }
  const char* wanted = this->ColorArrayName;
  if (wanted && wanted[0] != '\0' && name != wanted)
  {
    if (this->MissingColorArray != wanted)
    {
      this->MissingColorArray = wanted;
      vtkWarningMacro("Cannot color by '" << wanted << "': the data has no such array where "
                                          << "ColorArrayAssociation looks.  Drawing '" << name
                                          << "' until it does.");
    }
  }
  else
  {
    this->MissingColorArray.clear();
  }
  vtkAbstractVolumeMapper* mapper = this->MapperDelegate;
  if (!mapper)
  {
    vtkWarningMacro("The input is a " << this->GetInputDataObject(0, 0)->GetClassName()
                                      << ", which only a mapper delegate can draw.");
    this->ExternalRenderedArray = name;
    return std::string();
  }
  mapper->SetScalarMode(association == vtkDataObject::FIELD_ASSOCIATION_CELLS
      ? VTK_SCALAR_MODE_USE_CELL_FIELD_DATA
      : VTK_SCALAR_MODE_USE_POINT_FIELD_DATA);
  const char* current = mapper->GetArrayName();
  if (mapper->GetArrayAccessMode() != VTK_GET_ARRAY_BY_NAME || !current || name != current)
  {
    mapper->SelectScalarArray(name.c_str());
  }
  this->ExternalRenderedArray = name;
  const int component = components == 1 ? 0 : this->ColorArrayComponent;
  return vtk::to_string(association) + ":" + name + ":" + vtk::to_string(component);
}

//------------------------------------------------------------------------------
void vtkVolumeRepresentation::PrintSelf(ostream& os, vtkIndent indent)
{
  this->Superclass::PrintSelf(os, indent);
  os << indent << "VolumeMapper: " << this->VolumeMapper << "\n";
  os << indent << "MapperDelegate: " << this->MapperDelegate.GetPointer() << "\n";
  os << indent << "Volume: " << this->Volume << "\n";
  os << indent << "VolumeProperty: " << this->VolumeProperty << "\n";
}

VTK_ABI_NAMESPACE_END
