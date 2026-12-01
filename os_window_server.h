/*************************************************************************/
/*  os_window_server.h                                                   */
/*************************************************************************/
/*  Internal singleton: presents every native OSWindow once per frame,   */
/*  right after Godot has drawn and swapped its own window.              */
/*************************************************************************/

#ifndef OS_WINDOW_SERVER_H
#define OS_WINDOW_SERVER_H

#include "core/object.h"
#include "core/vector.h"

class OSWindow;

class OSWindowServer : public Object {
	GDCLASS(OSWindowServer, Object);

	static OSWindowServer *singleton;

	Vector<OSWindow *> windows;
	bool connected = false;
	uint64_t last_polled_frame = UINT64_MAX;

	void _frame_post_draw();

protected:
	static void _bind_methods();

public:
	static OSWindowServer *get_singleton() { return singleton; }

	// Whether a new native window may be created right now.
	bool can_create_native(String *r_reason = nullptr) const;

	void register_window(OSWindow *p_window);
	void unregister_window(OSWindow *p_window); // Also releases its GL state.

	// Called by every OSWindow each idle frame; only pumps once per frame.
	void poll_events();

	OSWindowServer();
	~OSWindowServer();
};

#endif // OS_WINDOW_SERVER_H
