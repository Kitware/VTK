// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// Checks what vtkWebGPUImageResliceMapper does with a slice once it has its colors: the opacity
// and the backing of the property, the background around the image, the checkerboard, clipping
// planes, and the layers of a vtkImageStack. Every frame is compared with colors computed on
// the CPU and blended here. See vtkWebGPUImageResliceTestHelpers.h.

#include "vtkWebGPUImageResliceTestHelpers.h"

#include "vtkActor.h"
#include "vtkCallbackCommand.h"
#include "vtkCamera.h"
#include "vtkCameraPass.h"
#include "vtkCommand.h"
#include "vtkCullerCollection.h"
#include "vtkDataObject.h"
#include "vtkHardwareSelector.h"
#include "vtkImageStack.h"
#include "vtkInformation.h"
#include "vtkInformationIntegerKey.h"
#include "vtkLookupTable.h"
#include "vtkMatrix4x4.h"
#include "vtkObjectFactory.h"
#include "vtkOpaquePass.h"
#include "vtkPlane.h"
#include "vtkPlaneSource.h"
#include "vtkPolyDataMapper.h"
#include "vtkProperty.h"
#include "vtkRenderPass.h"
#include "vtkRenderState.h"
#include "vtkRenderer.h"
#include "vtkSelection.h"
#include "vtkSelectionNode.h"
#include "vtkWebGPUComputeOcclusionCuller.h"
#include "vtkWebGPUConfiguration.h"
#include "vtkWebGPUImageResliceMapper.h"
#include "vtkWebGPURenderWindow.h"
#include "vtkWebGPURenderer.h"

#include <cmath>
#include <functional>
#include <string>

namespace
{
using namespace vtkWebGPUImageResliceTest;

// vtkImageResliceMapper::CheckerboardImage is what the superclass hides the squares with, and
// it is protected.
struct CheckerboardAccess : vtkImageResliceMapper
{
  using vtkImageResliceMapper::CheckerboardImage;
};

// A render pass that asks its delegate for the props that have a key.
class KeyFilterPass : public vtkRenderPass
{
public:
  static KeyFilterPass* New();
  vtkTypeMacro(KeyFilterPass, vtkRenderPass);

  static vtkInformationIntegerKey* Shown()
  {
    static vtkInformationIntegerKey* key =
      vtkInformationIntegerKey::MakeKey("Shown", "TestWebGPUImageResliceMapperCompositing");
    return key;
  }

  void Render(const vtkRenderState* state) override
  {
    vtkRenderState filtered(state->GetRenderer());
    filtered.SetPropArrayAndCount(state->GetPropArray(), state->GetPropArrayCount());
    filtered.SetFrameBuffer(state->GetFrameBuffer());
    filtered.SetRequiredKeys(this->Keys);
    this->Delegate->Render(&filtered);
    this->NumberOfRenderedProps = this->Delegate->GetNumberOfRenderedProps();
  }

  vtkRenderPass* Delegate = nullptr;
  vtkInformation* Keys = nullptr;
};
vtkStandardNewMacro(KeyFilterPass);

// A render pass that calls the props itself, as an application may write one, without telling
// the renderer which prop it renders.
class UnnamedPropsPass : public vtkRenderPass
{
public:
  static UnnamedPropsPass* New();
  vtkTypeMacro(UnnamedPropsPass, vtkRenderPass);

  void Render(const vtkRenderState* state) override
  {
    this->NumberOfRenderedProps = 0;
    for (int i = 0; i < state->GetPropArrayCount(); ++i)
    {
      this->NumberOfRenderedProps +=
        state->GetPropArray()[i]->RenderOpaqueGeometry(state->GetRenderer());
    }
  }
};
vtkStandardNewMacro(UnnamedPropsPass);

// A render pass that names a prop of the renderer around the pass it delegates to, and notes
// which prop is named once that pass is done.
class NamingPass : public vtkRenderPass
{
public:
  static NamingPass* New();
  vtkTypeMacro(NamingPass, vtkRenderPass);

  void Render(const vtkRenderState* state) override
  {
    state->GetRenderer()->SetCurrentProp(this->Named);
    this->Delegate->Render(state);
    this->NumberOfRenderedProps = this->Delegate->GetNumberOfRenderedProps();
    this->After = state->GetRenderer()->GetCurrentProp();
    state->GetRenderer()->SetCurrentProp(nullptr);
  }

  vtkRenderPass* Delegate = nullptr;
  vtkProp* Named = nullptr;
  vtkProp* After = nullptr;
};
vtkStandardNewMacro(NamingPass);

// One slice in a renderer, set up for the comparison.
struct Scene
{
  vtkNew<vtkImageResliceMapper> Mapper;
  vtkNew<vtkImageSlice> Slice;
  vtkNew<vtkRenderer> Renderer;
  vtkNew<vtkRenderWindow> Window;

  explicit Scene(vtkImageData* image)
  {
    this->Mapper->SetInputData(image);
    ConfigureForComparison(this->Mapper);
    this->Slice->SetMapper(this->Mapper);
    vtkImageProperty* property = this->Slice->GetProperty();
    property->SetInterpolationTypeToLinear();
    property->SetColorWindow(2.0 * Amplitude(VTK_SHORT));
    property->SetColorLevel(Middle(VTK_SHORT, 1000.0));

    this->Renderer->SetBackground(Background[0], Background[1], Background[2]);
    this->Window->SetMultiSamples(0);
    this->Window->SetSize(220, 190);
    this->Window->AddRenderer(this->Renderer);
    vtkCamera* camera = this->Renderer->GetActiveCamera();
    camera->ParallelProjectionOn();
  }

  // Call once the props are in the renderer.
  void PlaceCamera()
  {
    vtkCamera* camera = this->Renderer->GetActiveCamera();
    this->Renderer->ResetCamera();
    camera->Azimuth(30.0);
    camera->Elevation(20.0);
    camera->OrthogonalizeViewUp();
    this->Renderer->ResetCameraClippingRange();
  }

