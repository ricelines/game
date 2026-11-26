extends Node3D
## Presentation only: immutable meshes, authoritative transforms, declared value bindings.

const Protocol = preload("res://protocol.gd")
const PROXY_MATERIAL = {"color": [0.4, 0.7, 0.8, 0.25], "roughness": 1.0}
const DRAW_DISTANCE_M = 3200.0
const Sunlight = preload("res://sunlight.gd")
## Lit lamps nearest the camera that cast shadows. Each one renders a cube shadow map.
const LAMP_SHADOWS_MAX = 2
## The finest level of detail kept is one whose triangles fit within one per covered pixel.
const LOD_TRIANGLES_PER_PIXEL = 1.0
## Level of detail is checked again for every drawn object once the camera has moved this
## far, for moving objects after a while, and for everything now and then, which also
## retries failed downloads. Each frame checks a slice.
const LOD_CAMERA_M = 1.0
const LOD_SWEEP_S = 2.0
const LOD_FULL_S = 10.0
const LOD_SLICE_US = 1500
## A moving object is redrawn at most every MOVE_PIXEL_MS / (its size in pixels)
## milliseconds, and at least every MOVE_MAX_MS: large ones every frame, specks rarely.
const MOVE_PIXEL_MS = 1000.0
const MOVE_MAX_MS = 500.0
## The cell batch and indoor light follow a mover once it has gone this far.
const MOVE_RECHECK_M = 0.5
const LampShadows = preload("res://lamp_shadows.gd")
const FixtureLight = preload("res://fixture_light.gd")
const GroundSurface = preload("res://ground_surface.gd")
var protocol
var assets
var models: Dictionary = {}
var materials: Dictionary = {}
var metadata: Dictionary = {}
var terms: Dictionary = {}
var sun: Sunlight
var world_ambient_lux = 0.0
var meter = preload("res://light_exposure.gd").new()
var exposure_lux = 8.0
var camera_position = Vector3(0, 10, 20)
var draws: Dictionary = {}
var groups: Dictionary = {}
## The keys of the batches that repeat to the horizon.
var horizon_groups: Dictionary = {}
var transforms: Dictionary = {}
var headings: Dictionary = {}
var dirty: Dictionary = {}
var moving: Dictionary = {}
var pending: Dictionary = {}
## Drawn things whose replicated state is a running process, redrawn as it runs.
var running: Dictionary = {}
var zones: Dictionary = {}
var selected = ""
var show_bounds = false
var show_cells = false
var surveying = false
var plots: Array = []
var selected_plot = 0
var shadows_enabled = true:
	set(enabled):
		shadows_enabled = enabled
		if sun:
			sun.shadow_enabled = enabled
		_choose_lamp_shadows()
var debug_segments: Array = []
var frame_ms = 0.0
var horizon_distance = 1000.0
var _ground: ShaderMaterial
var _terrain_node: GroundSurface
var _horizon_nodes: Dictionary = {}
var _horizon_lighting = preload("res://horizon_lighting.gd").new()
var _zone_order: Array = []
var _zone_transforms: Dictionary = {}
var _opaque_shader: Shader
var _transparent_shader: Shader
var _lines: MeshInstance3D
var _line_material: StandardMaterial3D
var _line_timer = 0.0
var _lod_timer = 0.0
var _running_timer = 0.0
var _proxy_mesh: BoxMesh
var _plot_labels: Array = []
var _lamps: Dictionary = {}
var _fixture_layers: Dictionary = {}
var _lamps_changed = false
var _focal_px = 0.0
## Drawn objects by asset, so a loaded asset reaches only the objects that use it.
var _drawn_by_asset: Dictionary = {}
var _lod_queue: Array = []
var _lod_camera = Vector3.INF
var _lod_focal = 0.0
var _lod_selected = ""
var _lod_full_timer = 0.0
## Loading boxes drawn, with and without the asset's measured bounds.
var _loading = {"neutral": 0, "measured": 0}


func add_terrain(_message: Dictionary) -> void:
	if not _terrain_node:
		_terrain_node = GroundSurface.new()
		add_child(_terrain_node)
	_place_terrain()


func _place_terrain() -> void:
	if _terrain_node:
		_terrain_node.tile(camera_position, DRAW_DISTANCE_M * 1.5, _lamps, _ground_material())


func setup(stream, asset_cache) -> void:
	protocol = stream
	assets = asset_cache
	protocol.entity_changed.connect(invalidate)
	protocol.entity_moved.connect(_moved)
	protocol.entity_removed.connect(forget)
	assets.loaded.connect(_asset_loaded)
	assets.texture_loaded.connect(_texture_loaded)
	assets.summary_loaded.connect(_asset_loaded)
	_proxy_mesh = BoxMesh.new()
	_proxy_mesh.size = Vector3.ONE
	_opaque_shader = _shader(false)
	_transparent_shader = _shader(true)
	sun = Sunlight.new()
	sun.light_color = Color(1.0, 0.96, 0.89)
	sun.light_energy = 0
	sun.shadow_enabled = shadows_enabled
	# A single map keeps a stationary edge on the same shadow grid as the eye approaches.
	sun.directional_shadow_mode = DirectionalLight3D.SHADOW_ORTHOGONAL
	# Compatibility's soft filter samples up to two shadow texels away. At grazing angles
	# a smaller receiver offset lets those samples shadow the surface they came from.
	sun.shadow_normal_bias = 4.0
	add_child(sun)
	_lines = MeshInstance3D.new()
	add_child(_lines)
	_line_material = StandardMaterial3D.new()
	_line_material.shading_mode = BaseMaterial3D.SHADING_MODE_UNSHADED
	_line_material.vertex_color_use_as_albedo = true
	_line_material.transparency = BaseMaterial3D.TRANSPARENCY_ALPHA
	_line_material.no_depth_test = true
	_line_material.render_priority = 10
	_lines.material_override = _line_material


