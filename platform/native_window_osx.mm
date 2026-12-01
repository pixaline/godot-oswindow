/*************************************************************************/
/*  native_window_osx.mm                                                 */
/*************************************************************************/
/*  Cocoa + NSOpenGL. Each window gets its own NSOpenGLContext created   */
/*  with Godot's pixel format and sharing Godot's context, so the        */
/*  viewport texture can be sampled/blitted from it. Separate contexts   */
/*  also mean our GL state never touches Godot's.                        */
/*  Coordinates follow OS_OSX: top-left origin over all screens, scaled  */
/*  by the max screen scale (matches OS.window_position).                */
/*  Built with manual retain/release, like the rest of Godot 3.x/macOS.  */
/*************************************************************************/

#define GL_SILENCE_DEPRECATION

#include "../gl_presenter.h"
#include "../native_window.h"

#include "core/os/keyboard.h"
#include "core/os/os.h"
#include "core/print_string.h"
#include "core/project_settings.h"

#import <AppKit/AppKit.h>

#include <math.h>

class NativeWindowOSX;

/* ---------------------------------------------------------------------- */
/* Helpers                                                                 */
/* ---------------------------------------------------------------------- */

static bool _osw_hidpi_allowed() {
	return bool(GLOBAL_GET("display/window/dpi/allow_hidpi"));
}

// Same as OS_OSX::get_screen_max_scale().
static float _osw_max_scale() {
	if (!_osw_hidpi_allowed()) {
		return 1.0f;
	}
	float scale = 1.0f;
	for (NSScreen *screen in [NSScreen screens]) {
		scale = fmax(scale, [screen backingScaleFactor]);
	}
	return scale;
}

// Same as OS_OSX::get_screens_origin(): left-most x, top-most y, in scaled px.
static Point2 _osw_screens_origin(float p_scale) {
	Point2 origin;
	for (NSScreen *screen in [NSScreen screens]) {
		NSRect r = [screen frame];
		Point2 p = Point2(r.origin.x, r.origin.y + r.size.height) * p_scale;
		if (p.x < origin.x) {
			origin.x = p.x;
		}
		if (p.y > origin.y) {
			origin.y = p.y;
		}
	}
	return origin;
}

static NSUInteger _osw_style_mask(const NativeWindowFlags &p_flags) {
	NSUInteger mask;
	if (p_flags.borderless) {
		mask = NSWindowStyleMaskBorderless;
	} else {
		mask = NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable;
		if (p_flags.resizable) {
			mask |= NSWindowStyleMaskResizable;
		}
	}
	if (p_flags.no_focus) {
		mask |= NSWindowStyleMaskNonactivatingPanel;
	}
	return mask;
}

// Godot key code from a Cocoa key event.
static unsigned int _osw_translate_key(NSEvent *p_event) {
	switch ([p_event keyCode]) {
		case 0x24: return KEY_ENTER;
		case 0x4C: return KEY_KP_ENTER;
		case 0x30: return KEY_TAB;
		case 0x31: return KEY_SPACE;
		case 0x33: return KEY_BACKSPACE;
		case 0x35: return KEY_ESCAPE;
		case 0x75: return KEY_DELETE;
		case 0x73: return KEY_HOME;
		case 0x77: return KEY_END;
		case 0x74: return KEY_PAGEUP;
		case 0x79: return KEY_PAGEDOWN;
		case 0x7B: return KEY_LEFT;
		case 0x7C: return KEY_RIGHT;
		case 0x7D: return KEY_DOWN;
		case 0x7E: return KEY_UP;
		case 0x7A: return KEY_F1;
		case 0x78: return KEY_F2;
		case 0x63: return KEY_F3;
		case 0x76: return KEY_F4;
		case 0x60: return KEY_F5;
		case 0x61: return KEY_F6;
		case 0x62: return KEY_F7;
		case 0x64: return KEY_F8;
		case 0x65: return KEY_F9;
		case 0x6D: return KEY_F10;
		case 0x67: return KEY_F11;
		case 0x6F: return KEY_F12;
		case 0x38:
		case 0x3C: return KEY_SHIFT;
		case 0x3B:
		case 0x3E: return KEY_CONTROL;
		case 0x3A:
		case 0x3D: return KEY_ALT;
		case 0x37:
		case 0x36: return KEY_META;
		case 0x39: return KEY_CAPSLOCK;
	}

	if ([p_event type] == NSEventTypeFlagsChanged) {
		return 0;
	}

	// Printable keys: Godot's codes equal (upper-case) ASCII.
	NSString *chars = [p_event charactersIgnoringModifiers];
	if ([chars length] > 0) {
		unichar c = [chars characterAtIndex:0];
		if (c >= 'a' && c <= 'z') {
			c -= 'a' - 'A';
		}
		if (c >= 32 && c < 127) {
			return c;
		}
	}
	return 0;
}

