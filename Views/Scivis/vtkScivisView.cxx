// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "vtkScivisView.h"

#include "vtkAxesActor.h"
#include "vtkBoundingBox.h"
#include "vtkCamera.h"
#include "vtkCommand.h"
#include "vtkCoordinate.h"
#include "vtkDataObject.h"
#include "vtkDoubleArray.h"
#include "vtkInformation.h"
#include "vtkIntArray.h"
#include "vtkInteractorObserver.h"
#include "vtkInteractorStyleDrawPolygon.h"
#include "vtkInteractorStyleRubberBand2D.h"
#include "vtkInteractorStyleRubberBand3D.h"
#include "vtkInteractorStyleTrackballCamera.h"
#include "vtkLight.h"
#include "vtkLightKit.h"
#include "vtkLookupTableManager.h"
#include "vtkMath.h"
#include "vtkObjectFactory.h"
#include "vtkOrientationMarkerWidget.h"
#include "vtkProp.h"
#include "vtkPropCollection.h"
#include "vtkRenderWindow.h"
#include "vtkRenderWindowInteractor.h"
#include "vtkRenderer.h"
#include "vtkRendererCollection.h"
#include "vtkScalarsToColors.h"
#include "vtkScivisDataRepresentation.h"
#include "vtkScivisExporter.h"
#include "vtkScivisRepresentation.h"
#include "vtkScivisScalarBars.h"
#include "vtkScivisSelector.h"
#include "vtkScivisWidgets.h"
#include "vtkSelection.h"
#include "vtkSelectionNode.h"
#include "vtkStreamingDemandDrivenPipeline.h"
#include "vtkVector.h"

#include <algorithm>
#include <cmath>
#include <cstring>

VTK_ABI_NAMESPACE_BEGIN
vtkStandardNewMacro(vtkScivisView);

namespace
{
//------------------------------------------------------------------------------
// Read the rubber-band rectangle out of the interactor style that reported a
// selection.  Returns false for a style that has no such rectangle to offer.
bool GetStyleSelectionRegion(vtkObject* style, int region[4])
{
  const int* start = nullptr;
  const int* end = nullptr;
  if (auto* band3D = vtkInteractorStyleRubberBand3D::SafeDownCast(style))
  {
    start = band3D->GetStartPosition();
    end = band3D->GetEndPosition();
  }
  else if (auto* band2D = vtkInteractorStyleRubberBand2D::SafeDownCast(style))
  {
    start = band2D->GetStartPosition();
    end = band2D->GetEndPosition();
  }
  else
  {
    return false;
  }
  region[0] = start[0];
  region[1] = start[1];
  region[2] = end[0];
  region[3] = end[1];
  return true;
}
}

