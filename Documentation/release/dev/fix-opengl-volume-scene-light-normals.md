## Fix volume shading with scene lights in volumes that are not cubes

The OpenGL `vtkGPUVolumeRayCastMapper` no longer tilts the shading normals of a
volume towards its longest side. The same data is now lit the same way whatever
the shape of the volume around it. Shaded volumes that are not cubes look
different with any lighting other than a single headlight of intensity 1.

The `in_textureToEye` shader uniform now transforms normals. Custom shader code
that used it to transform positions needs to be updated.
