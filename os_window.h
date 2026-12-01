/*************************************************************************/
/*  os_window.h                                                          */
/*************************************************************************/
/*  OSWindow: a Viewport that shows up as its own OS window.             */
/*  Falls back to drawing inside the main window ("embedded") where      */
/*  native windows aren't available (mobile, web, threaded renderer...). */
/*************************************************************************/

#ifndef OS_WINDOW_H
#define OS_WINDOW_H

#include "core/list.h"
#include "scene/main/viewport.h"

#include "gl_presenter.h"
#include "native_window.h"

class OSWindowEmbedLayer;

class OSWindow : public Viewport, public NativeWindowListener {
	GDCLASS(OSWindow, Viewport);

public:
	enum Flag {
		FLAG_BORDERLESS,
		FLAG_TRANSPARENT,
		FLAG_ALWAYS_ON_TOP,
		FLAG_UNFOCUSABLE,
		FLAG_RESIZABLE,
		FLAG_TRANSIENT,
		FLAG_SKIP_TASKBAR,
		FLAG_MAX,
	};

	enum Mode {
		MODE_NONE, // Not created (not in tree, editor, or no fallback allowed).
		MODE_NATIVE,
		MODE_EMBEDDED,
	};

private:
	struct PendingEvent {
		int type = -1; // NativeWindowListener::Event, or -1 for input.
		Ref<InputEvent> input;
	};

	String title;
	Point2 window_position = Point2(100, 100);
	bool flags[FLAG_MAX];
	bool visible = true;
	bool allow_embedded_fallback = true;

	Mode mode = MODE_NONE;
	NativeWindow *native = nullptr;
	GLPresenterState presenter_state;
	OSWindowEmbedLayer *embed = nullptr;

	List<PendingEvent> pending_events;
	bool syncing_from_native = false;
	bool focused = false;
	bool mouse_inside = false;
	int button_mask = 0;
	bool create_queued = false;

	NativeWindowFlags _make_native_flags() const;
	void _create_window();
	void _destroy_window();
	void _flush_pending_events();
	void _on_size_changed();
	void _idle_frame();
	void _update_embed();

protected:
	void _notification(int p_what);
	static void _bind_methods();

public:
	// NativeWindowListener
	virtual void native_window_event(NativeWindowListener::Event p_event);
	virtual void native_window_input(const Ref<InputEvent> &p_event);

	// Internal, used by OSWindowServer / embed proxy.
	NativeWindow *_get_native() const { return native; }
	GLPresenterState &_get_presenter_state() { return presenter_state; }
	void _forward_input(const Ref<InputEvent> &p_event);
	void _embed_event(NativeWindowListener::Event p_event);

	void set_title(const String &p_title);
	String get_title() const;

	void set_window_position(const Point2 &p_position);
	Point2 get_window_position() const;

	void set_flag(Flag p_flag, bool p_enabled);
	bool get_flag(Flag p_flag) const;

	void set_visible(bool p_visible);
	bool is_visible() const;

	void set_allow_embedded_fallback(bool p_allow);
	bool is_embedded_fallback_allowed() const;

	Mode get_mode() const;
	bool is_native() const;
	bool is_native_supported() const;

	void grab_focus();
	bool has_focus() const;
	float get_display_scale() const;

	OSWindow();
	~OSWindow();
};

VARIANT_ENUM_CAST(OSWindow::Flag);
VARIANT_ENUM_CAST(OSWindow::Mode);

#endif // OS_WINDOW_H
