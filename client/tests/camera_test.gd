extends SceneTree

const App = preload("res://main.tscn")
var failures = 0


func _initialize() -> void:
	call_deferred("run")


func check(value: bool, label: String) -> void:
	if not value:
		failures += 1
		push_error(label)


func projected(app, point: Vector3) -> Vector2:
	return app.camera.unproject_position(point) * app.size / Vector2(app.viewport.size)


func run() -> void:
	var app = App.instantiate()
	root.add_child(app)
	app.set_process(false)
	app.render_scale = 0.65
	app._resize_view()
	app.target = Vector3(10, 2, -3)
	app._process(0)
	var eye: Camera3D = app.camera
	var sun: DirectionalLight3D = app.world.sun
	var pose = eye.transform
	var near = eye.near
	var shadow_range = sun.directional_shadow_max_distance
	app.distance = 110
	app.target = pose.origin - pose.basis.z * app.distance
	app._process(0)
	check(eye.transform.is_equal_approx(pose), "both orbit centers produce the same viewpoint")
	check(
		(
			is_equal_approx(near, eye.near)
			and is_equal_approx(shadow_range, sun.directional_shadow_max_distance)
		),
		"clipping and shadow range match at the same viewpoint with different orbit centers"
	)

	app.target = Vector3.ZERO
	app.distance = 28
	app._process(0)
	var pointer: Vector2 = app.size * Vector2(0.75, 0.35)
	var world_point = eye.project_position(pointer * Vector2(app.viewport.size) / app.size, 28)
	app._zoom_by(0.6, pointer)
	app._process(0)
	check(projected(app, world_point).distance_to(pointer) < 0.1, "wheel zoom anchors the pointer")
	var drag = Vector2(53, -28)
	var old_pivot: Vector3 = app.target
	app._pan_by(drag)
	app._process(0)
	check(
		projected(app, old_pivot).distance_to(app.size * 0.5 + drag) < 0.1,
		"drag pans by the pointer movement at the orbit center"
	)

	var pinch_anchor: Vector2 = app.size * Vector2(0.38, 0.62)
	var pinch_point = eye.project_position(
		pinch_anchor * Vector2(app.viewport.size) / app.size, app.distance
	)
	app._pan_by(drag)
	app._zoom_by(0.8, pinch_anchor + drag)
	app._process(0)
	check(
		projected(app, pinch_point).distance_to(pinch_anchor + drag) < 0.1,
		"pinching while panning keeps the same point under the moving midpoint"
	)
	check(not app._focus_marker.visible, "the connection screen hides the focus marker")
	app._entry.hide()
	app.protocol.entities["o:1.1"] = {"position": Vector3.ZERO}
	app._process(0)
	check(
		(
			app._focus_marker.visible
			and app._focus_marker.position.distance_to(projected(app, app.target)) < 0.1
			and app._focus_marker._range.text == "13 m"
		),
		"the focus marker is positioned over the orbit center"
	)
	app.free()
	print("Orbit camera fixture: %d failures" % failures)
	quit(0 if failures == 0 else 1)
