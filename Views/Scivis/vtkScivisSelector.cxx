// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "vtkScivisSelector.h"

#include "vtkCommand.h"
#include "vtkDataObject.h"
#include "vtkDoubleArray.h"
#include "vtkHardwareSelector.h"
#include "vtkIntArray.h"
#include "vtkObjectFactory.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkScivisDataRepresentation.h"
#include "vtkScivisView.h"
#include "vtkSelection.h"
#include "vtkSelectionNode.h"

#include <algorithm>
#include <vector>

VTK_ABI_NAMESPACE_BEGIN
vtkStandardNewMacro(vtkScivisSelector);

//------------------------------------------------------------------------------
vtkScivisSelector::vtkScivisSelector()
{
  this->Mode = SURFACE;
  this->FieldAssociation = vtkDataObject::FIELD_ASSOCIATION_CELLS;
}

//------------------------------------------------------------------------------
vtkScivisSelector::~vtkScivisSelector() = default;

//------------------------------------------------------------------------------
void vtkScivisSelector::SetView(vtkScivisView* view)
{
  if (this->View == view)
  {
    return;
  }
  this->View = view;
  // The hardware selector picks in a renderer, and the renderer is the view's.
  this->HardwareSelector->SetRenderer(view ? view->GetRenderer() : nullptr);
  this->HardwareSelector->SetFieldAssociation(this->FieldAssociation);
  this->Modified();
}

//------------------------------------------------------------------------------
vtkScivisView* vtkScivisSelector::GetView()
{
  return this->View;
}

//------------------------------------------------------------------------------
void vtkScivisSelector::SetFieldAssociation(int assoc)
{
  if (this->FieldAssociation == assoc)
  {
    return;
  }
  this->FieldAssociation = assoc;
  this->HardwareSelector->SetFieldAssociation(assoc);
  this->Modified();
}

//------------------------------------------------------------------------------
void vtkScivisSelector::SelectCells()
{
  this->SetFieldAssociation(vtkDataObject::FIELD_ASSOCIATION_CELLS);
}

//------------------------------------------------------------------------------
void vtkScivisSelector::SelectPoints()
{
  this->SetFieldAssociation(vtkDataObject::FIELD_ASSOCIATION_POINTS);
}

//------------------------------------------------------------------------------
void vtkScivisSelector::SelectRegion(int x0, int y0, int x1, int y1, bool extend)
{
  if (!this->View)
  {
    return;
  }

  // Select from what the view shows: before its first render nothing is shown.
  if (this->View->GetRenderWindow()->GetNeverRendered())
  {
    this->View->Render();
  }

  // Normalize and clamp in signed arithmetic.  The interactor reports positions
  // outside the window as negative numbers, and those must not be allowed to
  // reach the unsigned display coordinates the selectors work in.
  int minX = std::min(x0, x1);
  int maxX = std::max(x0, x1);
  int minY = std::min(y0, y1);
  int maxY = std::max(y0, y1);

  // A click selects nothing at all unless the region is given some area.
  const int stretch = 2;
  if (minX == maxX && minY == maxY)
  {
    minX -= stretch;
    minY -= stretch;
    maxX += stretch;
    maxY += stretch;
  }

  vtkRenderer* renderer = this->View->GetRenderer();
  const int* size = renderer->GetSize();
  const int limitX = size[0] > 0 ? size[0] - 1 : 0;
  const int limitY = size[1] > 0 ? size[1] - 1 : 0;
  const int region[4] = { std::clamp(minX, 0, limitX), std::clamp(minY, 0, limitY),
    std::clamp(maxX, 0, limitX), std::clamp(maxY, 0, limitY) };

  vtkNew<vtkSelection> selection;
  this->GenerateSelection(region, selection);
  this->Apply(selection, extend);
}

//------------------------------------------------------------------------------
void vtkScivisSelector::Apply(vtkSelection* selection, bool extend)
{
  for (int i = 0; i < this->View->GetNumberOfRepresentations(); ++i)
  {
    // Only a representation with data behind it has anything to select.
    if (auto* rep = vtkScivisDataRepresentation::SafeDownCast(this->View->GetRepresentation(i)))
    {
      rep->Select(this->View, selection, extend);
    }
  }

  this->CurrentSelection = selection;

  // Fired here and nowhere else.  Selection is this object's concern, and the
  // same event on two objects only leaves an observer wondering which to trust.
  this->InvokeEvent(vtkCommand::SelectionChangedEvent, selection);
  this->View->Render();
}

