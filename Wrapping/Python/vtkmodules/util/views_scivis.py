# SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
# SPDX-License-Identifier: BSD-3-Clause
"""Pythonic overrides for the ``vtkViewsScivis`` module.

The wrapping layer already exposes snake_case properties (``color``,
``opacity``, ``representation`` ...) for every class in this module, and enum
properties backed by ``Set<Prop>To<Name>()`` methods already accept strings
(e.g. ``rep.representation = "wireframe"``, ``view.selector.mode = "frustum"``).
These overrides add the few things the wrapping does not provide on its own:

* named colors -- ``color="tomato"``, resolved via :class:`vtkNamedColors`
* delegation of properties the C++ classes deliberately do not carry -- setting
  ``rep.specular`` or ``view.key_light_intensity`` reaches the property,
  geometry filter or light kit that owns it, so the flat spelling that makes
  keyword arguments natural survives the smaller C++ API
* the same in the constructor, including a dict per sub-object --
  ``vtkScivisView(selector={"mode": "frustum"})``
* a fluent ``view.show(source, color=...)`` helper that creates, configures,
  and adds a representation in one call
* ``view += representation`` / ``view -= representation``
* ``view.size = (width, height)``

The layer is registered for ``vtkViewsScivis`` in
``vtkmodules/__init__.py.in`` and loaded automatically when that module is
imported.
"""

from vtkmodules.util.colors import _resolve_color
from vtkmodules.vtkViewsScivis import (
    vtkBlockProperties,
    vtkGridAxesRepresentation,
    vtkLookupTableManager,
    vtkPointLabelRepresentation,
    vtkScivisScalarBars,
    vtkScivisView,
    vtkScivisWidgets,
    vtkSurfaceRepresentation,
    vtkTextOverlayRepresentation,
    vtkVolumeRepresentation,
)

#: Representation classes :meth:`ScivisView.show` can build, keyed by
#: the name accepted as its ``representation_type`` argument.  Add an entry to
#: make a representation of your own available by name; ``show()`` also accepts
#: a class directly, so registering is a convenience rather than a requirement.
REPRESENTATION_TYPES = {
    "surface": vtkSurfaceRepresentation,
    "volume": vtkVolumeRepresentation,
}


def _make_representation(representation_type):
    """Build a representation for *representation_type*.

    Accepts ``None`` (a surface representation), a name from
    :data:`REPRESENTATION_TYPES`, or a representation class.
    """
    if representation_type is None:
        return vtkSurfaceRepresentation()
    if isinstance(representation_type, str):
        try:
            factory = REPRESENTATION_TYPES[representation_type.lower()]
        except KeyError:
            raise ValueError(
                f"unknown representation type {representation_type!r}; use one of "
                f"{sorted(REPRESENTATION_TYPES)} or pass a representation class"
            ) from None
        return factory()
    return representation_type()


def _wrapped_base(cls):
    """The VTK class behind an override class.

    The override classes below add properties of their own -- named colors, and
    anything reached by delegation -- that the wrapped class knows nothing
    about.  Deciding what VTK's own constructor handling will accept has to ask
    that class, not this one.
    """
    for klass in cls.__mro__:
        if klass.__module__.startswith("vtkmodules.vtk"):
            return klass
    return cls


def _check_property(obj, name):
    """Raise for a keyword argument nothing on *obj* owns.

    Attribute assignment on a Python subclass of a VTK object quietly creates an
    instance attribute, which would turn a misspelled keyword argument into a
    property that silently does nothing.  Keyword arguments are checked here so
    that they fail where the mistake was made.
    """
    if hasattr(type(obj), name):
        return
    owner = getattr(obj, "_delegate_owning", None)
    if owner is not None and owner(name) is not None:
        return
    looked = getattr(type(obj), "_delegates", ())
    raise ValueError(
        f"{type(obj).__name__} has no property {name!r}"
        + (f"; looked in {', '.join(a + '()' for a in looked)}" if looked else "")
    )


