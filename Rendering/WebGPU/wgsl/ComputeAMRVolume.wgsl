// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

struct BrickMetadata {
    bounds: array<f32, 6>, // [xmin, xmax, ymin, ymax, zmin, zmax] in normalized [0, 1]^3 space
    level: u32,
    dims: array<u32, 3>,  // Number of cells per axis (Nx, Ny, Nz)
    offset: u32,          // Index into global Scalars array
    interfaceOffset: u32, // Index into global InterfaceData array (6 floats per cell)
};

struct ABR {
    bounds: array<f32, 6>, // region bounds in normalized [0, 1]^3 space
    scalarMin: f32,        // min scalar whose support overlaps the region (Sec. 3.2)
    scalarMax: f32,        // max scalar whose support overlaps the region
    finestCellWidth: f32,  // finest cell width, normalized by the domain diagonal
    brickListOffset: u32,  // into abrBrickLists
    brickCount: u32,       // number of bricks influencing this region
    maxOpacity: f32,       // max TF opacity over [scalarMin, scalarMax]; 0 => skip (Sec. 4.1)
};

struct BVHNode {
    boundsMin: vec3<f32>,
    leftIndex: i32,  // -1 if leaf node
    boundsMax: vec3<f32>,
    rightIndex: i32, // ABR index if leaf, right child node index if inner
};

struct CameraData {
    invView: mat4x4<f32>,
    invProj: mat4x4<f32>,
};

// Volume/dataset parameters (not camera-related): domain bounds, transfer
// function range, feature flags and background color.
struct VolumeParams {
    bounds1: vec4<f32>, // [Xmin, Xmax, Ymin, Ymax]
    bounds2: vec4<f32>, // [Zmin, Zmax, padding, padding]
    scalarRange: vec2<f32>, // [Min, Max]
    interfaceEnabled: f32, // 1.0 = clip with interface planes, 0.0 = treat all as pure
    samplingRate: f32, // scale on the base sampling rate (1.0 = 2 samples per finest cell)
    bgColor: vec3<f32>, // renderer background, composited behind the volume
};

// Maximum BVH traversal depth; the explicit stack in sample_amr_leaf is
// sized from this constant.
const MAX_BVH_DEPTH: u32 = 128u;

@group(0) @binding(0) var<storage, read> scalars: array<f32>;
@group(0) @binding(1) var<storage, read> metadata: array<BrickMetadata>;
@group(0) @binding(2) var<storage, read> abrs: array<ABR>;
@group(0) @binding(3) var renderTarget: texture_storage_2d<rgba8unorm, write>;
@group(0) @binding(4) var<uniform> camera: CameraData;
@group(0) @binding(9) var<uniform> params: VolumeParams;
@group(0) @binding(5) var colorTable: texture_2d<f32>;
@group(0) @binding(6) var<storage, read> bvhNodes: array<BVHNode>;
@group(0) @binding(7) var<storage, read> abrBrickLists: array<u32>;
@group(0) @binding(8) var<storage, read> interfaceData: array<f32>;

// ------------------------------------------------------------------
fn intersectAABB(rayOrigin: vec3<f32>, rayDir: vec3<f32>, boxMin: vec3<f32>, boxMax: vec3<f32>) -> vec2<f32> {
    let safeDir = select(rayDir, vec3<f32>(1e-7), abs(rayDir) < vec3<f32>(1e-7));
    let invDir = 1.0 / safeDir;

    let t0 = (boxMin - rayOrigin) * invDir;
    let t1 = (boxMax - rayOrigin) * invDir;

    let tmin = min(t0, t1);
    let tmax = max(t0, t1);

    let tNear = max(max(tmin.x, tmin.y), tmin.z);
    let tFar = min(min(tmax.x, tmax.y), tmax.z);

    return vec2<f32>(tNear, tFar);
}