  bool SlicedOnGPU(const std::string& name)
  {
    auto* mapper = vtkWebGPUImageResliceMapper::SafeDownCast(this->Mapper);
    if (mapper == nullptr || !mapper->GetGPUResliceActive())
    {
      std::cout << "FAILED " << name << ": the image was not sliced on the GPU\n";
      return false;
    }
    return true;
  }
};

// Whether the frame holds nothing but the background of the renderer.
bool IsBackground(const std::string& name, vtkRenderWindow* window)
{
  const int* size = window->GetSize();
  vtkNew<vtkUnsignedCharArray> pixels;
  window->GetPixelData(0, 0, size[0] - 1, size[1] - 1, /*front=*/1, pixels);
  vtkIdType drawn = 0;
  for (vtkIdType i = 0; i < pixels->GetNumberOfTuples(); ++i)
  {
    for (int c = 0; c < 3; ++c)
    {
      if (std::abs(pixels->GetTypedComponent(i, c) - 255.0 * Background[c]) > 1.5)
      {
        ++drawn;
        break;
      }
    }
  }
  std::cout << (drawn == 0 ? "passed " : "FAILED ") << name << ": " << drawn
            << " pixels are not background\n";
  return drawn == 0;
}

// Whether a frame in which nothing changed replays the render bundle of the renderer instead
// of recording it again.
bool BundleIsReused(const std::string& name, Scene& scene)
{
  auto* renderer = vtkWebGPURenderer::SafeDownCast(scene.Renderer);
  if (renderer == nullptr || !renderer->GetUseRenderBundles())
  {
    return true;
  }
  scene.Window->Render();
  scene.Window->Render();
  const bool reused = !renderer->GetRebuildRenderBundle();
  std::cout << (reused ? "passed " : "FAILED ") << name
            << ": an unchanged frame replays the render bundle\n";
  return reused;
}

bool TestOpacityAndBacking()
{
  auto image = MakeImage(VTK_SHORT, 1, 1000.0);
  Scene scene(image);
  scene.Renderer->AddViewProp(scene.Slice);
  scene.PlaceCamera();
  vtkImageProperty* property = scene.Slice->GetProperty();

  bool passed = true;
  property->SetOpacity(0.6);
  scene.Window->Render();
  passed &= scene.SlicedOnGPU("opacity") && CompareWithCPU("opacity", scene.Window, scene.Slice);

  property->BackingOn();
  property->SetBackingColor(0.8, 0.1, 0.1);
  scene.Window->Render();
  passed &= CompareWithCPU("opacity over a backing", scene.Window, scene.Slice);

  property->SetOpacity(1.0);
  scene.Window->Render();
  passed &= CompareWithCPU("opaque over a backing", scene.Window, scene.Slice);
  return passed;
}

bool TestBackground()
{
  auto image = MakeImage(VTK_SHORT, 1, 1000.0);
  Scene scene(image);
  scene.Renderer->AddViewProp(scene.Slice);
  scene.PlaceCamera();
  scene.Mapper->BackgroundOn();

  // The filter of the superclass fills its whole output with the background color, so every
  // pixel of the window counts as inside, the outline of the image included.
  Comparison comparison;
  comparison.MinimumInside = 30000;
  comparison.MinimumOutside = 0;
  comparison.AllowedOutliers = 0.001;

  bool passed = true;
  scene.Window->Render();
  passed &= scene.SlicedOnGPU("background") &&
    CompareWithCPU("black background", scene.Window, scene.Slice, comparison);

  // With a lookup table the background has the color of the bottom of its range.
  vtkNew<vtkLookupTable> table;
  table->SetNumberOfTableValues(64);
  table->SetHueRange(0.0, 0.66);
  table->Build();
  scene.Slice->GetProperty()->SetLookupTable(table);
  scene.Window->Render();
  passed &= CompareWithCPU("lookup table background", scene.Window, scene.Slice, comparison);

  // The background is as opaque as the prop.
  scene.Slice->GetProperty()->SetOpacity(0.5);
  scene.Window->Render();
  passed &= CompareWithCPU("half transparent background", scene.Window, scene.Slice, comparison);
  scene.Slice->GetProperty()->SetOpacity(1.0);

  // And as opaque as the lookup table makes the bottom of its range, which here is not at all:
  // the background of the renderer shows around the image.
  table->SetTableValue(0, 1.0, 0.0, 0.0, 0.0);
  scene.Window->Render();
  Comparison around;
  around.MinimumInside = 4000;
  around.AllowedOutliers = 0.001;
  passed &= CompareWithCPU("transparent background", scene.Window, scene.Slice, around);
  return passed;
}

// The squares have to be where the superclass puts them, or an application that changes from
// one path to the other sees them jump. The image is rotated and the camera looks at it from
// the side, so the slice coordinates and the coordinates of the reslice output differ.
bool TestCheckerboard()
{
  auto image = MakeImage(VTK_SHORT, 1, 1000.0);
  Scene scene(image);
  scene.Renderer->AddViewProp(scene.Slice);
  scene.PlaceCamera();
  vtkImageProperty* property = scene.Slice->GetProperty();
  property->CheckerboardOn();

  struct Pattern
  {
    const char* Name;
    double Spacing[2];
    double Offset[2];
  };
  const Pattern patterns[] = {
    { "checkerboard", { 11.0, 7.5 }, { 0.3, 0.15 } },
    { "checkerboard at the focal point", { 9.0, 13.0 }, { 0.0, 0.0 } },
    // Squares without a width are as wide as the pattern can be: one edge, at the offset.
    { "checkerboard without a width", { 0.0, 10.0 }, { 0.0, 0.25 } },
  };
  bool passed = true;
  for (const Pattern& pattern : patterns)
  {
    property->SetCheckerboardSpacing(pattern.Spacing[0], pattern.Spacing[1]);
    property->SetCheckerboardOffset(pattern.Offset[0], pattern.Offset[1]);
    scene.Window->Render();
    if (!scene.SlicedOnGPU(pattern.Name))
    {
      return false;
    }

    // The colors of the reslice filter, with the squares taken out by the superclass itself.
    Layer layer = MakeLayer(scene.Window, scene.Slice);
    if (layer.Colors == nullptr)
    {
      return false;
    }
    vtkImageResliceToColors* reslice = scene.Mapper->GetImageReslice();
    vtkImageData* output = reslice->GetOutput();
    const auto checkerboardImage = &CheckerboardAccess::CheckerboardImage;
    (scene.Mapper.Get()->*checkerboardImage)(output, scene.Renderer->GetActiveCamera(), property);
    // A hidden square next to the outline of the image would hide the outline from the
    // comparison, which leaves outlines out.
    layer.Whole = vtkSmartPointer<vtkUnsignedCharArray>::New();
    layer.Whole->DeepCopy(layer.Colors);
    layer.Colors->DeepCopy(output->GetPointData()->GetScalars());
    // The output is no longer what the filter computes.
    reslice->Modified();

    // The squares are small, so their outlines leave fewer pixels to compare.
    Comparison comparison;
    comparison.MinimumInside = 2000;
    passed &= CompareLayers(pattern.Name, scene.Window, { layer }, comparison);

    // That comparison leaves the outlines of the squares out, and a pattern that is a pixel
    // off only differs there. So every pixel well inside the image also has to be hidden, or
    // not, as the superclass has it. A hidden pixel shows the background of the renderer,
    // which is not a gray and so not a color of the image.
    const int* size = scene.Window->GetSize();
    vtkNew<vtkUnsignedCharArray> drawn;
    scene.Window->GetPixelData(0, 0, size[0] - 1, size[1] - 1, /*front=*/1, drawn);
    std::size_t inside = 0;
    std::size_t misplaced = 0;
    for (int y = 1; y + 1 < size[1]; ++y)
    {
      for (int x = 1; x + 1 < size[0]; ++x)
      {
        bool surrounded = true;
        for (int dy = -1; dy <= 1 && surrounded; ++dy)
        {
          for (int dx = -1; dx <= 1 && surrounded; ++dx)
          {
            const vtkIdType neighbor = static_cast<vtkIdType>(y + dy) * size[0] + x + dx;
            surrounded = layer.Whole->GetTypedComponent(neighbor, 3) != 0;
          }
        }
        if (!surrounded)
        {
          continue;
        }
        const vtkIdType pixel = static_cast<vtkIdType>(y) * size[0] + x;
        bool background = true;
        for (int c = 0; c < 3; ++c)
        {
          background &= std::abs(drawn->GetTypedComponent(pixel, c) - 255.0 * Background[c]) <= 1.5;
        }
        ++inside;
        misplaced += background != (layer.Colors->GetTypedComponent(pixel, 3) == 0) ? 1 : 0;
      }
    }
    // A square edge that falls on the middle of a pixel may go either way in 32 bit floats.
    const std::size_t allowed = inside / 500;
    const bool placed = inside >= 4000 && misplaced <= allowed;
    std::cout << (placed ? "passed " : "FAILED ") << pattern.Name
              << ", outlines of the squares: " << misplaced << " of " << inside
              << " pixels inside the image are in the wrong square (" << allowed << " allowed)\n";
    passed &= placed;
  }
  return passed;
}

bool TestClippingPlane()
{
  auto image = MakeImage(VTK_SHORT, 1, 1000.0);
  Scene scene(image);
  scene.Renderer->AddViewProp(scene.Slice);
  scene.PlaceCamera();

  // A plane through the focal point that cuts the window at an angle.
  vtkCamera* camera = scene.Renderer->GetActiveCamera();
  vtkMatrix4x4* view = camera->GetViewTransformMatrix();
  const double right[3] = { view->GetElement(0, 0), view->GetElement(0, 1),
    view->GetElement(0, 2) };
  const double up[3] = { view->GetElement(1, 0), view->GetElement(1, 1), view->GetElement(1, 2) };
  double focalPoint[3];
  camera->GetFocalPoint(focalPoint);
  double normal[3];
  for (int i = 0; i < 3; ++i)
  {
    normal[i] = 0.8 * right[i] + 0.6 * up[i];
  }
  vtkNew<vtkPlane> plane;
  plane->SetOrigin(focalPoint[0] + 3.0 * normal[0], focalPoint[1] + 3.0 * normal[1],
    focalPoint[2] + 3.0 * normal[2]);
  plane->SetNormal(normal);
  scene.Mapper->AddClippingPlane(plane);
  scene.Window->Render();
  if (!scene.SlicedOnGPU("clipping plane"))
  {
    return false;
  }

  // The CPU knows nothing of the plane, so take away the pixels behind it here.
  Layer layer = MakeLayer(scene.Window, scene.Slice);
  if (layer.Colors == nullptr)
  {
    return false;
  }
  const int* size = scene.Window->GetSize();
  const double* pixel = scene.Mapper->GetImageReslice()->GetOutputSpacing();
  for (int y = 0; y < size[1]; ++y)
  {
    for (int x = 0; x < size[0]; ++x)
    {
      const double dx = (x - 0.5 * size[0] + 0.5) * pixel[0];
      const double dy = (y - 0.5 * size[1] + 0.5) * pixel[1];
      // The distance to the plane, which lies three units from the focal point.
      const double distance = 0.8 * dx + 0.6 * dy - 3.0;
      if (distance < 0.0)
      {
        layer.Colors->SetTypedComponent(static_cast<vtkIdType>(y) * size[0] + x, 3, 0);
      }
    }
  }
  Comparison comparison;
  comparison.MinimumInside = 2000;
  return CompareLayers("clipping plane", scene.Window, { layer }, comparison);
}

bool TestImageStack()
{
  // A gray image below, and a smaller one in color and half transparent on top of it.
  auto lower = MakeImage(VTK_SHORT, 1, 1000.0);
  const int upperDimensions[3] = { 22, 30, 28 };
  auto upper = MakeImage(VTK_UNSIGNED_SHORT, 1, 5000.0, upperDimensions);

  Scene scene(lower);
  scene.Slice->GetProperty()->SetLayerNumber(0);

  vtkNew<vtkImageResliceMapper> upperMapper;
  upperMapper->SetInputData(upper);
  ConfigureForComparison(upperMapper);
  vtkNew<vtkImageSlice> upperSlice;
  upperSlice->SetMapper(upperMapper);
  vtkImageProperty* upperProperty = upperSlice->GetProperty();
  upperProperty->SetInterpolationTypeToLinear();
  upperProperty->SetColorWindow(2.0 * Amplitude(VTK_UNSIGNED_SHORT));
  upperProperty->SetColorLevel(Middle(VTK_UNSIGNED_SHORT, 5000.0));
  vtkNew<vtkLookupTable> table;
  table->SetNumberOfTableValues(64);
  table->SetHueRange(0.0, 0.66);
  table->Build();
  upperProperty->SetLookupTable(table);
  upperProperty->SetOpacity(0.5);
  upperProperty->SetLayerNumber(1);

  vtkNew<vtkImageStack> stack;
  stack->AddImage(scene.Slice);
  stack->AddImage(upperSlice);
  scene.Renderer->AddViewProp(stack);
  scene.PlaceCamera();

  Comparison comparison;
  comparison.AllowedOutliers = 0.001;
  const auto compare = [&](const std::string& name)
  {
    scene.Window->Render();
    auto* upperWebGPU = vtkWebGPUImageResliceMapper::SafeDownCast(upperMapper);
    if (!scene.SlicedOnGPU(name) || upperWebGPU == nullptr || !upperWebGPU->GetGPUResliceActive())
    {
      std::cout << "FAILED " << name << ": an image of the stack was not sliced on the GPU\n";
      return false;
    }
    return CompareLayers(name, scene.Window,
      { MakeLayer(scene.Window, scene.Slice), MakeLayer(scene.Window, upperSlice) }, comparison);
  };

  bool passed = compare("image stack");
  passed &= BundleIsReused("image stack", scene);

  // The backing of the lower image shows through it once it is transparent.
  scene.Slice->GetProperty()->SetOpacity(0.7);
  scene.Slice->GetProperty()->BackingOn();
  scene.Slice->GetProperty()->SetBackingColor(0.1, 0.7, 0.2);
  passed &= compare("image stack with a backing");

  // The order of the layers decides what is on top, not the order the images were added in.
  scene.Slice->GetProperty()->BackingOff();
  scene.Slice->GetProperty()->SetOpacity(1.0);
  scene.Slice->GetProperty()->SetLayerNumber(1);
  upperProperty->SetLayerNumber(0);
  scene.Window->Render();
  passed &= CompareLayers("image stack with the layers swapped", scene.Window,
    { MakeLayer(scene.Window, upperSlice), MakeLayer(scene.Window, scene.Slice) }, comparison);

  // An image that leaves the stack leaves the frame.
  stack->RemoveImage(scene.Slice);
  scene.Window->Render();
  // What is left is the smaller image.
  Comparison smaller = comparison;
  smaller.MinimumInside = 2000;
  passed &= CompareLayers("image stack with an image removed", scene.Window,
    { MakeLayer(scene.Window, upperSlice) }, smaller);
  stack->AddImage(scene.Slice);
  upperSlice->VisibilityOff();
  scene.Window->Render();
  passed &= CompareLayers(
    "image stack with an image hidden", scene.Window, { MakeLayer(scene.Window, scene.Slice) });

  // With its last image hidden the stack is still a visible prop of the renderer, but it calls
  // no mapper at all.
  scene.Slice->VisibilityOff();
  scene.Window->Render();
  passed &= IsBackground("image stack with every image hidden", scene.Window);
  scene.Slice->VisibilityOn();
  scene.Window->Render();
  passed &= CompareLayers("image stack with an image shown again", scene.Window,
    { MakeLayer(scene.Window, scene.Slice) });
  stack->RemoveImage(scene.Slice);
  scene.Window->Render();
  passed &= IsBackground("image stack with its last visible image removed", scene.Window);
  return passed;
}

// Two images of a stack share one lookup table, each under its own window and level. Each sets
// the range of the table in turn, which modifies the table between the passes of the other.
bool TestSharedTableInStack()
{
  auto lower = MakeImage(VTK_SHORT, 1, 1000.0);
  const int upperDimensions[3] = { 22, 30, 28 };
  auto upper = MakeImage(VTK_UNSIGNED_SHORT, 1, 5000.0, upperDimensions);

  vtkNew<vtkLookupTable> table;
  table->SetNumberOfTableValues(64);
  table->SetHueRange(0.0, 0.66);
  table->Build();

  Scene scene(lower);
  vtkImageProperty* lowerProperty = scene.Slice->GetProperty();
  lowerProperty->SetLookupTable(table);
  lowerProperty->SetLayerNumber(0);

  vtkNew<vtkImageResliceMapper> upperMapper;
  upperMapper->SetInputData(upper);
  ConfigureForComparison(upperMapper);
  vtkNew<vtkImageSlice> upperSlice;
  upperSlice->SetMapper(upperMapper);
  vtkImageProperty* upperProperty = upperSlice->GetProperty();
  upperProperty->SetInterpolationTypeToLinear();
  upperProperty->SetColorWindow(2.0 * Amplitude(VTK_UNSIGNED_SHORT));
  upperProperty->SetColorLevel(Middle(VTK_UNSIGNED_SHORT, 5000.0));
  upperProperty->SetLookupTable(table);
  upperProperty->SetOpacity(0.5);
  upperProperty->SetLayerNumber(1);

  vtkNew<vtkImageStack> stack;
  stack->AddImage(scene.Slice);
  stack->AddImage(upperSlice);
  scene.Renderer->AddViewProp(stack);
  scene.PlaceCamera();
  scene.Window->Render();

  auto* upperWebGPU = vtkWebGPUImageResliceMapper::SafeDownCast(upperMapper);
  if (!scene.SlicedOnGPU("shared table") || upperWebGPU == nullptr ||
    !upperWebGPU->GetGPUResliceActive())
  {
    std::cout << "FAILED shared table: an image of the stack was not sliced on the GPU\n";
    return false;
  }
  // The filter of each mapper maps through the table as it is, so it gets the range of its
  // property before it computes the colors.
  const auto layer = [&](vtkImageSlice* slice)
  {
    vtkImageProperty* property = slice->GetProperty();
    table->SetRange(property->GetColorLevel() - 0.5 * property->GetColorWindow(),
      property->GetColorLevel() + 0.5 * property->GetColorWindow());
    return MakeLayer(scene.Window, slice);
  };
  Comparison comparison;
  comparison.AllowedOutliers = 0.001;
  bool passed = CompareLayers("image stack with a shared lookup table", scene.Window,
    { layer(scene.Slice), layer(upperSlice) }, comparison);
  // Nothing about the colors changes from one frame to the next.
  passed &= BundleIsReused("image stack with a shared lookup table", scene);
  return passed;
}

// Around an image that the superclass would draw with vtkImageSliceMapper, as it does with a
// separate window and level operation, the background is an opaque polygon whatever the opacity
// of the image.
// vtkWebGPURenderWindow::SetWGPUConfiguration() gives the window another device and releases
// the props its renderers hold at that moment. An image that is out of its stack then is not
// one of them, and still has what it made with the first device when it comes back.
bool TestDeviceReplaced()
{
  auto lower = MakeImage(VTK_SHORT, 1, 1000.0);
  const int upperDimensions[3] = { 22, 30, 28 };
  auto upper = MakeImage(VTK_UNSIGNED_SHORT, 1, 5000.0, upperDimensions);

  Scene scene(lower);
  scene.Slice->GetProperty()->SetLayerNumber(0);
  vtkNew<vtkImageResliceMapper> upperMapper;
  upperMapper->SetInputData(upper);
  ConfigureForComparison(upperMapper);
  vtkNew<vtkImageSlice> upperSlice;
  upperSlice->SetMapper(upperMapper);
  vtkImageProperty* upperProperty = upperSlice->GetProperty();
  upperProperty->SetInterpolationTypeToLinear();
  upperProperty->SetColorWindow(2.0 * Amplitude(VTK_UNSIGNED_SHORT));
  upperProperty->SetColorLevel(Middle(VTK_UNSIGNED_SHORT, 5000.0));
  upperProperty->SetOpacity(0.5);
  upperProperty->SetLayerNumber(1);

  vtkNew<vtkImageStack> stack;
  stack->AddImage(scene.Slice);
  stack->AddImage(upperSlice);
  scene.Renderer->AddViewProp(stack);
  scene.PlaceCamera();

  auto* window = vtkWebGPURenderWindow::SafeDownCast(scene.Window);
  auto* upperWebGPU = vtkWebGPUImageResliceMapper::SafeDownCast(upperMapper);
  if (window == nullptr || upperWebGPU == nullptr)
  {
    std::cout << "FAILED device replaced: the factory did not return the WebGPU classes\n";
    return false;
  }
  Comparison comparison;
  comparison.AllowedOutliers = 0.001;
  const auto compare = [&](const std::string& name, bool both)
  {
    scene.Window->Render();
    if (!scene.SlicedOnGPU(name) || (both && !upperWebGPU->GetGPUResliceActive()))
    {
      std::cout << "FAILED " << name << ": an image of the stack was not sliced on the GPU\n";
      return false;
    }
    std::vector<Layer> layers = { MakeLayer(scene.Window, scene.Slice) };
    if (both)
    {
      layers.push_back(MakeLayer(scene.Window, upperSlice));
    }
    return CompareLayers(name, scene.Window, layers, comparison);
  };

  bool passed = compare("stack on the first device", true);
  stack->RemoveImage(upperSlice);
  passed &= compare("stack without its upper image", false);

  vtkNew<vtkWebGPUConfiguration> configuration;
  window->SetWGPUConfiguration(configuration);
  passed &= compare("stack on the second device", false);
  // The upper image returns with a texture, buffers and a pipeline of the first device.
  stack->AddImage(upperSlice);
  passed &= compare("upper image back on the second device", true);
  passed &= compare("stack on the second device, next frame", true);

  // The same with an image that is in the renderer by itself, and with the first device again.
  scene.Renderer->RemoveViewProp(stack);
  stack->RemoveImage(scene.Slice);
  scene.Renderer->AddViewProp(scene.Slice);
  scene.Window->Render();
  passed &= scene.SlicedOnGPU("image by itself") &&
    CompareWithCPU("image by itself", scene.Window, scene.Slice);
  scene.Renderer->RemoveViewProp(scene.Slice);
  scene.Window->Render();
  vtkNew<vtkWebGPUConfiguration> third;
  window->SetWGPUConfiguration(third);
  scene.Window->Render();
  scene.Renderer->AddViewProp(scene.Slice);
  scene.Window->Render();
  passed &= scene.SlicedOnGPU("image back on the third device") &&
    CompareWithCPU("image back on the third device", scene.Window, scene.Slice);
  return passed;
}

// Two viewports of one window that draw with the same mapper, and something that changes between
// them: after the first renderer has encoded its draw call and before the second one prepares
// its own. The window submits both together.
struct TwoViewports
{
  vtkNew<vtkRenderWindow> Window;
  vtkNew<vtkRenderer> Renderers[2];
  vtkNew<vtkCallbackCommand> Observer;
  // Puts the first or the second state in place.
  std::function<void(int)> Change;
  // Called before each frame that is compared, when there is one.
  std::function<void()> BeforeFrame;
  int Current = 0;
  // Whether the second renderer changes anything when it starts.
  bool Enabled = true;