//------------------------------------------------------------------------------
class vtkScivisView::Command : public vtkCommand
{
public:
  static Command* New() { return new Command(); }
  void Execute(vtkObject* caller, unsigned long eventId, void* callData) override
  {
    if (this->Target)
    {
      this->Target->ProcessEvents(caller, eventId, callData);
    }
  }
  void SetTarget(vtkScivisView* t) { this->Target = t; }

private:
  Command() { this->Target = nullptr; }
  vtkScivisView* Target;
};
//------------------------------------------------------------------------------
class vtkScivisView::Internals
{
public:
  std::vector<vtkSmartPointer<vtkScivisRepresentation>> Representations;
};
//------------------------------------------------------------------------------
vtkScivisView::vtkScivisView()
{
  this->Implementation = new Internals();
  this->Observer = vtkScivisView::Command::New();

  // Created here rather than on demand so that GetLookupTableManager() stays a
  // getter and does not move the view's modified time.
  this->LookupTableManager = vtkSmartPointer<vtkLookupTableManager>::New();
  this->ScalarBars->SetView(this);
  this->Widgets->SetView(this);
  this->HasSceneBounds = false;
  std::fill(this->SceneBounds, this->SceneBounds + 6, 0.0);
  this->Observer->SetTarget(this);

  this->Renderer = vtkSmartPointer<vtkRenderer>::New();
  this->RenderWindow = vtkSmartPointer<vtkRenderWindow>::New();
  this->RenderWindow->AddRenderer(this->Renderer);

  // 2D annotations go in a layer of their own above the scene, so that they
  // never end up behind geometry.
  this->AnnotationRenderer = vtkSmartPointer<vtkRenderer>::New();
  this->AnnotationRenderer->SetLayer(1);
  this->AnnotationRenderer->SetInteractive(false);
  this->AnnotationRenderer->AutomaticLightCreationOff();
  this->AnnotationRenderer->SetActiveCamera(this->Renderer->GetActiveCamera());
  // The scene's depth stays: the annotation layer has no use for depth of its own,
  // and what is drawn after it may need the scene's.
  this->AnnotationRenderer->PreserveDepthBufferOn();
  this->RenderWindow->SetNumberOfLayers(std::max(2, this->RenderWindow->GetNumberOfLayers()));
  this->RenderWindow->AddRenderer(this->AnnotationRenderer);
  // Whoever renders the window -- the view, an interactor, or an application
  // streaming frames from it -- gets an up-to-date view.
  this->RenderWindow->AddObserver(vtkCommand::StartEvent, this->Observer);

  // An interactor is created with the window rather than on demand, so that a
  // view can be configured before anything is drawn.
  vtkSmartPointer<vtkRenderWindowInteractor> interactor =
    vtkSmartPointer<vtkRenderWindowInteractor>::New();
  this->SetInteractor(interactor);

  this->FirstRender = true;
  this->InteractionMode = INTERACTION_MODE_3D;
  this->UseLightKitFlag = false;

  // Both built-in styles are created up front and kept for the life of the
  // view, so that switching interaction modes does not discard whatever the
  // application configured on them.  The selection observer is attached once
  // here rather than on every mode change.
  this->TrackballStyle = vtkSmartPointer<vtkInteractorStyleTrackballCamera>::New();
  this->RubberBandStyle = vtkSmartPointer<vtkInteractorStyleRubberBand3D>::New();
  this->RubberBandStyle->AddObserver(vtkCommand::SelectionChangedEvent, this->GetObserver());
  this->LassoStyle = vtkSmartPointer<vtkInteractorStyleDrawPolygon>::New();
  this->LassoStyle->AddObserver(vtkCommand::SelectionChangedEvent, this->GetObserver());
  this->GetInteractor()->SetInteractorStyle(this->TrackballStyle);

  // Set sensible defaults
  this->GetRenderWindow()->SetSize(1024, 768);

  // Gradient background
  this->Renderer->SetBackground(0.32, 0.34, 0.43);
  this->Renderer->SetBackground2(0.0, 0.0, 0.17);
  this->Renderer->SetGradientBackground(true);

  // vtkRenderer makes a headlight of its own whenever it is asked to render
  // with no lights, and offers no way to ask which light that was.  Owning one
  // here means the renderer is never lightless, so it never makes one, and
  // enabling the light kit can put back exactly what it displaced instead of
  // clearing everything the application added.
  this->DefaultLight->SetLightTypeToHeadlight();
  this->Renderer->AddLight(this->DefaultLight);

  // Selection lives in its own object; it needs to know which view it selects in.
  this->Selector->SetView(this);
  this->Exporter->SetView(this);

  // Orientation axes marker
  vtkNew<vtkAxesActor> axes;
  this->OrientationMarkerWidget->SetOrientationMarker(axes);
  this->OrientationMarkerWidget->SetInteractor(this->GetInteractor());
  this->OrientationMarkerWidget->SetDefaultRenderer(this->Renderer);
  this->OrientationMarkerWidget->SetViewport(0.0, 0.0, 0.2, 0.2);
  this->OrientationMarkerWidget->SetEnabled(1);
  this->OrientationMarkerWidget->SetInteractive(false);

  // The first render fits this camera to the scene only if it is still as made.
  this->UntouchedCamera = this->Renderer->GetActiveCamera();
  this->UntouchedCameraMTime = this->UntouchedCamera->GetMTime();
}

//------------------------------------------------------------------------------
vtkScivisView::~vtkScivisView()
{
  this->RemoveAllRepresentations();
  this->RenderWindow->RemoveObserver(this->Observer);
  this->Observer->SetTarget(nullptr);
  this->Observer->Delete();

  if (this->UseLightKitFlag)
  {
    this->LightKit->RemoveLightsFromRenderer(this->Renderer);
  }
  this->OrientationMarkerWidget->SetEnabled(0);
  delete this->Implementation;
}

//------------------------------------------------------------------------------
vtkMTimeType vtkScivisView::GetMTime()
{
  vtkMTimeType mTime = this->Superclass::GetMTime();
  // The background colors live on the renderer and the size and title on the
  // render window; neither is touched by rendering itself.
  mTime = std::max(mTime, this->Renderer->GetMTime());
  mTime = std::max(mTime, this->GetRenderWindow()->GetMTime());
  mTime = std::max(mTime, this->LightKit->GetMTime());
  mTime = std::max(mTime, this->OrientationMarkerWidget->GetMTime());
  mTime = std::max(mTime, this->Selector->GetMTime());
  mTime = std::max(mTime, this->Exporter->GetMTime());
  mTime = std::max(mTime, this->LookupTableManager->GetMTime());
  mTime = std::max(mTime, this->ScalarBars->GetMTime());
  mTime = std::max(mTime, this->Widgets->GetMTime());
  return mTime;
}