// ------------------------------------------------------------------
// Returns index of the leaf ABR containing pos_unit, or -1 if empty space.
// The BVH is built over ABRs (Sec. 3.3); leaf rightIndex is the ABR index.
fn sample_abr_leaf(pos_unit: vec3<f32>) -> i32 {
    let num_nodes = arrayLength(&bvhNodes);
    if (num_nodes == 0u) {
        return -1;
    }

    var stack: array<i32, MAX_BVH_DEPTH>;
    var stack_ptr: i32 = 0;

    stack[stack_ptr] = 0;
    stack_ptr += 1;

    let eps = 1e-4;

    while (stack_ptr > 0) {
        stack_ptr -= 1;
        let node_idx = stack[stack_ptr];
        let node = bvhNodes[node_idx];

        if (pos_unit.x >= node.boundsMin.x - eps && pos_unit.x <= node.boundsMax.x + eps &&
            pos_unit.y >= node.boundsMin.y - eps && pos_unit.y <= node.boundsMax.y + eps &&
            pos_unit.z >= node.boundsMin.z - eps && pos_unit.z <= node.boundsMax.z + eps) {

            if (node.leftIndex < 0) {
                // Leaf node: rightIndex is the ABR index
                return node.rightIndex;
            } else {
                if (stack_ptr < i32(MAX_BVH_DEPTH) - 2) {
                    stack[stack_ptr] = node.rightIndex;
                    stack_ptr += 1;
                    stack[stack_ptr] = node.leftIndex;
                    stack_ptr += 1;
                } else {
                    // Stack overflow: tree deeper than MAX_BVH_DEPTH. Bail out
                    // conservatively (report no hit) instead of silently
                    // dropping subtrees.
                    return -1;
                }
            }
        }
    }

    return -1;
}

// ------------------------------------------------------------------
// Given a brick index and a normalized position, compute the cell index within
// the brick's 3D grid and return the scalar value.
//
// NOTE: this shader currently uses nearest-cell lookup
// (sample_brick_scalar) instead of the paper's smooth AMR basis
// reconstruction filter (Sec. 3.1/5), and does no gradient-based shading
// (Sec. 5, central differences). Both would be nice additions: the ABR
// brick lists already provide the support-overlap neighborhood needed for
// the smooth filter.
fn sample_brick_scalar(brick_idx: i32, pos_unit: vec3<f32>) -> f32 {
    let brick = metadata[u32(brick_idx)];

    let brickMin = vec3<f32>(brick.bounds[0], brick.bounds[2], brick.bounds[4]);
    let brickMax = vec3<f32>(brick.bounds[1], brick.bounds[3], brick.bounds[5]);

    let dims = vec3<f32>(f32(brick.dims[0]), f32(brick.dims[1]), f32(brick.dims[2]));
    let cellSize = (brickMax - brickMin) / max(dims, vec3<f32>(1.0));

    let cellCoord = clamp(
        vec3<i32>(floor((pos_unit - brickMin) / max(cellSize, vec3<f32>(1e-7)))),
        vec3<i32>(0),
        vec3<i32>(i32(brick.dims[0]) - 1, i32(brick.dims[1]) - 1, i32(brick.dims[2]) - 1)
    );

    let cellIndex = u32(cellCoord.x) +
                    u32(cellCoord.y) * brick.dims[0] +
                    u32(cellCoord.z) * brick.dims[0] * brick.dims[1];

    return scalars[brick.offset + cellIndex];
}

