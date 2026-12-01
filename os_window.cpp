/*************************************************************************/
/*  os_window.cpp                                                        */
/*************************************************************************/

#include "os_window.h"

#include "core/engine.h"
#include "core/os/os.h"
#include "core/print_string.h"
#include "scene/main/scene_tree.h"

#include "os_window_embed.h"
#include "os_window_server.h"

/* ---------------------------------------------------------------------- */
/* Lifecycle                                                               */
/* ---------------------------------------------------------------------- */

NativeWindowFlags OSWindow::_make_native_flags() const {
	NativeWindowFlags f;
	f.borderless = flags[FLAG_BORDERLESS];
	f.transparent = flags[FLAG_TRANSPARENT];
	f.always_on_top = flags[FLAG_ALWAYS_ON_TOP];
	f.no_focus = flags[FLAG_UNFOCUSABLE];
	f.resizable = flags[FLAG_RESIZABLE];
	f.transient = flags[FLAG_TRANSIENT];
	f.skip_taskbar = flags[FLAG_SKIP_TASKBAR];
	return f;
}

void OSWindow::_create_window() {
	create_queued = false;
	if (!is_inside_tree() || mode != MODE_NONE) {
		return;
	}
	if (Engine::get_singleton()->is_editor_hint()) {
		return;
	}

	OSWindowServer *server = OSWindowServer::get_singleton();
	ERR_FAIL_COND(!server);

	String reason;
	if (server->can_create_native(&reason)) {
		native = NativeWindow::create(this, title, Rect2(window_position, get_size()), _make_native_flags(), visible);
		if (native) {
			mode = MODE_NATIVE;
			set_vflip(false); // Render target stays bottom-up, same as the window surface.
			server->register_window(this);
			return;
		}
		reason = "The platform failed to create the window (see errors above).";
	}

	print_verbose("OSWindow '" + String(get_name()) + "': native window unavailable: " + reason);

	if (!allow_embedded_fallback) {
		return;
	}

	Viewport *host = get_parent() ? get_parent()->get_viewport() : nullptr;
	ERR_FAIL_COND_MSG(!host, "OSWindow needs a parent to embed into.");

	embed = memnew(OSWindowEmbedLayer);
	embed->set_name("_OSWindowEmbed_" + String(get_name()));
	embed->get_surface()->set_window(this);
	host->add_child(embed);

	mode = MODE_EMBEDDED;
	set_vflip(true); // Drawn as a regular texture, so flip like any 3.x ViewportTexture.
	_update_embed();
}

void OSWindow::_destroy_window() {
	if (native) {
		if (OSWindowServer::get_singleton()) {
			OSWindowServer::get_singleton()->unregister_window(this);
		}
		memdelete(native);
		native = nullptr;
	}

	if (embed) {
		embed->get_surface()->set_window(nullptr);
		embed->queue_delete();
		embed = nullptr;
	}

	pending_events.clear();
	focused = false;
	mouse_inside = false;
	button_mask = 0;
	mode = MODE_NONE;
}

void OSWindow::_notification(int p_what) {
	switch (p_what) {
		case NOTIFICATION_ENTER_TREE: {
			// SceneTree's idle_frame fires even while the tree is paused, unlike
			// internal processing; windows must keep pumping events regardless.
			get_tree()->connect("idle_frame", this, "_idle_frame");
			if (!create_queued) {
				create_queued = true;
				call_deferred("_create_window");
			}
		} break;

		case NOTIFICATION_EXIT_TREE: {
			_destroy_window();
			get_tree()->disconnect("idle_frame", this, "_idle_frame");
		} break;
	}
}

void OSWindow::_idle_frame() {
	if (mode == MODE_NATIVE) {
		OSWindowServer::get_singleton()->poll_events();
	}
	_flush_pending_events();
	if (mode == MODE_EMBEDDED) {
		_update_embed();
	}
}

/* ---------------------------------------------------------------------- */
/* Events                                                                  */
/* ---------------------------------------------------------------------- */

void OSWindow::native_window_event(NativeWindowListener::Event p_event) {
	PendingEvent pe;
	pe.type = p_event;
	pending_events.push_back(pe);
}

