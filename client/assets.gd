extends Node
## Cache shared immutable assets. Loading proxies are separate from imported baked GLBs.
## The server describes each asset (S6.2); its geometry arrives in its assembly's
## per-level pack (S8.5), coarsest first, so a slow link shows the whole scene early.
## Images arrive the same way: a small copy first, then larger ones up to the device's limit.

signal loaded(hash: String)
signal summary_loaded(hash: String)
signal failed(hash: String, reason: String)
signal texture_loaded(hash: String)

const REQUEST_RESULTS = [
	"ok",
	"chunked body size mismatch",
	"cannot connect",
	"cannot resolve host",
	"connection error",
	"TLS handshake error",
	"no response",
	"body size limit exceeded",
	"body decompression failed",
	"request failed",
	"cannot open download file",
	"download file write error",
	"redirect limit reached",
	"timed out",
]
const RETRY_MS = 10000
# Coarse packs first, then textures and middle detail, then full detail.
const COARSE = 0
const MIDDLE = 1
const FINE = 2
# An image's Basis copies with mipmaps, smallest first (S8.5); side 0 is the full size.
const TEXTURE_LEVELS = [
	{"file": "albedo-256.ktx2", "side": 256, "priority": COARSE},
	{"file": "albedo-1024.ktx2", "side": 1024, "priority": MIDDLE},
	{"file": "albedo.ktx2", "side": 0, "priority": FINE},
]

var texture_max_side = 0
var root_url = ""
var cache: Dictionary = {}
var textures: Dictionary = {}
var geometry_meshes: Dictionary = {}
var downloaded_bytes = 0
var import_ms = 0.0
var _queues: Array = [[], [], []]
var _active = 0
var _active_large = 0
var _packs: Dictionary = {}
var _unpacked: Dictionary = {}
var _geometry_waiters: Dictionary = {}
# Assets still waiting for their description, with when it was last asked.
var _summary_asked: Dictionary = {}
# Downloaded textures and GLBs wait here, are decoded on worker threads where the build
# has them, and are finished on the main thread under a frame budget.
var _imports: Array = []
var _decoding = 0
var _decoded: Array = []
var _decoded_lock = Mutex.new()
var _finishing: Array = []


func _ready() -> void:
	set_process(false)


func _process(_delta: float) -> void:
	var began = Time.get_ticks_usec()
	# A single-threaded build runs each task here as it is added, so the budget covers it.
	while not _imports.is_empty() and _decoding < 64 and Time.get_ticks_usec() - began < 4000:
		_decoding += 1
		WorkerThreadPool.add_task(_decode.bind(_imports.pop_front()))
	_decoded_lock.lock()
	_finishing.append_array(_decoded)
	_decoding -= _decoded.size()
	_decoded.clear()
	_decoded_lock.unlock()
	while not _finishing.is_empty() and Time.get_ticks_usec() - began < 4000:
		var done = _finishing.pop_front()
		if done.has("geometry"):
			_finish_geometry(done)
		else:
			_finish_texture(done)
	set_process(not _imports.is_empty() or _decoding > 0 or not _finishing.is_empty())


## Worker thread: only CPU work that touches no renderer state.
func _decode(job: Dictionary) -> void:
	var began = Time.get_ticks_usec()
	if job.has("geometry"):
		job.document = GLTFDocument.new()
		job.state = GLTFState.new()
		job.error = job.document.append_from_buffer(job.body, "", job.state)
	else:
		# Godot transcodes Basis to a format this GPU samples compressed, or to RGBA8.
		var picture = Image.new()
		job.error = picture.load_ktx_from_buffer(job.body)
		if job.error == OK and not picture.has_mipmaps():
			job.error = ERR_FILE_CORRUPT
		# Over the device's limit, drop whole levels: compressed data cannot be resized.
		while (
			job.error == OK
			and texture_max_side > 0
			and maxi(picture.get_width(), picture.get_height()) > texture_max_side
			and picture.get_mipmap_count() > 0
		):
			picture = Image.create_from_data(
				maxi(1, picture.get_width() / 2),
				maxi(1, picture.get_height() / 2),
				true,
				picture.get_format(),
				picture.get_data().slice(picture.get_mipmap_offset(1))
			)
		job.image = picture
	job.erase("body")
	job.decode_ms = (Time.get_ticks_usec() - began) * 0.001
	_decoded_lock.lock()
	_decoded.append(job)
	_decoded_lock.unlock()


