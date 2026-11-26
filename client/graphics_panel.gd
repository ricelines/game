extends PopupPanel

signal changed(scale, shadows, antialiasing)
const UITheme = preload("res://ui_theme.gd")
var _scale: float
var _shadows: bool
var _antialiasing: bool


func _init(scale: float, shadows: bool, antialiasing: bool) -> void:
	_scale = scale
	_shadows = shadows
	_antialiasing = antialiasing
	add_theme_stylebox_override("panel", UITheme.style(Color(0.035, 0.065, 0.08, 0.94), 12))
	var options = VBoxContainer.new()
	options.add_theme_constant_override("separation", 14)
	options.custom_minimum_size = Vector2(270, 0)
	add_child(options)
	options.add_child(UITheme.label("Graphics", 22, Color(0.93, 0.91, 0.85)))
	options.add_child(UITheme.label("Saved on this browser. Changes apply immediately.", 12))
	options.add_child(UITheme.label("3D resolution", 14))
	var resolution = OptionButton.new()
	for label in ["50% — faster", "65% — balanced", "100% — sharpest"]:
		resolution.add_item(label)
	resolution.select(0 if scale < 0.6 else (1 if scale < 0.9 else 2))
	resolution.item_selected.connect(
		func(index):
			_scale = [0.5, 0.65, 1.0][index]
			_apply()
	)
	options.add_child(resolution)
	var shadow_option = CheckButton.new()
	shadow_option.text = "Shadows"
	shadow_option.button_pressed = shadows
	shadow_option.toggled.connect(
		func(enabled):
			_shadows = enabled
			_apply()
	)
	options.add_child(shadow_option)
	var edges = CheckButton.new()
	edges.text = "Smooth edges (2× antialiasing)"
	edges.button_pressed = antialiasing
	edges.toggled.connect(
		func(enabled):
			_antialiasing = enabled
			_apply()
	)
	options.add_child(edges)
	options.add_child(UITheme.button("Done", hide))


static func read_preferences() -> Dictionary:
	var stored = (
		JavaScriptBridge
		. eval(
			"(() => { try { return localStorage.getItem('ambergris-graphics'); } catch { return null; } })()"
		)
	)
	if stored is String:
		var preferences = JSON.parse_string(stored)
		if preferences is Dictionary:
			return preferences
	return {}


func _apply() -> void:
	changed.emit(_scale, _shadows, _antialiasing)
	if OS.has_feature("web"):
		var preferences = JSON.stringify(
			{"scale": _scale, "shadows": _shadows, "antialiasing": _antialiasing}
		)
		JavaScriptBridge.eval(
			(
				"try { localStorage.setItem('ambergris-graphics', %s); } catch {}"
				% JSON.stringify(preferences)
			)
		)