void OSWindow::native_window_input(const Ref<InputEvent> &p_event) {
	PendingEvent pe;
	pe.input = p_event;
	pending_events.push_back(pe);
}

void OSWindow::_embed_event(NativeWindowListener::Event p_event) {
	native_window_event(p_event);
}

void OSWindow::_forward_input(const Ref<InputEvent> &p_event) {
	if (p_event.is_null() || !is_inside_tree() || is_input_disabled()) {
		return;
	}

	Ref<InputEventMouse> me = p_event;
	if (me.is_valid()) {
		button_mask = me->get_button_mask();
	}

	input(p_event);
	if (!is_input_handled()) {
		unhandled_input(p_event);
	}
}

void OSWindow::_flush_pending_events() {
	if (pending_events.empty()) {
		return;
	}

	// Handlers may free us or queue more events; work on a copy.
	List<PendingEvent> events = pending_events;
	pending_events.clear();

	for (List<PendingEvent>::Element *E = events.front(); E; E = E->next()) {
		if (!is_inside_tree()) {
			return;
		}
		const PendingEvent &pe = E->get();

		if (pe.type < 0) {
			_forward_input(pe.input);
			continue;
		}

		switch (pe.type) {
			case EVENT_CLOSE_REQUEST: {
				emit_signal("close_requested");
			} break;
			case EVENT_FOCUS_IN: {
				if (!focused) {
					focused = true;
					emit_signal("focus_entered");
				}
			} break;
			case EVENT_FOCUS_OUT: {
				if (focused) {
					focused = false;
					notification(NOTIFICATION_WM_FOCUS_OUT);
					emit_signal("focus_exited");
				}
			} break;
			case EVENT_MOUSE_ENTER: {
				if (!mouse_inside) {
					mouse_inside = true;
					emit_signal("mouse_entered");
				}
			} break;
			case EVENT_MOUSE_EXIT: {
				if (mouse_inside) {
					mouse_inside = false;
					if (button_mask == 0) {
						// 3.x keeps GUI hover on WM_MOUSE_EXIT; a motion event
						// outside every Control clears it (hover styles, tooltips).
						Ref<InputEventMouseMotion> mm;
						mm.instance();
						mm->set_position(Vector2(-100000, -100000));
						mm->set_global_position(mm->get_position());
						_forward_input(mm);
					}
					notification(NOTIFICATION_WM_MOUSE_EXIT);
					emit_signal("mouse_exited");
				}
			} break;
			case EVENT_MOVED: {
				if (native) {
					Point2 p = native->get_position();
					if (p != window_position) {
						window_position = p;
						emit_signal("window_moved", window_position);
					}
				}
			} break;
			case EVENT_RESIZED: {
				if (native) {
					Size2 s = native->get_size();
					if (s.x > 0 && s.y > 0 && s != get_size()) {
						syncing_from_native = true;
						set_size(s); // Emits size_changed.
						syncing_from_native = false;
					}
				}
			} break;
			case EVENT_SCALE_CHANGED: {
				emit_signal("display_scale_changed", get_display_scale());
			} break;
		}
	}
}

void OSWindow::_on_size_changed() {
	if (native && !syncing_from_native) {
		native->set_size(get_size());
	}
	if (embed) {
		_update_embed();
	}
}

void OSWindow::_update_embed() {
	if (!embed || !embed->is_inside_tree()) {
		return;
	}
	OSWindowEmbedSurface *s = embed->get_surface();
	Viewport *host = embed->Node::get_viewport();
	if (!host) {
		return;
	}

	// window_position is in screen pixels; make it relative to the host.
	Point2 origin_px = window_position;
	if (host == get_tree()->get_root()) {
		origin_px -= OS::get_singleton()->get_window_position();
	}

	// CanvasLayers are affected by the viewport's stretch transform.
	Transform2D inv = host->get_final_transform().affine_inverse();
	s->set_position(inv.xform(origin_px));
	s->set_size(inv.basis_xform(get_size()));
	s->set_focus_mode(flags[FLAG_UNFOCUSABLE] ? Control::FOCUS_NONE : Control::FOCUS_CLICK);
	s->set_visible(visible);
	s->update();
}

