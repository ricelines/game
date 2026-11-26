extends RefCounted
## Meter the neighbourhood of the camera's subject in the same units as the light bindings.

var subject := Vector3.INF
var local_lux := 0.0


func meter(lamps: Dictionary, draws: Dictionary, delta: float) -> bool:
	if not subject.is_finite():
		return false
	var lux := 0.0
	for handle in lamps:
		var lamp: Light3D = lamps[handle]
		var d2 := subject.distance_squared_to(lamp.position)
		var r2 := pow(lamp.get_param(Light3D.PARAM_RANGE), 2)
		if lamp.visible and d2 < r2:
			var fade := 1.0 - pow(d2 / r2, 2)
			# Average over a roughly table-sized patch. A focus point inside a
			# diffuser must not give an infinite meter reading.
			if lamp is SpotLight3D:
				var cosine := -lamp.basis.z.dot((subject - lamp.position).normalized())
				var edge := cos(deg_to_rad(lamp.spot_angle))
				fade *= sqrt(clampf((cosine - edge) / (1.0 - edge), 0.0, 1.0))
			lux += draws[handle].get("candela", 0.0) * fade * fade / (d2 + 9.0)
	var adjusted := lerpf(local_lux, lux, 1.0 - exp(-2.5 * delta))
	if absf(adjusted - local_lux) <= 0.002 * maxf(1.0, local_lux):
		return false
	local_lux = adjusted
	return true


func multiplier(outdoor_lux: float, dark_reference: float) -> float:
	var daylight := maxf(0, outdoor_lux)
	var reference := lerpf(
		dark_reference + local_lux, 400.0, daylight / (daylight + dark_reference)
	)
	return 1.0 / (reference + daylight)
