# Add VTK_SIZEHINT for `GetBounds()` methods

All `GetBounds()` methods that return a `double*` now carry a
`VTK_SIZEHINT(6)` wrapping hint.
