extends Node3D
## World-space survey axes. The renderer uses Y-up; labels use the world's Z-up coordinates.

const Protocol = preload("res://protocol.gd")
var saved_target = Vector3.ZERO
var saved_distance = 28.0
var saved_yaw = 0.0
var saved_pitch = 0.0


func _ready() -> void:
	visible = false
	var material = StandardMaterial3D.new()
	material.shading_mode = BaseMaterial3D.SHADING_MODE_UNSHADED
	material.vertex_color_use_as_albedo = true
	material.no_depth_test = true
	var mesh = ImmediateMesh.new()
	mesh.surface_begin(Mesh.PRIMITIVE_LINES)
	for axis in 2:
		var color = Color(1, 0.55, 0.3) if axis == 0 else Color(0.4, 0.8, 1)
		mesh.surface_set_color(color)
		var direction = Vector3.RIGHT if axis == 0 else Vector3.FORWARD
		mesh.surface_add_vertex(direction * -1000 + Vector3.UP * 0.1)
		mesh.surface_add_vertex(direction * 1000 + Vector3.UP * 0.1)
		for tick in range(-200, 201, 10):
			var cross_axis = Vector3.FORWARD if axis == 0 else Vector3.RIGHT
			mesh.surface_add_vertex(direction * tick - cross_axis + Vector3.UP * 0.1)
			mesh.surface_add_vertex(direction * tick + cross_axis + Vector3.UP * 0.1)
			if tick != 0 and tick % 50 == 0:
				_label(("X " if axis == 0 else "Y ") + str(tick), direction * tick, color)
	mesh.surface_end()
	var lines = MeshInstance3D.new()
	lines.mesh = mesh
	lines.material_override = material
	add_child(lines)
	_label("ORIGIN (0, 0)\n+X along Street · +Y north", Vector3.ZERO, Color.WHITE)


func _label(text: String, at: Vector3, color: Color) -> void:
	var label = Label3D.new()
	label.text = text
	label.position = at + Vector3.UP * 0.5
	label.billboard = BaseMaterial3D.BILLBOARD_ENABLED
	label.no_depth_test = true
	label.fixed_size = false
	label.pixel_size = 0.12
	label.font_size = 24
	label.outline_size = 5
	label.modulate = color
	add_child(label)


func coordinates(camera: Camera3D, pointer: Vector2) -> String:
	var origin = camera.project_ray_origin(pointer)
	var direction = camera.project_ray_normal(pointer)
	if direction.y >= -0.0001:
		return "SURVEY  ·  Point at the ground to read coordinates"
	var point = Protocol.to_server(origin - direction * origin.y / direction.y)
	return "SURVEY  ·  X %.1f m   Y %.1f m  ·  10 m ticks" % [point.x, point.y]
