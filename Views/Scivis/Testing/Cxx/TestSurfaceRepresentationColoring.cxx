// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// Exercises how a surface representation reports and switches its coloring:
// the color array properties and how they resolve, going back to a solid
// color, and what blocks nobody has touched report.

#include "ScivisTestUtilities.h"
#include "vtkActor.h"
#include "vtkBlockProperties.h"
#include "vtkCellData.h"
#include "vtkCommand.h"
#include "vtkDataObject.h"
#include "vtkMapper.h"
#include "vtkNew.h"
#include "vtkPartitionedDataSet.h"
#include "vtkPartitionedDataSetCollection.h"
#include "vtkPointData.h"
#include "vtkPointDataToCellData.h"
#include "vtkPolyData.h"
#include "vtkRTAnalyticSource.h"
#include "vtkScalarsToColors.h"
#include "vtkScivisView.h"
#include "vtkSphereSource.h"
#include "vtkSurfaceRepresentation.h"
#include "vtkTestErrorObserver.h"

#include <cstring>

#include <iostream>

namespace
{

// ColorBySolidColor completes the family: it stops coloring by an array without
// disturbing the color to go back to.
int TestColorBySolidColor()
{
  vtkNew<vtkSphereSource> sphere;
  vtkNew<vtkSurfaceRepresentation> surface;
  surface->SetInputConnection(sphere->GetOutputPort());

  surface->SetColor(0.2, 0.4, 0.6);
  surface->ColorByPointArray("Normals");
  const char* rendered = surface->GetRenderedArrayName();
  CHECK(rendered && strcmp(rendered, "Normals") == 0, "coloring by an array did not take");
  CHECK(surface->GetColor()[1] == 0.4, "coloring by an array threw away the solid color");

  surface->ColorBySolidColor();
  CHECK(!surface->GetColorArrayName(), "ColorBySolidColor kept the array name");
  CHECK(!surface->GetRenderedArrayName(), "the array is still being drawn");
  CHECK(surface->GetColor()[1] == 0.4, "the color to go back to was not kept");

  return EXIT_SUCCESS;
}

bool Named(const char* name, const char* expected)
{
  return name && strcmp(name, expected) == 0;
}

// The three color array properties are state: they read back what was set,
// resolve against the data when the representation updates, and give the same
// result whatever order they are set in.
int TestColorArrayProperties()
{
  using vtkDO = vtkDataObject;

  // RTData on the points, and also on the cells, so the association matters.
  vtkNew<vtkRTAnalyticSource> wavelet;
  wavelet->SetWholeExtent(-4, 4, -4, 4, -4, 4);
  vtkNew<vtkPointDataToCellData> toCells;
  toCells->SetInputConnection(wavelet->GetOutputPort());
  toCells->PassPointDataOn();

  vtkNew<vtkSurfaceRepresentation> surface;
  surface->SetInputConnection(toCells->GetOutputPort());

  // Solid by default, though the data has active scalars.
  CHECK(!surface->GetColorArrayName(), "a new representation names an array");
  CHECK(surface->GetColorArrayAssociation() == vtkDO::FIELD_ASSOCIATION_POINTS_THEN_CELLS,
    "the default association is not points then cells");
  CHECK(surface->GetColorArrayComponent() == -1, "the default component is not the magnitude");
  CHECK(!surface->GetRenderedArrayName(), "a new representation colors by the active scalars");

  // A name alone finds the point array first.
  surface->SetColorArrayName("RTData");
  CHECK(Named(surface->GetRenderedArrayName(), "RTData"), "the named array is not drawn");
  CHECK(surface->GetRenderedFieldAssociation() == vtkDO::FIELD_ASSOCIATION_POINTS,
    "points then cells did not find the point array");

  // Asking for the cells gets the cell array of the same name.
  surface->SetColorArrayAssociationToCells();
  CHECK(surface->GetRenderedFieldAssociation() == vtkDO::FIELD_ASSOCIATION_CELLS,
    "the cell array is not drawn");
  CHECK(Named(surface->GetColorArrayName(), "RTData"), "setting the association lost the name");

  // The component goes to the color map: -1 is the magnitude.
  vtkScalarsToColors* map = surface->GetColorMap();
  CHECK(map->GetVectorMode() == vtkScalarsToColors::MAGNITUDE, "-1 does not map the magnitude");
  surface->SetColorArrayComponent(1);
  surface->Update();
  CHECK(map->GetVectorMode() == vtkScalarsToColors::COMPONENT && map->GetVectorComponent() == 1,
    "the component did not reach the color map");

  // The same three values set in another order give the same mapper state.
  vtkNew<vtkSurfaceRepresentation> other;
  other->SetInputConnection(toCells->GetOutputPort());
  other->SetColorArrayComponent(1);
  other->SetColorArrayAssociation(vtkDO::FIELD_ASSOCIATION_CELLS);
  other->SetColorArrayName("RTData");
  other->Update();
  vtkMapper* a = surface->GetActor()->GetMapper();
  vtkMapper* b = other->GetActor()->GetMapper();
  CHECK(a->GetScalarMode() == b->GetScalarMode() &&
      a->GetScalarVisibility() == b->GetScalarVisibility() && Named(b->GetArrayName(), "RTData") &&
      other->GetColorMap()->GetVectorComponent() == 1,
    "setting the properties in another order gave another result");

  // Setting what is already there is not a change.
  const vtkMTimeType before = surface->GetMTime();
  surface->ColorByCellArray("RTData", 1);
  CHECK(surface->GetMTime() == before, "ColorByCellArray with the current values modified");

  // A name the data does not have is kept, drawn solid, and warned about once.
  vtkNew<vtkTest::ErrorObserver> warnings;
  surface->AddObserver(vtkCommand::WarningEvent, warnings);
  surface->SetColorArrayName("Missing");
  CHECK(!surface->GetRenderedArrayName(), "a missing array is drawn");
  CHECK(Named(surface->GetColorArrayName(), "Missing"), "a missing array's name was not kept");
  CHECK(warnings->GetWarning() && warnings->GetNumberOfWarnings() == 1,
    "a missing array was not warned about once");
  surface->SetColorArrayComponent(0);
  surface->Update();
  CHECK(warnings->GetNumberOfWarnings() == 1, "a missing array was warned about twice");

  // Associations that do not name attributes coloring can use are refused.
  warnings->Clear();
  surface->SetColorArrayAssociation(vtkDO::FIELD_ASSOCIATION_ROWS);
  CHECK(warnings->GetWarning(), "an unusable association was not refused");
  CHECK(surface->GetColorArrayAssociation() == vtkDO::FIELD_ASSOCIATION_CELLS,
    "an unusable association was taken");

  return EXIT_SUCCESS;
}

// A block nobody has touched is drawn the way the representation is, and that is
// what the getters say.  The display attributes underneath would say black and
// zero, which reads as an invisible black block.
int TestUntouchedBlocksReportWhatIsDrawn()
{
  vtkNew<vtkPartitionedDataSet> partitions;
  for (int i = 0; i < 3; ++i)
  {
    vtkNew<vtkSphereSource> sphere;
    sphere->SetCenter(i * 3.0, 0.0, 0.0);
    sphere->Update();
    vtkNew<vtkPolyData> copy;
    copy->DeepCopy(sphere->GetOutput());
    partitions->SetPartition(i, copy);
  }
  vtkNew<vtkPartitionedDataSetCollection> collection;
  collection->SetPartitionedDataSet(0, partitions);

  vtkNew<vtkSurfaceRepresentation> surface;
  surface->SetInputDataObject(collection);
  surface->SetColor(0.2, 0.4, 0.6);
  surface->SetOpacity(0.75);

  vtkNew<vtkScivisView> view;
  view->AddRepresentation(surface);
  view->Render();

  vtkBlockProperties* blocks = surface->GetBlocks();

  double color[3];
  blocks->GetColor(2, color);
  CHECK(color[0] == 0.2 && color[1] == 0.4 && color[2] == 0.6,
    "an untouched block does not report the color it is drawn in");
  CHECK(
    blocks->GetOpacity(2) == 0.75, "an untouched block does not report the opacity it is drawn at");
  CHECK(blocks->GetVisibility(2), "an untouched block reports itself hidden");

  // Once a block is given its own, that is what comes back.
  blocks->SetColor(2, 1.0, 0.0, 0.0);
  blocks->SetOpacity(2, 0.25);
  blocks->GetColor(2, color);
  CHECK(color[0] == 1.0 && color[1] == 0.0, "a block's own color did not come back");
  CHECK(blocks->GetOpacity(2) == 0.25, "a block's own opacity did not come back");

  // Its neighbour is still drawn like the representation.
  blocks->GetColor(3, color);
  CHECK(color[0] == 0.2 && blocks->GetOpacity(3) == 0.75,
    "setting one block changed what another reports");

  // And changing the representation moves the untouched ones with it.
  surface->SetOpacity(0.5);
  CHECK(
    blocks->GetOpacity(3) == 0.5, "an untouched block did not follow the representation's opacity");
  CHECK(blocks->GetOpacity(2) == 0.25, "a block with its own opacity followed the representation");

  return EXIT_SUCCESS;
}

}

int TestSurfaceRepresentationColoring(int, char*[])
{
  if (TestColorArrayProperties() != EXIT_SUCCESS || TestColorBySolidColor() != EXIT_SUCCESS ||
    TestUntouchedBlocksReportWhatIsDrawn() != EXIT_SUCCESS)
  {
    return EXIT_FAILURE;
  }
  return EXIT_SUCCESS;
}
