extends Node
## A hidden page draws no frames, while the browser keeps filling WebSocket packet
## queues until they drop replication deltas the server counts as delivered.
## The owner leaves on page_hidden; its frame loop rejoins once the page draws again.

signal page_hidden

var _changed: JavaScriptObject


func _ready() -> void:
	if OS.has_feature("web"):
		_changed = JavaScriptBridge.create_callback(_visibility_changed)
		JavaScriptBridge.get_interface("document").onvisibilitychange = _changed


func _visibility_changed(_args: Array) -> void:
	if JavaScriptBridge.eval("document.hidden"):
		page_hidden.emit()
