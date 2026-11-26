extends SceneTree
## Record cache and inspector fixture using S7-shaped records; no game transport.

const App = preload("res://main.gd")
var checks = 0
var failures = 0


func check(value: bool, label: String) -> void:
	checks += 1
	if not value:
		failures += 1
		push_error(label)


func _initialize() -> void:
	call_deferred("run")


func run() -> void:
	var app = App.new()
	root.add_child(app)
	for id in 5000:
		app._text({"t": "event", "id": id, "kind": "action", "name": "arbitrary.action"})
	check(
		app.records.size() <= 4096 and app.records.has(4999) and app.event_since == 4999,
		"bounded recent cache keeps the newest records and the cursor"
	)
	app._text(
		JSON.parse_string(
			'{"t":"catalog","terms":[{"id":17,"name":"novel.temperature","unit":"K"}]}'
		)
	)
	check(app.terms.has("17"), "JSON catalog numeric IDs match binary integer state IDs")
	app.protocol.entities["o:9.1"] = {
		"position": Vector3.ZERO, "asset": "fixture", "states": {17: 273.15}
	}
	var sky: ShaderMaterial = app._environment.sky.sky_material
	app._text({"t": "catalog", "world": {"ambient_lux": 90, "sun_direction": [0.8, 0, 0.6]}})
	check(
		(
			app.world.sun.basis.z.is_equal_approx(Vector3(0.8, 0.6, 0))
			and sky.get_shader_parameter("sun_transmission") > 0
		),
		"initial world lighting places the sun in the eastern sky"
	)
	var day = sky.get_shader_parameter("daylight")
	app._text({"t": "catalog", "world": {"ambient_lux": 0, "sun_direction": [0, 0, -1]}})
	check(
		(
			sky.get_shader_parameter("daylight") < day
			and sky.get_shader_parameter("sun_transmission") == 0
			and app.world.pending.is_empty()
		),
		"night updates the sky without reloading entities"
	)
	app.selected = "o:9.1"
	app.inspect_id = 7
	app._text(
		{
			"t": "inspection",
			"id": 7.0,
			"h": "o:9.1",
			"elaborated": [{"id": 1, "text": "A weathered edge", "author": "p:3", "created_s": 12}]
		}
	)
	check(
		not app.inspect_details.is_empty(), "canonical native inspection envelope updates selection"
	)
	check(
		(
			app._inspect_body.text.contains("novel.temperature")
			and app._inspect_body.text.contains("K")
		),
		"declared state shows registry name and unit"
	)
	check(
		(
			app._inspect_body.text.contains("ELABORATED DETAILS")
			and app._inspect_body.text.contains("A weathered edge")
			and app._inspect_body.text.contains("p:3")
		),
		"shared detail is visibly separate and attributed"
	)
	app.free()
	print("Record cache and inspector fixture: %d checks passed" % checks)
	quit(0 if failures == 0 else 1)
