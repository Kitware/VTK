"""Pythonic API for VTK graph and tree classes.

Adds iteration, len, repr, and convenient accessors::

    g = vtkMutableDirectedGraph()
    # ... build graph ...
    len(g)                          # vertex count
    for v in g:                     # iterate vertex ids
    for s, t, eid in g.edges:       # iterate edges as namedtuples
    for n in g.neighbors(5):        # adjacent vertex ids
    g.vertex_data                   # vtkDataSetAttributes
    g.edge_data                     # vtkDataSetAttributes

    # Mutable graph construction:
    g = vtkMutableDirectedGraph()
    g.edges = np.array([[0, 1], [1, 2], [0, 3]])
    g.vertex_data = {"weight": np.array([1.0, 2.0, 3.0, 4.0])}
    g.edge_data = {"cost": np.array([0.5, 1.5, 2.5])}

    # Tree-specific:
    t.root                          # root vertex id
    for c in t.children(v):         # child vertex ids
    t.parent(v)                     # parent vertex id
    t.is_leaf(v)                    # bool
"""

from collections import namedtuple
import warnings

from vtkmodules.vtkCommonDataModel import (
    vtkDirectedAcyclicGraph,
    vtkDirectedGraph,
    vtkMutableDirectedGraph,
    vtkMutableUndirectedGraph,
    vtkTree,
    vtkUndirectedGraph,
)

Edge = namedtuple("Edge", ["source", "target", "id"])


class _GraphMixin:
    def __len__(self):
        return self.GetNumberOfVertices()

    def __iter__(self):
        return iter(range(self.GetNumberOfVertices()))

    def __repr__(self):
        return "%s(%d vertices, %d edges)" % (
            self.GetClassName(),
            self.GetNumberOfVertices(),
            self.GetNumberOfEdges(),
        )

    @property
    def vertices(self):
        return range(self.GetNumberOfVertices())

    @property
    def edges(self):
        from vtkmodules.vtkCommonDataModel import vtkEdgeListIterator

        it = vtkEdgeListIterator()
        self.GetEdges(it)
        while it.HasNext():
            e = it.NextGraphEdge()
            yield Edge(e.GetSource(), e.GetTarget(), e.GetId())

    @property
    def vertex_data(self):
        return self.GetVertexData()

    @property
    def edge_data(self):
        return self.GetEdgeData()

    def neighbors(self, v):
        from vtkmodules.vtkCommonDataModel import vtkAdjacentVertexIterator

        it = vtkAdjacentVertexIterator()
        self.GetAdjacentVertices(v, it)
        while it.HasNext():
            yield it.Next()

    def out_edges(self, v):
        from vtkmodules.vtkCommonDataModel import vtkOutEdgeIterator

        it = vtkOutEdgeIterator()
        self.GetOutEdges(v, it)
        while it.HasNext():
            e = it.NextGraphEdge()
            yield Edge(e.GetSource(), e.GetTarget(), e.GetId())

    def in_edges(self, v):
        from vtkmodules.vtkCommonDataModel import vtkInEdgeIterator

        it = vtkInEdgeIterator()
        self.GetInEdges(v, it)
        while it.HasNext():
            e = it.NextGraphEdge()
            yield Edge(e.GetSource(), e.GetTarget(), e.GetId())

    def degree(self, v):
        return self.GetDegree(v)

    def out_degree(self, v):
        return self.GetOutDegree(v)

    def in_degree(self, v):
        return self.GetInDegree(v)

    def to_networkx(self):
        """Convert to a networkx graph.

        Returns an ``nx.DiGraph`` for directed graphs or ``nx.Graph`` for
        undirected graphs.  Vertex and edge data arrays are copied as
        node/edge attributes: numbers as Python numbers, multi-component
        arrays as tuples, and string arrays as strings. Other arrays are
        skipped with a warning.
        """
        try:
            import networkx as nx
        except ImportError:
            raise ImportError(
                "networkx is required for to_networkx(). "
                "Install it with: pip install networkx"
            )

        if self.IsA("vtkDirectedGraph"):
            G = nx.DiGraph()
        else:
            G = nx.Graph()

        n_verts = self.GetNumberOfVertices()
        G.add_nodes_from(range(n_verts))

        # Copy vertex data
        vertex_arrays = _arrays_to_attributes(self.GetVertexData(), "vertex", n_verts)
        for name, values in vertex_arrays:
            nx.set_node_attributes(G, dict(enumerate(values)), name)

        # Build edge list with attributes
        edge_arrays = _arrays_to_attributes(
            self.GetEdgeData(), "edge", self.GetNumberOfEdges())
        edge_list = []
        for s, t, eid in self.edges:
            attrs = {name: values[eid] for name, values in edge_arrays}
            edge_list.append((s, t, attrs))

        G.add_edges_from(edge_list)
        return G