func _shader(transparent: bool) -> Shader:
	var shader: Shader = (
		preload("res://surfaces/transparent.gdshader")
		if transparent
		else preload("res://surfaces/opaque.gdshader")
	)
	if transparent:
		shader.set_default_texture_parameter(
			"shadow_blue_noise", preload("res://surfaces/shadow_blue_noise.png")
		)
	return shader


func invalidate(handle: String) -> void:
	dirty[handle] = true
	if not draws.has(handle):
		pending[handle] = true
	if zones.has(handle):
		for member in draws:
			dirty[member] = true
	if protocol.entities.has(handle):
		var samples = protocol.entities[handle].samples
		if samples.size() > 1:
			moving[handle] = true


## A moved object only needs its transform; anything else takes the full refresh.
func _moved(handle: String) -> void:
	if draws.has(handle) and not zones.has(handle):
		moving[handle] = true
	else:
		invalidate(handle)


func invalidate_model_data() -> void:
	for handle in protocol.entities:
		remove(handle)
		pending[handle] = true


func _asset_loaded(hash: String) -> void:
	# Objects not drawn yet are pending and take what has loaded when they are created.
	for handle in _drawn_by_asset.get(hash, {}).keys():
		var lod = assets.available_lod(hash, _desired_lod(handle))
		if draws[handle].lod != lod or lod < 0:
			remove(handle)
			pending[handle] = true


func _texture_loaded(hash: String) -> void:
	GroundSurface.texture_loaded(_ground_material(), hash, assets)
	for group in groups.values():
		_apply_texture(group.node.material_override, hash)
	for node in _horizon_nodes.values():
		_apply_texture(node.material_override, hash)
	for draw in draws.values():
		for part in draw.parts:
			if part.has("node"):
				_apply_texture(part.node.material_override, hash)


func _apply_texture(material: ShaderMaterial, hash: String) -> void:
	if material.get_meta("albedo_hash", "") == hash:
		material.set_shader_parameter("surface_albedo", assets.textures[hash].texture)
		material.set_shader_parameter("textured", true)


func loading_counts() -> Dictionary:
	return _loading.duplicate()


func _desired_lod(handle: String) -> int:
	if handle == selected:
		return 0
	var row = protocol.entities[handle]
	var box = assets.bounds(row.asset)
	var radius = maxf(0.1, box.size.length() * 0.5)
	var center = Protocol.to_view(row.position) + box.get_center()
	var distance = camera_position.distance_to(center)
	var relative_distance = distance / radius
	# The coarsest level is close to a box, so keep it for objects that are only a few pixels.
	var level = 2 if relative_distance > 80 else (1 if relative_distance > 20 else 0)
	# A dense mesh also steps down until its triangles fit the pixels its bounds cover.
	var triangles = assets.summary(row.asset).get("triangles", [])
	if _focal_px > 0 and distance > radius and triangles.size() == 3:
		var covered = PI * pow(radius * _focal_px / distance, 2)
		while level < 2 and float(triangles[level]) > covered * LOD_TRIANGLES_PER_PIXEL:
			level += 1
	return level


## How many pixels across an object's bounds appear from the camera.
func _pixels(handle: String) -> float:
	var row = protocol.entities[handle]
	var box = assets.bounds(row.asset)
	var center = Protocol.to_view(row.position) + box.get_center()
	var distance = maxf(0.01, camera_position.distance_to(center))
	return box.size.length() * _focal_px / distance


func _check_lods() -> void:
	if _lod_queue.is_empty():
		var viewed = (
			camera_position.distance_to(_lod_camera) >= LOD_CAMERA_M
			or absf(_focal_px - _lod_focal) >= 1.0
			or selected != _lod_selected
			or _lod_full_timer >= LOD_FULL_S
		)
		if not viewed and _lod_timer < LOD_SWEEP_S:
			return
		_lod_timer = 0
		if viewed:
			_lod_full_timer = 0
			_lod_camera = camera_position
			_lod_focal = _focal_px
			_lod_selected = selected
			_lod_queue = draws.keys()
		else:
			# Only a moving object changes its distance from a still camera.
			_lod_queue = moving.keys()
		# The selected object is checked first: it is drawn at full detail.
		if draws.has(selected):
			_lod_queue.append(selected)
		# The nearest lit lamps cast the shadows, so they are chosen again as the camera moves.
		_lamps_changed = true
	var began = Time.get_ticks_usec()
	var count = 0
	while not _lod_queue.is_empty():
		count += 1
		if count % 32 == 0 and Time.get_ticks_usec() - began > LOD_SLICE_US:
			return
		var handle = _lod_queue.pop_back()
		if not draws.has(handle) or not protocol.entities.has(handle):
			continue
		var draw = draws[handle]
		if not draw.albedo.is_empty():
			assets.ensure_texture(draw.albedo)
		draw.pixels = _pixels(handle)
		var desired = _desired_lod(handle)
		if desired == draw.lod and desired == draw.wanted:
			continue
		# Asking again also retries a level whose download failed.
		draw.wanted = desired
		assets.ensure(draw.asset, desired)
		var available = assets.available_lod(draw.asset, desired)
		if available >= 0 and draw.lod != available:
			remove(handle)
			pending[handle] = true


