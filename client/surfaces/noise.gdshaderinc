vec2 cell_random(vec2 cell) {
	vec3 p = fract(vec3(cell.xyx) * vec3(0.1031, 0.1030, 0.0973));
	p += dot(p, p.yzx + 33.33);
	return fract((p.xx + p.yz) * p.zy);
}

float value_noise(vec2 p) {
	vec2 cell = floor(p);
	vec2 f = fract(p);
	f *= f * (3.0 - 2.0 * f);
	return mix(
		mix(cell_random(cell).x, cell_random(cell + vec2(1, 0)).x, f.x),
		mix(cell_random(cell + vec2(0, 1)).x, cell_random(cell + vec2(1, 1)).x, f.x),
		f.y
	);
}
