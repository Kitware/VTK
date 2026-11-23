// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// vtkImageResliceMapper::New() must hand back the WebGPU mapper, which slices on the GPU by
// default and falls back to the CPU implementation of its superclass when asked to, or when it
// meets something it does not do.

#include "vtkCallbackCommand.h"
#include "vtkCamera.h"
#include "vtkColorTransferFunction.h"
#include "vtkCommand.h"
#include "vtkImageData.h"
#include "vtkImageInterpolator.h"
#include "vtkImageProperty.h"
#include "vtkImageResliceMapper.h"
#include "vtkImageResliceToColors.h"
#include "vtkImageSincInterpolator.h"
#include "vtkImageSlice.h"
#include "vtkLookupTable.h"
#include "vtkNew.h"
#include "vtkObjectFactory.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkSmartPointer.h"
#include "vtkWebGPUImageResliceMapper.h"

#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <string>

namespace
{
class TableSubclass : public vtkLookupTable
{
public:
  static TableSubclass* New();
  vtkTypeMacro(TableSubclass, vtkLookupTable);
};
vtkStandardNewMacro(TableSubclass);

class ResliceSubclass : public vtkImageResliceToColors
{
public:
  static ResliceSubclass* New();
  vtkTypeMacro(ResliceSubclass, vtkImageResliceToColors);
};
vtkStandardNewMacro(ResliceSubclass);

bool Expect(bool condition, const std::string& what)
{
  if (!condition)
  {
    std::cerr << "FAILED: " << what << "\n";
  }
  return condition;
}
}