static void _osw_set_modifiers(Ref<InputEventWithModifiers> p_ev, NSEventModifierFlags p_flags) {
	p_ev->set_shift((p_flags & NSEventModifierFlagShift) != 0);
	p_ev->set_control((p_flags & NSEventModifierFlagControl) != 0);
	p_ev->set_alt((p_flags & NSEventModifierFlagOption) != 0);
	p_ev->set_metakey((p_flags & NSEventModifierFlagCommand) != 0);
}

/* ---------------------------------------------------------------------- */
/* Objective-C classes                                                     */
/* ---------------------------------------------------------------------- */

@interface OSWPanel : NSPanel {
@public
	BOOL osw_can_become_key;
}
@end

@implementation OSWPanel
- (BOOL)canBecomeKeyWindow {
	return osw_can_become_key;
}
- (BOOL)canBecomeMainWindow {
	return NO; // Godot's window stays the main window.
}
@end

@interface OSWView : NSView {
@public
	NativeWindowOSX *owner;
	NSTrackingArea *tracking_area;
}
@end

@interface OSWDelegate : NSObject <NSWindowDelegate> {
@public
	NativeWindowOSX *owner;
}
@end

/* ---------------------------------------------------------------------- */
/* NativeWindowOSX                                                         */
/* ---------------------------------------------------------------------- */

class NativeWindowOSX : public NativeWindow {
public:
	NativeWindowListener *listener = nullptr;
	OSWPanel *window = nil;
	OSWView *view = nil;
	OSWDelegate *delegate = nil;
	NSOpenGLContext *context = nil;

	NativeWindowFlags flags;
	bool visible = false;
	bool focused = false;
	bool context_attached = false;
	bool context_needs_update = false;
	int button_mask = 0;
	Point2 last_mouse_pos;
	bool has_last_mouse_pos = false;

	float backing_scale() const {
		if (!_osw_hidpi_allowed() || !window) {
			return 1.0f;
		}
		return [window backingScaleFactor];
	}

	void apply_appearance() {
		const bool t = flags.transparent;
		[window setOpaque:t ? NO : YES];
		[window setBackgroundColor:t ? [NSColor clearColor] : [NSColor windowBackgroundColor]];
		[window setHasShadow:t ? NO : YES];
		GLint opacity = t ? 0 : 1;
		[context setValues:&opacity forParameter:NSOpenGLContextParameterSurfaceOpacity];

		[window setLevel:flags.always_on_top ? NSFloatingWindowLevel : NSNormalWindowLevel];
		[window setCollectionBehavior:NSWindowCollectionBehaviorFullScreenAuxiliary];
		window->osw_can_become_key = flags.no_focus ? NO : YES;
		context_needs_update = true;
	}

	/* Input, called from OSWView */

	Point2 event_pos(NSEvent *p_event) const {
		NSPoint p = [view convertPoint:[p_event locationInWindow] fromView:nil]; // View is flipped.
		float s = backing_scale();
		return Point2(p.x * s, p.y * s);
	}

	void mouse_button(NSEvent *p_event, int p_button, bool p_pressed) {
		if (p_pressed) {
			button_mask |= (1 << (p_button - 1));
		} else {
			button_mask &= ~(1 << (p_button - 1));
		}
		Ref<InputEventMouseButton> mb;
		mb.instance();
		_osw_set_modifiers(mb, [p_event modifierFlags]);
		Point2 pos = event_pos(p_event);
		mb->set_button_index(p_button);
		mb->set_pressed(p_pressed);
		mb->set_doubleclick(p_pressed && [p_event clickCount] == 2);
		mb->set_position(pos);
		mb->set_global_position(pos);
		mb->set_button_mask(button_mask);
		listener->native_window_input(mb);
	}