## The image's texture once any copy has arrived; larger copies replace its image in place.
func ensure_texture(hash: String) -> Texture2D:
	var row = textures.get(hash)
	if row == null:
		if hash.length() != 64 or not hash.is_valid_hex_number(false):
			return null
		row = {"texture": null, "level": -1, "loading": false, "retry_ms": -RETRY_MS}
		textures[hash] = row
	if (
		not root_url.is_empty()
		and not row.loading
		and row.level < _texture_target()
		and Time.get_ticks_msec() - row.retry_ms >= RETRY_MS
	):
		row.loading = true
		var level = row.level + 1
		_queues[TEXTURE_LEVELS[level].priority].append(
			{
				"stage": "texture",
				"hash": hash,
				"level": level,
				"priority": TEXTURE_LEVELS[level].priority
			}
		)
		_pump()
	return row.texture


## The smallest copy that covers the device's texture limit.
func _texture_target() -> int:
	for level in TEXTURE_LEVELS.size():
		var side = TEXTURE_LEVELS[level].side
		if side == 0 or (texture_max_side > 0 and side >= texture_max_side):
			return level
	return TEXTURE_LEVELS.size() - 1


func ensure(hash: String, lod = 2) -> void:
	if hash.is_empty() or root_url.is_empty():
		return
	if not cache.has(hash):
		cache[hash] = {"status": "loading", "meshes": {}, "summary": {}, "wanted": {}}
		_summary_asked[hash] = 0
	var row = cache[hash]
	# The coarsest level comes first wherever finer detail is wanted.
	row.wanted[2] = true
	row.wanted[lod] = true
	if not row.summary.is_empty():
		for level in row.wanted:
			_request_lod(hash, level)
	_pump()


func summary(hash: String) -> Dictionary:
	return cache.get(hash, {}).get("summary", {})


## Hashes whose descriptions the server should send next; unanswered ones are asked again.
func take_summary_requests(limit: int) -> Array:
	var now = Time.get_ticks_msec()
	var hashes: Array = []
	for hash in _summary_asked:
		if hashes.size() >= limit:
			break
		if _summary_asked[hash] == 0 or now - _summary_asked[hash] >= RETRY_MS:
			hashes.append(hash)
	for hash in hashes:
		_summary_asked[hash] = now
	return hashes


func add_summaries(found: Dictionary, unknown: Array) -> void:
	for hash in found:
		if not cache.has(hash) or not cache[hash].summary.is_empty():
			continue
		var row = cache[hash]
		row.summary = found[hash]
		_summary_asked.erase(hash)
		summary_loaded.emit(hash)
		for level in row.wanted:
			_request_lod(hash, level)
	for hash in unknown:
		if cache.has(hash):
			_summary_asked[hash] = Time.get_ticks_msec()
			_fail_asset(hash, "Unknown asset")
	_pump()


func _request_lod(hash: String, lod: int) -> void:
	var row = cache[hash]
	if row.meshes.has(lod):
		return
	var geometry = str(row.summary.geometry) + ":" + str(lod)
	if geometry_meshes.has(geometry):
		_ready_lod(hash, lod, geometry_meshes[geometry])
		return
	if hash in _geometry_waiters.get(geometry, []):
		return
	var pack = str(row.summary.pack) + ":" + str(lod)
	var status = _packs.get(pack, {})
	if status.get("status", "") == "ready" and not _unpacked.has(geometry):
		_fail_asset(hash, "Pack lacks geometry")
		return
	if status.get("status", "") == "failed":
		if Time.get_ticks_msec() - status.retry_ms < RETRY_MS:
			return
		status = {}
	if not _geometry_waiters.has(geometry):
		_geometry_waiters[geometry] = []
	_geometry_waiters[geometry].append(hash)
	if status.is_empty():
		_packs[pack] = {"status": "loading"}
		var priority = COARSE if lod == 2 else (MIDDLE if lod == 1 else FINE)
		_queues[priority].append(
			{"stage": "pack", "hash": str(row.summary.pack), "lod": lod, "priority": priority}
		)


