// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "vtkActor.h"
#include "vtkActor2D.h"
#include "vtkArrowSource.h"
#include "vtkBatchedLabeledDataMapper.h"
#include "vtkCellArray.h"
#include "vtkCellData.h"
#include "vtkCommand.h"
#include "vtkCompositeDataDisplayAttributes.h"
#include "vtkCompositePolyDataMapper.h"
#include "vtkElevationFilter.h"
#include "vtkFloatArray.h"
#include "vtkGlyph3DMapper.h"
#include "vtkImageData.h"
#include "vtkImageMapper.h"
#include "vtkImageSlice.h"
#include "vtkImageSliceMapper.h"
#include "vtkIntArray.h"
#include "vtkLineSource.h"
#include "vtkLogger.h"
#include "vtkLookupTable.h"
#include "vtkMultiBlockDataSet.h"
#include "vtkNew.h"
#include "vtkObjectFactory.h"
#include "vtkPlaneSource.h"
#include "vtkPointData.h"
#include "vtkPoints.h"
#include "vtkPolyData.h"
#include "vtkPolyDataMapper.h"
#include "vtkPolyDataMapper2D.h"
#include "vtkProperty.h"
#include "vtkProperty2D.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkSlangShaderManager.h"
#include "vtkSmartPointer.h"
#include "vtkSphereSource.h"
#include "vtkStringOutputWindow.h"
#include "vtkTestErrorObserver.h"
#include "vtkTesting.h"
#include "vtkTextProperty.h"
#include "vtkTexture.h"
#include "vtkTexturedActor2D.h"
#include "vtkUnsignedCharArray.h"
#include "vtkWebGPUComputePointCloudMapper.h"
#include "vtkWebGPURenderWindow.h"
#include "vtkWebGPUShaderProperty.h"

#include <cmath>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <vector>

namespace
{
constexpr int Size = 200;

const char* InvertHooks = R"(
module mapper_parity_probe;
import slangkit_shading;
import slangkit_hooks;
public struct InvertOutput : IShaderHooks {
  public override void output(inout FragmentContext f) { f.color.rgb = 1.f - f.color.rgb; }
};
public struct InvertFinish : ISurfaceOutput {
  public bool keep(SurfaceSample s) { return true; }
  public float4 finish(float4 c, MaterialSample m, SurfaceSample s) { return float4(1.f - c.rgb, c.a); }
  public float depth(float d, SurfaceSample s) { return d; }
};
)";

const char* BrokenHooks = R"(
module mapper_parity_broken;
import slangkit_hooks;
public struct Broken : IShaderHooks {
  public override void color(inout FragmentContext f) { f.diffuseColor = undeclared; }
};
)";

const char* RampHooks = R"(
module mapper_parity_ramp;
import slangkit_hooks;
public struct Ramped : IShaderHooks {
  Texture2D ramp;
  SamplerState rampSampler;
  public override void output(inout FragmentContext f) {
    f.color.rgb = ramp.Sample(rampSampler, float2(0.5f, 0.5f)).rgb;
  }
};
)";

// Counts the arrays it maps to colors, which a mapper does when it uploads its geometry.
class CountingLookupTable : public vtkLookupTable
{
public:
  static CountingLookupTable* New();
  vtkTypeMacro(CountingLookupTable, vtkLookupTable);
  using vtkLookupTable::MapScalars;
  vtkUnsignedCharArray* MapScalars(
    vtkAbstractArray* scalars, int colorMode, int component, int outputFormat) override
  {
    ++this->Mapped;
    return this->Superclass::MapScalars(scalars, colorMode, component, outputFormat);
  }
  int Mapped = 0;
};
vtkStandardNewMacro(CountingLookupTable);

void Grab(vtkRenderWindow* renWin, vtkUnsignedCharArray* pixels)
{
  renWin->Render();
  renWin->GetPixelData(0, 0, Size - 1, Size - 1, 1, pixels);
}

