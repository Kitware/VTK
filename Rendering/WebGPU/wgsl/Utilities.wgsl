//--------------------------------------------------------------------------------------
// Standard Geometric Functions
//--------------------------------------------------------------------------------------

// Normalize a vector whose squared length may not fit in a f32, such as an edge of a triangle
// with coordinates of 1e20. Dividing by its largest component first keeps the length near 1.
fn normalizeScaled(v: vec3<f32>) -> vec3<f32>
{
  let largest = max(abs(v.x), max(abs(v.y), abs(v.z)));
  if (largest == 0.0)
  {
    return v;
  }
  return normalize(v / largest);
}

// Compute the triangle face normal from 3 points
fn computeFaceNormal(pA: vec3<f32>, pB: vec3<f32>, pC: vec3<f32>) -> vec3<f32>
{
  return normalizeScaled(cross(normalizeScaled(pB - pA), normalizeScaled(pC - pA)));
}

//--------------------------------------------------------------------------------------
// Standard Transform Functions
//--------------------------------------------------------------------------------------

// From window pixel pos to projection frame at the specified z (view frame).
fn projToWindow(pos: vec4<f32>, viewport: vec4<f32>) -> vec2<f32>
{
  return viewport.zw * 0.5 * pos.xy / pos.w;
}