class _Delegating:
    """Route properties to the object that owns them.

    The C++ classes carry only what it takes to make data visible and legible;
    everything else lives on the actor, property, mapper or filter underneath.
    That is the right shape for C++, where reaching one object further is a
    method call, but it would spoil ``view.show(src, specular=0.3)`` in Python,
    where flat keyword arguments are the whole point.

    So an attribute this class does not define is looked for on each delegate in
    turn, and set on the first that has it.  ``rep.specular = 0.3`` and
    ``rep.property.specular = 0.3`` are then the same thing, and an attribute
    nobody owns still fails, naming the delegates it looked in.
    """

    #: Accessors for the objects to look in, in order.
    _delegates = ()

    def __init__(self, **kwargs):
        """Accept in the constructor everything assignment accepts.

        VTK builds its own constructor keyword handling from the properties a
        class declares, and it runs before any Python attribute assignment -- so
        it never reaches the delegation below, and ``view.specular = 0.3`` would
        work while ``Class(specular=0.3)`` did not.  Anything VTK does not
        recognise is applied here instead, which puts the two back in step.

        A dict value configures the sub-object of that name, so the grouping the
        C++ API has is available at construction too::

            view = vtkScivisView(
                window_title="demo",
                selector={"mode": "frustum"},
                light_kit={"key_light_intensity": 0.8},
            )

        There is no way to spell that as a keyword name -- ``selector.mode=`` is
        a syntax error -- and a dict means nothing to an ordinary VTK property,
        so there is nothing for it to collide with.
        """
        native, deferred = {}, {}
        for name, value in kwargs.items():
            # A dict is always ours to apply: VTK would try to assign it.
            if isinstance(value, dict) or not hasattr(_wrapped_base(type(self)), name):
                deferred[name] = value
            else:
                native[name] = value
        super().__init__(**native)

        for name, value in deferred.items():
            if isinstance(value, dict):
                _check_property(self, name)
                target = getattr(self, name)
                if target is None:
                    raise ValueError(f"{type(self).__name__}.{name} is not set, so it cannot be "
                                     "configured from the constructor")
                for subname, subvalue in value.items():
                    _check_property(target, subname)
                    setattr(target, subname, subvalue)
            else:
                _check_property(self, name)
                setattr(self, name, value)

    def _delegate_owning(self, name):
        # Properties only.  VTK methods are CamelCase and properties are
        # snake_case, and forwarding methods would quietly hand back API the C++
        # classes deliberately do not offer -- GetActor() has a GetMapper(), so
        # rep.GetMapper would otherwise resolve through it.
        if not name[:1].islower():
            return None
        for accessor in self._delegates:
            target = getattr(self, accessor)()
            if target is not None and hasattr(type(target), name):
                return target
        return None

    def __getattr__(self, name):
        # Only reached when normal lookup fails, so there is no risk of
        # shadowing a property this class or the wrapping already defines.
        if not name.startswith("_"):
            target = self._delegate_owning(name)
            if target is not None:
                return getattr(target, name)
        raise AttributeError(
            f"{type(self).__name__!r} object has no attribute {name!r}; looked in "
            f"{', '.join(a + '()' for a in self._delegates)}"
        )

    def __setattr__(self, name, value):
        if not name.startswith("_") and not hasattr(type(self), name):
            target = self._delegate_owning(name)
            if target is not None:
                setattr(target, name, value)
                return
        super().__setattr__(name, value)


@vtkSurfaceRepresentation.override
class SurfaceRepresentation(_Delegating, vtkSurfaceRepresentation):
    """``vtkSurfaceRepresentation`` with named colors and property delegation."""

    _delegates = ("GetProperty", "GetGeometryFilter", "GetActor")

    @property
    def color(self):
        return self.GetColor()

    @color.setter
    def color(self, value):
        self.SetColor(*_resolve_color(value))

    @property
    def edge_color(self):
        return self.GetEdgeColor()

    @edge_color.setter
    def edge_color(self, value):
        self.SetEdgeColor(*_resolve_color(value))


