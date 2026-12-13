"""Billboard text is drawn on the first frame.

A text actor knows it is translucent only once it has made its texture, which it
does while the frame is being prepared. The first frame used to be prepared without
the deep framebuffer that translucent geometry is drawn into, so the text was
dropped, and the placeholders bound in its place were too small for the shaders.
"""
from vtkmodules.vtkCommonCore import vtkCommand, vtkUnsignedCharArray
from vtkmodules.vtkRenderingCore import vtkBillboardTextActor3D, vtkRenderer, vtkRenderWindow
import vtkmodules.vtkRenderingFreeType  # noqa: F401
import vtkmodules.vtkRenderingWebGPU  # noqa: F401

text = vtkBillboardTextActor3D()
text.SetInput("Hello")
text.SetPosition(0.0, 0.0, 0.0)
text.GetTextProperty().SetFontSize(32)
text.GetTextProperty().SetColor(1.0, 1.0, 1.0)

renderer = vtkRenderer()
renderer.SetBackground(0.0, 0.0, 0.0)
renderer.AddActor(text)
renderer.ResetCamera(-1, 1, -1, 1, -1, 1)

window = vtkRenderWindow()
window.SetSize(200, 100)
window.SetOffScreenRendering(True)
window.AddRenderer(renderer)

errors = []
window.GetWGPUConfiguration().AddObserver(
    vtkCommand.WarningEvent, lambda caller, event: errors.append(event))

window.Render()
pixels = vtkUnsignedCharArray()
window.GetRGBACharPixelData(0, 0, 199, 99, 0, pixels)
assert pixels.GetRange(0)[1] > 128, "the text is missing from the first frame"
assert not errors, errors