//------------------------------------------------------------------------------
void vtkScivisView::SetBackground(double r, double g, double b)
{
  double* current = this->GetBackground();
  if (current[0] == r && current[1] == g && current[2] == b)
  {
    return;
  }
  this->Renderer->SetBackground(r, g, b);
  this->Modified();
}

//------------------------------------------------------------------------------
double* vtkScivisView::GetBackground()
{
  return this->Renderer->GetBackground();
}

//------------------------------------------------------------------------------
void vtkScivisView::GetBackground(double rgb[3])
{
  this->Renderer->GetBackground(rgb[0], rgb[1], rgb[2]);
}

//------------------------------------------------------------------------------
void vtkScivisView::SetBackground2(double r, double g, double b)
{
  double* current = this->GetBackground2();
  if (current[0] == r && current[1] == g && current[2] == b)
  {
    return;
  }
  this->Renderer->SetBackground2(r, g, b);
  this->Modified();
}

//------------------------------------------------------------------------------
double* vtkScivisView::GetBackground2()
{
  return this->Renderer->GetBackground2();
}

//------------------------------------------------------------------------------
void vtkScivisView::GetBackground2(double rgb[3])
{
  this->Renderer->GetBackground2(rgb[0], rgb[1], rgb[2]);
}

//------------------------------------------------------------------------------
void vtkScivisView::SetGradientBackground(bool val)
{
  if (this->GetGradientBackground() == val)
  {
    return;
  }
  this->Renderer->SetGradientBackground(val);
  this->Modified();
}

//------------------------------------------------------------------------------
bool vtkScivisView::GetGradientBackground()
{
  return this->Renderer->GetGradientBackground();
}

//------------------------------------------------------------------------------
void vtkScivisView::SetWindowSize(int w, int h)
{
  int* current = this->GetWindowSize();
  if (current[0] == w && current[1] == h)
  {
    return;
  }
  this->GetRenderWindow()->SetSize(w, h);
  this->Modified();
}

//------------------------------------------------------------------------------
int* vtkScivisView::GetWindowSize()
{
  return this->GetRenderWindow()->GetSize();
}

//------------------------------------------------------------------------------
void vtkScivisView::GetWindowSize(int size[2])
{
  int* current = this->GetWindowSize();
  size[0] = current[0];
  size[1] = current[1];
}

//------------------------------------------------------------------------------
void vtkScivisView::SetWindowTitle(const char* title)
{
  const char* current = this->GetWindowTitle();
  if (current == title || (current && title && strcmp(current, title) == 0))
  {
    return;
  }
  this->GetRenderWindow()->SetWindowName(title);
  this->Modified();
}

//------------------------------------------------------------------------------
const char* vtkScivisView::GetWindowTitle()
{
  return this->GetRenderWindow()->GetWindowName();
}

//------------------------------------------------------------------------------
void vtkScivisView::SetOrientationAxesVisibility(bool val)
{
  if (this->GetOrientationAxesVisibility() == val)
  {
    return;
  }
  if (!this->OrientationMarkerWidget->GetInteractor())
  {
    vtkErrorMacro("The orientation axes need an interactor; give the view a render window "
                  "that has one.");
    return;
  }
  this->OrientationMarkerWidget->SetEnabled(val);
  this->Modified();
}

//------------------------------------------------------------------------------
bool vtkScivisView::GetOrientationAxesVisibility()
{
  return this->OrientationMarkerWidget->GetEnabled() != 0;
}

//------------------------------------------------------------------------------
vtkOrientationMarkerWidget* vtkScivisView::GetOrientationMarkerWidget()
{
  return this->OrientationMarkerWidget;
}

//------------------------------------------------------------------------------
void vtkScivisView::SetUseLightKit(bool val)
{
  if (this->UseLightKitFlag == val)
  {
    return;
  }
  this->UseLightKitFlag = val;
  if (val)
  {
    // The kit replaces this view's headlight and nothing else; lights the
    // application added are its own business and stay where they are.
    this->Renderer->RemoveLight(this->DefaultLight);
    this->LightKit->AddLightsToRenderer(this->Renderer);
  }
  else
  {
    this->LightKit->RemoveLightsFromRenderer(this->Renderer);
    this->Renderer->AddLight(this->DefaultLight);
  }
  this->Modified();
}

//------------------------------------------------------------------------------
bool vtkScivisView::GetUseLightKit()
{
  return this->UseLightKitFlag;
}

