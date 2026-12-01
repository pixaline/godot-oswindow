/*************************************************************************/
/*  os_window_embed.h                                                    */
/*************************************************************************/
/*  Fallback presentation: draws an OSWindow's texture on a high         */
/*  CanvasLayer of the main viewport and forwards GUI input back to it.  */
/*************************************************************************/

#ifndef OS_WINDOW_EMBED_H
#define OS_WINDOW_EMBED_H

#include "scene/gui/control.h"
#include "scene/main/canvas_layer.h"

class OSWindow;

class OSWindowEmbedSurface : public Control {
	GDCLASS(OSWindowEmbedSurface, Control);

	OSWindow *window = nullptr;

protected:
	void _notification(int p_what);
	static void _bind_methods();

public:
	void _gui_input(const Ref<InputEvent> &p_event);
	void set_window(OSWindow *p_window) { window = p_window; }
};

class OSWindowEmbedLayer : public CanvasLayer {
	GDCLASS(OSWindowEmbedLayer, CanvasLayer);

	OSWindowEmbedSurface *surface = nullptr;

protected:
	static void _bind_methods() {}

public:
	enum {
		EMBED_LAYER = 1000,
	};

	OSWindowEmbedSurface *get_surface() const { return surface; }

	OSWindowEmbedLayer();
};

#endif // OS_WINDOW_EMBED_H