	void mouse_motion(NSEvent *p_event) {
		Ref<InputEventMouseMotion> mm;
		mm.instance();
		_osw_set_modifiers(mm, [p_event modifierFlags]);
		Point2 pos = event_pos(p_event);
		mm->set_position(pos);
		mm->set_global_position(pos);
		mm->set_button_mask(button_mask);
		mm->set_relative(has_last_mouse_pos ? pos - last_mouse_pos : Vector2());
		last_mouse_pos = pos;
		has_last_mouse_pos = true;
		listener->native_window_input(mm);
	}

	void scroll(NSEvent *p_event) {
		double dx = [p_event scrollingDeltaX];
		double dy = [p_event scrollingDeltaY];
		if ([p_event hasPreciseScrollingDeltas]) { // Same scaling as OS_OSX.
			dx *= 0.03;
			dy *= 0.03;
		}
		Point2 pos = event_pos(p_event);
		NSEventModifierFlags mods = [p_event modifierFlags];

		struct Axis {
			double delta;
			int pos_button;
			int neg_button;
		} axes[2] = { { dy, BUTTON_WHEEL_UP, BUTTON_WHEEL_DOWN }, { dx, BUTTON_WHEEL_LEFT, BUTTON_WHEEL_RIGHT } };

		for (int i = 0; i < 2; i++) {
			if (fabs(axes[i].delta) < 0.0001) {
				continue;
			}
			int button = axes[i].delta > 0 ? axes[i].pos_button : axes[i].neg_button;
			for (int pressed = 1; pressed >= 0; pressed--) {
				Ref<InputEventMouseButton> mb;
				mb.instance();
				_osw_set_modifiers(mb, mods);
				mb->set_button_index(button);
				mb->set_pressed(pressed == 1);
				mb->set_factor(fabs(axes[i].delta));
				mb->set_position(pos);
				mb->set_global_position(pos);
				mb->set_button_mask(pressed ? (button_mask | (1 << (button - 1))) : button_mask);
				listener->native_window_input(mb);
			}
		}
	}

	void key(NSEvent *p_event, bool p_pressed) {
		Ref<InputEventKey> k;
		k.instance();
		_osw_set_modifiers(k, [p_event modifierFlags]);
		unsigned int code = _osw_translate_key(p_event);
		k->set_scancode(code);
		k->set_physical_scancode(code);
		k->set_pressed(p_pressed);
		k->set_echo(p_pressed && [p_event isARepeat]);

		if (p_pressed) {
			NSString *chars = [p_event characters];
			if ([chars length] > 0) {
				unichar c = [chars characterAtIndex:0];
				// Skip control chars and Apple's private-use function-key range.
				if (c >= 32 && c != 127 && !(c >= 0xF700 && c <= 0xF8FF)) {
					k->set_unicode(c);
				}
			}
		}
		listener->native_window_input(k);
	}

	void flags_changed(NSEvent *p_event) {
		NSEventModifierFlags f = [p_event modifierFlags];
		bool pressed = false;
		switch ([p_event keyCode]) {
			case 0x38:
			case 0x3C: pressed = (f & NSEventModifierFlagShift) != 0; break;
			case 0x3B:
			case 0x3E: pressed = (f & NSEventModifierFlagControl) != 0; break;
			case 0x3A:
			case 0x3D: pressed = (f & NSEventModifierFlagOption) != 0; break;
			case 0x37:
			case 0x36: pressed = (f & NSEventModifierFlagCommand) != 0; break;
			case 0x39: pressed = (f & NSEventModifierFlagCapsLock) != 0; break;
			default: return;
		}
		key(p_event, pressed);
	}

	/* NativeWindow interface */

	virtual bool make_current(const NativeHostContext &p_host) {
		if (!context || !visible || ![window isVisible]) {
			return false;
		}
		if (!context_attached) {
			[context setView:view];
			context_attached = true;
			context_needs_update = false;
		}
		if (context_needs_update) {
			[context update];
			context_needs_update = false;
		}
		[context makeCurrentContext];
		return true;
	}

	virtual void swap_buffers() {
		[context flushBuffer];
	}

