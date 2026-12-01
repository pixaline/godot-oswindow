/*************************************************************************/
/*  native_window_x11.cpp                                                */
/*************************************************************************/
/*  Xlib + GLX.                                                          */
/*                                                                       */
/*  Two X connections are involved, on purpose:                          */
/*   - Our windows are created on a private Display connection, so their */
/*     events are delivered to us and never reach Godot's event thread   */
/*     (OS_X11 assumes every event on its connection is for its window). */
/*   - Rendering goes through Godot's own Display + GLXContext. X window */
/*     IDs are server-global, so a GLXWindow created on Godot's          */
/*     connection can wrap our window, and Godot's context (same         */
/*     FBConfig) can be made current on it. No context sharing needed.   */
/*************************************************************************/

#include "../native_window.h"

#include "core/map.h"
#include "core/os/keyboard.h"
#include "core/os/os.h"
#include "core/print_string.h"
#include "platform/x11/key_mapping_x11.h"

#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>

#include <GL/glx.h>

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef void (*PFN_OSW_glXSwapIntervalEXT)(Display *, GLXDrawable, int);
typedef int (*PFN_OSW_glXSwapIntervalMESA)(unsigned int);

class NativeWindowX11;

static Display *osw_dpy = nullptr; // Private connection for our windows' events.
static Map<unsigned long, NativeWindowX11 *> osw_windows;

static struct {
	Atom wm_protocols;
	Atom wm_delete_window;
	Atom motif_wm_hints;
	Atom net_wm_state;
	Atom net_wm_state_above;
	Atom net_wm_state_skip_taskbar;
	Atom net_wm_state_skip_pager;
	Atom net_wm_window_type;
	Atom net_wm_window_type_normal;
	Atom net_wm_window_type_utility;
	Atom net_wm_name;
	Atom net_active_window;
	Atom utf8_string;
} osw_atoms;

static PFN_OSW_glXSwapIntervalEXT osw_glXSwapIntervalEXT = nullptr;
static PFN_OSW_glXSwapIntervalMESA osw_glXSwapIntervalMESA = nullptr;
static bool osw_glx_loaded = false;

static void _osw_load_glx() {
	if (osw_glx_loaded) {
		return;
	}
	osw_glx_loaded = true;
	osw_glXSwapIntervalEXT = (PFN_OSW_glXSwapIntervalEXT)glXGetProcAddressARB((const GLubyte *)"glXSwapIntervalEXT");
	osw_glXSwapIntervalMESA = (PFN_OSW_glXSwapIntervalMESA)glXGetProcAddressARB((const GLubyte *)"glXSwapIntervalMESA");
}

static bool _osw_open_display(Display *p_host_dpy) {
	if (osw_dpy) {
		return true;
	}
	osw_dpy = XOpenDisplay(DisplayString(p_host_dpy));
	if (!osw_dpy) {
		return false;
	}

	osw_atoms.wm_protocols = XInternAtom(osw_dpy, "WM_PROTOCOLS", False);
	osw_atoms.wm_delete_window = XInternAtom(osw_dpy, "WM_DELETE_WINDOW", False);
	osw_atoms.motif_wm_hints = XInternAtom(osw_dpy, "_MOTIF_WM_HINTS", False);
	osw_atoms.net_wm_state = XInternAtom(osw_dpy, "_NET_WM_STATE", False);
	osw_atoms.net_wm_state_above = XInternAtom(osw_dpy, "_NET_WM_STATE_ABOVE", False);
	osw_atoms.net_wm_state_skip_taskbar = XInternAtom(osw_dpy, "_NET_WM_STATE_SKIP_TASKBAR", False);
	osw_atoms.net_wm_state_skip_pager = XInternAtom(osw_dpy, "_NET_WM_STATE_SKIP_PAGER", False);
	osw_atoms.net_wm_window_type = XInternAtom(osw_dpy, "_NET_WM_WINDOW_TYPE", False);
	osw_atoms.net_wm_window_type_normal = XInternAtom(osw_dpy, "_NET_WM_WINDOW_TYPE_NORMAL", False);
	osw_atoms.net_wm_window_type_utility = XInternAtom(osw_dpy, "_NET_WM_WINDOW_TYPE_UTILITY", False);
	osw_atoms.net_wm_name = XInternAtom(osw_dpy, "_NET_WM_NAME", False);
	osw_atoms.net_active_window = XInternAtom(osw_dpy, "_NET_ACTIVE_WINDOW", False);
	osw_atoms.utf8_string = XInternAtom(osw_dpy, "UTF8_STRING", False);
	return true;
}