func _model(handle: String) -> Dictionary:
	var object = metadata.get(handle, {})
	return models.get(int(object.get("model", 0)), {})


func _material(handle: String) -> Dictionary:
	var object = metadata.get(handle, {})
	return materials.get(int(object.get("material", _model(handle).get("material", 0))), {})


func _bindings(handle: String) -> Dictionary:
	var row = protocol.entities[handle]
	if draws.has(handle) and draws[handle].asset == row.asset:
		return draws[handle].binding
	var result = assets.summary(row.asset).get("bindings", {})
	var override = _model(handle).get("bindings", {})
	return override if not override.is_empty() else result


func _value(handle: String, reference, fallback = 0.0, relative = false) -> float:
	if reference is float or reference is int:
		return float(reference)
	var term = int(terms.get(str(reference), {}).get("id", -1))
	if str(reference).is_valid_int():
		term = int(reference)
	var state = protocol.entities[handle].states.get(term, null)
	if state == null:
		return 1.0 if relative else float(fallback)
	var value = protocol.state_at(state, protocol.render_step(Time.get_ticks_msec()))
	# A relative binding draws the value as a share of the term's measured value.
	if relative:
		var measured = float(state.get("measured", 0.0)) if state is Dictionary else 0.0
		return value / measured if measured > 0 else 1.0
	return value


func _color(values, fallback = Color.WHITE) -> Color:
	if not values is Array or values.size() < 3:
		return fallback
	return Color(values[0], values[1], values[2], values[3] if values.size() > 3 else 1.0)


func _visual(handle: String, node_name: String) -> Dictionary:
	var tint = Color.WHITE
	var emission = 0.0
	var visible = true
	var height = 1.0
	for binding in _bindings(handle).get("render", []):
		if binding.has("node") and binding.node != node_name:
			continue
		var value = (
			(
				_value(handle, binding.get("term", 0.0), 0.0, binding.get("relative", false))
				* float(binding.get("scale", 1))
			)
			+ float(binding.get("offset", 0))
		)
		match str(binding.get("property", "")):
			"color":
				var colors = binding.get("colors", [[1, 1, 1, 1], [1, 1, 1, 1]])
				var interval = binding.get("range", [0, 1])
				var weight = clampf(
					(
						(value - float(interval[0]))
						/ maxf(0.000001, float(interval[1]) - float(interval[0]))
					),
					0,
					1
				)
				tint = _color(colors[0]).lerp(_color(colors[-1]), weight)
			"emission":
				emission = maxf(0, value)
			"visibility":
				visible = value > 0
			"opacity":
				tint.a *= clampf(value, 0, 1)
			"height":
				height = clampf(value, 0, 1)
	return {"tint": tint, "emission": emission, "visible": visible, "height": height}


func _make_material(
	handle: String, transparent: bool, instanced: bool, proxy: bool = false
) -> ShaderMaterial:
	var result = ShaderMaterial.new()
	result.shader = _transparent_shader if transparent else _opaque_shader
	var source = PROXY_MATERIAL if proxy else _material(handle)
	result.set_shader_parameter("base_color", _color(source.get("color", [0.72, 0.75, 0.76, 1])))
	result.set_shader_parameter("surface_roughness", float(source.get("roughness", 0.7)))
	result.set_shader_parameter("surface_metallic", float(source.get("metallic", 0)))
	result.set_shader_parameter("instanced", instanced)
	if not proxy:
		var surface = _bindings(handle).get("surface", {})
		result.set_shader_parameter("relief_m", float(surface.get("relief_m", 0)))
		result.set_shader_parameter("ripple_m", maxf(0.0, float(surface.get("ripple_m", 0))))
		result.set_shader_parameter(
			"surface_metallic", float(surface.get("metallic", source.get("metallic", 0)))
		)
		result.set_shader_parameter(
			"surface_roughness", float(surface.get("roughness", source.get("roughness", 0.7)))
		)
		var hash = str(surface.get("albedo", ""))
		result.set_meta("albedo_hash", hash)
		result.set_shader_parameter("texture_m", maxf(0.01, float(surface.get("tile_m", 1))))
		result.set_shader_parameter(
			"texture_strength", clampf(float(surface.get("strength", 1)), 0, 1)
		)
		result.set_shader_parameter("texture_tint", bool(surface.get("tint", false)))
		result.set_shader_parameter("stochastic_surface", bool(surface.get("stochastic", false)))
		result.set_shader_parameter("world_surface", bool(surface.get("world", false)))
		var texture = assets.ensure_texture(hash)
		if texture:
			result.set_shader_parameter("surface_albedo", texture)
			result.set_shader_parameter("textured", true)
	return result


func display_bounds(handle: String) -> AABB:
	var row = protocol.entities[handle]
	if assets.summary(row.asset).is_empty():
		# Neutral half-metre marker, never presented as a measured dimension.
		return AABB(Vector3(-0.25, 0, -0.25), Vector3(0.5, 0.5, 0.5))
	return assets.bounds(row.asset)


