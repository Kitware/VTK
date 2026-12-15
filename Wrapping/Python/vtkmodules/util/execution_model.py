"""Utility classes to help with the simpler Python interface
for connecting and executing pipelines."""

__all__ = ['select_ports', 'Pipeline', 'Output', 'InputArrays']

from collections.abc import MutableMapping

def _call(first, last, inp=None, port=0):
    """Set the input of the first filter, update the pipeline
    and return the output."""
    if inp and not first.GetNumberOfInputPorts():
        raise ValueError(f"{first.GetClassName()} does not have input ports yet an input was passed to the pipeline.")
    in_cons = []
    if first.GetNumberOfInputPorts():
        n_cons = first.GetNumberOfInputConnections(port)
        for i in range(n_cons):
            op = first.GetInputConnection(port, i)
            if op and op.GetProducer():
                op.GetProducer().Register(None)
            in_cons.append(op)
        from vtkmodules.vtkCommonExecutionModel import vtkAlgorithm
        from vtkmodules.vtkCommonExecutionModel import vtkTrivialProducer
        from collections.abc import Sequence
        if isinstance(inp, Sequence):
            if first.GetInputPortInformation(port).Has(
                    vtkAlgorithm.INPUT_IS_REPEATABLE()):
                first.RemoveAllInputConnections(port)
                for aInp in inp:
                    tp = vtkTrivialProducer()
                    tp.SetOutput(aInp)
                    first.AddInputConnection(port, tp.GetOutputPort());
        else:
            tp = vtkTrivialProducer()
            tp.SetOutput(inp)
            first.SetInputConnection(port, tp.GetOutputPort());

    output = last.update().output

    if first.GetNumberOfInputPorts():
        first.RemoveAllInputConnections(port)
        for op in in_cons:
            first.AddInputConnection(port, op)
            if op and op.GetProducer():
                op.GetProducer().UnRegister(None)

    output_copy = []
    if type(output) is not tuple:
        output = (output,)
    for opt in output:
        copy = opt.NewInstance()
        copy.ShallowCopy(opt)
        output_copy.append(copy)
    if len(output_copy) == 1:
        return output_copy[0]
    else:
        return tuple(output_copy)


class select_ports(object):
    """Helper class for selecting input and output ports when
    connecting pipeline objects with the >> operator.
    Example uses:
    # Connect a source to the second input of a filter.
    source >> select_ports(1, filter)
    # Connect the second output of a source to a filter.
    select_ports(source, 1) >> filter
    # Combination of both: Connect source to second
    # input of the filter, then connect the second
    # output of that filter to another one.
    source >>> select_ports(1, filter, 1) >> filter2
    """
    def __init__(self, *args):
        """This constructor takes 2 or 3 arguments.
        The possibilities are:
        select_ports(input_port, algorithm)
        select_ports(algorithm, output_port)
        select_ports(input_port, algorithm, output_port)
        """
        nargs = len(args)
        if nargs < 2 or nargs > 3:
            raise ValueError("Expecting 2 or 3 arguments")

        self.input_port = None
        self.output_port = None
        before_alg = True
        for arg in args:
            if hasattr(arg, "IsA") and arg.IsA("vtkAlgorithm"):
                self.algorithm = arg
                before_alg = False
            else:
                if before_alg:
                    self.input_port = arg
                else:
                    self.output_port = arg
        if not self.input_port:
            self.input_port = 0
        if not self.output_port:
            self.output_port = 0

    def SetInputConnection(self, inp):
        "Forwards to underlying algorithm and port."
        self.algorithm.SetInputConnection(self.input_port, inp)

    def AddInputConnection(self, inp):
        "Forwards to underlying algorithm and port."
        self.algorithm.AddInputConnection(self.input_port, inp)

    def GetOutputPort(self):
        "Returns the output port of the underlying algorithm."
        return self.algorithm.GetOutputPort(self.output_port)

    def GetInputPortInformation(self, port):
        return self.algorithm.GetInputPortInformation(self.input_port)

    def update(self):
        """Execute the algorithm and return the output from the selected
        output port."""
        return self.algorithm.update()

    def __rshift__(self, rhs):
        "Creates a pipeline between the underlying port and an algorithm."
        return Pipeline(self, rhs)

    def __rrshift__(self, lhs):
        """Creates a pipeline between the underlying port and an algorithm.
        This is to handle sequence >> select_ports where the port can
        accept multiple connections."""
        from collections.abc import Sequence
        if lhs is None or (isinstance(lhs, Sequence) and len(lhs) == 0):
            self.algorithm.RemoveAllInputConnections(self.input_port)
            return self
        return Pipeline(lhs, self)

    def __call__(self, inp=None):
        """Executes the underlying algorithm by passing input data to
        the selected input port. Returns a single output or a tuple
        if there are multiple outputs."""
        return _call(self.algorithm, self.algorithm, inp, self.input_port)

