// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

/**
 * @brief Test ExaBricks volume rendering with the shell_3d HTG dataset.
 *
 * The shell_3d dataset contains interface data (material boundary planes
 * inside cells). The test enables interface rendering so that only the
 * material region of each mixed cell contributes to the volume.
 */

#include "vtkCamera.h"
#include "vtkCellData.h"
#include "vtkColorTransferFunction.h"
#include "vtkFloatArray.h"
#include "vtkHyperTreeGrid.h"
#include "vtkHyperTreeGridSource.h"
#include "vtkInteractorStyleTrackballCamera.h"
#include "vtkPiecewiseFunction.h"
#include "vtkPointData.h"
#include "vtkRandomHyperTreeGridSource.h"
#include "vtkRegressionTestImage.h"
#include "vtkRenderWindow.h"
#include "vtkRenderWindowInteractor.h"
#include "vtkRenderer.h"
#include "vtkTesting.h"
#include "vtkVolume.h"
#include "vtkVolumeProperty.h"
#include "vtkWebGPUAMRMapper.h"
#include "vtkWebGPUComputePointCloudMapper.h"
#include "vtkWebGPURenderer.h"
#include "vtkXMLHyperTreeGridReader.h"

#include <iostream>

//------------------------------------------------------------------------------
int TestComputeHTG3DVolumeInterface(int argc, char* argv[])
{
  vtkNew<vtkTesting> testHelper;
  testHelper->AddArguments(argc, argv);

  std::string dataRoot = testHelper->GetDataRoot();
  const std::string xmlPath = dataRoot + "/Data/HTG/shell_3d.htg";
  vtkNew<vtkXMLHyperTreeGridReader> xmlReader;
  xmlReader->SetFileName(xmlPath.c_str());
  xmlReader->Update();
  vtkHyperTreeGrid* htg = vtkHyperTreeGrid::SafeDownCast(xmlReader->GetOutput());
  htg->GetCellData()->SetActiveScalars("scalar");

  htg->SetHasInterface(true);

  vtkNew<vtkRenderWindow> renWin;
  renWin->SetWindowName(__func__);
  renWin->SetMultiSamples(0);

  vtkSmartPointer<vtkRenderer> renderer = vtkSmartPointer<vtkRenderer>::New();
  renderer->SetBackground(0.2, 0.3, 0.4);
  renWin->AddRenderer(renderer);

  vtkNew<vtkWebGPUAMRMapper> hyperTreeGridMapper;
  hyperTreeGridMapper->SetInputData(htg);
  hyperTreeGridMapper->SetInterfaceRenderEnabled(true);

  vtkNew<vtkColorTransferFunction> ctf;
  ctf->AddRGBPoint(0.00, 0.0, 0.0, 1.0);
  ctf->AddRGBPoint(0.50, 0.0, 1.0, 0.0);
  ctf->AddRGBPoint(1.03, 1.0, 0.0, 0.0);

  vtkNew<vtkPiecewiseFunction> opacityTF;
  opacityTF->AddPoint(0.00, 0.00);
  opacityTF->AddPoint(0.5, 1.0);
  opacityTF->AddPoint(1.03, 0.60);

  vtkNew<vtkVolumeProperty> volProp;
  volProp->SetColor(ctf);
  volProp->SetScalarOpacity(opacityTF);

  vtkNew<vtkVolume> actor;
  actor->SetMapper(hyperTreeGridMapper);
  actor->SetProperty(volProp);

  renderer->AddViewProp(actor);

  renderer->ResetCamera();

  vtkNew<vtkRenderWindowInteractor> iren;
  iren->SetRenderWindow(renWin);
  vtkNew<vtkInteractorStyleTrackballCamera> style;
  iren->SetInteractorStyle(style);
  style->SetDefaultRenderer(renderer);

  renWin->Render();

  const int retVal = vtkRegressionTestImage(renWin);
  if (retVal == vtkRegressionTester::DO_INTERACTOR)
  {
    iren->Start();
  }

  return !retVal;
}
