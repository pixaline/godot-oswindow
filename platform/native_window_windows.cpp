/*************************************************************************/
/*  native_window_windows.cpp                                            */
/*************************************************************************/
/*  Win32 + WGL. Each window gets the *same pixel format* as Godot's     */
/*  main window, so Godot's own HGLRC can be made current on it          */
/*  (wglMakeCurrent(our_hdc, godot_hglrc)) - no context sharing needed.  */
/*  Per-pixel transparency uses DWM blur-behind, exactly like Godot's    */
/*  OS.window_per_pixel_transparency_enabled.                            */
/*************************************************************************/

#include "../native_window.h"

#include "core/os/keyboard.h"
#include "core/os/os.h"
#include "core/print_string.h"
#include "platform/windows/key_mapping_windows.h"

#include <dwmapi.h>
#include <windows.h>
#include <windowsx.h>

#include <math.h>

#ifndef WM_DPICHANGED
#define WM_DPICHANGED 0x02E0
#endif
#ifndef WM_MOUSEHWHEEL
#define WM_MOUSEHWHEEL 0x020E
#endif

typedef BOOL(WINAPI *PFN_OSW_wglSwapIntervalEXT)(int);
typedef int(WINAPI *PFN_OSW_wglGetSwapIntervalEXT)(void);
typedef UINT(WINAPI *PFN_OSW_GetDpiForWindow)(HWND);
typedef HRESULT(WINAPI *PFN_OSW_DwmEnableBlurBehindWindow)(HWND, const DWM_BLURBEHIND *);

static const wchar_t *OSW_WINDOW_CLASS = L"GodotOSWindow";
static bool osw_class_registered = false;

static PFN_OSW_wglSwapIntervalEXT osw_wglSwapIntervalEXT = nullptr;
static PFN_OSW_wglGetSwapIntervalEXT osw_wglGetSwapIntervalEXT = nullptr;
static bool osw_wgl_loaded = false;

static PFN_OSW_GetDpiForWindow osw_GetDpiForWindow = nullptr;
static bool osw_user32_loaded = false;

// dwmapi.dll doesn't exist before Vista; load it at runtime so XP builds
// link and run (transparent windows are simply opaque there).
static PFN_OSW_DwmEnableBlurBehindWindow osw_DwmEnableBlurBehindWindow = nullptr;
static bool osw_dwmapi_loaded = false;

static void _osw_load_dwmapi() {
	if (osw_dwmapi_loaded) {
		return;
	}
	osw_dwmapi_loaded = true;
	HMODULE dwmapi = LoadLibraryW(L"dwmapi.dll");
	if (dwmapi) {
		osw_DwmEnableBlurBehindWindow = (PFN_OSW_DwmEnableBlurBehindWindow)(void *)GetProcAddress(dwmapi, "DwmEnableBlurBehindWindow");
	}
}

static void _osw_load_wgl() {
	// Needs a current context; only called from save_host_context().
	if (osw_wgl_loaded) {
		return;
	}
	osw_wgl_loaded = true;
	osw_wglSwapIntervalEXT = (PFN_OSW_wglSwapIntervalEXT)wglGetProcAddress("wglSwapIntervalEXT");
	osw_wglGetSwapIntervalEXT = (PFN_OSW_wglGetSwapIntervalEXT)wglGetProcAddress("wglGetSwapIntervalEXT");
}

static void _osw_load_user32() {
	if (osw_user32_loaded) {
		return;
	}
	osw_user32_loaded = true;
	HMODULE user32 = GetModuleHandleW(L"user32.dll");
	if (user32) {
		osw_GetDpiForWindow = (PFN_OSW_GetDpiForWindow)(void *)GetProcAddress(user32, "GetDpiForWindow");
	}
}

static LRESULT CALLBACK _osw_wnd_proc(HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam);

class NativeWindowWindows : public NativeWindow {
public:
	NativeWindowListener *listener = nullptr;
	HWND hwnd = NULL;
	HDC hdc = NULL;
	HWND host_hwnd = NULL;
	bool alpha_available = false;

