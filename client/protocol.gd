extends RefCounted
## Exact S6 stream state. Render interpolation never mutates these wire baselines.

signal entity_changed(handle: String)
## Only the position or rotation changed, so a drawn object only needs to move.
signal entity_moved(handle: String)
signal entity_removed(handle: String)

const GLOBAL_CELL = 32767
const QUAT_LIMIT = 0.7071067811865476
## The server's Z-up frame turned to the view's Y-up frame.
const VIEW_AXIS = Quaternion(-0.7071067811865476, 0, 0, 0.7071067811865476)
var cell_m = 32.0
var step_hz = 20.0
var repl_delay_ms = 150.0
var entities: Dictionary = {}
var cells: Dictionary = {}
var newest_step = 0
var last_receive_ms = 0
var bytes_received = 0
var error = ""
var _bytes = PackedByteArray()
var _offset = 0
var _valid = true
var _orphans = false
var _clock_step = 0.0
var _clock_ms = 0
var _stale: Dictionary = {}
var _resync_step = -1
var _receive_ms = 0
var _clock_newest = 0


func configure(welcome: Dictionary) -> void:
	cell_m = float(welcome.get("cell_m", 32))
	step_hz = float(welcome.get("step_hz", 20))
	repl_delay_ms = float(welcome.get("repl_delay_ms", 150))
	_clock_ms = 0


## A new stream keeps the drawn world until its keyframes replace it. A viewer's
## first step keyframes every cell of interest, empty ones too, so a cell still
## stale once a later step arrives is outside the new interest and goes.
func resync() -> void:
	_stale = cells.duplicate()
	_resync_step = -1
	# Steps restart with the server; old samples would hold the drawn step back.
	for handle in entities:
		entities[handle].samples.clear()
	newest_step = 0
	last_receive_ms = 0
	_clock_ms = 0


func _need(count: int) -> bool:
	if _offset + count > _bytes.size():
		_valid = false
		error = "Truncated replication frame"
	return _valid


func _u8() -> int:
	if not _need(1):
		return 0
	var result = _bytes[_offset]
	_offset += 1
	return result


func _u16() -> int:
	if not _need(2):
		return 0
	var result = _bytes.decode_u16(_offset)
	_offset += 2
	return result


func _i16() -> int:
	if not _need(2):
		return 0
	var result = _bytes.decode_s16(_offset)
	_offset += 2
	return result


func _u32() -> int:
	if not _need(4):
		return 0
	var result = _bytes.decode_u32(_offset)
	_offset += 4
	return result


func _i32() -> int:
	if not _need(4):
		return 0
	var result = _bytes.decode_s32(_offset)
	_offset += 4
	return result


func _u64() -> int:
	if not _need(8):
		return 0
	var result = _bytes.decode_u64(_offset)
	_offset += 8
	return result


func _f32() -> float:
	if not _need(4):
		return 0
	var result = _bytes.decode_float(_offset)
	_offset += 4
	return result


func _hash() -> String:
	if not _need(32):
		return ""
	var result = _bytes.slice(_offset, _offset + 32).hex_encode()
	_offset += 32
	return result


func _signed_varint() -> int:
	var value = 0
	var size = _bytes.size()
	for shift in range(0, 35, 7):
		if _offset >= size:
			_valid = false
			error = "Truncated replication frame"
			return 0
		var byte = _bytes[_offset]
		_offset += 1
		value |= (byte & 127) << shift
		if (byte & 128) == 0:
			return (value >> 1) ^ -(value & 1)
	_valid = false
	error = "Invalid position varint"
	return 0


static func unpack_rotation(packed: int) -> Quaternion:
	var largest = packed & 3
	var values = [0.0, 0.0, 0.0, 0.0]
	var component = 0
	var squared = 0.0
	for axis in 4:
		if axis == largest:
			continue
		var encoded = (packed >> (2 + component * 10)) & 1023
		values[axis] = (float(encoded) - 512.0) / 511.0 * QUAT_LIMIT
		squared += values[axis] * values[axis]
		component += 1
	values[largest] = sqrt(maxf(0.0, 1.0 - squared))
	return Quaternion(values[0], values[1], values[2], values[3]).normalized()


static func to_view(vector: Vector3) -> Vector3:
	return Vector3(vector.x, vector.z, -vector.y)


static func to_server(vector: Vector3) -> Vector3:
	return Vector3(vector.x, -vector.z, vector.y)