class Pipeline(object):
    """Pipeline objects are created when 2 or more algorithms are
    connected with the >> operator. They store the first and last
    algorithms in the pipeline and enable connecting more algorithms
    and executing the pipeline. One should not have to create Pipeline
    objects directly. They are created by the use of the >> operator."""

    PIPELINE = 0
    ALGORITHM = 1
    DATA = 2
    UNKNOWN = 3

    def __init__(self, lhs, rhs):
        """Create a pipeline object that connects two objects of the
        following type: data object, pipeline object, algorithm object."""
        left_type = self._determine_type(lhs)
        right_type = self._determine_type(rhs)
        if right_type == Pipeline.ALGORITHM:
            rhs_alg = rhs
        elif right_type == Pipeline.PIPELINE:
            rhs_alg = rhs.first
        else:
            raise TypeError(
              f"unsupported operand type(s) for >>: {type(lhs).__name__} and {type(rhs).__name__}")

        from collections.abc import Sequence
        if isinstance(lhs, Sequence):
            for inp in lhs:
                self._connect(inp, rhs, rhs_alg, "AddInputConnection")
        else:
            self._connect(lhs, rhs, rhs_alg, "SetInputConnection")

    def _connect(self, lhs, rhs, rhs_alg, connect_method):
        from vtkmodules.vtkCommonExecutionModel import vtkAlgorithm
        inInfo = rhs_alg.GetInputPortInformation(0)
        if inInfo.Has(vtkAlgorithm.INPUT_IS_REPEATABLE()):
            connect_method = 'AddInputConnection'

        left_type = self._determine_type(lhs)
        right_type = self._determine_type(rhs)
        if left_type == Pipeline.UNKNOWN:
            raise TypeError(
              f"unsupported operand type(s) for >>: {type(lhs).__name__} and {type(rhs).__name__}")
        if right_type == Pipeline.ALGORITHM:
            if left_type == Pipeline.ALGORITHM:
                getattr(rhs_alg, connect_method)(lhs.GetOutputPort())
                self.first = lhs
                self.last = rhs
            elif left_type == Pipeline.PIPELINE:
                getattr(rhs_alg, connect_method)(lhs.last.GetOutputPort())
                self.first = lhs.first
                self.last = rhs
            elif left_type == Pipeline.DATA:
                from vtkmodules.vtkCommonExecutionModel import vtkTrivialProducer
                source = vtkTrivialProducer()
                source.SetOutput(lhs)
                getattr(rhs_alg, connect_method)(source.GetOutputPort())
                self.first = source
                self.last = rhs
        elif right_type == Pipeline.PIPELINE:
            if left_type == Pipeline.ALGORITHM:
                self.first = lhs
                self.last = rhs.last
                getattr(rhs_alg, connect_method)(lhs.GetOutputPort())
            elif left_type == Pipeline.PIPELINE:
                getattr(rhs_alg, connect_method)(lhs.last.GetOutputPort())
                self.first = lhs.first
                self.last = rhs.last
            elif left_type == Pipeline.DATA:
                from vtkmodules.vtkCommonExecutionModel import vtkTrivialProducer
                source = vtkTrivialProducer()
                source.SetOutput(lhs)
                getattr(rhs_alg, connect_method)(source.GetOutputPort())
                self.first = source
                self.last = rhs.last

    def _determine_type(self, arg):
        if type(arg) is Pipeline:
            return Pipeline.PIPELINE
        if hasattr(arg, "SetInputConnection"):
            return Pipeline.ALGORITHM
        if hasattr(arg, "IsA") and arg.IsA("vtkDataObject"):
            return Pipeline.DATA
        return Pipeline.UNKNOWN

    def __getitem__(self, name):
        """Find an algorithm in the pipeline by its object_name.

        Traverses the full pipeline graph from last to first, following
        all input ports and all connections per port. Returns the first
        algorithm whose ``GetObjectName()`` matches *name*.

        Raises KeyError if no match is found.
        """
        from collections import deque
        visited = set()
        queue = deque([self.last])
        while queue:
            alg = queue.popleft()
            alg_id = id(alg)
            if alg_id in visited:
                continue
            visited.add(alg_id)
            if alg.GetObjectName() == name:
                return alg
            for port in range(alg.GetNumberOfInputPorts()):
                for conn in range(alg.GetNumberOfInputConnections(port)):
                    producer = alg.GetInputConnection(port, conn).GetProducer()
                    if producer is not None:
                        queue.append(producer)
        raise KeyError(name)

    def update(self, **kwargs):
        """Update the pipeline and return the last algorithm's
        output."""
        return self.last.update()

    def __call__(self, inp=None):
        """Sets the input of the first filter, update the pipeline
        and returns the output. A single data object or a tuple
        of data objects (when there are multiple outputs) are
        returned."""
        return _call(self.first, self.last, inp)

    def __rshift__(self, rhs):
        """Used to connect two pipeline items. The left side can
        be a data object, an algorithm or a pipeline. The right
        side can be an algorithm or a pipeline."""
        return Pipeline(self, rhs)

    def __rrshift__(self, lhs):
        """Creates a pipeline between a sequence input and a pipeline."""
        from collections.abc import Sequence
        if lhs is None or (isinstance(lhs, Sequence) and len(lhs) == 0):
            self.first.RemoveAllInputConnections(0)
            return self
        return Pipeline(lhs, self)

