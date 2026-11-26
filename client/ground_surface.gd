extends Node3D
## The terrain wears the surface binding of the model the world's ground setting names.

## Terrain shader images by uniform: the surface key naming each image and its presence flag.
const IMAGES = {
	"surface_albedo": ["albedo", "textured"],
	"normal_map": ["normal", "has_normal_map"],
	"patch_albedo": ["patches", "has_patches"],
}

# Split only where local lights reach the ground. Compatibility chooses lights per mesh
# and computes shadow bias at its vertices, so a horizon-sized quad loses nearby lights.
var _plane = PlaneMesh.new()
var _patches: Dictionary = {}
var _lit_regions: Dictionary = {}
var _bounds = Rect2i()


func _init() -> void:
	_plane.size = Vector2.ONE
	_plane.subdivide_width = 3
	_plane.subdivide_depth = 3
	position.y = -0.02


func tile(camera: Vector3, horizon: float, lamps: Dictionary, material: ShaderMaterial) -> void:
	const CELL_M = 16
	var distance = ceili(horizon / CELL_M)
	var width = nearest_po2(2 * distance + 2)
	var center = Vector2i((Vector2(camera.x, camera.z) / CELL_M).floor())
	var bounds = Rect2i(center - Vector2i.ONE * (width / 2), Vector2i.ONE * width)
	# Leave enough ground on every side as the camera moves between updates.
	if _bounds.has_area() and _bounds.grow(-distance).has_point(center):
		bounds = _bounds
	var regions = {}
	for lamp: Light3D in lamps.values():
		var radius := lamp.get_param(Light3D.PARAM_RANGE)
		if not lamp.visible or absf(lamp.position.y - position.y) >= radius:
			continue
		var p = Vector2(lamp.position.x, lamp.position.z)
		var lo = Vector2i(((p - Vector2.ONE * radius) / CELL_M).floor())
		var hi = Vector2i(((p + Vector2.ONE * radius) / CELL_M).floor())
		regions[Rect2i(lo, hi - lo + Vector2i.ONE)] = true
	if bounds == _bounds and regions == _lit_regions:
		return
	_bounds = bounds
	_lit_regions = regions
	var leaves = {}
	_partition(bounds, regions.keys(), leaves)
	for patch in _patches.keys():
		if not leaves.has(patch):
			_patches[patch].queue_free()
			_patches.erase(patch)
	for patch: Rect2i in leaves:
		if _patches.has(patch):
			continue
		var node = MeshInstance3D.new()
		node.mesh = _plane
		node.material_override = material
		var side = patch.size.x * CELL_M
		node.scale = Vector3(side, 1, side)
		node.position = Vector3(
			patch.position.x * CELL_M + side * 0.5, 0, patch.position.y * CELL_M + side * 0.5
		)
		add_child(node)
		_patches[patch] = node


func _partition(patch: Rect2i, regions: Array, leaves: Dictionary) -> void:
	var nearby = []
	for region: Rect2i in regions:
		# Large lights can span proportionally coarser ground without unbounded subdivision.
		if patch.size.x > maxi(1, region.size.x / 4) and patch.intersects(region):
			nearby.append(region)
	if nearby.is_empty():
		leaves[patch] = true
		return
	var half = patch.size / 2
	for offset in [Vector2i.ZERO, Vector2i.RIGHT, Vector2i.DOWN, Vector2i.ONE]:
		_partition(Rect2i(patch.position + offset * half, half), nearby, leaves)


static func dress(
	material: ShaderMaterial, surface: Dictionary, finish: Dictionary, color: Color, assets
) -> void:
	material.set_shader_parameter("base_color", color)
	material.set_shader_parameter("texture_m", maxf(0.01, float(surface.get("tile_m", 1))))
	material.set_shader_parameter(
		"surface_roughness", float(surface.get("roughness", finish.get("roughness", 1.0)))
	)
	for uniform in IMAGES:
		material.set_meta(uniform, str(surface.get(IMAGES[uniform][0], "")))
		_apply(material, uniform, assets)


## An arriving image fills only the ground slots that name it.
static func texture_loaded(material: ShaderMaterial, hash: String, assets) -> void:
	for uniform in IMAGES:
		if material.get_meta(uniform, "") == hash:
			_apply(material, uniform, assets)


static func _apply(material: ShaderMaterial, uniform: String, assets) -> void:
	var texture = assets.ensure_texture(str(material.get_meta(uniform, "")))
	material.set_shader_parameter(uniform, texture)
	material.set_shader_parameter(IMAGES[uniform][1], texture != null)
