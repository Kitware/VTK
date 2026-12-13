## Hardware selection before the first render

A hardware selection from a render window that has never rendered no longer
crashes, with OpenGL or WebGPU: `vtkHardwareSelector` renders the window once
first. A `vtkScivisSelector` selection made before the view's first render renders
the view, so it selects what that render shows.