//------------------------------------------------------------------------------
vtkLightKit* vtkScivisView::GetLightKit()
{
  return this->LightKit;
}

//------------------------------------------------------------------------------
void vtkScivisView::SetInteractionMode(int mode)
{
  vtkInteractorObserver* style = nullptr;
  switch (mode)
  {
    case INTERACTION_MODE_3D:
      style = this->TrackballStyle;
      break;
    case INTERACTION_MODE_SELECTION:
      style = this->RubberBandStyle;
      break;
    case INTERACTION_MODE_LASSO:
      style = this->LassoStyle;
      break;
    case INTERACTION_MODE_CUSTOM:
      if (!this->CustomStyle)
      {
        vtkWarningMacro("INTERACTION_MODE_CUSTOM requires a style set with SetInteractorStyle().");
        return;
      }
      style = this->CustomStyle;
      break;
    default:
      vtkWarningMacro("Unknown interaction mode: " << mode);
      return;
  }
  if (this->InteractionMode == mode)
  {
    return;
  }
  this->InteractionMode = mode;
  if (vtkRenderWindowInteractor* interactor = this->GetInteractor())
  {
    interactor->SetInteractorStyle(style);
  }
  this->Modified();
}

//------------------------------------------------------------------------------
void vtkScivisView::SetInteractorStyle(vtkInteractorObserver* style)
{
  if (!style)
  {
    this->SetInteractionModeTo3D();
    return;
  }
  if (this->CustomStyle == style && this->InteractionMode == INTERACTION_MODE_CUSTOM)
  {
    return;
  }
  this->CustomStyle = style;
  this->InteractionMode = INTERACTION_MODE_CUSTOM;
  if (vtkRenderWindowInteractor* interactor = this->GetInteractor())
  {
    interactor->SetInteractorStyle(style);
  }
  this->Modified();
}

//------------------------------------------------------------------------------
vtkInteractorObserver* vtkScivisView::GetInteractorStyle()
{
  return this->GetInteractor() ? this->GetInteractor()->GetInteractorStyle() : nullptr;
}

//------------------------------------------------------------------------------
int vtkScivisView::GetInteractionMode()
{
  return this->InteractionMode;
}

//------------------------------------------------------------------------------
void vtkScivisView::ProcessEvents(
  vtkObject* caller, unsigned long eventId, void* vtkNotUsed(callData))
{
  if (caller == this->RenderWindow && eventId == vtkCommand::StartEvent)
  {
    // The window is being rendered directly rather than through Render().
    if (!this->Preparing)
    {
      this->PrepareForRendering();
    }
    return;
  }
  vtkRenderWindowInteractor* interactor = this->GetInteractor();
  if (interactor && caller == this->LassoStyle.GetPointer() &&
    eventId == vtkCommand::SelectionChangedEvent)
  {
    // A lasso: its corners, from the style.
    std::vector<vtkVector2i> corners = this->LassoStyle->GetPolygonPoints();
    vtkNew<vtkIntArray> points;
    points->SetNumberOfComponents(2);
    points->SetNumberOfTuples(static_cast<vtkIdType>(corners.size()));
    for (size_t i = 0; i < corners.size(); ++i)
    {
      points->SetTypedComponent(static_cast<vtkIdType>(i), 0, corners[i][0]);
      points->SetTypedComponent(static_cast<vtkIdType>(i), 1, corners[i][1]);
    }
    if (points->GetNumberOfTuples() >= 3)
    {
      this->Selector->SelectPolygon(points, interactor->GetShiftKey() != 0);
    }
  }
  else if (interactor && caller == interactor->GetInteractorStyle() &&
    eventId == vtkCommand::SelectionChangedEvent)
  {
    // The region is read from the style rather than from the event's call
    // data: the call data is an untyped blob whose layout only the rubber-band
    // styles define, while the style itself exposes the same numbers through
    // typed accessors.
    int region[4];
    if (GetStyleSelectionRegion(caller, region))
    {
      this->Selector->SelectRegion(
        region[0], region[1], region[2], region[3], interactor->GetShiftKey() != 0);
    }
    else
    {
      vtkWarningMacro("Ignoring SelectionChangedEvent from an interactor style that does not "
                      "expose a selection region.  Call SelectRegion() to drive selection from a "
                      "custom style.");
    }
  }
  else if (vtkScivisRepresentation::SafeDownCast(caller) &&
    eventId == vtkCommand::SelectionChangedEvent)
  {
    this->Render();
  }
  else if (auto* rep = vtkScivisRepresentation::SafeDownCast(caller))
  {
    // A push pipeline execution updated one of the representations.
    if (this->IsRepresentationPresent(rep) && eventId == vtkCommand::UpdateEvent)
    {
      this->Update();
    }
  }
}