class NativeWindowX11 : public NativeWindow {
public:
	NativeWindowListener *listener = nullptr;

	Display *host_dpy = nullptr; // Godot's connection (rendering).
	::Window host_window = 0; // Godot's main window (transient-for).
	GLXFBConfig fbconfig = nullptr;

	::Window xwin = 0; // On osw_dpy.
	::Window root = 0;
	Colormap colormap = 0;
	GLXWindow glx_win = 0; // On host_dpy.

	NativeWindowFlags flags;
	bool alpha_available = false;
	bool visible = false;
	bool mapped = false;
	bool focused = false;
	bool swap_interval_set = false;
	int width = 1;
	int height = 1;

	int button_mask = 0;
	Point2 last_mouse_pos;
	bool has_last_mouse_pos = false;
	unsigned int echo_keycode = 0;
	Time last_click_time = 0;
	int last_click_button = 0;
	Point2 last_click_pos;

	/* --- WM properties --- */

	void _apply_motif() {
		struct {
			unsigned long flags;
			unsigned long functions;
			unsigned long decorations;
			long input_mode;
			unsigned long status;
		} hints;
		memset(&hints, 0, sizeof(hints));
		hints.flags = 2; // MWM_HINTS_DECORATIONS
		hints.decorations = flags.borderless ? 0 : 1;
		XChangeProperty(osw_dpy, xwin, osw_atoms.motif_wm_hints, osw_atoms.motif_wm_hints, 32, PropModeReplace, (unsigned char *)&hints, 5);
	}

	void _apply_size_hints(const Point2 &p_pos) {
		XSizeHints *sh = XAllocSizeHints();
		sh->flags = PPosition | USPosition;
		sh->x = (int)p_pos.x;
		sh->y = (int)p_pos.y;
		if (!flags.resizable) {
			sh->flags |= PMinSize | PMaxSize;
			sh->min_width = sh->max_width = width;
			sh->min_height = sh->max_height = height;
		}
		XSetWMNormalHints(osw_dpy, xwin, sh);
		XFree(sh);
	}

	void _apply_wm_hints() {
		XWMHints *wh = XAllocWMHints();
		wh->flags = InputHint;
		wh->input = flags.no_focus ? False : True;
		XSetWMHints(osw_dpy, xwin, wh);
		XFree(wh);
	}

	void _apply_transient_and_type() {
		if (flags.transient && host_window) {
			XSetTransientForHint(osw_dpy, xwin, host_window);
		} else {
			XDeleteProperty(osw_dpy, xwin, XA_WM_TRANSIENT_FOR);
		}
		Atom type = flags.transient ? osw_atoms.net_wm_window_type_utility : osw_atoms.net_wm_window_type_normal;
		XChangeProperty(osw_dpy, xwin, osw_atoms.net_wm_window_type, XA_ATOM, 32, PropModeReplace, (unsigned char *)&type, 1);
	}

	// Before mapping: write _NET_WM_STATE directly (the WM reads it on map).
	void _apply_state_property() {
		Atom states[3];
		int n = 0;
		if (flags.always_on_top) {
			states[n++] = osw_atoms.net_wm_state_above;
		}
		if (flags.skip_taskbar) {
			states[n++] = osw_atoms.net_wm_state_skip_taskbar;
			states[n++] = osw_atoms.net_wm_state_skip_pager;
		}
		XChangeProperty(osw_dpy, xwin, osw_atoms.net_wm_state, XA_ATOM, 32, PropModeReplace, (unsigned char *)states, n);
	}

