uniform vec4 base_color : source_color = vec4(1.0);
uniform float surface_roughness = 0.7;
uniform float surface_metallic = 0.0;
uniform sampler2D surface_albedo : source_color, filter_linear_mipmap_anisotropic, repeat_enable;
uniform bool textured = false;
uniform float texture_m = 1.0;
uniform float texture_strength = 1.0;
uniform bool texture_tint = false;
uniform float relief_m = 0.0;
uniform bool terrain_surface = false;
uniform bool stochastic_surface = false;
uniform bool world_surface = false;
uniform bool instanced = true;
uniform vec4 object_tint : source_color = vec4(1.0);
uniform vec4 object_data = vec4(0.0);
uniform sampler2D shadow_blue_noise : filter_nearest;
varying vec4 instance_tint;
varying vec4 instance_data;
varying vec3 surface_position;
varying vec3 surface_normal;
#include "res://surfaces/terrain.gdshaderinc"
#include "res://surfaces/ripples.gdshaderinc"
#ifdef HORIZON_LIGHTING
uniform sampler2D repeating_lights : filter_nearest, repeat_disable;
uniform int light_rows = 0;
// Only background copies use this sum. Physical lamps illuminate the actual street.
vec3 repeated_irradiance(vec3 point, vec3 normal) {
 vec3 sum = vec3(0.0);
 for (int row = 0; row < light_rows; row++) {
  vec4 origin = texelFetch(repeating_lights, ivec2(0, row), 0);
  vec4 stride = texelFetch(repeating_lights, ivec2(1, row), 0);
  vec3 color = texelFetch(repeating_lights, ivec2(2, row), 0).rgb;
  vec4 beam = texelFetch(repeating_lights, ivec2(3, row), 0);
  float center = round(dot(point - origin.xyz, stride.xyz) / dot(stride.xyz, stride.xyz));
  // Bound per-fragment work for very closely spaced decorative lights.
  int span = int(min(ceil(stride.w / length(stride.xyz)), 8.0));
  for (int i = -span; i <= span; i++) {
   vec3 ray = origin.xyz + (center + float(i)) * stride.xyz - point;
   float d2 = max(dot(ray, ray), 0.01);
   vec3 direction = ray * inversesqrt(d2);
   float relative = d2 / (stride.w * stride.w);
   float fade = max(1.0 - relative * relative, 0.0);
   float cone = beam.w < 0.0 ? 1.0 : clamp((dot(beam.xyz, -direction) - beam.w) / (1.0 - beam.w), 0.0, 1.0);
   sum += color * origin.w * fade * fade * cone * max(dot(normal, direction), 0.0) / d2;
  }
 }
 return sum;
}
#endif
void vertex(){
 instance_tint = COLOR;
 instance_data = INSTANCE_CUSTOM;
 surface_position = (terrain_surface || world_surface)
  ? (MODEL_MATRIX * vec4(VERTEX, 1.0)).xyz : VERTEX;
 surface_normal = world_surface ? normalize(MODEL_NORMAL_MATRIX * NORMAL) : NORMAL;
}
void fragment(){
 vec4 tint = instanced ? instance_tint : object_tint;
 vec4 state = instanced ? instance_data : object_data;
 ALBEDO = base_color.rgb * tint.rgb;
 vec3 texel = vec3(0.0);
 if (textured) {
  if (terrain_surface) {
   vec2 slope;
   texel = terrain_texel(surface_albedo, surface_position.xz, texture_m, slope);
   vec3 ground_normal = normalize(vec3(slope.x, 1.0, slope.y));
   NORMAL = normalize((VIEW_MATRIX * vec4(ground_normal, 0.0)).xyz);
   SPECULAR = 0.18;
  } else {
   vec3 weights = pow(abs(normalize(surface_normal)), vec3(4.0));
   weights /= max(weights.x + weights.y + weights.z, 0.0001);
   vec3 p = surface_position / texture_m;
   if (stochastic_surface) {
    texel = natural_texel(surface_albedo, p.yz) * weights.x
          + natural_texel(surface_albedo, p.xz) * weights.y
          + natural_texel(surface_albedo, p.xy) * weights.z;
   } else {
    texel = texture(surface_albedo, p.yz).rgb * weights.x
          + texture(surface_albedo, p.xz).rgb * weights.y
          + texture(surface_albedo, p.xy).rgb * weights.z;
   }
  }
  vec3 finish = texture_tint ? ALBEDO * texel * 2.0 : texel * tint.rgb;
  ALBEDO = mix(ALBEDO, finish, texture_strength);
 }
 if (textured && relief_m > 0.0) {
  float height = dot(texel, vec3(0.333333));
  vec3 dx = dFdx(VERTEX), dy = dFdy(VERTEX);
  vec3 r1 = cross(dy, NORMAL), r2 = cross(NORMAL, dx);
  float determinant = dot(dx, r1);
  vec3 gradient = (dFdx(height) * r1 + dFdy(height) * r2) / max(abs(determinant), 0.000001);
  NORMAL = normalize(NORMAL - sign(determinant) * relief_m * gradient);
 }
 if (ripple_m > 0.0) {
  vec3 world_p = (INV_VIEW_MATRIX * vec4(VERTEX, 1.0)).xyz;
  vec2 slope = water_gradient(world_p.xz, TIME);
  vec3 world_n = normalize((INV_VIEW_MATRIX * vec4(NORMAL, 0.0)).xyz);
  float upward = smoothstep(0.65, 0.95, world_n.y);
  NORMAL = normalize(NORMAL - (VIEW_MATRIX * vec4(slope.x, 0.0, slope.y, 0.0)).xyz * upward);
  float fresnel = pow(1.0 - max(dot(NORMAL, VIEW), 0.0), 3.0);
  ALBEDO = mix(ALBEDO * (1.0 + upward * (slope.x - slope.y) * 0.52),
               vec3(0.31, 0.48, 0.55), 0.53 * fresnel * upward);
 }
 ROUGHNESS = surface_roughness;
 METALLIC = surface_metallic;
 // A hemisphere gives ambient light shape without inventing a gameplay light.
 // The replicated zone illuminance still sets its strength; authored emission
 // stays separate so a glowing object does not darken on its underside.
 vec3 world_normal = normalize((INV_VIEW_MATRIX * vec4(NORMAL, 0.0)).xyz);
 float hemisphere = mix(0.42, 1.0, world_normal.y * 0.5 + 0.5);
 float glow = state.r;
 // Compatibility converts EMISSION from sRGB after this shader. Scale the
 // daylight contribution in linear light so night shadows retain their detail.
 float ambient = OUTPUT_IS_SRGB ? pow(state.a, 1.0 / 2.2) : state.a;
 vec3 sky_fill = vec3(0.88, 0.96, 1.06) * (ambient * hemisphere * 0.53);
 EMISSION = ALBEDO * (sky_fill + glow);
#ifdef HORIZON_LIGHTING
 vec3 illumination = repeated_irradiance((INV_VIEW_MATRIX * vec4(VERTEX, 1.0)).xyz, world_normal);
 EMISSION += ALBEDO * (OUTPUT_IS_SRGB ? pow(illumination / PI, vec3(1.0 / 2.2)) : illumination / PI);
#endif
 RADIANCE = vec4(vec3(0.0), 1.0 - state.a);
#ifdef SURFACE_TRANSPARENT
 ALPHA = base_color.a * tint.a;
 if (IN_SHADOW_PASS) {
  // A depth cubemap cannot represent partial transmission. A mostly clear
  // pane should transmit a local lamp instead of projecting opaque stipple
  // across the room. The parallel sunlight pass retains filtered coverage.
  if (PROJECTION_MATRIX[3][3] == 0.0 && ALPHA <= 0.25) {
   discard;
  }
  // Sample the caster's opacity at each shadow-map texel.
  // Offset each caster's pattern so overlapping layers can attenuate together.
  ivec2 offset = ivec2(64.0 * cell_random(NODE_POSITION_WORLD.xz + NODE_POSITION_WORLD.y));
  ivec2 texel = (ivec2(FRAGCOORD.xy) + offset) & ivec2(63);
  float threshold = texelFetch(shadow_blue_noise, texel, 0).r;
  if (ALPHA <= threshold) {
   discard;
  }
  ALPHA = 1.0;
 }

#endif
}