double DifferingCoverage(vtkUnsignedCharArray* a, vtkUnsignedCharArray* b)
{
  const vtkIdType n = a->GetNumberOfTuples();
  const int comps = a->GetNumberOfComponents();
  auto covered = [comps](vtkUnsignedCharArray* image, vtkIdType i)
  {
    for (int c = 0; c < 3; ++c)
    {
      if (image->GetValue(i * comps + c) != image->GetValue(c))
      {
        return true;
      }
    }
    return false;
  };
  vtkIdType differing = 0;
  for (vtkIdType i = 0; i < n; ++i)
  {
    differing += covered(a, i) != covered(b, i) ? 1 : 0;
  }
  return static_cast<double>(differing) / static_cast<double>(n);
}

double DifferingFraction(vtkUnsignedCharArray* a, vtkUnsignedCharArray* b, int threshold)
{
  const vtkIdType n = a->GetNumberOfTuples();
  const int comps = a->GetNumberOfComponents();
  vtkIdType differing = 0;
  for (vtkIdType i = 0; i < n; ++i)
  {
    int maxDiff = 0;
    for (int c = 0; c < 3; ++c)
    {
      const int d = std::abs(static_cast<int>(a->GetValue(i * comps + c)) -
        static_cast<int>(b->GetValue(i * comps + c)));
      maxDiff = d > maxDiff ? d : maxDiff;
    }
    differing += maxDiff > threshold ? 1 : 0;
  }
  return static_cast<double>(differing) / static_cast<double>(n);
}

struct Scene
{
  std::vector<vtkSmartPointer<vtkProp>> Props;
  std::vector<vtkSmartPointer<vtkObject>> Observed;
};

struct Variant
{
  const char* Name;
  std::function<Scene(vtkRenderer*)> Build;
  bool Lit = true;
  // Ray-cast shading differs; compare coverage.
  bool RayCast = false;
};

vtkSmartPointer<vtkPolyData> Sphere()
{
  vtkNew<vtkSphereSource> sphere;
  sphere->SetThetaResolution(24);
  sphere->SetPhiResolution(16);
  sphere->Update();
  auto output = vtkSmartPointer<vtkPolyData>::New();
  output->ShallowCopy(sphere->GetOutput());
  return output;
}

Scene Composite(vtkRenderer* renderer, bool scalars)
{
  vtkNew<vtkMultiBlockDataSet> blocks;
  blocks->SetNumberOfBlocks(4);
  for (unsigned int i = 0; i < 4; ++i)
  {
    vtkNew<vtkSphereSource> sphere;
    sphere->SetCenter(1.1 * (i % 2), 1.1 * (i / 2), 0.0);
    sphere->SetThetaResolution(20);
    sphere->SetPhiResolution(14);
    vtkNew<vtkElevationFilter> elevation;
    elevation->SetInputConnection(sphere->GetOutputPort());
    elevation->SetLowPoint(0, -0.5, 0);
    elevation->SetHighPoint(0, 1.6, 0);
    elevation->Update();
    blocks->SetBlock(i, elevation->GetOutput());
  }
  vtkNew<vtkCompositePolyDataMapper> mapper;
  mapper->SetInputDataObject(blocks);
  mapper->SetScalarVisibility(scalars);
  mapper->SetScalarRange(0, 1);
  vtkNew<vtkCompositeDataDisplayAttributes> attributes;
  mapper->SetCompositeDataDisplayAttributes(attributes);
  const double green[3] = { 0.2, 0.8, 0.3 };
  mapper->SetBlockColor(1, green);
  mapper->SetBlockOpacity(2, 0.5);
  mapper->SetBlockVisibility(4, false);
  vtkNew<vtkActor> actor;
  actor->SetMapper(mapper);
  actor->GetProperty()->SetColor(0.9, 0.6, 0.3);
  actor->GetProperty()->SetSpecular(0.4);
  renderer->AddActor(actor);
  return { { actor }, { mapper, actor } };
}

