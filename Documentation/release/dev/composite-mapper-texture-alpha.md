# Composite blocks follow a texture whose alpha changes in place

`vtkCompositePolyDataMapper` now computes whether its blocks are opaque again when the image of
the actor's texture becomes opaque or translucent without the texture itself being modified.
Before, the OpenGL backend stopped drawing the blocks of an actor whose translucent texture became
opaque in place, as it kept them out of the opaque pass.
