# SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
# SPDX-License-Identifier: BSD-3-Clause
"""The styles that draw a rubber band (or a polygon) into the window save its pixels
when the button goes down and write them back as it moves and when it comes up. A
window resized in between (an application lowering its resolution while the user
drags, as a remote view does) must not have pixels written past the saved ones: the
band is then not drawn, and the release renders instead. A window of the same number of
pixels in another shape counts as resized too: its rows have another length."""

from vtkmodules.vtkFiltersSources import vtkSphereSource
from vtkmodules.vtkInteractionStyle import (vtkInteractorStyleDrawPolygon,
                                            vtkInteractorStyleRubberBand2D,
                                            vtkInteractorStyleRubberBand3D,
                                            vtkInteractorStyleRubberBandPick,
                                            vtkInteractorStyleRubberBandZoom)
from vtkmodules.vtkRenderingCore import (vtkActor, vtkPolyDataMapper, vtkRenderWindow,
                                         vtkRenderWindowInteractor, vtkRenderer)
import vtkmodules.vtkRenderingOpenGL2  # noqa: F401


# One window for every drag: a new window and its OpenGL context per drag is slow with
# software OpenGL.
sphere = vtkSphereSource()
mapper = vtkPolyDataMapper()
mapper.SetInputConnection(sphere.GetOutputPort())
actor = vtkActor()
actor.SetMapper(mapper)
renderer = vtkRenderer()
renderer.AddActor(actor)
window = vtkRenderWindow()
window.SetOffScreenRendering(True)
window.AddRenderer(renderer)
interactor = vtkRenderWindowInteractor()
interactor.SetRenderWindow(window)


def drag(style_class, sizes):
    """Press at sizes[0], move at sizes[1], release at sizes[2]."""
    window.SetSize(*sizes[0])
    renderer.ResetCamera()
    style = style_class()
    interactor.SetInteractorStyle(style)
    if isinstance(style, vtkInteractorStyleRubberBandPick):
        style.StartSelect()
    window.Render()
    interactor.SetEventInformation(10, 10)
    interactor.LeftButtonPressEvent()
    window.SetSize(*sizes[1])
    interactor.SetEventInformation(sizes[1][0] - 5, sizes[1][1] - 5)
    interactor.MouseMoveEvent()
    window.SetSize(*sizes[2])
    interactor.SetEventInformation(sizes[2][0] - 2, sizes[2][1] - 2)
    interactor.MouseMoveEvent()
    interactor.LeftButtonReleaseEvent()


for style_class in (vtkInteractorStyleRubberBand2D, vtkInteractorStyleRubberBand3D,
                    vtkInteractorStyleRubberBandPick, vtkInteractorStyleRubberBandZoom,
                    vtkInteractorStyleDrawPolygon):
    drag(style_class, [(100, 80), (300, 240), (300, 240)])     # grown while dragging
    drag(style_class, [(100, 80), (100, 80), (400, 320)])      # grown before the release
    drag(style_class, [(300, 240), (100, 80), (100, 80)])      # shrunk
    drag(style_class, [(240, 300), (300, 240), (300, 240)])    # same pixels, other shape
    # Points of the polygon recorded near the top of a tall window, then drawn into a
    # wide one of the same number of pixels.
    drag(style_class, [(150, 400), (150, 400), (400, 150)])

window.Finalize()