func _group_key(handle: String, index: int, lod: int, binding: Dictionary) -> String:
	var material_id = int(
		metadata.get(handle, {}).get("material", _model(handle).get("material", 0))
	)
	var geometry = str(assets.summary(protocol.entities[handle].asset).geometry)
	var key = geometry + ":" + str(lod) + ":" + str(material_id) + ":" + str(index)
	key += ":" + JSON.stringify(binding.get("surface", {}))
	key += ":" + JSON.stringify(binding.get("horizon", {}))
	if binding.has("horizon"):
		var row = protocol.entities[handle]
		var values = binding.horizon.repeat
		var step = row.rotation * Vector3(values[0], values[1], values[2])
		if step.length_squared() > 0.01:
			var phase = row.position - step * floorf(row.position.dot(step) / step.length_squared())
			key += ":" + str(phase.snapped(Vector3.ONE * 0.001)) + ":" + str(row.rotation)
	return key


## The replication cell that holds a view-space point. Batches are kept per cell so that the
## camera and every shadow pass can skip the batches outside their reach.
func _cell(point: Vector3) -> Vector2i:
	var server = Protocol.to_server(point)
	return Vector2i(floori(server.x / protocol.cell_m), floori(server.y / protocol.cell_m))


func _join_group(handle: String, part: Dictionary, key: String, drawing: Dictionary) -> void:
	var lod = drawing.lod
	if not groups.has(key):
		var multi = MultiMesh.new()
		multi.transform_format = MultiMesh.TRANSFORM_3D
		multi.use_custom_data = true
		multi.use_colors = true
		multi.mesh = part.component.mesh
		var node = MultiMeshInstance3D.new()
		node.multimesh = multi
		node.layers = part.layer
		node.material_override = _make_material(handle, part.transparent, true, lod < 0)
		node.cast_shadow = GeometryInstance3D.SHADOW_CASTING_SETTING_ON
		add_child(node)
		groups[key] = {
			"node": node,
			"multi": multi,
			"handles": [],
			"capacity": 0,
			"horizon": drawing.binding.get("horizon", {}) if lod >= 0 else {},
			"component": part.component.transform,
			"name": part.component.name
		}
		if not groups[key].horizon.is_empty():
			horizon_groups[key] = true
	var group = groups[key]
	group.handles.append(handle)
	if group.handles.size() > group.capacity:
		group.capacity = maxi(8, group.capacity * 2)
		group.multi.instance_count = group.capacity
		for member in group.handles:
			dirty[member] = true
	group.multi.visible_instance_count = group.handles.size()
	part.group = key
	part.slot = group.handles.size() - 1


func _leave_group(handle: String, part: Dictionary) -> void:
	var group = groups[part.group]
	var last = group.handles.pop_back()
	if last != handle:
		group.handles[part.slot] = last
		for other in draws[last].parts:
			if other.get("group", "") == part.group:
				other.slot = part.slot
		dirty[last] = true
	group.multi.visible_instance_count = group.handles.size()
	if group.handles.is_empty():
		group.node.queue_free()
		groups.erase(part.group)
		horizon_groups.erase(part.group)
		if _horizon_nodes.has(part.group):
			_horizon_nodes[part.group].queue_free()
			_horizon_nodes.erase(part.group)


func _batch_key(part: Dictionary, cell) -> String:
	var key: String = part.base
	if part.layer != 1:
		key += ":fixture" + str(part.layer)
	return key if cell == null else key + ":" + str(cell)


## A batched object that crosses into another cell moves to that cell's batches.
func _follow_cell(handle: String, transform: Transform3D) -> void:
	var draw = draws[handle]
	var cell = null if draw.cell == null else _cell(transform.origin)
	if cell == draw.cell:
		return
	draw.cell = cell
	for part in draw.parts:
		if part.has("base"):
			_leave_group(handle, part)
			_join_group(handle, part, _batch_key(part, cell), draw)