/* ---------------------------------------------------------------------- */
/* Properties                                                              */
/* ---------------------------------------------------------------------- */

void OSWindow::set_title(const String &p_title) {
	title = p_title;
	if (native) {
		native->set_title(title);
	}
}

String OSWindow::get_title() const {
	return title;
}

void OSWindow::set_window_position(const Point2 &p_position) {
	window_position = p_position.round();
	if (native) {
		native->set_position(window_position);
	}
}

Point2 OSWindow::get_window_position() const {
	return window_position;
}

void OSWindow::set_flag(Flag p_flag, bool p_enabled) {
	ERR_FAIL_INDEX(p_flag, FLAG_MAX);
	flags[p_flag] = p_enabled;

	if (p_flag == FLAG_TRANSPARENT) {
		set_transparent_background(p_enabled);
	}
	if (native) {
		native->set_flags(_make_native_flags());
	}
	if (embed) {
		_update_embed();
	}
}

bool OSWindow::get_flag(Flag p_flag) const {
	ERR_FAIL_INDEX_V(p_flag, FLAG_MAX, false);
	return flags[p_flag];
}

void OSWindow::set_visible(bool p_visible) {
	visible = p_visible;
	if (native) {
		native->set_visible(visible);
	}
	if (embed) {
		_update_embed();
	}
}

bool OSWindow::is_visible() const {
	return visible;
}

void OSWindow::set_allow_embedded_fallback(bool p_allow) {
	allow_embedded_fallback = p_allow;
}

bool OSWindow::is_embedded_fallback_allowed() const {
	return allow_embedded_fallback;
}

OSWindow::Mode OSWindow::get_mode() const {
	return mode;
}

bool OSWindow::is_native() const {
	return mode == MODE_NATIVE;
}

bool OSWindow::is_native_supported() const {
	OSWindowServer *server = OSWindowServer::get_singleton();
	return server && server->can_create_native();
}

void OSWindow::grab_focus() {
	if (native) {
		native->grab_focus();
	} else if (embed) {
		embed->get_surface()->grab_focus();
	}
}

bool OSWindow::has_focus() const {
	return focused;
}

float OSWindow::get_display_scale() const {
	if (native) {
		return native->get_scale();
	}
	return OS::get_singleton()->get_screen_scale();
}

/* ---------------------------------------------------------------------- */
/* Bindings                                                                */
/* ---------------------------------------------------------------------- */