	virtual Size2 get_surface_size() const {
		NSRect r = [view convertRectToBacking:[view bounds]];
		if (!_osw_hidpi_allowed()) {
			r = [view bounds];
		}
		return Size2(r.size.width, r.size.height);
	}

	virtual void set_title(const String &p_title) {
		[window setTitle:[NSString stringWithUTF8String:p_title.utf8().get_data()]];
	}

	virtual void set_position(const Point2 &p_pos) {
		const float s = _osw_max_scale();
		const Point2 origin = _osw_screens_origin(s);
		// Content top-left in Cocoa points (y up).
		NSPoint top_left = NSMakePoint((p_pos.x + origin.x) / s, (origin.y - p_pos.y) / s);
		NSRect frame = [window frame];
		NSRect content = [window contentRectForFrameRect:frame];
		const CGFloat title_h = frame.size.height - content.size.height;
		[window setFrameTopLeftPoint:NSMakePoint(top_left.x, top_left.y + title_h)];
	}

	virtual Point2 get_position() const {
		const float s = _osw_max_scale();
		const Point2 origin = _osw_screens_origin(s);
		NSRect content = [window contentRectForFrameRect:[window frame]];
		Point2 top_left = Point2(content.origin.x, content.origin.y + content.size.height) * s;
		return Point2(top_left.x - origin.x, origin.y - top_left.y);
	}

	virtual void set_size(const Size2 &p_size) {
		const float s = backing_scale();
		[window setContentSize:NSMakeSize(MAX(1.0f, p_size.x) / s, MAX(1.0f, p_size.y) / s)];
		context_needs_update = true;
	}

	virtual Size2 get_size() const {
		return get_surface_size();
	}

	virtual void set_flags(const NativeWindowFlags &p_flags) {
		Point2 pos = get_position();
		flags = p_flags;
		[window setStyleMask:_osw_style_mask(flags)];
		apply_appearance();
		set_position(pos); // Style changes move the content area.
	}

	virtual void set_visible(bool p_visible) {
		visible = p_visible;
		if (visible) {
			[window orderFront:nil]; // Doesn't take focus; use grab_focus().
		} else {
			[window orderOut:nil];
		}
	}

	virtual void grab_focus() {
		if (flags.no_focus) {
			return;
		}
		[window makeKeyAndOrderFront:nil];
		[window makeFirstResponder:view];
	}

	virtual bool has_focus() const {
		return focused;
	}

	virtual float get_scale() const {
		return backing_scale();
	}

	virtual ~NativeWindowOSX() {
		if (context) {
			if ([NSOpenGLContext currentContext] == context) {
				[NSOpenGLContext clearCurrentContext];
			}
			[context clearDrawable];
			[context release];
			context = nil;
		}
		if (window) {
			[window setDelegate:nil];
			[window orderOut:nil];
			[window close];
		}
		if (view) {
			view->owner = nullptr;
		}
		if (delegate) {
			delegate->owner = nullptr;
			[delegate release];
		}
		if (view) {
			[view release];
		}
		if (window) {
			[window release];
		}
	}
};

/* ---------------------------------------------------------------------- */
/* Objective-C implementations                                             */
/* ---------------------------------------------------------------------- */

@implementation OSWView

- (BOOL)isFlipped {
	return YES;
}
- (BOOL)acceptsFirstResponder {
	return YES;
}
- (BOOL)acceptsFirstMouse:(NSEvent *)event {
	return YES; // First click on an inactive/unfocusable window still counts.
}
- (BOOL)isOpaque {
	return NO;
}

- (void)updateTrackingAreas {
	if (tracking_area) {
		[self removeTrackingArea:tracking_area];
		[tracking_area release];
	}
	NSTrackingAreaOptions opts = NSTrackingMouseEnteredAndExited | NSTrackingMouseMoved |
			NSTrackingActiveAlways | NSTrackingInVisibleRect | NSTrackingEnabledDuringMouseDrag;
	tracking_area = [[NSTrackingArea alloc] initWithRect:[self bounds] options:opts owner:self userInfo:nil];
	[self addTrackingArea:tracking_area];
	[super updateTrackingAreas];
}

- (void)dealloc {
	if (tracking_area) {
		[self removeTrackingArea:tracking_area];
		[tracking_area release];
	}
	[super dealloc];
}

