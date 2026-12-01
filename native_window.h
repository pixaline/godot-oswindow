/*************************************************************************/
/*  native_window.h                                                      */
/*************************************************************************/
/*  Platform abstraction for a secondary OS window that is presented     */
/*  with Godot's own OpenGL context (Windows/X11) or a context shared    */
/*  with it (macOS). One implementation per platform lives in            */
/*  platform/native_window_<platform>.*                                  */
/*************************************************************************/

#ifndef NATIVE_WINDOW_H
#define NATIVE_WINDOW_H

#include "core/math/rect2.h"
#include "core/math/vector2.h"
#include "core/os/input_event.h"
#include "core/ustring.h"

struct NativeWindowFlags {
	bool borderless = false;
	bool transparent = false;
	bool always_on_top = false;
	bool no_focus = false;
	bool resizable = true;
	bool transient = true; // Owned by / stays above the main game window.
	bool skip_taskbar = false;
};

class NativeWindowListener {
public:
	enum Event {
		EVENT_CLOSE_REQUEST,
		EVENT_FOCUS_IN,
		EVENT_FOCUS_OUT,
		EVENT_MOUSE_ENTER,
		EVENT_MOUSE_EXIT,
		EVENT_MOVED,
		EVENT_RESIZED,
		EVENT_SCALE_CHANGED,
	};

	// Both are called on the main thread, from inside the platform event pump.
	// Implementations should queue and handle them later (see OSWindow).
	virtual void native_window_event(Event p_event) = 0;
	virtual void native_window_input(const Ref<InputEvent> &p_event) = 0;

	virtual ~NativeWindowListener() {}
};

// Snapshot of whatever GL context/surface Godot had current, so it can be
// restored after presenting secondary windows. Contents are platform specific.
struct NativeHostContext {
	void *ptr[4] = { nullptr, nullptr, nullptr, nullptr };
	int value = 0;
	bool valid = false;
};

class NativeWindow {
public:
	// True if this platform/build can create native windows right now.
	// Must be called on the thread that owns Godot's GL context.
	static bool is_supported(String *r_reason = nullptr);

	// Rect is the client area in screen pixels. Returns nullptr on failure.
	static NativeWindow *create(NativeWindowListener *p_listener, const String &p_title, const Rect2 &p_rect, const NativeWindowFlags &p_flags, bool p_visible);

	// Pumps events for platforms where Godot's own loop doesn't (X11). Main thread.
	static void process_events();

	// Called once around a batch of presents.
	static bool save_host_context(NativeHostContext &r_host);
	static void restore_host_context(const NativeHostContext &p_host);

	// Make this window's surface current for GL drawing. On Windows/X11 this
	// binds Godot's own context to this window's surface.
	virtual bool make_current(const NativeHostContext &p_host) = 0;
	virtual void swap_buffers() = 0;
	virtual Size2 get_surface_size() const = 0; // Pixels.

	virtual void set_title(const String &p_title) = 0;
	virtual void set_position(const Point2 &p_pos) = 0; // Client area, screen px.
	virtual Point2 get_position() const = 0;
	virtual void set_size(const Size2 &p_size) = 0; // Client area, px.
	virtual Size2 get_size() const = 0;
	virtual void set_flags(const NativeWindowFlags &p_flags) = 0;
	virtual void set_visible(bool p_visible) = 0;
	virtual void grab_focus() = 0;
	virtual bool has_focus() const = 0;
	virtual float get_scale() const = 0;

	virtual ~NativeWindow() {}
};

#endif // NATIVE_WINDOW_H
