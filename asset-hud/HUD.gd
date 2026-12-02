extends Control
# HUD.gd: black background (see-through on the glasses), map-up minimap in the top-right,
# target asset label + distance under it. Data comes from hudbridge.js (MQTT + Web NFC)
# through JavaScriptBridge; this script only draws.
# Target: set by the manager (Ignition) or the operator (tap a square on the minimap, or the label
# buttons under it). Tapping an empty spot on the minimap clears it. No target = nearest asset.

const MAP_FRAC := 0.42     # minimap side as a fraction of the short screen side
const MARGIN := 16.0
const MIN_SPAN := 2.0      # m, smallest area the minimap shows
const PAD := 0.3           # m, space around the outermost points
const STALE_MS := 3000.0

const C_FRAME := Color(0.22, 0.22, 0.22)
const C_NODE := Color(0.3, 0.3, 0.3)
const C_OP := Color(0.2, 0.75, 0.8)
const C_STALE := Color(0.3, 0.3, 0.3)
const C_ASSET := Color(0.85, 0.6, 0.15)
const C_LINE := Color(0.85, 0.6, 0.15, 0.35)
const C_TGT := Color(1.0, 0.45, 0.1)
const C_TGT_LINE := Color(1.0, 0.45, 0.1, 0.8)
const C_TEXT := Color(0.55, 0.55, 0.55)

var state: Dictionary = {}
var poll_t := 0.0

# minimap transform (set in _draw)
var m_rect := Rect2()
var m_center := Vector2.ZERO
var m_s := 1.0
var placed_at := Vector2(-1, -1)   # where the HTML buttons were last moved to
var hits: Array = []               # [asset id, screen position] from the last draw, for taps


func _ready() -> void:
	set_anchors_preset(Control.PRESET_FULL_RECT)


func _process(delta: float) -> void:
	poll_t += delta
	if poll_t < 0.1:
		return
	poll_t = 0.0
	if OS.has_feature("web"):
		var s = JavaScriptBridge.eval("window.hud ? JSON.stringify(window.hud.state()) : ''", true)
		if typeof(s) == TYPE_STRING and s != "":
			var parsed = JSON.parse_string(s)
			if parsed is Dictionary:
				state = parsed
	queue_redraw()


func _gui_input(event: InputEvent) -> void:
	var mb := event as InputEventMouseButton
	if mb == null or not mb.pressed or mb.button_index != MOUSE_BUTTON_LEFT:
		return
	var pos: Vector2 = mb.position
	if not m_rect.has_point(pos):
		return
	var pick := ""
	var best := 28.0   # px, how close a tap must be to a square
	for h in hits:
		var d: float = pos.distance_to(h[1])
		if d < best:
			best = d
			pick = str(h[0])
	if OS.has_feature("web"):
		JavaScriptBridge.eval("window.hud && window.hud.setTarget('%s')" % pick, true)
	accept_event()


func _to_screen(p: Vector2) -> Vector2:
	var half := m_rect.size.x / 2.0
	return m_rect.position + Vector2(half + (p.x - m_center.x) * m_s, half - (p.y - m_center.y) * m_s)