func _ready_lod(hash: String, lod: int, meshes: Array) -> void:
	var row = cache[hash]
	row.meshes[lod] = meshes
	row.status = "ready"
	loaded.emit(hash)


func available_lod(hash: String, wanted: int) -> int:
	var meshes = cache.get(hash, {}).get("meshes", {})
	var best = -1
	for lod in [2, 1, 0]:
		if meshes.has(lod) and (best < 0 or absi(lod - wanted) < absi(best - wanted)):
			best = lod
	return best


func _pump() -> void:
	# HTTPRequest advances one step per frame, so throughput comes from requests in
	# flight. Imports are budgeted separately and cannot starve these of frames.
	# Large downloads take turns: sharing a slow link among many delays them all.
	for priority in range(_queues.size()):
		var queue: Array = _queues[priority]
		while _active < 64 and not queue.is_empty():
			if priority != COARSE and _active_large >= 16:
				return
			var item = queue.pop_front()
			var request = HTTPRequest.new()
			# A whole-request clock would fail large packs on slow links;
			# transport errors still end a broken request.
			request.timeout = 0.0
			# Each frame reads one chunk; the 64 KiB default spreads a pack over dozens.
			# Each open request holds a buffer of this size on the web.
			request.download_chunk_size = 1 << 18
			# A browser negotiates and undoes gzip itself but keeps Content-Encoding, so
			# Godot's own gzip handling would decompress packs a second time and fail.
			request.accept_gzip = not OS.has_feature("web")
			add_child(request)
			request.request_completed.connect(_completed.bind(item, request))
			var file = (
				TEXTURE_LEVELS[item.level].file
				if item.stage == "texture"
				else "pack%d.bin" % item.lod
			)
			_active += 1
			if priority != COARSE:
				_active_large += 1
			var error = request.request(root_url.trim_suffix("/") + "/" + item.hash + "/" + file)
			if error != OK:
				_finished(item, request)
				_fail(item, error_string(error))


func _finished(item: Dictionary, request: HTTPRequest) -> void:
	_active -= 1
	if item.get("priority", MIDDLE) != COARSE:
		_active_large -= 1
	request.queue_free()


func _fail(item: Dictionary, reason: String) -> void:
	if item.stage == "texture":
		textures[item.hash].loading = false
		textures[item.hash].retry_ms = Time.get_ticks_msec()
		failed.emit(item.hash, reason)
		return
	_packs[item.hash + ":" + str(item.lod)] = {
		"status": "failed", "retry_ms": Time.get_ticks_msec()
	}
	for geometry in _geometry_waiters.keys():
		if not geometry.ends_with(":" + str(item.lod)):
			continue
		var waiting: Array = _geometry_waiters[geometry]
		var remaining: Array = []
		for hash in waiting:
			if str(cache[hash].summary.pack) == item.hash:
				_fail_asset(hash, reason)
			else:
				remaining.append(hash)
		if remaining.is_empty():
			_geometry_waiters.erase(geometry)
		else:
			_geometry_waiters[geometry] = remaining


func _fail_asset(hash: String, reason: String) -> void:
	var row = cache[hash]
	row.status = "failed" if row.meshes.is_empty() else "ready"
	row.retry_ms = Time.get_ticks_msec()
	row.error = reason
	failed.emit(hash, reason)


func _completed(
	result: int,
	code: int,
	_headers: PackedStringArray,
	body: PackedByteArray,
	item: Dictionary,
	request: HTTPRequest
) -> void:
	_finished(item, request)
	downloaded_bytes += body.size()
	if result != HTTPRequest.RESULT_SUCCESS or code != 200:
		var reason = REQUEST_RESULTS[result] if result < REQUEST_RESULTS.size() else str(result)
		_fail(item, "HTTP %d / %s" % [code, reason])
	elif item.stage == "texture":
		_imports.append({"hash": item.hash, "level": item.level, "body": body})
		set_process(true)
	else:
		_unpack(item, body)
	_pump()


