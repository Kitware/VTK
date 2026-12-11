## Fix 0.5 slice offset for reslice slab modes

When the slab thickness was greater than one and the output axes were
aligned with the input axes (possibly via a permutation but not oblique),
the positions of the slices used to create the slab were off by half of
the slice spacing. This bug is now fixed.
