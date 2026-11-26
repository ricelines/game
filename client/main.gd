extends Control

const Stream = preload("res://protocol.gd")
const UIProbe = preload("res://ui_probe.gd")
const UITheme = preload("res://ui_theme.gd")
const GraphicsPanel = preload("res://graphics_panel.gd")
const ConnectionEntry = preload("res://connection_entry.gd")
const InspectionText = preload("res://inspection_text.gd")
const AssetCache = preload("res://assets.gd")
const WorldView = preload("res://world_view.gd")
const INK = Color(0.035, 0.065, 0.08, 0.94)
const PAPER = Color(0.93, 0.91, 0.85)
const MUTED = Color(0.55, 0.65, 0.66)
const AMBER = Color(0.95, 0.69, 0.35)
const OVERVIEW_PITCH = 0.27
const HIGH_SHADOW_ATLAS_SIZE = 8192
var protocol = Stream.new()
var assets
var world
var camera: Camera3D
var viewport: SubViewport
var socket = WebSocketPeer.new()
var ws_url = "ws://127.0.0.1:8080/ws"
var server_base = "http://127.0.0.1:8080"
var key = ""
var mode = "watch"
var browser_diagnostics = false
var connected = false
var hello_sent = false
var reconnect_ms = 0
var request_id = 0
var inspect_id = -1
var inspect_details: Dictionary = {}
var event_since = 0
var trace_thing = ""
var terms: Dictionary = {}
var models: Dictionary = {}
var materials: Dictionary = {}
var objects: Dictionary = {}
var records: Dictionary = {}
var follow_handle = ""
var selected = ""
var target = Vector3.ZERO
var orbit_yaw = 0.55
var orbit_pitch = OVERVIEW_PITCH
var distance = 28.0
var render_scale = 1.0
var shadows_enabled = true
var antialiasing_enabled = true
var exposure_lux = 8.0
var network_ms = 0.0
var network_packets = 0
var _touch_layout = false
var _light_textures = false
var _framed = false
var _orbit = false
var _pan = false
var _dragged = false
var _click_start = Vector2.ZERO
var _last_view = Vector3.INF
var _clock = 0.0
var _events_clock = 0.0
var _debug = false
var _survey = preload("res://survey_view.gd").new()
var _survey_button: Button
var _status: Label
var _stats: Label
var _hint: Label
var _focus_marker = preload("res://focus_marker.gd").new()
var _inspector: PanelContainer
var _inspect_title: Label
var _inspect_body: RichTextLabel
var _follow_button: Button
var _inspect_tools: HBoxContainer
var _camera_menu: Button
var _modes: BoxContainer
var _plots_id = -1
var _plots_page: Array = []
var _plots_clock = 0.0
var _toast: Label
var _empty: Label
var _spinner: Control
var _environment: Environment
var _supports_high_shadow_detail = false
var _high_shadow_detail = false
var _entry
var _graphics: PopupPanel


func _ready() -> void:
	set_anchors_and_offsets_preset(Control.PRESET_FULL_RECT)
	# Presses outside the panels reach the camera through _unhandled_input.
	mouse_filter = Control.MOUSE_FILTER_IGNORE
	_parse_location()
	_build_world()
	_build_ui()
	var touch = preload("res://touch_camera.gd").new()
	touch.orbited.connect(_orbit_by)
	touch.panned.connect(_pan_by)
	touch.zoomed.connect(_zoom_by)
	touch.picked.connect(_pick_at)
	add_child(touch)
	var page = preload("res://page_visibility.gd").new()
	page.page_hidden.connect(func(): socket.close(1000, "page_hidden"))
	add_child(page)
	if key.is_empty():
		_entry.open()
	else:
		_connect()


func _parse_location() -> void:
	if OS.has_feature("web"):
		_touch_layout = bool(JavaScriptBridge.eval("matchMedia('(pointer: coarse)').matches"))
		if _touch_layout:
			var window = get_window()
			window.content_scale_mode = Window.CONTENT_SCALE_MODE_DISABLED
			window.content_scale_factor = float(
				JavaScriptBridge.eval("document.getElementById('canvas').width / innerWidth")
			)
			render_scale = 0.65
			shadows_enabled = false
			antialiasing_enabled = false
			_light_textures = true
		var graphics = GraphicsPanel.read_preferences()
		render_scale = clampf(float(graphics.get("scale", render_scale)), 0.5, 1.0)
		shadows_enabled = bool(graphics.get("shadows", shadows_enabled))
		antialiasing_enabled = bool(graphics.get("antialiasing", antialiasing_enabled))
		var origin = str(JavaScriptBridge.eval("window.location.origin"))
		ws_url = origin.replace("https://", "wss://").replace("http://", "ws://") + "/ws"
		var query = str(JavaScriptBridge.eval("window.location.search")).trim_prefix("?")
		for part in query.split("&", false):
			var pair = part.split("=", true, 1)
			if pair.size() != 2:
				continue
			var value = pair[1].uri_decode()
			match pair[0]:
				"ws":
					ws_url = value
				"key":
					key = value
				"mode":
					mode = value
				"quality":
					render_scale = 0.5 if value == "low" else (1.0 if value == "high" else 0.65)
					if value == "low":
						shadows_enabled = false
						antialiasing_enabled = false
						_light_textures = true
				"exposure_lux":
					exposure_lux = maxf(0.001, value.to_float())
		var supplied = JSON.parse_string(
			str(JavaScriptBridge.eval("JSON.stringify(window.ambergris_config || {})"))
		)
		if supplied is Dictionary:
			key = str(supplied.get("key", key))
			mode = str(supplied.get("mode", mode))
			browser_diagnostics = bool(supplied.get("diagnostics", false))
			ws_url = str(supplied.get("ws", ws_url))
			exposure_lux = maxf(0.001, float(supplied.get("exposure_lux", exposure_lux)))
	server_base = ws_url.replace("wss://", "https://").replace("ws://", "http://").trim_suffix(
		"/ws"
	)


