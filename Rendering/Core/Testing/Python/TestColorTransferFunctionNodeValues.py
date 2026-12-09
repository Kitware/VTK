"""vtkColorTransferFunction's nodes as one property: node_values."""

from vtkmodules.vtkCommonCore import vtkCommand
from vtkmodules.vtkRenderingCore import vtkColorTransferFunction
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

        self.assertEqual(errors.count, 4)
        self.assertEqual(list(ctf.node_values), NODES)
        self.assertEqual(ctf.GetMTime(), mtime)


if __name__ == "__main__":
    Testing.main([(TestColorTransferFunctionNodeValues, "test")])
