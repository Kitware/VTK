# SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
# SPDX-License-Identifier: BSD-3-Clause
"""The Python layer over ViewsScivis.

The C++ classes are covered by the tests beside this one.  What is checked here
is what only exists in Python: the override classes registered for this module,
the properties they add, the delegation to the object that owns a property, the
keyword arguments the constructors take, and the container behaviour of the
things the module holds sets of.
"""

import unittest

from vtkmodules.vtkCommonCore import vtkLookupTable
from vtkmodules.vtkCommonDataModel import (
    vtkDataObject,
    vtkPartitionedDataSet,
    vtkPartitionedDataSetCollection,
)
from vtkmodules.vtkFiltersCore import vtkElevationFilter
from vtkmodules.vtkFiltersSources import vtkSphereSource
from vtkmodules.util.views_scivis import (
    GridAxesRepresentation,
    ScivisView,
    SurfaceRepresentation,
    TextOverlayRepresentation,
    VolumeRepresentation,
)

import vtkmodules.vtkRenderingOpenGL2  # noqa: F401  registers the rendering classes
import vtkmodules.vtkRenderingVolumeOpenGL2  # noqa: F401


def colored_surface():
    """A surface colored by an array, with the pipeline kept alive by the caller."""
    sphere = vtkSphereSource()
    elevation = vtkElevationFilter()
    elevation.SetInputConnection(sphere.GetOutputPort())
    representation = SurfaceRepresentation(color_array_name="Elevation")
    representation.SetInputConnection(elevation.GetOutputPort())
    return sphere, elevation, representation


def offscreen_view(**kwargs):
    view = ScivisView(**kwargs)
    view.render_window.SetOffScreenRendering(True)
    return view


class TestOverridesAreRegistered(unittest.TestCase):
    """Constructing the wrapped class gives the Python class, not the bare one."""

    def test_view_and_representations(self):
        from vtkmodules.vtkViewsScivis import (
            vtkGridAxesRepresentation,
            vtkScivisView,
            vtkSurfaceRepresentation,
            vtkTextOverlayRepresentation,
        )

        self.assertIsInstance(vtkScivisView(), ScivisView)
        self.assertIsInstance(vtkSurfaceRepresentation(), SurfaceRepresentation)
        self.assertIsInstance(vtkGridAxesRepresentation(), GridAxesRepresentation)
        self.assertIsInstance(vtkTextOverlayRepresentation(), TextOverlayRepresentation)

    def test_components_reached_through_the_view(self):
        view = offscreen_view()
        # These are made in C++, so they are overridden only if the override is
        # registered for the class rather than applied at construction.
        self.assertEqual(len(view.scalar_bars), 0)
        self.assertEqual(len(view.lookup_table_manager), 0)


class TestNamedColors(unittest.TestCase):
    def test_surface(self):
        representation = SurfaceRepresentation()
        representation.color = "tomato"
        self.assertAlmostEqual(representation.color[0], 1.0, places=2)
        representation.edge_color = (0.0, 1.0, 0.0)
        self.assertEqual(tuple(representation.edge_color), (0.0, 1.0, 0.0))

    def test_text_and_axes(self):
        text = TextOverlayRepresentation()
        text.color = "white"
        self.assertEqual(tuple(text.color), (1.0, 1.0, 1.0))

        axes = GridAxesRepresentation()
        axes.label_color = "tomato"
        self.assertAlmostEqual(axes.label_color[0], 1.0, places=2)
        axes.title_color = (0.0, 0.0, 1.0)
        self.assertEqual(tuple(axes.title_color), (0.0, 0.0, 1.0))

    def test_views_and_materials_use_the_vtk_catalog(self):
        from vtkmodules.util import colors
        from vtkmodules.vtkCommonColor import vtkNamedColors
        from vtkmodules.vtkCommonDataModel import vtkColor3ub
        from vtkmodules.vtkRenderingCore import vtkLight, vtkTextProperty

        green = tuple(vtkNamedColors().GetColor3d("Green"))
        byte_color = vtkColor3ub(16, 128, 255)
        rgb = tuple(byte_color.ToDouble())
        view = offscreen_view(background="gReEn", background2=byte_color,
                              scalar_bars={"text_color": "Lime"})
        self.assertEqual(view.GetRenderer().GetBackground(), green)
        self.assertEqual(view.GetRenderer().GetBackground2(), rgb)
        self.assertEqual(view.scalar_bars.GetTextColor(), (0, 1, 0))
        view.scalar_bars.text_color = byte_color
        self.assertEqual(view.scalar_bars.GetTextColor(), rgb)
        surface = view.show(vtkSphereSource(), color="green", specular_color=byte_color)
        self.assertEqual(surface.GetColor(), green)
        self.assertEqual(surface.GetProperty().GetSpecularColor(), rgb)
        surface.GetProperty().diffuse_color = "GREEN"
        self.assertEqual(surface.diffuse_color, green)
        surface.edge_color = colors.green
        self.assertEqual(surface.edge_color, (0, 1, 0))
        surface.blocks[3].color = "green"
        self.assertEqual(surface.blocks[3].color, green)
        axes = GridAxesRepresentation(title_color=byte_color, label_color="green")
        self.assertEqual(axes.GetTitleColor(), rgb)
        self.assertEqual(axes.GetLabelColor(), green)
        self.assertEqual(TextOverlayRepresentation(color="green").GetColor(), green)
        self.assertEqual(vtkTextProperty(frame_color="green").GetFrameColor(), green)
        self.assertEqual(vtkLight(color="green").GetDiffuseColor(), green)

    def test_a_name_nothing_knows_is_refused(self):
        with self.assertRaises(ValueError):
            SurfaceRepresentation().color = "not_a_color"


