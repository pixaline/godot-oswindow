/*************************************************************************/
/*  gl_presenter.cpp                                                     */
/*************************************************************************/
/*  Desktop only (Windows / X11 / macOS). Uses Godot's glad loader.      */
/*************************************************************************/

#include "gl_presenter.h"

#include "core/typedefs.h"
#include "platform_config.h"

#include GLES3_INCLUDE_H

bool GLPresenter::is_supported() {
	return glad_glBlitFramebuffer != nullptr &&
			glad_glGenFramebuffers != nullptr &&
			glad_glBindFramebuffer != nullptr &&
			glad_glFramebufferTexture2D != nullptr &&
			glad_glCheckFramebufferStatus != nullptr &&
			glad_glDeleteFramebuffers != nullptr;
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

	const bool gl3 = GLAD_GL_VERSION_3_0 != 0;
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
	glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
	glClearColor(0, 0, 0, 0);
	glClear(GL_COLOR_BUFFER_BIT);

	if (p_texid != 0 && p_src_w > 0 && p_src_h > 0) {
		if (p_state.fbo == 0) {
			GLuint fbo = 0;
			glGenFramebuffers(1, &fbo);
			p_state.fbo = fbo;
		}

		glBindFramebuffer(GL_READ_FRAMEBUFFER, p_state.fbo);
		glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, p_texid, 0);
		glReadBuffer(GL_COLOR_ATTACHMENT0);

		if (glCheckFramebufferStatus(GL_READ_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE) {
			// Godot render targets are stored bottom-up, exactly like the
			// default framebuffer, so no flip is needed (see
			// RasterizerGLES3::blit_render_target_to_screen). Anchor top-left.
			const int w = MIN(p_src_w, p_dst_w);
			const int h = MIN(p_src_h, p_dst_h);
			const int src_y0 = p_src_h - h;
			const int dst_y0 = p_dst_h - h;
			glBlitFramebuffer(0, src_y0, w, src_y0 + h,
					0, dst_y0, w, dst_y0 + h,
					GL_COLOR_BUFFER_BIT, GL_NEAREST);
		}

		// Don't keep a reference to a texture Godot may delete on resize.
		glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
	}

	// --- Restore. ---
	glBindFramebuffer(GL_READ_FRAMEBUFFER, prev_read_fbo);
	glBindFramebuffer(GL_DRAW_FRAMEBUFFER, prev_draw_fbo);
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
		glDeleteFramebuffers(1, &fbo);
		p_state.fbo = 0;
	}
}