func _build_world() -> void:
	viewport = SubViewport.new()
	viewport.own_world_3d = true
	viewport.render_target_update_mode = SubViewport.UPDATE_ALWAYS
	viewport.handle_input_locally = false
	add_child(viewport)
	var image = TextureRect.new()
	image.texture = viewport.get_texture()
	image.expand_mode = TextureRect.EXPAND_IGNORE_SIZE
	image.stretch_mode = TextureRect.STRETCH_SCALE
	image.mouse_filter = Control.MOUSE_FILTER_IGNORE
	image.set_anchors_and_offsets_preset(Control.PRESET_FULL_RECT)
	add_child(image)
	assets = AssetCache.new()
	assets.texture_max_side = 512 if _light_textures else 0
	add_child(assets)
	assets.failed.connect(func(_hash, reason): _notify("Asset pending: " + reason))
	world = WorldView.new()
	viewport.add_child(world)
	world.shadows_enabled = shadows_enabled
	world.setup(protocol, assets)
	world.models = models
	world.materials = materials
	world.metadata = objects
	world.terms = terms
	world.exposure_lux = exposure_lux
	var environment = WorldEnvironment.new()
	var settings = Environment.new()
	_environment = settings
	settings.background_mode = Environment.BG_SKY
	settings.ambient_light_source = Environment.AMBIENT_SOURCE_DISABLED
	var sky = Sky.new()
	var sky_material = ShaderMaterial.new()
	sky_material.shader = preload("res://surfaces/sky.gdshader")
	sky.sky_material = sky_material
	settings.sky = sky
	settings.reflected_light_source = Environment.REFLECTION_SOURCE_SKY
	settings.tonemap_mode = Environment.TONE_MAPPER_AGX
	settings.tonemap_exposure = 0.65
	settings.fog_enabled = true
	settings.fog_mode = Environment.FOG_MODE_DEPTH
	settings.fog_depth_begin = 140.0
	settings.fog_depth_end = WorldView.DRAW_DISTANCE_M * 0.75
	settings.fog_depth_curve = 1.3
	settings.fog_density = 1.0
	settings.fog_sky_affect = 0.0
	world.sun.update_sky(_environment, world.daylight())
	environment.environment = settings
	world.add_child(environment)
	camera = Camera3D.new()
	camera.fov = 52
	camera.far = WorldView.DRAW_DISTANCE_M
	world.add_child(camera)
	camera.current = true
	if OS.has_feature("web") and not _touch_layout:
		var texture_limit = JavaScriptBridge.eval(
			(
				"(() => { const gl = document.getElementById('canvas')?.getContext('webgl2');"
				+ " return gl ? gl.getParameter(gl.MAX_TEXTURE_SIZE) : 0; })()"
			)
		)
		_supports_high_shadow_detail = float(texture_limit) >= HIGH_SHADOW_ATLAS_SIZE
	resized.connect(_resize_view)
	_resize_view()


func _resize_view() -> void:
	if viewport:
		viewport.size = Vector2i(maxf(2, size.x * render_scale), maxf(2, size.y * render_scale))
		viewport.msaa_3d = Viewport.MSAA_2X if antialiasing_enabled else Viewport.MSAA_DISABLED
		world.shadows_enabled = shadows_enabled
		var high_detail = _supports_high_shadow_detail and shadows_enabled and render_scale >= 1.0
		if high_detail != _high_shadow_detail:
			_high_shadow_detail = high_detail
			var standard_size = int(
				ProjectSettings.get_setting("rendering/lights_and_shadows/directional_shadow/size")
			)
			RenderingServer.directional_shadow_atlas_set_size(
				HIGH_SHADOW_ATLAS_SIZE if high_detail else standard_size, true
			)


