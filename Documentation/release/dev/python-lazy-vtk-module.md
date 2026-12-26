## The vtk module imports lazily

`import vtk` no longer loads every wrapped module. A name is imported the
first time it is used, so `from vtk import vtkSphereSource` loads only
`vtkmodules.vtkFiltersSources` and the modules it depends on. You no longer
need to know which `vtkmodules` module a class comes from to import it
quickly.

When a module is loaded, the modules that implement it are loaded with it
(see `IMPLEMENTS` in `vtk.module`). For example, using `vtkRenderWindow` loads
the rendering backend, the interactor styles and the font rendering, so the
window can render.

`from vtk import *`, `import vtkmodules.all` and imports from `vtkmodules`
modules work as before. Builds that cannot import their Python modules at
build time (static and cross-compiled builds) keep the old behavior.

`import vtk` alone no longer imports every `vtkmodules` submodule: for
example, `vtkmodules.vtkIOXML` is not in `sys.modules` until a name from it is
used, and `vars(vtk)` holds only the names used so far (`dir()`, `getattr()`
and `from vtk import *` still see all of them). A module that cannot be
imported no longer makes `import vtk` fail; the `ImportError` is raised the
first time a name from that module is used.

Set the environment variable `VTK_EAGER_IMPORT=1` to make `import vtk` import
every module up front, as before.
