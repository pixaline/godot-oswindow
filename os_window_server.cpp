/*************************************************************************/
/*  os_window_server.cpp                                                 */
/*************************************************************************/

#include "os_window_server.h"

#include "core/engine.h"
#include "core/project_settings.h"
#include "servers/visual_server.h"

#include "gl_presenter.h"
#include "native_window.h"
#include "os_window.h"

OSWindowServer *OSWindowServer::singleton = nullptr;

bool OSWindowServer::can_create_native(String *r_reason) const {
	if (Engine::get_singleton()->is_editor_hint()) {
		if (r_reason) {
			*r_reason = "Native windows are not created in the editor.";
		}
		return false;
	}

	// Multi-threaded rendering owns the GL context on another thread.
	// 0 = single-unsafe, 1 = single-safe, 2 = multi-threaded.
	if (int(GLOBAL_GET("rendering/threads/thread_model")) == 2) {
		if (r_reason) {
			*r_reason = "rendering/threads/thread_model is Multi-Threaded; native OSWindows need a single-threaded model.";
		}
		return false;
	}

	if (!NativeWindow::is_supported(r_reason)) {
		return false;
	}

	if (!GLPresenter::is_supported()) {
		if (r_reason) {
			*r_reason = "The OpenGL driver lacks glBlitFramebuffer / framebuffer objects.";
		}
		return false;
	}

	return true;
}

void OSWindowServer::register_window(OSWindow *p_window) {
	ERR_FAIL_COND(windows.find(p_window) != -1);
	windows.push_back(p_window);

	if (!connected) {
		VisualServer::get_singleton()->connect("frame_post_draw", this, "_frame_post_draw");
		connected = true;
	}
}

void OSWindowServer::unregister_window(OSWindow *p_window) {
	int idx = windows.find(p_window);
	if (idx == -1) {
		return;
	}
	windows.remove(idx);

	NativeWindow *nw = p_window->_get_native();
	if (nw) {
		// The FBO belongs to whichever context was current when the window
		// presented, so release it with that surface current.
		NativeHostContext host;
		if (NativeWindow::save_host_context(host)) {
			if (nw->make_current(host)) {
				GLPresenter::release(p_window->_get_presenter_state());
			}
			NativeWindow::restore_host_context(host);
		}
	}

	if (connected && windows.empty()) {
		VisualServer::get_singleton()->disconnect("frame_post_draw", this, "_frame_post_draw");
		connected = false;
	}
}

void OSWindowServer::poll_events() {
	uint64_t frame = Engine::get_singleton()->get_idle_frames();
	if (frame == last_polled_frame) {
		return;
	}
	last_polled_frame = frame;
	NativeWindow::process_events();
}

void OSWindowServer::_frame_post_draw() {
	if (windows.empty()) {
		return;
	}

	NativeHostContext host;
	if (!NativeWindow::save_host_context(host)) {
		return;
	}

	VisualServer *vs = VisualServer::get_singleton();

	for (int i = 0; i < windows.size(); i++) {
		OSWindow *w = windows[i];
		NativeWindow *nw = w->_get_native();
		if (!nw || !w->is_visible()) {
			continue;
		}

		if (!nw->make_current(host)) {
			continue;
		}

		RID tex = vs->viewport_get_texture(w->get_viewport_rid());
		uint32_t texid = tex.is_valid() ? vs->texture_get_texid(tex) : 0;
		Size2 src = w->get_size();
		Size2 dst = nw->get_surface_size();

		GLPresenter::present(w->_get_presenter_state(), texid, int(src.x), int(src.y), int(dst.x), int(dst.y));
		nw->swap_buffers();
	}

	NativeWindow::restore_host_context(host);
}

void OSWindowServer::_bind_methods() {
	ClassDB::bind_method(D_METHOD("_frame_post_draw"), &OSWindowServer::_frame_post_draw);
}

OSWindowServer::OSWindowServer() {
	singleton = this;
}

OSWindowServer::~OSWindowServer() {
	if (connected && VisualServer::get_singleton()) {
		VisualServer::get_singleton()->disconnect("frame_post_draw", this, "_frame_post_draw");
	}
	singleton = nullptr;
}
