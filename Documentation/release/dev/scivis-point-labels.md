## ViewsScivis: labels at points

`vtkPointLabelRepresentation` draws text at each point of its input, facing the
viewer: a string array's strings, a numeric array through a printf format, or the
point ids. Font size, color and bold are on the representation, the rest on its
text property; in Python, `PointLabelRepresentation` takes named colors.