@vtkScivisScalarBars.override
class ScalarBars(vtkScivisScalarBars):
    """``vtkScivisScalarBars`` as a sequence of the bars it is maintaining.

    ``len(view.scalar_bars)`` and iterating over it read the bars the view has
    made, which is what reporting on them looks like::

        for bar in view.scalar_bars:
            print(bar.title, bar.lookup_table.range)

    A bar's title is the array it is labelled with.  Use ``GetActor(name,
    association)`` to reach one for a particular array instead.
    """

    @property
    def text_color(self):
        return self.GetTextColor()

    @text_color.setter
    def text_color(self, value):
        self.SetTextColor(*_resolve_color(value))

    def __len__(self):
        return self.GetNumberOfBars()

    def __getitem__(self, key):
        """The bar at a position, or the one labelled with an array.

        A plain name finds the bar for that array whatever attributes it came
        from; pass ``(name, association)`` to say which.
        """
        if isinstance(key, tuple):
            name, association = key
            bar = self.GetActor(name, association)
            if bar is None:
                raise KeyError(key)
            return bar
        if isinstance(key, str):
            for i in range(self.GetNumberOfBars()):
                if self.GetArrayName(i) == key:
                    return self.GetActor(i)
            raise KeyError(key)
        if not 0 <= key < self.GetNumberOfBars():
            raise IndexError(f"there is no scalar bar {key}")
        return self.GetActor(key)

    def __contains__(self, key):
        if isinstance(key, tuple):
            return self.GetActor(*key) is not None
        return any(self.GetArrayName(i) == key for i in range(self.GetNumberOfBars()))


def _observe(widget, extract, callback, end_callback):
    """Report what a widget is worth, rather than that it was interacted with.

    VTK's AddObserver does not keep the Python callable alive, so the closures
    are stashed on the widget; dropping them makes the callback stop firing with
    nothing to show why.
    """
    from vtkmodules.vtkCommonCore import vtkCommand

    kept = []
    for event, function in (
        (vtkCommand.InteractionEvent, callback),
        (vtkCommand.EndInteractionEvent, end_callback),
    ):
        if function is None:
            continue

        def _fire(obj, _event, _function=function):
            _function(extract(obj))

        widget.AddObserver(event, _fire)
        kept.append(_fire)

    if kept:
        widget._scivis_callbacks = getattr(widget, "_scivis_callbacks", []) + kept
    return widget


@vtkScivisWidgets.override
class Widgets(vtkScivisWidgets):
    """``vtkScivisWidgets`` as a sequence, whose adders take callbacks.

    Each adder accepts ``callback`` and ``end_callback``.  The first is called
    while the widget is being dragged, the second when the drag finishes --
    which is the one to use when the work is expensive, such as re-executing a
    filter.  Both are handed the value the widget stands for rather than the
    event::

        view.widgets.AddDistance(callback=lambda d: print(f"{d:.3f}"))
        view.widgets.AddPlane(end_callback=clip.SetClipFunction)
    """

    def __len__(self):
        return self.GetNumberOfWidgets()

    def __getitem__(self, index):
        if not 0 <= index < self.GetNumberOfWidgets():
            raise IndexError(f"there is no widget {index}")
        return self.GetWidget(index)

    def AddDistance(self, callback=None, end_callback=None):
        """A ruler the user clicks the ends of; reports the distance."""
        widget = vtkScivisWidgets.AddDistance(self)
        return _observe(widget, lambda w: w.GetDistanceRepresentation().GetDistance(),
                        callback, end_callback)

    def AddAngle(self, callback=None, end_callback=None):
        """Three points the user clicks; reports the angle between them."""
        widget = vtkScivisWidgets.AddAngle(self)
        return _observe(widget, lambda w: w.GetAngleRepresentation().GetAngle(),
                        callback, end_callback)

    def AddCaption(self, text, x, y, z, callback=None, end_callback=None):
        """A label pointing at a place; reports where it now points."""
        widget = vtkScivisWidgets.AddCaption(self, text, x, y, z)
        return _observe(
            widget,
            lambda w: tuple(w.GetRepresentation().GetCaptionActor2D().GetAttachmentPoint()),
            callback, end_callback)

    def AddLine(self, callback=None, end_callback=None):
        """A line between two points; reports both, in world coordinates."""
        widget = vtkScivisWidgets.AddLine(self)

        def _ends(w):
            representation = w.GetLineRepresentation()
            return (tuple(representation.GetPoint1WorldPosition()),
                    tuple(representation.GetPoint2WorldPosition()))

        return _observe(widget, _ends, callback, end_callback)

    def AddPlane(self, callback=None, end_callback=None):
        """A plane to cut with; reports it as a vtkPlane, ready to clip by."""
        widget = vtkScivisWidgets.AddPlane(self)

        def _plane(w):
            from vtkmodules.vtkCommonDataModel import vtkPlane

            plane = vtkPlane()
            w.GetImplicitPlaneRepresentation().GetPlane(plane)
            return plane

        return _observe(widget, _plane, callback, end_callback)

    def AddBox(self, callback=None, end_callback=None):
        """A box to crop to; reports the transform it has been dragged into."""
        widget = vtkScivisWidgets.AddBox(self)

        def _transform(w):
            from vtkmodules.vtkCommonTransforms import vtkTransform

            transform = vtkTransform()
            w.GetRepresentation().GetTransform(transform)
            return transform

        return _observe(widget, _transform, callback, end_callback)

    def AddSpline(self, handles=5, callback=None, end_callback=None):
        """A spline through draggable handles; reports it as polydata."""
        widget = vtkScivisWidgets.AddSpline(self, handles)

        def _curve(w):
            from vtkmodules.vtkCommonDataModel import vtkPolyData

            curve = vtkPolyData()
            w.GetRepresentation().GetPolyData(curve)
            return curve

        return _observe(widget, _curve, callback, end_callback)


