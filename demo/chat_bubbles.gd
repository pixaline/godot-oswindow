# Example: desktop chat bubbles + a regular tool window, using OSWindow.
# Attach to any Node in the main scene. Requires the os_window module.
#
# Project Settings needed for transparency:
#   display/window/per_pixel_transparency/allowed = true
#   rendering/threads/thread_model = Single-Safe (default)
extends Node

const BUBBLE_PADDING := Vector2(14, 10)
const BUBBLE_LIFETIME := 4.0


func _ready() -> void:
	spawn_bubble("Hello from outside the game!", Vector2(120, 80))
	spawn_tool_window()


# A borderless, transparent, unfocusable bubble that floats up and fades out.
func spawn_bubble(text: String, offset_from_game: Vector2) -> OSWindow:
	var win := OSWindow.new()
	win.title = "Chat"
	win.borderless = true
	win.transparent = true
	win.always_on_top = true
	win.unfocusable = true
	win.skip_taskbar = true

	var panel := PanelContainer.new()
	var style := StyleBoxFlat.new()
	style.bg_color = Color(1, 1, 1, 0.95)
	style.set_corner_radius_all(14)
	style.content_margin_left = BUBBLE_PADDING.x
	style.content_margin_right = BUBBLE_PADDING.x
	style.content_margin_top = BUBBLE_PADDING.y
	style.content_margin_bottom = BUBBLE_PADDING.y
	panel.add_stylebox_override("panel", style)

	var label := Label.new()
	label.text = text
	label.add_color_override("font_color", Color(0.1, 0.1, 0.15))
	panel.add_child(label)
	win.add_child(panel)

	win.window_position = OS.window_position + offset_from_game
	add_child(win) # The native window itself is created on the next idle frame.

	# Size the window to the bubble (+ a little room for the pop animation).
	# Done after add_child so the theme/font is resolved.
	var bubble_size := panel.get_combined_minimum_size()
	win.size = (bubble_size + Vector2(8, 8)).ceil()
	panel.rect_position = Vector2(4, 4)

	# Clicking the bubble dismisses it: plain GUI input, routed by the OSWindow.
	panel.connect("gui_input", self, "_on_bubble_input", [win])

	_animate_bubble(win, panel)
	return win


func _animate_bubble(win: OSWindow, panel: Control) -> void:
	var tween := Tween.new()
	win.add_child(tween)
	panel.rect_pivot_offset = panel.rect_size / 2
	panel.rect_scale = Vector2(0.6, 0.6)
	tween.interpolate_property(panel, "rect_scale", Vector2(0.6, 0.6), Vector2.ONE, 0.25,
			Tween.TRANS_BACK, Tween.EASE_OUT)
	# Drift the whole OS window upwards while fading the content.
	var start: Vector2 = win.window_position
	tween.interpolate_property(win, "window_position", start, start - Vector2(0, 60),
			BUBBLE_LIFETIME, Tween.TRANS_SINE, Tween.EASE_IN)
	tween.interpolate_property(panel, "modulate:a", 1.0, 0.0, 0.6,
			Tween.TRANS_LINEAR, Tween.EASE_IN, BUBBLE_LIFETIME - 0.6)
	tween.interpolate_callback(win, BUBBLE_LIFETIME, "queue_free")
	tween.start()


func _on_bubble_input(event: InputEvent, win: OSWindow) -> void:
	if event is InputEventMouseButton and event.pressed and event.button_index == BUTTON_LEFT:
		win.queue_free()


# A normal decorated, focusable, resizable window with a text box.
func spawn_tool_window() -> void:
	var win := OSWindow.new()
	win.title = "Chat log"
	win.size = Vector2(360, 240)
	win.window_position = OS.window_position + Vector2(OS.window_size.x + 20, 0)
	win.transient = false
	add_child(win)

	# Controls directly under a Viewport anchor to the viewport rect, so this
	# follows the window when the user resizes it.
	var root := VBoxContainer.new()
	win.add_child(root)
	root.set_anchors_and_margins_preset(Control.PRESET_WIDE)

	var log_box := TextEdit.new()
	log_box.readonly = true
	log_box.size_flags_vertical = Control.SIZE_EXPAND_FILL
	root.add_child(log_box)

	var line := LineEdit.new()
	line.placeholder_text = "Say something..."
	root.add_child(line)
	line.connect("text_entered", self, "_on_text_entered", [line, log_box])

	win.connect("close_requested", win, "queue_free")

	yield(get_tree(), "idle_frame")
	yield(get_tree(), "idle_frame") # Window is created one idle frame after entering the tree.
	if is_instance_valid(win):
		print("Tool window mode: ", ["none", "native", "embedded"][win.get_mode()])


func _on_text_entered(text: String, line: LineEdit, log_box: TextEdit) -> void:
	if text.strip_edges().empty():
		return
	log_box.text += text + "\n"
	line.clear()
	spawn_bubble(text, Vector2(rand_range(40, 400), rand_range(40, 200)))
