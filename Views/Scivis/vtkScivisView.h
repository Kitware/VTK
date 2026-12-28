// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

/**
 * @class   vtkScivisView
 * @brief   A ready-made rendering assembly for scientific visualization.
 *
 * Every VTK rendering program builds the same thing by hand: a renderer, a
 * render window, an interactor, an interactor style, a light, an orientation
 * marker, and the wiring between them.  vtkScivisView is that assembly, already
 * built.  A view you have just created draws something reasonable before you
 * configure anything, and it stays consistent when you replace a piece of it:
 * hand it a render window of your own and the renderers move across, while an
 * interactor style you had installed survives the change.
 *
 * @par Getting started:
 * Create representations, configure them, and add them to the view.  Start()
 * enters the interactive event loop.
 * @code
 * vtkNew<vtkScivisView> view;
 * vtkNew<vtkSurfaceRepresentation> rep;
 * rep->SetInputConnection(source->GetOutputPort());
 * rep->SetColor(0.8, 0.2, 0.2);
 * view->AddRepresentation(rep);
 * view->ResetCamera();
 * view->Start();
 * @endcode
 *
 * @par What the view itself owns:
 * Whatever is true of the scene as a whole.
 * - the background, and the render window and its title
 * - how the scene is lit: a single headlight, or a five light kit
 * - how the user interacts with it, and the orientation axes marker
 * - what is selected in it
 * - framing the camera, bringing every representation up to date, and drawing
 *
 * @par
 * Whatever is true of one thing being drawn -- its data, its geometry, its
 * color -- belongs to that representation instead.  That line is worth
 * remembering, because it is what says where any given piece of API lives.
 *
 * @par Reaching further in:
 * The view is deliberately not a mirror of the objects underneath it.  Where
 * you need more than the scene-wide API above, ask it for the object that owns
 * what you are after.
 * - GetRenderer() for lights and props of your own
 * - GetLightKit() for the light rig's intensity, warmth, angle and ratios
 * - GetOrientationMarkerWidget() for the axes marker's viewport and marker
 * - GetScalarBars() for the bars labelling what the colors mean
 * - GetWidgets() for the things the user takes hold of
 * - GetSelector() for how a screen region becomes a selection
 * - GetExporter() for writing the scene out as a picture or as geometry
 *
 * @par A family of its own:
 * This is not a vtkView, and it shows only vtkScivisRepresentations.  The
 * information visualization views and representations are a separate family
 * sharing no base class with this one: they drive their own render passes and
 * labelling, and carry annotation links and themes that mean nothing here.
 * Neither family can stand in for the other, and the type system says so rather
 * than a downcast at run time.
 *
 * @sa vtkScivisRepresentation vtkScivisDataRepresentation vtkScivisSelector
 * vtkSurfaceRepresentation vtkVolumeRepresentation
 */

#ifndef vtkScivisView_h
#define vtkScivisView_h

#include "vtkCommand.h" // For the event id
#include "vtkNew.h"     // For ivars
#include "vtkObject.h"
#include "vtkSmartPointer.h"      // For ivars
#include "vtkViewsScivisModule.h" // For export macro
#include "vtkWrappingHints.h"     // For VTK_MARSHALAUTO

#include <vector> // For GetTimeSteps()

VTK_ABI_NAMESPACE_BEGIN
class vtkInteractorObserver;
class vtkInteractorStyleDrawPolygon;
class vtkInteractorStyleRubberBand3D;
class vtkInteractorStyleTrackballCamera;
class vtkLight;
class vtkCamera;
class vtkLightKit;
class vtkLookupTableManager;
class vtkOrientationMarkerWidget;
class vtkScivisSelector;
class vtkScivisExporter;
class vtkRenderWindow;
class vtkRenderWindowInteractor;
class vtkRenderer;
class vtkScivisRepresentation;
class vtkScivisScalarBars;
class vtkScivisWidgets;

class VTKVIEWSSCIVIS_EXPORT VTK_MARSHALAUTO vtkScivisView : public vtkObject
{
public:
  static vtkScivisView* New();
  vtkTypeMacro(vtkScivisView, vtkObject);
  void PrintSelf(ostream& os, vtkIndent indent) override;