	// After mapping: EWMH requires client messages to the root window.
	void _send_state_message(Atom p_state, bool p_enable) {
		XEvent xev;
		memset(&xev, 0, sizeof(xev));
		xev.type = ClientMessage;
		xev.xclient.window = xwin;
		xev.xclient.message_type = osw_atoms.net_wm_state;
		xev.xclient.format = 32;
		xev.xclient.data.l[0] = p_enable ? 1 : 0; // _NET_WM_STATE_ADD / _REMOVE
		xev.xclient.data.l[1] = p_state;
		xev.xclient.data.l[3] = 1; // Source: application.
		XSendEvent(osw_dpy, root, False, SubstructureRedirectMask | SubstructureNotifyMask, &xev);
	}

	void _apply_all(const Point2 &p_pos) {
		_apply_motif();
		_apply_size_hints(p_pos);
		_apply_wm_hints();
		_apply_transient_and_type();
		if (mapped) {
			_send_state_message(osw_atoms.net_wm_state_above, flags.always_on_top);
			_send_state_message(osw_atoms.net_wm_state_skip_taskbar, flags.skip_taskbar);
			_send_state_message(osw_atoms.net_wm_state_skip_pager, flags.skip_taskbar);
		} else {
			_apply_state_property();
		}
		XSetWMProtocols(osw_dpy, xwin, &osw_atoms.wm_delete_window, 1);
	}

	/* --- Input --- */

	static void _set_modifiers(Ref<InputEventWithModifiers> p_ev, unsigned int p_state) {
		p_ev->set_shift((p_state & ShiftMask) != 0);
		p_ev->set_control((p_state & ControlMask) != 0);
		p_ev->set_alt((p_state & Mod1Mask) != 0);
		p_ev->set_metakey((p_state & Mod4Mask) != 0);
	}

	void _send_button(int p_button, bool p_pressed, bool p_double, const Point2 &p_pos, unsigned int p_state, int p_mask) {
		Ref<InputEventMouseButton> mb;
		mb.instance();
		_set_modifiers(mb, p_state);
		mb->set_button_index(p_button);
		mb->set_pressed(p_pressed);
		mb->set_doubleclick(p_double);
		mb->set_position(p_pos);
		mb->set_global_position(p_pos);
		mb->set_button_mask(p_mask);
		listener->native_window_input(mb);
	}

	void _handle_button(XButtonEvent &p_ev, bool p_pressed) {
		static const int map[10] = { 0, BUTTON_LEFT, BUTTON_MIDDLE, BUTTON_RIGHT, BUTTON_WHEEL_UP, BUTTON_WHEEL_DOWN, BUTTON_WHEEL_LEFT, BUTTON_WHEEL_RIGHT, BUTTON_XBUTTON1, BUTTON_XBUTTON2 };
		if (p_ev.button < 1 || p_ev.button > 9) {
			return;
		}
		int button = map[p_ev.button];
		Point2 pos(p_ev.x, p_ev.y);

		if (button >= BUTTON_WHEEL_UP && button <= BUTTON_WHEEL_RIGHT) {
			// X sends press+release per wheel step; emit Godot's pair on press.
			if (p_pressed) {
				_send_button(button, true, false, pos, p_ev.state, button_mask | (1 << (button - 1)));
				_send_button(button, false, false, pos, p_ev.state, button_mask);
			}
			return;
		}

		bool dbl = false;
		if (p_pressed) {
			button_mask |= (1 << (button - 1));
			if (button == last_click_button && (p_ev.time - last_click_time) < 400 && pos.distance_to(last_click_pos) < 5) {
				dbl = true;
				last_click_button = 0;
			} else {
				last_click_button = button;
				last_click_time = p_ev.time;
				last_click_pos = pos;
			}
		} else {
			button_mask &= ~(1 << (button - 1));
		}

		_send_button(button, p_pressed, dbl, pos, p_ev.state, button_mask);
	}

