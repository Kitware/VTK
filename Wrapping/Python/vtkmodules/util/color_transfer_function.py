"""Python node notation for vtkColorTransferFunction."""

from collections.abc import Mapping

from vtkmodules.util.colors import _resolve_color
from vtkmodules.vtkRenderingCore import vtkColorTransferFunction


def _node_values(value, rgb, midpoint=0.5, sharpness=0.0):
    r, g, b = _resolve_color(rgb)
    return value, r, g, b, midpoint, sharpness


def _flatten_nodes(nodes):
    values = []
    for index, node in enumerate(nodes):
        try:
            if isinstance(node, Mapping):
                values.extend(_node_values(**node))
            else:
                value, rgb, *interpolation = node
                midpoint, sharpness = interpolation or (0.5, 0.0)
                values.extend(_node_values(value, rgb, midpoint, sharpness))
        except (TypeError, ValueError) as error:
            raise ValueError(
                f"Invalid node_values[{index}]: {error}. Supply (value, rgb), "
                "(value, rgb, midpoint, sharpness), or a mapping with value and rgb."
            ) from error
    return values


def _is_iterable(value):
    try:
        iter(value)
    except TypeError:
        return False
    return True


def _set_node_values(self, values):
    if values is None:
        values = ()
    elif isinstance(values, Mapping):
        values = (values,)
    elif not hasattr(values, "__len__") or not hasattr(values, "__getitem__"):
        values = tuple(values)

    count = len(values)
    if count and _is_iterable(values[0]):
        values = _flatten_nodes(values)
    elif count in (2, 4) and _is_iterable(values[1]):
        # A single node has a scalar first and an RGB triple second.
        values = _flatten_nodes((values,))
    self.SetNodeValues(values)


vtkColorTransferFunction.node_values = property(
    vtkColorTransferFunction.GetNodeValues,
    _set_node_values,
    doc="""Read all nodes as a flat tuple of x, r, g, b, midpoint, sharpness values.

    Assign a flat sequence, a single node, or an iterable of nodes. Each
    node can be (value, rgb), (value, rgb, midpoint, sharpness), or a mapping
    with value and rgb and optional midpoint (0.5) and sharpness (0.0).
    RGB accepts a vtkNamedColors name or a normalized triple. vtkColor3ub
    components are converted from bytes to normalized RGB.
    Assignment replaces all nodes.
    """,
)