@vtkLookupTableManager.override
class LookupTableManager(vtkLookupTableManager):
    """``vtkLookupTableManager`` as the mapping of array name to color map it is.

    ::

        view.lookup_table_manager["Temperature"] = my_map
        "Temperature" in view.lookup_table_manager
        for name in view.lookup_table_manager:
            ...

    Reading a name that has no map makes one, the way
    :class:`collections.defaultdict` does, because that is what the manager is
    for -- ``in`` is the way to ask without making one.
    """

    def __len__(self):
        return self.GetNumberOfLookupTables()

    def __iter__(self):
        return (self.GetLookupTableName(i) for i in range(self.GetNumberOfLookupTables()))

    def __contains__(self, name):
        return self.HasLookupTable(name)

    def __getitem__(self, name):
        return self.GetLookupTable(name)

    def __setitem__(self, name, lookup_table):
        self.SetLookupTable(name, lookup_table)

    def __delitem__(self, name):
        if not self.HasLookupTable(name):
            raise KeyError(name)
        self.RemoveLookupTable(name)


class _Block:
    """One block of a composite dataset, as something to set properties on."""

    __slots__ = ("_blocks", "_index")

    def __init__(self, blocks, index):
        self._blocks = blocks
        self._index = index

    @property
    def visibility(self):
        return self._blocks.GetVisibility(self._index)

    @visibility.setter
    def visibility(self, value):
        self._blocks.SetVisibility(self._index, value)

    @property
    def color(self):
        color = [0.0, 0.0, 0.0]
        self._blocks.GetColor(self._index, color)
        return tuple(color)

    @color.setter
    def color(self, value):
        self._blocks.SetColor(self._index, *_resolve_color(value))

    @property
    def opacity(self):
        return self._blocks.GetOpacity(self._index)

    @opacity.setter
    def opacity(self, value):
        self._blocks.SetOpacity(self._index, value)

    def __repr__(self):
        return f"<block {self._index}>"


@vtkBlockProperties.override
class BlockProperties(vtkBlockProperties):
    """``vtkBlockProperties`` indexed by block.

    ``rep.blocks[3].color = "tomato"`` rather than three calls that each repeat
    the block index.  The index is the flat index of the block in the composite
    dataset, as vtkCompositeDataDisplayAttributes numbers them.
    """

    def __getitem__(self, index):
        if index < 0:
            raise IndexError("a block index is a flat index, which is never negative")
        return _Block(self, index)

    # Any index makes a block, so without this Python would iterate by calling
    # __getitem__ with 0, 1, 2, ... until an IndexError that never comes.
    def __iter__(self):
        raise TypeError(
            "block properties are not iterable; index them by the flat index "
            "of a block in the input"
        )


@vtkGridAxesRepresentation.override
class GridAxesRepresentation(_Delegating, vtkGridAxesRepresentation):
    """``vtkGridAxesRepresentation`` with named colors and property delegation."""

    # The axes carry the properties that get set -- font sizes, colors, titles --
    # so delegation is only for the rest of what the actor offers.
    _delegates = ("GetGridAxesActor",)

    @property
    def label_color(self):
        return self.GetLabelColor()

    @label_color.setter
    def label_color(self, value):
        self.SetLabelColor(*_resolve_color(value))

    @property
    def title_color(self):
        return self.GetTitleColor()

    @title_color.setter
    def title_color(self, value):
        self.SetTitleColor(*_resolve_color(value))


