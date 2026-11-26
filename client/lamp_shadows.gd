extends RefCounted


static func fixture_layers(view, casting: Array) -> Dictionary:
	# Each shadowed diffuser gets its own shadow layer. Its frame is visible to
	# the sun and other lamps, without projecting a point-source cage silhouette.
	var layers := {}
	for handle in casting:
		var draw = view.draws[handle]
		if draw.light is SpotLight3D:
			continue
		if not draw.binding.get("render", []).any(func(r): return r.property == "emission"):
			continue
		var parent = view.metadata.get(handle, {}).get("parent")
		var layer: int = 2 << casting.find(handle)
		if parent and view.draws.has(parent):
			var housing: AABB = view.display_bounds(parent)
			var lens: AABB = view.display_bounds(handle)
			# A lamp mounted on a building must still cast the building’s shadow.
			var lateral := maxf(housing.size.x, housing.size.z)
			if (
				lateral <= 3.0 * lens.size.length()
				and (view.transforms[parent] * housing).intersects(view.transforms[handle] * lens)
			):
				layer = layers.get(parent, layer)
				layers[parent] = layer
		layers[handle] = layer
	return layers
