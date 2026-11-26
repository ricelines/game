#include "res://surfaces/noise.gdshaderinc"

// A terrain surface's optional tangent-space normal map and the second image its patches show.
uniform sampler2D patch_albedo : source_color, filter_linear_mipmap_anisotropic, repeat_enable;
uniform sampler2D normal_map : filter_linear_mipmap_anisotropic, repeat_enable;
uniform bool has_normal_map = false;
uniform bool has_patches = false;

struct TerrainSample {
	vec3 color;
	vec2 slope;
	vec2 uv;
	vec2 dx;
	vec2 dy;
};

TerrainSample terrain_sample(sampler2D albedo, vec2 uv, vec2 dx, vec2 dy, vec2 cell) {
	vec2 random = cell_random(cell);
	float angle = random.x * TAU;
	float scale = mix(0.82, 1.22, random.y);
	vec2 direction = scale * vec2(cos(angle), sin(angle));
	mat2 rotation_scale = mat2(direction, vec2(-direction.y, direction.x));
	vec2 centre = vec2(cell.x + 0.5 * cell.y, 0.8660254 * cell.y);
	vec2 sample_uv = rotation_scale * (uv - centre) + random;
	vec2 sample_dx = rotation_scale * dx;
	vec2 sample_dy = rotation_scale * dy;
	vec3 normal = has_normal_map
		? textureGrad(normal_map, sample_uv, sample_dx, sample_dy).rgb * 2.0 - 1.0
		: vec3(0.0, 0.0, 1.0);
	TerrainSample patch;
	patch.color = textureGrad(albedo, sample_uv, sample_dx, sample_dy).rgb;
	// OpenGL normal Y points opposite increasing texture V, which maps to world Z.
	patch.slope = transpose(rotation_scale) * vec2(normal.x, -normal.y) / max(normal.z, 0.2);
	patch.uv = sample_uv;
	patch.dx = sample_dx;
	patch.dy = sample_dy;
	return patch;
}

vec3 patch_texel(TerrainSample patch) {
	return textureGrad(patch_albedo, patch.uv * 0.7, patch.dx * 0.7, patch.dy * 0.7).rgb;
}

vec3 terrain_texel(sampler2D albedo, vec2 metres, float tile_m, out vec2 slope) {
	// Mikkelsen (2022), Practical Real-Time Hex-Tiling, equations 1 and 3–5.
	vec2 uv = metres / tile_m;
	vec2 dx = dFdx(uv), dy = dFdy(uv);
	vec2 grid = vec2(uv.x - uv.y * 0.57735, uv.y * 1.15470);
	vec2 cell = floor(grid);
	vec2 f = fract(grid);
	float diagonal = 1.0 - f.x - f.y;
	float upper = step(0.0, -diagonal);
	vec3 weights = vec3(abs(diagonal), mix(f.x, 1.0 - f.y, upper), mix(f.y, 1.0 - f.x, upper));
	weights = pow(max(weights, vec3(0.0)), vec3(7.0));

	TerrainSample a = terrain_sample(albedo, uv, dx, dy, cell + upper);
	TerrainSample b = terrain_sample(albedo, uv, dx, dy, cell + vec2(1, 0));
	TerrainSample c = terrain_sample(albedo, uv, dx, dy, cell + vec2(0, 1));
	vec3 luminance = vec3(0.299, 0.587, 0.114);
	vec3 color_weights = weights * mix(vec3(0.4), vec3(1.0), vec3(
		dot(a.color, luminance), dot(b.color, luminance), dot(c.color, luminance)
	));
	color_weights /= dot(color_weights, vec3(1.0));
	// Perlin's contrast curve with r = 0.75, corresponding to a quadratic.
	vec3 doubled = 2.0 * min(color_weights, 1.0 - color_weights);
	vec3 shoulder = 0.5 * doubled * doubled;
	color_weights = mix(shoulder, 1.0 - shoulder, step(vec3(0.5), color_weights));
	color_weights /= dot(color_weights, vec3(1.0));

	vec3 slope_squared = vec3(dot(a.slope, a.slope), dot(b.slope, b.slope), dot(c.slope, c.slope));
	vec3 slope_weights = weights * (0.4 + 0.6 * sqrt(slope_squared / (1.0 + slope_squared)));
	slope_weights /= dot(slope_weights, vec3(1.0));

	float cover = 0.78 * value_noise(metres / 8.0 + vec2(7.0, 29.0))
		+ 0.22 * value_noise(metres / 2.0 - 19.0);
	float patch_amount = has_patches ? 0.72 * (1.0 - smoothstep(0.12, 0.25, cover)) : 0.0;
	slope = (1.0 - patch_amount) * (a.slope * slope_weights.x + b.slope * slope_weights.y + c.slope * slope_weights.z);
	vec3 dense = a.color * color_weights.x + b.color * color_weights.y + c.color * color_weights.z;
	float variation = value_noise(metres / 31.0 + vec2(25, 17));
	dense *= mix(vec3(0.78, 0.87, 0.86), vec3(0.98, 1.0, 0.93), variation);
	if (patch_amount > 0.0) {
		weights /= dot(weights, vec3(1.0));
		vec3 patches = patch_texel(a) * weights.x + patch_texel(b) * weights.y + patch_texel(c) * weights.z;
		dense = mix(dense, patches, patch_amount);
	}
	return dense;
}

// Natural architectural finishes use the same rotated hex patches, without
// terrain's vegetation tint or its world-up normal. Curved meshes keep their normals.
vec3 natural_texel(sampler2D albedo, vec2 uv) {
	vec2 grid = vec2(uv.x - uv.y * 0.57735, uv.y * 1.15470);
	vec2 cell = floor(grid), f = fract(grid);
	float diagonal = 1.0 - f.x - f.y;
	float upper = step(0.0, -diagonal);
	vec3 weights = vec3(abs(diagonal), mix(f.x, 1.0 - f.y, upper), mix(f.y, 1.0 - f.x, upper));
	weights = pow(max(weights, vec3(0.0)), vec3(7.0));
	weights /= dot(weights, vec3(1.0));
	vec2 dx = dFdx(uv), dy = dFdy(uv);
	TerrainSample a = terrain_sample(albedo, uv, dx, dy, cell + upper);
	TerrainSample b = terrain_sample(albedo, uv, dx, dy, cell + vec2(1, 0));
	TerrainSample c = terrain_sample(albedo, uv, dx, dy, cell + vec2(0, 1));
	return a.color * weights.x + b.color * weights.y + c.color * weights.z;
}