	NativeWindowFlags flags;
	bool visible = false;
	bool focused = false;
	bool mouse_tracked = false;
	Point2 last_mouse_pos;
	bool has_last_mouse_pos = false;

	void _compute_style(DWORD &r_style, DWORD &r_ex_style) const {
		r_style = WS_CLIPCHILDREN | WS_CLIPSIBLINGS;
		if (flags.borderless) {
			r_style |= WS_POPUP;
		} else {
			r_style |= WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
			if (flags.resizable) {
				r_style |= WS_THICKFRAME | WS_MAXIMIZEBOX;
			}
		}

		r_ex_style = 0;
		if (flags.no_focus) {
			r_ex_style |= WS_EX_NOACTIVATE;
		}
		if (flags.skip_taskbar) {
			r_ex_style |= WS_EX_TOOLWINDOW;
		} else if (!flags.transient) {
			r_ex_style |= WS_EX_APPWINDOW;
		}
		if (flags.always_on_top) {
			r_ex_style |= WS_EX_TOPMOST;
		}
	}

	RECT _client_to_window_rect(const Point2 &p_pos, const Size2 &p_size) const {
		DWORD style, ex_style;
		_compute_style(style, ex_style);
		RECT r;
		r.left = (LONG)p_pos.x;
		r.top = (LONG)p_pos.y;
		r.right = r.left + MAX(1, (LONG)p_size.x);
		r.bottom = r.top + MAX(1, (LONG)p_size.y);
		AdjustWindowRectEx(&r, style, FALSE, ex_style);
		return r;
	}

	void _apply_transparency() {
		_osw_load_dwmapi();
		if (!osw_DwmEnableBlurBehindWindow) {
			if (flags.transparent) {
				WARN_PRINT_ONCE("OSWindow: per-pixel transparency needs Windows Vista or later (DWM).");
			}
			return;
		}
		const bool want = flags.transparent && alpha_available;
		DWM_BLURBEHIND bb;
		ZeroMemory(&bb, sizeof(bb));
		HRGN rgn = CreateRectRgn(0, 0, -1, -1); // Empty region: alpha without blur.
		bb.dwFlags = DWM_BB_ENABLE | DWM_BB_BLURREGION;
		bb.hRgnBlur = rgn;
		bb.fEnable = want ? TRUE : FALSE;
		osw_DwmEnableBlurBehindWindow(hwnd, &bb);
		DeleteObject(rgn);
	}

	void _get_modifiers(Ref<InputEventWithModifiers> p_ev) const {
		p_ev->set_shift((GetKeyState(VK_SHIFT) & 0x8000) != 0);
		p_ev->set_control((GetKeyState(VK_CONTROL) & 0x8000) != 0);
		p_ev->set_alt((GetKeyState(VK_MENU) & 0x8000) != 0);
		p_ev->set_metakey(((GetKeyState(VK_LWIN) | GetKeyState(VK_RWIN)) & 0x8000) != 0);
	}

	static int _mask_from_wparam(WPARAM wParam) {
		int mask = 0;
		if (wParam & MK_LBUTTON) {
			mask |= BUTTON_MASK_LEFT;
		}
		if (wParam & MK_RBUTTON) {
			mask |= BUTTON_MASK_RIGHT;
		}
		if (wParam & MK_MBUTTON) {
			mask |= BUTTON_MASK_MIDDLE;
		}
		if (wParam & MK_XBUTTON1) {
			mask |= BUTTON_MASK_XBUTTON1;
		}
		if (wParam & MK_XBUTTON2) {
			mask |= BUTTON_MASK_XBUTTON2;
		}
		return mask;
	}

	void _send_mouse_button(int p_button, bool p_pressed, bool p_double, const Point2 &p_pos, int p_mask, float p_factor = 1.0) {
		Ref<InputEventMouseButton> mb;
		mb.instance();
		_get_modifiers(mb);
		mb->set_button_index(p_button);
		mb->set_pressed(p_pressed);
		mb->set_doubleclick(p_double);
		mb->set_position(p_pos);
		mb->set_global_position(p_pos);
		mb->set_button_mask(p_mask);
		mb->set_factor(p_factor);
		listener->native_window_input(mb);
	}