Scene Glyphs(vtkRenderer* renderer, int style)
{
  vtkNew<vtkSphereSource> centers;
  centers->SetThetaResolution(8);
  centers->SetPhiResolution(6);
  vtkNew<vtkElevationFilter> elevation;
  elevation->SetInputConnection(centers->GetOutputPort());
  elevation->SetLowPoint(0, -0.5, 0);
  elevation->SetHighPoint(0, 0.5, 0);
  elevation->Update();
  vtkNew<vtkArrowSource> arrow;
  arrow->SetTipResolution(12);
  arrow->SetShaftResolution(12);
  vtkNew<vtkGlyph3DMapper> mapper;
  mapper->SetInputConnection(elevation->GetOutputPort());
  vtkNew<vtkLineSource> line;
  line->SetPoint1(0, 0, 0);
  line->SetPoint2(1, 0, 0);
  // Open planes show their back faces, for the backface property.
  vtkNew<vtkPlaneSource> plane;
  plane->SetCenter(0.5, 0, 0);
  if (style == 1)
  {
    mapper->SetSourceConnection(line->GetOutputPort());
  }
  else if (style == 4)
  {
    mapper->SetSourceConnection(plane->GetOutputPort());
  }
  else
  {
    mapper->SetSourceConnection(arrow->GetOutputPort());
  }
  mapper->SetOrientationArray("Normals");
  mapper->OrientOn();
  mapper->SetScaleArray("Elevation");
  mapper->SetScaleModeToScaleByMagnitude();
  mapper->SetScaleFactor(1.2);
  mapper->SetScalarRange(0, 1);
  vtkNew<vtkActor> actor;
  actor->SetMapper(mapper);
  actor->GetProperty()->SetSpecular(0.4);
  if (style == 1)
  {
    actor->GetProperty()->SetLineWidth(5);
  }
  else if (style == 2)
  {
    actor->GetProperty()->SetRepresentationToPoints();
    actor->GetProperty()->SetPointSize(8);
    actor->GetProperty()->RenderPointsAsSpheresOn();
  }
  else if (style == 3)
  {
    actor->GetProperty()->SetOpacity(0.4);
  }
  else if (style == 4)
  {
    vtkNew<vtkProperty> backface;
    backface->SetDiffuseColor(0.9, 0.3, 0.2);
    backface->SetSpecular(0.4);
    actor->SetBackfaceProperty(backface);
  }
  renderer->AddActor(actor);
  return { { actor }, { mapper, actor } };
}

vtkSmartPointer<vtkImageData> Gradient()
{
  auto image = vtkSmartPointer<vtkImageData>::New();
  image->SetDimensions(64, 64, 1);
  image->AllocateScalars(VTK_UNSIGNED_CHAR, 3);
  auto* pixels = static_cast<unsigned char*>(image->GetScalarPointer());
  for (int j = 0; j < 64; ++j)
  {
    for (int i = 0; i < 64; ++i)
    {
      unsigned char* p = pixels + 3 * (j * 64 + i);
      p[0] = static_cast<unsigned char>(4 * i);
      p[1] = static_cast<unsigned char>(4 * j);
      p[2] = static_cast<unsigned char>(((i / 8 + j / 8) % 2) ? 200 : 60);
    }
  }
  return image;
}

Scene ImageSlice(vtkRenderer* renderer)
{
  vtkNew<vtkImageSliceMapper> mapper;
  mapper->SetInputData(Gradient());
  vtkNew<vtkImageSlice> slice;
  slice->SetMapper(mapper);
  renderer->AddViewProp(slice);
  return { { slice }, { mapper, slice } };
}

Scene Labels(vtkRenderer* renderer)
{
  vtkNew<vtkPolyDataMapper> surfaceMapper;
  surfaceMapper->SetInputData(Sphere());
  vtkNew<vtkActor> surface;
  surface->SetMapper(surfaceMapper);
  surface->GetProperty()->SetColor(0.3, 0.3, 0.35);
  renderer->AddActor(surface);

  vtkNew<vtkSphereSource> points;
  points->SetThetaResolution(6);
  points->SetPhiResolution(5);
  points->Update();
  vtkPolyData* labelled = points->GetOutput();
  vtkNew<vtkIntArray> types;
  types->SetName("types");
  for (vtkIdType i = 0; i < labelled->GetNumberOfPoints(); ++i)
  {
    types->InsertNextValue(0);
  }
  labelled->GetPointData()->AddArray(types);
  vtkNew<vtkBatchedLabeledDataMapper> mapper;
  mapper->SetInputData(labelled);
  mapper->CoordinateSystemWorld();
  mapper->SetLabelModeToLabelIds();
  mapper->SetInputArrayToProcess(0, 0, 0, vtkDataObject::FIELD_ASSOCIATION_POINTS, "types");
  vtkNew<vtkTextProperty> text;
  mapper->SetLabelTextProperty(text, 0);
  text->SetFontSize(20);
  text->SetColor(1.0, 0.9, 0.2);
  text->SetBackgroundColor(0.2, 0.3, 0.8);
  text->SetBackgroundOpacity(1.0);
  text->FrameOn();
  text->SetFrameColor(0.9, 0.2, 0.2);
  text->SetFrameWidth(2);
  vtkNew<vtkActor2D> labels;
  labels->SetMapper(mapper);
  renderer->AddViewProp(labels);
  return { { labels }, { mapper, labels } };
}