@vtkTextOverlayRepresentation.override
class TextOverlayRepresentation(_Delegating, vtkTextOverlayRepresentation):
    """``vtkTextOverlayRepresentation`` with named colors and property delegation."""

    # How the text is drawn lives on the text property, so ``font_size``,
    # ``bold`` and the rest read as if they were the representation's own.
    _delegates = ("GetTextProperty", "GetTextActor")

    @property
    def color(self):
        return self.GetColor()

    @color.setter
    def color(self, value):
        self.SetColor(*_resolve_color(value))


@vtkPointLabelRepresentation.override
class PointLabelRepresentation(_Delegating, vtkPointLabelRepresentation):
    """``vtkPointLabelRepresentation`` with named colors and property delegation."""

    _delegates = ("GetTextProperty",)

    @property
    def color(self):
        return self.GetColor()

    @color.setter
    def color(self, value):
        self.SetColor(*_resolve_color(value))


_COLOR_MAP_KEYS = {"array", "range", "scheme", "log", "reverse"}

# Continuous color maps by the names ParaView's presets give them, which people
# and agents ask for: (color space, [(x, r, g, b), ...]) over [0, 1]. Cool to Warm
# is Moreland's diverging map, Jet and the rest ParaView's points, the matplotlib
# maps sampled at 17 (33 for Turbo) points.
_PRESETS = {
    "Cool to Warm": ("diverging", [(0.0, 0.231373, 0.298039, 0.752941),
                                   (0.5, 0.865003, 0.865003, 0.865003),
                                   (1.0, 0.705882, 0.0156863, 0.14902)]),
    "Blue to Red Rainbow": ("hsv", [(0.0, 0.0, 0.0, 1.0), (1.0, 1.0, 0.0, 0.0)]),
    "Jet": ("rgb", [(0.0, 0.0, 0.0, 0.5625), (0.111111, 0.0, 0.0, 1.0),
                    (0.365079, 0.0, 1.0, 1.0), (0.492063, 0.5, 1.0, 0.5),
                    (0.619048, 1.0, 1.0, 0.0), (0.873016, 1.0, 0.0, 0.0),
                    (1.0, 0.5, 0.0, 0.0)]),
    "Grayscale": ("rgb", [(0.0, 0.0, 0.0, 0.0), (1.0, 1.0, 1.0, 1.0)]),
    "X Ray": ("rgb", [(0.0, 1.0, 1.0, 1.0), (1.0, 0.0, 0.0, 0.0)]),
    "Black-Body Radiation": ("rgb", [(0.0, 0.0, 0.0, 0.0), (0.4, 0.901961, 0.0, 0.0),
                                     (0.8, 0.901961, 0.901961, 0.0), (1.0, 1.0, 1.0, 1.0)]),
    "Viridis (matplotlib)": ("rgb", [
        (0.0, 0.2670, 0.0049, 0.3294), (0.0625, 0.2823, 0.0950, 0.4173),
        (0.125, 0.2788, 0.1755, 0.4834), (0.1875, 0.2590, 0.2515, 0.5247),
        (0.25, 0.2297, 0.3224, 0.5457), (0.3125, 0.1994, 0.3876, 0.5546),
        (0.375, 0.1727, 0.4488, 0.5579), (0.4375, 0.1490, 0.5081, 0.5573),
        (0.5, 0.1276, 0.5669, 0.5506), (0.5625, 0.1206, 0.6258, 0.5335),
        (0.625, 0.1579, 0.6838, 0.5017), (0.6875, 0.2461, 0.7389, 0.4520),
        (0.75, 0.3692, 0.7889, 0.3829), (0.8125, 0.5160, 0.8312, 0.2943),
        (0.875, 0.6785, 0.8637, 0.1895), (0.9375, 0.8456, 0.8873, 0.0997),
        (1.0, 0.9932, 0.9062, 0.1439)]),
    "Plasma (matplotlib)": ("rgb", [
        (0.0, 0.0504, 0.0298, 0.5280), (0.0625, 0.1934, 0.0184, 0.5903),
        (0.125, 0.2999, 0.0096, 0.6316), (0.1875, 0.3994, 0.0009, 0.6561),
        (0.25, 0.4949, 0.0120, 0.6579), (0.3125, 0.5844, 0.0686, 0.6328),
        (0.375, 0.6651, 0.1386, 0.5856), (0.4375, 0.7360, 0.2094, 0.5279),
        (0.5, 0.7982, 0.2802, 0.4695), (0.5625, 0.8533, 0.3516, 0.4137),
        (0.625, 0.9018, 0.4251, 0.3597), (0.6875, 0.9426, 0.5026, 0.3058),
        (0.75, 0.9734, 0.5858, 0.2515), (0.8125, 0.9914, 0.6754, 0.1985),
        (0.875, 0.9930, 0.7717, 0.1548), (0.9375, 0.9744, 0.8746, 0.1441),
        (1.0, 0.9400, 0.9752, 0.1313)]),
    "Inferno (matplotlib)": ("rgb", [
        (0.0, 0.0015, 0.0005, 0.0139), (0.0625, 0.0423, 0.0281, 0.1411),
        (0.125, 0.1293, 0.0473, 0.2908), (0.1875, 0.2383, 0.0366, 0.3964),
        (0.25, 0.3415, 0.0623, 0.4294), (0.3125, 0.4412, 0.0993, 0.4316),
        (0.375, 0.5409, 0.1347, 0.4151), (0.4375, 0.6401, 0.1714, 0.3811),
        (0.5, 0.7357, 0.2159, 0.3302), (0.5625, 0.8224, 0.2752, 0.2661),
        (0.625, 0.8943, 0.3534, 0.1936), (0.6875, 0.9470, 0.4492, 0.1153),
        (0.75, 0.9784, 0.5579, 0.0349), (0.8125, 0.9879, 0.6753, 0.0653),
        (0.875, 0.9746, 0.7977, 0.2063), (0.9375, 0.9476, 0.9174, 0.4107),
        (1.0, 0.9884, 0.9984, 0.6449)]),
    "Turbo": ("rgb", [
        (0.0, 0.1900, 0.0718, 0.2322), (0.03125, 0.2250, 0.1635, 0.4510),
        (0.0625, 0.2511, 0.2524, 0.6337), (0.09375, 0.2682, 0.3382, 0.7805),
        (0.125, 0.2763, 0.4212, 0.8912), (0.15625, 0.2754, 0.5011, 0.9659),
        (0.1875, 0.2586, 0.5796, 0.9988), (0.21875, 0.2138, 0.6589, 0.9796),
        (0.25, 0.1584, 0.7355, 0.9231), (0.28125, 0.1117, 0.8057, 0.8452),
        (0.3125, 0.0927, 0.8655, 0.7623), (0.34375, 0.1201, 0.9119, 0.6866),
        (0.375, 0.1966, 0.9490, 0.5947), (0.40625, 0.3051, 0.9770, 0.4899),
        (0.4375, 0.4278, 0.9942, 0.3857), (0.46875, 0.5466, 0.9991, 0.2958),
        (0.5, 0.6436, 0.9900, 0.2336), (0.53125, 0.7260, 0.9647, 0.2064),
        (0.5625, 0.8047, 0.9245, 0.2046), (0.59375, 0.8753, 0.8727, 0.2155),
        (0.625, 0.9330, 0.8124, 0.2267), (0.65625, 0.9732, 0.7468, 0.2254),
        (0.6875, 0.9931, 0.6741, 0.2035), (0.71875, 0.9959, 0.5870, 0.1690),
        (0.75, 0.9836, 0.4929, 0.1285), (0.78125, 0.9580, 0.3996, 0.0883),
        (0.8125, 0.9211, 0.3149, 0.0548), (0.84375, 0.8742, 0.2453, 0.0330),
        (0.875, 0.8161, 0.1846, 0.0181), (0.90625, 0.7462, 0.1310, 0.0085),
        (0.9375, 0.6645, 0.0844, 0.0042), (0.96875, 0.5710, 0.0447, 0.0053),
        (1.0, 0.4796, 0.0158, 0.0106)]),
}