func _build_ui() -> void:
	add_child(_focus_marker)
	var brand = VBoxContainer.new()
	brand.visible = not _touch_layout
	brand.position = Vector2(30, 25)
	brand.add_theme_constant_override("separation", 3)
	add_child(brand)
	brand.add_child(UITheme.label("AMBERGRIS", 29, PAPER))
	brand.add_child(UITheme.label("A WORLD, STILL BECOMING", 10, AMBER))
	var status_panel = PanelContainer.new()
	status_panel.position = Vector2(8, 8) if _touch_layout else Vector2(340, 26)
	status_panel.add_theme_stylebox_override("panel", UITheme.style(INK, 30))
	add_child(status_panel)
	_status = UITheme.label("CONNECTING TO THE WORLD", 11, MUTED)
	status_panel.add_child(_status)
	_modes = VBoxContainer.new() if _touch_layout else HBoxContainer.new()
	_modes.set_anchors_and_offsets_preset(Control.PRESET_TOP_RIGHT)
	_modes.grow_horizontal = Control.GROW_DIRECTION_BEGIN
	_modes.offset_right = -8 if _touch_layout else -24
	_modes.offset_top = 64 if _touch_layout else 26
	_modes.add_theme_constant_override("separation", 8)
	add_child(_modes)
	_modes.add_child(UITheme.button("Free camera", _free_camera))
	_modes.add_child(UITheme.button("Home", _frame_world))
	_survey_button = UITheme.button("Survey", _toggle_survey)
	_modes.add_child(_survey_button)
	world.add_child(_survey)
	_modes.add_child(UITheme.button("Debug", _toggle_debug))
	_modes.add_child(UITheme.button("Graphics", _open_graphics))
	_inspector = PanelContainer.new()
	_inspector.set_anchors_and_offsets_preset(Control.PRESET_RIGHT_WIDE)
	_inspector.offset_left = -310 if _touch_layout else -354
	_inspector.offset_right = -8 if _touch_layout else -24
	_inspector.offset_top = 64 if _touch_layout else 116
	_inspector.offset_bottom = -8 if _touch_layout else -82
	_inspector.add_theme_stylebox_override("panel", UITheme.style(INK))
	add_child(_inspector)
	var info = VBoxContainer.new()
	info.add_theme_constant_override("separation", 12)
	_inspector.add_child(info)
	var heading = HBoxContainer.new()
	info.add_child(heading)
	_inspect_title = UITheme.label("An object in the world", 18)
	_inspect_title.size_flags_horizontal = Control.SIZE_EXPAND_FILL
	_inspect_title.text_overrun_behavior = TextServer.OVERRUN_TRIM_ELLIPSIS
	heading.add_child(_inspect_title)
	heading.add_child(UITheme.button("×", _close_inspector))
	_inspect_tools = HBoxContainer.new()
	info.add_child(_inspect_tools)
	_inspect_tools.add_child(UITheme.button("Focus", func(): _focus(selected)))
	_follow_button = UITheme.button("Follow", func(): _follow(selected))
	_inspect_tools.add_child(_follow_button)
	_inspect_tools.add_child(UITheme.button("Trace effects", func(): _request_events(selected)))
	_inspect_body = RichTextLabel.new()
	_inspect_body.bbcode_enabled = false
	_inspect_body.selection_enabled = true
	_inspect_body.size_flags_vertical = Control.SIZE_EXPAND_FILL
	_inspect_body.add_theme_color_override("default_color", PAPER)
	_inspect_body.add_theme_font_size_override("normal_font_size", 13)
	info.add_child(_inspect_body)
	_inspector.hide()
	var footer = PanelContainer.new()
	footer.set_anchors_and_offsets_preset(Control.PRESET_BOTTOM_LEFT)
	footer.position = Vector2(24, -60)
	footer.add_theme_stylebox_override("panel", UITheme.style(Color(0.03, 0.06, 0.075, 0.78), 10))
	add_child(footer)
	_hint = UITheme.label(_camera_hint(), 11, MUTED)
	footer.add_child(_hint)
	if _touch_layout:
		footer.offset_left = 8
		footer.offset_top = -66
		footer.grow_vertical = Control.GROW_DIRECTION_BEGIN
		_hint.add_theme_font_size_override("font_size", 12)
	_stats = UITheme.label("", 11, MUTED)
	_stats.set_anchors_and_offsets_preset(Control.PRESET_BOTTOM_RIGHT)
	_stats.position = Vector2(-390, -40)
	_stats.size = Vector2(365, 20)
	_stats.horizontal_alignment = HORIZONTAL_ALIGNMENT_RIGHT
	_stats.visible = not _touch_layout
	add_child(_stats)
	_toast = UITheme.label("", 13, AMBER)
	_toast.set_anchors_and_offsets_preset(Control.PRESET_CENTER_BOTTOM)
	_toast.position = Vector2(-270, -94)
	_toast.size = Vector2(540, 26)
	_toast.horizontal_alignment = HORIZONTAL_ALIGNMENT_CENTER
	add_child(_toast)
	_empty = UITheme.label("", 20, PAPER)
	_empty.set_anchors_and_offsets_preset(Control.PRESET_CENTER)
	_empty.position = Vector2(-180, -30)
	_empty.size = Vector2(460, 90)
	_empty.horizontal_alignment = HORIZONTAL_ALIGNMENT_CENTER
	add_child(_empty)
	_spinner = Control.new()
	_spinner.mouse_filter = Control.MOUSE_FILTER_IGNORE
	_spinner.draw.connect(
		func(): _spinner.draw_arc(Vector2.ZERO, 14, 0, TAU * 0.75, 32, AMBER, 3, true)
	)
	add_child(_spinner)
	_entry = ConnectionEntry.new()
	_entry.setup(mode, _touch_layout)
	_entry.submitted.connect(_submit_connection)
	add_child(_entry)
	_entry.hide()
	if _touch_layout:
		_camera_menu = UITheme.button("Camera", func(): _modes.visible = not _modes.visible)
		_camera_menu.set_anchors_and_offsets_preset(Control.PRESET_TOP_RIGHT)
		_camera_menu.grow_horizontal = Control.GROW_DIRECTION_BEGIN
		_camera_menu.offset_right = -8
		_camera_menu.offset_top = 8
		add_child(_camera_menu)
		move_child(_modes, -1)
		_modes.hide()
		for button in _modes.get_children():
			button.pressed.connect(_modes.hide)
		move_child(_entry, -1)


