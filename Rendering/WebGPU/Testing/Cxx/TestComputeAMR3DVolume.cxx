// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

/**
 * @brief Test ExaBricks volume rendering with the amr_rg.vth OverlappingAMR
 *        dataset.
 *
 * The amr_rg dataset is a 2-level OverlappingAMR with vtkRectilinearGrid
 * patches. Level 0 has 1 block (10x10x10 cells) and level 1 has 2 blocks
 * (10x10x10 cells each, spacing halved). Coarse cells covered by finer
 * levels are blanked so only the finest level contributes at any point.
 * Scalar data ("Scalars_") is stored as point data with range [-9, 66].
 */

#include "vtkCamera.h"
#include "vtkColorTransferFunction.h"
#include "vtkInteractorStyleTrackballCamera.h"
#include "vtkNew.h"
#include "vtkOverlappingAMR.h"
#include "vtkPiecewiseFunction.h"
#include "vtkRegressionTestImage.h"
#include "vtkRenderWindowInteractor.h"
#include "vtkTestUtilities.h"
#include "vtkVolume.h"
#include "vtkVolumeProperty.h"
#include "vtkWebGPUAMRMapper.h"
#include "vtkWebGPURenderWindow.h"
#include "vtkWebGPURenderer.h"
#include "vtkXMLUniformGridAMRReader.h"

#include <iostream>

//------------------------------------------------------------------------------
int TestComputeAMR3DVolume(int argc, char* argv[])
{
  vtkSmartPointer<vtkXMLUniformGridAMRReader> reader;
  vtkOverlappingAMR* amr = nullptr;

  // Expand all dependent files too so that WASM sandbox receives them.
  for (const char* block : { "Data/AMR/amr_rg/amr_rg_0.vtr", "Data/AMR/amr_rg/amr_rg_1.vtr",
         "Data/AMR/amr_rg/amr_rg_2.vtr" })
  {
    delete[] vtkTestUtilities::ExpandDataFileName(argc, argv, block);
  }
  char* fileName = vtkTestUtilities::ExpandDataFileName(argc, argv, "Data/AMR/amr_rg.vth");

  reader = vtkSmartPointer<vtkXMLUniformGridAMRReader>::New();
  reader->SetFileName(fileName);
  delete[] fileName;
  reader->Update();
  amr = vtkOverlappingAMR::SafeDownCast(reader->GetOutputDataObject(0));

  if (!amr)
  {
    std::cerr << "Error: Failed to load AMR dataset from any path" << std::endl;
    std::cerr << "Tried paths:" << std::endl;
    return EXIT_FAILURE;
  }

  vtkNew<vtkWebGPUAMRMapper> mapper;
  mapper->SetInputData(amr);
  mapper->SetInterfaceRenderEnabled(false);

  // Create render window
  vtkNew<vtkWebGPURenderWindow> renWin;
  renWin->SetWindowName(__func__);
  renWin->SetMultiSamples(0);

  // For visible window, comment out the next line:
  // renWin->SetOffScreenRendering(1);

  vtkSmartPointer<vtkWebGPURenderer> renderer = vtkSmartPointer<vtkWebGPURenderer>::New();
  renderer->SetBackground(0.2, 0.3, 0.4);
  renWin->AddRenderer(renderer);

  vtkNew<vtkColorTransferFunction> ctf;
  ctf->AddRGBPoint(-9.0, 0.0564, 0.0564, 0.47);
  ctf->AddRGBPoint(3.8694, 0.243, 0.46035, 0.81);
  ctf->AddRGBPoint(13.3868, 0.356814, 0.745025, 0.954368);
  ctf->AddRGBPoint(23.4097, 0.6882, 0.93, 0.91791);
  ctf->AddRGBPoint(28.5, 0.899496, 0.944646, 0.768657);
  ctf->AddRGBPoint(35.117, 0.957108, 0.833819, 0.508916);
  ctf->AddRGBPoint(43.9606, 0.927521, 0.621439, 0.315357);
  ctf->AddRGBPoint(54.573, 0.8, 0.352, 0.16);
  ctf->AddRGBPoint(66.0, 0.59, 0.0767, 0.119475);

  vtkNew<vtkPiecewiseFunction> opacityTF;
  opacityTF->AddPoint(-3.0, 1.0);
  opacityTF->AddPoint(15.5, 0.15);
  opacityTF->AddPoint(66.0, 0.0);

  vtkNew<vtkVolumeProperty> volProp;
  volProp->SetColor(ctf);
  volProp->SetScalarOpacity(opacityTF);

  vtkNew<vtkVolume> actor;
  actor->SetMapper(mapper);
  actor->SetProperty(volProp);

  renderer->AddViewProp(actor);
  renderer->ResetCamera();

  renWin->Render();

  vtkNew<vtkRenderWindowInteractor> iren;
  iren->SetRenderWindow(renWin);
  vtkNew<vtkInteractorStyleTrackballCamera> style;
  iren->SetInteractorStyle(style);
  style->SetDefaultRenderer(renderer);

  int retVal = vtkRegressionTestImage(renWin);
  if (retVal == vtkRegressionTester::DO_INTERACTOR)
  {
    iren->Start();
  }

  return !retVal;
}
