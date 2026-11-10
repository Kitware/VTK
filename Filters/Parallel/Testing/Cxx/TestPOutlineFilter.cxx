// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "vtkGroupDataSetsFilter.h"
#include "vtkImageData.h"
#include "vtkMultiBlockDataSet.h"
#include "vtkNew.h"
#include "vtkPOutlineFilter.h"
#include "vtkRTAnalyticSource.h"

#if VTK_MODULE_ENABLE_VTK_ParallelMPI
#include "vtkMPIController.h"
#else
#include "vtkDummyController.h"
#endif

#include <iostream>
int TestPOutlineFilter(int argc, char* argv[])
{
#if VTK_MODULE_ENABLE_VTK_ParallelMPI
  vtkMPIController* contr = vtkMPIController::New();
#else
  vtkDummyController* contr = vtkDummyController::New();
#endif
  contr->Initialize(&argc, &argv);
  vtkMultiProcessController::SetGlobalController(contr);

  int me = contr->GetLocalProcessId();
  int numProcs = contr->GetNumberOfProcesses();
  int localExtent[6] = { (me - 1) * 10, me * 10, -10, 10, -10, 10 };

  vtkNew<vtkRTAnalyticSource> wavelet;
  wavelet->UpdatePiece(me, numProcs, 0, localExtent);

  vtkNew<vtkPOutlineFilter> outlineDS;
  outlineDS->SetController(vtkMultiProcessController::GetGlobalController());
  outlineDS->SetInputConnection(wavelet->GetOutputPort());
  outlineDS->Update();

  vtkNew<vtkGroupDataSetsFilter> grouper;
  grouper->SetOutputTypeToMultiBlockDataSet();
  grouper->AddInputConnection(wavelet->GetOutputPort());

  vtkNew<vtkPOutlineFilter> outlineMB;
  outlineMB->SetController(vtkMultiProcessController::GetGlobalController());
  outlineMB->SetInputConnection(grouper->GetOutputPort());
  outlineMB->Update();

  int retValue = EXIT_SUCCESS;
  if (me == 0)
  {
    int expectedNumberOfPoints = 8;
    int expectedNumberOfCells = 12;
    if (outlineDS->GetOutput()->GetNumberOfPoints() != expectedNumberOfPoints ||
      outlineMB->GetOutput()->GetNumberOfPoints() != expectedNumberOfPoints ||
      outlineDS->GetOutput()->GetNumberOfCells() != expectedNumberOfCells ||
      outlineMB->GetOutput()->GetNumberOfCells() != expectedNumberOfCells)
    {
      std::cerr << "ERROR: Unexpected number of points or cells" << std::endl;
      retValue = EXIT_FAILURE;
    }
  }

  contr->Finalize();
  contr->Delete();
  return retValue;
}
