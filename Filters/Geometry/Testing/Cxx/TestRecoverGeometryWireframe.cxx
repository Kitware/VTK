// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "vtkActor.h"
#include "vtkCellArray.h"
#include "vtkCellData.h"
#include "vtkCompositeDataSet.h"
#include "vtkCompositePolyDataMapper.h"
#include "vtkDataSet.h"
#include "vtkDataSetSurfaceFilter.h"
#include "vtkIdList.h"
#include "vtkIdTypeArray.h"
#include "vtkInformation.h"
#include "vtkInformationStringKey.h"
#include "vtkOpenGLRenderer.h"
#include "vtkPartitionedDataSet.h"
#include "vtkPointData.h"
#include "vtkPoints.h"
#include "vtkPolyData.h"
#include "vtkPolyDataMapper.h"
#include "vtkProperty.h"
#include "vtkRecoverGeometryWireframe.h"
#include "vtkRegressionTestImage.h"
#include "vtkRenderWindow.h"
#include "vtkRenderWindowInteractor.h"
#include "vtkTestUtilities.h"
#include "vtkUnsignedCharArray.h"
#include "vtkUnstructuredGrid.h"
#include "vtkXMLUnstructuredGridReader.h"

#include <cstdlib>
#include <iostream>

// ----------------------------------------------------------------------------
int TestRecoverGeometryWireframe(int argc, char* argv[])
{
  char* filename = vtkTestUtilities::ExpandDataFileName(argc, argv, "Data/quadraticTetra01.vtu");

  vtkSmartPointer<vtkXMLUnstructuredGridReader> reader =
    vtkSmartPointer<vtkXMLUnstructuredGridReader>::New();
  reader->SetFileName(filename);
  delete[] filename;

  vtkNew<vtkDataSetSurfaceFilter> dsSurface;
  dsSurface->SetInputConnection(reader->GetOutputPort());
  dsSurface->PassThroughCellIdsOn();
  dsSurface->SetOriginalCellIdsName("MyOriginalCellIds");
  dsSurface->SetNonlinearSubdivisionLevel(2);
  dsSurface->Update();

  // Preserve a caller's array even when its name matches the generated identity array.
  vtkNew<vtkIdTypeArray> existingIds;
  existingIds->SetName("vtkGeometryWireframePointIds");
  existingIds->SetNumberOfValues(dsSurface->GetOutput()->GetNumberOfPoints());
  existingIds->FillValue(-1);
  dsSurface->GetOutput()->GetPointData()->AddArray(existingIds);

  vtkNew<vtkRecoverGeometryWireframe> recover;
  recover->SetInputData(dsSurface->GetOutput());
  recover->SetCellIdsAttribute("MyOriginalCellIds");
  recover->Update();
  // Point identity is opt-in; by default the output gains no array.
  if (recover->GetOutput()->GetPointData()->GetNumberOfArrays() !=
    dsSurface->GetOutput()->GetPointData()->GetNumberOfArrays() + 1)
  {
    std::cerr << "Wireframe recovery added point arrays besides the edge flags.\n";
    return EXIT_FAILURE;
  }
  recover->PreserveOriginalPointIdsOn();
  recover->Update();

  vtkPolyData* output = recover->GetOutput();
  auto* edgeFlags = output->GetPointData()->GetAttribute(vtkDataSetAttributes::EDGEFLAG);
  if (!edgeFlags)
  {
    std::cerr << "Wireframe recovery did not produce edge flags.\n";
    return EXIT_FAILURE;
  }
  const char* identityName =
    edgeFlags->GetInformation()->Get(vtkDataSetAttributes::EDGEFLAG_ORIGINAL_POINT_IDS());
  auto* identities = identityName
    ? vtkIdTypeArray::SafeDownCast(output->GetPointData()->GetArray(identityName))
    : nullptr;
  auto* preserved = output->GetPointData()->GetArray(existingIds->GetName());
  if (!identities || identities->GetNumberOfValues() != output->GetNumberOfPoints() || !preserved ||
    preserved->GetRange()[0] != -1 || preserved->GetRange()[1] != -1)
  {
    std::cerr << "Missing point identity or overwritten input array.\n";
    return EXIT_FAILURE;
  }
  vtkNew<vtkIdList> sourcePoints;
  vtkNew<vtkIdList> recoveredPoints;
  for (vtkIdType cell = 0; cell < output->GetNumberOfCells(); ++cell)
  {
    dsSurface->GetOutput()->GetCellPoints(cell, sourcePoints);
    output->GetCellPoints(cell, recoveredPoints);
    for (vtkIdType corner = 0; corner < sourcePoints->GetNumberOfIds(); ++corner)
    {
      if (identities->GetValue(recoveredPoints->GetId(corner)) != sourcePoints->GetId(corner))
      {
        std::cerr << "Recovered point identity does not match input connectivity.\n";
        return EXIT_FAILURE;
      }
    }
  }

  // Double-precision points keep their precision: float cannot tell these apart.
  const double x = 33554432;
  const double width = 1.5;
  vtkNew<vtkPoints> farPoints;
  farPoints->SetDataTypeToDouble();
  farPoints->InsertNextPoint(x, 0, 0);
  farPoints->InsertNextPoint(x + width, 0, 0);
  farPoints->InsertNextPoint(x + width, 1, 0);
  farPoints->InsertNextPoint(x, 1, 0);
  vtkNew<vtkCellArray> farCells;
  const vtkIdType first[3] = { 0, 1, 2 };
  const vtkIdType second[3] = { 0, 2, 3 };
  farCells->InsertNextCell(3, first);
  farCells->InsertNextCell(3, second);
  vtkNew<vtkIdTypeArray> farFaces;
  farFaces->SetName("MyOriginalCellIds");
  farFaces->InsertNextValue(0);
  farFaces->InsertNextValue(0);
  vtkNew<vtkPolyData> farQuad;
  farQuad->SetPoints(farPoints);
  farQuad->SetPolys(farCells);
  farQuad->GetCellData()->AddArray(farFaces);
  vtkNew<vtkRecoverGeometryWireframe> farRecover;
  farRecover->SetInputData(farQuad);
  farRecover->SetCellIdsAttribute("MyOriginalCellIds");
  farRecover->Update();
  double bounds[6];
  farRecover->GetOutput()->GetBounds(bounds);
  if (farRecover->GetOutput()->GetPoints()->GetDataType() != VTK_DOUBLE ||
    bounds[1] - bounds[0] != width)
  {
    std::cerr << "Wireframe recovery lost point precision.\n";
    return EXIT_FAILURE;
  }

  vtkNew<vtkCompositePolyDataMapper> mapper;
  mapper->SetInputDataObject(output);

  vtkNew<vtkActor> surfActor;
  surfActor->SetMapper(mapper);
  surfActor->GetProperty()->SetRepresentationToSurface();
  surfActor->GetProperty()->SetEdgeVisibility(true);
  surfActor->GetProperty()->SetEdgeColor(0, 0, 1);

  vtkNew<vtkRenderer> renderer;
  renderer->AddActor(surfActor);

  vtkNew<vtkRenderWindow> renWin;
  renWin->AddRenderer(renderer);

  vtkNew<vtkRenderWindowInteractor> iren;
  renWin->SetInteractor(iren);

  renderer->ResetCamera();
  renWin->Render();

  int retVal = vtkRegressionTestImage(renWin);
  if (retVal == vtkRegressionTester::DO_INTERACTOR)
  {
    iren->Start();
  }
  return !retVal;
}