static func rotation_to_view(rotation: Quaternion) -> Quaternion:
	return VIEW_AXIS * rotation * VIEW_AXIS.inverse()


func _position(cell: Vector2i, centimeters: Vector3i) -> Vector3:
	var result = Vector3(centimeters) * 0.01
	if cell != Vector2i(GLOBAL_CELL, GLOBAL_CELL):
		result += Vector3(cell.x * cell_m, cell.y * cell_m, 0.0)
	return result


## A plain value arrives as a number. A term with a measured default also carries
## that value, and a running process its parameters; both arrive as a Dictionary.
func _states() -> Dictionary:
	var values = {}
	var count = _u8()
	for index in count:
		var term = _u16()
		var kind = _u8()
		var value = _f32()
		if kind == 0:
			values[term] = value
			continue
		var state = {"value": value}
		if kind & 2:
			state.measured = _f32()
		if kind & 1:
			state.step0 = _u32()
			state.rate = _f32()
			state.lo = _f32()
			state.hi = _f32()
		values[term] = state
	return values


## A replicated state's value at a drawn step; a process runs on between messages.
func state_at(state, step: float) -> float:
	if not state is Dictionary:
		return float(state)
	if not state.has("rate"):
		return float(state.value)
	return clampf(state.value + state.rate * (step - state.step0) / step_hz, state.lo, state.hi)


## Whether a state keeps changing without further messages.
static func running(state) -> bool:
	return state is Dictionary and state.has("rate") and state.rate != 0


func _entity(cell: Vector2i) -> Dictionary:
	var local = _u16()
	var bits = _u64()
	var handle = "o:%d.%d" % [bits & 0xffffffff, (bits >> 32) & 0xffffffff]
	var row = {"local": local, "h": handle, "asset": _hash(), "params": _u64(), "flags": _u8()}
	row.cm = Vector3i(_i32(), _i32(), _i32())
	row.rotation = unpack_rotation(_u32())
	row.states = _states()
	row.position = _position(cell, row.cm)
	return row


func _put(cell: Vector2i, row: Dictionary, step: int) -> void:
	if not _valid:
		return
	var handle = row.h
	cells[cell][row.local] = row
	if not entities.has(handle):
		entities[handle] = {"h": handle, "samples": [], "cells": {}}
	var entity = entities[handle]
	entity.cells[cell] = true
	for key in ["asset", "params", "flags", "states"]:
		entity[key] = row[key]
	_sample(entity, row, step)
	entity_changed.emit(handle)


func _sample(entity: Dictionary, row: Dictionary, step: int) -> void:
	entity.receive_ms = _receive_ms
	entity.position = row.position
	entity.rotation = row.rotation
	var samples = entity.samples
	if samples.is_empty() or samples[-1].step < step:
		samples.append({"step": step, "position": row.position, "rotation": row.rotation})
		if samples.size() > 5:
			samples.pop_front()
	elif samples[-1].step == step:
		samples[-1] = {"step": step, "position": row.position, "rotation": row.rotation}


func _remove(cell: Vector2i, local: int) -> void:
	if not cells.has(cell) or not cells[cell].has(local):
		return
	var handle = cells[cell][local].h
	cells[cell].erase(local)
	if entities.has(handle):
		entities[handle].cells.erase(cell)
		_orphans = true


