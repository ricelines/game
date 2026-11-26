extends RefCounted
## Optional browser diagnostics: measured controls, with no alternate input path.


static func rect(control: Control) -> Array:
	var bounds = control.get_global_rect()
	return [bounds.position.x, bounds.position.y, bounds.size.x, bounds.size.y]


static func controls(roots: Array) -> Array:
	var rows = []
	for root in roots:
		_collect(root, rows)
	return rows


static func _collect(node: Node, rows: Array) -> void:
	if node is Control and not node.is_visible_in_tree():
		return
	if node is Button or node is LineEdit:
		rows.append(
			{
				"kind": "button" if node is Button else "input",
				"text": node.text if node is Button else node.placeholder_text,
				"rect": rect(node)
			}
		)
	for child in node.get_children():
		_collect(child, rows)


## Where the centre of each object's box appears on the canvas, for browser checks
## that click the world through the ordinary input path.
static func object_points(
	world, camera: Camera3D, size: Vector2, viewport_size: Vector2, name_for: Callable
) -> Array:
	var rows = []
	var scale = size / viewport_size
	for handle in world.transforms:
		var point = world.transforms[handle] * world.display_bounds(handle).get_center()
		if camera.is_position_behind(point):
			continue
		var at = camera.unproject_position(point) * scale
		if Rect2(Vector2.ZERO, size).has_point(at):
			rows.append({"handle": handle, "name": name_for.call(handle), "point": [at.x, at.y]})
	return rows
