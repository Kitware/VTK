# SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
# SPDX-License-Identifier: BSD-3-Clause
"""Named and typed RGBA values for a lookup table's special colors."""

from vtkmodules.util.colors import _accept_color
from vtkmodules.vtkCommonCore import vtkLookupTable

for _name in ("nan_color", "below_range_color", "above_range_color"):
    _accept_color(vtkLookupTable, _name, rgba=True)