//------------------------------------------------------------------------------
vtkScivisSelector* vtkScivisView::GetSelector()
{
  return this->Selector;
}

//------------------------------------------------------------------------------
vtkScivisExporter* vtkScivisView::GetExporter()
{
  return this->Exporter;
}

//------------------------------------------------------------------------------
vtkCamera* vtkScivisView::GetCamera()
{
  return this->Renderer->GetActiveCamera();
}

//------------------------------------------------------------------------------
void vtkScivisView::SetViewDirection(double look[3], double up[3])
{
  this->SetViewDirection(look[0], look[1], look[2], up[0], up[1], up[2]);
}

//------------------------------------------------------------------------------
void vtkScivisView::SetViewDirection(
  double lookX, double lookY, double lookZ, double upX, double upY, double upZ)
{
  vtkCamera* camera = this->GetCamera();
  // Put the camera at the origin looking along the direction asked for; framing
  // then slides it back along that direction until the scene fits.
  camera->SetPosition(0.0, 0.0, 0.0);
  camera->SetFocalPoint(lookX, lookY, lookZ);
  camera->SetViewUp(upX, upY, upZ);
  this->ResetCamera();
}

//------------------------------------------------------------------------------
void vtkScivisView::ViewPositiveX()
{
  this->SetViewDirection(1.0, 0.0, 0.0, 0.0, 0.0, 1.0);
}

//------------------------------------------------------------------------------
void vtkScivisView::ViewNegativeX()
{
  this->SetViewDirection(-1.0, 0.0, 0.0, 0.0, 0.0, 1.0);
}

//------------------------------------------------------------------------------
void vtkScivisView::ViewPositiveY()
{
  this->SetViewDirection(0.0, 1.0, 0.0, 0.0, 0.0, 1.0);
}

//------------------------------------------------------------------------------
void vtkScivisView::ViewNegativeY()
{
  this->SetViewDirection(0.0, -1.0, 0.0, 0.0, 0.0, 1.0);
}

//------------------------------------------------------------------------------
void vtkScivisView::ViewPositiveZ()
{
  this->SetViewDirection(0.0, 0.0, 1.0, 0.0, 1.0, 0.0);
}

//------------------------------------------------------------------------------
void vtkScivisView::ViewNegativeZ()
{
  this->SetViewDirection(0.0, 0.0, -1.0, 0.0, 1.0, 0.0);
}

//------------------------------------------------------------------------------
void vtkScivisView::ViewIsometric()
{
  vtkCamera* camera = this->GetCamera();
  camera->SetPosition(0.0, 0.0, 0.0);
  camera->SetFocalPoint(0.0, 0.0, -1.0);
  camera->SetViewUp(0.0, 1.0, 0.0);
  // Turn 45 degrees about the up axis and rise until all three axes are equally
  // foreshortened, which is asin(tan(30 degrees)), about 35.26 degrees.
  const double elevation = vtkMath::DegreesFromRadians(std::asin(std::tan(vtkMath::Pi() / 6.0)));
  camera->Azimuth(45.0);
  camera->Elevation(elevation);
  camera->OrthogonalizeViewUp();
  this->ResetCamera();
}

//------------------------------------------------------------------------------
void vtkScivisView::Start()
{
  this->Render();
  if (vtkRenderWindowInteractor* interactor = this->GetInteractor())
  {
    interactor->Start();
  }
  else
  {
    vtkErrorMacro("There is no interactor to start; give the view a render window that has one.");
  }
}

//------------------------------------------------------------------------------
void vtkScivisView::Render()
{
  if (this->FirstRender)
  {
    this->PrepareForRendering();
    // Fit the camera to the scene, unless the application placed it already (a
    // saved view, a camera of its own): it is not the camera the view made, or it
    // was changed since.
    vtkCamera* camera = this->Renderer->GetActiveCamera();
    if (camera == this->UntouchedCamera && camera->GetMTime() == this->UntouchedCameraMTime)
    {
      this->Renderer->ResetCamera();
    }
    this->FirstRender = false;
  }
  this->PrepareForRendering();
  this->Preparing = true; // prepared just now: the window's StartEvent need not
  this->RenderWindow->Render();
  this->Preparing = false;
}

//------------------------------------------------------------------------------
void vtkScivisView::PrintSelf(ostream& os, vtkIndent indent)
{
  this->Superclass::PrintSelf(os, indent);
  os << indent << "FirstRender: " << this->FirstRender << "\n";
  os << indent << "ViewTime: " << this->ViewTime << (this->ViewTimeValid ? "" : " (not set)")
     << "\n";
  os << indent << "ScalarBars:\n";
  this->ScalarBars->PrintSelf(os, indent.GetNextIndent());
  os << indent << "OrientationAxesVisibility: " << this->OrientationMarkerWidget->GetEnabled()
     << "\n";
  os << indent << "UseLightKit: " << this->UseLightKitFlag << "\n";
  os << indent << "InteractionMode: " << this->InteractionMode << "\n";
}

