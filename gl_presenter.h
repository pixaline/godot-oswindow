/*************************************************************************/
/*  gl_presenter.h                                                       */
/*************************************************************************/
/*  Copies a viewport's render-target texture to the default framebuffer */
/*  of whichever window surface is current, touching as little GL state  */
/*  as possible and restoring all of it afterwards (on Windows/X11 this  */
/*  runs inside Godot's own context).                                    */
/*************************************************************************/

#ifndef GL_PRESENTER_H
#define GL_PRESENTER_H

#include <stdint.h>

struct GLPresenterState {
	uint32_t fbo = 0; // Owned by the context that was current when it was created.
};

class GLPresenter {
public:
	// Requires glBlitFramebuffer + FBO entry points (GL 3.0 or ARB_framebuffer_object).
	static bool is_supported();

	// Clears the current surface to transparent and blits p_texid (a Godot
	// render-target color texture, bottom-up like the screen) to its top-left.
	static void present(GLPresenterState &p_state, uint32_t p_texid, int p_src_w, int p_src_h, int p_dst_w, int p_dst_h);

	// Must be called with the same context current that created the state.
	static void release(GLPresenterState &p_state);

	// Make sure everything Godot submitted is visible to other contexts.
	static void flush();
};

#endif // GL_PRESENTER_H