  /**
   * The view stores its configuration on the renderer, render window, light kit
   * and orientation marker widget rather than in its own ivars, so the modified
   * time reported here is the latest of this object's own and theirs.  Note
   * that this makes the view report scene changes too, since adding or removing
   * a representation modifies the renderer.
   */
  vtkMTimeType GetMTime() override;

  ///@{
  /**
   * The representations this view shows.
   *
   * AddRepresentation() offers the view to the representation and drops it
   * again if the representation refuses, which is how a representation declines
   * a view it cannot work in.  SetRepresentation() is the same after removing
   * whatever is already there.
   */
  void AddRepresentation(vtkScivisRepresentation* rep);
  void SetRepresentation(vtkScivisRepresentation* rep);
  void RemoveRepresentation(vtkScivisRepresentation* rep);
  void RemoveAllRepresentations();
  int GetNumberOfRepresentations();
  vtkScivisRepresentation* GetRepresentation(int index = 0);
  bool IsRepresentationPresent(vtkScivisRepresentation* rep);
  ///@}

  ///@{
  /**
   * The renderer, render window and interactor this view draws with.  All three
   * are created with the view; setting one replaces it, and the others are
   * rewired to match -- the renderers move to a window given here, and an
   * interactor style already in use survives the change.  This is what an
   * application does to draw the view into a window of its own.
   */
  vtkRenderer* GetRenderer();
  void SetRenderer(vtkRenderer* renderer);
  ///@}

  /**
   * The renderer 2D annotations are drawn in: text overlays and scalar bars.
   * It is a layer above GetRenderer() covering the same viewport and sharing
   * its camera, and it is not interactive, so picking and selection reach the
   * scene underneath.
   */
  VTK_MARSHALEXCLUDE(VTK_MARSHAL_EXCLUDE_REASON_IS_INTERNAL)
  vtkRenderer* GetAnnotationRenderer();

  ///@{
  vtkRenderWindow* GetRenderWindow();
  void SetRenderWindow(vtkRenderWindow* window);
  vtkRenderWindowInteractor* GetInteractor();
  void SetInteractor(vtkRenderWindowInteractor* interactor);
  ///@}

  ///@{
  /**
   * Set/Get the background color of the renderer.  SetBackground sets the
   * bottom color of the gradient, SetBackground2 the top color.
   */
  void SetBackground(double r, double g, double b);
  double* GetBackground() VTK_SIZEHINT(3);
  void GetBackground(double rgb[3]);
  void SetBackground2(double r, double g, double b);
  double* GetBackground2() VTK_SIZEHINT(3);
  void GetBackground2(double rgb[3]);
  void SetGradientBackground(bool val);
  bool GetGradientBackground();
  ///@}

  ///@{
  /**
   * Set/Get the render window size and title.
   */
  void SetWindowSize(int w, int h);
  int* GetWindowSize() VTK_SIZEHINT(2);
  void GetWindowSize(int size[2]);
  void SetWindowTitle(const char* title);
  const char* GetWindowTitle();
  ///@}

  ///@{
  /**
   * Show or hide the orientation axes marker in the lower-left corner
   * of the render window.  The marker shows the current camera
   * orientation as an interactive XYZ axes triad.  Default is on.
   */
  void SetOrientationAxesVisibility(bool val);
  bool GetOrientationAxesVisibility();
  ///@}

  /**
   * The orientation marker widget itself, for its viewport, its marker, and
   * whether the user can move and resize it.
   */
  vtkOrientationMarkerWidget* GetOrientationMarkerWidget();

  ///@{
  /**
   * Enable or disable the light kit: a five light rig -- key, fill, headlight
   * and two back lights -- managed by vtkLightKit.  Default is off, which
   * leaves the scene lit by a single headlight the view owns.
   *
   * Only that headlight gives way to the kit.  Lights added to the renderer,
   * which GetRenderer() returns, keep lighting the scene whether the kit is on
   * or off, and survive it being switched either way.
   */
  void SetUseLightKit(bool val);
  bool GetUseLightKit();
  ///@}

  /**
   * The light kit itself, for its intensity, warmth, angle and ratio
   * parameters.  Only has an effect while the light kit is enabled.
   *
   * Lights of your own are not part of the kit: add them to the renderer,
   * which GetRenderer() returns, with vtkRenderer::AddLight().
   */
  vtkLightKit* GetLightKit();

