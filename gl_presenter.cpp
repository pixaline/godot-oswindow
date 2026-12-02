/*************************************************************************/
/*  gl_presenter.cpp                                                     */
/*************************************************************************/
/*  Desktop only (Windows / X11 / macOS).                                */
/*  Windows/X11: Godot's glad loader.                                    */
/*  macOS: system OpenGL.framework with the EXT framebuffer entry points */
/*  (EXT_framebuffer_object + EXT_framebuffer_blit), which exist back to */
/*  10.5 and work in both legacy 2.1 and 3.2+ core contexts. Doesn't      */
/*  depend on platform_config.h, so it builds with or without glad.      */
/*************************************************************************/

#include "gl_presenter.h"

#include "core/typedefs.h"

#ifdef __APPLE__

#define GL_SILENCE_DEPRECATION
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>

#include <stdlib.h>
#include <string.h>

#define OSW_glBlitFramebuffer glBlitFramebufferEXT
#define OSW_glGenFramebuffers glGenFramebuffersEXT
#define OSW_glBindFramebuffer glBindFramebufferEXT
#define OSW_glFramebufferTexture2D glFramebufferTexture2DEXT
#define OSW_glCheckFramebufferStatus glCheckFramebufferStatusEXT
#define OSW_glDeleteFramebuffers glDeleteFramebuffersEXT

static int osw_gl_major() {
	static int major = -1;
	if (major < 0) {
		const char *ver = (const char *)glGetString(GL_VERSION);
		major = ver ? atoi(ver) : 0;
	}
	return major;
}

#else

#include "platform_config.h"

#include GLES3_INCLUDE_H

#define OSW_glBlitFramebuffer glBlitFramebuffer
#define OSW_glGenFramebuffers glGenFramebuffers
#define OSW_glBindFramebuffer glBindFramebuffer
#define OSW_glFramebufferTexture2D glFramebufferTexture2D
#define OSW_glCheckFramebufferStatus glCheckFramebufferStatus
#define OSW_glDeleteFramebuffers glDeleteFramebuffers

static int osw_gl_major() {
	return GLAD_GL_VERSION_3_0 ? 3 : 2;
}

#endif

// Same values for the core, ARB and EXT variants; older headers lack some names.
#ifndef GL_READ_FRAMEBUFFER
#define GL_READ_FRAMEBUFFER 0x8CA8
#endif
#ifndef GL_DRAW_FRAMEBUFFER
#define GL_DRAW_FRAMEBUFFER 0x8CA9
#endif
#ifndef GL_READ_FRAMEBUFFER_BINDING
#define GL_READ_FRAMEBUFFER_BINDING 0x8CAA
#endif
#ifndef GL_DRAW_FRAMEBUFFER_BINDING
#define GL_DRAW_FRAMEBUFFER_BINDING 0x8CA6
#endif
#ifndef GL_COLOR_ATTACHMENT0
#define GL_COLOR_ATTACHMENT0 0x8CE0
#endif
#ifndef GL_FRAMEBUFFER_COMPLETE
#define GL_FRAMEBUFFER_COMPLETE 0x8CD5
#endif
#ifndef GL_FRAMEBUFFER_SRGB
#define GL_FRAMEBUFFER_SRGB 0x8DB9
#endif
#ifndef GL_RASTERIZER_DISCARD
#define GL_RASTERIZER_DISCARD 0x8C89
#endif

bool GLPresenter::is_supported() {
#ifdef __APPLE__
	// Needs a current context (called from OSWindowServer on the GL thread).
	if (osw_gl_major() >= 3) {
		return true; // Core 3.2: FBOs and blits are core.
	}
	const char *ext = (const char *)glGetString(GL_EXTENSIONS);
	return ext &&
			(strstr(ext, "GL_EXT_framebuffer_object") || strstr(ext, "GL_ARB_framebuffer_object")) &&
			(strstr(ext, "GL_EXT_framebuffer_blit") || strstr(ext, "GL_ARB_framebuffer_object"));
#else
	return glad_glBlitFramebuffer != nullptr &&
			glad_glGenFramebuffers != nullptr &&
			glad_glBindFramebuffer != nullptr &&
			glad_glFramebufferTexture2D != nullptr &&
			glad_glCheckFramebufferStatus != nullptr &&
			glad_glDeleteFramebuffers != nullptr;
#endif
}

