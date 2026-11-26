extends SceneTree
## Real delayed HTTP pack/GLB import; summaries and entity rows are labelled fixtures.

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


## The server's description of an asset (S6.2), as read_assets builds it from the manifest.
func summary_of(store: String, hash: String) -> Dictionary:
	var manifest = JSON.parse_string(
		FileAccess.get_file_as_string(store + "/" + hash + "/manifest.json")
	)
	return {
		"geometry": manifest.geometry_hash,
		"pack": manifest.get("parent_asset", hash),
		"bounds": manifest.bounds,
		"triangles": manifest.lods.map(func(lod): return lod.triangles),
		"bindings": manifest.bindings,
	}


func answer_summaries(cache, store: String) -> void:
	var found = {}
	for hash in cache.take_summary_requests(256):
		found[hash] = summary_of(store, hash)
	if not found.is_empty():
		cache.add_summaries(found, [])


func _initialize() -> void:
	call_deferred("run")


func run() -> void:
	var arguments = OS.get_cmdline_user_args()
	var cache = Cache.new()
	cache.texture_max_side = 512
	cache.root_url = arguments[0]
	root.add_child(cache)
	var store = arguments[1]
	var hash = arguments[2]
	var stream = Stream.new()
	var view = View.new()
	root.add_child(view)
	view.setup(stream, cache)
	stream.entities["o:1.1"] = {
		"asset": hash,
		"states": {},
		"position": Vector3(10, 20, 3),
		"rotation": Quaternion.IDENTITY,
		"samples": [],
		"receive_ms": Time.get_ticks_msec()
	}
	view.invalidate("o:1.1")
	view._process(0.016)
	check(view.draws.has("o:1.1"), "loading entity is visible immediately")
	check(view.draws["o:1.1"].lod == -1, "neutral marker explicitly has no imported LOD")
	check(
		view.display_bounds("o:1.1").size == Vector3.ONE * 0.5,
		"summary pending uses documented neutral half-metre bounds"
	)
	check(
		cache.take_summary_requests(256) == [hash], "the view asks the server to describe its asset"
	)
	check(
		cache.take_summary_requests(256).is_empty(), "an outstanding description is not asked twice"
	)
	await create_timer(0.3).timeout
	cache.add_summaries({hash: summary_of(store, hash)}, [])
	view._process(0.016)
	check(not cache.summary(hash).is_empty(), "server description received")
	check(view.draws["o:1.1"].lod == -1, "delayed pack still displays a loading proxy")
	var deadline = Time.get_ticks_msec() + 15000
	if arguments.size() > 3:
		cache.ensure(arguments[3], 2)
		answer_summaries(cache, store)
	var bounds = cache.bounds(hash)
	var proxy = view.draws["o:1.1"].parts[0]
	check(
		proxy.component.transform.origin.is_equal_approx(bounds.get_center()),
		"proxy origin uses actual measured bounds"
	)
	check(
		proxy.component.transform.basis.get_scale().is_equal_approx(bounds.size),
		"proxy size uses actual measured bounds"
	)
	check(
		view.transforms["o:1.1"].origin == Vector3(10, 3, -20),
		"loading proxy uses authoritative transformed world position"
	)
	var old_node = view.groups[proxy.group].node
	check(old_node.multimesh.mesh == view._proxy_mesh, "loading boxes use an instanced mesh")
	while cache.available_lod(hash, 2) < 0 and Time.get_ticks_msec() < deadline:
		await create_timer(0.02).timeout
	view._process(0.016)
	check(view.draws["o:1.1"].lod >= 0, "real runtime GLB replaces the temporary box")
	check(
		view.draws["o:1.1"].parts[0].component.mesh != view._proxy_mesh,
		"replacement uses imported geometry rather than placeholder triangles"
	)
	await process_frame
	check(not is_instance_valid(old_node), "temporary proxy is removed after replacement")
	var surface = cache.summary(hash).get("bindings", {}).get("surface", {})
	if surface.has("albedo"):
		var texture = cache.ensure_texture(surface.albedo)
		while not texture and Time.get_ticks_msec() < deadline:
			await create_timer(0.02).timeout
			texture = cache.ensure_texture(surface.albedo)
		check(texture != null, "actual HTTP image copy is decoded independently of the GLB")
		check(cache.textures[surface.albedo].level == 0, "the small copy arrives first")
		while cache.textures[surface.albedo].level < 1 and Time.get_ticks_msec() < deadline:
			await create_timer(0.02).timeout
			cache.ensure_texture(surface.albedo)
		check(
			cache.textures[surface.albedo].level == 1,
			"a phone stops at the copy covering its limit"
		)
		check(
			cache.ensure_texture(surface.albedo) == texture,
			"a larger copy replaces the image of the texture already in use"
		)
		check(
			maxi(texture.get_width(), texture.get_height()) <= 512,
			"phone texture upload respects its size limit"
		)
	if arguments.size() > 3:
		var peer = arguments[3]
		cache.ensure(peer, 2)
		while cache.available_lod(peer, 2) < 0 and Time.get_ticks_msec() < deadline:
			await create_timer(0.02).timeout
		check(cache.available_lod(peer, 2) == 2, "distinct authored peer receives shared geometry")
		check(
			cache.cache[peer].meshes[2][0].mesh == cache.cache[hash].meshes[2][0].mesh,
			"same trusted geometry imports once across distinct assets"
		)
	print(
		JSON.stringify(
			{
				"fixture": "delayed real HTTP pack loading proxy",
				"checks": checks,
				"failures": failures,
				"downloaded_bytes": cache.downloaded_bytes
			}
		)
	)
	quit(0 if failures == 0 else 1)
