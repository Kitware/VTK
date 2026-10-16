
struct SSAAOffsets {
  width: f32,
  height: f32,
}


@group(0) @binding(0) var texture: texture_2d<f32>;
@group(0) @binding(1) var ids: texture_2d<u32>;
@group(0) @binding(2) var depth: texture_depth_2d;
@group(0) @binding(3) var<uniform> offsets: SSAAOffsets;
@group(0) @binding(4) var textureSampler: sampler;

struct VertexOutput {
  @builtin(position) position: vec4f,
  @location(0) uv: vec2f,
}

struct FragmentOutput {
  @builtin(frag_depth) frag_depth: f32,
  @location(0) color: vec4<f32>,
  @location(1) id: vec4<u32>,
}

@vertex
fn vertexMain(@builtin(vertex_index) vertexIndex: u32) -> VertexOutput {
  var out: VertexOutput;

  // Generates a large triangle that fully covers the clip space (-1 to 1)
  // Vertex 0: (-1, -1), Vertex 1: (3, -1), Vertex 2: (-1, 3)
  let x = f32(i32(vertexIndex & 1u) << 2u) - 1.0;
  let y = f32(i32(vertexIndex & 2u) << 1u) - 1.0;

  out.position = vec4f(x, y, 0.0, 1.0);
  out.uv = vec2f(x * 0.5 + 0.5, 1.0 - (y * 0.5 + 0.5)); // Flips Y for standard UVs
  return out;
}

@fragment
fn fragmentMain(input : VertexOutput) -> FragmentOutput {

  var offset = vec2<f32>(offsets.width, offsets.height);
  var textureSize = vec2<f32>(textureDimensions(texture, 0));
  var uv = input.uv;

  var output : FragmentOutput;
  var fragmentColor : vec4<f32>;

  fragmentColor = textureSample(texture, textureSampler, uv) * 0.38026;

  fragmentColor += textureSample(texture, textureSampler, uv - offset) * 0.27667;
  fragmentColor += textureSample(texture, textureSampler, uv + offset) * 0.27667;

  fragmentColor += textureSample(texture, textureSampler, uv - 2.0*offset) * 0.08074;
  fragmentColor += textureSample(texture, textureSampler, uv + 2.0*offset) * 0.08074;

  fragmentColor += textureSample(texture, textureSampler, uv - 3.0*offset) * -0.02612;
  fragmentColor += textureSample(texture, textureSampler, uv + 3.0*offset) * -0.02612;

  fragmentColor += textureSample(texture, textureSampler, uv - 4.0*offset) * -0.02143;
  fragmentColor += textureSample(texture, textureSampler, uv + 4.0*offset) * -0.02143;

  output.color = fragmentColor;
  let coords = vec2<u32>(uv * vec2<f32>(textureSize));
  output.frag_depth = textureLoad(depth, coords, 0);
  output.id = textureLoad(ids, coords, 0);
  return output;
}