  TwoViewports()
  {
    this->Window->SetMultiSamples(0);
    this->Window->SetSize(200, 100);
    for (int i = 0; i < 2; ++i)
    {
      this->Renderers[i]->SetViewport(0.5 * i, 0.0, 0.5 * (i + 1), 1.0);
      this->Renderers[i]->SetBackground(Background[0], Background[1], Background[2]);
      vtkCamera* camera = this->Renderers[i]->GetActiveCamera();
      camera->ParallelProjectionOn();
      camera->SetFocalPoint(0.0, 0.0, 0.0);
      camera->SetPosition(0.0, 0.0, 20.0);
      camera->SetViewUp(0.0, 1.0, 0.0);
      camera->SetParallelScale(2.0);
      camera->SetClippingRange(1.0, 40.0);
      this->Window->AddRenderer(this->Renderers[i]);
    }
    this->Observer->SetClientData(this);
    this->Observer->SetCallback(
      [](vtkObject*, unsigned long, void* clientData, void*)
      {
        auto* self = static_cast<TwoViewports*>(clientData);
        if (self->Enabled)
        {
          self->Current = 1 - self->Current;
          self->Change(self->Current);
        }
      });
    this->Renderers[1]->AddObserver(vtkCommand::StartEvent, this->Observer);
  }

