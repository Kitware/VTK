## WebGPU: back faces are lit with reversed normals

The WebGPU backend now lights the back face of a triangle with its normal reversed, as the
OpenGL backend does, and leaves a front face's normal alone. It used to bend normals towards
the camera instead. In perspective, front faces near a silhouette have normals that point away
from the camera, so any light other than the headlight, such as a light kit, lit them from the
wrong side: flat patches near silhouettes, and a ring along the silhouette of a translucent
surface where its back faces show. A surface without normals, lit with normals computed
from its triangles, has them face the eye, as in OpenGL, so a transform that mirrors it, such
as a scale of (-1, 1, 1), doesn't leave it black. The WGSL and Slang surface shaders both
changed.