class TestDelegation(unittest.TestCase):
    """A property the class does not carry is routed to the object that owns it."""

    def test_surface_reaches_its_property_and_filter(self):
        representation = SurfaceRepresentation()
        representation.ambient = 0.3  # the actor's property
        self.assertEqual(representation.GetProperty().GetAmbient(), 0.3)

    def test_view_reaches_the_light_kit_and_renderer(self):
        view = offscreen_view()
        view.key_light_intensity = 0.8
        self.assertEqual(view.GetLightKit().GetKeyLightIntensity(), 0.8)

    def test_delegation_is_snake_case_only(self):
        # CamelCase would hand back API the C++ classes deliberately do not
        # offer -- GetActor() has a GetMapper(), which the representation does
        # not, and must not gain by being asked through Python.
        representation = SurfaceRepresentation()
        with self.assertRaises(AttributeError):
            representation.GetMapper

    def test_an_unknown_property_is_refused(self):
        with self.assertRaises(AttributeError):
            SurfaceRepresentation().no_such_property_at_all


class TestConstructorKeywords(unittest.TestCase):
    def test_properties_of_the_class(self):
        text = TextOverlayRepresentation(text="Frame 12", position=(20, 40), font_size=24)
        self.assertEqual(text.text, "Frame 12")
        self.assertEqual(text.font_size, 24)
        self.assertEqual(tuple(text.position), (20.0, 40.0))

    def test_properties_that_exist_only_in_python(self):
        # `size` is the override's, not the wrapped class's, which spells it
        # `window_size`.  A property with no counterpart in C++ must not be
        # handed to VTK's own constructor handling, which would reject it.
        from vtkmodules.vtkViewsScivis import vtkScivisView

        self.assertFalse(hasattr(vtkScivisView, "size"), "size is no longer Python-only")
        view = offscreen_view(size=(640, 480))
        self.assertEqual(tuple(view.size), (640, 480))

        # And one that does exist in C++ still goes the other way.
        text = TextOverlayRepresentation(color="white")
        self.assertEqual(tuple(text.color), (1.0, 1.0, 1.0))

    def test_delegated_properties(self):
        representation = SurfaceRepresentation(specular=0.4, opacity=0.8)
        self.assertEqual(representation.specular, 0.4)
        self.assertEqual(representation.opacity, 0.8)

    def test_a_dict_configures_a_sub_object(self):
        view = offscreen_view(
            selector={"mode": "frustum"},
            scalar_bars={"label_font_size": 22, "draggable": True},
        )
        self.assertEqual(view.scalar_bars.label_font_size, 22)
        self.assertTrue(view.scalar_bars.draggable)

    def test_a_misspelling_is_refused(self):
        for bad in (
            lambda: TextOverlayRepresentation(font_siz=20),
            lambda: SurfaceRepresentation(colr="tomato"),
            lambda: ScivisView(scalar_bars={"label_font_siz": 22}),
        ):
            with self.assertRaises(ValueError):
                bad()