	void _handle_motion(XMotionEvent &p_ev) {
		Point2 pos(p_ev.x, p_ev.y);
		Ref<InputEventMouseMotion> mm;
		mm.instance();
		_set_modifiers(mm, p_ev.state);
		mm->set_position(pos);
		mm->set_global_position(pos);
		mm->set_button_mask(button_mask);
		mm->set_relative(has_last_mouse_pos ? pos - last_mouse_pos : Vector2());
		last_mouse_pos = pos;
		has_last_mouse_pos = true;
		listener->native_window_input(mm);
	}

	void _handle_key(XKeyEvent &p_ev, bool p_pressed, bool p_echo) {
		char buf[64];
		KeySym keysym_text = 0;
		XLookupString(&p_ev, buf, sizeof(buf) - 1, &keysym_text, nullptr);
		KeySym keysym_key = XLookupKeysym(&p_ev, 0);

		unsigned int keycode = KeyMappingX11::get_keycode(keysym_key);
		if (keycode >= 'a' && keycode <= 'z') {
			keycode -= 'a' - 'A';
		}
		unsigned int physical = KeyMappingX11::get_scancode(p_ev.keycode);

		Ref<InputEventKey> k;
		k.instance();
		_set_modifiers(k, p_ev.state);
		k->set_pressed(p_pressed);
		k->set_echo(p_echo);
		k->set_scancode(keycode);
		k->set_physical_scancode(physical);

		if (p_pressed && keysym_text) {
			unsigned int unicode = KeyMappingX11::get_unicode_from_keysym(keysym_text);
			k->set_unicode(unicode >= 32 ? unicode : 0);
		}

		listener->native_window_input(k);
	}

	void handle_event(XEvent &p_ev) {
		switch (p_ev.type) {
			case ClientMessage: {
				if ((Atom)p_ev.xclient.data.l[0] == osw_atoms.wm_delete_window) {
					listener->native_window_event(NativeWindowListener::EVENT_CLOSE_REQUEST);
				}
			} break;
			case ConfigureNotify: {
				if (p_ev.xconfigure.width != width || p_ev.xconfigure.height != height) {
					width = p_ev.xconfigure.width;
					height = p_ev.xconfigure.height;
					listener->native_window_event(NativeWindowListener::EVENT_RESIZED);
				}
				listener->native_window_event(NativeWindowListener::EVENT_MOVED);
			} break;
			case MapNotify: {
				mapped = true;
			} break;
			case UnmapNotify: {
				mapped = false;
			} break;
			case FocusIn: {
				if (p_ev.xfocus.mode == NotifyGrab || p_ev.xfocus.mode == NotifyUngrab) {
					break;
				}
				focused = true;
				listener->native_window_event(NativeWindowListener::EVENT_FOCUS_IN);
			} break;
			case FocusOut: {
				if (p_ev.xfocus.mode == NotifyGrab || p_ev.xfocus.mode == NotifyUngrab) {
					break;
				}
				focused = false;
				listener->native_window_event(NativeWindowListener::EVENT_FOCUS_OUT);
			} break;
			case EnterNotify: {
				if (p_ev.xcrossing.detail == NotifyInferior) {
					break;
				}
				listener->native_window_event(NativeWindowListener::EVENT_MOUSE_ENTER);
			} break;
			case LeaveNotify: {
				if (p_ev.xcrossing.detail == NotifyInferior) {
					break;
				}
				has_last_mouse_pos = false;
				listener->native_window_event(NativeWindowListener::EVENT_MOUSE_EXIT);
			} break;
			case MotionNotify: {
				_handle_motion(p_ev.xmotion);
			} break;
			case ButtonPress: {
				_handle_button(p_ev.xbutton, true);
			} break;
			case ButtonRelease: {
				_handle_button(p_ev.xbutton, false);
			} break;
			case KeyPress: {
				bool echo = (echo_keycode != 0 && echo_keycode == p_ev.xkey.keycode);
				echo_keycode = 0;
				_handle_key(p_ev.xkey, true, echo);
			} break;
			case KeyRelease: {
				// Auto-repeat shows up as Release+Press with the same timestamp.
				if (XEventsQueued(osw_dpy, QueuedAfterReading)) {
					XEvent next;
					XPeekEvent(osw_dpy, &next);
					if (next.type == KeyPress && next.xkey.window == p_ev.xkey.window &&
							next.xkey.keycode == p_ev.xkey.keycode && next.xkey.time == p_ev.xkey.time) {
						echo_keycode = p_ev.xkey.keycode;
						break;
					}
				}
				_handle_key(p_ev.xkey, false, false);
			} break;
		}
	}