VTK_ABI_NAMESPACE_END

//------------------------------------------------------------------------------
vtkCommand* vtkScivisView::GetObserver()
{
  return this->Observer;
}

//------------------------------------------------------------------------------
vtkRenderer* vtkScivisView::GetRenderer()
{
  return this->Renderer;
}

//------------------------------------------------------------------------------
vtkRenderer* vtkScivisView::GetAnnotationRenderer()
{
  return this->AnnotationRenderer;
}

//------------------------------------------------------------------------------
void vtkScivisView::SetRenderer(vtkRenderer* renderer)
{
  if (!renderer || renderer == this->Renderer)
  {
    return;
  }

  // Carry the props across, so that representations already in this view go on
  // being drawn by the renderer that replaces the old one.
  vtkPropCollection* props = this->Renderer->GetViewProps();
  props->InitTraversal();
  while (vtkProp* prop = props->GetNextProp())
  {
    renderer->AddViewProp(prop);
  }
  this->RenderWindow->RemoveRenderer(this->Renderer);
  this->RenderWindow->AddRenderer(renderer);
  this->Renderer = renderer;
  // Annotations stay above the scene and keep following its camera.
  renderer->SetLayer(0);
  this->AnnotationRenderer->SetActiveCamera(renderer->GetActiveCamera());
  this->Modified();
}

//------------------------------------------------------------------------------
vtkRenderWindow* vtkScivisView::GetRenderWindow()
{
  return this->RenderWindow;
}

//------------------------------------------------------------------------------
void vtkScivisView::SetRenderWindow(vtkRenderWindow* window)
{
  if (!window)
  {
    vtkErrorMacro("SetRenderWindow() needs a window; ignoring a null one.");
    return;
  }
  if (window == this->RenderWindow)
  {
    return;
  }

  // The marker is switched off while the interactor it knows about is still
  // alive.  Left enabled, it is disabled for us as that interactor goes away
  // with the window, and complains about being disabled without one.
  const bool markerWasEnabled = this->OrientationMarkerWidget->GetEnabled() != 0;
  if (markerWasEnabled)
  {
    this->OrientationMarkerWidget->SetEnabled(0);
  }

  // The renderers belong to the view rather than to the window that happened to
  // be showing them, so they move across.  The lights and the light kit go with
  // them, being the renderer's own, and the selector holds the view rather than
  // the window, so neither needs anything doing to it here.
  vtkRendererCollection* renderers = this->RenderWindow->GetRenderers();
  while (renderers->GetNumberOfItems())
  {
    vtkRenderer* renderer = renderers->GetFirstRenderer();
    renderer->SetRenderWindow(nullptr);
    window->AddRenderer(renderer);
    this->RenderWindow->RemoveRenderer(renderer);
  }

  // The annotation layer needs a layer to be in, and renders of the new window
  // prepare the view just as renders of the old one did.
  window->SetNumberOfLayers(std::max(2, window->GetNumberOfLayers()));
  this->RenderWindow->RemoveObserver(this->Observer);
  window->AddObserver(vtkCommand::StartEvent, this->Observer);

  // So does the interactor style, whichever interactor is carrying it.
  vtkSmartPointer<vtkInteractorObserver> style =
    this->GetInteractor() ? this->GetInteractor()->GetInteractorStyle() : nullptr;
  this->RenderWindow = window;
  if (vtkRenderWindowInteractor* interactor = this->GetInteractor())
  {
    if (style)
    {
      interactor->SetInteractorStyle(style);
    }
    // The marker listens to an interactor rather than to a window, and the one
    // it was given when this view was built belongs to the window just left.
    this->OrientationMarkerWidget->SetInteractor(interactor);
    if (markerWasEnabled)
    {
      this->OrientationMarkerWidget->SetEnabled(1);
    }
  }
  this->Modified();
}

//------------------------------------------------------------------------------
vtkRenderWindowInteractor* vtkScivisView::GetInteractor()
{
  return this->RenderWindow->GetInteractor();
}

