/*************************************************************************/
/*  native_window_dummy.cpp                                              */
/*************************************************************************/
/*  Platforms without native secondary windows (Android, iOS, HTML5,     */
/*  server). OSWindow uses its embedded fallback there.                  */
/*************************************************************************/

#include "../gl_presenter.h"
#include "../native_window.h"

bool NativeWindow::is_supported(String *r_reason) {
	if (r_reason) {
		*r_reason = "This platform has no native secondary windows.";
	}
	return false;
}

NativeWindow *NativeWindow::create(NativeWindowListener *, const String &, const Rect2 &, const NativeWindowFlags &, bool) {
	return nullptr;
}

void NativeWindow::process_events() {}

bool NativeWindow::save_host_context(NativeHostContext &r_host) {
	r_host.valid = false;
	return false;
}

void NativeWindow::restore_host_context(const NativeHostContext &) {}

bool GLPresenter::is_supported() {
	return false;
}

void GLPresenter::present(GLPresenterState &, uint32_t, int, int, int, int) {}

void GLPresenter::release(GLPresenterState &) {}

void GLPresenter::flush() {}