class TestTheViewIsASequence(unittest.TestCase):
    def test_add_remove_and_read_back(self):
        view = offscreen_view()
        _sphere, _elevation, representation = colored_surface()

        self.assertEqual(len(view), 0)
        view += representation
        self.assertEqual(len(view), 1)
        self.assertIs(view[0], representation)
        self.assertEqual([type(r).__name__ for r in view], ["SurfaceRepresentation"])

        view -= representation
        self.assertEqual(len(view), 0)

    def test_past_the_end(self):
        with self.assertRaises(IndexError):
            offscreen_view()[0]


class TestScalarBarsAreAContainer(unittest.TestCase):
    def setUp(self):
        self.view = offscreen_view()
        self.sphere, self.elevation, self.representation = colored_surface()
        self.view += self.representation
        self.view.Render()

    def test_length_and_iteration(self):
        self.assertEqual(len(self.view.scalar_bars), 1)
        self.assertEqual([bar.title for bar in self.view.scalar_bars], ["Elevation"])

    def test_by_position_and_by_name(self):
        bars = self.view.scalar_bars
        self.assertIs(bars[0], bars.GetActor(0))
        self.assertIs(bars["Elevation"], bars[0])
        self.assertIs(
            bars["Elevation", vtkDataObject.FIELD_ASSOCIATION_POINTS], bars[0]
        )

    def test_membership(self):
        self.assertIn("Elevation", self.view.scalar_bars)
        self.assertNotIn("Nothing", self.view.scalar_bars)

    def test_missing_keys(self):
        with self.assertRaises(KeyError):
            self.view.scalar_bars["Nothing"]
        with self.assertRaises(IndexError):
            self.view.scalar_bars[7]


class TestLookupTableManagerIsAMapping(unittest.TestCase):
    def setUp(self):
        self.view = offscreen_view()
        self.manager = self.view.lookup_table_manager

    def test_set_get_and_membership(self):
        table = vtkLookupTable()
        table.SetRange(2, 5)
        self.manager["Temperature"] = table
        self.assertIn("Temperature", self.manager)
        self.assertIs(self.manager["Temperature"], table)
        self.assertEqual(len(self.manager), 1)
        self.assertEqual(list(self.manager), ["Temperature"])

    def test_reading_a_missing_name_makes_one(self):
        # The manager exists to hand out a map for any array, the way
        # collections.defaultdict does.
        self.assertNotIn("Pressure", self.manager)
        made = self.manager["Pressure"]
        self.assertIsNotNone(made)
        self.assertIn("Pressure", self.manager)

    def test_deleting(self):
        self.manager["Temperature"] = vtkLookupTable()
        del self.manager["Temperature"]
        self.assertNotIn("Temperature", self.manager)
        with self.assertRaises(KeyError):
            del self.manager["Temperature"]


class TestBlocksAreIndexedByBlock(unittest.TestCase):
    def setUp(self):
        partitions = vtkPartitionedDataSet()
        for i in range(3):
            sphere = vtkSphereSource()
            sphere.SetCenter(i * 3.0, 0.0, 0.0)
            sphere.Update()
            partitions.SetPartition(i, sphere.GetOutput())
        collection = vtkPartitionedDataSetCollection()
        collection.SetPartitionedDataSet(0, partitions)

        self.representation = SurfaceRepresentation()
        self.representation.SetInputDataObject(collection)
        self.representation.color = (0.2, 0.4, 0.6)
        self.representation.opacity = 0.75
        self.view = offscreen_view()
        self.view += self.representation
        self.view.Render()

    def test_setting_one_block(self):
        blocks = self.representation.GetBlocks()
        blocks[3].visibility = False
        blocks[3].color = "tomato"
        blocks[3].opacity = 0.5

        self.assertFalse(blocks[3].visibility)
        self.assertAlmostEqual(blocks[3].color[0], 1.0, places=2)
        self.assertEqual(blocks[3].opacity, 0.5)

    def test_an_untouched_block_reports_what_it_is_drawn_with(self):
        blocks = self.representation.GetBlocks()
        self.assertTrue(blocks[2].visibility)
        self.assertEqual(tuple(round(c, 2) for c in blocks[2].color), (0.2, 0.4, 0.6))
        self.assertEqual(blocks[2].opacity, 0.75)

    def test_a_negative_index(self):
        with self.assertRaises(IndexError):
            self.representation.GetBlocks()[-1]

    def test_not_iterable(self):
        # Every index makes a block, so iterating by index would never end.
        blocks = self.representation.GetBlocks()
        with self.assertRaises(TypeError):
            iter(blocks)
        with self.assertRaises(TypeError):
            list(blocks)
        with self.assertRaises(TypeError):
            blocks[0] in blocks