int TestWebGPUImageResliceMapperFallback(int, char*[])
{
  vtkNew<vtkImageData> image;
  image->SetDimensions(16, 12, 8);
  image->AllocateScalars(VTK_SHORT, 1);
  short* voxels = static_cast<short*>(image->GetScalarPointer());
  for (int i = 0; i < 16 * 12 * 8; ++i)
  {
    voxels[i] = static_cast<short>(i % 200);
  }

  vtkNew<vtkImageResliceMapper> created;
  auto* mapper = vtkWebGPUImageResliceMapper::SafeDownCast(created);
  if (!Expect(mapper != nullptr, "vtkImageResliceMapper::New() returns the WebGPU mapper"))
  {
    return EXIT_FAILURE;
  }
  mapper->SetInputData(image);
  mapper->SliceFacesCameraOn();
  mapper->SliceAtFocalPointOn();

  vtkNew<vtkImageSlice> slice;
  slice->SetMapper(mapper);
  slice->GetProperty()->SetColorWindow(200.0);
  slice->GetProperty()->SetColorLevel(100.0);

  vtkNew<vtkRenderer> renderer;
  renderer->AddViewProp(slice);
  vtkNew<vtkRenderWindow> window;
  window->SetSize(128, 128);
  window->AddRenderer(renderer);
  renderer->GetActiveCamera()->ParallelProjectionOn();
  renderer->ResetCamera();

  bool ok = true;
  ok &= Expect(!mapper->GetGPUResliceActive(), "nothing is sliced before the first render");
  ok &= Expect(mapper->GetUseGPUReslice() != 0, "UseGPUReslice is on by default");

  window->Render();
  ok &= Expect(mapper->GetGPUResliceActive(), "the default path slices on the GPU");

  mapper->UseGPUResliceOff();
  window->Render();
  ok &= Expect(!mapper->GetGPUResliceActive(), "UseGPUResliceOff() slices on the CPU");

  mapper->UseGPUResliceOn();
  window->Render();
  ok &= Expect(mapper->GetGPUResliceActive(), "UseGPUResliceOn() goes back to the GPU");

  // A kernel the shader does not have.
  vtkNew<vtkImageSincInterpolator> sinc;
  mapper->SetInterpolator(sinc);
  window->Render();
  ok &= Expect(!mapper->GetGPUResliceActive(), "a custom interpolator slices on the CPU");
  mapper->SetInterpolator(nullptr);
  window->Render();
  ok &= Expect(mapper->GetGPUResliceActive(), "removing the interpolator goes back to the GPU");

  vtkNew<vtkLookupTable> table;
  table->SetRange(1.0, 200.0);
  table->SetScaleToLog10();
  table->Build();
  slice->GetProperty()->SetLookupTable(table);
  window->Render();
  ok &= Expect(!mapper->GetGPUResliceActive(), "a logarithmic lookup table slices on the CPU");
  table->SetScaleToLinear();
  window->Render();
  ok &= Expect(mapper->GetGPUResliceActive(), "a linear lookup table slices on the GPU");
  table->SetScaleToSymlog();
  window->Render();
  ok &= Expect(!mapper->GetGPUResliceActive(), "a symmetric log lookup table slices on the CPU");
  table->SetScaleToLinear();

  // More entries than a texture is wide. Leaving some out would lose their colors.
  table->SetNumberOfTableValues(300000);
  table->Build();
  window->Render();
  ok &= Expect(!mapper->GetGPUResliceActive(), "an oversized lookup table slices on the CPU");
  table->SetNumberOfTableValues(256);
  table->Build();
  window->Render();
  ok &= Expect(mapper->GetGPUResliceActive(), "a lookup table that fits slices on the GPU");
  slice->GetProperty()->SetLookupTable(nullptr);

  // Settings of the standard interpolator and of the filter that the shader does not have.
  vtkNew<vtkImageData> colors;
  colors->SetDimensions(16, 12, 8);
  colors->AllocateScalars(VTK_UNSIGNED_CHAR, 3);
  std::fill_n(static_cast<unsigned char*>(colors->GetScalarPointer()), 3 * 16 * 12 * 8, 90);
  vtkNew<vtkImageInterpolator> oneComponent;
  oneComponent->SetComponentOffset(1);
  oneComponent->SetComponentCount(1);
  mapper->SetInputData(colors);
  window->Render();
  ok &= Expect(mapper->GetGPUResliceActive(), "an image with three components slices on the GPU");
  mapper->SetInterpolator(oneComponent);
  window->Render();
  ok &= Expect(
    !mapper->GetGPUResliceActive(), "an interpolator that picks a component slices on the CPU");
  mapper->SetInterpolator(nullptr);
  mapper->SetInputData(image);
  mapper->GetImageReslice()->SetScalarShift(5.0);
  window->Render();
  ok &= Expect(!mapper->GetGPUResliceActive(), "a scalar shift slices on the CPU");
  mapper->GetImageReslice()->SetScalarShift(0.0);
  window->Render();
  ok &= Expect(mapper->GetGPUResliceActive(), "without the shift the GPU slices again");
  mapper->GetImageReslice()->SetOutputFormatToLuminance();
  window->Render();
  ok &= Expect(!mapper->GetGPUResliceActive(), "a luminance output format slices on the CPU");
  mapper->GetImageReslice()->SetOutputFormatToRGBA();

  // Reslice axes change the slice, unless they are the identity. Those are what a deserialized
  // filter has: the setter of the direction cosines makes the matrix.
  mapper->GetImageReslice()->SetResliceAxesDirectionCosines(
    1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0);
  mapper->GetImageReslice()->SetResliceAxesOrigin(0.0, 0.0, 0.0);
  window->Render();
  ok &= Expect(mapper->GetGPUResliceActive(), "identity reslice axes slice on the GPU");
  mapper->GetImageReslice()->SetResliceAxesOrigin(0.0, 0.0, 1.0);
  window->Render();
  ok &= Expect(!mapper->GetGPUResliceActive(), "reslice axes with an origin slice on the CPU");
  mapper->GetImageReslice()->SetResliceAxes(nullptr);
  window->Render();
  ok &= Expect(mapper->GetGPUResliceActive(), "without the axes the GPU slices again");

  // An output of two dimensions puts the slice the filter makes at z = 0.
  mapper->GetImageReslice()->SetOutputDimensionality(2);
  window->Render();
  ok &= Expect(!mapper->GetGPUResliceActive(), "an output dimensionality of 2 slices on the CPU");
  mapper->GetImageReslice()->SetOutputDimensionality(3);
  window->Render();
  ok &= Expect(mapper->GetGPUResliceActive(), "with three dimensions the GPU slices again");
  mapper->GetImageReslice()->AutoCropOutputOn();
  window->Render();
  ok &= Expect(!mapper->GetGPUResliceActive(), "a cropped output slices on the CPU");
  mapper->GetImageReslice()->AutoCropOutputOff();
  mapper->GetImageReslice()->SetInformationInput(image);
  window->Render();
  ok &= Expect(!mapper->GetGPUResliceActive(), "an information input slices on the CPU");
  mapper->GetImageReslice()->SetInformationInput(nullptr);
  window->Render();
  ok &= Expect(mapper->GetGPUResliceActive(), "without them the GPU slices again");

  // With the window and level left to the slice mapper, which is the default, the filter hands
  // over floats. An integer type set on it afterwards rounds what is mapped to colors.
  ok &= Expect(mapper->GetSeparateWindowLevelOperation() != 0 &&
      mapper->GetImageReslice()->GetOutputScalarType() == VTK_FLOAT,
    "the filter hands floats to the slice mapper");
  mapper->GetImageReslice()->SetOutputScalarType(VTK_UNSIGNED_CHAR);
  window->Render();
  ok &= Expect(!mapper->GetGPUResliceActive(), "an integer output type slices on the CPU");
  mapper->GetImageReslice()->SetOutputScalarType(VTK_FLOAT);
  window->Render();
  ok &= Expect(mapper->GetGPUResliceActive(), "with a float output the GPU slices again");

  // A color transfer function is copied into a texture when it is made of straight segments
  // in RGB whose ends lie on a regular grid. Anything else is left to the CPU.
  vtkNew<vtkColorTransferFunction> colors3;
  colors3->AddRGBPoint(0.0, 0.0, 0.0, 0.0);
  colors3->AddRGBPoint(50.0, 1.0, 0.0, 0.0);
  colors3->AddRGBPoint(200.0, 1.0, 1.0, 1.0);
  slice->GetProperty()->SetLookupTable(colors3);
  window->Render();
  ok &= Expect(mapper->GetGPUResliceActive(), "a color transfer function slices on the GPU");
  colors3->SetColorSpaceToHSV();
  window->Render();
  ok &= Expect(!mapper->GetGPUResliceActive(), "interpolation in HSV slices on the CPU");
  colors3->SetColorSpaceToRGB();
  colors3->AddRGBPoint(50.0 + 1e-3 / 3.0, 0.0, 1.0, 0.0);
  window->Render();
  ok &= Expect(!mapper->GetGPUResliceActive(), "nodes that fit no grid slice on the CPU");
  // Two nodes too close for a grid point each.
  vtkNew<vtkColorTransferFunction> close;
  close->AddRGBPoint(0.0, 0.0, 0.0, 0.0);
  close->AddRGBPoint(1e-5, 1.0, 1.0, 1.0);
  close->AddRGBPoint(200.0, 0.0, 0.0, 0.0);
  slice->GetProperty()->SetLookupTable(close);
  window->Render();
  ok &= Expect(!mapper->GetGPUResliceActive(), "nodes that share a grid point slice on the CPU");

  // Subclasses may do more with a scalar than the classes the shader copies.
  vtkNew<TableSubclass> tableSubclass;
  tableSubclass->SetRange(0.0, 200.0);
  tableSubclass->Build();
  slice->GetProperty()->SetLookupTable(tableSubclass);
  window->Render();
  ok &= Expect(!mapper->GetGPUResliceActive(), "a subclass of vtkLookupTable slices on the CPU");
  slice->GetProperty()->SetLookupTable(nullptr);
  window->Render();
  ok &= Expect(mapper->GetGPUResliceActive(), "without the transfer function the GPU slices again");

  vtkSmartPointer<vtkImageResliceToColors> standardReslice = mapper->GetImageReslice();
  vtkNew<ResliceSubclass> resliceSubclass;
  mapper->SetImageReslice(resliceSubclass);
  window->Render();
  ok &= Expect(
    !mapper->GetGPUResliceActive(), "a subclass of vtkImageResliceToColors slices on the CPU");
  mapper->SetImageReslice(standardReslice);
  window->Render();
  ok &= Expect(mapper->GetGPUResliceActive(), "the standard reslice filter slices on the GPU");

  // A slab with more samples than the shader composites. Compositing only some of them would
  // leave out the ends of the slab.
  mapper->SetSlabThickness(2200.0);
  window->Render();
  ok &= Expect(mapper->GetImageReslice()->GetSlabNumberOfSlices() > 4096,
    "the slab has more samples than the shader takes");
  ok &= Expect(!mapper->GetGPUResliceActive(), "an oversized slab slices on the CPU");
  mapper->SetSlabThickness(6.0);
  window->Render();
  ok &= Expect(mapper->GetGPUResliceActive(), "a slab that fits slices on the GPU");

  // Props that share the mapper each take a path of their own. The reason for the CPU is given
  // once for a prop, when it changes, and not again in every frame because a prop on the GPU was
  // drawn in between.
  int warnings = 0;
  vtkNew<vtkCallbackCommand> counter;
  counter->SetClientData(&warnings);
  counter->SetCallback(
    [](vtkObject*, unsigned long, void* clientData, void*) { ++*static_cast<int*>(clientData); });
  mapper->AddObserver(vtkCommand::WarningEvent, counter);
  vtkNew<vtkLookupTable> logTable;
  logTable->SetRange(1.0, 200.0);
  logTable->SetScaleToLog10();
  logTable->Build();
  vtkNew<vtkImageSlice> second;
  second->SetMapper(mapper);
  second->GetProperty()->SetLookupTable(logTable);
  second->GetProperty()->UseLookupTableScalarRangeOn();
  renderer->AddViewProp(second);
  for (int frame = 0; frame < 6; ++frame)
  {
    window->Render();
  }
  ok &= Expect(warnings == 1,
    "a prop on the CPU beside one on the GPU warns once in six frames, not " +
      std::to_string(warnings) + " times");
  logTable->SetScaleToLinear();
  window->Render();
  window->Render();
  ok &= Expect(warnings == 1, "a prop that goes back to the GPU does not warn");
  logTable->SetScaleToLog10();
  for (int frame = 0; frame < 3; ++frame)
  {
    window->Render();
  }
  ok &= Expect(warnings == 2,
    "a prop that falls back again warns once in three frames, not " + std::to_string(warnings - 1) +
      " times");
  mapper->RemoveObservers(vtkCommand::WarningEvent);
  renderer->RemoveViewProp(second);

  return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
