# SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
# SPDX-License-Identifier: BSD-3-Clause
"""Named and typed color inputs for rendering properties."""

from vtkmodules.util.colors import _accept_color
from vtkmodules.vtkRenderingCore import (
    vtkColorTransferFunction, vtkDiscretizableColorTransferFunction, vtkLight,
    vtkProperty, vtkProperty2D, vtkTextProperty, vtkViewport,
)


# These properties take normalized RGB. Other properties such as
# vtkVolumeProperty.color refer to transfer functions or other VTK objects.
for _cls, _names in (
    (vtkViewport, ("background", "background2")),
    (vtkProperty, ("color", "ambient_color", "diffuse_color", "specular_color",
                   "base_specular_color", "coat_color", "edge_color", "vertex_color")),
    (vtkProperty2D, ("color",)),
    (vtkLight, ("color", "ambient_color", "diffuse_color", "specular_color")),
    (vtkTextProperty, ("color", "background_color", "frame_color", "interior_lines_color")),
    (vtkColorTransferFunction, ("nan_color", "below_range_color", "above_range_color")),
    # The subclass declares its own setter to update its internal lookup table.
    (vtkDiscretizableColorTransferFunction, ("nan_color",)),
):
    for _name in _names:
        _accept_color(_cls, _name)

_accept_color(vtkProperty, "selection_color", rgba=True)
_accept_color(vtkTextProperty, "background_rgba", rgba=True)
_accept_color(vtkColorTransferFunction, "nan_color_rgba", rgba=True)