func _create(handle: String) -> bool:
	if not protocol.entities.has(handle):
		return true
	var row = protocol.entities[handle]
	var wanted = _desired_lod(handle)
	assets.ensure(row.asset, wanted)
	var lod = assets.available_lod(row.asset, wanted)
	var box = display_bounds(handle)
	var meshes: Array
	if lod < 0:
		meshes = [
			{
				"name": "",
				"mesh": _proxy_mesh,
				"transform": Transform3D(Basis.IDENTITY.scaled(box.size), box.get_center())
			}
		]
	else:
		meshes = assets.cache[row.asset].meshes[lod]
	var material = PROXY_MATERIAL if lod < 0 else _material(handle)
	var base_alpha = _color(material.get("color", [1, 1, 1, 1])).a
	var probe = box.get_center()
	var drawing = {
		"parts": [],
		"asset": row.asset,
		"material": material,
		"light": null,
		"lod": lod,
		"wanted": wanted,
		"loading":
		"" if lod >= 0 else ("neutral" if assets.summary(row.asset).is_empty() else "measured"),
		"pixels": _pixels(handle),
		"placed_ms": 0,
		"ambient_probe": probe,
		"cell": null
	}
	var binding = _bindings(handle)
	# Horizon scenery repeats along a line, and loading boxes are brief; neither splits by cell.
	if lod >= 0 and not binding.has("horizon"):
		drawing.cell = _cell(Protocol.to_view(row.position))
	drawing.binding = binding
	drawing.albedo = str(binding.get("surface", {}).get("albedo", ""))
	drawing.states = row.states.duplicate()
	if binding.has("zone"):
		var zone = binding.zone
		var shape = zone.get("shape", {})
		var offset = shape.get("offset", [0, 0, 0])
		var size = shape.get("size", [0, 0, 0])
		var half = Vector3(size[0], size[2], size[1]) * 0.5
		if shape.get("kind", "") == "sphere":
			half = Vector3.ONE * float(shape.get("radius", 0))
		zones[handle] = {
			"ambient": zone.get("ambient", 0.0),
			"priority": float(zone.get("priority", 0)),
			"kind": str(shape.get("kind", "")),
			"offset": Protocol.to_view(Vector3(offset[0], offset[1], offset[2])),
			"half": half,
			"lux": 0.0,
		}
		_zone_order.append(handle)
		_zone_order.sort_custom(
			func(left, right):
				if zones[left].priority != zones[right].priority:
					return zones[left].priority > zones[right].priority
				var a = str(left).trim_prefix("o:").split(".")
				var b = str(right).trim_prefix("o:").split(".")
				return int(a[0]) < int(b[0]) if a[1] == b[1] else int(a[1]) < int(b[1])
		)
		for member in draws:
			dirty[member] = true
	var layer: int = _fixture_layers.get(handle, 1) if lod >= 0 else 1
	for index in meshes.size():
		var component = meshes[index]
		var visual = _visual(handle, component.name)
		var transparent = base_alpha * visual.tint.a < 0.995
		if transparent and lod >= 0:
			var mesh_node = MeshInstance3D.new()
			mesh_node.mesh = component.mesh
			mesh_node.layers = layer
			mesh_node.material_override = _make_material(handle, true, false)
			add_child(mesh_node)
			drawing.parts.append(
				{"node": mesh_node, "component": component, "transparent": true, "visual": visual}
			)
		else:
			# All loading boxes share one mesh and material. Their measured bounds,
			# tint and pose are already per-instance data.
			var part = {
				"component": component, "transparent": transparent, "visual": visual, "layer": layer
			}
			var key = "proxy"
			if lod >= 0:
				key = _group_key(handle, index, lod, binding)
				part.base = key
				key = _batch_key(part, drawing.cell)
			_join_group(handle, part, key, drawing)
			drawing.parts.append(part)
	if binding.has("light"):
		var lamp := FixtureLight.create(binding, box, lod >= 0)
		if binding.has("horizon"):
			lamp.light_cull_mask &= ~_horizon_lighting.LAYER
		lamp.light_color = _color(binding.light.get("color", [1, 0.8, 0.55]))
		lamp.shadow_enabled = false
		add_child(lamp)
		drawing.light = lamp
		_lamps[handle] = lamp
		_lamps_changed = true
	draws[handle] = drawing
	if not _drawn_by_asset.has(row.asset):
		_drawn_by_asset[row.asset] = {}
	_drawn_by_asset[row.asset][handle] = true
	if not drawing.loading.is_empty():
		_loading[drawing.loading] += 1
	dirty[handle] = true
	return true


## Authored visual continuation outside the actual instances. No extra game objects or collision.
func _update_horizons() -> void:
	_place_terrain()
	_horizon_lighting.update(_lamps, draws, transforms)
	_horizon_lighting.place(self, _horizon_nodes)


func forget(handle: String) -> void:
	remove(handle)
	headings.erase(handle)


func remove(handle: String) -> void:
	if draws.has(handle):
		for part in draws[handle].parts:
			if part.has("node"):
				part.node.queue_free()
			else:
				_leave_group(handle, part)
		if draws[handle].light:
			draws[handle].light.queue_free()
			_lamps.erase(handle)
			_lamps_changed = true
		if not draws[handle].loading.is_empty():
			_loading[draws[handle].loading] -= 1
		var users: Dictionary = _drawn_by_asset[draws[handle].asset]
		users.erase(handle)
		if users.is_empty():
			_drawn_by_asset.erase(draws[handle].asset)
		draws.erase(handle)
	transforms.erase(handle)
	if zones.erase(handle):
		_zone_order.erase(handle)
		_zone_transforms.erase(handle)
		for member in draws:
			dirty[member] = true
	dirty.erase(handle)
	moving.erase(handle)
	running.erase(handle)
	pending.erase(handle)


## Only lit lamps cast shadows, and only the nearest few: each shadow is six more scene renders.
func _choose_lamp_shadows() -> void:
	var lit = _lamps.keys().filter(func(h): return _lamps[h].light_energy > 0)
	var away = func(h): return _lamps[h].position.distance_squared_to(camera_position)
	lit.sort_custom(func(a, b): return away.call(a) < away.call(b))
	var casting = lit.slice(0, LAMP_SHADOWS_MAX) if shadows_enabled else []
	var layers := LampShadows.fixture_layers(self, casting)
	for handle in _fixture_layers.merged(layers):
		var layer: int = layers.get(handle, 1)
		if draws.has(handle) and layer != _fixture_layers.get(handle, 1):
			_set_fixture_layer(handle, layer)
	_fixture_layers = layers
	for handle in _lamps:
		var lamp = _lamps[handle]
		var mask: int = 0xfffff & ~int(layers.get(handle, 0))
		if lamp.shadow_caster_mask != mask:
			lamp.shadow_caster_mask = mask
		if lamp.shadow_enabled != casting.has(handle):
			lamp.shadow_enabled = casting.has(handle)