	/* --- NativeWindow interface --- */

	virtual bool make_current(const NativeHostContext &p_host) {
		if (!glx_win || !p_host.valid) {
			return false;
		}
		Display *dpy = (Display *)p_host.ptr[0];
		GLXContext ctx = (GLXContext)p_host.ptr[3];
		if (!glXMakeContextCurrent(dpy, glx_win, glx_win, ctx)) {
			return false;
		}
		if (!swap_interval_set) {
			swap_interval_set = true;
			_osw_load_glx();
			if (osw_glXSwapIntervalEXT) {
				osw_glXSwapIntervalEXT(dpy, glx_win, 0);
			} else if (osw_glXSwapIntervalMESA) {
				osw_glXSwapIntervalMESA(0); // Mesa applies it to the current drawable.
			} else {
				WARN_PRINT_ONCE("OSWindow: no GLX swap control; secondary windows may wait for vblank.");
			}
		}
		return true;
	}

	virtual void swap_buffers() {
		glXSwapBuffers(host_dpy, glx_win);
	}

	virtual Size2 get_surface_size() const {
		return Size2(width, height);
	}

	virtual void set_title(const String &p_title) {
		CharString utf8 = p_title.utf8();
		XStoreName(osw_dpy, xwin, utf8.get_data());
		XChangeProperty(osw_dpy, xwin, osw_atoms.net_wm_name, osw_atoms.utf8_string, 8, PropModeReplace, (unsigned char *)utf8.get_data(), utf8.length());
		XFlush(osw_dpy);
	}

	virtual void set_position(const Point2 &p_pos) {
		XMoveWindow(osw_dpy, xwin, (int)p_pos.x, (int)p_pos.y);
		XFlush(osw_dpy);
	}

	virtual Point2 get_position() const {
		int x = 0, y = 0;
		::Window child;
		XTranslateCoordinates(osw_dpy, xwin, root, 0, 0, &x, &y, &child);
		return Point2(x, y);
	}

	virtual void set_size(const Size2 &p_size) {
		width = MAX(1, (int)p_size.x);
		height = MAX(1, (int)p_size.y);
		if (!flags.resizable) {
			_apply_size_hints(get_position());
		}
		XResizeWindow(osw_dpy, xwin, width, height);
		XFlush(osw_dpy);
	}

	virtual Size2 get_size() const {
		return Size2(width, height);
	}

	virtual void set_flags(const NativeWindowFlags &p_flags) {
		if (p_flags.transparent && !alpha_available) {
			WARN_PRINT_ONCE("OSWindow: transparency needs Project Settings > display/window/per_pixel_transparency/allowed and a compositor.");
		}
		flags = p_flags;
		_apply_all(get_position());
		XFlush(osw_dpy);
	}

	virtual void set_visible(bool p_visible) {
		visible = p_visible;
		if (visible) {
			_apply_state_property();
			XMapRaised(osw_dpy, xwin);
		} else {
			XUnmapWindow(osw_dpy, xwin);
		}
		XFlush(osw_dpy);
	}