func _unpack(item: Dictionary, body: PackedByteArray) -> void:
	# b"AMBP", u32 count, count x (32-byte geometry hash, u32 length), then the bodies.
	var count = body.decode_u32(4) if body.size() >= 8 else 0
	var offset = 8 + count * 36
	if body.slice(0, 4).get_string_from_ascii() != "AMBP" or body.size() < offset:
		_fail(item, "Invalid pack")
		return
	var entries: Array = []
	for index in count:
		var at = 8 + index * 36
		var length = body.decode_u32(at + 32)
		if offset + length > body.size():
			_fail(item, "Invalid pack")
			return
		var geometry = body.slice(at, at + 32).hex_encode() + ":" + str(item.lod)
		entries.append(
			{"geometry": geometry, "lod": item.lod, "body": body.slice(offset, offset + length)}
		)
		offset += length
	_packs[item.hash + ":" + str(item.lod)] = {"status": "ready"}
	for entry in entries:
		if not geometry_meshes.has(entry.geometry) and not _unpacked.has(entry.geometry):
			_unpacked[entry.geometry] = true
			_imports.append(entry)
	set_process(not _imports.is_empty())
	# Anyone still waiting on this pack wanted geometry it does not hold.
	for geometry in _geometry_waiters.keys():
		if not geometry.ends_with(":" + str(item.lod)) or _unpacked.has(geometry):
			continue
		var remaining: Array = []
		for hash in _geometry_waiters[geometry]:
			if str(cache[hash].summary.pack) == item.hash:
				_fail_asset(hash, "Pack lacks geometry")
			else:
				remaining.append(hash)
		if remaining.is_empty():
			_geometry_waiters.erase(geometry)
		else:
			_geometry_waiters[geometry] = remaining


func _finish_texture(job: Dictionary) -> void:
	var hash: String = job.hash
	if job.error != OK:
		_fail({"stage": "texture", "hash": hash}, "KTX import: " + error_string(job.error))
		return
	var row = textures[hash]
	row.loading = false
	row.level = job.level
	if row.texture == null:
		row.texture = ImageTexture.create_from_image(job.image)
		texture_loaded.emit(hash)
	else:
		row.texture.set_image(job.image)
	# The next larger copy follows until the device's limit.
	ensure_texture(hash)


func _finish_geometry(job: Dictionary) -> void:
	var began = Time.get_ticks_usec()
	var geometry: String = job.geometry
	var lod: int = job.lod
	var error: int = job.error
	var meshes: Array = []
	if error == OK:
		var scene = job.document.generate_scene(job.state)
		_collect(scene, Transform3D.IDENTITY, meshes)
		scene.free()
		geometry_meshes[geometry] = meshes
		import_ms += job.decode_ms + (Time.get_ticks_usec() - began) * 0.001
	_unpacked.erase(geometry)
	var hashes = _geometry_waiters.get(geometry, [])
	_geometry_waiters.erase(geometry)
	for hash in hashes:
		if error == OK:
			_ready_lod(hash, lod, meshes)
		else:
			_fail_asset(hash, "GLB import: " + error_string(error))


func _collect(node: Node, parent: Transform3D, meshes: Array) -> void:
	var transform = parent
	if node is Node3D:
		transform = parent * node.transform
	if node is MeshInstance3D and node.mesh:
		meshes.append({"name": str(node.name), "mesh": node.mesh, "transform": transform})
	for child in node.get_children():
		_collect(child, transform, meshes)


func bounds(hash: String) -> AABB:
	var row = cache.get(hash)
	if row == null or not row.summary.has("bounds"):
		return AABB()
	# The view asks for every drawn object's bounds as the camera moves.
	if not row.has("bounds"):
		var low = row.summary.bounds.min
		var high = row.summary.bounds.max
		row.bounds = AABB(
			Vector3(low[0], low[2], -high[1]),
			Vector3(high[0] - low[0], high[2] - low[2], high[1] - low[1])
		)
	return row.bounds
