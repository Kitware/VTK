#!/usr/bin/env python
#
# This test checks that the vtk module imports its names lazily.
import os
import subprocess
import sys

# Before anything else imports VTK modules: getting one class from the vtk
# module must not load the modules it does not need.
from vtk import vtkSphereSource
LAZY = "vtkmodules._vtk_names" in sys.modules
LOADED_AFTER_SPHERE = {name for name in sys.modules if name.startswith("vtkmodules.vtk")}

import vtk
import vtkmodules
import vtkmodules.test.Testing as vtkTesting
from vtkmodules.vtkCommonCore import vtkVersion
from vtkmodules.vtkFiltersSources import vtkSphereSource as sphere_from_module


class TestLazyVTKNamespace(vtkTesting.vtkTest):
    def testLoadsOnlyWhatIsNeeded(self):
        if not LAZY:
            self.skipTest("the vtk module was built without its name table")
        self.assertIn("vtkmodules.vtkFiltersSources", LOADED_AFTER_SPHERE)
        self.assertLess(len(LOADED_AFTER_SPHERE), len(vtkmodules.__all__))

    def testEagerImport(self):
        if not LAZY:
            self.skipTest("the vtk module was built without its name table")
        # Count the modules in the name table that `import vtk` leaves out.
        # vtkpython's sys.executable may not exist; sys.orig_argv[0] does.
        code = ("import sys, vtk\n"
                "from vtkmodules._vtk_names import names\n"
                "print(sum('vtkmodules.' + m not in sys.modules"
                " for m in set(names.values())))\n")
        def not_loaded(eager):
            env = dict(os.environ)
            env.pop("VTK_EAGER_IMPORT", None)
            if eager:
                env["VTK_EAGER_IMPORT"] = "1"
            result = subprocess.run([sys.orig_argv[0], "-c", code], env=env,
                                    capture_output=True, text=True, check=True)
            return int(result.stdout.split()[-1])
        self.assertGreater(not_loaded(False), 0)
        self.assertEqual(not_loaded(True), 0)

    def testSameObjects(self):
        self.assertIs(vtkSphereSource, sphere_from_module)
        self.assertIs(vtk.vtkVersion, vtkVersion)
        self.assertEqual(vtkSphereSource().GetClassName(), "vtkSphereSource")

    def testHelpers(self):
        self.assertTrue(callable(vtk.calldata_type))
        self.assertTrue(callable(vtk.vtkImageScalarTypeNameMacro))

    def testMissingName(self):
        self.assertFalse(hasattr(vtk, "vtkNoSuchClass"))
        with self.assertRaises(ImportError):
            from vtk import vtkNoSuchClass

    def testDir(self):
        names = dir(vtk)
        self.assertIn("vtkSphereSource", names)
        self.assertIn("vtkVersion", names)

    def testSubmodules(self):
        from vtk.util import numpy_support
        import vtk.vtkCommonCore
        self.assertIs(vtk.vtkCommonCore.vtkVersion, vtkVersion)

    def testStarImport(self):
        namespace = {}
        exec("from vtk import *", namespace)
        self.assertIs(namespace["vtkVersion"], vtkVersion)
        self.assertIn("vtkSphereSource", namespace)

    def testRenderWindowHasABackend(self):
        if "vtkRenderWindow" not in dir(vtk):
            self.skipTest("rendering is not wrapped")
        if not any(name in dir(vtk) for name in
                   ("vtkOpenGLRenderWindow", "vtkWebGPURenderWindow")):
            self.skipTest("no rendering backend is wrapped")
        # The backend registers the concrete window class when it is loaded.
        self.assertNotEqual(vtk.vtkRenderWindow().GetClassName(), "vtkRenderWindow")


if __name__ == "__main__":
    vtkTesting.main([(TestLazyVTKNamespace, "test")])