	virtual void grab_focus() {
		if (flags.no_focus || !mapped) {
			return;
		}
		XEvent xev;
		memset(&xev, 0, sizeof(xev));
		xev.type = ClientMessage;
		xev.xclient.window = xwin;
		xev.xclient.message_type = osw_atoms.net_active_window;
		xev.xclient.format = 32;
		xev.xclient.data.l[0] = 1; // Source: application.
		xev.xclient.data.l[1] = CurrentTime;
		XSendEvent(osw_dpy, root, False, SubstructureRedirectMask | SubstructureNotifyMask, &xev);
		XFlush(osw_dpy);
	}

	virtual bool has_focus() const {
		return focused;
	}

	virtual float get_scale() const {
		return OS::get_singleton()->get_screen_scale();
	}

	virtual ~NativeWindowX11() {
		if (glx_win) {
			// Never leave Godot's context bound to the surface we destroy.
			if (glXGetCurrentDrawable() == glx_win && host_window) {
				glXMakeCurrent(host_dpy, host_window, glXGetCurrentContext());
			}
			glXDestroyWindow(host_dpy, glx_win);
			XFlush(host_dpy);
		}
		if (xwin) {
			osw_windows.erase(xwin);
			XDestroyWindow(osw_dpy, xwin);
		}
		if (colormap) {
			XFreeColormap(osw_dpy, colormap);
		}
		if (osw_dpy) {
			XFlush(osw_dpy);
		}
	}
};

/* ---------------------------------------------------------------------- */
/* Statics                                                                 */
/* ---------------------------------------------------------------------- */

bool NativeWindow::is_supported(String *r_reason) {
	if (!glXGetCurrentContext() || !glXGetCurrentDisplay()) {
		if (r_reason) {
			*r_reason = "No GLX context is current on this thread.";
		}
		return false;
	}
	return true;
}

