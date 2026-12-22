#include "manager.hpp"

#include <qguiapplication.h>
#include <qguiapplication_platform.h>
#include <qwaylandclientextension.h>
#include <wayland-client-core.h>
#include <wayland-ext-session-lock-v1-client-protocol.h>

#include "lock.hpp"

QSWaylandSessionLockManager::QSWaylandSessionLockManager()
    : QWaylandClientExtensionTemplate<QSWaylandSessionLockManager>(1) {
	this->initialize();
}

QSWaylandSessionLockManager::~QSWaylandSessionLockManager() { this->destroy(); }

QSWaylandSessionLock* QSWaylandSessionLockManager::acquireLock() {
	if (this->isLocked()) return nullptr;

	// niri 26.04 kills a client that retries after creating surfaces for a refused lock, so get the answer first.
	auto* display = qGuiApp->nativeInterface<QNativeInterface::QWaylandApplication>()->display();
	auto* queue = wl_display_create_queue(display);
	auto* wrapper =
	    static_cast<::ext_session_lock_manager_v1*>(wl_proxy_create_wrapper(this->object()));
	wl_proxy_set_queue(reinterpret_cast<wl_proxy*>(wrapper), queue);

	auto* lock = ext_session_lock_manager_v1_lock(wrapper);
	wl_proxy_wrapper_destroy(wrapper);
	this->active = new QSWaylandSessionLock(this, lock);

	wl_display_roundtrip_queue(display, queue);
	wl_proxy_set_queue(reinterpret_cast<wl_proxy*>(lock), nullptr);
	wl_display_dispatch_queue_pending(display, queue);
	wl_event_queue_destroy(queue);

	return this->active;
}

bool QSWaylandSessionLockManager::isLocked() const { return this->active != nullptr; }
bool QSWaylandSessionLockManager::isSecure() const {
	return this->isLocked() && this->active->hasCompositorLock();
}
