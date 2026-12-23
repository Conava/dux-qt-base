#include "inhibitor.hpp"

#include <private/qwaylandwindow_p.h>
#include <qlogging.h>
#include <qobject.h>
#include <qtmetamacros.h>

#include "../../window/proxywindow.hpp"
#include "proto.hpp"

namespace qs::wayland::idle_inhibit {
using QtWaylandClient::QWaylandWindow;

IdleInhibitor::IdleInhibitor() {
	this->bBoundWindow.setBinding([this] {
		return this->bEnabled ? this->bWindowObject.value() : nullptr;
	});
}

IdleInhibitor::~IdleInhibitor() { delete this->inhibitor; }

QObject* IdleInhibitor::window() const { return this->bWindowObject; }

void IdleInhibitor::setWindow(QObject* window) {
	if (window == this->bWindowObject) return;

	auto* proxyWindow = ProxyWindowBase::forObject(window);
	this->bWindowObject = proxyWindow ? window : nullptr;
}

void IdleInhibitor::boundWindowChanged() {
	auto* window = this->bBoundWindow.value();
	auto* proxyWindow = ProxyWindowBase::forObject(window);
	if (proxyWindow == this->proxyWindow) return;

	if (this->mWaylandWindow) {
		QObject::disconnect(this->mWaylandWindow, nullptr, this, nullptr);
		this->mWaylandWindow = nullptr;
		this->onWaylandSurfaceDestroyed();
	}

	if (this->proxyWindow) {
		QObject::disconnect(this->proxyWindow, nullptr, this, nullptr);
		this->proxyWindow = nullptr;
	}

	if (proxyWindow) {
		this->proxyWindow = proxyWindow;

		QObject::connect(proxyWindow, &QObject::destroyed, this, &IdleInhibitor::onWindowDestroyed);

		QObject::connect(
		    proxyWindow,
		    &ProxyWindowBase::backerVisibilityChanged,
		    this,
		    &IdleInhibitor::onWindowVisibilityChanged
		);

		this->onWindowVisibilityChanged();
	}

	emit this->windowChanged();
}

void IdleInhibitor::onWindowDestroyed() {
	this->proxyWindow = nullptr;
	this->onWaylandSurfaceDestroyed();
	this->bWindowObject = nullptr;
}

void IdleInhibitor::onWindowVisibilityChanged() {
	// The compositor drops the inhibitor with the surface's role, but the wl_surface can be reused.
	if (!this->proxyWindow->isVisibleDirect()) {
		this->onWaylandSurfaceDestroyed();
		return;
	}

	auto* window = this->proxyWindow->backingWindow();
	if (!window->handle()) window->create();

	auto* waylandWindow = dynamic_cast<QWaylandWindow*>(window->handle());
	if (waylandWindow == this->mWaylandWindow) {
		if (!this->inhibitor && waylandWindow && waylandWindow->surface()) {
			this->onWaylandSurfaceCreated();
		}
		return;
	}

	if (this->mWaylandWindow) {
		// Replaced, but not deleted yet.
		QObject::disconnect(this->mWaylandWindow, nullptr, this, nullptr);
		this->onWaylandSurfaceDestroyed();
	}

	this->mWaylandWindow = waylandWindow;

	QObject::connect(
	    waylandWindow,
	    &QObject::destroyed,
	    this,
	    &IdleInhibitor::onWaylandWindowDestroyed
	);

	QObject::connect(
	    waylandWindow,
	    &QWaylandWindow::surfaceCreated,
	    this,
	    &IdleInhibitor::onWaylandSurfaceCreated
	);

	QObject::connect(
	    waylandWindow,
	    &QWaylandWindow::surfaceDestroyed,
	    this,
	    &IdleInhibitor::onWaylandSurfaceDestroyed
	);

	if (waylandWindow->surface()) this->onWaylandSurfaceCreated();
}

void IdleInhibitor::onWaylandWindowDestroyed() { this->mWaylandWindow = nullptr; }

void IdleInhibitor::onWaylandSurfaceCreated() {
	auto* manager = impl::IdleInhibitManager::instance();

	if (!manager) {
		qWarning() << "Cannot enable idle inhibitor as idle-inhibit-unstable-v1 is not supported by "
		              "the current compositor.";
		return;
	}

	delete this->inhibitor;
	this->inhibitor = manager->createIdleInhibitor(this->mWaylandWindow);
}

void IdleInhibitor::onWaylandSurfaceDestroyed() {
	delete this->inhibitor;
	this->inhibitor = nullptr;
}

} // namespace qs::wayland::idle_inhibit