# Other spellings of the presets: matplotlib's names, ParaView's without their
# suffixes, gray and grey.
_PRESET_ALIASES = {
    "coolwarm": "Cool to Warm", "rainbow": "Blue to Red Rainbow",
    "viridis": "Viridis (matplotlib)", "plasma": "Plasma (matplotlib)",
    "inferno": "Inferno (matplotlib)", "gray": "Grayscale", "grey": "Grayscale",
    "greyscale": "Grayscale", "blackbody": "Black-Body Radiation",
    "blackbodyradiation": "Black-Body Radiation",
}


def _squeezed(name):
    return "".join(c for c in name.lower() if c.isalnum())


def _scheme_name(name):
    """The scheme ``name`` means: a vtkColorSeries scheme's name as given, or a
    preset's, matched without regard to case, spaces and punctuation; None if
    neither."""
    if not isinstance(name, str):
        return None
    if name in _color_scheme_names():
        return name
    key = _squeezed(name)
    for preset in _PRESETS:
        if key == _squeezed(preset):
            return preset
    return _PRESET_ALIASES.get(key)


def _color_scheme_names():
    from vtkmodules.vtkCommonColor import vtkColorSeries

    series = vtkColorSeries()
    names = []
    for i in range(series.GetNumberOfColorSchemes()):
        series.SetColorScheme(i)
        names.append(series.GetColorSchemeName())
    return names