//------------------------------------------------------------------------------
void vtkScivisSelector::SelectPolygon(vtkIntArray* points, bool extend)
{
  if (!this->View)
  {
    return;
  }
  if (!points || points->GetNumberOfComponents() != 2 || points->GetNumberOfTuples() < 3)
  {
    vtkErrorMacro("SelectPolygon takes three or more corners, two components each.");
    return;
  }

  // Select from what the view shows: before its first render nothing is shown.
  if (this->View->GetRenderWindow()->GetNeverRendered())
  {
    this->View->Render();
  }

  vtkRenderer* renderer = this->View->GetRenderer();
  const int* size = renderer->GetSize();
  const int limitX = size[0] > 0 ? size[0] - 1 : 0;
  const int limitY = size[1] > 0 ? size[1] - 1 : 0;
  const vtkIdType n = points->GetNumberOfTuples();
  std::vector<int> polygon(2 * n);
  int box[4] = { limitX, limitY, 0, 0 };
  for (vtkIdType i = 0; i < n; ++i)
  {
    // Clamped to the renderer: a lasso dragged outside the window stays on its edge.
    const int x = std::clamp(points->GetTypedComponent(i, 0), 0, limitX);
    const int y = std::clamp(points->GetTypedComponent(i, 1), 0, limitY);
    polygon[2 * i] = x;
    polygon[2 * i + 1] = y;
    box[0] = std::min(box[0], x);
    box[1] = std::min(box[1], y);
    box[2] = std::max(box[2], x);
    box[3] = std::max(box[3], y);
  }
  vtkNew<vtkSelection> selection;
  if (this->Mode == FRUSTUM)
  {
    vtkWarningMacro("A frustum lasso selects the frustum of the polygon's bounding rectangle.");
    this->GenerateSelection(box, selection);
  }
  else
  {
    unsigned int area[4] = { 0, 0, static_cast<unsigned int>(limitX),
      static_cast<unsigned int>(limitY) };
    this->HardwareSelector->SetArea(area);
    this->HardwareSelector->CaptureBuffers();
    vtkSelection* vsel = this->HardwareSelector->GeneratePolygonSelection(polygon.data(), 2 * n);
    if (vsel)
    {
      selection->ShallowCopy(vsel);
      vsel->Delete();
    }
  }
  this->Apply(selection, extend);
}

//------------------------------------------------------------------------------
void vtkScivisSelector::Clear()
{
  if (!this->View)
  {
    return;
  }

  vtkNew<vtkSelection> empty;
  for (int i = 0; i < this->View->GetNumberOfRepresentations(); ++i)
  {
    if (auto* rep = vtkScivisDataRepresentation::SafeDownCast(this->View->GetRepresentation(i)))
    {
      rep->Select(this->View, empty, false);
    }
  }

  this->CurrentSelection = empty;
  this->InvokeEvent(vtkCommand::SelectionChangedEvent, empty.GetPointer());
  this->View->Render();
}

//------------------------------------------------------------------------------
void vtkScivisSelector::GenerateSelection(const int region[4], vtkSelection* sel)
{
  const unsigned int screenMinX = static_cast<unsigned int>(region[0]);
  const unsigned int screenMinY = static_cast<unsigned int>(region[1]);
  const unsigned int screenMaxX = static_cast<unsigned int>(region[2]);
  const unsigned int screenMaxY = static_cast<unsigned int>(region[3]);

  vtkRenderer* renderer = this->View->GetRenderer();

  if (this->Mode == FRUSTUM)
  {
    double displayRect[4] = { static_cast<double>(screenMinX), static_cast<double>(screenMinY),
      static_cast<double>(screenMaxX), static_cast<double>(screenMaxY) };
    vtkDoubleArray* frustcorners = vtkDoubleArray::New();
    frustcorners->SetNumberOfComponents(4);
    frustcorners->SetNumberOfTuples(8);

    double worldP[4];
    int index = 0;

    // 4 screen corners x 2 depth values (near=0, far=1) = 8 frustum corners
    double corners[4][2] = { { displayRect[0], displayRect[1] }, { displayRect[0], displayRect[3] },
      { displayRect[2], displayRect[1] }, { displayRect[2], displayRect[3] } };
    for (int c = 0; c < 4; ++c)
    {
      for (double z = 0.0; z <= 1.0; z += 1.0)
      {
        renderer->SetDisplayPoint(corners[c][0], corners[c][1], z);
        renderer->DisplayToWorld();
        renderer->GetWorldPoint(worldP);
        frustcorners->SetTuple4(index, worldP[0], worldP[1], worldP[2], worldP[3]);
        index++;
      }
    }

    vtkSelectionNode* node = vtkSelectionNode::New();
    node->SetContentType(vtkSelectionNode::FRUSTUM);
    node->SetFieldType(this->FieldAssociation == vtkDataObject::FIELD_ASSOCIATION_POINTS
        ? vtkSelectionNode::POINT
        : vtkSelectionNode::CELL);
    node->SetSelectionList(frustcorners);
    sel->AddNode(node);
    node->Delete();
    frustcorners->Delete();
  }
  else
  {
    // Surface selection via hardware picking
    unsigned int area[4] = { 0, 0, 0, 0 };
    area[2] = static_cast<unsigned int>(renderer->GetSize()[0] - 1);
    area[3] = static_cast<unsigned int>(renderer->GetSize()[1] - 1);
    this->HardwareSelector->SetArea(area);
    this->HardwareSelector->CaptureBuffers();

    vtkSelection* vsel =
      this->HardwareSelector->GenerateSelection(screenMinX, screenMinY, screenMaxX, screenMaxY);
    if (vsel)
    {
      sel->ShallowCopy(vsel);
      vsel->Delete();
    }
  }
}

//------------------------------------------------------------------------------
void vtkScivisSelector::PrintSelf(ostream& os, vtkIndent indent)
{
  this->Superclass::PrintSelf(os, indent);
  os << indent << "Mode: " << (this->Mode == FRUSTUM ? "Frustum" : "Surface") << "\n";
  os << indent << "FieldAssociation: " << this->FieldAssociation << "\n";
  os << indent << "CurrentSelection: " << this->CurrentSelection << "\n";
  os << indent << "View: " << this->View.GetPointer() << "\n";
}

VTK_ABI_NAMESPACE_END
