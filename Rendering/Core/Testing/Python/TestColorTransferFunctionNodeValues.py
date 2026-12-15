"""vtkColorTransferFunction's nodes as one property: node_values."""

from vtkmodules.vtkCommonCore import vtkCommand, vtkLookupTable
from vtkmodules.vtkCommonColor import vtkNamedColors
from vtkmodules.vtkCommonDataModel import vtkColor3f, vtkColor3ub, vtkColor4ub
from vtkmodules.vtkRenderingCore import (
    vtkColorTransferFunction,
    vtkDiscretizableColorTransferFunction,
)
from vtkmodules.test import Testing

# x, r, g, b, midpoint, sharpness
NODES = [
    0.0, 0.1, 0.2, 0.9, 0.5, 0.0,
    10.0, 0.9, 0.9, 0.1, 0.25, 0.75,
    20.0, 0.8, 0.0, 0.0, 0.9, 1.0,
]


class ErrorCounter:
    """Counts the errors an object reports, and keeps them off the console."""

    def __init__(self, obj):
        self.count = 0
        obj.AddObserver(vtkCommand.ErrorEvent, self)

    def __call__(self, obj, event, calldata=None):
        self.count += 1


class TestColorTransferFunctionNodeValues(Testing.vtkTest):
    def test_reads_what_add_rgb_point_wrote(self):
        ctf = vtkColorTransferFunction()
        for i in range(0, len(NODES), 6):
            ctf.AddRGBPoint(*NODES[i : i + 6])
        self.assertEqual(list(ctf.node_values), NODES)

    def test_round_trip_keeps_midpoint_and_sharpness(self):
        source = vtkColorTransferFunction(color_space="Lab")
        for i in range(0, len(NODES), 6):
            source.AddRGBPoint(*NODES[i : i + 6])

        copy = vtkColorTransferFunction(color_space="Lab", node_values=source.node_values)
        self.assertEqual(copy.node_values, source.node_values)
        for x in (1.0, 4.0, 12.5, 17.0, 19.9):
            self.assertEqual(copy.GetColor(x), source.GetColor(x))

    def test_mixed_node_forms(self):
        nodes = [
            (20, (0.8, 0, 0), 0.9, 1),
            (0, (0.1, 0.2, 0.9)),
            (10, (0.9, 0.9, 0.1), 0.25, 0.75),
        ]
        ctf = vtkColorTransferFunction(node_values=nodes)
        self.assertEqual(ctf.node_values, tuple(NODES))
        expected = vtkColorTransferFunction(node_values=NODES)
        for x in (1.0, 9.5, 12.5, 19.0):
            self.assertEqual(ctf.GetColor(x), expected.GetColor(x))
        mtime = ctf.GetMTime()
        ctf.node_values = iter(nodes)
        self.assertEqual(ctf.GetMTime(), mtime)

        derived = vtkDiscretizableColorTransferFunction()
        derived.node_values = nodes
        self.assertEqual(derived.node_values, ctf.node_values)
        derived.node_values = None
        self.assertEqual(derived.node_values, ())

    def test_named_fields_and_vtk_colors(self):
        tomato = vtkNamedColors().GetColor3d("Tomato")
        byte_color = vtkColor3ub(0, 128, 255)
        ctf = vtkColorTransferFunction(node_values=[
            dict(sharpness=0.25, rgb=tomato, value=-1),
            (0, byte_color),
            dict(value=1, rgb=vtkColor3f(0.5, 1, 0), midpoint=0.75),
        ])
        self.assertEqual(ctf.node_values, (
            -1, *tomato, 0.5, 0.25,
            0, 0, 128 / 255, 1, 0.5, 0,
            1, 0.5, 1, 0, 0.75, 0,
        ))
        ctf.node_values = dict(value=0, rgb=byte_color)
        self.assertEqual(ctf.node_values, (0, 0, 128 / 255, 1, 0.5, 0))
        saved = ctf.node_values
        for bad in (dict(value=0), dict(value=0, rgb=tomato, midpont=0.4),
                    dict(value=0, rgb=vtkColor4ub(255, 0, 0, 128))):
            with self.assertRaisesRegex(ValueError, r"node_values\[1\]"):
                ctf.node_values = [(0, tomato), bad]
            self.assertEqual(ctf.node_values, saved)

    def test_named_colors(self):
        catalog = vtkNamedColors()
        green = tuple(catalog.GetColor3d("Green"))
        blue = tuple(catalog.GetColor3d("SteelBlue"))
        self.assertEqual(green, (0, 128 / 255, 0))
        ctf = vtkColorTransferFunction(node_values=[
            (0, "gReEn"), dict(value=1, rgb="SteelBlue", sharpness=0.4),
        ], nan_color="lime")
        self.assertEqual(ctf.node_values, (0, *green, 0.5, 0, 1, *blue, 0.5, 0.4))
        self.assertEqual(ctf.nan_color, (0, 1, 0))
        saved = ctf.node_values
        with self.assertRaisesRegex(ValueError, r"node_values\[1\].*nosuchcolor"):
            ctf.node_values = [(0, "black"), (1, "nosuchcolor")]
        self.assertEqual(ctf.node_values, saved)
        ctf.node_values = (2, "GREEN")
        self.assertEqual(ctf.node_values, (2, *green, 0.5, 0))
        self.assertEqual(vtkColorTransferFunction(node_values=saved).node_values, saved)

    def test_range_colors(self):
        for cls in (vtkColorTransferFunction, vtkDiscretizableColorTransferFunction):
            ctf = cls(nan_color="Green", above_range_color="lime",
                      below_range_color=vtkColor3ub(128, 1, 255))
            self.assertEqual(ctf.GetNanColor(), (0, 128 / 255, 0))
            self.assertEqual(ctf.GetBelowRangeColor(), (128 / 255, 1 / 255, 1))
            self.assertEqual(ctf.GetAboveRangeColor(), (0, 1, 0))
            ctf.nan_color = "black"
            mtime = ctf.GetMTime()
            with self.assertRaisesRegex(ValueError, "nosuchcolor"):
                ctf.nan_color = "nosuchcolor"
            self.assertEqual(ctf.GetMTime(), mtime)

    def test_rgba_channels(self):
        from vtkmodules.vtkRenderingCore import vtkProperty, vtkTextProperty

        color = vtkColor4ub(1, 128, 255, 64)
        rgba = tuple(color.ToDouble())
        lut = vtkLookupTable(nan_color=color, below_range_color="Green")
        self.assertEqual(lut.GetNanColor(), rgba)
        self.assertEqual(lut.GetBelowRangeColor(), (0, 128 / 255, 0, 1))
        lut.above_range_color = (0.1, 0.2, 0.3, 0.4)
        self.assertEqual(lut.GetAboveRangeColor(), (0.1, 0.2, 0.3, 0.4))
        with self.assertRaises((ValueError, TypeError)):
            lut.nan_color = (0, 1, 0)
        self.assertEqual(lut.GetNanColor(), rgba)
        self.assertEqual(vtkProperty(selection_color=color).GetSelectionColor(), rgba)
        label = vtkTextProperty(background_rgba=color)
        self.assertEqual((*label.GetBackgroundColor(), label.GetBackgroundOpacity()), rgba)
        ctf = vtkColorTransferFunction(nan_color_rgba=color)
        self.assertEqual((*ctf.GetNanColor(), ctf.GetNanOpacity()), rgba)

    def test_single_node(self):
        ctf = vtkColorTransferFunction(node_values=(0, (0.1, 0.2, 0.9)))
        self.assertEqual(ctf.node_values, tuple(NODES[:6]))
        ctf.node_values = (10, (0.9, 0.9, 0.1), 0.25, 0.75)
        self.assertEqual(ctf.node_values, tuple(NODES[6:12]))

    def test_malformed_node_preserves_existing_nodes(self):
        ctf = vtkColorTransferFunction(node_values=NODES)
        mtime = ctf.GetMTime()
        for malformed in [(1, (1, 0)), (1, (1, 0, 0), 0.25),
                          (1, (1, 0, 0), 0.25, 0.1, 0.5)]:
            with self.subTest(node=malformed):
                with self.assertRaisesRegex(ValueError, r"node_values\[1\]"):
                    ctf.node_values = [(0, (1, 1, 1)), malformed]
                self.assertEqual(ctf.node_values, tuple(NODES))
                self.assertEqual(ctf.GetMTime(), mtime)

    def test_nodes_are_sorted(self):
        ctf = vtkColorTransferFunction()
        ctf.node_values = NODES[12:] + NODES[:6] + NODES[6:12]
        self.assertEqual(list(ctf.node_values), NODES)
        self.assertEqual(ctf.GetSize(), 3)
        self.assertEqual(ctf.GetRange(), (0.0, 20.0))

    def test_duplicates_keep_the_last_node(self):
        ctf = vtkColorTransferFunction()
        first = [5.0, 1.0, 0.0, 0.0, 0.5, 0.0]
        last = [5.0, 0.0, 0.0, 1.0, 0.5, 0.0]
        ctf.node_values = first + NODES[:6] + last
        self.assertEqual(list(ctf.node_values), NODES[:6] + last)

        # The same as adding the nodes one by one.
        added = vtkColorTransferFunction()
        for node in (first, NODES[:6], last):
            added.AddRGBPoint(*node)
        self.assertEqual(added.node_values, ctf.node_values)

    def test_duplicates_allowed(self):
        ctf = vtkColorTransferFunction(allow_duplicate_scalars=True)
        first = [5.0, 1.0, 0.0, 0.0, 0.5, 0.0]
        last = [5.0, 0.0, 0.0, 1.0, 0.5, 0.0]
        ctf.node_values = first + last
        self.assertEqual(list(ctf.node_values), first + last)

    def test_empty_clears(self):
        ctf = vtkColorTransferFunction(node_values=NODES)
        ctf.node_values = []
        self.assertEqual(list(ctf.node_values), [])
        self.assertEqual(ctf.GetSize(), 0)
        self.assertEqual(ctf.GetRange(), (0.0, 0.0))

    def test_same_nodes_do_not_modify(self):
        ctf = vtkColorTransferFunction(node_values=NODES)
        mtime = ctf.GetMTime()
        ctf.node_values = list(NODES)
        self.assertEqual(ctf.GetMTime(), mtime)
        # Unsorted, but the same nodes once sorted.
        ctf.node_values = NODES[6:] + NODES[:6]
        self.assertEqual(ctf.GetMTime(), mtime)

        ctf.node_values = NODES[:6]
        self.assertGreater(ctf.GetMTime(), mtime)

    def test_invalid_values_change_nothing(self):
        ctf = vtkColorTransferFunction(node_values=NODES)
        errors = ErrorCounter(ctf)
        mtime = ctf.GetMTime()

        ctf.node_values = NODES[:-1]  # not a multiple of 6
        bad_midpoint = list(NODES)
        bad_midpoint[10] = 1.5
        ctf.node_values = bad_midpoint
        bad_sharpness = list(NODES)
        bad_sharpness[17] = -0.1
        ctf.node_values = bad_sharpness
        nan_midpoint = list(NODES)
        nan_midpoint[4] = float("nan")
        ctf.node_values = nan_midpoint
        nan_x = list(NODES)
        nan_x[6] = float("nan")  # would break the sort by x
        ctf.node_values = nan_x

        ctf.node_values = [(2, (0, 1, 0), 0.5, 1.5)]

        self.assertEqual(errors.count, 6)
        self.assertEqual(list(ctf.node_values), NODES)
        self.assertEqual(ctf.GetRange(), (NODES[0], NODES[-6]))
        self.assertEqual(ctf.GetMTime(), mtime)


if __name__ == "__main__":
    Testing.main([(TestColorTransferFunctionNodeValues, "test")])