def _color_map(entry):
    """A checked ``color_maps`` entry, as the dict stored: ``array``, and the
    optional ``range`` (two numbers, low below high, positive for ``log``),
    ``scheme`` (a vtkColorSeries scheme's name, or one of ParaView's common
    continuous presets: Cool to Warm, Viridis, Plasma, Inferno, Turbo, Jet, Blue
    to Red Rainbow, Grayscale, X Ray, Black-Body Radiation), ``log`` and
    ``reverse``."""
    if not isinstance(entry, dict):
        raise ValueError(f"a color map is a dict with 'array', not {entry!r}")
    unknown = set(entry) - _COLOR_MAP_KEYS
    if unknown:
        raise ValueError(f"a color map has no {sorted(unknown)}; it takes "
                         f"{sorted(_COLOR_MAP_KEYS)}")
    name = entry.get("array")
    if not isinstance(name, str) or not name:
        raise ValueError("a color map needs 'array', the name of the array it colors")
    out = {"array": name}
    if entry.get("range") is not None:
        low, high = (float(v) for v in entry["range"])
        if not low < high:
            raise ValueError(f"color map {name!r}: range {entry['range']} is not low < high")
        if entry.get("log") and low <= 0:
            raise ValueError(f"color map {name!r}: a log scale needs a positive range")
        out["range"] = [low, high]
    if entry.get("scheme") is not None:
        scheme = _scheme_name(entry["scheme"])
        if scheme is None:
            raise ValueError(f"color map {name!r}: no scheme {entry['scheme']!r}; schemes: "
                             + ", ".join([*_PRESETS, *_color_scheme_names()]))
        out["scheme"] = scheme
    for flag in ("log", "reverse"):
        if entry.get(flag):
            out[flag] = True
    return out


def _color_map_table(spec, count=256):
    """A vtkLookupTable for a checked entry: the scheme's colors spread over the
    table as vtkLookupTableManager spreads its default scheme's, or a preset's
    points interpolated in its color space."""
    from vtkmodules.vtkCommonColor import vtkColorSeries
    from vtkmodules.vtkCommonCore import vtkLookupTable
    from vtkmodules.vtkRenderingCore import vtkColorTransferFunction

    ramp = vtkColorTransferFunction()
    flip = (lambda x: 1.0 - x) if spec.get("reverse") else (lambda x: x)
    preset = _PRESETS.get(spec.get("scheme"))
    if preset is not None:
        space, points = preset
        {"diverging": ramp.SetColorSpaceToDiverging, "hsv": ramp.SetColorSpaceToHSV,
         "rgb": ramp.SetColorSpaceToRGB}[space]()
        for x, r, g, b in points:
            ramp.AddRGBPoint(flip(x), r, g, b)
    else:
        series = vtkColorSeries()
        series.SetColorSchemeByName(spec.get("scheme", "Brewer Diverging Spectral (11)"))
        swatches = series.GetNumberOfColors()
        for i in range(swatches):
            color = series.GetColor(i)
            x = i / (swatches - 1) if swatches > 1 else 0.0
            ramp.AddRGBPoint(flip(x), color.GetRed() / 255, color.GetGreen() / 255,
                             color.GetBlue() / 255)
    table = vtkLookupTable()
    table.SetNumberOfTableValues(count)
    for i in range(count):
        r, g, b = ramp.GetColor(i / (count - 1))
        table.SetTableValue(i, r, g, b, 1.0)
    if spec.get("log"):
        table.SetScaleToLog10()
    if "range" in spec:
        table.SetRange(*spec["range"])
    return table