	void _send_key(UINT uMsg, WPARAM wParam, LPARAM lParam) {
		const bool pressed = (uMsg == WM_KEYDOWN || uMsg == WM_SYSKEYDOWN);

		Ref<InputEventKey> k;
		k.instance();
		_get_modifiers(k);
		k->set_pressed(pressed);

		if ((lParam & (1 << 24)) && wParam == VK_RETURN) {
			k->set_scancode(KEY_KP_ENTER);
		} else {
			k->set_scancode(KeyMappingWindows::get_keysym((unsigned int)wParam));
		}
		k->set_physical_scancode(KeyMappingWindows::get_scansym((lParam >> 16) & 0xFF, (lParam & (1 << 24)) != 0));
		k->set_echo(pressed && (lParam & (1 << 30)));

		if (pressed) {
			// TranslateMessage (in Godot's pump) has already queued the
			// matching WM_CHAR; take it so text and key arrive together.
			uint32_t unicode = 0;
			MSG m;
			if (PeekMessageW(&m, hwnd, WM_CHAR, WM_CHAR, PM_REMOVE) || PeekMessageW(&m, hwnd, WM_SYSCHAR, WM_SYSCHAR, PM_REMOVE)) {
				unicode = (uint32_t)m.wParam;
				if (unicode >= 0xD800 && unicode <= 0xDBFF) {
					MSG m2;
					if (PeekMessageW(&m2, hwnd, WM_CHAR, WM_CHAR, PM_REMOVE) && m2.wParam >= 0xDC00 && m2.wParam <= 0xDFFF) {
						unicode = 0x10000 + ((unicode - 0xD800) << 10) + ((uint32_t)m2.wParam - 0xDC00);
					} else {
						unicode = 0;
					}
				}
			}
			if (unicode < 32) {
				unicode = 0;
			}
			k->set_unicode(unicode);

			// AltGr reports Ctrl+Alt; don't treat AltGr text as a shortcut.
			if (unicode && (GetKeyState(VK_RMENU) & 0x8000)) {
				k->set_alt(false);
				k->set_control(false);
			}
		}

		listener->native_window_input(k);
	}

	void _send_char(WPARAM wParam) {
		// A WM_CHAR nobody consumed (IME commit, dead-key sequences...).
		uint32_t unicode = (uint32_t)wParam;
		if (unicode < 32 || (unicode >= 0xD800 && unicode <= 0xDFFF)) {
			return;
		}
		Ref<InputEventKey> k;
		k.instance();
		_get_modifiers(k);
		k->set_pressed(true);
		k->set_unicode(unicode);
		listener->native_window_input(k);
	}

