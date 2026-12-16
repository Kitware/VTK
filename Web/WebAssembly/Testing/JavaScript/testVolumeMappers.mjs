// Registered only when VTK.wasm has both the OpenGL and the WebGPU volume mappers.

const mapperClassNames = {
  "": "vtkGPUVolumeRayCastMapper",
  OpenGL: "vtkOpenGLGPUVolumeRayCastMapper",
  WebGPU: "vtkWebGPUVolumeRayCastMapper",
};

const mapperSuperClassNames = [
  "vtkObjectBase",
  "vtkObject",
  "vtkAlgorithm",
  "vtkAbstractMapper",
  "vtkAbstractMapper3D",
  "vtkAbstractVolumeMapper",
  "vtkVolumeMapper",
];

async function createSession(preferBackend, printErr = console.error) {
  const vtkWASM = await globalThis.createVTKWASM({
    preRun: [function (module) {
      module.ENV.VTK_FACTORY_PREFER = `RenderingBackend=${preferBackend};Platform=WebAssembly`
    }],
    printErr,
  });
  return new vtkWASM.vtkRemoteSession();
}

function volumeProperty(id, clippedVoxelIntensity) {
  return {
    Id: id,
    ClassName: "vtkVolumeProperty",
    SuperClassNames: ["vtkObjectBase", "vtkObject"],
    ClippedVoxelIntensity: clippedVoxelIntensity,
    "vtk-object-manager-kept-alive": true,
  };
}

/**
 * Deserialize a volume mapper whose state names the abstract class (`statePrefix` "") or a
 * backend specific one while the object factory prefers `preferBackend`. The mapper must be
 * the one of the preferred backend.
 */
async function testOverride({ preferBackend, statePrefix }) {
  const session = await createSession(preferBackend);
  const superClassNames = [...mapperSuperClassNames];
  if (statePrefix) {
    superClassNames.push("vtkGPUVolumeRayCastMapper");
  }
  session.registerState({
    Id: 1,
    ClassName: mapperClassNames[statePrefix],
    SuperClassNames: superClassNames,
    "vtk-object-manager-kept-alive": true,
  });
  session.updateObjectsFromStates();
  const className = session.get(1).ClassName;
  if (className !== mapperClassNames[preferBackend]) {
    throw new Error(`ClassName ${className} should be ${mapperClassNames[preferBackend]}`);
  }
}

/**
 * The WebGPU mapper's settings and the volume property of each input port survive a round trip
 * through its state, and a port left out of a later state loses its property.
 */
async function testWebGPUState() {
  const session = await createSession("WebGPU");
  const mapper = {
    Id: 1,
    ClassName: "vtkWebGPUVolumeRayCastMapper",
    SuperClassNames: [...mapperSuperClassNames, "vtkGPUVolumeRayCastMapper"],
    AdaptiveSampling: false,
    EmptySpaceSkipping: false,
    BrickSize: 16,
    VolumeProperties: { 0: { Id: 2 }, 1: { Id: 3 } },
    "vtk-object-manager-kept-alive": true,
  };
  session.registerState(mapper);
  session.registerState(volumeProperty(2, -1000.0));
  session.registerState(volumeProperty(3, 2000.0));
  session.updateObjectsFromStates();
  session.updateStatesFromObjects();

  let state = session.get(1);
  if (state.AdaptiveSampling !== false || state.EmptySpaceSkipping !== false ||
    state.BrickSize !== 16) {
    throw new Error(`Settings were not restored: ${JSON.stringify(state)}`);
  }
  const ports = state.VolumeProperties || {};
  if (ports[0]?.Id !== 2 || ports[1]?.Id !== 3) {
    throw new Error(`VolumeProperties ${JSON.stringify(ports)} should map port 0 to 2, 1 to 3`);
  }
  if (session.get(3).ClippedVoxelIntensity !== 2000.0) {
    throw new Error("The volume property of port 1 lost its settings");
  }

  session.registerState({ ...mapper, VolumeProperties: { 0: { Id: 2 } } });
  session.updateObjectsFromStates();
  session.updateStatesFromObjects();
  state = session.get(1);
  if (JSON.stringify(state.VolumeProperties) !== JSON.stringify({ 0: { Id: 2 } })) {
    throw new Error(`VolumeProperties ${JSON.stringify(state.VolumeProperties)} should keep port 0 only`);
  }
}

/**
 * A state that names a port the mapper does not have is rejected as a whole: the mapper keeps
 * the volume properties it had.
 */
async function testInvalidPorts() {
  const rejected = [];
  const session = await createSession("WebGPU", (text) => {
    if (/is not an input port of the mapper/.test(text)) {
      rejected.push(text);
    } else {
      console.error(text);
    }
  });
  const mapper = {
    Id: 1,
    ClassName: "vtkWebGPUVolumeRayCastMapper",
    SuperClassNames: [...mapperSuperClassNames, "vtkGPUVolumeRayCastMapper"],
    VolumeProperties: { 0: { Id: 2 } },
    "vtk-object-manager-kept-alive": true,
  };
  session.registerState(mapper);
  session.registerState(volumeProperty(2, -1000.0));
  session.registerState(volumeProperty(3, 2000.0));
  session.updateObjectsFromStates();

  for (const ports of [{ 10: { Id: 3 } }, { 1: { Id: 3 }, "0oops": { Id: 3 } }, { "-1": { Id: 3 } }]) {
    session.registerState({ ...mapper, VolumeProperties: ports });
    session.updateObjectsFromStates();
    const port0 = session.invoke(1, "GetVolumeProperty", [0]);
    const port1 = session.invoke(1, "GetVolumeProperty", [1]);
    if (port0?.ClippedVoxelIntensity !== -1000.0 || port1 !== null) {
      throw new Error(`${JSON.stringify(ports)} changed the ports to ${JSON.stringify([port0, port1])}`);
    }
  }
  if (rejected.length !== 3) {
    throw new Error(`Expected 3 rejected keys, got ${JSON.stringify(rejected)}`);
  }
}

const tests = [
  {
    description: "Abstract volume mapper with OpenGL backend",
    test: () => testOverride({ preferBackend: "OpenGL", statePrefix: "" }),
  },
  {
    description: "Abstract volume mapper with WebGPU backend",
    test: () => testOverride({ preferBackend: "WebGPU", statePrefix: "" }),
  },
  {
    description: "OpenGL volume mapper state with WebGPU backend",
    test: () => testOverride({ preferBackend: "WebGPU", statePrefix: "OpenGL" }),
  },
  {
    description: "WebGPU volume mapper state with OpenGL backend",
    test: () => testOverride({ preferBackend: "OpenGL", statePrefix: "WebGPU" }),
  },
  {
    description: "WebGPU volume mapper state round trip",
    test: testWebGPUState,
  },
  {
    description: "WebGPU volume mapper state with invalid ports",
    test: testInvalidPorts,
  },
];

let exitCode = 0;
for (let test of tests) {
  try {
    await test.test();
    console.log("✓", test.description);
  }
  catch (error) {
    console.log("x", test.description);
    console.log(error);
    exitCode |= 1;
  }
}
process.exit(exitCode);