func _submit_connection(supplied: String, view_mode: String) -> void:
	key = supplied
	mode = view_mode
	_connect()


func _connect() -> void:
	if key.is_empty():
		return
	if socket.get_ready_state() != WebSocketPeer.STATE_CLOSED:
		socket.close()
	protocol.resync()
	socket = WebSocketPeer.new()
	socket.inbound_buffer_size = 8 * 1024 * 1024
	hello_sent = false
	connected = false
	var error = socket.connect_to_url(ws_url)
	if error != OK:
		_notify("Connection: " + error_string(error))
	reconnect_ms = Time.get_ticks_msec() + 2000


func _send(message: Dictionary) -> int:
	request_id += 1
	message.id = request_id
	if socket.get_ready_state() == WebSocketPeer.STATE_OPEN:
		socket.send_text(JSON.stringify(message))
	return request_id


func _text(message: Dictionary) -> void:
	match str(message.get("t", "")):
		"welcome":
			connected = true
			_entry.hide()
			protocol.configure(message)
			assets.root_url = str(message.get("assets", server_base + "/assets/"))
			if assets.root_url.begins_with("/"):
				assets.root_url = server_base + assets.root_url
			if world.surveying:
				_request_plots(0)
			_last_view = target
			_send({"t": "view", "pos": _server_array(target)})
		"terrain":
			world.add_terrain(message)
		"catalog":
			for term in message.get("terms", []):
				terms[str(int(term.id))] = term
				terms[str(term.name)] = term
			for material in message.get("materials", []):
				materials[int(material.id)] = material
			for model in message.get("models", []):
				if model.get("removed", false):
					models.erase(int(model.id))
				else:
					models[int(model.id)] = model
			if message.has("world"):
				var lighting = message.world
				if lighting.has("sun_direction"):
					var sun = lighting.sun_direction
					world.set_world_lighting(lighting.ambient_lux, Vector3(sun[0], sun[1], sun[2]))
				if lighting.has("ground"):
					world.set_world_ground(lighting.ground)
				world.sun.update_sky(_environment, world.daylight())
			if message.has("models") or message.has("materials") or message.has("terms"):
				world.invalidate_model_data()
		"assets":
			assets.add_summaries(message.get("assets", {}), message.get("unknown", []))
		"metadata":
			for row in message.get("objects", []):
				if objects.get(str(row.h), {}) != row:
					objects[str(row.h)] = row
					world.remove(str(row.h))
					world.invalidate(str(row.h))
		"events":
			for event in message.get("events", []):
				records[int(event.id)] = event
				event_since = maxi(event_since, int(event.id))
			_prune_records()
			if not selected.is_empty() and message.has("thing"):
				_update_inspector(message)
		"event":
			if message.has("id") and message.has("kind"):
				records[int(message.id)] = message
				event_since = maxi(event_since, int(message.id))
				_prune_records()
		"debug":
			world.debug_segments = message.get("segments", [])
			for triangle in message.get("triangles", []):
				for index in 3:
					world.debug_segments.append([triangle[index], triangle[(index + 1) % 3]])
		"inspection", "result":
			if int(message.get("id", -2)) == _plots_id:
				_plots_received(message)
			elif int(message.get("id", -2)) == inspect_id:
				_update_inspector(message)
		"bye":
			var reason = str(message.get("reason", "Connection closed"))
			if reason == "bad_key" or reason == "mode_not_allowed":
				key = ""
				connected = false
				_entry.open(
					(
						"That key was not accepted. Check it and try again."
						if reason == "bad_key"
						else "This key cannot use that view. Choose Spectator or another key."
					)
				)
			else:
				_notify(reason)