//------------------------------------------------------------------------------
void vtkScivisView::SetInteractor(vtkRenderWindowInteractor* interactor)
{
  if (interactor == this->GetInteractor())
  {
    return;
  }

  const bool markerEnabled = this->OrientationMarkerWidget->GetEnabled() != 0;
  if (markerEnabled)
  {
    this->OrientationMarkerWidget->SetEnabled(0);
  }

  // Whatever style was installed belongs to the view rather than to the
  // interactor that happened to be carrying it.
  vtkSmartPointer<vtkInteractorObserver> style =
    this->GetInteractor() ? this->GetInteractor()->GetInteractorStyle() : nullptr;
  this->RenderWindow->SetInteractor(interactor);
  if (vtkRenderWindowInteractor* current = this->GetInteractor())
  {
    if (style)
    {
      current->SetInteractorStyle(style);
    }
    // The marker listens to an interactor, not to the view, so it has to be
    // told about the one that just replaced the old.
    this->OrientationMarkerWidget->SetInteractor(current);
    if (markerEnabled)
    {
      this->OrientationMarkerWidget->SetEnabled(1);
    }
  }
  this->Modified();
}

//------------------------------------------------------------------------------
void vtkScivisView::AddRepresentation(vtkScivisRepresentation* rep)
{
  if (!rep || this->IsRepresentationPresent(rep))
  {
    return;
  }

  // Added before AddToView() is called, so that a representation adding one of
  // its own from inside AddToView() lands after this one rather than before.
  auto& reps = this->Implementation->Representations;
  const size_t index = reps.size();
  reps.emplace_back(rep);

  if (rep->AddToView(this))
  {
    rep->AddObserver(vtkCommand::SelectionChangedEvent, this->GetObserver());
    rep->AddObserver(vtkCommand::UpdateEvent, this->GetObserver());
    this->AddRepresentationInternal(rep);
  }
  else
  {
    // The representation refused this view.
    reps.erase(reps.begin() + index);
  }
}

//------------------------------------------------------------------------------
void vtkScivisView::SetRepresentation(vtkScivisRepresentation* rep)
{
  this->RemoveAllRepresentations();
  this->AddRepresentation(rep);
}

//------------------------------------------------------------------------------
void vtkScivisView::RemoveRepresentation(vtkScivisRepresentation* rep)
{
  if (!this->IsRepresentationPresent(rep))
  {
    return;
  }
  this->RemoveRepresentationInternal(rep);
  rep->RemoveObserver(this->GetObserver());
  rep->RemoveFromView(this);
  auto& reps = this->Implementation->Representations;
  reps.erase(std::find(reps.begin(), reps.end(), rep));
}

//------------------------------------------------------------------------------
void vtkScivisView::RemoveAllRepresentations()
{
  while (!this->Implementation->Representations.empty())
  {
    this->RemoveRepresentation(this->Implementation->Representations.back());
  }
}

//------------------------------------------------------------------------------
int vtkScivisView::GetNumberOfRepresentations()
{
  return static_cast<int>(this->Implementation->Representations.size());
}

//------------------------------------------------------------------------------
vtkScivisRepresentation* vtkScivisView::GetRepresentation(int index)
{
  if (index < 0 || index >= this->GetNumberOfRepresentations())
  {
    return nullptr;
  }
  return this->Implementation->Representations[index];
}

//------------------------------------------------------------------------------
bool vtkScivisView::IsRepresentationPresent(vtkScivisRepresentation* rep)
{
  const auto& reps = this->Implementation->Representations;
  return rep && std::find(reps.begin(), reps.end(), rep) != reps.end();
}

//------------------------------------------------------------------------------
void vtkScivisView::Update()
{
  for (auto& rep : this->Implementation->Representations)
  {
    if (auto* dataRep = vtkScivisDataRepresentation::SafeDownCast(rep))
    {
      if (this->ViewTimeValid)
      {
        dataRep->SetUpdateTime(this->ViewTime);
      }
      else
      {
        dataRep->ResetUpdateTime();
      }
    }
    rep->Update();
  }
}

//------------------------------------------------------------------------------
void vtkScivisView::SetViewTime(double time)
{
  if (this->ViewTimeValid && this->ViewTime == time)
  {
    return;
  }
  this->ViewTime = time;
  this->ViewTimeValid = true;
  this->Modified();
}

//------------------------------------------------------------------------------
void vtkScivisView::ResetViewTime()
{
  if (!this->ViewTimeValid)
  {
    return;
  }
  this->ViewTimeValid = false;
  this->Modified();
}