func _draw() -> void:
	draw_rect(Rect2(Vector2.ZERO, size), Color.BLACK)
	var font := get_theme_default_font()
	hits = []

	var side: float = min(size.x, size.y) * MAP_FRAC
	m_rect = Rect2(Vector2(size.x - side - MARGIN, MARGIN), Vector2(side, side))
	draw_rect(m_rect, C_FRAME, false, 1.0)

	# Keep the Start NFC / Clear buttons and the label buttons under the map (below the status line)
	var btn_pos := Vector2(m_rect.position.x, m_rect.end.y + 85)
	if btn_pos != placed_at and OS.has_feature("web"):
		var ok = JavaScriptBridge.eval("window.hud ? window.hud.place(%f, %f, %f, %f) : false" % [btn_pos.x, btn_pos.y, size.x, side], true)
		if ok:   # JS true arrives as int 1
			placed_at = btn_pos

	var op = state.get("op")
	var assets = state.get("assets", [])
	var nodes = state.get("nodes", [])
	var have_op: bool = op is Dictionary
	var op_live: bool = have_op and float(op["age"]) < STALE_MS
	var op_p := Vector2.ZERO
	if have_op:
		op_p = Vector2(float(op["x"]), float(op["y"]))

	# Target (manager or operator) if it matches a saved asset, else the nearest asset
	var tgt = state.get("target")
	var tgt_id := ""
	var tgt_by := ""
	if tgt is Dictionary:
		tgt_id = str(tgt.get("id", ""))
		tgt_by = str(tgt.get("by", ""))
	var aim = null
	var aim_d := INF
	var aiming_tgt := false
	if tgt_id != "":
		for a in assets:
			if str(a.get("id", "")) == tgt_id:
				aim = a
				aiming_tgt = true
				break
	if aim == null and have_op:
		for a in assets:
			var d := op_p.distance_to(Vector2(float(a["x"]), float(a["y"])))
			if d < aim_d:
				aim_d = d
				aim = a
	if aiming_tgt and have_op:
		aim_d = op_p.distance_to(Vector2(float(aim["x"]), float(aim["y"])))

	# Status line under the map
	var status := "MQTT %s | NFC %s" % [str(state.get("mqtt", "...")), str(state.get("nfc", "off"))]
	if aiming_tgt:
		status += " | target by " + tgt_by
	var msg := str(state.get("msg", ""))
	if msg != "":
		status += " | " + msg
	draw_string(font, Vector2(m_rect.position.x, m_rect.end.y + 70), status, HORIZONTAL_ALIGNMENT_LEFT, -1, 12, C_TEXT)

	# Bounds: everything we know about
	var pts: Array = []
	for n in nodes:
		pts.append(Vector2(float(n["x"]), float(n["y"])))
	for a in assets:
		pts.append(Vector2(float(a["x"]), float(a["y"])))
	if have_op:
		pts.append(op_p)
	if pts.is_empty():
		draw_string(font, m_rect.position + Vector2(8, 20), "waiting for position", HORIZONTAL_ALIGNMENT_LEFT, -1, 12, C_TEXT)
		return

	var lo: Vector2 = pts[0]
	var hi: Vector2 = pts[0]
	for p in pts:
		lo = Vector2(min(lo.x, p.x), min(lo.y, p.y))
		hi = Vector2(max(hi.x, p.x), max(hi.y, p.y))
	m_center = (lo + hi) / 2.0
	var span: float = max(max(hi.x - lo.x, hi.y - lo.y) + 2.0 * PAD, MIN_SPAN)
	m_s = side / span

	# Nodes (faint)
	for n in nodes:
		draw_circle(_to_screen(Vector2(float(n["x"]), float(n["y"]))), 3.0, C_NODE)

	# Line to the target / nearest asset
	if aim != null and have_op:
		var aim_p := Vector2(float(aim["x"]), float(aim["y"]))
		draw_line(_to_screen(op_p), _to_screen(aim_p), C_TGT_LINE if aiming_tgt else C_LINE, 2.0 if aiming_tgt else 1.0)

	# Assets (amber squares + short label; target in bright orange with a ring)
	for a in assets:
		var ap := _to_screen(Vector2(float(a["x"]), float(a["y"])))
		hits.append([str(a.get("id", "")), ap])
		var is_t: bool = aiming_tgt and str(a.get("id", "")) == tgt_id
		var c: Color = C_TGT if is_t else C_ASSET
		draw_rect(Rect2(ap - Vector2(5, 5), Vector2(10, 10)), c)
		draw_string(font, ap + Vector2(8, 4), str(a.get("label", "")), HORIZONTAL_ALIGNMENT_LEFT, -1, 12, c)
		if is_t:
			draw_arc(ap, 10.0, 0.0, TAU, 24, C_TGT, 2.0)

	# Operator (bright dot, gray when the position is old)
	if have_op:
		draw_circle(_to_screen(op_p), 6.0, C_OP if op_live else C_STALE)

	# Big readout under the map
	var readout := ""
	var col := C_ASSET
	if not op_live:
		readout = "no live position"
		col = C_TEXT
	elif aim != null:
		if aiming_tgt:
			readout = "> %s  %.1f m" % [str(aim.get("label", "")), aim_d]
			col = C_TGT
		else:
			readout = "%s  %.1f m" % [str(aim.get("label", "")), aim_d]
	else:
		readout = "tap a tag to save an asset"
		col = C_TEXT
	draw_string(font, Vector2(m_rect.position.x, m_rect.end.y + 40), readout, HORIZONTAL_ALIGNMENT_LEFT, -1, 26, col)
