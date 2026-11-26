extends RefCounted
## Repeated scenery uses the same light spacing and output as its physical source row.

const Protocol = preload("res://protocol.gd")
const LAYER = 1 << 12
var texture: ImageTexture
var count := 0
var _samples: Dictionary = {}


func update(lamps: Dictionary, draws: Dictionary, transforms: Dictionary) -> void:
	var rows := {}
	for handle in lamps:
		var draw = draws[handle]
		if not draw.binding.has("horizon"):
			continue
		var values: Array = draw.binding.horizon.repeat
		var step: Vector3 = (
			transforms[handle].basis * Protocol.to_view(Vector3(values[0], values[1], values[2]))
		)
		if step.length_squared() < 0.01:
			continue
		var lamp: Light3D = lamps[handle]
		var pos := lamp.position
		var phase := pos - step * floorf(pos.dot(step) / step.length_squared() + 0.00001)
		var key := str(phase.snapped(Vector3.ONE * 0.05)) + str(step.snapped(Vector3.ONE * 0.05))
		if rows.has(key):
			continue
		var axis := -lamp.basis.z
		var edge := cos(deg_to_rad(lamp.spot_angle)) if lamp is SpotLight3D else -1.0
		var color := lamp.light_color.srgb_to_linear()
		rows[key] = [
			Color(phase.x, phase.y, phase.z, lamp.light_energy),
			Color(step.x, step.y, step.z, lamp.get_param(Light3D.PARAM_RANGE)),
			color,
			Color(axis.x, axis.y, axis.z, edge)
		]
	if rows == _samples:
		return
	_samples = rows
	count = rows.size()
	if count == 0:
		return
	var data := Image.create_empty(4, count, false, Image.FORMAT_RGBAF)
	var y := 0
	for row in rows.values():
		for x in 4:
			data.set_pixel(x, y, row[x])
		y += 1
	if texture and texture.get_height() == count:
		texture.update(data)
	else:
		texture = ImageTexture.create_from_image(data)


func place(world, nodes: Dictionary) -> void:
	for key in world.horizon_groups:
		var group = world.groups[key]
		var values = group.horizon.repeat
		var local_step = Protocol.to_view(Vector3(values[0], values[1], values[2]))
		var source = group.handles[0]
		var anchor = world.transforms[source] * group.component
		var step = anchor.basis * local_step
		var spacing = step.length()
		if spacing < 0.1:
			continue
		var center = roundi(
			(world.camera_position - anchor.origin).dot(step) / step.length_squared()
		)
		var radius = ceili(world.horizon_distance / spacing) + 1
		var occupied = {}
		for handle in group.handles:
			var origin = (world.transforms[handle] * group.component).origin
			occupied[roundi((origin - anchor.origin).dot(step) / step.length_squared())] = true
		var poses: Array[Transform3D] = []
		for index in range(center - radius, center + radius + 1):
			if not occupied.has(index):
				poses.append(Transform3D(Basis.IDENTITY, local_step * (index - center)))
		if not nodes.has(key):
			var node = MultiMeshInstance3D.new()
			var multi = MultiMesh.new()
			multi.transform_format = MultiMesh.TRANSFORM_3D
			multi.use_colors = true
			multi.use_custom_data = true
			multi.mesh = group.multi.mesh
			node.multimesh = multi
			node.layers = LAYER
			node.material_override = group.node.material_override.duplicate()
			node.material_override.shader = preload("res://surfaces/horizon.gdshader")
			world.add_child(node)
			nodes[key] = node
		var mat: ShaderMaterial = nodes[key].material_override
		mat.set_shader_parameter("light_rows", count)
		mat.set_shader_parameter("repeating_lights", texture)
		var node_pose = anchor
		node_pose.origin += step * center
		nodes[key].transform = node_pose
		var visual = world._visual(source, group.name)
		var multi = nodes[key].multimesh
		multi.instance_count = poses.size()
		for index in poses.size():
			multi.set_instance_transform(index, poses[index])
			multi.set_instance_color(index, visual.tint)
			multi.set_instance_custom_data(index, Color(visual.emission, 0, 0, world.daylight()))