#define OSW_OWNER_OR_RETURN   \
	if (!owner || !owner->listener) \
		return;

- (void)mouseDown:(NSEvent *)e {
	OSW_OWNER_OR_RETURN owner->mouse_button(e, BUTTON_LEFT, true);
}
- (void)mouseUp:(NSEvent *)e {
	OSW_OWNER_OR_RETURN owner->mouse_button(e, BUTTON_LEFT, false);
}
- (void)rightMouseDown:(NSEvent *)e {
	OSW_OWNER_OR_RETURN owner->mouse_button(e, BUTTON_RIGHT, true);
}
- (void)rightMouseUp:(NSEvent *)e {
	OSW_OWNER_OR_RETURN owner->mouse_button(e, BUTTON_RIGHT, false);
}
- (void)otherMouseDown:(NSEvent *)e {
	OSW_OWNER_OR_RETURN
	NSInteger n = [e buttonNumber];
	int b = n == 2 ? BUTTON_MIDDLE : (n == 3 ? BUTTON_XBUTTON1 : (n == 4 ? BUTTON_XBUTTON2 : 0));
	if (b) {
		owner->mouse_button(e, b, true);
	}
}
- (void)otherMouseUp:(NSEvent *)e {
	OSW_OWNER_OR_RETURN
	NSInteger n = [e buttonNumber];
	int b = n == 2 ? BUTTON_MIDDLE : (n == 3 ? BUTTON_XBUTTON1 : (n == 4 ? BUTTON_XBUTTON2 : 0));
	if (b) {
		owner->mouse_button(e, b, false);
	}
}
- (void)mouseMoved:(NSEvent *)e {
	OSW_OWNER_OR_RETURN owner->mouse_motion(e);
}
- (void)mouseDragged:(NSEvent *)e {
	OSW_OWNER_OR_RETURN owner->mouse_motion(e);
}
- (void)rightMouseDragged:(NSEvent *)e {
	OSW_OWNER_OR_RETURN owner->mouse_motion(e);
}
- (void)otherMouseDragged:(NSEvent *)e {
	OSW_OWNER_OR_RETURN owner->mouse_motion(e);
}
- (void)scrollWheel:(NSEvent *)e {
	OSW_OWNER_OR_RETURN owner->scroll(e);
}
- (void)mouseEntered:(NSEvent *)e {
	OSW_OWNER_OR_RETURN owner->listener->native_window_event(NativeWindowListener::EVENT_MOUSE_ENTER);
}
- (void)mouseExited:(NSEvent *)e {
	OSW_OWNER_OR_RETURN
	owner->has_last_mouse_pos = false;
	owner->listener->native_window_event(NativeWindowListener::EVENT_MOUSE_EXIT);
}
- (void)keyDown:(NSEvent *)e {
	OSW_OWNER_OR_RETURN owner->key(e, true);
}
- (void)keyUp:(NSEvent *)e {
	OSW_OWNER_OR_RETURN owner->key(e, false);
}
- (void)flagsChanged:(NSEvent *)e {
	OSW_OWNER_OR_RETURN owner->flags_changed(e);
}

#undef OSW_OWNER_OR_RETURN

@end

@implementation OSWDelegate

- (BOOL)windowShouldClose:(NSWindow *)sender {
	if (owner && owner->listener) {
		owner->listener->native_window_event(NativeWindowListener::EVENT_CLOSE_REQUEST);
	}
	return NO; // The game decides (close_requested signal).
}
- (void)windowDidBecomeKey:(NSNotification *)n {
	if (owner && owner->listener) {
		owner->focused = true;
		owner->listener->native_window_event(NativeWindowListener::EVENT_FOCUS_IN);
	}
}
- (void)windowDidResignKey:(NSNotification *)n {
	if (owner && owner->listener) {
		owner->focused = false;
		owner->listener->native_window_event(NativeWindowListener::EVENT_FOCUS_OUT);
	}
}
- (void)windowDidMove:(NSNotification *)n {
	if (owner && owner->listener) {
		owner->listener->native_window_event(NativeWindowListener::EVENT_MOVED);
	}
}
- (void)windowDidResize:(NSNotification *)n {
	if (owner) {
		owner->context_needs_update = true;
		if (owner->listener) {
			owner->listener->native_window_event(NativeWindowListener::EVENT_RESIZED);
		}
	}
}
- (void)windowDidChangeBackingProperties:(NSNotification *)n {
	if (owner) {
		owner->context_needs_update = true;
		if (owner->listener) {
			owner->listener->native_window_event(NativeWindowListener::EVENT_SCALE_CHANGED);
			owner->listener->native_window_event(NativeWindowListener::EVENT_RESIZED);
		}
	}
}

