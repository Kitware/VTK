// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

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
#include "vtkVolume.h"
#include "vtkVolumeProperty.h"
#include "vtkWebGPUAMRMapper.h"
#include "vtkWebGPUComputePointCloudMapper.h"
#include "vtkWebGPURenderer.h"

//------------------------------------------------------------------------------
int TestComputeHTGVolume(int argc, char* argv[])
{
  vtkNew<vtkRenderWindow> renWin;
  renWin->SetWindowName(__func__);
  renWin->SetMultiSamples(0);
  renWin->SetSize(300, 300);
  renWin->Initialize();

  vtkSmartPointer<vtkRenderer> renderer = vtkSmartPointer<vtkRenderer>::New();
  renderer->SetBackground(0.2, 0.3, 0.4);
  renWin->AddRenderer(renderer);

  vtkNew<vtkRandomHyperTreeGridSource> htgSource;
  htgSource->SetDimensions(3, 3, 3);
  htgSource->SetOutputBounds(0, 3, 0, 3, 0, 3);
  htgSource->SetMaxDepth(4);
  htgSource->SetSplitFraction(0.5);
  htgSource->SetSeed(42);
  htgSource->Update();

  vtkHyperTreeGrid* htg = htgSource->GetHyperTreeGridOutput();
  vtkNew<vtkFloatArray> scalars;
  scalars->SetName("TestScalars");

  vtkIdType numCells = htg->GetNumberOfCells();
  scalars->SetNumberOfTuples(numCells);

  for (vtkIdType i = 0; i < numCells; ++i)
  {
    float val = 10.0f * (static_cast<float>(i) / numCells);
    scalars->SetValue(i, val);
  }

  htg->GetCellData()->SetScalars(scalars);
  htg->GetCellData()->SetActiveScalars("TestScalars");

  vtkNew<vtkWebGPUAMRMapper> hyperTreeGridMapper;
  hyperTreeGridMapper->SetInputData(htg);
  hyperTreeGridMapper->SetSamplingRateScale(0.1);

  vtkNew<vtkColorTransferFunction> ctf;
  ctf->AddRGBPoint(0.0, 1.0, 0.0, 0.0);
  ctf->AddRGBPoint(5.0, 0.0, 1.0, 0.0);
  ctf->AddRGBPoint(10.0, 0.0, 0.0, 1.0);

  vtkNew<vtkPiecewiseFunction> opacityTF;
  opacityTF->AddPoint(0.0, 0.0);
  opacityTF->AddPoint(1.0, 0.0);
  opacityTF->AddPoint(5.0, 0.5);
  opacityTF->AddPoint(10.0, 0.1);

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

  const int retVal = 0; // vtkRegressionTestImage(renWin);
                        // if (retVal == vtkRegressionTester::DO_INTERACTOR)
                        // {
  iren->Start();
  // }

  return !retVal;
}