Scene Overlay(vtkRenderer* renderer, int kind)
{
  vtkNew<vtkPoints> points;
  vtkNew<vtkCellArray> cells;
  vtkNew<vtkUnsignedCharArray> colors;
  colors->SetNumberOfComponents(4);
  for (int i = 0; i < 8; ++i)
  {
    const double angle = 2.0 * 3.141592653589793 * i / 8.0;
    const double radius = (i % 2) ? 40.0 : 85.0;
    points->InsertNextPoint(
      100.0 + radius * std::cos(angle), 100.0 + radius * std::sin(angle), 0.0);
  }
  points->InsertNextPoint(100.0, 100.0, 0.0);
  vtkNew<vtkPolyData> polyData;
  polyData->SetPoints(points);
  if (kind == 0)
  {
    for (vtkIdType i = 0; i < 8; ++i)
    {
      const vtkIdType triangle[3] = { 8, i, (i + 1) % 8 };
      cells->InsertNextCell(3, triangle);
      const unsigned char rgba[4] = { static_cast<unsigned char>(30 * i), 180,
        static_cast<unsigned char>(240 - 25 * i), 255 };
      colors->InsertNextTypedTuple(rgba);
    }
    polyData->SetPolys(cells);
    polyData->GetCellData()->SetScalars(colors);
  }
  else if (kind == 1)
  {
    const vtkIdType line[9] = { 0, 1, 2, 3, 4, 5, 6, 7, 0 };
    cells->InsertNextCell(9, line);
    polyData->SetLines(cells);
  }
  else
  {
    for (vtkIdType i = 0; i < 9; ++i)
    {
      cells->InsertNextCell(1, &i);
    }
    polyData->SetVerts(cells);
  }
  vtkNew<vtkPolyDataMapper2D> mapper;
  mapper->SetInputData(polyData);
  vtkNew<vtkActor2D> actor;
  actor->SetMapper(mapper);
  actor->GetProperty()->SetColor(0.9, 0.6, 0.2);
  actor->GetProperty()->SetLineWidth(6);
  actor->GetProperty()->SetPointSize(14);
  renderer->AddViewProp(actor);
  return { { actor }, { mapper, actor } };
}

Scene Image2D(vtkRenderer* renderer)
{
  vtkNew<vtkImageMapper> mapper;
  mapper->SetInputData(Gradient());
  mapper->SetColorWindow(255);
  mapper->SetColorLevel(127.5);
  vtkNew<vtkActor2D> actor;
  actor->SetMapper(mapper);
  actor->SetPosition(40, 40);
  renderer->AddViewProp(actor);
  return { { actor }, { mapper, actor } };
}