void OSWindow::_bind_methods() {
	ClassDB::bind_method(D_METHOD("_create_window"), &OSWindow::_create_window);
	ClassDB::bind_method(D_METHOD("_on_size_changed"), &OSWindow::_on_size_changed);
	ClassDB::bind_method(D_METHOD("_idle_frame"), &OSWindow::_idle_frame);

	ClassDB::bind_method(D_METHOD("set_title", "title"), &OSWindow::set_title);
	ClassDB::bind_method(D_METHOD("get_title"), &OSWindow::get_title);
	ClassDB::bind_method(D_METHOD("set_window_position", "position"), &OSWindow::set_window_position);
	ClassDB::bind_method(D_METHOD("get_window_position"), &OSWindow::get_window_position);
	ClassDB::bind_method(D_METHOD("set_flag", "flag", "enabled"), &OSWindow::set_flag);
	ClassDB::bind_method(D_METHOD("get_flag", "flag"), &OSWindow::get_flag);
	ClassDB::bind_method(D_METHOD("set_visible", "visible"), &OSWindow::set_visible);
	ClassDB::bind_method(D_METHOD("is_visible"), &OSWindow::is_visible);
	ClassDB::bind_method(D_METHOD("set_allow_embedded_fallback", "allow"), &OSWindow::set_allow_embedded_fallback);
	ClassDB::bind_method(D_METHOD("is_embedded_fallback_allowed"), &OSWindow::is_embedded_fallback_allowed);

	ClassDB::bind_method(D_METHOD("get_mode"), &OSWindow::get_mode);
	ClassDB::bind_method(D_METHOD("is_native"), &OSWindow::is_native);
	ClassDB::bind_method(D_METHOD("is_native_supported"), &OSWindow::is_native_supported);
	ClassDB::bind_method(D_METHOD("grab_focus"), &OSWindow::grab_focus);
	ClassDB::bind_method(D_METHOD("has_focus"), &OSWindow::has_focus);
	ClassDB::bind_method(D_METHOD("get_display_scale"), &OSWindow::get_display_scale);

	ADD_GROUP("Window", "");
	ADD_PROPERTY(PropertyInfo(Variant::STRING, "title"), "set_title", "get_title");
	ADD_PROPERTY(PropertyInfo(Variant::VECTOR2, "window_position"), "set_window_position", "get_window_position");
	ADD_PROPERTY(PropertyInfo(Variant::BOOL, "visible"), "set_visible", "is_visible");
	ADD_PROPERTYI(PropertyInfo(Variant::BOOL, "borderless"), "set_flag", "get_flag", FLAG_BORDERLESS);
	ADD_PROPERTYI(PropertyInfo(Variant::BOOL, "transparent"), "set_flag", "get_flag", FLAG_TRANSPARENT);
	ADD_PROPERTYI(PropertyInfo(Variant::BOOL, "always_on_top"), "set_flag", "get_flag", FLAG_ALWAYS_ON_TOP);
	ADD_PROPERTYI(PropertyInfo(Variant::BOOL, "unfocusable"), "set_flag", "get_flag", FLAG_UNFOCUSABLE);
	ADD_PROPERTYI(PropertyInfo(Variant::BOOL, "resizable"), "set_flag", "get_flag", FLAG_RESIZABLE);
	ADD_PROPERTYI(PropertyInfo(Variant::BOOL, "transient"), "set_flag", "get_flag", FLAG_TRANSIENT);
	ADD_PROPERTYI(PropertyInfo(Variant::BOOL, "skip_taskbar"), "set_flag", "get_flag", FLAG_SKIP_TASKBAR);
	ADD_PROPERTY(PropertyInfo(Variant::BOOL, "allow_embedded_fallback"), "set_allow_embedded_fallback", "is_embedded_fallback_allowed");

	ADD_SIGNAL(MethodInfo("close_requested"));
	ADD_SIGNAL(MethodInfo("focus_entered"));
	ADD_SIGNAL(MethodInfo("focus_exited"));
	ADD_SIGNAL(MethodInfo("mouse_entered"));
	ADD_SIGNAL(MethodInfo("mouse_exited"));
	ADD_SIGNAL(MethodInfo("window_moved", PropertyInfo(Variant::VECTOR2, "position")));
	ADD_SIGNAL(MethodInfo("display_scale_changed", PropertyInfo(Variant::REAL, "scale")));

	BIND_ENUM_CONSTANT(FLAG_BORDERLESS);
	BIND_ENUM_CONSTANT(FLAG_TRANSPARENT);
	BIND_ENUM_CONSTANT(FLAG_ALWAYS_ON_TOP);
	BIND_ENUM_CONSTANT(FLAG_UNFOCUSABLE);
	BIND_ENUM_CONSTANT(FLAG_RESIZABLE);
	BIND_ENUM_CONSTANT(FLAG_TRANSIENT);
	BIND_ENUM_CONSTANT(FLAG_SKIP_TASKBAR);
	BIND_ENUM_CONSTANT(FLAG_MAX);

	BIND_ENUM_CONSTANT(MODE_NONE);
	BIND_ENUM_CONSTANT(MODE_NATIVE);
	BIND_ENUM_CONSTANT(MODE_EMBEDDED);
}

OSWindow::OSWindow() {
	for (int i = 0; i < FLAG_MAX; i++) {
		flags[i] = false;
	}
	flags[FLAG_RESIZABLE] = true;
	flags[FLAG_TRANSIENT] = true;

	// Sensible defaults for a GUI window; all can be changed like any Viewport.
	set_usage(USAGE_2D);
	set_hdr(false);
	set_update_mode(UPDATE_ALWAYS);
	set_size(Size2(320, 180));

	connect("size_changed", this, "_on_size_changed");
}

OSWindow::~OSWindow() {
	if (native || embed) {
		_destroy_window();
	}
}