	LRESULT wnd_proc(UINT uMsg, WPARAM wParam, LPARAM lParam) {
		switch (uMsg) {
			case WM_CLOSE: {
				listener->native_window_event(NativeWindowListener::EVENT_CLOSE_REQUEST);
				return 0;
			}
			case WM_ERASEBKGND: {
				return 1;
			}
			case WM_PAINT: {
				ValidateRect(hwnd, NULL); // Presented every frame by OSWindowServer.
				return 0;
			}
			case WM_MOUSEACTIVATE: {
				if (flags.no_focus) {
					return MA_NOACTIVATE;
				}
			} break;
			case WM_SETFOCUS: {
				focused = true;
				listener->native_window_event(NativeWindowListener::EVENT_FOCUS_IN);
			} break;
			case WM_KILLFOCUS: {
				focused = false;
				listener->native_window_event(NativeWindowListener::EVENT_FOCUS_OUT);
			} break;
			case WM_MOVE: {
				listener->native_window_event(NativeWindowListener::EVENT_MOVED);
			} break;
			case WM_SIZE: {
				if (wParam != SIZE_MINIMIZED) {
					listener->native_window_event(NativeWindowListener::EVENT_RESIZED);
				}
			} break;
			case WM_DPICHANGED: {
				RECT *r = (RECT *)lParam;
				SetWindowPos(hwnd, NULL, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
				listener->native_window_event(NativeWindowListener::EVENT_SCALE_CHANGED);
				return 0;
			}
			case WM_SETCURSOR: {
				if (LOWORD(lParam) == HTCLIENT) {
					// Mirror whatever shape Godot's GUI last asked for.
					static const LPCTSTR cursors[OS::CURSOR_MAX] = {
						IDC_ARROW, IDC_IBEAM, IDC_HAND, IDC_CROSS, IDC_WAIT, IDC_APPSTARTING,
						IDC_ARROW, IDC_ARROW, IDC_NO, IDC_SIZENS, IDC_SIZEWE, IDC_SIZENESW,
						IDC_SIZENWSE, IDC_SIZEALL, IDC_SIZENS, IDC_SIZEWE, IDC_HELP
					};
					int shape = (int)OS::get_singleton()->get_cursor_shape();
					if (shape < 0 || shape >= OS::CURSOR_MAX) {
						shape = OS::CURSOR_ARROW;
					}
					SetCursor(LoadCursor(NULL, cursors[shape]));
					return TRUE;
				}
			} break;

			case WM_MOUSEMOVE: {
				if (!mouse_tracked) {
					TRACKMOUSEEVENT tme;
					tme.cbSize = sizeof(tme);
					tme.dwFlags = TME_LEAVE;
					tme.hwndTrack = hwnd;
					tme.dwHoverTime = HOVER_DEFAULT;
					TrackMouseEvent(&tme);
					mouse_tracked = true;
					listener->native_window_event(NativeWindowListener::EVENT_MOUSE_ENTER);
				}

				Point2 pos(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
				Ref<InputEventMouseMotion> mm;
				mm.instance();
				_get_modifiers(mm);
				mm->set_position(pos);
				mm->set_global_position(pos);
				mm->set_button_mask(_mask_from_wparam(wParam));
				mm->set_relative(has_last_mouse_pos ? pos - last_mouse_pos : Vector2());
				last_mouse_pos = pos;
				has_last_mouse_pos = true;
				listener->native_window_input(mm);
			} break;
			case WM_MOUSELEAVE: {
				mouse_tracked = false;
				has_last_mouse_pos = false;
				listener->native_window_event(NativeWindowListener::EVENT_MOUSE_EXIT);
			} break;

			case WM_LBUTTONDOWN:
			case WM_LBUTTONUP:
			case WM_LBUTTONDBLCLK:
			case WM_RBUTTONDOWN:
			case WM_RBUTTONUP:
			case WM_RBUTTONDBLCLK:
			case WM_MBUTTONDOWN:
			case WM_MBUTTONUP:
			case WM_MBUTTONDBLCLK:
			case WM_XBUTTONDOWN:
			case WM_XBUTTONUP:
			case WM_XBUTTONDBLCLK: {
				int button = BUTTON_LEFT;
				bool pressed = true;
				bool dbl = false;
				switch (uMsg) {
					case WM_LBUTTONUP:
						pressed = false;
						FALLTHROUGH;
					case WM_LBUTTONDOWN:
						button = BUTTON_LEFT;
						break;
					case WM_LBUTTONDBLCLK:
						button = BUTTON_LEFT;
						dbl = true;
						break;
					case WM_RBUTTONUP:
						pressed = false;
						FALLTHROUGH;
					case WM_RBUTTONDOWN:
						button = BUTTON_RIGHT;
						break;
					case WM_RBUTTONDBLCLK:
						button = BUTTON_RIGHT;
						dbl = true;
						break;
					case WM_MBUTTONUP:
						pressed = false;
						FALLTHROUGH;
					case WM_MBUTTONDOWN:
						button = BUTTON_MIDDLE;
						break;
					case WM_MBUTTONDBLCLK:
						button = BUTTON_MIDDLE;
						dbl = true;
						break;
					case WM_XBUTTONUP:
						pressed = false;
						FALLTHROUGH;
					case WM_XBUTTONDOWN:
						button = (GET_XBUTTON_WPARAM(wParam) == XBUTTON1) ? BUTTON_XBUTTON1 : BUTTON_XBUTTON2;
						break;
					case WM_XBUTTONDBLCLK:
						button = (GET_XBUTTON_WPARAM(wParam) == XBUTTON1) ? BUTTON_XBUTTON1 : BUTTON_XBUTTON2;
						dbl = true;
						break;
				}

				int mask = _mask_from_wparam(GET_KEYSTATE_WPARAM(wParam));
				if (pressed && mask != 0) {
					SetCapture(hwnd); // Keep receiving the drag outside the window.
				} else if (!pressed && mask == 0) {
					ReleaseCapture();
				}

				Point2 pos(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
				_send_mouse_button(button, pressed, dbl, pos, mask);

				if (uMsg == WM_XBUTTONDOWN || uMsg == WM_XBUTTONUP || uMsg == WM_XBUTTONDBLCLK) {
					return TRUE;
				}
				return 0;
			}

			case WM_MOUSEWHEEL:
			case WM_MOUSEHWHEEL: {
				int delta = GET_WHEEL_DELTA_WPARAM(wParam);
				if (delta == 0) {
					return 0;
				}
				POINT p;
				p.x = GET_X_LPARAM(lParam); // Wheel positions are in screen coordinates.
				p.y = GET_Y_LPARAM(lParam);
				ScreenToClient(hwnd, &p);
				Point2 pos(p.x, p.y);

				int button;
				if (uMsg == WM_MOUSEWHEEL) {
					button = delta > 0 ? BUTTON_WHEEL_UP : BUTTON_WHEEL_DOWN;
				} else {
					button = delta > 0 ? BUTTON_WHEEL_RIGHT : BUTTON_WHEEL_LEFT;
				}
				float factor = fabsf((float)delta) / (float)WHEEL_DELTA;
				int mask = _mask_from_wparam(GET_KEYSTATE_WPARAM(wParam));
				_send_mouse_button(button, true, false, pos, mask | (1 << (button - 1)), factor);
				_send_mouse_button(button, false, false, pos, mask, factor);
				return 0;
			}

			case WM_KEYDOWN:
			case WM_KEYUP: {
				_send_key(uMsg, wParam, lParam);
				return 0;
			}
			case WM_SYSKEYDOWN:
			case WM_SYSKEYUP: {
				_send_key(uMsg, wParam, lParam);
				// Keep Alt+F4 -> WM_CLOSE -> close_requested working.
				if (uMsg == WM_SYSKEYDOWN && wParam == VK_F4) {
					break;
				}
				return 0;
			}
			case WM_CHAR: {
				_send_char(wParam);
				return 0;
			}
		}

		return DefWindowProcW(hwnd, uMsg, wParam, lParam);
	}

	/* NativeWindow interface */

	virtual bool make_current(const NativeHostContext &p_host) {
		if (!hdc || !p_host.valid) {
			return false;
		}
		if (!wglMakeCurrent(hdc, (HGLRC)p_host.ptr[1])) {
			return false;
		}
		if (osw_wglSwapIntervalEXT) {
			osw_wglSwapIntervalEXT(0); // Never let our swaps wait for vblank.
		}
		return true;
	}

	virtual void swap_buffers() {
		SwapBuffers(hdc);
	}

	virtual Size2 get_surface_size() const {
		return get_size();
	}

	virtual void set_title(const String &p_title) {
		SetWindowTextW(hwnd, p_title.c_str());
	}

	virtual void set_position(const Point2 &p_pos) {
		RECT r = _client_to_window_rect(p_pos, get_size());
		SetWindowPos(hwnd, NULL, r.left, r.top, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
	}

	virtual Point2 get_position() const {
		POINT p;
		p.x = 0;
		p.y = 0;
		ClientToScreen(hwnd, &p);
		return Point2(p.x, p.y);
	}

	virtual void set_size(const Size2 &p_size) {
		RECT r = _client_to_window_rect(get_position(), p_size);
		SetWindowPos(hwnd, NULL, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
	}

	virtual Size2 get_size() const {
		RECT r;
		GetClientRect(hwnd, &r);
		return Size2(r.right - r.left, r.bottom - r.top);
	}

	virtual void set_flags(const NativeWindowFlags &p_flags) {
		Point2 pos = get_position();
		Size2 size = get_size();

		if (p_flags.transparent && !alpha_available) {
			WARN_PRINT_ONCE("OSWindow: transparency needs Project Settings > display/window/per_pixel_transparency/allowed.");
		}

		flags = p_flags;

		DWORD style, ex_style;
		_compute_style(style, ex_style);
		if (IsWindowVisible(hwnd)) {
			style |= WS_VISIBLE;
		}
		SetWindowLongPtrW(hwnd, GWL_STYLE, (LONG_PTR)style);
		SetWindowLongPtrW(hwnd, GWL_EXSTYLE, (LONG_PTR)(ex_style & ~WS_EX_TOPMOST));
		// Changing the owner after creation is done through GWLP_HWNDPARENT.
		SetWindowLongPtrW(hwnd, GWLP_HWNDPARENT, (LONG_PTR)(flags.transient ? host_hwnd : NULL));

		RECT r = _client_to_window_rect(pos, size);
		SetWindowPos(hwnd, flags.always_on_top ? HWND_TOPMOST : HWND_NOTOPMOST,
				r.left, r.top, r.right - r.left, r.bottom - r.top,
				SWP_FRAMECHANGED | SWP_NOACTIVATE);

		_apply_transparency();
	}

	virtual void set_visible(bool p_visible) {
		visible = p_visible;
		// Never steal focus by just showing; use grab_focus() for that.
		ShowWindow(hwnd, visible ? SW_SHOWNOACTIVATE : SW_HIDE);
	}

	virtual void grab_focus() {
		if (flags.no_focus) {
			return;
		}
		SetForegroundWindow(hwnd);
		SetFocus(hwnd);
	}

	virtual bool has_focus() const {
		return focused;
	}

	virtual float get_scale() const {
		_osw_load_user32();
		if (osw_GetDpiForWindow) {
			UINT dpi = osw_GetDpiForWindow(hwnd);
			if (dpi > 0) {
				return dpi / 96.0f;
			}
		}
		return 1.0f;
	}

	virtual ~NativeWindowWindows() {
		if (hwnd) {
			if (GetCapture() == hwnd) {
				ReleaseCapture();
			}
			// Normally never true (presents always restore Godot's surface),
			// but never leave Godot's context bound to a dead window.
			if (hdc && wglGetCurrentDC() == hdc && host_hwnd) {
				HDC host_dc = GetDC(host_hwnd); // CS_OWNDC: same DC Godot uses.
				wglMakeCurrent(host_dc, wglGetCurrentContext());
			}
			SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
			if (hdc) {
				ReleaseDC(hwnd, hdc);
			}
			DestroyWindow(hwnd);
		}
	}
};

static LRESULT CALLBACK _osw_wnd_proc(HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam) {
	if (uMsg == WM_NCCREATE) {
		CREATESTRUCTW *cs = (CREATESTRUCTW *)lParam;
		NativeWindowWindows *w = (NativeWindowWindows *)cs->lpCreateParams;
		if (w) {
			w->hwnd = hWnd;
		}
		SetWindowLongPtrW(hWnd, GWLP_USERDATA, (LONG_PTR)w);
	}

	NativeWindowWindows *w = (NativeWindowWindows *)GetWindowLongPtrW(hWnd, GWLP_USERDATA);
	if (w && w->listener) {
		return w->wnd_proc(uMsg, wParam, lParam);
	}
	return DefWindowProcW(hWnd, uMsg, wParam, lParam);
}

/* ---------------------------------------------------------------------- */
/* Statics                                                                 */
/* ---------------------------------------------------------------------- */

bool NativeWindow::is_supported(String *r_reason) {
	if (!wglGetCurrentContext() || !wglGetCurrentDC()) {
		if (r_reason) {
			*r_reason = "No OpenGL context is current on this thread.";
		}
		return false;
	}
	return true;
}

NativeWindow *NativeWindow::create(NativeWindowListener *p_listener, const String &p_title, const Rect2 &p_rect, const NativeWindowFlags &p_flags, bool p_visible) {
	HDC host_dc = wglGetCurrentDC();
	HGLRC host_rc = wglGetCurrentContext();
	ERR_FAIL_COND_V_MSG(!host_dc || !host_rc, nullptr, "OSWindow: Godot's GL context is not current.");

	int pixel_format = GetPixelFormat(host_dc);
	PIXELFORMATDESCRIPTOR pfd;
	ZeroMemory(&pfd, sizeof(pfd));
	ERR_FAIL_COND_V_MSG(pixel_format == 0 || !DescribePixelFormat(host_dc, pixel_format, sizeof(pfd), &pfd), nullptr, "OSWindow: can't query Godot's pixel format.");

	HINSTANCE hinstance = GetModuleHandleW(NULL);
	if (!osw_class_registered) {
		WNDCLASSEXW wc;
		ZeroMemory(&wc, sizeof(wc));
		wc.cbSize = sizeof(wc);
		wc.style = CS_OWNDC | CS_DBLCLKS | CS_HREDRAW | CS_VREDRAW;
		wc.lpfnWndProc = _osw_wnd_proc;
		wc.hInstance = hinstance;
		wc.hIcon = LoadIcon(NULL, IDI_WINLOGO);
		wc.hCursor = NULL; // Set in WM_SETCURSOR.
		wc.hbrBackground = NULL;
		wc.lpszClassName = OSW_WINDOW_CLASS;
		ERR_FAIL_COND_V_MSG(!RegisterClassExW(&wc), nullptr, "OSWindow: RegisterClassExW failed.");
		osw_class_registered = true;
	}

	NativeWindowWindows *w = memnew(NativeWindowWindows);
	w->listener = nullptr; // Ignore messages sent during creation.
	w->flags = p_flags;
	w->host_hwnd = WindowFromDC(host_dc);
	w->alpha_available = pfd.cAlphaBits > 0;

	if (p_flags.transparent && !w->alpha_available) {
		WARN_PRINT_ONCE("OSWindow: transparency needs Project Settings > display/window/per_pixel_transparency/allowed.");
	}

	DWORD style, ex_style;
	w->_compute_style(style, ex_style);
	RECT r = w->_client_to_window_rect(p_rect.position, p_rect.size);

	HWND hwnd = CreateWindowExW(ex_style, OSW_WINDOW_CLASS, p_title.c_str(), style,
			r.left, r.top, r.right - r.left, r.bottom - r.top,
			p_flags.transient ? w->host_hwnd : NULL, NULL, hinstance, w);
	if (!hwnd) {
		memdelete(w);
		ERR_FAIL_V_MSG(nullptr, "OSWindow: CreateWindowExW failed.");
	}
	w->hwnd = hwnd;
	w->hdc = GetDC(hwnd);

	if (!w->hdc || !SetPixelFormat(w->hdc, pixel_format, &pfd)) {
		memdelete(w);
		ERR_FAIL_V_MSG(nullptr, "OSWindow: SetPixelFormat failed (must match Godot's).");
	}

	w->_apply_transparency();
	w->listener = p_listener;

	if (p_visible) {
		w->set_visible(true);
	}
	if (p_flags.always_on_top) {
		SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
	}

	return w;
}

void NativeWindow::process_events() {
	// Godot's OS_Windows::process_events() uses PeekMessage(NULL, ...), which
	// already dispatches messages for every window on the main thread.
}

bool NativeWindow::save_host_context(NativeHostContext &r_host) {
	r_host.ptr[0] = (void *)wglGetCurrentDC();
	r_host.ptr[1] = (void *)wglGetCurrentContext();
	r_host.valid = r_host.ptr[0] != nullptr && r_host.ptr[1] != nullptr;
	if (!r_host.valid) {
		return false;
	}
	_osw_load_wgl();
	r_host.value = osw_wglGetSwapIntervalEXT ? osw_wglGetSwapIntervalEXT() : -1;
	return true;
}

void NativeWindow::restore_host_context(const NativeHostContext &p_host) {
	if (!p_host.valid) {
		return;
	}
	wglMakeCurrent((HDC)p_host.ptr[0], (HGLRC)p_host.ptr[1]);
	if (osw_wglSwapIntervalEXT && p_host.value >= 0) {
		osw_wglSwapIntervalEXT(p_host.value);
	}
}