class TestWidgetsReportValues(unittest.TestCase):
    """The adders hand back the value the widget stands for, not the event."""

    def setUp(self):
        self.view = offscreen_view()
        self.sphere = vtkSphereSource(radius=3.0)
        self.view.show(self.sphere)
        self.view.ResetCamera()
        self.view.Render()

    def test_container(self):
        widgets = self.view.widgets
        self.assertEqual(len(widgets), 0)
        plane = widgets.AddPlane()
        self.assertEqual(len(widgets), 1)
        self.assertIs(widgets[0], plane)
        self.assertEqual([type(w).__name__ for w in widgets], [type(plane).__name__])
        with self.assertRaises(IndexError):
            widgets[3]

    def test_live_and_end_callbacks(self):
        from vtkmodules.vtkCommonCore import vtkCommand

        live, done = [], []
        plane = self.view.widgets.AddPlane(
            callback=lambda p: live.append(p), end_callback=lambda p: done.append(p))

        plane.InvokeEvent(vtkCommand.InteractionEvent)
        self.assertEqual(len(live), 1)
        self.assertEqual(len(done), 0, "the end callback fired while dragging")

        plane.InvokeEvent(vtkCommand.EndInteractionEvent)
        self.assertEqual(len(live), 1, "the live callback fired again at the end")
        self.assertEqual(len(done), 1)

    def test_the_value_each_kind_reports(self):
        from vtkmodules.vtkCommonCore import vtkCommand
        from vtkmodules.vtkCommonDataModel import vtkPlane, vtkPolyData
        from vtkmodules.vtkCommonTransforms import vtkTransform

        seen = {}

        def record(name):
            return lambda value: seen.__setitem__(name, value)

        widgets = self.view.widgets
        made = {
            "distance": widgets.AddDistance(callback=record("distance")),
            "angle": widgets.AddAngle(callback=record("angle")),
            "line": widgets.AddLine(callback=record("line")),
            "plane": widgets.AddPlane(callback=record("plane")),
            "box": widgets.AddBox(callback=record("box")),
            "spline": widgets.AddSpline(callback=record("spline")),
            # No AddCaption: enabling a vtkCaptionWidget offscreen segfaults
            # in VTK on macOS, view or no view.
        }
        for widget in made.values():
            widget.InvokeEvent(vtkCommand.InteractionEvent)

        self.assertIsInstance(seen["distance"], float)
        self.assertIsInstance(seen["angle"], float)
        self.assertIsInstance(seen["plane"], vtkPlane)
        self.assertIsInstance(seen["box"], vtkTransform)
        self.assertIsInstance(seen["spline"], vtkPolyData)
        self.assertEqual(len(seen["line"]), 2, "a line reports both of its ends")
        self.assertEqual(len(seen["line"][0]), 3)
        self.assertEqual(len(seen["line"][1]), 3)

    def test_the_callback_outlives_the_call_that_made_it(self):
        # VTK's AddObserver does not keep the Python callable alive, so the
        # layer has to.  Without that this fires zero times after a collection.
        import gc
        from vtkmodules.vtkCommonCore import vtkCommand

        fired = []
        plane = self.view.widgets.AddPlane(callback=lambda p: fired.append(p))
        gc.collect()
        plane.InvokeEvent(vtkCommand.InteractionEvent)
        self.assertEqual(len(fired), 1, "the callback was collected")

    def test_a_widget_of_any_kind_can_be_added(self):
        from vtkmodules.vtkInteractionWidgets import vtkBoxWidget2

        box = vtkBoxWidget2()
        self.view.widgets.Add(box)
        self.assertEqual(len(self.view.widgets), 1)
        self.assertTrue(box.GetEnabled())

        self.view.widgets.Remove(box)
        self.assertEqual(len(self.view.widgets), 0)
        self.assertFalse(box.GetEnabled())