// ------------------------------------------------------------------
/**
* Given a brick index and a normalized position, looks up the per-cell
* interface data and tests whether the point lies inside the material
* region. Pure cells (type >= 2) always pass. Mixed cells are clipped
* against one or two interface planes:
*   type -1: distA >= 0  (single, entering)
*   type  0: distA >= 0 AND distB <= 0  (double / sandwich)
*   type +1: distB <= 0  (single, outgoing)
* where distA = d1 + dot(n, pos), distB = d2 + dot(n, pos).
*/
fn is_point_in_material(brick_idx: i32, pos_unit: vec3<f32>) -> bool {
    let brick = metadata[u32(brick_idx)];

    let brickMin = vec3<f32>(brick.bounds[0], brick.bounds[2], brick.bounds[4]);
    let brickMax = vec3<f32>(brick.bounds[1], brick.bounds[3], brick.bounds[5]);

    let dims = vec3<f32>(f32(brick.dims[0]), f32(brick.dims[1]), f32(brick.dims[2]));
    let cellSize = (brickMax - brickMin) / max(dims, vec3<f32>(1.0));

    let cellCoord = clamp(
        vec3<i32>(floor((pos_unit - brickMin) / max(cellSize, vec3<f32>(1e-7)))),
        vec3<i32>(0),
        vec3<i32>(i32(brick.dims[0]) - 1, i32(brick.dims[1]) - 1, i32(brick.dims[2]) - 1)
    );

    let cellIndex = u32(cellCoord.x) +
                    u32(cellCoord.y) * brick.dims[0] +
                    u32(cellCoord.z) * brick.dims[0] * brick.dims[1];

    let base = brick.interfaceOffset + cellIndex * 6u;
    let n = vec3<f32>(interfaceData[base], interfaceData[base + 1u], interfaceData[base + 2u]);
    let d1 = interfaceData[base + 3u];
    let d2 = interfaceData[base + 4u];
    let itype = interfaceData[base + 5u];

    let distA = d1 + dot(n, pos_unit);
    let distB = d2 + dot(n, pos_unit);

    // Branchless: type 0 needs both planes, type < 0 only A, type > 0 only B,
    // type >= 2 (pure) always passes.
    let passA = distA >= 0.0;
    let passB = distB <= 0.0;
    var inMaterial = select(passA && passB, passB, itype > 0.0);
    inMaterial = select(inMaterial, passA, itype < 0.0);
    inMaterial = select(inMaterial, true, itype >= 2.0);
    return inMaterial;
}

// ------------------------------------------------------------------
// Per-ray random offset rho in [0,1) for interleaved sampling (paper Sec. 4.2).
// The hash algorithm is based on lowbias32 hash function.
fn hash_rho(pixel: vec2<i32>) -> f32 {
    var h = u32(pixel.x) + u32(pixel.y) * 65536u;
    h ^= h >> 16u;
    h *= 0x7feb352du;
    h ^= h >> 15u;
    h *= 0x846ca68bu;
    h ^= h >> 16u;
    return f32(h) * 2.3283064365386963e-10; // divide by 2^32
}

// ------------------------------------------------------------------
fn brick_contains(brick_idx: i32, pos_unit: vec3<f32>) -> bool {
    let b = metadata[u32(brick_idx)];
    let bMin = vec3<f32>(b.bounds[0], b.bounds[2], b.bounds[4]);
    let bMax = vec3<f32>(b.bounds[1], b.bounds[3], b.bounds[5]);
    return pos_unit.x >= bMin.x && pos_unit.x <= bMax.x &&
           pos_unit.y >= bMin.y && pos_unit.y <= bMax.y &&
           pos_unit.z >= bMin.z && pos_unit.z <= bMax.z;
}

// ------------------------------------------------------------------
fn abr_contains(abr_idx: i32, pos_unit: vec3<f32>) -> bool {
    let a = abrs[u32(abr_idx)];
    let aMin = vec3<f32>(a.bounds[0], a.bounds[2], a.bounds[4]);
    let aMax = vec3<f32>(a.bounds[1], a.bounds[3], a.bounds[5]);
    return pos_unit.x >= aMin.x && pos_unit.x <= aMax.x &&
           pos_unit.y >= aMin.y && pos_unit.y <= aMax.y &&
           pos_unit.z >= aMin.z && pos_unit.z <= aMax.z;
}

// ------------------------------------------------------------------
// Sec. 4.2: base sampling step s1 for an ABR = two samples per the region's
// finest cell width, scaled from normalized units back to world units.
fn abr_base_step_s1(abr_idx: i32, box_diag: f32) -> f32 {
    return 0.5 * abrs[u32(abr_idx)].finestCellWidth * box_diag;
}