class _MutableGraphMixin(_GraphMixin):
    @property
    def edges(self):
        from vtkmodules.vtkCommonDataModel import vtkEdgeListIterator

        it = vtkEdgeListIterator()
        self.GetEdges(it)
        while it.HasNext():
            e = it.NextGraphEdge()
            yield Edge(e.GetSource(), e.GetTarget(), e.GetId())

    @edges.setter
    def edges(self, edge_array):
        """Set all edges from an (E, 2) array of [source, target].

        Accepts a numpy array or any vtkDataArray with 2 components.
        The number of vertices is inferred from the maximum vertex id.
        Any existing edges and vertices are cleared.
        """
        import numpy

        from vtkmodules.util.numpy_support import numpy_to_vtk

        if isinstance(edge_array, numpy.ndarray):
            edge_array = numpy.ascontiguousarray(edge_array)
            vtk_arr = numpy_to_vtk(edge_array)
            vtk_arr.SetNumberOfComponents(2)
            vtk_arr.SetNumberOfTuples(len(edge_array))
        else:
            vtk_arr = edge_array
        self.SetEdges(vtk_arr)

    @property
    def vertex_data(self):
        return self.GetVertexData()

    @vertex_data.setter
    def vertex_data(self, arrays):
        """Set vertex arrays from a dict of ``{name: array}``.

        Each value can be a numpy array or a VTK data array.
        Existing vertex arrays are removed first.
        """
        vd = self.GetVertexData()
        vd.Initialize()
        _set_arrays(vd, arrays, self.GetNumberOfVertices())

    @property
    def edge_data(self):
        return self.GetEdgeData()

    @edge_data.setter
    def edge_data(self, arrays):
        """Set edge arrays from a dict of ``{name: array}``.

        Each value can be a numpy array or a VTK data array.
        Existing edge arrays are removed first.
        """
        ed = self.GetEdgeData()
        ed.Initialize()
        _set_arrays(ed, arrays, self.GetNumberOfEdges())

    def from_networkx(self, nx_graph):
        """Populate this graph from a networkx graph.

        Nodes must be contiguous integers ``0..N-1``.  Use
        ``networkx.convert_node_labels_to_integers()`` first if needed.

        Every node and edge attribute becomes a vertex or edge data array:
        strings become a ``vtkStringArray``, numbers (and tuples of numbers)
        a numeric array, and booleans a signed char array. Where an
        attribute is missing on some nodes or edges, numbers are NaN and
        strings are empty. Attributes of other types are skipped with a
        warning.

        Existing vertices, edges, and data are replaced.
        """
        try:
            import networkx  # noqa: F401
        except ImportError:
            raise ImportError(
                "networkx is required for from_networkx(). "
                "Install it with: pip install networkx"
            )

        import numpy as np

        nodes = sorted(nx_graph.nodes())
        n = len(nodes)
        if n > 0 and (nodes[0] != 0 or nodes[-1] != n - 1 or len(set(nodes)) != n):
            raise ValueError(
                "NetworkX graph nodes must be contiguous integers 0..N-1. "
                "Use networkx.convert_node_labels_to_integers() first."
            )

        # edges(data=True) gives each edge with its attributes, also for
        # multigraphs, whose parallel edges share their end points.
        edge_records = list(nx_graph.edges(data=True))
        edges_list = [(u, v) for u, v, _ in edge_records]

        # Convert the attributes before changing this graph, so that one that
        # can't be converted leaves it as it was.
        vdata = _attributes_to_arrays([nx_graph.nodes[v] for v in range(n)], "node")
        edata = _attributes_to_arrays([attrs for _, _, attrs in edge_records], "edge")

        if edges_list:
            self.edges = np.array(edges_list, dtype=np.int64)
        else:
            self.edges = np.empty((0, 2), dtype=np.int64)
        # Setting the edges makes vertices up to the largest id in the edge
        # list. Add the nodes after it, which have no edges.
        for _ in range(n - self.GetNumberOfVertices()):
            self.AddVertex()

        self.vertex_data = vdata
        self.edge_data = edata