NativeWindow *NativeWindow::create(NativeWindowListener *p_listener, const String &p_title, const Rect2 &p_rect, const NativeWindowFlags &p_flags, bool p_visible) {
	Display *host_dpy = glXGetCurrentDisplay();
	GLXContext host_ctx = glXGetCurrentContext();
	ERR_FAIL_COND_V_MSG(!host_dpy || !host_ctx, nullptr, "OSWindow: Godot's GLX context is not current.");

	// Find the exact FBConfig Godot's context uses; our window must match it.
	int fbconfig_id = 0, screen = 0;
	glXQueryContext(host_dpy, host_ctx, GLX_FBCONFIG_ID, &fbconfig_id);
	glXQueryContext(host_dpy, host_ctx, GLX_SCREEN, &screen);

	int attribs[] = { GLX_FBCONFIG_ID, fbconfig_id, None };
	int count = 0;
	GLXFBConfig *configs = glXChooseFBConfig(host_dpy, screen, attribs, &count);
	ERR_FAIL_COND_V_MSG(!configs || count < 1, nullptr, "OSWindow: can't find Godot's GLXFBConfig.");
	GLXFBConfig fbconfig = configs[0];
	XFree(configs);

	int visual_id = 0, alpha_size = 0;
	glXGetFBConfigAttrib(host_dpy, fbconfig, GLX_VISUAL_ID, &visual_id);
	glXGetFBConfigAttrib(host_dpy, fbconfig, GLX_ALPHA_SIZE, &alpha_size);

	ERR_FAIL_COND_V_MSG(!_osw_open_display(host_dpy), nullptr, "OSWindow: can't open a second X display connection.");

	XVisualInfo tmpl;
	memset(&tmpl, 0, sizeof(tmpl));
	tmpl.visualid = (VisualID)visual_id;
	tmpl.screen = screen;
	int vcount = 0;
	XVisualInfo *vi = XGetVisualInfo(osw_dpy, VisualIDMask | VisualScreenMask, &tmpl, &vcount);
	ERR_FAIL_COND_V_MSG(!vi || vcount < 1, nullptr, "OSWindow: Godot's visual is not available.");

	NativeWindowX11 *w = memnew(NativeWindowX11);
	w->host_dpy = host_dpy;
	w->host_window = (::Window)glXGetCurrentDrawable();
	w->fbconfig = fbconfig;
	w->flags = p_flags;
	w->alpha_available = alpha_size > 0;
	w->width = MAX(1, (int)p_rect.size.x);
	w->height = MAX(1, (int)p_rect.size.y);
	w->root = RootWindow(osw_dpy, screen);

	if (p_flags.transparent && !w->alpha_available) {
		WARN_PRINT_ONCE("OSWindow: transparency needs Project Settings > display/window/per_pixel_transparency/allowed and a compositor.");
	}

	w->colormap = XCreateColormap(osw_dpy, w->root, vi->visual, AllocNone);

	XSetWindowAttributes swa;
	memset(&swa, 0, sizeof(swa));
	swa.colormap = w->colormap;
	swa.border_pixel = 0;
	swa.background_pixmap = None; // No server-side clear: avoids flashes on transparent windows.
	swa.event_mask = ExposureMask | StructureNotifyMask | FocusChangeMask |
			KeyPressMask | KeyReleaseMask |
			ButtonPressMask | ButtonReleaseMask | PointerMotionMask |
			EnterWindowMask | LeaveWindowMask;

	w->xwin = XCreateWindow(osw_dpy, w->root,
			(int)p_rect.position.x, (int)p_rect.position.y, w->width, w->height,
			0, vi->depth, InputOutput, vi->visual,
			CWColormap | CWBorderPixel | CWBackPixmap | CWEventMask, &swa);
	XFree(vi);

	if (!w->xwin) {
		memdelete(w);
		ERR_FAIL_V_MSG(nullptr, "OSWindow: XCreateWindow failed.");
	}
	osw_windows[w->xwin] = w;

	w->set_title(p_title);
	w->_apply_all(p_rect.position);

	// The window must exist server-side before Godot's connection wraps it.
	XSync(osw_dpy, False);

	w->glx_win = glXCreateWindow(host_dpy, fbconfig, w->xwin, nullptr);
	if (!w->glx_win) {
		memdelete(w);
		ERR_FAIL_V_MSG(nullptr, "OSWindow: glXCreateWindow failed.");
	}

	w->listener = p_listener;

	if (p_visible) {
		w->set_visible(true);
		// Many WMs ignore the initial position; ask again once mapped.
		XMoveWindow(osw_dpy, w->xwin, (int)p_rect.position.x, (int)p_rect.position.y);
		XFlush(osw_dpy);
	}

	return w;
}

void NativeWindow::process_events() {
	if (!osw_dpy) {
		return;
	}
	while (XPending(osw_dpy) > 0) {
		XEvent ev;
		XNextEvent(osw_dpy, &ev);
		Map<unsigned long, NativeWindowX11 *>::Element *E = osw_windows.find(ev.xany.window);
		if (E && E->get()->listener) {
			E->get()->handle_event(ev);
		}
	}
}

bool NativeWindow::save_host_context(NativeHostContext &r_host) {
	// GLXDrawables are XIDs; stored as pointer-sized integers.
	r_host.ptr[0] = (void *)glXGetCurrentDisplay();
	r_host.ptr[1] = (void *)(uintptr_t)glXGetCurrentDrawable();
	r_host.ptr[2] = (void *)(uintptr_t)glXGetCurrentReadDrawable();
	r_host.ptr[3] = (void *)glXGetCurrentContext();
	r_host.valid = r_host.ptr[0] && r_host.ptr[1] && r_host.ptr[3];
	return r_host.valid;
}

void NativeWindow::restore_host_context(const NativeHostContext &p_host) {
	if (!p_host.valid) {
		return;
	}
	GLXDrawable draw = (GLXDrawable)(uintptr_t)p_host.ptr[1];
	GLXDrawable read = p_host.ptr[2] ? (GLXDrawable)(uintptr_t)p_host.ptr[2] : draw;
	glXMakeContextCurrent((Display *)p_host.ptr[0], draw, read, (GLXContext)p_host.ptr[3]);
}
