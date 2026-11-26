shader_type sky;

#include "res://surfaces/noise.gdshaderinc"

uniform float daylight;
uniform float sun_transmission;
uniform vec3 horizon_linear;
const float SKY_TURBIDITY = 2.0;

// Preetham, Shirley and Smits (1999), clear-sky Perez distributions.
// The channels are x, y and Y. Normalize the zenith luminance for this exposure.
vec3 perez(float zenith_cos, float sun_angle, float sun_cos) {
	const float turbidity = SKY_TURBIDITY;
	vec3 a = vec3(-0.0193, -0.0167, 0.1787) * turbidity + vec3(-0.2592, -0.2608, -1.4630);
	vec3 b = vec3(-0.0665, -0.0950, -0.3554) * turbidity + vec3(0.0008, 0.0092, 0.4275);
	vec3 c = vec3(-0.0004, -0.0079, -0.0227) * turbidity + vec3(0.2125, 0.2102, 5.3251);
	vec3 d = vec3(-0.0641, -0.0441, 0.1206) * turbidity + vec3(-0.8989, -1.6537, -2.5771);
	vec3 e = vec3(-0.0033, -0.0109, -0.0670) * turbidity + vec3(0.0452, 0.0529, 0.3703);
	return (1.0 + a * exp(b / max(zenith_cos, 0.001)))
		* (1.0 + c * exp(d * sun_angle) + e * sun_cos * sun_cos);
}

vec3 clear_sky(float elevation, float sun_elevation, float alignment) {
	const float turbidity = SKY_TURBIDITY;
	float theta = acos(sun_elevation);
	vec4 powers = vec4(theta * theta * theta, theta * theta, theta, 1.0);
	vec2 zenith = vec2(
		dot(powers, vec4(0.00165, -0.00374, 0.00208, 0.0) * turbidity * turbidity
			+ vec4(-0.02902, 0.06377, -0.03202, 0.00394) * turbidity
			+ vec4(0.11693, -0.21196, 0.06052, 0.25885)),
		dot(powers, vec4(0.00275, -0.00610, 0.00316, 0.0) * turbidity * turbidity
			+ vec4(-0.04214, 0.08970, -0.04153, 0.00515) * turbidity
			+ vec4(0.15346, -0.26756, 0.06669, 0.26688))
	);
	vec3 xyY = vec3(zenith, 0.17) * perez(elevation, acos(alignment), alignment)
		/ perez(1.0, theta, sun_elevation);
	vec3 xyz = vec3(xyY.x, xyY.y, 1.0 - xyY.x - xyY.y) * xyY.z / max(xyY.y, 0.001);
	vec3 rgb = vec3(
		dot(xyz, vec3(3.2406, -1.5372, -0.4986)),
		dot(xyz, vec3(-0.9689, 1.8758, 0.0415)),
		dot(xyz, vec3(0.0557, -0.2040, 1.0570))
	);
	return max(rgb, vec3(0.0));
}

float cloud_field(vec2 p) {
	mat2 octave = mat2(vec2(1.74, 1.13), vec2(-1.13, 1.74));
	float density = 0.55 * value_noise(p);
	p = octave * p + vec2(13.0, 7.0);
	density += 0.27 * value_noise(p);
	p = octave * p + vec2(4.0, 11.0);
	density += 0.12 * value_noise(p);
	p = octave * p;
	return density + 0.06 * value_noise(p);
}

void sky() {
	float elevation = max(EYEDIR.y, 0.0);
	vec3 night = vec3(0.002, 0.0044, 0.0055);
	vec3 sun_direction = LIGHT0_ENABLED ? LIGHT0_DIRECTION : vec3(0.0, 1.0, 0.0);
	float alignment = clamp(dot(EYEDIR, sun_direction), -1.0, 1.0);
	vec3 sky_color = horizon_linear;
	if (elevation > 0.0) {
		vec3 sky_day = clear_sky(elevation, clamp(sun_direction.y, 0.0, 1.0), alignment);
		vec3 clear_air = mix(vec3(0.55, 0.9, 1.24), vec3(1.0), smoothstep(0.94, 1.0, alignment));
		sky_day *= clear_air;
		// Match the horizon haze to the color used by distance fog.
		sky_color = mix(sky_color, mix(night, sky_day, daylight), smoothstep(0.0, 0.12, elevation));
	}
	if (LIGHT0_ENABLED) {
		float angle = length(EYEDIR - sun_direction);
		float edge = max(fwidth(angle), 0.0002);
		float disc = 1.0 - smoothstep(0.00465 - edge, 0.00465 + edge, angle);
		sky_color += daylight * sun_transmission * LIGHT0_COLOR * vec3(3.7, 3.25, 2.56) * disc;
	}

	if (EYEDIR.y > 0.012) {
		// Project onto a high cloud layer, then soften distant clouds into the haze.
		vec2 p = 1.2 * EYEDIR.xz / (elevation + 0.12) + vec2(8.5, -4.0);
		float density = max(0.0, cloud_field(p) - 0.52);
		float toward_sun = max(0.0, cloud_field(p + sun_direction.xz * 0.22) - 0.52);
		// Single scattering through a thin layer, using Beer–Lambert transmittance
		// and a forward Henyey–Greenstein lobe, as in Hillaire's SIGGRAPH 2016 notes.
		float transmittance = exp(-5.0 * density / (elevation + 0.20));
		float sunlight = exp(-3.0 * toward_sun / (max(sun_direction.y, 0.0) + 0.15));
		float forward = 0.125 / pow(1.25 - alignment, 1.5);
		vec3 cloud_day = vec3(0.50, 0.56, 0.63)
			+ sunlight * (0.66 + 0.24 * forward) * vec3(1.0, 0.98, 0.94);
		float opacity = (1.0 - transmittance) * smoothstep(0.012, 0.15, elevation);
		sky_color = mix(sky_color, mix(night, cloud_day, daylight), opacity);
	}

	// The Compatibility sky pass takes sRGB before it runs linear tonemapping.
	COLOR = mix(12.92 * sky_color, 1.055 * pow(sky_color, vec3(1.0 / 2.4)) - 0.055,
		step(vec3(0.0031308), sky_color));
}
