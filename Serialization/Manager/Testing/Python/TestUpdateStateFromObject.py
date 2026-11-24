from vtkmodules.test import Testing as vtkTesting


class TestUpdateStateFromObject(vtkTesting.vtkTest):

    def test1(self):
        from vtkmodules.vtkSerializationManager import vtkObjectManager
        from vtkmodules.vtkRenderingCore import vtkCamera
        # from vtkmodules.vtkCommonCore import vtkLogger # uncomment for serialize prints
        import json

        manager = vtkObjectManager()
        manager.Initialize()

        # Scenario 1:
        # An object is registered and serialized. Later certain properties are modified on the object.
        # Call UpdateStateFromObject() with modified object. Verify the state's properties match
        # with the object's properties.

        camera = vtkCamera()

        # vtkLogger.SetStderrVerbosity(vtkLogger.VERBOSITY_TRACE) # uncomment for serialize prints
        manager.RegisterObject(camera)
        manager.UpdateStatesFromObjects()

        # Change object properties.
        camera.SetPosition(0, 0.2, 1.3)
        camera.SetViewAngle(60)

        # Sync up the state with object.
        manager.UpdateStateFromObject(manager.GetId(camera))

        camState = json.loads(manager.GetState(1))
        self.assertListEqual(camState["Position"], [0, 0.2, 1.3])
        self.assertEqual(camState["ViewAngle"], 60)
        # The targeted serialization must preserve the kept-alive ownership marker
        # that UpdateStatesFromObjects stamped, deriving it from the strong-object
        # store rather than carrying it forward from the previous state.
        self.assertIn("vtk-object-manager-kept-alive", camState,
                      "UpdateStateFromObject dropped the kept-alive marker of a registered object")


    def test2(self):
        from vtkmodules.vtkSerializationManager import vtkObjectManager
        from vtkmodules.vtkRenderingCore import vtkCamera
        import json

        manager = vtkObjectManager()
        manager.Initialize()

        # Scenario 1:
        # A state is registered and deserialized. Later certain properties are modified on the object.
        # Call UpdateStateFromObject() with modified object. Verify the state's properties match
        # with the object's properties.

        camState = {"Id": 1, "ClassName": "vtkCamera", "SuperClassNames": ["vtkObject"],
                    "vtk-object-manager-kept-alive": True, }
        manager.RegisterState(json.dumps(camState))
        manager.UpdateObjectsFromStates()

        # Change object properties.
        camera = manager.GetObjectAtId(1)
        camera.SetPosition(0, 0.2, 1.3)
        camera.SetViewAngle(60)

        # Sync up the state with object.
        manager.UpdateStateFromObject(manager.GetId(camera))

        camState = json.loads(manager.GetState(1))
        self.assertListEqual(camState["Position"], [0, 0.2, 1.3])
        self.assertEqual(camState["ViewAngle"], 60)

    def test3(self):
        from vtkmodules.vtkSerializationManager import vtkObjectManager
        from vtkmodules.vtkCommonCore import vtkFloatArray
        import json

        manager = vtkObjectManager()
        manager.Initialize()

        # An unchanged array's state stays the same from one update to the next.
        array = vtkFloatArray()
        array.SetNumberOfComponents(3)
        array.SetNumberOfTuples(4)
        array.Fill(1.0)
        manager.RegisterObject(array)

        states = []
        for _ in range(3):
            manager.UpdateStatesFromObjects()
            states.append(json.loads(manager.GetState(manager.GetId(array))))
        self.assertEqual(states[1], states[0])
        self.assertEqual(states[2], states[0])
        names = states[0]["SuperClassNames"]
        self.assertEqual(len(names), len(set(names)))

    def test4(self):
        from vtkmodules.vtkSerializationManager import vtkObjectManager
        from vtkmodules.vtkCommonCore import (
            vtkFloatArray,
            vtkPoints,
            vtkTypeInt64Array,
            vtkUnsignedCharArray,
        )
        from vtkmodules.vtkCommonDataModel import vtkCellArray, vtkImageData, vtkPolyData
        from vtkmodules.vtkRenderingCore import (
            vtkActor,
            vtkImageSlice,
            vtkImageSliceMapper,
            vtkPolyDataMapper,
            vtkRenderer,
            vtkRenderWindow,
        )
        import vtkmodules.vtkRenderingOpenGL2  # noqa: F401
        import json

        # The arrays of a scene that has not changed keep the same state from one update to
        # the next when they are reached through datasets and mappers, not registered as roots.
        points = vtkPoints()
        points.SetDataTypeToFloat()
        for xyz in ((0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0)):
            points.InsertNextPoint(xyz)
        polys = vtkCellArray()
        polys.InsertNextCell(4, (0, 1, 2, 3))
        colors = vtkUnsignedCharArray()
        colors.SetName("colors")
        colors.SetNumberOfComponents(3)
        for rgb in ((255, 0, 0), (0, 255, 0), (0, 0, 255), (255, 255, 0)):
            colors.InsertNextTuple(rgb)
        labels = vtkTypeInt64Array()
        labels.SetName("labels")
        for label in (10, 20, 30, 40):
            labels.InsertNextValue(label)
        polyData = vtkPolyData()
        polyData.SetPoints(points)
        polyData.SetPolys(polys)
        polyData.GetPointData().SetScalars(colors)
        polyData.GetPointData().AddArray(labels)
        polyMapper = vtkPolyDataMapper()
        polyMapper.SetInputData(polyData)
        polyActor = vtkActor()
        polyActor.SetMapper(polyMapper)

        image = vtkImageData()
        image.SetDimensions(4, 3, 1)
        pixels = vtkUnsignedCharArray()
        pixels.SetName("pixels")
        pixels.SetNumberOfTuples(12)
        pixels.Fill(7)
        image.GetPointData().SetScalars(pixels)
        weights = vtkFloatArray()
        weights.SetName("weights")
        weights.SetNumberOfTuples(12)
        weights.Fill(0.5)
        image.GetPointData().AddArray(weights)
        counts = vtkTypeInt64Array()
        counts.SetName("counts")
        counts.SetNumberOfTuples(12)
        counts.Fill(3)
        image.GetPointData().AddArray(counts)
        imageMapper = vtkImageSliceMapper()
        imageMapper.SetInputData(image)
        imageSlice = vtkImageSlice()
        imageSlice.SetMapper(imageMapper)

        renderer = vtkRenderer()
        renderer.AddActor(polyActor)
        renderer.AddViewProp(imageSlice)
        renderWindow = vtkRenderWindow()
        renderWindow.AddRenderer(renderer)

        manager = vtkObjectManager()
        manager.Initialize()
        manager.RegisterObject(renderWindow)

        def walk():
            manager.UpdateStatesFromObjects()
            return {i: manager.GetState(i) for i in manager.GetAllDependencies(0)}

        walk()  # prime
        settled = walk()
        self.assertEqual(walk(), settled)
        self.assertEqual(walk(), settled)

        classNames = set()
        for text in settled.values():
            state = json.loads(text)
            names = state.get("SuperClassNames", [])
            self.assertEqual(len(names), len(set(names)),
                             "%s lists a superclass twice: %s" % (state["ClassName"], names))
            classNames.add(state["ClassName"])
        for arrayClass in ("vtkFloatArray", "vtkUnsignedCharArray", "vtkTypeInt64Array"):
            self.assertIn(arrayClass, classNames)



if __name__ == "__main__":
    vtkTesting.main([(TestUpdateStateFromObject, 'test')])