//------------------------------------------------------------------------------
namespace
{
// Calls @a visit with the information of every input of the view's data
// representations, after bringing pipeline information up to date.
template <typename Visit>
void ForEachDataInput(
  const std::vector<vtkSmartPointer<vtkScivisRepresentation>>& reps, Visit visit)
{
  for (const auto& rep : reps)
  {
    auto* dataRep = vtkScivisDataRepresentation::SafeDownCast(rep);
    if (!dataRep || dataRep->GetNumberOfInputPorts() == 0 ||
      dataRep->GetNumberOfInputConnections(0) == 0)
    {
      continue;
    }
    dataRep->UpdateInformation();
    for (int port = 0; port < dataRep->GetNumberOfInputPorts(); ++port)
    {
      for (int conn = 0; conn < dataRep->GetNumberOfInputConnections(port); ++conn)
      {
        if (vtkInformation* info = dataRep->GetInputInformation(port, conn))
        {
          visit(info);
        }
      }
    }
  }
}
}

//------------------------------------------------------------------------------
std::vector<double> vtkScivisView::GetTimeSteps()
{
  using SDDP = vtkStreamingDemandDrivenPipeline;
  std::vector<double> steps;
  ForEachDataInput(this->Implementation->Representations,
    [&](vtkInformation* info)
    {
      if (info->Has(SDDP::TIME_STEPS()))
      {
        const double* values = info->Get(SDDP::TIME_STEPS());
        steps.insert(steps.end(), values, values + info->Length(SDDP::TIME_STEPS()));
      }
    });
  std::sort(steps.begin(), steps.end());
  steps.erase(std::unique(steps.begin(), steps.end()), steps.end());
  return steps;
}

//------------------------------------------------------------------------------
bool vtkScivisView::GetTimeRange(double range[2])
{
  using SDDP = vtkStreamingDemandDrivenPipeline;
  bool found = false;
  double low = VTK_DOUBLE_MAX;
  double high = VTK_DOUBLE_MIN;
  ForEachDataInput(this->Implementation->Representations,
    [&](vtkInformation* info)
    {
      if (info->Has(SDDP::TIME_RANGE()))
      {
        const double* r = info->Get(SDDP::TIME_RANGE());
        low = std::min(low, r[0]);
        high = std::max(high, r[1]);
        found = true;
      }
    });
  if (found)
  {
    range[0] = low;
    range[1] = high;
  }
  return found;
}

//------------------------------------------------------------------------------
void vtkScivisView::SetLookupTableManager(vtkLookupTableManager* manager)
{
  if (this->LookupTableManager == manager)
  {
    return;
  }
  // A view without a manager could not color anything, so null installs a fresh
  // one rather than leaving the view without.
  this->LookupTableManager =
    manager ? manager : vtkSmartPointer<vtkLookupTableManager>::New().Get();
  this->Modified();
}

//------------------------------------------------------------------------------
vtkLookupTableManager* vtkScivisView::GetLookupTableManager()
{
  return this->LookupTableManager;
}

//------------------------------------------------------------------------------
vtkScivisScalarBars* vtkScivisView::GetScalarBars()
{
  return this->ScalarBars;
}

//------------------------------------------------------------------------------
vtkScivisWidgets* vtkScivisView::GetWidgets()
{
  return this->Widgets;
}

//------------------------------------------------------------------------------
bool vtkScivisView::GetSceneBounds(double bounds[6])
{
  vtkBoundingBox box;
  for (int i = 0; i < this->GetNumberOfRepresentations(); ++i)
  {
    auto* rep = vtkScivisDataRepresentation::SafeDownCast(this->GetRepresentation(i));
    if (!rep || !rep->GetVisibility())
    {
      continue;
    }
    double representationBounds[6];
    if (rep->GetBounds(representationBounds) && vtkBoundingBox::IsValid(representationBounds))
    {
      box.AddBounds(representationBounds);
    }
  }
  if (!box.IsValid())
  {
    return false;
  }
  box.GetBounds(bounds);
  return true;
}

//------------------------------------------------------------------------------
void vtkScivisView::PrepareForRendering()
{
  // Render() prepares and then renders the window, whose StartEvent would
  // prepare again; preparing once per frame is enough.
  this->Preparing = true;
  this->Update();

  // Bounds are worth reporting only once the representations are up to date,
  // and only while there is still time for a listener to resize itself.
  double bounds[6];
  const bool valid = this->GetSceneBounds(bounds);
  if (valid != this->HasSceneBounds ||
    (valid && !std::equal(bounds, bounds + 6, this->SceneBounds)))
  {
    this->HasSceneBounds = valid;
    if (valid)
    {
      std::copy(bounds, bounds + 6, this->SceneBounds);
    }
    this->InvokeEvent(vtkScivisView::BoundsChangedEvent, valid ? this->SceneBounds : nullptr);
  }

  this->ScalarBars->Update();
  this->Preparing = false;
}

//------------------------------------------------------------------------------
void vtkScivisView::ResetCamera()
{
  this->PrepareForRendering();
  this->Renderer->ResetCamera();
}