// A texture of 32-bit floats cannot be filtered on every device. Where it cannot, it is an
// unfilterable float texture, which the Slang program samples like the WGSL shader does.
Scene FloatTexture2D(vtkRenderer* renderer)
{
  vtkNew<vtkImageData> image;
  image->SetDimensions(8, 8, 1);
  image->AllocateScalars(VTK_FLOAT, 4);
  auto* pixels = static_cast<float*>(image->GetScalarPointer());
  for (int j = 0; j < 8; ++j)
  {
    for (int i = 0; i < 8; ++i)
    {
      float* p = pixels + 4 * (j * 8 + i);
      p[0] = i / 7.0f;
      p[1] = j / 7.0f;
      p[2] = ((i + j) % 2) ? 0.9f : 0.2f;
      p[3] = 1.0f;
    }
  }
  vtkNew<vtkTexture> texture;
  texture->SetInputData(image);
  texture->SetColorModeToDirectScalars();
  texture->InterpolateOff();

  vtkNew<vtkPoints> points;
  points->InsertNextPoint(40, 40, 0);
  points->InsertNextPoint(160, 40, 0);
  points->InsertNextPoint(160, 160, 0);
  points->InsertNextPoint(40, 160, 0);
  vtkNew<vtkFloatArray> uvs;
  uvs->SetNumberOfComponents(2);
  uvs->InsertNextTuple2(0, 0);
  uvs->InsertNextTuple2(1, 0);
  uvs->InsertNextTuple2(1, 1);
  uvs->InsertNextTuple2(0, 1);
  vtkNew<vtkCellArray> cells;
  const vtkIdType quad[4] = { 0, 1, 2, 3 };
  cells->InsertNextCell(4, quad);
  vtkNew<vtkPolyData> polyData;
  polyData->SetPoints(points);
  polyData->SetPolys(cells);
  polyData->GetPointData()->SetTCoords(uvs);
  vtkNew<vtkPolyDataMapper2D> mapper;
  mapper->SetInputData(polyData);
  vtkNew<vtkTexturedActor2D> actor;
  actor->SetMapper(mapper);
  actor->SetTexture(texture);
  renderer->AddViewProp(actor);
  return { { actor }, { mapper, actor, texture } };
}

Scene PointCloud(vtkRenderer* renderer)
{
  // The mapper tests a point's depth and stores its color in two steps, so which of two points
  // of one pixel is kept differs from frame to frame, with either shader. This tilted lattice
  // puts each point on a pixel of its own.
  constexpr int side = 30;
  vtkNew<vtkPoints> points;
  vtkNew<vtkCellArray> verts;
  for (int j = 0; j < side; ++j)
  {
    for (int i = 0; i < side; ++i)
    {
      const double x = -0.8 + 1.6 * i / (side - 1);
      const double y = -0.8 + 1.6 * j / (side - 1);
      const vtkIdType id = points->InsertNextPoint(x, y, 0.6 * x);
      verts->InsertNextCell(1, &id);
    }
  }
  vtkNew<vtkPolyData> lattice;
  lattice->SetPoints(points);
  lattice->SetVerts(verts);
  vtkNew<vtkElevationFilter> elevation;
  elevation->SetInputData(lattice);
  elevation->SetLowPoint(0, -1, 0);
  elevation->SetHighPoint(0, 1, 0);
  vtkNew<vtkWebGPUComputePointCloudMapper> mapper;
  mapper->SetInputConnection(elevation->GetOutputPort());
  vtkNew<vtkActor> actor;
  actor->SetMapper(mapper);
  renderer->AddActor(actor);
  return { { actor }, { mapper, actor } };
}

Scene TranslucentPolyData(vtkRenderer* renderer)
{
  Scene scene;
  for (int i = 0; i < 2; ++i)
  {
    vtkNew<vtkPolyDataMapper> mapper;
    mapper->SetInputData(Sphere());
    vtkNew<vtkActor> actor;
    actor->SetMapper(mapper);
    actor->SetPosition(0.35 * i, 0.2 * i, -0.3 * i);
    actor->GetProperty()->SetColor(i ? 0.3 : 0.9, 0.6, i ? 0.9 : 0.3);
    actor->GetProperty()->SetOpacity(0.5);
    actor->GetProperty()->SetSpecular(0.4);
    renderer->AddActor(actor);
    scene.Props.emplace_back(actor);
    scene.Observed.emplace_back(mapper);
    scene.Observed.emplace_back(actor);
  }
  return scene;
}

Scene PolyData(vtkRenderer* renderer)
{
  vtkNew<vtkPolyDataMapper> mapper;
  mapper->SetInputData(Sphere());
  vtkNew<vtkActor> actor;
  actor->SetMapper(mapper);
  actor->GetProperty()->SetColor(0.9, 0.6, 0.3);
  actor->GetProperty()->SetSpecular(0.4);
  renderer->AddActor(actor);
  return { { actor }, { mapper, actor } };
}