@vtkScivisView.override
class ScivisView(_Delegating, vtkScivisView):
    """``vtkScivisView`` with named colors, ``size``, ``show()``."""

    _delegates = ("GetLightKit", "GetOrientationMarkerWidget", "GetRenderer")

    @property
    def background(self):
        return self.GetBackground()

    @background.setter
    def background(self, value):
        self.SetBackground(*_resolve_color(value))

    @property
    def background2(self):
        return self.GetBackground2()

    @background2.setter
    def background2(self, value):
        self.SetBackground2(*_resolve_color(value))

    @property
    def color_maps(self):
        """The color maps the application sets, one entry per array::

            view.color_maps = [
                {"array": "vorticity", "range": [-2, 2],
                 "scheme": "Brewer Diverging Purple-Orange (11)"},
                {"array": "pressure", "reverse": True},
            ]

        ``range`` holds the map's range (vtkLookupTableManager::SetRangeHeld):
        without it the view spans the data, as for any array. ``scheme`` is a
        vtkColorSeries scheme's name (the manager's default without it), ``log``
        a log scale, ``reverse`` the scheme backwards. Setting the list replaces
        the previous one: an array no longer listed gets the view's default map
        back. Reading it gives the entries as set."""
        return [dict(entry) for entry in getattr(self, "_color_maps", [])]

    @color_maps.setter
    def color_maps(self, value):
        entries = [_color_map(entry) for entry in (value or [])]
        names = [entry["array"] for entry in entries]
        if len(set(names)) != len(names):
            raise ValueError(f"color_maps names an array twice: {names}")
        manager = self.GetLookupTableManager()
        for old in getattr(self, "_color_maps", []):
            if old["array"] not in names:
                manager.SetRangeHeld(old["array"], False)
                manager.RemoveLookupTable(old["array"])
        for entry in entries:
            manager.SetLookupTable(entry["array"], _color_map_table(entry))
            manager.SetRangeHeld(entry["array"], "range" in entry)
        self._color_maps = entries
        self.Modified()

    @property
    def size(self):
        window = self.GetRenderWindow()
        return tuple(window.GetSize()) if window else (0, 0)

    @size.setter
    def size(self, value):
        self.SetWindowSize(*value)

    @property
    def view_direction(self):
        """The way the camera looks and the way that is up, as ``(look, up)``.

        Setting it frames the scene, as ``SetViewDirection()`` does::

            view.view_direction = ((-1, 1, -0.5), (0, 0, 1))

        Reading it gives the camera's current directions, however it was moved;
        *look* has length one.  To put the camera back exactly where it was,
        distance included, keep ``view.camera.pose`` instead.
        """
        camera = self.GetCamera()
        return camera.GetDirectionOfProjection(), camera.GetViewUp()

    @view_direction.setter
    def view_direction(self, value):
        self.SetViewDirection(*value)

    def __len__(self):
        return self.GetNumberOfRepresentations()

    def __getitem__(self, index):
        if not 0 <= index < self.GetNumberOfRepresentations():
            raise IndexError(f"there is no representation {index}")
        return self.GetRepresentation(index)

    def __iadd__(self, representation):
        self.AddRepresentation(representation)
        return self

    def __isub__(self, representation):
        self.RemoveRepresentation(representation)
        return self

    def show(self, input, representation_type=None, **properties):
        """Add a representation for *input* to the view and return it.

        *input* is a ``vtkAlgorithm`` (its output port is connected) or a
        ``vtkDataObject``.  Keyword arguments are applied as properties on the
        created representation::

            view.show(sphere, color="tomato", opacity=0.8,
                      representation="surfacewithedges")

        *representation_type* selects what to build: a name from
        :data:`REPRESENTATION_TYPES`, a representation class, or ``None`` for a
        surface representation::

            view.show(wavelet, "volume", scalar_opacity_unit_distance=0.8)
            view.show(wavelet, MyRepresentation)
        """
        representation = _make_representation(representation_type)
        input >> representation
        for name, value in properties.items():
            _check_property(representation, name)
            setattr(representation, name, value)
        self.AddRepresentation(representation)
        return representation


@vtkVolumeRepresentation.override
class VolumeRepresentation(_Delegating, vtkVolumeRepresentation):
    """``vtkVolumeRepresentation`` with property delegation."""

    _delegates = ("GetVolumeProperty", "GetVolumeMapper", "GetVolume")
