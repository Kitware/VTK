// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// Says what the transfer functions make of every acceleration cell of every volume of a pass.
//
// A cell is known by the extremes of the scalars in it, which only change with the data. What
// those scalars map to changes with every edit of a transfer function, so that part is worked out
// here, where an edit costs a table of a few kilobytes and no pass over the cells on the host.

// Entries in a tabulated opacity function, and how many levels of extremes are kept of it. See
// vtkWebGPUVolumeOpacityExtremes.h.
override TABLE_SIZE: u32 = 1024u;
override TABLE_LEVELS: u32 = 11u;

// Invocations in a row of the dispatch, which is two dimensional so that the number of cells is
// not held to what one dimension of it may be.
const ROW: u32 = 65536u;

// How much a cell has to vary before it is sampled as finely as the mapper allows. Amplified so
// a cell only counts as featureless when it is almost flat, because coarse steps through a slowly
// changing region are what bands.
const SENSITIVITY: f32 = 4.0;

struct Volume {
  // Where the volume's cells start in the output, and how many there are.
  cell_offset: u32,
  cell_count: u32,
  // Where its ranges start: cell_count of them for each of its functions in turn.
  range_offset: u32,
  // Where the extremes of its opacity functions start, one function after another.
  table_offset: u32,
  // How many opacity functions the cells are held against, each with a component of its own.
  function_count: u32,
  padding0: u32,
  padding1: u32,
  padding2: u32,
  // The range each function is tabulated over, as a start and one over its length.
  range_min: vec4<f32>,
  range_scale: vec4<f32>,
}

@group(0) @binding(0) var<storage, read> volumes: array<Volume>;
// Least and greatest scalar of a cell. A cell nobody has read yet has the first above the second.
@group(0) @binding(1) var<storage, read> ranges: array<vec2<f32>>;
// Least and greatest opacity of each run of a function that is a power of two long.
@group(0) @binding(2) var<storage, read> tables: array<vec2<f32>>;
// Per cell: x is the largest opacity the transfer functions map it to, y how much it varies.
@group(0) @binding(3) var<storage, read_write> cells: array<vec2<f32>>;

@compute @workgroup_size(64)
fn classify(@builtin(global_invocation_id) id: vec3<u32>) {
  let index = id.y * ROW + id.x;
  if (index >= arrayLength(&cells)) {
    return;
  }

  // A cell no volume owns is opaque and featureless, which keeps a pass that has no cells from
  // skipping everything.
  var result = vec2<f32>(1.0);
  for (var v = 0u; v < arrayLength(&volumes); v++) {
    let volume = volumes[v];
    if (index < volume.cell_offset || index - volume.cell_offset >= volume.cell_count) {
      continue;
    }
    let cell = index - volume.cell_offset;

    // A cell is only empty when every function says so, and it is as detailed as the component
    // that varies most across it, so each one is asked in turn and the answers are combined.
    result = vec2<f32>(0.0);
    for (var f = 0u; f < volume.function_count; f++) {
      let range = ranges[volume.range_offset + f * volume.cell_count + cell];
      if (range.x > range.y) {
        // Not read yet: it could hold anything, so it is treated as holding everything.
        result = vec2<f32>(1.0);
        break;
      }
      let low = clamp((range.x - volume.range_min[f]) * volume.range_scale[f], 0.0, 1.0);
      let high = clamp((range.y - volume.range_min[f]) * volume.range_scale[f], 0.0, 1.0);

      // The entries a sample is filtered from: the function is read as a texture, whose texels
      // sit half an entry in from where the range starts, and a sample between two of them
      // takes something of both.
      let last_entry = TABLE_SIZE - 1u;
      let first = min(u32(floor(max(low * f32(TABLE_SIZE) - 0.5, 0.0))), last_entry);
      let last = clamp(u32(ceil(max(high * f32(TABLE_SIZE) - 0.5, 0.0))), first, last_entry);
      // Two runs of the longest power of two that fits cover the entries between them.
      let level = firstLeadingBit(last - first + 1u);
      let base = volume.table_offset + (f * TABLE_LEVELS + level) * TABLE_SIZE;
      let head = tables[base + first];
      let tail = tables[base + last + 1u - (1u << level)];
      let opacity_low = min(head.x, tail.x);
      let opacity_high = max(head.y, tail.y);

      let detail = clamp(SENSITIVITY * max(high - low, opacity_high - opacity_low), 0.0, 1.0);
      result = max(result, vec2<f32>(opacity_high, detail));
    }
    break;
  }
  cells[index] = result;
}
