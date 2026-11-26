extends Node
## Only touches that start on the world belong to the camera. Keep tracking them
## across panels until release, including when Safari cancels a gesture.

signal orbited(delta: Vector2)
signal panned(delta: Vector2)
signal zoomed(factor: float, anchor: Vector2)
signal picked(position: Vector2, include_transparent: bool)

var _points: Dictionary[int, Vector2] = {}
var _start: Vector2
var _pressed_at: int
var _tap: bool


func _unhandled_input(event: InputEvent) -> void:
	if event is InputEventScreenTouch and event.pressed:
		if _points.is_empty():
			_start = event.position
			_pressed_at = Time.get_ticks_msec()
			_tap = true
		else:
			_tap = false
		_points[event.index] = event.position
		get_viewport().set_input_as_handled()


func _input(event: InputEvent) -> void:
	if event is InputEventScreenTouch and not event.pressed and _points.has(event.index):
		_points.erase(event.index)
		if _tap and not event.canceled and _start.distance_to(event.position) < 8:
			picked.emit(event.position, Time.get_ticks_msec() - _pressed_at >= 500)
		get_viewport().set_input_as_handled()
	elif event is InputEventScreenDrag and _points.has(event.index):
		var previous = _points[event.index]
		_points[event.index] = event.position
		var delta = event.position - previous
		if _points.size() == 1:
			if _tap and _start.distance_to(event.position) < 8:
				return
			_tap = false
			orbited.emit(delta)
		elif _points.size() == 2:
			var indices = _points.keys()
			var other = _points[indices[1] if indices[0] == event.index else indices[0]]
			panned.emit(delta * 0.5)
			var before = previous.distance_to(other)
			var after = event.position.distance_to(other)
			if before > 1 and after > 1:
				zoomed.emit(before / after, (event.position + other) * 0.5)
		get_viewport().set_input_as_handled()


func _notification(what: int) -> void:
	if what == NOTIFICATION_APPLICATION_FOCUS_OUT:
		_points.clear()
		_tap = false
