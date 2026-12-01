#include "register_types.h"

#include "core/class_db.h"

#include "os_window.h"
#include "os_window_embed.h"
#include "os_window_server.h"

static OSWindowServer *os_window_server = nullptr;

void register_os_window_types() {
	ClassDB::register_class<OSWindow>();
	// Internal helpers: registered (needed for bound methods/signals) but
	// not instanceable from the editor or scripts.
	ClassDB::register_virtual_class<OSWindowEmbedSurface>();
	ClassDB::register_virtual_class<OSWindowEmbedLayer>();
	ClassDB::register_virtual_class<OSWindowServer>();

	os_window_server = memnew(OSWindowServer);
}

void unregister_os_window_types() {
	if (os_window_server) {
		memdelete(os_window_server);
		os_window_server = nullptr;
	}
}
