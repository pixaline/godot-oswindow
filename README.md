# os_window: native OS windows for Godot 3.5

An engine module that adds **`OSWindow`**, a `Viewport` that shows up as its own operating-system window. It can be borderless, per-pixel transparent, always-on-top and/or unfocusable. Anything you put under it (Controls, Node2Ds, even 3D) renders into that window, and the window's mouse and keyboard input goes to its own viewport, so GUI works normally inside it.

```gdscript
var win := OSWindow.new()
win.borderless = true
win.transparent = true
win.unfocusable = true
win.always_on_top = true
win.size = Vector2(240, 80)
win.window_position = OS.window_position + Vector2(100, 50)
win.add_child(preload("res://ChatBubble.tscn").instance())
add_child(win)
```

See `demo/chat_bubbles.gd` for chat bubbles that pop, drift and fade, plus a normal resizable tool window with a LineEdit.

## Install

1. Copy this folder to `godot/modules/os_window/` (Godot **3.5** source).
2. Build editor and export templates as usual, e.g. `scons platform=windows tools=yes target=release_debug`.
3. Project Settings, for transparent windows:
   - `display/window/per_pixel_transparency/allowed = true`. This gives Godot's GL context an alpha channel, which the windows reuse.
   - Keep `rendering/threads/thread_model` at *Single-Safe* (the default) or *Single-Unsafe*.

No changes to engine files are needed.

## How it works

```
VisualServer::draw()
  ├─ renders every Viewport, including each OSWindow's render target
  ├─ swaps Godot's main window
  └─ emits "frame_post_draw" ──► OSWindowServer::_frame_post_draw()
                                   for each native OSWindow:
                                     make surface current
                                     clear + glBlitFramebuffer(viewport texture → window)
                                     swap (vsync off)
                                   restore Godot's context/surface
```

| Platform | Window | GL strategy | Transparency | Events |
|---|---|---|---|---|
| Windows | Win32 `HWND`, same pixel format as Godot's | **Godot's HGLRC made current on our HDC**: one context, no sharing | DWM blur-behind, like Godot's own | Godot's `PeekMessage(NULL)` pump dispatches to our `WndProc` |
| X11 | Created on a **private Display connection** | `GLXWindow` on **Godot's** connection wraps our XID; Godot's context made current on it | ARGB FBConfig (needs a compositor) | Our connection, pumped once per idle frame; Godot's event thread never sees them |
| macOS | `NSPanel` + `NSView` | Own `NSOpenGLContext` with Godot's pixel format, **shared** with Godot's | `setOpaque:NO` + surface opacity 0 | AppKit routes them through Godot's `NSApp` loop |
| Android, iOS, HTML5, server, multi-threaded renderer | — | **Embedded fallback**: drawn on CanvasLayer 1000 of the main viewport, input forwarded | Normal alpha blending | Main window GUI |

On Windows and X11 the blit runs inside Godot's own context. `gl_presenter.cpp` therefore saves and restores everything it touches: read/draw FBO bindings, scissor, sRGB, rasterizer discard, color mask and clear color. It uses only `glClear` and `glBlitFramebuffer`, with no shaders, VAOs or textures bound.

Input is queued by the platform layer and delivered on SceneTree's `idle_frame`. That avoids re-entrancy (a script freeing its window inside a `WndProc`) and keeps working while the tree is paused. Delivery follows ViewportContainer's pattern: `input()`, then `unhandled_input()` if the event wasn't handled.

## API summary

