extends Control

const UITheme = preload("res://ui_theme.gd")
const OUTLINE = Color(0.035, 0.065, 0.08, 0.94)
var _range: Label


func _ready() -> void:
	mouse_filter = Control.MOUSE_FILTER_IGNORE
	set_anchors_and_offsets_preset(Control.PRESET_CENTER)
	_range = UITheme.label("", 12)
	_range.position = Vector2(-40, 9)
	_range.size.x = 80
	_range.horizontal_alignment = HORIZONTAL_ALIGNMENT_CENTER
	_range.mouse_filter = Control.MOUSE_FILTER_IGNORE
	_range.add_theme_color_override("font_outline_color", OUTLINE)
	_range.add_theme_constant_override("outline_size", 4)
	add_child(_range)
	hide()


func set_distance(meters: float) -> void:
	_range.text = ("%.1f m" if meters < 10 else "%.0f m") % meters


func _draw() -> void:
	draw_arc(Vector2.ZERO, 5, 0, TAU, 24, OUTLINE, 3, true)
	draw_arc(Vector2.ZERO, 5, 0, TAU, 24, UITheme.AMBER, 1.25, true)
