## WebGPU: 2D lines have the same width in every direction

With the WebGPU backend, `vtkPolyDataMapper2D` now widens lines perpendicular to their
direction, as `vtkPolyDataMapper` does for 3D lines. It used to widen every line vertically, so
vertical lines were not drawn and diagonal lines were too thin. The WGSL and Slang shaders both
changed.