  ///@{
  /**
   * Interaction mode constants.
   * INTERACTION_MODE_3D uses vtkInteractorStyleTrackballCamera (default).
   * INTERACTION_MODE_SELECTION uses vtkInteractorStyleRubberBand3D for
   * rubber-band selection; INTERACTION_MODE_LASSO uses
   * vtkInteractorStyleDrawPolygon for a lasso (the selector's SelectPolygon()).
   * Mode switching is programmatic; applications typically expose it through a
   * toolbar or keyboard shortcut.
   * INTERACTION_MODE_CUSTOM reports that a style supplied through
   * SetInteractorStyle() is installed; it cannot be selected directly.
   *
   * The view owns one instance of each built-in style and switches between
   * them, so any configuration applied to a style survives a mode change.
   */
  enum
  {
    INTERACTION_MODE_3D = 0,
    INTERACTION_MODE_SELECTION = 1,
    INTERACTION_MODE_CUSTOM = 2,
    INTERACTION_MODE_LASSO = 3
  };
  void SetInteractionMode(int mode);
  int GetInteractionMode();
  void SetInteractionModeTo3D() { this->SetInteractionMode(INTERACTION_MODE_3D); }
  void SetInteractionModeToSelection() { this->SetInteractionMode(INTERACTION_MODE_SELECTION); }
  void SetInteractionModeToLasso() { this->SetInteractionMode(INTERACTION_MODE_LASSO); }
  ///@}

  ///@{
  /**
   * Install an interactor style of your own, for interaction the built-in
   * modes do not cover -- a 2D or terrain camera, or a
   * vtkInteractorStyleManipulator configured with your own button bindings.
   * The view holds a reference to the style and reports
   * INTERACTION_MODE_CUSTOM until a built-in mode is selected again, at which
   * point the custom style is remembered and can be restored by setting it
   * once more.  Passing nullptr returns to INTERACTION_MODE_3D.
   *
   * To drive selection from a custom style, call SelectRegion() from its event
   * handling.  The view does not interpret events from a style it does not
   * know.
   *
   * GetInteractorStyle() returns the style currently installed on the
   * interactor, built-in or custom.
   */
  VTK_MARSHALEXCLUDE(VTK_MARSHAL_EXCLUDE_REASON_NOT_SUPPORTED)
  void SetInteractorStyle(vtkInteractorObserver* style);
  VTK_MARSHALEXCLUDE(VTK_MARSHAL_EXCLUDE_REASON_NOT_SUPPORTED)
  vtkInteractorObserver* GetInteractorStyle();
  ///@}

  ///@{
  /**
   * The lookup tables the view colors through, keyed by array name.
   *
   * Every representation drawing a given array is offered the same table, so
   * that representations of one array come out the same color and span one
   * range.  Share a manager between views to keep their colors in step; a view
   * that is not given one has its own.  Setting null installs a fresh one
   * rather than leaving the view without.
   */
  void SetLookupTableManager(vtkLookupTableManager* manager);
  vtkLookupTableManager* GetLookupTableManager();
  ///@}

  /**
   * The scalar bars kept for what the representations are drawing: whether they
   * are maintained at all, whether the user can move them, and the bars
   * themselves.
   *
   * @code
   * view->GetScalarBars()->DraggableOn();
   * view->GetScalarBars()->GetActor("Temperature", assoc)->SetTitle("T (K)");
   * @endcode
   */
  vtkScivisScalarBars* GetScalarBars();

  /**
   * The widgets the user takes hold of: a ruler across the data, a plane to
   * clip it with, a box to crop it to.  Adding one here wires it to this view's
   * interactor and renderer and places it over the scene.
   *
   * @code
   * view->GetWidgets()->AddDistance();
   * @endcode
   */
  VTK_MARSHALEXCLUDE(VTK_MARSHAL_EXCLUDE_REASON_IS_INTERNAL)
  vtkScivisWidgets* GetWidgets();

  /**
   * Selection: how a screen region becomes a selection, whether points or cells
   * come back, and what was picked last.
   *
   * The view keeps only the interaction side of selection -- which interactor
   * style is installed, and so whether a drag draws a rubber band at all.  What
   * a rubber band then does is the selector's, and application code drives it
   * the same way:
   *
   * @code
   * view->GetSelector()->SetModeToFrustum();
   * view->GetSelector()->SelectRegion(10, 10, 200, 200);
   * @endcode
   */
  vtkScivisSelector* GetSelector();