void GLPresenter::flush() {
	glFlush();
}

void GLPresenter::present(GLPresenterState &p_state, uint32_t p_texid, int p_src_w, int p_src_h, int p_dst_w, int p_dst_h) {
	if (p_dst_w <= 0 || p_dst_h <= 0) {
		return;
	}

	// --- Save the state we are about to touch. ---
	GLint prev_read_fbo = 0, prev_draw_fbo = 0;
	glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &prev_read_fbo);
	glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &prev_draw_fbo);

	const GLboolean prev_scissor = glIsEnabled(GL_SCISSOR_TEST);
	GLboolean prev_color_mask[4];
	glGetBooleanv(GL_COLOR_WRITEMASK, prev_color_mask);
	GLfloat prev_clear[4];
	glGetFloatv(GL_COLOR_CLEAR_VALUE, prev_clear);

	const bool gl3 = osw_gl_major() >= 3;
	GLboolean prev_srgb = GL_FALSE;
	GLboolean prev_discard = GL_FALSE;
	if (gl3) {
		prev_srgb = glIsEnabled(GL_FRAMEBUFFER_SRGB);
		prev_discard = glIsEnabled(GL_RASTERIZER_DISCARD);
	}

	// --- Neutral state for clear + blit. ---
	if (prev_scissor) {
		glDisable(GL_SCISSOR_TEST);
	}
	if (gl3) {
		if (prev_srgb) {
			glDisable(GL_FRAMEBUFFER_SRGB);
		}
		if (prev_discard) {
			glDisable(GL_RASTERIZER_DISCARD);
		}
	}
	glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);

	// Default framebuffer of the current surface.
	OSW_glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
	glClearColor(0, 0, 0, 0);
	glClear(GL_COLOR_BUFFER_BIT);

	if (p_texid != 0 && p_src_w > 0 && p_src_h > 0) {
		if (p_state.fbo == 0) {
			GLuint fbo = 0;
			OSW_glGenFramebuffers(1, &fbo);
			p_state.fbo = fbo;
		}

		OSW_glBindFramebuffer(GL_READ_FRAMEBUFFER, p_state.fbo);
		OSW_glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, p_texid, 0);
		glReadBuffer(GL_COLOR_ATTACHMENT0);

		if (OSW_glCheckFramebufferStatus(GL_READ_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE) {
			// Godot render targets are stored bottom-up, exactly like the
			// default framebuffer, so no flip is needed (see
			// RasterizerGLES3::blit_render_target_to_screen). Anchor top-left.
			const int w = MIN(p_src_w, p_dst_w);
			const int h = MIN(p_src_h, p_dst_h);
			const int src_y0 = p_src_h - h;
			const int dst_y0 = p_dst_h - h;
			OSW_glBlitFramebuffer(0, src_y0, w, src_y0 + h,
					0, dst_y0, w, dst_y0 + h,
					GL_COLOR_BUFFER_BIT, GL_NEAREST);
		}

		// Don't keep a reference to a texture Godot may delete on resize.
		OSW_glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
	}

	// --- Restore. ---
	OSW_glBindFramebuffer(GL_READ_FRAMEBUFFER, prev_read_fbo);
	OSW_glBindFramebuffer(GL_DRAW_FRAMEBUFFER, prev_draw_fbo);
	glClearColor(prev_clear[0], prev_clear[1], prev_clear[2], prev_clear[3]);
	glColorMask(prev_color_mask[0], prev_color_mask[1], prev_color_mask[2], prev_color_mask[3]);
	if (prev_scissor) {
		glEnable(GL_SCISSOR_TEST);
	}
	if (gl3) {
		if (prev_srgb) {
			glEnable(GL_FRAMEBUFFER_SRGB);
		}
		if (prev_discard) {
			glEnable(GL_RASTERIZER_DISCARD);
		}
	}
}

void GLPresenter::release(GLPresenterState &p_state) {
	if (p_state.fbo != 0) {
		GLuint fbo = p_state.fbo;
		OSW_glDeleteFramebuffers(1, &fbo);
		p_state.fbo = 0;
	}
}