class TestViewDirection(unittest.TestCase):
    """view_direction reads what it was set to, and follows the camera."""

    def setUp(self):
        self.view = offscreen_view()
        self.view.show(vtkSphereSource(center=(5, 0, 0)))

    def check(self, look, up):
        got_look, got_up = self.view.view_direction
        for got, expected in zip(got_look + got_up, look + up):
            self.assertAlmostEqual(got, expected)

    def test_set_and_read(self):
        self.view.view_direction = ((-3, 4, 0), (0, 0, 1))
        self.check((-0.6, 0.8, 0.0), (0.0, 0.0, 1.0))
        # The scene is framed: the camera looks at the middle of the sphere.
        for got, expected in zip(self.view.camera.focal_point, (5, 0, 0)):
            self.assertAlmostEqual(got, expected, places=2)

    def test_what_is_read_can_be_set(self):
        self.view.ViewIsometric()
        look, up = self.view.view_direction
        self.view.ViewPositiveX()
        self.view.view_direction = (look, up)
        self.check(look, up)

    def test_follows_the_camera(self):
        self.view.ViewPositiveY()
        self.check((0.0, 1.0, 0.0), (0.0, 0.0, 1.0))
        self.view.camera.Azimuth(90)
        self.assertNotAlmostEqual(self.view.view_direction[0][1], 1.0)

    def test_constructor(self):
        self.view = offscreen_view(view_direction=((0, 1, 0), (0, 0, 1)))
        self.check((0.0, 1.0, 0.0), (0.0, 0.0, 1.0))


class TestShow(unittest.TestCase):
    def test_builds_configures_and_adds(self):
        view = offscreen_view()
        sphere = vtkSphereSource()
        representation = view.show(sphere, color="tomato", opacity=0.5, specular=0.3)

        self.assertIsInstance(representation, SurfaceRepresentation)
        self.assertIs(view[0], representation)
        self.assertAlmostEqual(representation.color[0], 1.0, places=2)
        self.assertEqual(representation.opacity, 0.5)
        self.assertEqual(representation.specular, 0.3)

    def test_by_name(self):
        view = offscreen_view()
        from vtkmodules.vtkImagingCore import vtkRTAnalyticSource

        source = vtkRTAnalyticSource()
        representation = view.show(source, "volume", scalar_opacity_unit_distance=1.5)
        self.assertIsInstance(representation, VolumeRepresentation)
        self.assertEqual(representation.scalar_opacity_unit_distance, 1.5)


class TestFirstRenderKeepsAPlacedCamera(unittest.TestCase):
    """The first render frames the scene only with the camera as the view made it."""

    def view(self):
        sphere, elevation, representation = colored_surface()
        view = offscreen_view()
        view.AddRepresentation(representation)
        self.held = sphere, elevation
        return view

    def test_an_untouched_camera_is_framed(self):
        view = self.view()
        view.Render()
        self.assertNotEqual(view.GetCamera().GetPosition(), (0.0, 0.0, 1.0))

    def test_a_placed_camera_is_kept(self):
        view = self.view()
        camera = view.GetCamera()
        camera.SetPosition(0.0, 0.0, 40.0)
        camera.SetViewAngle(20.0)
        view.Render()
        self.assertEqual(camera.GetPosition(), (0.0, 0.0, 40.0))
        self.assertEqual(camera.GetViewAngle(), 20.0)


class TestAnnotationLayerKeepsDepth(unittest.TestCase):
    """The annotation layer draws over the scene without clearing its depth."""

    def test_the_scenes_depth_is_left(self):
        sphere, elevation, representation = colored_surface()
        view = offscreen_view()
        view.orientation_axes_visibility = False
        view.AddRepresentation(representation)
        view.Render()
        window = view.render_window
        w, h = window.GetSize()
        self.assertLess(window.GetZbufferDataAtPoint(w // 2, h // 2), 1.0)


if __name__ == "__main__":
    unittest.main()
