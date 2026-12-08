# OpenGL Polydata mappers performance improvement

When an actor is drawn several times per frame with different render passes (e.g. when baking shadow maps),
the shader was invalidated by the mapper and a lot of computation is done.
A cache system has been introduced to avoid that problem resulting in better performance.
