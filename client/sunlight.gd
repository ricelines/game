extends DirectionalLight3D

const LINKE_TURBIDITY = 3.0


func illuminate(direction: Vector3, exposed_ambient: float) -> void:
	# Godot lights shine along local -Z.
	rotation = Vector3(-asin(clampf(direction.y, -1, 1)), atan2(direction.x, direction.z), 0)
	# Godot applies the surface angle when shading each receiver.
	light_energy = exposed_ambient * transmission() / clear_sky_irradiance(90.0).y


static func clear_sky_irradiance(elevation_degrees: float) -> Vector2:
	if elevation_degrees <= 0.0:
		return Vector2.ZERO
	# Sea-level Ineichen–Perez (2002) with Kasten–Young (1989) optical air mass.
	# Both outputs are fractions of the same extraterrestrial normal irradiance.
	var cosine_zenith = sin(deg_to_rad(elevation_degrees))
	var air_mass = 1.0 / (cosine_zenith + 0.50572 * pow(elevation_degrees + 6.07995, -1.6364))
	var global_per_cosine = 0.868 * exp(-0.0387 * LINKE_TURBIDITY * air_mass)
	var beam = 0.827 * exp(-0.09 * (LINKE_TURBIDITY - 1.0) * air_mass)
	var beam_limit = 1.0 - (0.1 - 0.2 * exp(-LINKE_TURBIDITY)) / 0.982
	var direct = minf(beam, global_per_cosine * beam_limit)
	return Vector2(direct, (global_per_cosine - direct) * cosine_zenith)


func transmission() -> float:
	var elevation_degrees = rad_to_deg(asin(clampf(basis.z.y, -1, 1)))
	return clear_sky_irradiance(elevation_degrees).x


func update_sky(environment: Environment, daylight: float) -> void:
	var sky_material: ShaderMaterial = environment.sky.sky_material
	var horizon = Color(0.026, 0.055, 0.065).lerp(Color(0.60, 0.74, 0.87), daylight)
	var linear = horizon.srgb_to_linear()
	sky_material.set_shader_parameter("daylight", daylight)
	sky_material.set_shader_parameter("sun_transmission", transmission())
	sky_material.set_shader_parameter("horizon_linear", Vector3(linear.r, linear.g, linear.b))
	environment.fog_light_color = horizon


func fit_camera(camera: Camera3D) -> void:
	var ground_depth = maxf(camera.position.y, 0.0) / maxf(camera.basis.z.y, 0.2)
	camera.near = clampf(ground_depth * 0.01, 0.08, 2.5)
	var shadow_range = clampf(ground_depth * 1.6 + 45.0, 80.0, 320.0)
	if not is_equal_approx(shadow_range, directional_shadow_max_distance):
		directional_shadow_max_distance = shadow_range