func decode(bytes: PackedByteArray) -> bool:
	_bytes = bytes
	_offset = 0
	_valid = true
	error = ""
	bytes_received += bytes.size()
	var kind = _u8()
	var cell = Vector2i(_i16(), _i16())
	if not _valid:
		return false
	_stale.erase(cell)
	if kind == 3:
		if cells.has(cell):
			for local in cells[cell].keys():
				_remove(cell, local)
			cells.erase(cell)
	elif kind == 1 or kind == 2:
		var step = _u32()
		newest_step = maxi(newest_step, step)
		last_receive_ms = Time.get_ticks_msec()
		_receive_ms = last_receive_ms
		if kind == 1:
			if _resync_step < 0:
				_resync_step = step
			if cells.has(cell):
				for local in cells[cell].keys():
					_remove(cell, local)
			cells[cell] = {}
			var count = _u16()
			for index in count:
				_put(cell, _entity(cell), step)
		else:
			if not cells.has(cell):
				error = "Delta received without keyframe"
				return false
			var removed = _u16()
			for index in removed:
				_remove(cell, _u16())
			var added = _u16()
			for index in added:
				_put(cell, _entity(cell), step)
			var changed = _u16()
			for index in changed:
				var local = _u16()
				var mask = _u8()
				if not cells[cell].has(local):
					error = "Delta references an unknown local entity"
					return false
				var row = cells[cell][local]
				if mask & 1:
					row.cm += Vector3i(_signed_varint(), _signed_varint(), _signed_varint())
					row.position = _position(cell, row.cm)
				if mask & 2:
					row.rotation = unpack_rotation(_u32())
				if mask & 4:
					row.asset = _hash()
					row.params = _u64()
				if mask & 8:
					row.states = _states()
				if mask & 16:
					row.flags = _u8()
				if mask & 224:
					error = "Unknown change mask"
					return false
				var entity = entities.get(row.h)
				if mask & ~3 or not _valid or entity == null:
					_put(cell, row, step)
				else:
					_sample(entity, row, step)
					entity_moved.emit(row.h)
	else:
		error = "Unknown binary frame type"
		return false
	if _offset != bytes.size():
		_valid = false
		error = "Unexpected replication frame length"
	return _valid


func finish_batch() -> void:
	if not _stale.is_empty() and _resync_step >= 0 and newest_step > _resync_step:
		for cell in _stale:
			for local in cells[cell].keys():
				_remove(cell, local)
			cells.erase(cell)
		_stale.clear()
	if not _orphans:
		return
	_orphans = false
	for handle in entities.keys():
		if entities[handle].cells.is_empty():
			entities.erase(handle)
			entity_removed.emit(handle)


## The step being drawn. It runs at real time and eases toward the arrival
## estimate, so packet jitter does not jerk every moving object.
func render_step(now_ms: int) -> float:
	# Every object drawn in a frame asks; the clock moves once per millisecond or update.
	if now_ms == _clock_ms and _clock_ms != 0 and _clock_newest == newest_step + last_receive_ms:
		return _clock_step
	_clock_newest = newest_step + last_receive_ms
	var estimate = (
		newest_step
		+ minf((now_ms - last_receive_ms) * step_hz / 1000.0, 10.0)
		- repl_delay_ms * step_hz / 1000.0
	)
	var elapsed = now_ms - _clock_ms
	if _clock_ms == 0 or elapsed < 0 or absf(estimate - _clock_step) > step_hz:
		_clock_step = estimate
	elif elapsed > 0:
		var advanced = _clock_step + elapsed * step_hz / 1000.0
		_clock_step = advanced + (estimate - advanced) * minf(1.0, elapsed / 500.0)
	_clock_ms = now_ms
	return _clock_step


func sample(handle: String, now_ms: int, apply_rotation = true) -> Transform3D:
	var entity = entities[handle]
	var step = render_step(now_ms)
	var rotation = entity.rotation
	if apply_rotation and not entity.samples.is_empty():
		rotation = _rotation_at(entity.samples, step)
	return Transform3D(
		Basis(rotation_to_view(rotation)) if apply_rotation else Basis.IDENTITY,
		to_view(_position_at(entity, step))
	)


## View-space travel over the last quarter second of drawn motion. Positions
## arrive in whole centimetres, so one update's hop is too coarse for a heading.
func motion(handle: String, now_ms: int) -> Vector3:
	var entity = entities[handle]
	var step = render_step(now_ms)
	return to_view(_position_at(entity, step) - _position_at(entity, step - step_hz * 0.25))


func _position_at(entity: Dictionary, step: float) -> Vector3:
	var samples = entity.samples
	if samples.is_empty():
		return entity.position
	for index in range(samples.size() - 1, 0, -1):
		var a = samples[index - 1]
		if step >= a.step:
			var b = samples[index]
			if step >= b.step:
				return b.position
			return a.position.lerp(b.position, (step - a.step) / maxf(1.0, b.step - a.step))
	return samples[0].position


func _rotation_at(samples: Array, step: float) -> Quaternion:
	for index in range(samples.size() - 1, 0, -1):
		var a = samples[index - 1]
		if step >= a.step:
			var b = samples[index]
			if step >= b.step:
				return b.rotation
			return a.rotation.slerp(b.rotation, (step - a.step) / maxf(1.0, b.step - a.step))
	return samples[0].rotation