def _set_arrays(dsa, arrays, num_tuples):
    """Populate a vtkDataSetAttributes from a dict of {name: array}."""
    import numpy

    from vtkmodules.util.numpy_support import numpy_to_vtk
    from vtkmodules.vtkCommonCore import vtkAbstractArray

    dsa.SetNumberOfTuples(num_tuples)
    for name, arr in arrays.items():
        if isinstance(arr, vtkAbstractArray):
            vtk_arr = arr
        else:
            arr = numpy.asarray(arr)
            if arr.dtype.kind in "US":
                vtk_arr = _strings_to_vtk(arr.tolist())
            else:
                if arr.dtype == numpy.bool_:
                    # VTK has no bool array; store as signed char.
                    arr = arr.astype(numpy.int8)
                vtk_arr = numpy_to_vtk(arr)
        vtk_arr.SetName(name)
        dsa.AddArray(vtk_arr)


# Marks an attribute that a networkx node or edge doesn't have.
_MISSING = object()


def _strings_to_vtk(values):
    from vtkmodules.vtkCommonCore import vtkStringArray

    vtk_arr = vtkStringArray()
    vtk_arr.SetNumberOfValues(len(values))
    for i, value in enumerate(values):
        vtk_arr.SetValue(i, value)
    return vtk_arr


def _attributes_to_arrays(attr_dicts, what):
    """Turn networkx attribute dicts (one per node or edge) into VTK arrays.

    Returns ``{name: array}`` with a named VTK array for every attribute
    that any node or edge has, in the order they first appear. Everything
    is converted here, before the graph changes, so an attribute that
    can't be converted is skipped with a warning instead of leaving the
    graph half built.
    """
    import numpy

    from vtkmodules.util.numpy_support import numpy_to_vtk

    names = {}
    for attrs in attr_dicts:
        for name in attrs:
            names.setdefault(name, None)

    arrays = {}
    for name in names:
        def skip(reason):
            warnings.warn("Skipping %s attribute %r: %s" % (what, name, reason),
                          stacklevel=4)

        values = [attrs.get(name, _MISSING) for attrs in attr_dicts]
        present = [v for v in values if v is not _MISSING]
        missing = len(present) < len(values)

        if all(isinstance(v, str) for v in present):
            vtk_arr = _strings_to_vtk(["" if v is _MISSING else v for v in values])
        else:
            try:
                array = numpy.array(present)
            except ValueError:  # ragged sequences
                array = None
            if array is None or array.dtype.kind not in "biuf" or array.ndim > 2:
                skip("only numbers, sequences of numbers and strings can be "
                     "converted to VTK arrays.")
                continue
            if array.ndim == 2 and array.shape[1] == 0:
                skip("its values are empty.")
                continue
            if array.dtype == numpy.float16:
                # VTK has no half-precision array.
                array = array.astype(numpy.float32)
            elif array.dtype == numpy.bool_:
                # VTK has no bool array; store as signed char.
                array = array.astype(numpy.int8)
            if missing:
                # Missing values are NaN, so the array becomes floating point.
                as_float = array.astype(numpy.float64)
                if array.dtype.kind in "iu" and not numpy.array_equal(
                        as_float.astype(array.dtype), array):
                    skip("it is missing on some %ss, which would be NaN, and "
                         "some of its integers have no exact floating point "
                         "value." % what)
                    continue
                full = numpy.full((len(values),) + array.shape[1:], numpy.nan)
                full[[v is not _MISSING for v in values]] = as_float
                array = full
            try:
                vtk_arr = numpy_to_vtk(array, deep=True)
            except (AssertionError, TypeError, ValueError) as e:
                skip("%s" % e)
                continue
        vtk_arr.SetName(str(name))
        arrays[str(name)] = vtk_arr
    return arrays