  // Each frame has to show the state before the change on the left and the one after it on the
  // right, which are gray levels.
  bool Run(const std::string& name, vtkImageResliceMapper* mapper, const unsigned char levels[2])
  {
    auto* webGPUMapper = vtkWebGPUImageResliceMapper::SafeDownCast(mapper);
    this->Current = 0;
    this->Change(0);
    bool passed = true;
    for (int bundles = 1; bundles >= 0; --bundles)
    {
      for (auto& renderer : this->Renderers)
      {
        if (auto* wgpuRenderer = vtkWebGPURenderer::SafeDownCast(renderer))
        {
          wgpuRenderer->SetUseRenderBundles(bundles != 0);
        }
      }
      for (int frame = 0; frame < 4; ++frame)
      {
        if (this->BeforeFrame)
        {
          this->BeforeFrame();
        }
        const int before = this->Current;
        this->Window->Render();
        vtkNew<vtkUnsignedCharArray> pixels;
        this->Window->GetPixelData(0, 0, 199, 99, /*front=*/1, pixels);
        const int left = pixels->GetTypedComponent(50 * 200 + 50, 0);
        const int right = pixels->GetTypedComponent(50 * 200 + 150, 0);
        const bool drawn = webGPUMapper != nullptr && webGPUMapper->GetGPUResliceActive() &&
          std::abs(left - levels[before]) <= 1 && std::abs(right - levels[1 - before]) <= 1;
        std::cout << (drawn ? "passed " : "FAILED ") << name << " between two renderers, "
                  << (bundles != 0 ? "with" : "without") << " render bundles, frame " << frame
                  << ": " << left << " and " << right << " for " << int(levels[before]) << " and "
                  << int(levels[1 - before]) << "\n";
        passed &= drawn;
      }
    }
    return passed;
  }
};

// A renderer that has already encoded its draw call for the frame still names the texture it
// was prepared with, in its render bundle or in the render pass itself. An image of another size
// gets a new texture, and the frame is refused as a whole unless the previous one lives until
// the frame is submitted. An image of the same size could be written into the texture that is
// there, and so could a lookup table of the same width, but the write would get there before
// the frame and the first renderer would show what only the second one should.
bool TestReplacedWithinFrame()
{
  const auto uniform = [](int size, unsigned char value)
  {
    auto image = vtkSmartPointer<vtkImageData>::New();
    image->SetDimensions(size, size, size);
    image->SetOrigin(-0.5 * (size - 1), -0.5 * (size - 1), -0.5 * (size - 1));
    image->AllocateScalars(VTK_UNSIGNED_CHAR, 1);
    auto* values = static_cast<unsigned char*>(image->GetScalarPointer());
    std::fill(values, values + image->GetNumberOfPoints(), value);
    return image;
  };
  const unsigned char levels[2] = { 64, 192 };
  bool passed = true;

  // The image is replaced. Each renderer has a prop of its own, and the mapper a slice plane of
  // its own, since two renderers cannot both have it follow their camera.
  for (const int secondSize : { 10, 8 })
  {
    vtkSmartPointer<vtkImageData> images[2] = { uniform(8, levels[0]),
      uniform(secondSize, levels[1]) };
    vtkNew<vtkImageResliceMapper> mapper;
    vtkNew<vtkImageSlice> slices[2];
    TwoViewports viewports;
    for (int i = 0; i < 2; ++i)
    {
      slices[i]->SetMapper(mapper);
      slices[i]->GetProperty()->SetColorWindow(255.0);
      slices[i]->GetProperty()->SetColorLevel(127.5);
      viewports.Renderers[i]->AddViewProp(slices[i]);
    }
    viewports.Change = [&](int current) { mapper->SetInputData(images[current]); };
    passed &= viewports.Run(
      secondSize == 8 ? "image replaced by one of its size" : "image replaced by a larger one",
      mapper, levels);
  }

  // The voxels of the image change where they are.
  {
    vtkSmartPointer<vtkImageData> image = uniform(8, levels[0]);
    vtkNew<vtkImageResliceMapper> mapper;
    mapper->SetInputData(image);
    vtkNew<vtkImageSlice> slices[2];
    TwoViewports viewports;
    for (int i = 0; i < 2; ++i)
    {
      slices[i]->SetMapper(mapper);
      slices[i]->GetProperty()->SetColorWindow(255.0);
      slices[i]->GetProperty()->SetColorLevel(127.5);
      viewports.Renderers[i]->AddViewProp(slices[i]);
    }
    viewports.Change = [&](int current)
    {
      auto* values = static_cast<unsigned char*>(image->GetScalarPointer());
      std::fill(values, values + image->GetNumberOfPoints(), levels[current]);
      image->GetPointData()->GetScalars()->Modified();
    };
    passed &= viewports.Run("voxels changed", mapper, levels);
  }

  // The prop the first renderer drew is taken out of its vtkImageStack and destroyed before the
  // second renderer prepares. Nothing the mapper keeps for that prop outlives it, but its draw
  // call is encoded and still reads the texture.
  {
    vtkSmartPointer<vtkImageData> images[2] = { uniform(8, levels[0]), uniform(8, levels[1]) };
    vtkNew<vtkImageResliceMapper> mapper;
    vtkNew<vtkImageStack> stack;
    vtkNew<vtkImageSlice> second;
    second->SetMapper(mapper);
    second->GetProperty()->SetColorWindow(255.0);
    second->GetProperty()->SetColorLevel(127.5);
    TwoViewports viewports;
    viewports.Renderers[0]->AddViewProp(stack);
    viewports.Renderers[1]->AddViewProp(second);
    vtkSmartPointer<vtkImageSlice> layer;
    viewports.BeforeFrame = [&]()
    {
      layer = vtkSmartPointer<vtkImageSlice>::New();
      layer->SetMapper(mapper);
      layer->GetProperty()->SetColorWindow(255.0);
      layer->GetProperty()->SetColorLevel(127.5);
      stack->AddImage(layer);
    };
    viewports.Change = [&](int current)
    {
      if (layer != nullptr)
      {
        stack->RemoveImage(layer);
        layer = nullptr;
      }
      mapper->SetInputData(images[current]);
    };
    passed &= viewports.Run("prop destroyed and image replaced by one of its size", mapper, levels);
  }

  // vtkWebGPUComputeOcclusionCuller draws the props of the previous frame ahead of the others
  // and submits them, which gives the window another command encoder between the preparation
  // of a draw call and its recording. A prop that was not in the previous frame is recorded
  // with the new one.
  {
    vtkSmartPointer<vtkImageData> images[2] = { uniform(8, levels[0]), uniform(8, levels[1]) };
    vtkNew<vtkImageResliceMapper> mapper;
    vtkNew<vtkImageSlice> slices[2];
    TwoViewports viewports;
    for (int i = 0; i < 2; ++i)
    {
      slices[i]->SetMapper(mapper);
      slices[i]->GetProperty()->SetColorWindow(255.0);
      slices[i]->GetProperty()->SetColorLevel(127.5);
      viewports.Renderers[i]->AddViewProp(slices[i]);
    }
    if (auto* window = vtkWebGPURenderWindow::SafeDownCast(viewports.Window))
    {
      // The culler uses the device of the window.
      window->Initialize();
      vtkNew<vtkWebGPUComputeOcclusionCuller> culler;
      culler->SetRenderWindow(window);
      viewports.Renderers[0]->GetCullers()->RemoveAllItems();
      viewports.Renderers[0]->GetCullers()->AddItem(culler);
      viewports.BeforeFrame = [&]()
      {
        // A frame without the prop, so that it is new in the next one.
        viewports.Enabled = false;
        slices[0]->VisibilityOff();
        viewports.Window->Render();
        slices[0]->VisibilityOn();
        viewports.Enabled = true;
      };
      viewports.Change = [&](int current) { mapper->SetInputData(images[current]); };
      passed &= viewports.Run(
        "image replaced by one of its size behind an occlusion culler", mapper, levels);
    }
  }

  // The prop gets another lookup table with as many colors. The table belongs to the prop, so
  // this takes one prop that both renderers draw. vtkImageMapper3D reports an error when it is
  // asked for the bounds of such a prop outside of a render, which the culler of a renderer
  // does, so the renderers go without.
  {
    vtkSmartPointer<vtkImageData> image = uniform(8, 100);
    vtkNew<vtkLookupTable> tables[2];
    for (int i = 0; i < 2; ++i)
    {
      tables[i]->SetNumberOfTableValues(16);
      tables[i]->SetRange(0.0, 255.0);
      tables[i]->Build();
      for (int entry = 0; entry < 16; ++entry)
      {
        tables[i]->SetTableValue(entry, levels[i] / 255.0, levels[i] / 255.0, levels[i] / 255.0);
      }
    }
    vtkNew<vtkImageResliceMapper> mapper;
    mapper->SetInputData(image);
    vtkNew<vtkImageSlice> slice;
    slice->SetMapper(mapper);
    slice->GetProperty()->UseLookupTableScalarRangeOn();
    TwoViewports viewports;
    for (auto& renderer : viewports.Renderers)
    {
      renderer->GetCullers()->RemoveAllItems();
      renderer->AddViewProp(slice);
    }
    viewports.Change = [&](int current) { slice->GetProperty()->SetLookupTable(tables[current]); };
    passed &= viewports.Run("lookup table replaced by one of its width", mapper, levels);

    // And one table whose colors change.
    viewports.Change = [&](int current)
    {
      for (int entry = 0; entry < 16; ++entry)
      {
        tables[0]->SetTableValue(
          entry, levels[current] / 255.0, levels[current] / 255.0, levels[current] / 255.0);
      }
      slice->GetProperty()->SetLookupTable(tables[0]);
    };
    passed &= viewports.Run("colors of the lookup table changed", mapper, levels);
  }
  return passed;
}

// vtkWebGPUComputeOcclusionCuller makes a renderer record its props twice in a frame after
// preparing them once: the props of the previous frame ahead of the others, and then all that
// are left. Both recordings have to find the draw call of the slice. With render bundles the
// renderer keeps what the second one recorded, and a bundle without the slice shows nothing
// from the third frame on.
bool TestOcclusionCuller()
{
  const unsigned char level = 64;
  vtkNew<vtkImageData> image;
  image->SetDimensions(8, 8, 8);
  image->SetOrigin(-3.5, -3.5, -3.5);
  image->AllocateScalars(VTK_UNSIGNED_CHAR, 1);
  auto* values = static_cast<unsigned char*>(image->GetScalarPointer());
  std::fill(values, values + image->GetNumberOfPoints(), level);

  bool passed = true;
  for (int bundles = 1; bundles >= 0; --bundles)
  {
    vtkNew<vtkImageResliceMapper> mapper;
    mapper->SetInputData(image);
    auto* webGPUMapper = vtkWebGPUImageResliceMapper::SafeDownCast(mapper);
    vtkNew<vtkImageSlice> slice;
    slice->SetMapper(mapper);
    slice->GetProperty()->SetColorWindow(255.0);
    slice->GetProperty()->SetColorLevel(127.5);
    vtkNew<vtkRenderer> renderer;
    renderer->SetBackground(Background[0], Background[1], Background[2]);
    renderer->AddViewProp(slice);
    vtkCamera* camera = renderer->GetActiveCamera();
    camera->ParallelProjectionOn();
    camera->SetFocalPoint(0.0, 0.0, 0.0);
    camera->SetPosition(0.0, 0.0, 20.0);
    camera->SetViewUp(0.0, 1.0, 0.0);
    camera->SetParallelScale(2.0);
    camera->SetClippingRange(1.0, 40.0);
    vtkNew<vtkRenderWindow> window;
    window->SetMultiSamples(0);
    window->SetSize(100, 100);
    window->AddRenderer(renderer);
    auto* wgpuWindow = vtkWebGPURenderWindow::SafeDownCast(window);
    auto* wgpuRenderer = vtkWebGPURenderer::SafeDownCast(renderer);
    if (wgpuWindow == nullptr || wgpuRenderer == nullptr)
    {
      continue;
    }
    // The culler uses the device of the window.
    wgpuWindow->Initialize();
    vtkNew<vtkWebGPUComputeOcclusionCuller> culler;
    culler->SetRenderWindow(wgpuWindow);
    renderer->GetCullers()->RemoveAllItems();
    renderer->GetCullers()->AddItem(culler);
    wgpuRenderer->SetUseRenderBundles(bundles != 0);

    for (int frame = 0; frame < 6; ++frame)
    {
      window->Render();
      vtkNew<vtkUnsignedCharArray> pixels;
      window->GetPixelData(0, 0, 99, 99, /*front=*/1, pixels);
      const int center = pixels->GetTypedComponent(50 * 100 + 50, 0);
      const bool drawn = webGPUMapper != nullptr && webGPUMapper->GetGPUResliceActive() &&
        std::abs(center - level) <= 1;
      std::cout << (drawn ? "passed " : "FAILED ") << "slice behind an occlusion culler, "
                << (bundles != 0 ? "with" : "without") << " render bundles, frame " << frame << ": "
                << center << " for " << int(level) << "\n";
      passed &= drawn;
    }
  }
  return passed;
}

// The two recordings behind vtkWebGPUComputeOcclusionCuller need not visit the same props. A
// vtkImageStack that was hidden in the previous frame is left out of the first one. When that
// stack shares its slice with another one, each recording still has to draw each stack with
// the draw call that was prepared for it, or the stacks trade places in the frame. The second
// stack is drawn over the first, so it is the one a selection finds.
bool TestOcclusionCullerWithSharedSlice()
{
  vtkNew<vtkImageData> image;
  image->SetDimensions(8, 8, 8);
  image->SetOrigin(-3.5, -3.5, -3.5);
  image->AllocateScalars(VTK_UNSIGNED_CHAR, 1);
  auto* values = static_cast<unsigned char*>(image->GetScalarPointer());
  std::fill(values, values + image->GetNumberOfPoints(), 64);

  bool passed = true;
  struct Configuration
  {
    bool WithCuller;
    bool WithBundles;
  };
  const Configuration configurations[] = { { false, true }, { true, true }, { true, false } };
  for (const auto& configuration : configurations)
  {
    vtkNew<vtkImageResliceMapper> mapper;
    mapper->SetInputData(image);
    // A mapper that asks for its renderer outside of a render, as one that resamples to the
    // pixels of the screen does, refuses a prop that is reached in more than one way.
    mapper->ResampleToScreenPixelsOff();
    auto* webGPUMapper = vtkWebGPUImageResliceMapper::SafeDownCast(mapper);
    vtkNew<vtkImageSlice> slice;
    slice->SetMapper(mapper);
    slice->GetProperty()->SetColorWindow(255.0);
    slice->GetProperty()->SetColorLevel(127.5);
    vtkNew<vtkImageStack> stacks[2];
    vtkNew<vtkRenderer> renderer;
    renderer->SetBackground(Background[0], Background[1], Background[2]);
    stacks[0]->AddImage(slice);
    renderer->AddViewProp(stacks[0]);
    vtkCamera* camera = renderer->GetActiveCamera();
    camera->ParallelProjectionOn();
    camera->SetFocalPoint(0.0, 0.0, 0.0);
    camera->SetPosition(0.0, 0.0, 20.0);
    camera->SetViewUp(0.0, 1.0, 0.0);
    camera->SetParallelScale(2.0);
    camera->SetClippingRange(1.0, 40.0);
    vtkNew<vtkRenderWindow> window;
    window->SetMultiSamples(0);
    window->SetSize(100, 100);
    window->AddRenderer(renderer);
    auto* wgpuWindow = vtkWebGPURenderWindow::SafeDownCast(window);
    auto* wgpuRenderer = vtkWebGPURenderer::SafeDownCast(renderer);
    if (wgpuWindow == nullptr || wgpuRenderer == nullptr)
    {
      continue;
    }
    vtkNew<vtkWebGPUComputeOcclusionCuller> culler;
    if (configuration.WithCuller)
    {
      // The culler uses the device of the window.
      wgpuWindow->Initialize();
      culler->SetRenderWindow(wgpuWindow);
      renderer->GetCullers()->RemoveAllItems();
      renderer->GetCullers()->AddItem(culler);
    }
    wgpuRenderer->SetUseRenderBundles(configuration.WithBundles);

    // Select the cells in the middle of the scene after each display frame.
    const auto check = [&](const std::string& when)
    {
      window->Render();
      vtkNew<vtkHardwareSelector> selector;
      selector->SetRenderer(renderer);
      selector->SetFieldAssociation(vtkDataObject::FIELD_ASSOCIATION_CELLS);
      selector->SetArea(49, 49, 51, 51);
      auto selection = vtk::TakeSmartPointer(selector->Select());
      vtkObjectBase* found = selection != nullptr && selection->GetNumberOfNodes() == 1
        ? selection->GetNode(0)->GetProperties()->Get(vtkSelectionNode::PROP())
        : nullptr;
      const bool right =
        webGPUMapper != nullptr && webGPUMapper->GetGPUResliceActive() && found == stacks[1].Get();
      std::cout << (right ? "passed " : "FAILED ") << "slice in two stacks "
                << (configuration.WithCuller ? "behind an occlusion culler, "
                                             : "without a culler, ")
                << (configuration.WithBundles ? "with render bundles, "
                                              : "without render bundles, ")
                << when << ": the selection finds "
                << (found == stacks[1].Get()      ? "the second stack"
                       : found == stacks[0].Get() ? "the first stack"
                                                  : "neither stack")
                << "\n";
      return right;
    };
    // The mapper asks for its renderer when its pipeline information is first made, which the
    // renderer does for the bounds before it draws. One stack holds the slice until then. The
    // second stack is not in the renderer while it is empty: the culler reads the bounds of
    // every prop, and an empty stack has none.
    window->Render();
    stacks[1]->AddImage(slice);
    renderer->AddViewProp(stacks[1]);
    passed &= check("first frame");
    passed &= check("second frame");
    for (int reveal = 0; reveal < 3; ++reveal)
    {
      stacks[1]->VisibilityOff();
      window->Render();
      stacks[1]->VisibilityOn();
      passed &= check("second stack shown again");
      passed &= check("the frame after");
    }
  }
  return passed;
}

// A vtkRenderPass set on the renderer calls the props itself when the frame is recorded. Two
// vtkImageStack objects that share a slice still have to be drawn with a draw call each, in
// their places among the other props. vtkDefaultPass names the prop it renders, also when it
// leaves out the props that lack a key. A pass that calls the props without naming them gets
// the draw calls in the order they were prepared in. The stacks lie side by side here, and an
// image that is drawn between them lies over the first. Stacks with different matrices make
// vtkImageMapper3D report an error when a culler asks for the bounds of the slice, so the
// renderer goes without cullers.
bool TestSharedSliceThroughRenderPass()
{
  const auto uniform = [](unsigned char value)
  {
    auto image = vtkSmartPointer<vtkImageData>::New();
    image->SetDimensions(4, 4, 4);
    image->SetOrigin(-1.5, -1.5, -1.5);
    image->AllocateScalars(VTK_UNSIGNED_CHAR, 1);
    auto* values = static_cast<unsigned char*>(image->GetScalarPointer());
    std::fill(values, values + image->GetNumberOfPoints(), value);
    return image;
  };
  const int shared = 64;
  const int between = 192;
  const int background = static_cast<int>(255.0 * Background[0] + 0.5);

  enum PassKind
  {
    NoPass,
    DefaultPass,
    // Only the second stack has the key the pass asks for.
    FilteredPass,
    UnnamedPass
  };
  struct Configuration
  {
    const char* Name;
    PassKind Pass;
    bool SecondStack;
    // The first frame is sliced on the CPU, with the first stack alone.
    bool StartOnCPU;
    int Left;
    int Right;
  };
  const Configuration configurations[] = {
    { "without a render pass", NoPass, true, false, between, shared },
    { "through a render pass", DefaultPass, true, false, between, shared },
    { "through a render pass that leaves out all but the second stack", FilteredPass, true, false,
      background, shared },
    { "through a render pass that does not name the props", UnnamedPass, true, false, between,
      shared },
    { "through such a pass after a frame on the CPU", UnnamedPass, true, true, between, shared },
    { "in one stack only, through a render pass", DefaultPass, false, false, between, background },
  };

  bool passed = true;
  for (const Configuration& configuration : configurations)
  {
    for (const bool withBundles : { true, false })
    {
      vtkNew<vtkImageResliceMapper> mapper;
      mapper->SetInputData(uniform(static_cast<unsigned char>(shared)));
      mapper->ResampleToScreenPixelsOff();
      mapper->SetUseGPUReslice(!configuration.StartOnCPU);
      auto* webGPUMapper = vtkWebGPUImageResliceMapper::SafeDownCast(mapper);
      vtkNew<vtkImageSlice> slice;
      slice->SetMapper(mapper);
      slice->GetProperty()->SetColorWindow(255.0);
      slice->GetProperty()->SetColorLevel(127.5);
      vtkNew<vtkImageResliceMapper> betweenMapper;
      betweenMapper->SetInputData(uniform(static_cast<unsigned char>(between)));
      vtkNew<vtkImageSlice> betweenSlice;
      betweenSlice->SetMapper(betweenMapper);
      betweenSlice->GetProperty()->SetColorWindow(255.0);
      betweenSlice->GetProperty()->SetColorLevel(127.5);
      betweenSlice->SetPosition(-2.5, 0.0, 0.0);
      vtkNew<vtkImageStack> stacks[2];
      vtkNew<vtkRenderer> renderer;
      renderer->SetBackground(Background[0], Background[1], Background[2]);
      renderer->GetCullers()->RemoveAllItems();
      stacks[0]->SetPosition(-2.5, 0.0, 0.0);
      stacks[1]->SetPosition(2.5, 0.0, 0.0);
      renderer->AddViewProp(stacks[0]);
      renderer->AddViewProp(betweenSlice);
      renderer->AddViewProp(stacks[1]);
      stacks[0]->AddImage(slice);

      vtkNew<vtkInformation> keys;
      keys->Set(KeyFilterPass::Shown(), 1);
      stacks[1]->SetPropertyKeys(keys);
      vtkNew<vtkOpaquePass> opaque;
      vtkNew<KeyFilterPass> filter;
      filter->Delegate = opaque;
      filter->Keys = configuration.Pass == FilteredPass ? keys.Get() : nullptr;
      vtkNew<UnnamedPropsPass> unnamed;
      vtkNew<vtkCameraPass> cameraPass;
      if (configuration.Pass == UnnamedPass)
      {
        cameraPass->SetDelegatePass(unnamed);
      }
      else
      {
        cameraPass->SetDelegatePass(filter);
      }
      if (configuration.Pass != NoPass)
      {
        renderer->SetPass(cameraPass);
      }
      vtkCamera* camera = renderer->GetActiveCamera();
      camera->ParallelProjectionOn();
      camera->SetFocalPoint(0.0, 0.0, 0.0);
      camera->SetPosition(0.0, 0.0, 20.0);
      camera->SetViewUp(0.0, 1.0, 0.0);
      camera->SetParallelScale(2.5);
      camera->SetClippingRange(1.0, 40.0);
      vtkNew<vtkRenderWindow> window;
      window->SetMultiSamples(0);
      window->SetSize(200, 100);
      window->AddRenderer(renderer);
      if (auto* wgpuRenderer = vtkWebGPURenderer::SafeDownCast(renderer))
      {
        wgpuRenderer->SetUseRenderBundles(withBundles);
      }
      // The mapper asks for its renderer when its pipeline information is first made. One
      // stack holds the slice until then.
      window->Render();
      mapper->UseGPUResliceOn();
      if (configuration.SecondStack)
      {
        stacks[1]->AddImage(slice);
      }

      for (int frame = 0; frame < 3; ++frame)
      {
        window->Render();
        vtkNew<vtkUnsignedCharArray> pixels;
        window->GetPixelData(0, 0, 199, 99, /*front=*/1, pixels);
        const int left = pixels->GetTypedComponent(50 * 200 + 50, 0);
        const int right = pixels->GetTypedComponent(50 * 200 + 150, 0);
        const bool drawn = webGPUMapper != nullptr && webGPUMapper->GetGPUResliceActive() &&
          std::abs(left - configuration.Left) <= 1 && std::abs(right - configuration.Right) <= 1;
        std::cout << (drawn ? "passed " : "FAILED ") << "slice in two stacks side by side, "
                  << configuration.Name << ", " << (withBundles ? "with" : "without")
                  << " render bundles, frame " << frame << ": " << left << " and " << right
                  << " for " << configuration.Left << " and " << configuration.Right << "\n";
        passed &= drawn;
      }
    }
  }
  return passed;
}

// vtkDefaultPass names each prop it renders, and afterwards names again what was named before,
// which a pass that delegates to it may need.
bool TestDefaultPassRestoresCurrentProp()
{
  auto image = MakeImage(VTK_SHORT, 1, 1000.0);
  Scene scene(image);
  scene.Renderer->AddViewProp(scene.Slice);
  scene.PlaceCamera();
  vtkNew<vtkOpaquePass> opaque;
  vtkNew<NamingPass> naming;
  naming->Delegate = opaque;
  naming->Named = scene.Slice;
  vtkNew<vtkCameraPass> cameraPass;
  cameraPass->SetDelegatePass(naming);
  scene.Renderer->SetPass(cameraPass);
  scene.Window->Render();
  const bool restored = naming->After == scene.Slice;
  std::cout << (restored ? "passed " : "FAILED ")
            << "vtkDefaultPass names again the prop that was named before it\n";
  scene.Renderer->SetPass(nullptr);
  return restored && scene.SlicedOnGPU("prop named around vtkOpaquePass");
}

bool TestBackgroundPolygon()
{
  auto image = MakeImage(VTK_SHORT, 1, 1000.0);
  Scene scene(image);
  scene.Renderer->AddViewProp(scene.Slice);
  scene.PlaceCamera();
  scene.Mapper->BackgroundOn();
  scene.Mapper->SeparateWindowLevelOperationOn();
  scene.Slice->GetProperty()->SetOpacity(0.5);
  scene.Window->Render();

  const int* size = scene.Window->GetSize();
  vtkNew<vtkUnsignedCharArray> pixels;
  scene.Window->GetPixelData(0, 0, size[0] - 1, size[1] - 1, /*front=*/1, pixels);
  vtkIdType black = 0;
  vtkIdType blended = 0;
  for (vtkIdType i = 0; i < pixels->GetNumberOfTuples(); ++i)
  {
    const int sum = pixels->GetTypedComponent(i, 0) + pixels->GetTypedComponent(i, 1) +
      pixels->GetTypedComponent(i, 2);
    bool halfBackground = true;
    for (int c = 0; c < 3; ++c)
    {
      halfBackground &= std::abs(pixels->GetTypedComponent(i, c) - 127.5 * Background[c]) <= 2.0;
    }
    black += sum <= 3 ? 1 : 0;
    blended += halfBackground ? 1 : 0;
  }
  const bool opaque = black > 20000 && blended == 0;
  std::cout << (opaque ? "passed " : "FAILED ") << "background polygon: " << black
            << " black pixels, " << blended << " show the renderer through the background\n";
  return scene.SlicedOnGPU("background polygon") && opaque;
}

// A prop that moves to the translucent props of the renderer is drawn after the opaque ones,
// and so over a wall behind it that was hidden by its depth before.
bool TestForceTranslucent()
{
  auto image = MakeImage(VTK_SHORT, 1, 1000.0);
  Scene scene(image);
  scene.Slice->GetProperty()->SetOpacity(0.5);
  scene.Renderer->AddViewProp(scene.Slice);
  scene.PlaceCamera();

  vtkCamera* camera = scene.Renderer->GetActiveCamera();
  double focalPoint[3];
  double direction[3];
  camera->GetFocalPoint(focalPoint);
  camera->GetDirectionOfProjection(direction);
  vtkNew<vtkPlaneSource> wallSource;
  wallSource->SetOrigin(-400.0, -400.0, 0.0);
  wallSource->SetPoint1(400.0, -400.0, 0.0);
  wallSource->SetPoint2(-400.0, 400.0, 0.0);
  wallSource->SetCenter(focalPoint[0] + 60.0 * direction[0], focalPoint[1] + 60.0 * direction[1],
    focalPoint[2] + 60.0 * direction[2]);
  wallSource->SetNormal(direction);
  vtkNew<vtkPolyDataMapper> wallMapper;
  wallMapper->SetInputConnection(wallSource->GetOutputPort());
  vtkNew<vtkActor> wall;
  wall->SetMapper(wallMapper);
  wall->GetProperty()->SetColor(1.0, 0.0, 0.0);
  wall->GetProperty()->SetAmbient(1.0);
  wall->GetProperty()->SetDiffuse(0.0);
  scene.Renderer->AddViewProp(wall);

  const auto capture = [&]()
  {
    scene.Renderer->ResetCameraClippingRange();
    scene.Window->Render();
    scene.Window->Render();
    const int* size = scene.Window->GetSize();
    auto pixels = vtkSmartPointer<vtkUnsignedCharArray>::New();
    scene.Window->GetPixelData(0, 0, size[0] - 1, size[1] - 1, /*front=*/1, pixels);
    return pixels;
  };
  auto before = capture();
  scene.Slice->ForceTranslucentOn();
  auto after = capture();

  // Before, the image was blended with the background of the renderer and its depth hid the
  // wall. After, it is blended with the red wall.
  vtkIdType redder = 0;
  for (vtkIdType i = 0; i < after->GetNumberOfTuples(); ++i)
  {
    redder += after->GetTypedComponent(i, 0) > before->GetTypedComponent(i, 0) + 40 ? 1 : 0;
  }
  const bool moved = redder > 4000;
  std::cout << (moved ? "passed " : "FAILED ") << "forced translucent: " << redder
            << " pixels of the image show the wall behind it\n";
  return moved;
}

// A prop in two stacks is drawn twice, and taking it out of one of them leaves one draw call.
bool TestPropInTwoStacks()
{
  auto image = MakeImage(VTK_SHORT, 1, 1000.0);
  Scene scene(image);
  scene.Slice->GetProperty()->SetOpacity(0.5);
  vtkNew<vtkImageStack> first;
  vtkNew<vtkImageStack> second;
  first->AddImage(scene.Slice);
  scene.Renderer->AddViewProp(first);
  scene.Renderer->AddViewProp(second);
  scene.PlaceCamera();
  // A mapper that follows the camera refuses a prop that is reached in more than one way, so
  // the slice plane is fixed here, where the camera put it.
  vtkCamera* camera = scene.Renderer->GetActiveCamera();
  double normal[3];
  camera->GetDirectionOfProjection(normal);
  vtkMath::MultiplyScalar(normal, -1.0);
  scene.Mapper->SliceFacesCameraOff();
  scene.Mapper->SliceAtFocalPointOff();
  scene.Mapper->ResampleToScreenPixelsOff();
  scene.Mapper->GetSlicePlane()->SetOrigin(camera->GetFocalPoint());
  scene.Mapper->GetSlicePlane()->SetNormal(normal);

  const auto capture = [&]()
  {
    scene.Window->Render();
    scene.Window->Render();
    const int* size = scene.Window->GetSize();
    auto pixels = vtkSmartPointer<vtkUnsignedCharArray>::New();
    scene.Window->GetPixelData(0, 0, size[0] - 1, size[1] - 1, /*front=*/1, pixels);
    return pixels;
  };
  const auto differing = [](vtkUnsignedCharArray* a, vtkUnsignedCharArray* b)
  {
    vtkIdType count = 0;
    for (vtkIdType i = 0; i < a->GetNumberOfTuples(); ++i)
    {
      for (int c = 0; c < 3; ++c)
      {
        if (std::abs(a->GetTypedComponent(i, c) - b->GetTypedComponent(i, c)) > 1)
        {
          ++count;
          break;
        }
      }
    }
    return count;
  };
  auto once = capture();
  second->AddImage(scene.Slice);
  auto twice = capture();
  second->RemoveImage(scene.Slice);
  auto onceAgain = capture();

  const vtkIdType drawnTwice = differing(once, twice);
  const vtkIdType leftOver = differing(once, onceAgain);
  const bool right = drawnTwice > 4000 && leftOver == 0;
  std::cout << (right ? "passed " : "FAILED ") << "prop in two stacks: " << drawnTwice
            << " pixels change when it is drawn twice, " << leftOver
            << " stay changed when it is drawn once again\n";
  return right;
}

// An image that is taken out of its stack and destroyed, with its mapper, before the next frame
// leaves the frame like any other.
bool TestRemovedAndDestroyed()
{
  auto image = MakeImage(VTK_SHORT, 1, 1000.0);
  Scene scene(image);
  vtkNew<vtkImageStack> stack;
  scene.Renderer->AddViewProp(stack);
  {
    vtkNew<vtkImageResliceMapper> mapper;
    mapper->SetInputData(image);
    ConfigureForComparison(mapper);
    vtkNew<vtkImageSlice> slice;
    slice->SetMapper(mapper);
    slice->GetProperty()->SetColorWindow(2.0 * Amplitude(VTK_SHORT));
    slice->GetProperty()->SetColorLevel(Middle(VTK_SHORT, 1000.0));
    stack->AddImage(slice);
    scene.PlaceCamera();
    scene.Window->Render();
    scene.Window->Render();
    stack->RemoveImage(slice);
  }
  scene.Window->Render();
  return IsBackground("image removed from its stack and destroyed", scene.Window);
}

// An input without voxels is not drawn, and vtkImageSlice does not even call the mapper for it.
bool TestEmptyInput()
{
  auto image = MakeImage(VTK_SHORT, 1, 1000.0);
  Scene scene(image);
  scene.Renderer->AddViewProp(scene.Slice);
  scene.PlaceCamera();
  scene.Window->Render();
  bool passed = scene.SlicedOnGPU("empty input") &&
    CompareWithCPU("before the input is emptied", scene.Window, scene.Slice);
  passed &= BundleIsReused("single image", scene);

  vtkNew<vtkImageData> empty;
  scene.Mapper->SetInputData(empty);
  scene.Window->Render();
  passed &= IsBackground("empty input", scene.Window);
  scene.Mapper->SetInputData(image);
  scene.Window->Render();
  passed &= CompareWithCPU("after the input is filled again", scene.Window, scene.Slice);
  return passed;
}

// Two props that share a mapper share its slice, which the superclass computes once per update,
// but each has a property and a lookup table of its own, and both are drawn after both were
// prepared.
bool TestSharedMapper()
{
  auto image = MakeImage(VTK_SHORT, 1, 1000.0);
  Scene scene(image);
  scene.Renderer->AddViewProp(scene.Slice);
  scene.PlaceCamera();

  vtkNew<vtkImageSlice> second;
  second->SetMapper(scene.Mapper);
  vtkImageProperty* property = second->GetProperty();
  property->SetInterpolationTypeToLinear();
  property->SetColorWindow(2.0 * Amplitude(VTK_SHORT));
  property->SetColorLevel(Middle(VTK_SHORT, 1000.0));
  vtkNew<vtkLookupTable> table;
  table->SetNumberOfTableValues(64);
  table->SetHueRange(0.0, 0.3);
  table->SetValueRange(1.0, 1.0);
  table->SetSaturationRange(1.0, 1.0);
  table->Build();
  property->SetLookupTable(table);
  // Its checkerboard leaves squares through which the first prop shows.
  property->CheckerboardOn();
  property->SetCheckerboardSpacing(7.0, 7.0);

  const auto capture = [&]()
  {
    scene.Renderer->ResetCameraClippingRange();
    scene.Window->Render();
    const int* size = scene.Window->GetSize();
    auto pixels = vtkSmartPointer<vtkUnsignedCharArray>::New();
    scene.Window->GetPixelData(0, 0, size[0] - 1, size[1] - 1, /*front=*/1, pixels);
    return pixels;
  };

  bool passed = true;
  auto first = capture();
  passed &= scene.SlicedOnGPU("shared mapper, first prop");
  scene.Slice->VisibilityOff();
  scene.Renderer->AddViewProp(second);
  auto moved = capture();
  passed &= scene.SlicedOnGPU("shared mapper, second prop");
  scene.Slice->VisibilityOn();
  auto both = capture();
  passed &= scene.SlicedOnGPU("shared mapper, both props");

  // The second prop is opaque and drawn last, so it shows wherever it drew anything.
  vtkIdType covered = 0;
  vtkIdType uncovered = 0;
  vtkIdType different = 0;
  for (vtkIdType i = 0; i < both->GetNumberOfTuples(); ++i)
  {
    bool drawn = false;
    for (int c = 0; c < 3; ++c)
    {
      drawn |= std::abs(moved->GetTypedComponent(i, c) - 255.0 * Background[c]) > 1.5;
    }
    vtkUnsignedCharArray* expected = drawn ? moved : first;
    (drawn ? covered : uncovered) += 1;
    for (int c = 0; c < 3; ++c)
    {
      if (std::abs(both->GetTypedComponent(i, c) - expected->GetTypedComponent(i, c)) > 1)
      {
        ++different;
        break;
      }
    }
  }
  const bool same = different == 0 && covered > 2000 && uncovered > 2000;
  std::cout << (same ? "passed " : "FAILED ") << "two props that share a mapper: " << different
            << " pixels differ, " << covered << " covered by the second prop\n";
  return passed && same;
}

// A pixel of the image without any opacity leaves nothing behind: what is drawn after the
// image, further away, shows through it.
bool TestTransparentPixels()
{
  auto image = MakeImage(VTK_UNSIGNED_CHAR, 2, 0.0);
  int dimensions[3];
  image->GetDimensions(dimensions);
  vtkDataArray* scalars = image->GetPointData()->GetScalars();
  for (vtkIdType i = 0; i < scalars->GetNumberOfTuples(); ++i)
  {
    // Luminance and alpha go through the same window, which ends at 220.
    scalars->SetComponent(i, 1, (i % dimensions[0]) < dimensions[0] / 2 ? 0.0 : 255.0);
  }
  Scene scene(image);
  vtkImageProperty* property = scene.Slice->GetProperty();
  property->SetInterpolationTypeToNearest();
  property->SetColorWindow(2.0 * Amplitude(VTK_UNSIGNED_CHAR));
  property->SetColorLevel(Middle(VTK_UNSIGNED_CHAR, 0.0));
  scene.Renderer->AddViewProp(scene.Slice);
  scene.PlaceCamera();

  const auto capture = [&]()
  {
    scene.Renderer->ResetCameraClippingRange();
    scene.Window->Render();
    const int* size = scene.Window->GetSize();
    auto pixels = vtkSmartPointer<vtkUnsignedCharArray>::New();
    scene.Window->GetPixelData(0, 0, size[0] - 1, size[1] - 1, /*front=*/1, pixels);
    return pixels;
  };
  auto alone = capture();
  bool passed = scene.SlicedOnGPU("transparent pixels");

  // A red wall behind the slice, added after it.
  vtkCamera* camera = scene.Renderer->GetActiveCamera();
  double focalPoint[3];
  double direction[3];
  camera->GetFocalPoint(focalPoint);
  camera->GetDirectionOfProjection(direction);
  vtkNew<vtkPlaneSource> wallSource;
  wallSource->SetOrigin(-400.0, -400.0, 0.0);
  wallSource->SetPoint1(400.0, -400.0, 0.0);
  wallSource->SetPoint2(-400.0, 400.0, 0.0);
  wallSource->SetCenter(focalPoint[0] + 60.0 * direction[0], focalPoint[1] + 60.0 * direction[1],
    focalPoint[2] + 60.0 * direction[2]);
  wallSource->SetNormal(direction);
  vtkNew<vtkPolyDataMapper> wallMapper;
  wallMapper->SetInputConnection(wallSource->GetOutputPort());
  vtkNew<vtkActor> wall;
  wall->SetMapper(wallMapper);
  wall->GetProperty()->SetColor(1.0, 0.0, 0.0);
  wall->GetProperty()->SetAmbient(1.0);
  wall->GetProperty()->SetDiffuse(0.0);
  scene.Renderer->AddViewProp(wall);
  auto withWall = capture();

  vtkIdType opaque = 0;
  vtkIdType clear = 0;
  vtkIdType wrong = 0;
  for (vtkIdType i = 0; i < withWall->GetNumberOfTuples(); ++i)
  {
    bool drawn = false;
    for (int c = 0; c < 3; ++c)
    {
      drawn |= std::abs(alone->GetTypedComponent(i, c) - 255.0 * Background[c]) > 1.5;
    }
    const unsigned char red[3] = { 255, 0, 0 };
    bool right = true;
    for (int c = 0; c < 3; ++c)
    {
      const int expected = drawn ? alone->GetTypedComponent(i, c) : red[c];
      right &= std::abs(withWall->GetTypedComponent(i, c) - expected) <= 1;
    }
    (drawn ? opaque : clear) += 1;
    wrong += right ? 0 : 1;
  }
  const bool same = wrong == 0 && opaque > 2000 && clear > 2000;
  std::cout << (same ? "passed " : "FAILED ") << "transparent pixels show what is behind: " << wrong
            << " pixels are wrong, " << opaque << " opaque\n";
  return passed && same;
}

// The CPU mappers make colors of eight bits, so an alpha below half of 1/255 is no alpha at
// all, and such a pixel leaves nothing behind. Just above that it is the faintest of pixels,
// which still hides what is drawn after it, further away.
bool TestFaintAlpha()
{
  auto image = MakeImage(VTK_FLOAT, 2, 0.0);
  int dimensions[3];
  image->GetDimensions(dimensions);
  vtkDataArray* scalars = image->GetPointData()->GetScalars();
  const auto fill = [&](double leftAlpha, double rightAlpha)
  {
    for (vtkIdType i = 0; i < scalars->GetNumberOfTuples(); ++i)
    {
      const bool left = (i % dimensions[0]) < dimensions[0] / 2;
      // White on the left and gray on the right, to tell the halves apart in a frame.
      scalars->SetComponent(i, 0, left ? 1.0 : 0.5);
      scalars->SetComponent(i, 1, left ? leftAlpha : rightAlpha);
    }
    scalars->Modified();
    image->Modified();
  };
  fill(1.0, 1.0);
  Scene scene(image);
  vtkImageProperty* property = scene.Slice->GetProperty();
  property->SetInterpolationTypeToNearest();
  // Luminance and alpha go through the same window, from 0 to 1.
  property->SetColorWindow(1.0);
  property->SetColorLevel(0.5);
  scene.Renderer->AddViewProp(scene.Slice);
  scene.PlaceCamera();

  // A red wall behind the slice, added after it.
  vtkCamera* camera = scene.Renderer->GetActiveCamera();
  double focalPoint[3];
  double direction[3];
  camera->GetFocalPoint(focalPoint);
  camera->GetDirectionOfProjection(direction);
  vtkNew<vtkPlaneSource> wallSource;
  wallSource->SetOrigin(-400.0, -400.0, 0.0);
  wallSource->SetPoint1(400.0, -400.0, 0.0);
  wallSource->SetPoint2(-400.0, 400.0, 0.0);
  wallSource->SetCenter(focalPoint[0] + 60.0 * direction[0], focalPoint[1] + 60.0 * direction[1],
    focalPoint[2] + 60.0 * direction[2]);
  wallSource->SetNormal(direction);
  vtkNew<vtkPolyDataMapper> wallMapper;
  wallMapper->SetInputConnection(wallSource->GetOutputPort());
  vtkNew<vtkActor> wall;
  wall->SetMapper(wallMapper);
  wall->GetProperty()->SetColor(1.0, 0.0, 0.0);
  wall->GetProperty()->SetAmbient(1.0);
  wall->GetProperty()->SetDiffuse(0.0);
  scene.Renderer->AddViewProp(wall);

  const auto capture = [&]()
  {
    scene.Renderer->ResetCameraClippingRange();
    scene.Window->Render();
    const int* size = scene.Window->GetSize();
    auto pixels = vtkSmartPointer<vtkUnsignedCharArray>::New();
    scene.Window->GetPixelData(0, 0, size[0] - 1, size[1] - 1, /*front=*/1, pixels);
    return pixels;
  };
  auto solid = capture();
  bool passed = scene.SlicedOnGPU("faint alpha");
  // 0.001 * 255 rounds to 0, and 0.003 * 255 to 1.
  fill(0.001, 0.003);
  auto faint = capture();

  const auto judge = [&](vtkUnsignedCharArray* frame, const char* name)
  {
    vtkIdType gone = 0;
    vtkIdType kept = 0;
    vtkIdType wrong = 0;
    for (vtkIdType i = 0; i < solid->GetNumberOfTuples(); ++i)
    {
      const int shade = solid->GetTypedComponent(i, 0);
      const bool gray =
        solid->GetTypedComponent(i, 1) == shade && solid->GetTypedComponent(i, 2) == shade;
      const bool left = gray && shade == 255;
      const bool right = gray && shade >= 127 && shade <= 128;
      if (!left && !right)
      {
        continue;
      }
      bool asExpected = true;
      for (int c = 0; c < 3; ++c)
      {
        // Where nothing is left of the image the wall shows. The faintest pixel is a 255th of
        // gray over the background, and the wall is hidden behind it.
        const double expected =
          left ? (c == 0 ? 255.0 : 0.0) : 255.0 * Background[c] * 254.0 / 255.0 + 127.5 / 255.0;
        asExpected &= std::abs(frame->GetTypedComponent(i, c) - expected) <= 2.0;
      }
      (left ? gone : kept) += 1;
      wrong += asExpected ? 0 : 1;
    }
    const bool right = wrong == 0 && gone > 2000 && kept > 2000;
    std::cout << (right ? "passed " : "FAILED ") << name << ": " << wrong << " pixels are wrong, "
              << gone << " without alpha, " << kept << " with the least alpha\n";
    return right;
  };
  passed &= judge(faint, "faint alpha");

  // A lookup table that takes the components for colors as they are scales the alpha by its
  // own before it rounds: 1/255 times 0.4 is nothing, 3/255 times 0.4 rounds to 1/255.
  vtkNew<vtkLookupTable> table;
  table->SetVectorModeToRGBColors();
  table->SetRange(0.0, 1.0);
  table->SetAlpha(0.4);
  table->Build();
  property->SetLookupTable(table);
  property->UseLookupTableScalarRangeOn();
  fill(1.0 / 255.0, 3.0 / 255.0);
  auto scaled = capture();
  passed &= scene.SlicedOnGPU("faint alpha of a table");
  passed &= judge(scaled, "faint alpha of a table");
  return passed;
}

// The superclass cuts the checkerboard out of the image its reslice filter makes, which holds
// the background too when the filter fills it in: the hidden squares show what is behind the
// slice all over the window. In the other modes the superclass has no checkerboard at all.
bool TestCheckerboardBackground()
{
  auto image = MakeImage(VTK_SHORT, 1, 1000.0);
  Scene scene(image);
  scene.Mapper->BackgroundOn();
  vtkImageProperty* property = scene.Slice->GetProperty();
  property->CheckerboardOn();
  property->SetCheckerboardSpacing(11.0, 7.5);
  scene.Renderer->AddViewProp(scene.Slice);
  scene.PlaceCamera();

  // A red wall behind the slice, added after it.
  vtkCamera* camera = scene.Renderer->GetActiveCamera();
  double focalPoint[3];
  double direction[3];
  camera->GetFocalPoint(focalPoint);
  camera->GetDirectionOfProjection(direction);
  vtkNew<vtkPlaneSource> wallSource;
  wallSource->SetOrigin(-400.0, -400.0, 0.0);
  wallSource->SetPoint1(400.0, -400.0, 0.0);
  wallSource->SetPoint2(-400.0, 400.0, 0.0);
  wallSource->SetCenter(focalPoint[0] + 60.0 * direction[0], focalPoint[1] + 60.0 * direction[1],
    focalPoint[2] + 60.0 * direction[2]);
  wallSource->SetNormal(direction);
  vtkNew<vtkPolyDataMapper> wallMapper;
  wallMapper->SetInputConnection(wallSource->GetOutputPort());
  vtkNew<vtkActor> wall;
  wall->SetMapper(wallMapper);
  wall->GetProperty()->SetColor(1.0, 0.0, 0.0);
  wall->GetProperty()->SetAmbient(1.0);
  wall->GetProperty()->SetDiffuse(0.0);
  scene.Renderer->AddViewProp(wall);

  const auto capture = [&]()
  {
    scene.Renderer->ResetCameraClippingRange();
    scene.Window->Render();
    const int* size = scene.Window->GetSize();
    auto pixels = vtkSmartPointer<vtkUnsignedCharArray>::New();
    scene.Window->GetPixelData(0, 0, size[0] - 1, size[1] - 1, /*front=*/1, pixels);
    return pixels;
  };
  auto frame = capture();
  bool passed = scene.SlicedOnGPU("checkerboard and background");

  // A band along the edges of the window, which the image does not reach.
  const int* size = scene.Window->GetSize();
  const int band = 8;
  vtkIdType wallPixels = 0;
  vtkIdType bandPixels = 0;
  for (int y = 0; y < size[1]; ++y)
  {
    for (int x = 0; x < size[0]; ++x)
    {
      if (x >= band && x < size[0] - band && y >= band && y < size[1] - band)
      {
        continue;
      }
      const vtkIdType i = static_cast<vtkIdType>(y) * size[0] + x;
      ++bandPixels;
      wallPixels += (frame->GetTypedComponent(i, 0) == 255 && frame->GetTypedComponent(i, 1) == 0 &&
                      frame->GetTypedComponent(i, 2) == 0)
        ? 1
        : 0;
    }
  }
  const double share = static_cast<double>(wallPixels) / bandPixels;
  const bool half = share > 0.3 && share < 0.7;
  std::cout << (half ? "passed " : "FAILED ") << "checkerboard and background: the wall shows in "
            << wallPixels << " of " << bandPixels << " pixels around the image\n";
  passed &= half;

  // With the window and level left to the slice mapper, the property changes nothing.
  scene.Mapper->SeparateWindowLevelOperationOn();
  auto checkered = capture();
  passed &= scene.SlicedOnGPU("checkerboard without the reslice colors");
  property->CheckerboardOff();
  auto plain = capture();
  vtkIdType differing = 0;
  for (vtkIdType i = 0; i < plain->GetNumberOfTuples(); ++i)
  {
    for (int c = 0; c < 3; ++c)
    {
      if (plain->GetTypedComponent(i, c) != checkered->GetTypedComponent(i, c))
      {
        ++differing;
        break;
      }
    }
  }
  std::cout << (differing == 0 ? "passed " : "FAILED ")
            << "checkerboard without the reslice colors: " << differing << " pixels differ\n";
  return passed && differing == 0;
}

// Without a lookup table and with the window and level left to the slice mapper, which is the
// default, a window below zero is not an inverted image: vtkImageMapper3D draws white above
// the lower end of the range, which is the level plus half the width, and black below.
bool TestDescendingWindow()
{
  auto image = MakeImage(VTK_SHORT, 1, 1000.0);
  int dimensions[3];
  image->GetDimensions(dimensions);
  vtkDataArray* scalars = image->GetPointData()->GetScalars();
  for (vtkIdType i = 0; i < scalars->GetNumberOfTuples(); ++i)
  {
    scalars->SetComponent(i, 0, (i % dimensions[0]) < dimensions[0] / 2 ? 50.0 : 150.0);
  }
  Scene scene(image);
  scene.Mapper->SeparateWindowLevelOperationOn();
  vtkImageProperty* property = scene.Slice->GetProperty();
  property->SetInterpolationTypeToNearest();
  property->SetColorWindow(-100.0);
  property->SetColorLevel(50.0);
  scene.Renderer->AddViewProp(scene.Slice);
  scene.PlaceCamera();
  scene.Window->Render();

  const int* size = scene.Window->GetSize();
  vtkNew<vtkUnsignedCharArray> pixels;
  scene.Window->GetPixelData(0, 0, size[0] - 1, size[1] - 1, /*front=*/1, pixels);
  vtkIdType black = 0;
  vtkIdType white = 0;
  vtkIdType other = 0;
  for (vtkIdType i = 0; i < pixels->GetNumberOfTuples(); ++i)
  {
    bool isBackground = true;
    for (int c = 0; c < 3; ++c)
    {
      isBackground &= std::abs(pixels->GetTypedComponent(i, c) - 255.0 * Background[c]) <= 1.5;
    }
    const int sum = pixels->GetTypedComponent(i, 0) + pixels->GetTypedComponent(i, 1) +
      pixels->GetTypedComponent(i, 2);
    if (!isBackground)
    {
      (sum == 0 ? black : (sum == 765 ? white : other)) += 1;
    }
  }
  const bool right = black > 2000 && white > 2000 && other == 0;
  std::cout << (right ? "passed " : "FAILED ") << "descending window: " << black << " black, "
            << white << " white, " << other << " other pixels of the image\n";
  return scene.SlicedOnGPU("descending window") && right;
}

// With Background on, a slice that misses the image altogether is all background.
bool TestBackgroundWithoutImage()
{
  auto image = MakeImage(VTK_SHORT, 1, 1000.0);
  Scene scene(image);
  scene.Renderer->AddViewProp(scene.Slice);
  scene.PlaceCamera();
  scene.Mapper->BackgroundOn();

  vtkCamera* camera = scene.Renderer->GetActiveCamera();
  double focalPoint[3];
  double position[3];
  double direction[3];
  camera->GetFocalPoint(focalPoint);
  camera->GetPosition(position);
  camera->GetDirectionOfProjection(direction);
  for (int i = 0; i < 3; ++i)
  {
    focalPoint[i] += 300.0 * direction[i];
    position[i] += 300.0 * direction[i];
  }
  camera->SetFocalPoint(focalPoint);
  camera->SetPosition(position);
  camera->SetClippingRange(1.0, 1000.0);
  scene.Window->Render();

  Comparison comparison;
  comparison.MinimumInside = 30000;
  comparison.MinimumOutside = 0;
  return scene.SlicedOnGPU("background without image") &&
    CompareWithCPU(
      "background where the slice misses the image", scene.Window, scene.Slice, comparison);
}
}