// A new specialization or Slang texture needs new pipelines and bind groups. The blocks of a
// composite mapper keep the geometry they uploaded: their scalars are not mapped again.
bool CompositeKeepsItsGeometry()
{
  vtkNew<vtkRenderWindow> renWin;
  renWin->SetMultiSamples(0);
  renWin->SetSize(Size, Size);
  renWin->SetShowWindow(false);
  renWin->SetUseOffScreenBuffers(true);
  vtkNew<vtkRenderer> renderer;
  renderer->SetBackground(0.1, 0.1, 0.15);
  renWin->AddRenderer(renderer);
  const Scene scene = Composite(renderer, true);
  renderer->ResetCamera();
  auto* actor = vtkActor::SafeDownCast(scene.Props[0]);
  auto* mapper = vtkCompositePolyDataMapper::SafeDownCast(actor->GetMapper());
  vtkNew<CountingLookupTable> lut;
  mapper->SetLookupTable(lut);
  vtkNew<vtkTest::ErrorObserver> observer;
  for (const auto& object : scene.Observed)
  {
    object->AddObserver(vtkCommand::ErrorEvent, observer);
    object->AddObserver(vtkCommand::WarningEvent, observer);
  }
  auto* property = vtkWebGPUShaderProperty::SafeDownCast(actor->GetShaderProperty());
  property->UseSlangOn();

  auto solid = [](unsigned char r, unsigned char g, unsigned char b)
  {
    auto image = vtkSmartPointer<vtkImageData>::New();
    image->SetDimensions(2, 2, 1);
    image->AllocateScalars(VTK_UNSIGNED_CHAR, 4);
    auto* pixels = static_cast<unsigned char*>(image->GetScalarPointer());
    for (int i = 0; i < 4; ++i)
    {
      pixels[4 * i] = r;
      pixels[4 * i + 1] = g;
      pixels[4 * i + 2] = b;
      pixels[4 * i + 3] = 255;
    }
    return image;
  };
  // The fraction of the window that is mostly one channel.
  auto channel = [](vtkUnsignedCharArray* pixels, int c)
  {
    const int comps = pixels->GetNumberOfComponents();
    vtkIdType count = 0;
    for (vtkIdType i = 0; i < pixels->GetNumberOfTuples(); ++i)
    {
      const int v = pixels->GetValue(i * comps + c);
      count += (v > 200 && pixels->GetValue(i * comps + (c + 1) % 3) < 40 &&
                 pixels->GetValue(i * comps + (c + 2) % 3) < 40)
        ? 1
        : 0;
    }
    return static_cast<double>(count) / static_cast<double>(pixels->GetNumberOfTuples());
  };

  bool ok = true;
  auto check = [&](bool passed, const std::string& what)
  {
    std::cout << (passed ? "PASS " : "FAIL ") << "composite blocks: " << what << "\n";
    ok = ok && passed;
  };
  vtkNew<vtkUnsignedCharArray> first, again, inverted, red, blue, rescaled;
  ::Grab(renWin, first);
  const int uploaded = lut->Mapped;
  check(uploaded > 0, "the first render maps the scalars of the blocks");
  ::Grab(renWin, again);
  check(lut->Mapped == uploaded, "an unchanged frame maps nothing");

  property->SetSlangModule(InvertHooks);
  property->SetSlangSpecialization("IShaderHooks", "InvertOutput");
  ::Grab(renWin, inverted);
  check(::DifferingFraction(first, inverted, 20) >= 0.005 && lut->Mapped == uploaded,
    "a specialization changes the image and maps " + std::to_string(lut->Mapped - uploaded) +
      " arrays again");

  vtkNew<vtkTexture> texture;
  const auto image = solid(255, 0, 0);
  texture->SetInputData(image);
  property->SetSlangModule(RampHooks);
  property->SetSlangSpecialization("IShaderHooks", "Ramped");
  property->SetSlangTexture("hooks.ramp", texture);
  ::Grab(renWin, red);
  check(channel(red, 0) >= 0.1 && lut->Mapped == uploaded,
    "a Slang texture colors " + std::to_string(static_cast<int>(100 * channel(red, 0))) +
      "% red and maps " + std::to_string(lut->Mapped - uploaded) + " arrays again");

  texture->SetInputData(solid(0, 0, 255));
  ::Grab(renWin, blue);
  check(channel(blue, 2) >= 0.1 && channel(blue, 0) == 0.0 && lut->Mapped == uploaded,
    "new texels color " + std::to_string(static_cast<int>(100 * channel(blue, 2))) +
      "% blue and map " + std::to_string(lut->Mapped - uploaded) + " arrays again");

  mapper->SetScalarRange(0, 2);
  ::Grab(renWin, rescaled);
  check(lut->Mapped > uploaded, "a new scalar range maps the scalars again");

  if (observer->GetError() || observer->GetWarning())
  {
    std::cout << "FAIL composite blocks: " << observer->GetErrorMessage()
              << observer->GetWarningMessage() << "\n";
    ok = false;
  }
  return ok;
}
}