@end

/* ---------------------------------------------------------------------- */
/* Statics                                                                 */
/* ---------------------------------------------------------------------- */

bool NativeWindow::is_supported(String *r_reason) {
	if ([NSOpenGLContext currentContext] == nil) {
		if (r_reason) {
			*r_reason = "No NSOpenGLContext is current on this thread.";
		}
		return false;
	}
	if (![NSThread isMainThread]) {
		if (r_reason) {
			*r_reason = "Windows must be created on the main thread.";
		}
		return false;
	}
	return true;
}

NativeWindow *NativeWindow::create(NativeWindowListener *p_listener, const String &p_title, const Rect2 &p_rect, const NativeWindowFlags &p_flags, bool p_visible) {
	NSOpenGLContext *host = [NSOpenGLContext currentContext];
	ERR_FAIL_COND_V_MSG(host == nil, nullptr, "OSWindow: Godot's GL context is not current.");

	NSOpenGLPixelFormat *pf = [host pixelFormat];
	NSOpenGLContext *ctx = [[NSOpenGLContext alloc] initWithFormat:pf shareContext:host];
	ERR_FAIL_COND_V_MSG(ctx == nil, nullptr, "OSWindow: can't create a GL context shared with Godot's.");

	GLint zero = 0;
	[ctx setValues:&zero forParameter:NSOpenGLContextParameterSwapInterval];

	NativeWindowOSX *w = memnew(NativeWindowOSX);
	w->context = ctx;
	w->flags = p_flags;

	// Rough initial geometry in points; corrected by set_position/set_size below.
	const float s = _osw_max_scale();
	NSRect content = NSMakeRect(0, 0, MAX(1.0f, p_rect.size.x) / s, MAX(1.0f, p_rect.size.y) / s);

	w->window = [[OSWPanel alloc] initWithContentRect:content
											styleMask:_osw_style_mask(p_flags)
											  backing:NSBackingStoreBuffered
												defer:NO];
	[w->window setReleasedWhenClosed:NO];
	[w->window setHidesOnDeactivate:NO];
	[w->window setFloatingPanel:NO];
	[w->window setBecomesKeyOnlyIfNeeded:NO];
	[w->window setAcceptsMouseMovedEvents:YES];

	w->view = [[OSWView alloc] initWithFrame:content];
	w->view->owner = w;
	w->view->tracking_area = nil;
	if (_osw_hidpi_allowed()) {
		[w->view setWantsBestResolutionOpenGLSurface:YES];
	}
	[w->window setContentView:w->view];
	[w->window makeFirstResponder:w->view];

	w->delegate = [[OSWDelegate alloc] init];
	w->delegate->owner = w;
	[w->window setDelegate:w->delegate];

	w->set_title(p_title);
	w->apply_appearance();
	w->set_size(p_rect.size);
	w->set_position(p_rect.position);

	w->listener = p_listener;
	if (p_visible) {
		w->set_visible(true);
	}
	return w;
}

void NativeWindow::process_events() {
	// OS_OSX::process_events() drains NSApp's queue; AppKit routes our
	// windows' events to OSWView / OSWDelegate.
}

bool NativeWindow::save_host_context(NativeHostContext &r_host) {
	NSOpenGLContext *host = [NSOpenGLContext currentContext];
	r_host.ptr[0] = (void *)host;
	r_host.valid = host != nil;
	if (r_host.valid) {
		// Separate (shared) contexts: make Godot's rendering visible to ours.
		GLPresenter::flush();
	}
	return r_host.valid;
}

void NativeWindow::restore_host_context(const NativeHostContext &p_host) {
	if (p_host.valid) {
		[(NSOpenGLContext *)p_host.ptr[0] makeCurrentContext];
	}
}
