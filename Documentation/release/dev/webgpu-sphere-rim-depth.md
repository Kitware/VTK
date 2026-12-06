## WebGPU points as spheres no longer show rims through other spheres

With the WebGPU backend, points drawn as spheres sometimes showed the dark rims
of hidden spheres through the ones in front of them. The coincident topology
offset took its slope from the depth the shader writes, which is not defined
just outside a sphere's outline; it now takes the slope from the rasterized
depth, as OpenGL's polygon offset does.