- **Properties:** `title`, `window_position` (client-area top-left, screen px, same convention as `OS.window_position`), `visible`, `borderless`, `transparent`, `always_on_top`, `unfocusable`, `resizable`, `transient`, `skip_taskbar`, `allow_embedded_fallback`. The window size is the inherited `Viewport.size`, and the two stay in sync both ways.
- **Methods:** `get_mode()` (`MODE_NONE`/`MODE_NATIVE`/`MODE_EMBEDDED`), `is_native()`, `is_native_supported()`, `grab_focus()`, `has_focus()`, `get_display_scale()`, `set_flag()`/`get_flag()`.
- **Signals:** `close_requested` (the window isn't closed for you), `focus_entered`/`focus_exited`, `mouse_entered`/`mouse_exited`, `window_moved(position)`, `display_scale_changed(scale)`, plus Viewport's `size_changed`.

Defaults: usage 2D, HDR off, update mode Always, size 320×180, resizable and transient.

## Behavior notes and known limitations

- **Created lazily.** The native window is created one idle frame after the node enters the tree, so `get_mode()` returns `MODE_NONE` until then. No windows are created in the editor.
- **Showing never steals focus.** Call `grab_focus()` when you want focus.
- **Clicks on transparent pixels are caught** by the window (they don't pass through to the desktop). Whether they *do* anything is up to the GUI inside.
- **Mouse position queries** (`get_global_mouse_position()`, `get_local_mouse_position()`, `Viewport.get_mouse_position()`) inside an OSWindow read the `Input` singleton, which tracks the *main* window. Use event positions instead.
- **The `Input` singleton doesn't see OSWindow input**, so `Input.is_key_pressed()` and `Input.is_action_pressed()` won't reflect it. Inside `_input`/`_gui_input`, `event.is_action()` works fine.
- **`get_tree().set_input_as_handled()`** marks the *main* tree's input. Inside OSWindows, use `get_viewport().set_input_as_handled()` or `accept_event()`.
- **The main window loses focus** (`NOTIFICATION_WM_FOCUS_OUT`) when a focusable OSWindow is clicked. Use `unfocusable` for overlays.
- **Freezes while minimized.** When Godot stops drawing (main window minimized, `OS.can_draw()` false), OSWindows stop updating too.
- **HiDPI:** the viewport is sized in physical pixels. Use `get_display_scale()` with `Viewport.set_size_override()`/stretch to scale GUI.
- **Cursor shapes** follow Godot's GUI on Windows. On macOS the cursor is global and mostly works. On X11 our windows keep the default cursor.
- **No IME** (text composition) in native windows. Plain and dead-key text works on Windows, Latin text via keysyms on X11, and `characters` on macOS.
- **X11:** placement depends on the window manager (`USPosition` is set, plus an extra move after mapping). Pure Wayland isn't supported; XWayland is.
- **macOS:** `transient` and `skip_taskbar` are ignored.
- **Multi-threaded renderer:** Godot's GL context lives on the render thread, so these windows use the embedded fallback.

## Test checklist

1. **Basic:** run the demo on each desktop platform. Bubbles should have no background and rounded edges, sit above other apps, and dismiss on click. The tool window should take text in its LineEdit.
2. **Context safety:** with 3–5 bubbles open, the main game should render identically (no flicker, broken scissor or sRGB shift) and keep its frame rate. Test with vsync both on and off.
3. **Resize:** drag the tool window's edge. Its layout should follow, without stretching or garbage.
4. **Lifecycle:** free windows mid-animation, change the scene, quit while windows are open. Check for leaks and crashes.
5. **Fallbacks:** set the thread model to Multi-Threaded, or export to Android/HTML5. The bubbles should appear inside the game window and still be clickable.
6. **GLES2** on all three desktops (on macOS this uses a legacy 2.1 context with `ARB_framebuffer_object`).
7. **Transparency off** (`per_pixel_transparency/allowed = false`): you should get a one-time warning and opaque windows.

## Files

| File | What it does |
|---|---|
| `os_window.*` | The `OSWindow` node: properties, event queue, input forwarding, native/embedded selection |
| `os_window_server.*` | Internal singleton: hooks `frame_post_draw`, presents every native window, releases GL objects |
| `os_window_embed.*` | Embedded fallback (CanvasLayer + Control proxy) |
| `gl_presenter.*` | State-preserving clear+blit, using Godot's glad |
| `native_window.h` | Platform interface |
| `platform/native_window_{windows,x11,osx,dummy}.*` | Platform implementations |