func _name(handle: String) -> String:
	var metadata = objects.get(handle, {})
	var model = models.get(int(metadata.get("model", 0)), {})
	return str(metadata.get("text", {}).get("name", model.get("text", {}).get("name", handle)))


func _select(handle: String) -> void:
	if handle.is_empty():
		return
	world.selected_plot = 0
	_inspect_tools.show()
	selected = handle
	inspect_details = {}
	world.selected = handle
	_inspector.show()
	_inspect_title.text = _name(handle)
	_update_inspector({})
	inspect_id = _send({"t": "inspect", "target": handle})


func _update_inspector(details: Dictionary) -> void:
	if selected.is_empty() or not protocol.entities.has(selected):
		return
	if not details.is_empty():
		inspect_details = details
	var row = protocol.entities[selected]
	var metadata = objects.get(selected, {})
	var model = models.get(int(metadata.get("model", 0)), {})
	var says = metadata.get("text", model.get("text", {}))
	var text = selected + "\n\nMAKER'S WORDS\n" + str(says.get("description", ""))
	var inspection = inspect_details.get("record", inspect_details)
	text += InspectionText.elaborated(inspection)
	text += "\n\nMEASURED IN THE WORLD\n"
	var position = row.position
	text += "Position  %.2f, %.2f, %.2f m\n" % [position.x, position.y, position.z]
	var measured = inspection.get("measured", {})
	if measured.has("size_m"):
		var dimensions = measured.size_m
		text += "Size  %.2f × %.2f × %.2f m\n" % [dimensions[0], dimensions[1], dimensions[2]]
	if measured.has("volume_m3"):
		text += "Solid volume  %.5f m³\n" % float(measured.volume_m3)
	if measured.has("capacity_l"):
		text += "Capacity  %.3f L\n" % float(measured.capacity_l)
	text += "Owner  " + str(metadata.get("owner", "—")) + "\n"
	text += "\nDECLARED STATE\n"
	for term in row.states:
		var declaration = terms.get(str(term), {})
		text += (
			"%s  %s %s\n"
			% [
				str(declaration.get("name", term)),
				str(
					snappedf(
						protocol.state_at(
							row.states[term], protocol.render_step(Time.get_ticks_msec())
						),
						0.0001
					)
				),
				str(declaration.get("unit", ""))
			]
		)
	if row.states.is_empty():
		text += "No replicated state.\n"
	if not inspect_details.is_empty():
		text += InspectionText.world_record(inspection, _debug)
	var nearby: Array = []
	for event in records.values():
		if selected in event.get("things", []):
			nearby.append(event)
	if not nearby.is_empty():
		text += "\nRECENT CAUSAL RECORD\n"
		for event in nearby.slice(maxi(0, nearby.size() - 8)):
			text += (
				"#%s %s → %s\nRoot #%s · cause #%s\n"
				% [
					event.get("id", 0),
					event.get("name", event.get("kind", "event")),
					event.get("result", ""),
					event.get("root", 0),
					str(event.get("cause", "—"))
				]
			)
	_inspect_body.text = text


func _request_events(thing = "") -> void:
	if not thing.is_empty():
		trace_thing = thing
	var request = {"t": "events", "since": event_since, "limit": 40, "detail": false}
	if not trace_thing.is_empty():
		request.merge({"thing": trace_thing, "since": 0}, true)
	_send(request)


## Keep the newest records for the inspector's causal record.
func _prune_records() -> void:
	if records.size() > 4096:
		var ids = records.keys()
		ids.sort()
		for index in ids.size() - 3072:
			records.erase(ids[index])


func _follow(handle: String) -> void:
	if handle.is_empty():
		return
	follow_handle = handle
	if protocol.entities.has(handle):
		_select(handle)
		distance = minf(distance, 11)
		_notify("Following " + _name(handle))
	else:
		_notify("Waiting for the body's stream")


func _focus(handle: String) -> void:
	if not protocol.entities.has(handle):
		return
	follow_handle = ""
	target = Stream.to_view(protocol.entities[handle].position)
	var box = assets.bounds(protocol.entities[handle].asset)
	target += box.get_center()
	distance = clampf(box.size.length() * 1.6, 3, 90)


func _view_loaded() -> bool:
	var point = Stream.to_server(target)
	return protocol.cells.has(
		Vector2i(floori(point.x / protocol.cell_m), floori(point.y / protocol.cell_m))
	)