func _set_fixture_layer(handle, layer: int) -> void:
	var draw = draws[handle]
	if draw.lod < 0:
		return
	for part in draw.parts:
		if part.has("node"):
			part.node.layers = layer
		else:
			_leave_group(handle, part)
			part.layer = layer
			_join_group(handle, part, _batch_key(part, draw.cell), draw)
	dirty[handle] = true


## Outdoor light falls on the ground as it does on objects; lamps add to it.
func set_world_lighting(lux: float, direction: Vector3) -> void:
	if lux != world_ambient_lux:
		for handle in draws:
			dirty[handle] = true
	world_ambient_lux = lux
	sun.illuminate(Protocol.to_view(direction), maxf(0.0, lux) * _light_exposure())
	_ground_material().set_shader_parameter("object_data", Color(0, 0, 0, daylight()))


func daylight() -> float:
	return _exposed(world_ambient_lux)


## Use a ground depth estimate with a minimum slope to retain detail near the horizon.
func update_camera_view(camera: Camera3D) -> void:
	camera_position = camera.position
	sun.fit_camera(camera)


func _light_exposure() -> float:
	return meter.multiplier(world_ambient_lux, exposure_lux)


func _ground_material() -> ShaderMaterial:
	if not _ground:
		_ground = ShaderMaterial.new()
		_ground.shader = _opaque_shader
		_ground.set_shader_parameter("instanced", false)
		_ground.set_shader_parameter("terrain_surface", true)
		_ground.set_shader_parameter("object_data", Color(0, 0, 0, daylight()))
	return _ground


## The terrain wears the surface of the model the world's ground setting names.
func set_world_ground(ground) -> void:
	var row = ground if ground is Dictionary else {}
	var finish = materials.get(int(row.get("material", 0)), {})
	var color = _color(finish.get("color", [0.45, 0.42, 0.38, 1]))
	GroundSurface.dress(_ground_material(), row.get("surface", {}), finish, color, assets)


func _exposed(lux: float) -> float:
	return clampf(lux / (maxf(0, lux) + exposure_lux), 0.015, 1.0)


func _ambient(position: Vector3) -> float:
	var lux = world_ambient_lux
	for handle in _zone_order:
		if not _zone_transforms.has(handle):
			continue
		var zone = zones[handle]
		var box = zone.world_box
		if not box.has_point(position):
			continue
		var local = _zone_transforms[handle] * position - zone.offset
		var inside = false
		if zone.kind == "box":
			var half = zone.half
			inside = (
				absf(local.x) <= half.x and absf(local.y) <= half.y and absf(local.z) <= half.z
			)
		elif zone.kind == "sphere":
			inside = local.length_squared() <= zone.half.x * zone.half.x
		if inside:
			lux = zone.lux
			break
	return _exposed(lux)


func _process(delta: float) -> void:
	if not protocol:
		return
	var began = Time.get_ticks_usec()
	var camera = get_viewport().get_camera_3d()
	_focal_px = (
		get_viewport().get_visible_rect().size.y * 0.5 / tan(deg_to_rad(camera.fov) * 0.5)
		if camera
		else 0.0
	)
	_lod_timer += delta
	_lod_full_timer += delta
	_check_lods()
	for handle in pending.keys():
		if _create(handle):
			pending.erase(handle)
	var now = Time.get_ticks_msec()
	for handle in _zone_order:
		var pose = protocol.sample(handle, now)
		var zone = zones[handle]
		_zone_transforms[handle] = pose.affine_inverse()
		zone.world_box = pose * AABB(zone.offset - zone.half, zone.half * 2)
		zone.lux = _value(handle, zone.ambient)
	for handle in moving.keys():
		if not draws.has(handle) or not protocol.entities.has(handle):
			moving.erase(handle)
			continue
		var draw = draws[handle]
		var settled = now - protocol.entities[handle].get("receive_ms", now) > 350
		# Small things on screen are redrawn less often; a settled one gets its last pose.
		var interval = minf(MOVE_MAX_MS, MOVE_PIXEL_MS / maxf(draw.pixels, 0.001))
		if not dirty.has(handle) and (settled or now - draw.placed_ms >= interval):
			draw.placed_ms = now
			_move(handle, now, delta)
		if settled:
			moving.erase(handle)
	# A process changes slowly; its draw follows a few times a second without messages.
	_running_timer += delta
	if _running_timer >= 0.5:
		_running_timer = 0
		for handle in running.keys():
			if draws.has(handle) and protocol.entities.has(handle) and not dirty.has(handle):
				_rerun(handle, now)
	# A refresh can move another object's slot, which marks that object dirty again.
	while not dirty.is_empty():
		var batch = dirty.keys()
		dirty.clear()
		for handle in batch:
			if draws.has(handle) and protocol.entities.has(handle):
				_refresh(handle, now, delta)
	if meter.meter(_lamps, draws, delta):
		var exposure := _light_exposure()
		for h in _lamps:
			_lamps[h].light_energy = draws[h].candela * exposure
		sun.illuminate(sun.basis.z, world_ambient_lux * exposure)
	if _lamps_changed:
		_lamps_changed = false
		_choose_lamp_shadows()
	_line_timer += delta
	if _line_timer > 0.15:
		_line_timer = 0
		_debug_lines()
		_update_horizons()
	frame_ms = (Time.get_ticks_usec() - began) * 0.001