def _arrays_to_attributes(dsa, what, count):
    """Return ``[(name, values)]`` for the arrays of a vtkDataSetAttributes.

    The values are Python objects, one per tuple: numbers or strings, and
    tuples of them for multi-component arrays. Arrays with fewer than
    ``count`` tuples are skipped with a warning.
    """
    from vtkmodules.util.numpy_support import vtk_to_numpy

    result = []
    for i in range(dsa.GetNumberOfArrays()):
        arr = dsa.GetAbstractArray(i)
        name = arr.GetName()
        if arr.IsA("vtkStringArray"):
            flat = [arr.GetValue(j) for j in range(arr.GetNumberOfValues())]
            nc = arr.GetNumberOfComponents()
            if nc == 1:
                values = flat
            else:
                values = [tuple(flat[j:j + nc]) for j in range(0, len(flat), nc)]
        else:
            try:
                np_arr = vtk_to_numpy(arr)
            except (AssertionError, TypeError, ValueError, AttributeError):
                np_arr = None
            if np_arr is None:
                warnings.warn(
                    "Skipping %s array %r: %s can't be converted."
                    % (what, name, arr.GetClassName()),
                    stacklevel=3)
                continue
            values = np_arr.tolist()
            if np_arr.ndim > 1:
                values = [tuple(v) for v in values]
        if len(values) < count:
            warnings.warn(
                "Skipping %s array %r: it has %d values for %d %ss."
                % (what, name, len(values), count, what),
                stacklevel=3)
            continue
        result.append((name, values))
    return result


class _TreeMixin(_GraphMixin):
    @property
    def root(self):
        return self.GetRoot()

    def parent(self, v):
        return self.GetParent(v)

    def children(self, v):
        for i in range(self.GetNumberOfChildren(v)):
            yield self.GetChild(v, i)

    def is_leaf(self, v):
        return self.IsLeaf(v)

    def level(self, v):
        return self.GetLevel(v)

    def __repr__(self):
        return "%s(%d vertices, root=%d)" % (
            self.GetClassName(),
            self.GetNumberOfVertices(),
            self.GetRoot(),
        )


@vtkDirectedGraph.override
class DirectedGraph(_GraphMixin, vtkDirectedGraph):
    pass


@vtkMutableDirectedGraph.override
class MutableDirectedGraph(_MutableGraphMixin, vtkMutableDirectedGraph):
    pass


@vtkUndirectedGraph.override
class UndirectedGraph(_GraphMixin, vtkUndirectedGraph):
    pass


@vtkMutableUndirectedGraph.override
class MutableUndirectedGraph(_MutableGraphMixin, vtkMutableUndirectedGraph):
    pass


@vtkDirectedAcyclicGraph.override
class DirectedAcyclicGraph(_GraphMixin, vtkDirectedAcyclicGraph):
    pass


@vtkTree.override
class Tree(_TreeMixin, vtkTree):
    pass