int TestSlangMapperParity(int, char*[])
{
  {
    vtkNew<vtkRenderWindow> probe;
    if (vtkWebGPURenderWindow::SafeDownCast(probe) == nullptr)
    {
      std::cerr << "This test needs the WebGPU rendering backend.\n";
      return EXIT_FAILURE;
    }
  }
  if (!vtkSlangShaderManager::IsSlangAvailable())
  {
    std::cout << "Slang is unavailable; skipping.\n";
    return VTK_SKIP_RETURN_CODE;
  }

  const Variant variants[] = {
    { "polydata", PolyData },
    { "translucent polydata", TranslucentPolyData },
    { "composite blocks", [](vtkRenderer* r) { return Composite(r, false); } },
    { "composite blocks with scalars", [](vtkRenderer* r) { return Composite(r, true); } },
    { "glyphs", [](vtkRenderer* r) { return Glyphs(r, 0); } },
    { "glyphs as wide lines", [](vtkRenderer* r) { return Glyphs(r, 1); } },
    { "glyphs as sphere points", [](vtkRenderer* r) { return Glyphs(r, 2); }, true, true },
    { "translucent glyphs", [](vtkRenderer* r) { return Glyphs(r, 3); } },
    { "glyphs with a backface property", [](vtkRenderer* r) { return Glyphs(r, 4); } },
    { "image slice", ImageSlice },
    { "labels", Labels, false },
    { "2D triangles with cell colors", [](vtkRenderer* r) { return Overlay(r, 0); }, false },
    { "2D wide lines", [](vtkRenderer* r) { return Overlay(r, 1); }, false },
    { "2D points", [](vtkRenderer* r) { return Overlay(r, 2); }, false },
    { "image mapper", Image2D, false },
    { "2D prop with a float texture", FloatTexture2D, false },
    { "point cloud", PointCloud, false },
  };

  vtkNew<vtkStringOutputWindow> output;
  vtkOutputWindow::SetInstance(output);
  int failures = 0;
  for (const Variant& variant : variants)
  {
    std::size_t mark = output->GetOutput().size();
    vtkNew<vtkRenderWindow> renWin;
    renWin->SetMultiSamples(0);
    renWin->SetSize(Size, Size);
    renWin->SetShowWindow(false);
    renWin->SetUseOffScreenBuffers(true);
    vtkNew<vtkRenderer> renderer;
    renderer->SetBackground(0.1, 0.1, 0.15);
    renWin->AddRenderer(renderer);
    const Scene scene = variant.Build(renderer);
    renderer->ResetCamera();

    vtkNew<vtkTest::ErrorObserver> observer;
    for (const auto& object : scene.Observed)
    {
      object->AddObserver(vtkCommand::ErrorEvent, observer);
      object->AddObserver(vtkCommand::WarningEvent, observer);
    }

    std::vector<vtkWebGPUShaderProperty*> properties;
    for (const auto& prop : scene.Props)
    {
      properties.push_back(vtkWebGPUShaderProperty::SafeDownCast(prop->GetShaderProperty()));
    }
    vtkNew<vtkUnsignedCharArray> wgsl, slang, probe, finished, unlit, broken;
    ::Grab(renWin, wgsl);
    for (auto* property : properties)
    {
      property->UseSlangOn();
    }
    ::Grab(renWin, slang);
    for (auto* property : properties)
    {
      property->SetSlangModule(InvertHooks);
      property->SetSlangSpecialization("IShaderHooks", "InvertOutput");
    }
    ::Grab(renWin, probe);
    for (auto* property : properties)
    {
      property->RemoveAllSlangSpecializations();
      property->SetSlangSpecialization("ISurfaceOutput", "InvertFinish");
    }
    ::Grab(renWin, finished);

    const double parity =
      variant.RayCast ? ::DifferingCoverage(wgsl, slang) : ::DifferingFraction(wgsl, slang, 1);
    const double probed = ::DifferingFraction(slang, probe, 20);
    const double finishProbed = ::DifferingFraction(slang, finished, 20);
    bool ok = parity <= (variant.RayCast ? 0.005 : 0.001) && probed >= 0.005 &&
      finishProbed >= 0.005 && !observer->GetError() && !observer->GetWarning() &&
      output->GetOutput().size() == mark;
    std::cout << (ok ? "PASS " : "FAIL ") << variant.Name << ": " << 100 * parity
              << (variant.RayCast ? "% differ in coverage" : "% differ")
              << " from WGSL, the hooks probe changed " << 100 * probed << "%, the output probe "
              << 100 * finishProbed << "%\n";
    if (observer->GetError() || observer->GetWarning() || output->GetOutput().size() != mark)
    {
      std::cout << "  " << observer->GetErrorMessage() << observer->GetWarningMessage()
                << output->GetOutput().substr(mark) << "\n";
    }

    if (!variant.Lit)
    {
      observer->Clear();
      mark = output->GetOutput().size();
      for (auto* property : properties)
      {
        property->RemoveAllSlangSpecializations();
        property->SetSlangSpecialization("ILightingModel", "LambertLighting");
      }
      ::Grab(renWin, unlit);
      const double ignored = ::DifferingFraction(slang, unlit, 1);
      const std::string warnings = observer->GetWarningMessage() + output->GetOutput().substr(mark);
      const bool warned = !observer->GetError() &&
        warnings.find("ILightingModel = LambertLighting") != std::string::npos &&
        warnings.find("ERROR") == std::string::npos;
      const bool unlitOk = warned && ignored <= 0.001;
      std::cout << (unlitOk ? "PASS " : "FAIL ") << variant.Name
                << ": ILightingModel is ignored with a warning, " << 100 * ignored
                << "% differ from the Slang defaults\n";
      if (!unlitOk)
      {
        std::cout << "  " << observer->GetErrorMessage() << warnings << "\n";
      }
      ok = ok && unlitOk;
    }
    observer->Clear();
    mark = output->GetOutput().size();
    for (auto* property : properties)
    {
      property->SetSlangModule(BrokenHooks);
      property->RemoveAllSlangSpecializations();
      property->SetSlangSpecialization("IShaderHooks", "Broken");
    }
    const vtkLogger::Verbosity verbosity = vtkLogger::GetCurrentVerbosityCutoff();
    vtkLogger::SetStderrVerbosity(vtkLogger::VERBOSITY_OFF);
    ::Grab(renWin, broken);
    vtkLogger::SetStderrVerbosity(verbosity);
    const double brokenDiff = ::DifferingFraction(slang, broken, 1);
    const std::string errors = observer->GetErrorMessage() + output->GetOutput().substr(mark);
    const bool fellBack = errors.find("undeclared") != std::string::npos &&
      errors.find("using the program's default types") != std::string::npos &&
      errors.find("using the WGSL") == std::string::npos && brokenDiff <= 0.001;
    std::cout << (fellBack ? "PASS " : "FAIL ") << variant.Name
              << ": a module that does not compile renders the default types, " << 100 * brokenDiff
              << "% differ from them\n";
    if (!fellBack)
    {
      std::cout << "  " << errors << "\n";
    }
    ok = ok && fellBack;
    failures += ok ? 0 : 1;
  }
  const std::size_t mark = output->GetOutput().size();
  failures += ::CompositeKeepsItsGeometry() ? 0 : 1;
  if (output->GetOutput().size() != mark)
  {
    std::cout << "FAIL composite blocks: " << output->GetOutput().substr(mark) << "\n";
    ++failures;
  }
  return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