## Full update: bindings, states, tint and transform.
func _refresh(handle: String, now: int, delta: float) -> void:
	var draw = draws[handle]
	var row = protocol.entities[handle]
	if draw.asset != row.asset:
		remove(handle)
		pending[handle] = true
		return
	running.erase(handle)
	for state in row.states.values():
		if Protocol.running(state):
			running[handle] = true
	if draw.states != row.states:
		draw.states = row.states.duplicate()
		var base_alpha = _color(draw.material.get("color", [1, 1, 1, 1])).a
		for part in draw.parts:
			part.visual = _visual(handle, part.component.name)
			if (base_alpha * part.visual.tint.a < 0.995) != part.transparent:
				remove(handle)
				pending[handle] = true
				return
	var transform = _pose(handle, draw.binding, now, delta)
	_follow_cell(handle, transform)
	draw.ambient = _ambient(transform * draw.ambient_probe)
	for part in draw.parts:
		_place(part, transform, draw.ambient, true)
	if draw.light:
		var light = draw.binding.light
		draw.light.transform = transform * draw.light.get_meta("mount")
		var candela = maxf(0, _value(handle, light.get("intensity", 0.0)))
		if (candela > 0) != (draw.light.light_energy > 0):
			_lamps_changed = true
		draw.candela = candela
		draw.light.light_energy = candela * _light_exposure()
		draw.light.visible = candela > 0


## A running process changes bindings only; the pose stays where it was drawn.
func _rerun(handle: String, now: int) -> void:
	var draw = draws[handle]
	var transform = transforms.get(handle, protocol.sample(handle, now))
	for part in draw.parts:
		part.visual = _visual(handle, part.component.name)
		_place(part, transform, draw.ambient, true)


## Between updates a moving object only needs its interpolated transform.
func _move(handle: String, now: int, delta: float) -> void:
	var draw = draws[handle]
	var transform = _pose(handle, draw.binding, now, delta)
	var lit = false
	if (
		transform.origin.distance_squared_to(draw.get("checked_at", Vector3.INF))
		> (MOVE_RECHECK_M * MOVE_RECHECK_M)
	):
		draw.checked_at = transform.origin
		_follow_cell(handle, transform)
		var ambient = _ambient(transform * draw.ambient_probe)
		lit = absf(ambient - draw.get("ambient", -1.0)) > 0.002
		if lit:
			draw.ambient = ambient
	for part in draw.parts:
		_place(part, transform, draw.ambient, lit)
	if draw.light:
		draw.light.transform = transform * draw.light.get_meta("mount")


func _pose(handle: String, binding: Dictionary, now: int, delta: float) -> Transform3D:
	var face_motion = binding.get("face_motion", false)
	var transform = protocol.sample(handle, now, not face_motion)
	if face_motion:
		var direction = protocol.motion(handle, now)
		# Ignore drift under 2 cm per quarter second; it is mostly rounding.
		if direction.length_squared() > 0.0004:
			var up = Vector3.UP if absf(direction.normalized().y) < 0.98 else Vector3.FORWARD
			var goal = Quaternion(Basis.looking_at(direction, up))
			headings[handle] = (
				headings[handle].slerp(goal, 1 - exp(-delta * 6)) if headings.has(handle) else goal
			)
		if headings.has(handle):
			transform.basis = Basis(headings[handle])
	transforms[handle] = transform
	return transform


func _place(part: Dictionary, transform: Transform3D, ambient: float, lit: bool) -> void:
	var visual = part.visual
	var pose = transform * part.component.transform
	if visual.height < 1:
		# Drawn shorter about the model's base (Z=0), which stays on the ground.
		pose = (
			transform
			* Transform3D(Basis.from_scale(Vector3(1, visual.height, 1)))
			* part.component.transform
		)
	if not visual.visible:
		pose.basis = Basis.IDENTITY.scaled(Vector3.ZERO)
	var custom = Color(visual.emission, 0, 0, ambient)
	if part.has("node"):
		part.node.transform = pose
		if lit:
			part.node.material_override.set_shader_parameter("object_tint", visual.tint)
			part.node.material_override.set_shader_parameter("object_data", custom)
	else:
		var multi = groups[part.group].multi
		multi.set_instance_transform(part.slot, pose)
		if lit:
			multi.set_instance_custom_data(part.slot, custom)
			multi.set_instance_color(part.slot, visual.tint)