// ------------------------------------------------------------------
// Find the brick (from the ABR's brick list) containing pos_unit, or -1.
// Overlapping AMR semantics: when several bricks overlap (a coarse brick and
// its refined finer brick), the finest level wins, otherwise blanked
// (sentinel) cells of the coarse brick would be sampled.
fn find_brick_in_abr(abr_idx: i32, pos_unit: vec3<f32>) -> i32 {
    let abr = abrs[u32(abr_idx)];
    var best_brick = -1;
    var best_level = 0u;
    for (var i = 0u; i < abr.brickCount; i += 1u) {
        let brick_idx = i32(abrBrickLists[abr.brickListOffset + i]);
        if (brick_contains(brick_idx, pos_unit)) {
            let level = metadata[u32(brick_idx)].level;
            // Branchless best-so-far update (finest level wins)
            let replace = best_brick < 0 || level > best_level;
            best_brick = select(best_brick, brick_idx, replace);
            best_level = select(best_level, level, replace);
        }
    }
    return best_brick;
}

// ------------------------------------------------------------------
// We currently do flat volume compositing, nearest-cell scalar lookup and
// raw transfer-function color, no gradient-based local shading and no smooth
// (basis) reconstruction filter like in Sec. 5.1 of the paper.
@compute @workgroup_size(16, 16, 1)
fn main(@builtin(global_invocation_id) global_id: vec3<u32>) {

    let pixel_coords = vec2<i32>(global_id.xy);
    let screen_dims = textureDimensions(renderTarget);

    if (pixel_coords.x >= i32(screen_dims.x) || pixel_coords.y >= i32(screen_dims.y)) {
        return;
    }

    let bg_color = params.bgColor;

    let ndc_x = (f32(pixel_coords.x) / f32(screen_dims.x)) * 2.0 - 1.0;
    let ndc_y = 1.0 - (f32(pixel_coords.y) / f32(screen_dims.y)) * 2.0;

    // Extract Camera Position in World Space (4th column of Column-Major invView)
    let ray_origin = camera.invView[3].xyz;

    let ndc_far = vec4<f32>(ndc_x, ndc_y, 1.0, 1.0);
    let p_eye = camera.invProj * ndc_far;
    let dir_eye = p_eye.xyz / p_eye.w;

    // Transform Direction to World Space (w = 0.0 ignores translation)
    let ray_direction = normalize((camera.invView * vec4<f32>(dir_eye, 0.0)).xyz);

    let num_bricks = arrayLength(&metadata);
    if (num_bricks == 0u) {
        textureStore(renderTarget, pixel_coords, vec4<f32>(bg_color, 1.0));
        return;
    }

    // 2. Global Domain Bounds & Ray Intersection
    let boxMin = vec3<f32>(params.bounds1.x, params.bounds1.z, params.bounds2.x);
    let boxMax = vec3<f32>(params.bounds1.y, params.bounds1.w, params.bounds2.y);
    let boxExtent = max(boxMax - boxMin, vec3<f32>(1e-5));

    let hit = intersectAABB(ray_origin, ray_direction, boxMin, boxMax);

    var accum_color = vec4<f32>(0.0);

    if (hit.x < hit.y && hit.y > 0.0) {
        let box_diag = length(boxExtent);

        let t_in = max(hit.x, 0.0) + 1e-4 * box_diag;
        let t_out = hit.y;

        let range_min = params.scalarRange[0];
        let range_max = params.scalarRange[1];
        let range_span = max(range_max - range_min, 1e-5);
        let table_width = f32(textureDimensions(colorTable).x);

        // Space skipping: leap through empty space with a large step
        let empty_step = box_diag / 50.0;

        // Sec. 4.2: per-ray random offset rho in [0,1)
        let rho = hash_rho(pixel_coords);

        // ABR cache: avoid BVH re-traversal when consecutive samples fall
        // in the same region.
        var current_abr: i32 = -1;
        var prev_abr: i32 = -2;

        var t_current = t_in;

        // Front-to-Back Volume Ray Marching (capped: a degenerate region with
        // ~zero cell width would otherwise stall the GPU)
        let max_steps = 4096u;
        var step_count = 0u;
        while (t_current < t_out && step_count < max_steps) {
            step_count += 1u;

            // Resolve the ABR at the current position (cache + BVH)
            let pos_world = ray_origin + ray_direction * t_current;
            let pos_unit = (pos_world - boxMin) / boxExtent;
            // Branchless cache validation: select() instead of an if
            let in_cache = current_abr >= 0 && abr_contains(current_abr, pos_unit);
            current_abr = select(-1, current_abr, in_cache);
            // BVH traversal only on cache miss
            if (current_abr < 0) {
                current_abr = sample_abr_leaf(pos_unit);
            }

            // Sec. 4.2: base sampling step s1 = two samples per the region's
            // finest cell; dt is the step actually taken. Empty space and
            // fully transparent regions (Sec. 4.1, maxOpacity == 0) leap.
            var dt = empty_step;
            if (current_abr >= 0 && abrs[u32(current_abr)].maxOpacity > 0.0) {
                // Sec. 4.2: base step s1 divided by the user-provided rate
                // (samplingRate > 1 => more samples per cell => finer)
                let s1 = abr_base_step_s1(current_abr, box_diag) / max(params.samplingRate, 1e-3);
                dt = max(s1, 1e-6 * box_diag);
                // New region: first sample t0 = dt*(rho + k), i.e. shift the
                // phase by rho*dt within the region's own sampling grid
                if (current_abr != prev_abr) {
                    t_current += rho * dt;
                }
            }
            prev_abr = current_abr;

            // Sec. 4.2 (Fig. 5): sample positions are delimiters of intervals
            // Ti = [t_i, t_{i+1}]; sample each interval at its midpoint,
            // weighted by its length s = |Ti|.
            let t_next = min(t_current + dt, t_out);
            let s = t_next - t_current;
            let t_mid = t_current + 0.5 * s;
            let pos_mid = ray_origin + ray_direction * t_mid;
            let pos_mid_unit = (pos_mid - boxMin) / boxExtent;

            // ABR containing the interval midpoint (branchless cache check)
            var mid_abr = current_abr;
            let mid_abr_in_cache = mid_abr >= 0 && abr_contains(mid_abr, pos_mid_unit);
            mid_abr = select(-1, mid_abr, mid_abr_in_cache);
            if (mid_abr < 0) {
                mid_abr = sample_abr_leaf(pos_mid_unit);
            }

            // Sec. 4.1: skip fully transparent regions; find the brick
            // influencing the midpoint within the ABR's brick list
            if (mid_abr >= 0 && abrs[u32(mid_abr)].maxOpacity > 0.0) {
                let mid_brick = find_brick_in_abr(mid_abr, pos_mid_unit);

                if (mid_brick >= 0 &&
                    (params.interfaceEnabled < 0.5 || is_point_in_material(mid_brick, pos_mid_unit))) {
                    let real_scalar = sample_brick_scalar(mid_brick, pos_mid_unit);

                    // Blanked (refined-away) cells store a sentinel below the
                    // valid scalar range; never shade them.
                    if (real_scalar < range_min) {
                        t_current = t_next;
                        continue;
                    }

                    // Normalize scalar value across transfer function range
                    let normalized_scalar = clamp((real_scalar - range_min) / range_span, 0.0, 1.0);
                    let tex_x = i32(normalized_scalar * (table_width - 1.0));
                    let color_sample = textureLoad(colorTable, vec2<i32>(tex_x, 0), 0);

                    // Sec. 4.3: opacity correction a' = 1 - (1-a)^(s/s1)
                    let s1_mid = max(abr_base_step_s1(mid_abr, box_diag), 1e-6 * box_diag);
                    let alpha = 1.0 - pow(max(1.0 - color_sample.a, 0.0), s / s1_mid);
                    let weight = (1.0 - accum_color.a) * alpha;

                    accum_color = vec4<f32>(
                        accum_color.rgb + weight * color_sample.rgb,
                        accum_color.a + weight
                    );

                    // Early Ray Termination
                    if (accum_color.a >= 0.98) {
                        break;
                    }
                }
            }

            t_current = t_next;
        }
    }

    // Final Compositing over Background
    let final_rgb = accum_color.rgb + bg_color * (1.0 - accum_color.a);
    textureStore(renderTarget, pixel_coords, vec4<f32>(final_rgb, 1.0));
}