func _frame_world() -> void:
	follow_handle = ""
	var center = Vector3.ZERO
	for row in protocol.entities.values():
		center += row.position
	target = Stream.to_view(center / maxi(1, protocol.entities.size()))
	distance = 28
	orbit_pitch = OVERVIEW_PITCH
	_framed = true


func _camera_hint() -> String:
	if _touch_layout:
		return (
			"Drag to orbit · Pinch to zoom\nTwo fingers to pan · Tap to inspect plots"
			if _survey.visible
			else "Drag to orbit · Pinch to zoom\nTwo fingers to pan · Tap to inspect · Hold for glass"
		)
	var controls = "DRAG  orbit     WASD / MIDDLE DRAG  pan     E  rise     Q  lower     WHEEL  zoom"
	return (
		controls
		+ (
			"     CLICK  inspect plot"
			if _survey.visible
			else "     CLICK  inspect     ALT  select glass"
		)
	)


func _toggle_survey() -> void:
	_survey.visible = not _survey.visible
	world.surveying = _survey.visible
	_survey_button.text = "Exit survey" if _survey.visible else "Survey"
	_hint.text = _camera_hint()
	if _survey.visible:
		_survey.saved_target = target
		_survey.saved_distance = distance
		_survey.saved_yaw = orbit_yaw
		_survey.saved_pitch = orbit_pitch
		follow_handle = ""
		target = Vector3.ZERO
		distance = 180
		orbit_yaw = 0
		orbit_pitch = 1.45
		_plots_clock = 0
		_request_plots(0)
	else:
		target = _survey.saved_target
		distance = _survey.saved_distance
		orbit_yaw = _survey.saved_yaw
		orbit_pitch = _survey.saved_pitch
		if world.selected_plot:
			_close_inspector()
	world.set_plots(world.plots)


func _toggle_debug() -> void:
	_debug = not _debug
	world.show_bounds = _debug
	world.show_cells = _debug
	if _debug:
		_send({"t": "debug", "kind": "stats", "around": _server_array(target), "radius": 32})


func _open_graphics() -> void:
	if not is_instance_valid(_graphics):
		_graphics = GraphicsPanel.new(render_scale, shadows_enabled, antialiasing_enabled)
		_graphics.changed.connect(
			func(scale, shadows, antialiasing):
				render_scale = scale
				shadows_enabled = shadows
				antialiasing_enabled = antialiasing
				_resize_view()
		)
		add_child(_graphics)
	_graphics.popup_centered()


func _server_array(position: Vector3) -> Array:
	var value = Stream.to_server(position)
	return [value.x, value.y, value.z]


func _notify(message: String) -> void:
	if _toast:
		_toast.text = message
		_toast.modulate.a = 1.0


func _free_camera() -> void:
	follow_handle = ""
	_notify("Free camera")


func _close_inspector() -> void:
	selected = ""
	world.selected = ""
	world.selected_plot = 0
	_inspector.hide()


## Every surveyed parcel, including the public ways.
func _request_plots(cursor: int) -> void:
	if cursor == 0:
		_plots_page = []
	_plots_id = _send({"t": "inspect", "target": "survey", "limit": 100, "cursor": cursor})


func _plots_received(message: Dictionary) -> void:
	if message.has("error") or message.get("ok", true) == false:
		_notify(
			(
				"Could not load plot outlines: "
				+ str(message.get("problem", message.get("error", "request failed")))
			)
		)
		return
	_plots_page.append_array(message.get("land", []))
	if message.get("more", false) and message.get("next_cursor") != null:
		_request_plots(int(message.next_cursor))
		return
	world.set_plots(_plots_page)
	if world.selected_plot:
		_select_plot(world.selected_plot)


func _select_plot(id: int) -> void:
	for plot in world.plots:
		if int(plot.plot) == id:
			selected = ""
			world.selected = ""
			follow_handle = ""
			world.selected_plot = id
			_inspector.show()
			_inspect_tools.hide()
			_inspect_title.text = "Plot %d" % id
			_inspect_body.text = InspectionText.plot_record(plot)
			return


func _ui_diagnostics() -> Dictionary:
	if not browser_diagnostics:
		return {}
	var result = {
		"objects": UIProbe.object_points(world, camera, size, Vector2(viewport.size), _name),
		"graphics":
		{"scale": render_scale, "shadows": shadows_enabled, "antialiasing": antialiasing_enabled}
	}
	result.camera = {"yaw": orbit_yaw, "target": _server_array(target), "distance": distance}
	result.viewport = [viewport.size.x, viewport.size.y]
	var controls = [_modes, _inspector, _entry]
	if _camera_menu:
		controls.append(_camera_menu)
	if _graphics and _graphics.visible:
		controls.append(_graphics)
	result.controls = UIProbe.controls(controls)
	if _entry.visible:
		result.connection = _entry.diagnostics()
	return result