  /**
   * Getting the scene out: a picture of it, or the geometry in it.  How a
   * capture comes out -- how large, and whether its background is transparent
   * -- is the exporter's, and application code drives it the same way:
   *
   * @code
   * view->GetExporter()->SetMagnification(2);
   * view->GetExporter()->SaveScreenshot("frame.png");
   * view->GetExporter()->ExportScene("scene.gltf");
   * @endcode
   */
  VTK_MARSHALEXCLUDE(VTK_MARSHAL_EXCLUDE_REASON_IS_INTERNAL)
  vtkScivisExporter* GetExporter();

  /**
   * The camera the scene is viewed with, for anything finer than the framing
   * and the standard directions below -- a parallel projection, a view angle,
   * or a position worked out by the application.
   */
  vtkCamera* GetCamera();

  ///@{
  /**
   * Look at the scene from a standard direction and frame it.
   *
   * The camera is left looking along the named axis with a sensible up vector,
   * and then framed on everything the representations are drawing, as
   * ResetCamera() does.  These follow the conventions ParaView uses:
   *
   * - ViewPositiveX() looks along +X, the right side, up +Z
   * - ViewNegativeX() looks along -X, the left side, up +Z
   * - ViewPositiveY() looks along +Y, the front, up +Z
   * - ViewNegativeY() looks along -Y, the back, up +Z
   * - ViewPositiveZ() looks along +Z, the top, up +Y
   * - ViewNegativeZ() looks along -Z, the bottom, up +Y
   * - ViewIsometric() looks from 45 degrees round and about 35 degrees up
   *
   * Like any other camera move -- one made through GetCamera(), or one the user
   * makes by dragging -- these show up in the view's modified time, because the
   * camera belongs to the renderer and the renderer's modified time is part of
   * the view's.
   */
  void ViewPositiveX();
  void ViewNegativeX();
  void ViewPositiveY();
  void ViewNegativeY();
  void ViewPositiveZ();
  void ViewNegativeZ();
  void ViewIsometric();
  ///@}

  /**
   * Look along @a look with @a up pointing up, and frame the scene.  The
   * direction runs from the camera towards what it is looking at, so the
   * standard directions above are this with one axis picked out.
   *
   * In Python this is the view_direction property, a (look, up) pair.  It moves
   * the camera, whose own settings are what a saved view holds.
   */
  VTK_MARSHALEXCLUDE(VTK_MARSHAL_EXCLUDE_REASON_IS_REDUNDANT)
  void SetViewDirection(double look[3], double up[3]);
  VTK_MARSHALEXCLUDE(VTK_MARSHAL_EXCLUDE_REASON_IS_REDUNDANT)
  void SetViewDirection(
    double lookX, double lookY, double lookZ, double upX, double upY, double upZ);

  /**
   * Events this view fires.
   *
   * BoundsChangedEvent is fired when the extent of what the representations are
   * drawing changes, before anything is drawn, with the new bounds as call
   * data.  It is how something that has to fit the scene -- axes around it, a
   * scale bar measuring it -- is told to resize without polling for it.  Bounds
   * come from the representations rather than from the renderer's props, so
   * whatever is listening does not feed its own size back in.
   */
  enum
  {
    BoundsChangedEvent = vtkCommand::UserEvent + 1
  };

  /**
   * The extent of what the visible representations are drawing, which is not
   * the same as what the renderer would report: this is the data, and takes no
   * account of annotations drawn around it.
   *
   * Returns false and leaves @a bounds untouched when nothing with data is
   * being drawn.
   */
  bool GetSceneBounds(double bounds[6]);

  void Start();

  /**
   * Bring every representation up to date and draw.  The camera is framed on
   * the scene the first time, unless the application set it already (changed
   * the view's camera, or gave the renderer another), and left alone after that.
   */
  virtual void Render();

  /**
   * Frame the camera on everything the representations are drawing.
   */
  virtual void ResetCamera();

  /**
   * Bring every representation up to date without drawing.
   */
  virtual void Update();

  ///@{
  /**
   * The time this view shows.
   *
   * When the view updates, it hands this time to each of its data
   * representations (vtkScivisDataRepresentation::SetUpdateTime()), which ask
   * their inputs for it, so every pipeline in the view is shown at the same
   * time.  A pipeline whose time steps do not include it gets whatever its
   * reader or source does with an in-between time, usually the step before.
   *
   * Until a time is set the view asks for none and each pipeline produces its
   * default, usually its first step.  ResetViewTime() stops asking; a pipeline
   * keeps the time it has until it next executes for another reason.
   */
  void SetViewTime(double time);
  double GetViewTime() { return this->ViewTime; }
  bool GetViewTimeValid() { return this->ViewTimeValid; }
  void ResetViewTime();
  ///@}