func _debug_lines() -> void:
	var mesh = ImmediateMesh.new()
	mesh.surface_begin(Mesh.PRIMITIVE_LINES)
	var count = 0
	for handle in transforms if show_bounds else ([selected] if transforms.has(selected) else []):
		var box = display_bounds(handle)
		if box.size.length_squared() == 0:
			continue
		mesh.surface_set_color(
			Color(1, 0.76, 0.35, 0.95) if handle == selected else Color(0.3, 0.8, 0.8, 0.35)
		)
		for edge in [
			[0, 1],
			[0, 2],
			[0, 4],
			[1, 3],
			[1, 5],
			[2, 3],
			[2, 6],
			[3, 7],
			[4, 5],
			[4, 6],
			[5, 7],
			[6, 7]
		]:
			mesh.surface_add_vertex(transforms[handle] * box.get_endpoint(edge[0]))
			mesh.surface_add_vertex(transforms[handle] * box.get_endpoint(edge[1]))
			count += 2
	if show_cells:
		mesh.surface_set_color(Color(0.3, 0.7, 0.8, 0.25))
		for cell in protocol.cells:
			if cell.x == 32767:
				continue
			var x = cell.x * protocol.cell_m
			var y = cell.y * protocol.cell_m
			for edge in [
				[Vector3(x, y, 0.025), Vector3(x + protocol.cell_m, y, 0.025)],
				[Vector3(x, y, 0.025), Vector3(x, y + protocol.cell_m, 0.025)]
			]:
				mesh.surface_add_vertex(Protocol.to_view(edge[0]))
				mesh.surface_add_vertex(Protocol.to_view(edge[1]))
				count += 2
	if surveying:
		for plot in plots:
			var b = plot.bounds
			var corners = [
				Vector3(b[0], b[1], 0.05),
				Vector3(b[2], b[1], 0.05),
				Vector3(b[2], b[3], 0.05),
				Vector3(b[0], b[3], 0.05)
			]
			mesh.surface_set_color(
				Color.WHITE if int(plot.plot) == selected_plot else plot_color(plot)
			)
			for index in 4:
				mesh.surface_add_vertex(Protocol.to_view(corners[index]))
				mesh.surface_add_vertex(Protocol.to_view(corners[(index + 1) % 4]))
				count += 2
	mesh.surface_set_color(Color(0.4, 0.9, 0.6, 0.7))
	for line in debug_segments:
		for point in line:
			mesh.surface_add_vertex(Protocol.to_view(Vector3(point[0], point[1], point[2])))
			count += 1
	if count == 0:
		mesh.surface_add_vertex(Vector3.ZERO)
		mesh.surface_add_vertex(Vector3.ZERO)
	mesh.surface_end()
	_lines.mesh = mesh


## Plot records from a land listing; labels exist only while the overlay shows.
func set_plots(rows: Array) -> void:
	plots = rows
	for label in _plot_labels:
		label.queue_free()
	_plot_labels.clear()
	if not surveying:
		return
	for plot in rows:
		var b = plot.bounds
		var label = Label3D.new()
		if plot.get("kind") == "street":
			label.text = "STREET %d" % int(plot.plot)
		elif plot.get("kind") == "alley":
			label.text = "PUBLIC %d" % int(plot.plot)
		elif plot.get("build_open", false) and plot.get("owner") == "p:0":
			label.text = "SANDBOX %d" % int(plot.plot)
		else:
			label.text = (
				"PLOT %d\nX %.0f … %.0f\nY %.0f … %.0f" % [int(plot.plot), b[0], b[2], b[1], b[3]]
			)
		label.billboard = BaseMaterial3D.BILLBOARD_ENABLED
		label.pixel_size = 0.08
		label.font_size = 30
		label.outline_size = 10
		label.no_depth_test = true
		label.modulate = plot_color(plot).lightened(0.3)
		label.position = Protocol.to_view(Vector3((b[0] + b[2]) / 2.0, (b[1] + b[3]) / 2.0, 0.5))
		add_child(label)
		_plot_labels.append(label)


static func plot_color(plot: Dictionary) -> Color:
	if plot.has("for_sale"):
		return Color(0.45, 0.95, 0.55, 0.9)
	if plot.get("kind") == "street":
		return Color(0.62, 0.72, 0.82, 0.82)
	if plot.get("kind") == "alley":
		return Color(0.3, 0.76, 1.0, 0.9)
	if plot.get("build_open", false) and plot.get("owner") == "p:0":
		return Color(0.82, 0.55, 1.0, 0.95)
	if str(plot.get("owner", "p:0")) == "p:0":
		return Color(0.55, 0.65, 0.75, 0.7)
	return Color(1, 0.72, 0.3, 0.9)


## The plot under a ray where it meets the ground, or 0.
func plot_at(origin: Vector3, direction: Vector3) -> int:
	if direction.y > -0.0001:
		return 0
	var ground = Protocol.to_server(origin - direction * (origin.y / direction.y))
	for plot in plots:
		var b = plot.bounds
		if ground.x >= b[0] and ground.x < b[2] and ground.y >= b[1] and ground.y < b[3]:
			return int(plot.plot)
	return 0


## Nearest hit first. A box around the camera counts only after everything in front of it,
## so glass the camera is inside never hides what it contains. Picking again at the
## selected object returns the next one behind it.
func pick(origin: Vector3, direction: Vector3, include_transparent: bool, after = "") -> String:
	var hits = []
	for handle in transforms:
		if not include_transparent and _color(_material(handle).get("color", [1, 1, 1, 1])).a < 0.5:
			continue
		var inverse = transforms[handle].affine_inverse()
		var local = inverse * origin
		var bounds = display_bounds(handle)
		var hit = bounds.intersects_ray(local, inverse.basis * direction)
		if hit is Vector3:
			var distance = origin.distance_to(transforms[handle] * hit)
			hits.append([1 if bounds.has_point(local) else 0, distance, handle])
	if hits.is_empty():
		return ""
	hits.sort()
	for index in hits.size():
		if hits[index][2] == after:
			return hits[(index + 1) % hits.size()][2]
	return hits[0][2]