func _process(delta: float) -> void:
	var began = Time.get_ticks_usec()
	network_packets = 0
	var state = socket.get_ready_state()
	if state != WebSocketPeer.STATE_CLOSED:
		socket.poll()
		state = socket.get_ready_state()
	if state == WebSocketPeer.STATE_OPEN:
		if not hello_sent and not key.is_empty():
			hello_sent = true
			socket.send_text(
				JSON.stringify(
					{"t": "hello", "version": 1, "key": key, "mode": mode, "binary": true}
				)
			)
		while socket.get_available_packet_count() > 0:
			network_packets += 1
			var packet = socket.get_packet()
			if socket.was_string_packet():
				var parsed = JSON.parse_string(packet.get_string_from_utf8())
				if parsed is Dictionary:
					_text(parsed)
			elif not protocol.decode(packet):
				_notify(protocol.error)
				socket.close(1002, "Replication decode failed")
				break
		protocol.finish_batch()
		if connected:
			# Kept small so a reply stays well under the server's send budget.
			var wanted = assets.take_summary_requests(256)
			if not wanted.is_empty():
				_send({"t": "assets", "hashes": wanted})
	elif state == WebSocketPeer.STATE_CLOSED:
		connected = false
		# The bye can arrive in the same frame as the close; its reason is on the close too.
		var reason = socket.get_close_reason()
		if not key.is_empty() and reason in ["bad_key", "mode_not_allowed"]:
			_text({"t": "bye", "reason": reason})
		if not key.is_empty() and Time.get_ticks_msec() > reconnect_ms:
			_connect()
	network_ms = (Time.get_ticks_usec() - began) * 0.001
	if not _framed and protocol.entities.size() > 5:
		_frame_world()
	if not follow_handle.is_empty() and protocol.entities.has(follow_handle):
		var pose = protocol.sample(follow_handle, Time.get_ticks_msec(), false)
		target = target.lerp(pose.origin + Vector3.UP, 1 - exp(-delta * 5))
	var movement = Vector3.ZERO
	var focused = get_viewport().gui_get_focus_owner()
	if not (focused is LineEdit or focused is TextEdit):
		movement.x = (
			float(Input.is_physical_key_pressed(KEY_D))
			- float(Input.is_physical_key_pressed(KEY_A))
		)
		movement.z = (
			float(Input.is_physical_key_pressed(KEY_S))
			- float(Input.is_physical_key_pressed(KEY_W))
		)
		movement.y = (
			float(Input.is_physical_key_pressed(KEY_E))
			- float(Input.is_physical_key_pressed(KEY_Q))
		)
	if movement.length_squared() > 0:
		follow_handle = ""
		# Keep keyboard travel usable when the orbit radius is small.
		var speed = maxf(distance, lerpf(50.0, 25.0, smoothstep(1.2, 25.0, distance))) * 0.45
		target += Basis(Vector3.UP, orbit_yaw) * movement.normalized() * delta * speed
	var basis = _camera_basis()
	camera.transform = Transform3D(basis, target + basis.z * distance)
	world.meter.subject = target
	world.update_camera_view(camera)
	# Interest follows the point being looked at, so zooming out keeps it in view.
	if connected and target.distance_to(_last_view) > 3:
		_last_view = target
		_send({"t": "view", "pos": _server_array(target)})
	_clock += delta
	_events_clock += delta
	_toast.modulate.a = maxf(0, _toast.modulate.a - delta * 0.08)
	# Until the looked-at cell has arrived, the view is loading rather than empty.
	var loading = not connected or not _view_loaded()
	_empty.visible = protocol.entities.is_empty() and not _entry.visible
	_focus_marker.visible = not _entry.visible and not protocol.entities.is_empty()
	if _focus_marker.visible:
		_focus_marker.set_distance(distance)
	_empty.text = (
		"Loading the world…"
		if loading
		else "Nothing near this spot.\nChoose Home to return to the world."
	)
	_spinner.visible = _empty.visible and loading
	if _spinner.visible:
		_spinner.position = size / 2 + Vector2(50, -62)
		_spinner.rotation += delta * 6
	if _clock > 0.5:
		_clock = 0
		_status.text = (
			("LIVE  ·  STEP %d  ·  %d OBJECTS" % [protocol.newest_step, protocol.entities.size()])
			if connected
			else ("ENTER SPECTATOR KEY" if key.is_empty() else "CONNECTING TO THE WORLD")
		)
		_stats.text = (
			"%d FPS  ·  %.1f ms view  ·  %.2f MB assets"
			% [Engine.get_frames_per_second(), world.frame_ms, assets.downloaded_bytes / 1048576.0]
		)
		if _survey.visible:
			_stats.text = _survey.coordinates(
				camera, get_global_mouse_position() * Vector2(viewport.size) / size
			)
		if not selected.is_empty():
			_update_inspector({})
		if OS.has_feature("web"):
			(
				JavaScriptBridge
				. eval(
					(
						"window.ambergris="
						+ (
							JSON
							. stringify(
								{
									"connected": connected,
									"entities": protocol.entities.size(),
									"assets": assets.cache.size(),
									"step": protocol.newest_step,
									"fps": Engine.get_frames_per_second(),
									"view_ms": world.frame_ms,
									"selected": selected,
									"following": follow_handle,
									"inspection_ready": not inspect_details.is_empty(),
									"records": records.size(),
									"debug": _debug,
									"groups": world.groups.size() - int(world.groups.has("proxy")),
									"loading": world.loading_counts(),
									"ui": _ui_diagnostics(),
									"asset_bytes": assets.downloaded_bytes,
									"import_ms": assets.import_ms,
									"network_ms": network_ms,
									"network_packets": network_packets,
									"replication_bytes": protocol.bytes_received,
									"script_ms": (Time.get_ticks_usec() - began) * 0.001,
									"draw_calls":
									Performance.get_monitor(
										Performance.RENDER_TOTAL_DRAW_CALLS_IN_FRAME
									),
									"primitives":
									Performance.get_monitor(
										Performance.RENDER_TOTAL_PRIMITIVES_IN_FRAME
									),
								}
							)
						)
						+ ";"
					),
					true
				)
			)
	if world.surveying and connected:
		_plots_clock += delta
		if _plots_clock > 10:
			_plots_clock = 0
			_request_plots(0)
	if _events_clock > 3 and connected:
		_events_clock = 0
		_request_events()