  /**
   * The time steps of the data in this view: the sorted, de-duplicated union of
   * the TIME_STEPS reported to its data representations, hidden ones included.
   * Empty when nothing in the view is temporal or reports only a continuous
   * TIME_RANGE (see GetTimeRange()).  Brings pipeline information up to date,
   * but does not execute any pipeline.
   */
  VTK_MARSHALEXCLUDE(VTK_MARSHAL_EXCLUDE_REASON_IS_REDUNDANT)
  std::vector<double> GetTimeSteps();

  /**
   * The union of the TIME_RANGEs reported to this view's data representations.
   * Returns false and leaves @a range untouched when nothing is temporal.
   */
  VTK_MARSHALEXCLUDE(VTK_MARSHAL_EXCLUDE_REASON_IS_REDUNDANT)
  bool GetTimeRange(double range[2]);

protected:
  vtkScivisView();
  ~vtkScivisView() override;

  /**
   * Brings the representations up to date and lays out what is drawn across
   * them (scalar bars, scene bounds).  Called before every render, including
   * renders of the window that do not go through Render().
   */
  virtual void PrepareForRendering();

  /**
   * The observer this view listens through.  Representations are given it when
   * they are added, and anything else the view wants to hear from can be too.
   */
  vtkCommand* GetObserver();

  /**
   * Called for every event the view is observing.
   */
  virtual void ProcessEvents(vtkObject* caller, unsigned long eventId, void* callData);

  ///@{
  /**
   * Hooks for subclasses, called after a representation has been accepted or
   * before one is dropped.
   */
  virtual void AddRepresentationInternal(vtkScivisRepresentation* vtkNotUsed(rep)) {}
  virtual void RemoveRepresentationInternal(vtkScivisRepresentation* vtkNotUsed(rep)) {}
  ///@}

  vtkSmartPointer<vtkRenderer> Renderer;
  vtkSmartPointer<vtkRenderer> AnnotationRenderer;
  vtkSmartPointer<vtkRenderWindow> RenderWindow;

private:
  vtkScivisView(const vtkScivisView&) = delete;
  void operator=(const vtkScivisView&) = delete;

  class Command;
  friend class Command;
  Command* Observer;

  class Internals;
  Internals* Implementation;

  vtkNew<vtkOrientationMarkerWidget> OrientationMarkerWidget;
  vtkNew<vtkLightKit> LightKit;
  vtkSmartPointer<vtkLookupTableManager> LookupTableManager;
  vtkNew<vtkScivisScalarBars> ScalarBars;
  vtkNew<vtkScivisWidgets> Widgets;

  // The scene bounds last reported, so that the event fires on a change
  // rather than on every render.
  double SceneBounds[6];
  bool HasSceneBounds;
  double ViewTime = 0.0;
  bool ViewTimeValid = false;
  // The headlight that lights the scene while the light kit is off.  Owning one
  // is what keeps vtkRenderer from inventing its own -- see the constructor.
  vtkNew<vtkLight> DefaultLight;
  vtkNew<vtkScivisSelector> Selector;
  vtkNew<vtkScivisExporter> Exporter;

  // One instance of each built-in style, so switching modes preserves whatever
  // the application configured on them.
  vtkSmartPointer<vtkInteractorStyleTrackballCamera> TrackballStyle;
  vtkSmartPointer<vtkInteractorStyleRubberBand3D> RubberBandStyle;
  vtkSmartPointer<vtkInteractorStyleDrawPolygon> LassoStyle;
  vtkSmartPointer<vtkInteractorObserver> CustomStyle;
  bool UseLightKitFlag;
  bool FirstRender;
  // The camera the view made, and its modification time then: the first render
  // fits it to the scene only while it is untouched (not owned: compared only).
  vtkCamera* UntouchedCamera = nullptr;
  vtkMTimeType UntouchedCameraMTime = 0;
  bool Preparing = false;
  int InteractionMode;
};

VTK_ABI_NAMESPACE_END
#endif