// The checks come in three groups, each run as a test of its own, so that a slow device stays
// within the time a test is given and a failure says which group it is in. See CMakeLists.txt.
int TestWebGPUImageResliceMapperCompositing(int argc, char* argv[])
{
  std::string group = "colors";
  for (int i = 1; i + 1 < argc; ++i)
  {
    if (std::string(argv[i]) == "--group")
    {
      group = argv[i + 1];
    }
  }

  bool passed = true;
  if (group == "colors")
  {
    passed &= TestOpacityAndBacking();
    passed &= TestBackground();
    passed &= TestCheckerboard();
    passed &= TestClippingPlane();
    passed &= TestImageStack();
    passed &= TestSharedTableInStack();
    passed &= TestBackgroundPolygon();
    passed &= TestForceTranslucent();
    passed &= TestTransparentPixels();
    passed &= TestFaintAlpha();
    passed &= TestDescendingWindow();
    passed &= TestCheckerboardBackground();
    passed &= TestBackgroundWithoutImage();
  }
  else if (group == "passes")
  {
    passed &= TestOcclusionCuller();
    passed &= TestOcclusionCullerWithSharedSlice();
    passed &= TestSharedSliceThroughRenderPass();
    passed &= TestPropInTwoStacks();
    passed &= TestDefaultPassRestoresCurrentProp();
  }
  else if (group == "lifetimes")
  {
    passed &= TestDeviceReplaced();
    passed &= TestReplacedWithinFrame();
    passed &= TestRemovedAndDestroyed();
    passed &= TestEmptyInput();
    passed &= TestSharedMapper();
  }
  else
  {
    std::cout << "FAILED: there is no group of checks named " << group << "\n";
    passed = false;
  }
  return passed ? EXIT_SUCCESS : EXIT_FAILURE;
}
