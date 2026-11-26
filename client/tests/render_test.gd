extends SceneTree
## Labelled renderer fixture: real baked mesh, synthetic wire rows, no server/game claim.

const Stream = preload("res://protocol.gd")
const Cache = preload("res://assets.gd")
const View = preload("res://world_view.gd")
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
	var args = OS.get_cmdline_user_args()
	if args.is_empty():
		push_error("Provide an actual baked asset directory after --")
		quit(1)
		return
	var directory = args[0]
	var manifest = JSON.parse_string(FileAccess.get_file_as_string(directory + "/manifest.json"))
	var hash = str(manifest.hash)
	# The server's description of the asset (S6.2), built as read_assets does.
	var summary = {
		"geometry": manifest.geometry_hash,
		"pack": manifest.get("parent_asset", hash),
		"bounds": manifest.bounds,
		"triangles": manifest.lods.map(func(lod): return lod.triangles),
		"bindings": manifest.bindings,
	}
	var cache = Cache.new()
	root.add_child(cache)
	var lods = {}
	for lod in 3:
		var document = GLTFDocument.new()
		var state = GLTFState.new()
		check(
			(
				document.append_from_buffer(
					FileAccess.get_file_as_bytes(directory + "/lod%d.glb" % lod), "", state
				)
				== OK
			),
			"actual baked LOD%d import" % lod
		)
		var scene = document.generate_scene(state)
		var components: Array = []
		cache._collect(scene, Transform3D.IDENTITY, components)
		scene.free()
		lods[lod] = components
	var meshes = lods[2]
	cache.cache[hash] = {"status": "ready", "summary": summary, "meshes": lods, "wanted": {}}
	var other_hash = hash.sha256_text()
	cache.cache[other_hash] = {
		"status": "ready", "summary": summary.duplicate(true), "meshes": lods, "wanted": {}
	}
	check(not meshes.is_empty(), "real baked triangles present")
	var stream = Stream.new()
	var view = View.new()
	root.add_child(view)
	view.setup(stream, cache)
	view.camera_position = Vector3(0, 10000, 0)
	view.materials[7] = {"color": [0.6, 0.4, 0.2, 1], "roughness": 0.6}
	view.terms["arbitrary.pigment"] = {"id": 2}
	view.terms["arbitrary.alpha"] = {"id": 3}
	view.models[9] = {
		"bindings":
		{
			"render":
			[
				{
					"term": "arbitrary.pigment",
					"property": "color",
					"colors": [[0, 0, 0, 1], [1, 0.5, 0, 1]]
				},
				{"term": "arbitrary.alpha", "property": "opacity"}
			]
		}
	}
	for index in 1000:
		var handle = "o:%d.1" % (index + 1)
		stream.entities[handle] = {
			"asset": hash if index % 2 == 0 else other_hash,
			"states": {2: 0.5, 3: 1.0},
			"position": Vector3(index % 40, index / 40, 0),
			"rotation": Quaternion.IDENTITY,
			"samples": [],
			"receive_ms": Time.get_ticks_msec()
		}
		view.metadata[handle] = {"model": 9, "material": 7}
		view.invalidate(handle)
	var began = Time.get_ticks_usec()
	view._process(0.016)
	check(view.draws.size() == 1000, "all ordinary objects rendered")
	check(
		view.groups.size() == meshes.size() * 2,
		"identical measured geometry batches across distinct asset identities, once per cell"
	)
	check(
		view._visual("o:1.1", meshes[0].name).tint.is_equal_approx(Color(0.5, 0.25, 0, 1)),
		"arbitrary term controls authored color"
	)
	stream.entities["o:1.1"].states[3] = 0.4
	view.invalidate("o:1.1")
	view._process(0.016)
	view._process(0.016)
	check(
		view.draws["o:1.1"].parts[0].transparent, "opacity crossing rebuilds correct render class"
	)
	check(
		(
			view.draws["o:1.1"].parts[0].node.cast_shadow
			== GeometryInstance3D.SHADOW_CASTING_SETTING_ON
		),
		"transparent geometry still participates in shadow casting"
	)
	view.remove("o:2.1")
	check(view.draws.size() == 999, "ordinary deletion removes only one object")
	# Cell (0, 0) holds x 0..31 of each of 25 rows; o:1.1 left for glass and o:2.1 is gone.
	var remaining = view.groups[view.draws["o:3.1"].parts[0].group]
	check(remaining.handles.size() == 798, "batch swap-removal preserves slots")
	check(view.draws["o:3.1"].lod == 2, "distant objects use actual low-detail geometry")
	view.selected = "o:3.1"
	view._process(0.5)
	check(view.draws["o:3.1"].lod == 0, "selected object upgrades to actual full-detail geometry")
	var old_batch = view.draws["o:3.1"].parts[0].group
	stream.entities["o:3.1"].position.x = 70
	view.invalidate("o:3.1")
	view._process(0.016)
	var new_batch = view.draws["o:3.1"].parts[0].group
	check(
		(
			new_batch != old_batch
			and view.groups[new_batch].handles.has("o:3.1")
			and not view.groups.get(old_batch, {"handles": []}).handles.has("o:3.1")
		),
		"an object that crosses into another cell moves to that cell's batch"
	)
	stream.entities["o:4.1"].states[2] = 0.8
	view.invalidate("o:4.1")
	view._process(0.016)
	var part = view.draws["o:4.1"].parts[0]
	check(
		is_equal_approx(part.visual.tint.r, 0.8),
		"cached drawing updates its submitted color after an authoritative state change"
	)
	for index in 2:
		var handle = "o:%d.1" % (1001 + index)
		var model = 10 + index
		view.models[model] = {
			"bindings":
			{
				"zone":
				{
					"ambient": 120 if index == 0 else 2,
					"priority": index,
					"shape": {"kind": "box", "size": [10, 10, 10], "offset": [0, 0, 0]},
				}
			}
		}
		stream.entities[handle] = {
			"asset": hash,
			"states": {},
			"position": Vector3.ZERO,
			"rotation": Quaternion.IDENTITY,
			"samples": [],
			"receive_ms": Time.get_ticks_msec()
		}
		view.metadata[handle] = {"model": model, "material": 7}
		view.invalidate(handle)
	view._process(0.016)
	check(
		is_equal_approx(view._ambient(Vector3.ZERO), 0.2),
		"highest containing authored zone controls exposure"
	)
	check(
		view._ambient(Vector3(30, 0, 0)) < 0.2,
		"zone influence respects its actual transformed volume"
	)
	var texture_hash = "surface fixture".sha256_text()
	view.models[12] = {
		"bindings":
		{
			"surface":
			{
				"albedo": texture_hash,
				"tile_m": 2,
				"stochastic": true,
				"world": true,
				"metallic": 0.23,
				"ripple_m": 0.034
			}
		}
	}
	view.remove("o:4.1")
	view.metadata["o:4.1"].model = 12
	view.invalidate("o:4.1")
	view._process(0.016)
	var textured_group = view.draws["o:4.1"].parts[0].group
	check(
		textured_group != view.draws["o:5.1"].parts[0].group,
		"one shared mesh with different surface bindings has separate render batches"
	)
	var material = view.groups[textured_group].node.material_override
	check(
		material.get_shader_parameter("stochastic_surface"),
		"authored finish enables blended patches"
	)
	check(
		material.get_shader_parameter("world_surface"),
		"adjacent roof pieces share world projection"
	)
	check(
		is_equal_approx(material.get_shader_parameter("surface_metallic"), 0.23),
		"surface finish overrides the material's metal response"
	)
	check(
		is_equal_approx(material.get_shader_parameter("ripple_m"), 0.034),
		"water uses its authored ripple amplitude"
	)
	var still_group = view.draws["o:5.1"].parts[0].group
	check(
		is_zero_approx(
			view.groups[still_group].node.material_override.get_shader_parameter("ripple_m")
		),
		"a surface without ripples stays still"
	)
	var texture = ImageTexture.create_from_image(Image.create(4, 4, true, Image.FORMAT_RGB8))
	cache.textures[texture_hash] = {"status": "ready", "texture": texture}
	cache.texture_loaded.emit(texture_hash)
	check(material.get_shader_parameter("textured"), "arriving texture updates a live material")
	check(
		material.get_shader_parameter("surface_albedo") == texture,
		"the shared texture is installed without replacing geometry"
	)
	check(is_equal_approx(material.get_shader_parameter("texture_m"), 2), "authored metre scale")
	view.add_terrain({"tile_m": 256, "tiles": [[0, 0]]})
	var ground = view._ground_material()
	check(ground.get_shader_parameter("terrain_surface"), "terrain uses world-space sampling")
	check(
		not ground.get_shader_parameter("textured"),
		"terrain is bare until the world names a surface"
	)
	var normal_hash = "ground normal fixture".sha256_text()
	var patch_hash = "ground patch fixture".sha256_text()
	view.set_world_ground(
		{
			"model": 12,
			"material": 7,
			"surface":
			{"albedo": texture_hash, "normal": normal_hash, "patches": patch_hash, "tile_m": 1.4}
		}
	)
	check(ground.get_shader_parameter("textured"), "terrain uses an already loaded world surface")
	check(is_equal_approx(ground.get_shader_parameter("texture_m"), 1.4), "terrain metre scale")
	check(not ground.get_shader_parameter("has_normal_map"), "a missing image waits for its fetch")
	for image_hash in [normal_hash, patch_hash]:
		cache.textures[image_hash] = {"status": "ready", "texture": texture}
		cache.texture_loaded.emit(image_hash)
	check(
		(
			ground.get_shader_parameter("has_normal_map")
			and ground.get_shader_parameter("has_patches")
		),
		"arriving terrain images update the live ground"
	)
	var revised_hash = "revised ground fixture".sha256_text()
	view.set_world_ground({"model": 12, "material": 7, "surface": {"albedo": revised_hash}})
	check(
		(
			not ground.get_shader_parameter("textured")
			and not ground.get_shader_parameter("has_patches")
		),
		"a revised ground surface replaces the old images without a reload"
	)
	cache.textures[revised_hash] = {"status": "ready", "texture": texture}
	cache.texture_loaded.emit(revised_hash)
	check(ground.get_shader_parameter("textured"), "the revised image appears when it arrives")
	view.models[12].bindings.horizon = {"repeat": [72, 0, 0]}
	view.remove("o:4.1")
	view.invalidate("o:4.1")
	view._process(0.2)
	var horizon_group = view.draws["o:4.1"].parts[0].group
	var horizon = view._horizon_nodes[horizon_group].multimesh
	check(horizon.instance_count > 20, "authored scenery extends to the horizon in both directions")
	var old_origin = view._horizon_nodes[horizon_group].position
	view.camera_position.x += 144
	view._update_horizons()
	check(
		is_equal_approx(view._horizon_nodes[horizon_group].position.x - old_origin.x, 144),
		"continuation follows camera without accumulating instances"
	)
	view.remove("o:4.1")
	check(
		not view._horizon_nodes.has(horizon_group),
		"removing the source also removes its continuation"
	)

	var afternoon = Vector3(-cos(deg_to_rad(18.0)), 0, sin(deg_to_rad(18.0)))
	view.set_world_lighting(120, afternoon)
	view.models[13] = {"bindings": {"light": {"intensity": 400.0, "site": [0, 0, 2.45]}}}
	view.remove("o:5.1")
	view.metadata["o:5.1"].model = 13
	view.invalidate("o:5.1")
	view._process(0.016)
	var lamp: OmniLight3D = view.draws["o:5.1"].light
	var sun: DirectionalLight3D = view.sun
	var eye = Camera3D.new()
	root.add_child(eye)
	eye.rotation.x = -0.27
	eye.position = eye.basis.z * 28
	view.update_camera_view(eye)
	var near_range = sun.directional_shadow_max_distance
	eye.position = eye.basis.z * 110
	view.update_camera_view(eye)
	check(
		(
			sun.directional_shadow_mode == DirectionalLight3D.SHADOW_ORTHOGONAL
			and near_range < sun.directional_shadow_max_distance
			and sun.directional_shadow_fade_start * sun.directional_shadow_max_distance > 110
		),
		"one sun shadow map covers the ground before the fade in the wide view"
	)
	eye.rotation.x = -1.45
	eye.position = eye.basis.z * 180
	view.update_camera_view(eye)
	check(
		sun.directional_shadow_fade_start * sun.directional_shadow_max_distance > 180,
		"survey height keeps the ground in shadow range"
	)
	var low_sun = View.Sunlight.clear_sky_irradiance(18.0)
	var noon = View.Sunlight.clear_sky_irradiance(90.0)
	check(
		absf(low_sun.x - 0.4643) < 0.001 and absf(noon.y - 0.0821) < 0.001,
		"clear-sky beam and overhead diffuse match the sea-level reference values"
	)
	check(
		(
			View.Sunlight.clear_sky_irradiance(-1.0) == Vector2.ZERO
			and View.Sunlight.clear_sky_irradiance(5.0).x < low_sun.x
			and low_sun.x < noon.x
		),
		"the solar beam weakens toward the horizon"
	)
	var lamp_on_ground = lamp.light_energy / pow(2.45, lamp.omni_attenuation)
	var sun_on_ground = sun.light_energy * sun.basis.z.y
	check(
		lamp_on_ground > 0 and sun_on_ground > 2.5 * lamp_on_ground and sun_on_ground < 0.5,
		"the low sun stays subdued and dominates a lamp at ground level"
	)
	check(lamp.shadow_enabled and sun.shadow_enabled, "both lights can cast shadows in daylight")
	check(
		sun.basis.z.is_equal_approx(Stream.to_view(afternoon)),
		"sun and shadows point to the supplied western sky"
	)
	view.set_world_lighting(0, Vector3(0, 0, -1))
	view._process(0.016)
	check(
		sun.light_energy == 0 and lamp.light_energy / pow(2.45, lamp.omni_attenuation) > 1.0,
		"night removes sunlight while a powered lamp stays lit"
	)
	check(lamp == view.draws["o:5.1"].light, "changing daylight preserves the loaded scene")
	view.set_world_lighting(120, afternoon)
	view.shadows_enabled = false
	check(
		not lamp.shadow_enabled and not sun.shadow_enabled, "graphics setting controls both lights"
	)
	view.shadows_enabled = true
	view.models[14] = {"bindings": {"light": {"intensity": 0.0, "site": [0, 0, 2.45]}}}
	for index in 3:
		var handle = "o:%d.1" % (6 + index)
		view.remove(handle)
		view.metadata[handle].model = 13 if index < 2 else 14
		view.invalidate(handle)
	# Lamps o:5.1 to o:8.1 stand 4 to 7 m along x; o:8.1 is switched off.
	view.camera_position = Vector3(0, 2.45, 0)
	view._process(0.016)
	var casting = []
	for index in 4:
		casting.append(view.draws["o:%d.1" % (5 + index)].light.shadow_enabled)
	check(
		casting == [true, true, false, false],
		"only the nearest lit lamps cast shadows, and an unlit lamp casts none"
	)
	# Give one lantern an opaque housing at the same pose as its glowing lens.
	var lens_center = Stream.to_server(view.display_bounds("o:5.1").get_center())
	view.models[15] = {
		"bindings":
		{
			"light": {"intensity": 400.0, "site": [lens_center.x, lens_center.y, lens_center.z]},
			"render": [{"term": 1, "property": "emission"}],
		}
	}
	view.remove("o:5.1")
	view.metadata["o:5.1"] = {"model": 15, "material": 7, "parent": "o:4.1"}
	stream.entities["o:4.1"].position = stream.entities["o:5.1"].position
	view.invalidate("o:4.1")
	view.invalidate("o:5.1")
	view.camera_position = Stream.to_view(stream.entities["o:5.1"].position + lens_center)
	view._process(0.5)
	var housing = view.draws["o:4.1"].parts[0]
	var housing_layer = view.groups[housing.group].node.layers
	var diffuser = view.draws["o:5.1"].light
	check(
		(
			housing_layer != 1
			and (diffuser.shadow_caster_mask & housing_layer) == 0
			and (diffuser.shadow_caster_mask & 1) != 0
			and (view.draws["o:6.1"].light.shadow_caster_mask & housing_layer) != 0
			and (view.sun.shadow_caster_mask & housing_layer) != 0
		),
		"the diffuser illuminates through its frame and nearby lamps still see the frame"
	)
	view.shadows_enabled = false
	check(view.groups[housing.group].node.layers == 1, "released frames rejoin the shared batch")
	view.shadows_enabled = true
	var face = View.FixtureLight.create(
		{"light": {"site": [0, 0, 0.01]}, "render": [{"property": "emission"}]},
		AABB(Vector3(-0.1, -0.01, -0.1), Vector3(0.2, 0.02, 0.2)),
		true
	)
	check(
		face is SpotLight3D and (-face.get_meta("mount").basis.z).is_equal_approx(Vector3.UP),
		"a recessed opal face lights the planted canopy above it"
	)
	var repeating = preload("res://horizon_lighting.gd").new()
	var sources = {"left": diffuser, "right": face}
	var descriptions = {
		"left": {"binding": {"horizon": {"repeat": [24, 0, 0]}}},
		"right": {"binding": {"horizon": {"repeat": [24, 0, 0]}}}
	}
	var poses = {"left": Transform3D.IDENTITY, "right": Transform3D.IDENTITY}
	face.position = diffuser.position + Vector3(24, 0, 0)
	repeating.update(sources, descriptions, poses)
	check(repeating.count == 1, "successive standards along one curb share a single row of light")
	face.position.z += 48
	repeating.update(sources, descriptions, poses)
	check(
		repeating.count == 2, "the opposite curb contributes its own row beyond the physical road"
	)
	face.free()
	var dark = view.meter.multiplier(0.0, view.exposure_lux)
	view.meter.subject = diffuser.position
	view.meter.meter(view._lamps, view.draws, 4.0)
	check(
		view.meter.multiplier(0.0, view.exposure_lux) < dark * 0.5,
		"the same exposure meter accounts for overlapping lights at the camera subject"
	)
	eye.make_current()
	view._process(0.016)
	var bounds = cache.bounds(hash)
	view.camera_position = (
		Vector3(10, 0, 0) + bounds.get_center() + Vector3(0, 0, bounds.size.length() * 1.5)
	)
	var baked = cache.cache[hash].summary.triangles
	cache.cache[hash].summary.triangles = [1, 1, 1]
	var sparse = view._desired_lod("o:11.1")
	cache.cache[hash].summary.triangles = [1e9, 1e9, 1]
	var dense = view._desired_lod("o:11.1")
	cache.cache[hash].summary.triangles = baked
	check(
		view._focal_px > 0 and sparse == 0 and dense == 2,
		"a mesh with more triangles than the pixels it covers draws a coarser level"
	)

	print(
		JSON.stringify(
			{
				"fixture": "real baked GLB renderer, synthetic rows",
				"checks": checks,
				"failures": failures,
				"objects": 1000,
				"total_ms": (Time.get_ticks_usec() - began) * 0.001,
				"asset": hash
			}
		)
	)
	quit(0 if failures == 0 else 1)
