/*************************************************************************/
/*  os_window_embed.cpp                                                  */
/*************************************************************************/

#include "os_window_embed.h"

#include "os_window.h"

void OSWindowEmbedSurface::_notification(int p_what) {
	if (!window) {
		return;
	}
	switch (p_what) {
		case NOTIFICATION_DRAW: {
			Ref<ViewportTexture> tex = window->get_texture();
			if (tex.is_valid()) {
				draw_texture_rect(tex, Rect2(Point2(), get_size()), false);
			}
		} break;
		case NOTIFICATION_MOUSE_ENTER: {
			window->_embed_event(NativeWindowListener::EVENT_MOUSE_ENTER);
		} break;
		case NOTIFICATION_MOUSE_EXIT: {
			window->_embed_event(NativeWindowListener::EVENT_MOUSE_EXIT);
		} break;
		case NOTIFICATION_FOCUS_ENTER: {
			window->_embed_event(NativeWindowListener::EVENT_FOCUS_IN);
		} break;
		case NOTIFICATION_FOCUS_EXIT: {
			window->_embed_event(NativeWindowListener::EVENT_FOCUS_OUT);
		} break;
	}
}

void OSWindowEmbedSurface::_gui_input(const Ref<InputEvent> &p_event) {
	if (!window || p_event.is_null()) {
		return;
	}

	// Control-local units -> viewport pixels (the main viewport may be stretched).
	Size2 csize = get_size();
	Size2 vsize = window->get_size();
	Transform2D xf;
	if (csize.x > 0 && csize.y > 0) {
		xf.scale(vsize / csize);
	}

	window->_forward_input(p_event->xformed_by(xf));
	accept_event();
}

void OSWindowEmbedSurface::_bind_methods() {
	ClassDB::bind_method(D_METHOD("_gui_input"), &OSWindowEmbedSurface::_gui_input);
}

OSWindowEmbedLayer::OSWindowEmbedLayer() {
	set_layer(EMBED_LAYER);
	surface = memnew(OSWindowEmbedSurface);
	surface->set_mouse_filter(Control::MOUSE_FILTER_STOP);
	add_child(surface);
}