class Output(object):
    """Helper object to represent the output of an algorithms as
    returned by the update() method. Implements the output property
    enabling calling update().output."""
    def __init__(self, algorithm, **kwargs):
        self.algorithm = algorithm
        self.algorithm.Update()

    @property
    def output(self):
        """Returns a single data object or a tuple of data objects
        if there are multiple outputs."""
        if self.algorithm.GetNumberOfOutputPorts() == 1:
            return self.algorithm.GetOutputDataObject(0)
        else:
            outputs = []
            nOutputs = self.algorithm.GetNumberOfOutputPorts()
            for i in range(nOutputs):
                outputs.append(self.algorithm.GetOutputDataObject(i))
        return tuple(outputs)


# Associations by name, for input_arrays values given as (name, association).
_ASSOCIATIONS = {
    "points": 0,             # vtkDataObject.FIELD_ASSOCIATION_POINTS
    "cells": 1,              # FIELD_ASSOCIATION_CELLS
    "none": 2,               # FIELD_ASSOCIATION_NONE (field data)
    "points_then_cells": 3,  # FIELD_ASSOCIATION_POINTS_THEN_CELLS
    "vertices": 4,
    "edges": 5,
    "rows": 6,
}
_POINTS_THEN_CELLS = 3


class InputArrays(MutableMapping):
    """The arrays an algorithm reads from its input, by role.

    ``algorithm.input_arrays`` is one of these.  A filter declares a role for
    each array it reads (``vtkGlyph3D``: "scale", "orientation", "normals",
    "color"), and the mapping reads and sets them::

        glyph.input_arrays                        # {"scale": None, "orientation": "velocity", ...}
        glyph.input_arrays["orientation"] = "velocity"
        glyph.input_arrays["orientation"] = ("velocity", "cells")
        del glyph.input_arrays["orientation"]     # back to the role's default
        glyph.input_arrays = {"scale": "Pres"}    # set these, reset the rest
        vtkGlyph3D(input_arrays={"orientation": "velocity"})

    A value is the array's name, or ``(name, association)`` when it was set
    with an association other than "points_then_cells" (the default, which
    looks in the point data and then in the cell data); ``None`` means the
    role's default applies, usually an active attribute of the input.
    ``describe()`` gives each role's description.

    A filter that declares no roles still takes integer keys, the indices
    ``SetInputArrayToProcess()`` uses: ``filter.input_arrays[0] = "Temp"``.
    """

    def __init__(self, algorithm):
        self._algorithm = algorithm

    # -- roles ------------------------------------------------------------------
    def roles(self):
        """The roles this algorithm declares, in order."""
        a = self._algorithm
        return [a.GetInputArrayRole(i) for i in range(a.GetNumberOfInputArrayRoles())]

    def describe(self):
        """Each role's description."""
        return {role: self._algorithm.GetInputArrayRoleDescription(role) for role in self.roles()}

    def _role(self, key):
        roles = self.roles()
        if key in roles:
            return key
        if isinstance(key, str):
            listing = ", ".join(roles) if roles else "none (use integer indices)"
            raise KeyError(f"{self._algorithm.GetClassName()} has no input array role {key!r}; "
                           f"its roles: {listing}")
        return None

    @staticmethod
    def _index(key):
        if isinstance(key, bool) or not isinstance(key, int) or key < 0:
            raise KeyError(f"input array keys are role names or non-negative indices, not {key!r}")
        return key

    # -- mapping ----------------------------------------------------------------
    def __getitem__(self, key):
        a = self._algorithm
        role = self._role(key)
        if role is not None:
            name = a.GetInputArrayName(role)
            association = a.GetInputArrayAssociation(role)
        else:
            from vtkmodules.vtkCommonDataModel import vtkDataObject
            info = a.GetInputArrayInformation(self._index(key))
            if not info.Has(vtkDataObject.FIELD_NAME()):
                return None
            name = info.Get(vtkDataObject.FIELD_NAME())
            association = info.Get(vtkDataObject.FIELD_ASSOCIATION())
        if name is None:
            return None
        if association in (_POINTS_THEN_CELLS, -1):
            return name
        names = {v: k for k, v in _ASSOCIATIONS.items()}
        return (name, names.get(association, association))

    def __setitem__(self, key, value):
        if value is None:
            self.__delitem__(key)
            return
        if isinstance(value, str):
            name, association = value, _POINTS_THEN_CELLS
        else:
            try:
                name, association = value
            except (TypeError, ValueError):
                raise ValueError("an input array is a name or (name, association), "
                                 f"not {value!r}") from None
            if isinstance(association, str):
                if association.lower() not in _ASSOCIATIONS:
                    raise ValueError(f"association is one of {list(_ASSOCIATIONS)}, "
                                     f"not {association!r}")
                association = _ASSOCIATIONS[association.lower()]
        role = self._role(key)
        if role is not None:
            self._algorithm.SetInputArray(role, name, association)
        else:
            self._algorithm.SetInputArrayToProcess(self._index(key), 0, 0, association, name)

    def __delitem__(self, key):
        role = self._role(key)
        if role is None:
            raise KeyError(f"{self._algorithm.GetClassName()} declares no default for input array "
                           f"{key!r}: set it, or declare the role")
        self._algorithm.ResetInputArray(role)

    def __iter__(self):
        return iter(self.roles())

    def __len__(self):
        return self._algorithm.GetNumberOfInputArrayRoles()

    def clear(self):
        """Every role back to its default."""
        for role in self.roles():
            self._algorithm.ResetInputArray(role)

    def assign(self, values):
        """Set the roles in *values* and reset the rest (what assigning to
        ``algorithm.input_arrays`` does)."""
        values = dict(values)
        for key in self.roles():
            if key not in values:
                self._algorithm.ResetInputArray(key)
        for key, value in values.items():
            self[key] = value

    def __repr__(self):
        return f"{dict(self)!r}"
