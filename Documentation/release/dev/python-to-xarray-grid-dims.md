## to_xarray() keeps the shape of structured data

`to_xarray()` on the point or cell data of image data, rectilinear grids and
structured grids now gives arrays with the grid's dimensions instead of one
flat `index` dimension:

- Axis-aligned image data and rectilinear grids give dimensions
  `("z", "y", "x")`, with 1D coordinates at the points or the cell centers.
- Structured grids and image data with a direction matrix give dimensions
  `("k", "j", "i")`, with `x`, `y` and `z` coordinates over all of them.
- Axes with a single point are left out, so a 2D image gives `("y", "x")`.

Multi-component arrays have a last `component` dimension. Arrays of other
datasets keep the `index` dimension.

`from_xarray()` takes these arrays back in VTK's order, whatever the order of
their dimensions. It refuses a variable that has only some of the grid's
dimensions, such as what `isel(z=0)` leaves, and one without a tuple for each
point or cell, which it used to spread over every tuple. It also refuses a
variable with a dimension other than the grid's or the tuples' and
`component`, such as `time`, whose values it used to turn into components.
A refused variable leaves the arrays unchanged.
