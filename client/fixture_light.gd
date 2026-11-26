extends RefCounted

const Protocol = preload("res://protocol.gd")


static func create(bindings: Dictionary, bounds: AABB, loaded: bool) -> Light3D:
	var binding: Dictionary = bindings.light
	var values = binding.get("site", [0, 0, 0])
	var site := Protocol.to_view(Vector3(values[0], values[1], values[2]))
	var emits: bool = bindings.get("render", []).any(func(r): return r.property == "emission")
	var normal := Vector3.ZERO
	if loaded and emits:
		# A site on or just outside a flat opal face radiates into that hemisphere.
		# A site on a globe radiates in every direction.
		var size := bounds.size
		var axis := size.min_axis_index()
		var delta := site - bounds.get_center()
		var on_face := (
			absf(delta[axis]) >= size[axis] * 0.5
			or is_equal_approx(absf(delta[axis]), size[axis] * 0.5)
		)
		if size[axis] < size[size.max_axis_index()] * 0.24 and on_face:
			normal[axis] = signf(delta[axis])
	var lamp: Light3D
	if normal != Vector3.ZERO:
		var spot := SpotLight3D.new()
		spot.spot_angle = 80
		spot.spot_angle_attenuation = 1
		var up := Vector3.FORWARD if absf(normal.y) > 0.9 else Vector3.UP
		lamp = spot
		lamp.set_meta("mount", Transform3D(Basis.looking_at(normal, up), site))
	else:
		lamp = OmniLight3D.new()
		lamp.set_meta("mount", Transform3D(Basis.IDENTITY, site))
	lamp.set_param(Light3D.PARAM_RANGE, float(binding.get("range", 12)))
	lamp.set_param(Light3D.PARAM_ATTENUATION, 2.0)
	lamp.light_size = float(binding.get("source_radius_m", 0.05))
	return lamp