func _orbit_by(delta: Vector2) -> void:
	orbit_yaw -= delta.x * 0.006
	orbit_pitch = clampf(orbit_pitch + delta.y * 0.004, 0.04, 1.45)


func _camera_basis() -> Basis:
	return Basis(Vector3.UP, orbit_yaw) * Basis(Vector3.RIGHT, -orbit_pitch)


## Perspective scale on the plane through the orbit target, in logical window pixels.
func _screen_offset(offset: Vector2, depth: float) -> Vector3:
	var meters_per_pixel = 2 * depth * tan(deg_to_rad(camera.fov) * 0.5) / size.y
	return _camera_basis() * Vector3(offset.x, -offset.y, 0) * meters_per_pixel


func _pan_by(delta: Vector2) -> void:
	follow_handle = ""
	target += _screen_offset(-delta, distance)


func _zoom_by(factor: float, anchor: Vector2) -> void:
	var next_distance = clampf(distance * factor, 1.2, world.horizon_distance * 0.8)
	if follow_handle.is_empty():
		target += _screen_offset(anchor - size * 0.5, distance - next_distance)
	distance = next_distance


func _pick_at(position_in_view: Vector2, include_transparent: bool) -> void:
	var point = position_in_view * Vector2(viewport.size) / size
	var origin = camera.project_ray_origin(point)
	var normal = camera.project_ray_normal(point)
	if world.surveying and not include_transparent:
		_select_plot(world.plot_at(origin, normal))
	else:
		_select(
			world.pick(origin, normal, include_transparent, selected if include_transparent else "")
		)


func _unhandled_input(event: InputEvent) -> void:
	if event is InputEventMouse and event.device == InputEvent.DEVICE_ID_EMULATION:
		return
	if event is InputEventMouseButton:
		# Trackpads report fractional wheel steps; a mouse notch is one step.
		var steps = clampf(event.factor, 0.05, 3.0) if event.factor > 0 else 1.0
		if event.pressed and event.button_index == MOUSE_BUTTON_WHEEL_UP:
			_zoom_by(pow(0.95, steps), event.position)
		if event.pressed and event.button_index == MOUSE_BUTTON_WHEEL_DOWN:
			_zoom_by(pow(0.95, -steps), event.position)
		if event.pressed:
			get_viewport().gui_release_focus()
		if event.button_index == MOUSE_BUTTON_LEFT or event.button_index == MOUSE_BUTTON_RIGHT:
			_orbit = event.pressed
			if event.pressed:
				_click_start = event.position
				_dragged = false
			elif event.button_index == MOUSE_BUTTON_LEFT and not _dragged:
				_pick_at(event.position, event.alt_pressed)
		if event.button_index == MOUSE_BUTTON_MIDDLE:
			_pan = event.pressed
	elif event is InputEventMouseMotion:
		if event.position.distance_to(_click_start) > 5:
			_dragged = true
		if _orbit:
			_orbit_by(event.relative)
		if _pan:
			_pan_by(event.relative)
	elif event is InputEventKey and event.pressed:
		if event.keycode == KEY_H:
			_frame_world()
		if event.keycode == KEY_F and not selected.is_empty():
			_follow(selected)
		if event.keycode == KEY_ESCAPE:
			follow_handle = ""
			get_viewport().gui_release_focus()
