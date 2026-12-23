#include "surface.hpp"
#include <algorithm>
#include <any>
#include <utility>

#include <private/qhighdpiscaling_p.h>
#include <private/qwaylanddisplay_p.h>
#include <private/qwaylandscreen_p.h>
#include <private/qwaylandshellsurface_p.h>
#include <private/qwaylandsurface_p.h>
#include <private/qwaylandwindow_p.h>
#include <qlogging.h>
#include <qnamespace.h>
#include <qobject.h>
#include <qrect.h>
#include <qsize.h>
#include <qtenvironmentvariables.h>
#include <qtversionchecks.h>
#include <qtypes.h>
#include <qvariant.h>
#include <qwayland-wlr-layer-shell-unstable-v1.h>
#include <qwindow.h>
#include <wayland-client-protocol.h>
#include <wayland-xdg-shell-client-protocol.h>

#include "../../window/panelinterface.hpp"
#include "../../window/proxywindow.hpp"
#include "../../window/rendercontrol.hpp"
#include "../activation.hpp"
#include "shell_integration.hpp"
#include "wlr_layershell.hpp"

namespace qs::wayland::layershell {

namespace {

[[nodiscard]] QtWayland::zwlr_layer_shell_v1::layer
toWaylandLayer(const WlrLayer::Enum& layer) noexcept {
	switch (layer) {
	case WlrLayer::Background: return QtWayland::zwlr_layer_shell_v1::layer_background;
	case WlrLayer::Bottom: return QtWayland::zwlr_layer_shell_v1::layer_bottom;
	case WlrLayer::Top: return QtWayland::zwlr_layer_shell_v1::layer_top;
	case WlrLayer::Overlay: return QtWayland::zwlr_layer_shell_v1::layer_overlay;
	}

	return QtWayland::zwlr_layer_shell_v1::layer_top;
}

[[nodiscard]] QtWayland::zwlr_layer_surface_v1::anchor
toWaylandAnchors(const Anchors& anchors) noexcept {
	quint32 wl = 0;
	if (anchors.mLeft) wl |= QtWayland::zwlr_layer_surface_v1::anchor_left;
	if (anchors.mRight) wl |= QtWayland::zwlr_layer_surface_v1::anchor_right;
	if (anchors.mTop) wl |= QtWayland::zwlr_layer_surface_v1::anchor_top;
	if (anchors.mBottom) wl |= QtWayland::zwlr_layer_surface_v1::anchor_bottom;
	return static_cast<QtWayland::zwlr_layer_surface_v1::anchor>(wl);
}

[[nodiscard]] QtWayland::zwlr_layer_surface_v1::keyboard_interactivity
toWaylandKeyboardFocus(const WlrKeyboardFocus::Enum& focus) noexcept {
	switch (focus) {
	case WlrKeyboardFocus::None: return QtWayland::zwlr_layer_surface_v1::keyboard_interactivity_none;
	case WlrKeyboardFocus::Exclusive:
		return QtWayland::zwlr_layer_surface_v1::keyboard_interactivity_exclusive;
	case WlrKeyboardFocus::OnDemand:
		return QtWayland::zwlr_layer_surface_v1::keyboard_interactivity_on_demand;
	}

	return QtWayland::zwlr_layer_surface_v1::keyboard_interactivity_none;
}

[[nodiscard]] QSize constrainedSize(const Anchors& anchors, const QSize& size) noexcept {
	return QSize(
	    anchors.horizontalConstraint() ? 0 : std::max(1, size.width()),
	    anchors.verticalConstraint() ? 0 : std::max(1, size.height())
	);
}

// A compositor that sized the axis differently from the last request keeps deciding it.
[[nodiscard]] qint32 honoredExtent(qint32 previous, qint32 current, qint32 requested) noexcept {
	return requested > 0 && previous == current ? requested : current;
}

// Only for access to the protected list of entered outputs.
struct SurfaceScreens: QtWaylandClient::QWaylandSurface {
	using QtWaylandClient::QWaylandSurface::m_screens;
};

} // namespace

void LayerSurfaceBridge::commitState() {
	if (!this->surface) return;
	this->surface->commit();

	if (auto* window = qobject_cast<QsQuickWindowBase*>(this->parent())) window->requestCommit();
}

void LayerSurfaceBridge::releaseKeyboardFocus() {
	if (this->surface) this->surface->releaseKeyboardFocus();
}

void LayerSurfaceBridge::withdrawKeyboardFocus() {
	this->state.keyboardFocus = WlrKeyboardFocus::None;
	if (this->surface) this->surface->withdrawKeyboardFocus();
}

LayerSurfaceBridge* LayerSurfaceBridge::get(QWindow* window) {
	auto v = window->property("layershell_bridge");

	if (v.canConvert<LayerSurfaceBridge*>()) {
		return v.value<LayerSurfaceBridge*>();
	}

	return nullptr;
}

LayerSurfaceBridge* LayerSurfaceBridge::init(QWindow* window, LayerSurfaceState state) {
	auto* bridge = LayerSurfaceBridge::get(window);

	if (!bridge) {
		bridge = new LayerSurfaceBridge(window);
		window->setProperty("layershell_bridge", QVariant::fromValue(bridge));
	} else if (!bridge->state.isCompatible(state)) {
		return nullptr;
	}

	if (!bridge->surface) {
		// Qt appears to be resetting the window's screen on creation on some systems. This works around it.
		auto* screen = window->screen();
		window->create();
		window->setScreen(screen);

		auto* waylandWindow = dynamic_cast<QtWaylandClient::QWaylandWindow*>(window->handle());
		if (waylandWindow == nullptr) {
			qWarning() << window << "is not a wayland window. Cannot create layershell surface.";
			return nullptr;
		}

		static LayerShellIntegration* layershellIntegration = nullptr; // NOLINT
		if (layershellIntegration == nullptr) {
			layershellIntegration = new LayerShellIntegration();
			if (!layershellIntegration->initialize(waylandWindow->display())) {
				delete layershellIntegration;
				layershellIntegration = nullptr;
				qWarning() << "Failed to initialize layershell integration";
			}
		}

		waylandWindow->setShellIntegration(layershellIntegration);
	}

	bridge->state = std::move(state);
	bridge->commitState();

	return bridge;
}

void LayerSurface::requestXdgActivationToken(quint32 serial) {
	activation::requestXdgActivationToken(this->window(), serial);
}

LayerSurface::LayerSurface(LayerShellIntegration* shell, QtWaylandClient::QWaylandWindow* window)
    : QtWaylandClient::QWaylandShellSurface(window) {

	auto* qwindow = window->window();

	this->bridge = LayerSurfaceBridge::get(qwindow);
	if (this->bridge == nullptr) qFatal() << "LayerSurface created with null bridge";
	const auto& s = this->bridge->state;

	wl_output* output = nullptr; // NOLINT (include)
	if (!s.compositorPickesScreen) {
		auto* waylandScreen =
		    dynamic_cast<QtWaylandClient::QWaylandScreen*>(qwindow->screen()->handle());

		if (waylandScreen != nullptr && !waylandScreen->isPlaceholder() && waylandScreen->output()) {
			output = waylandScreen->output();
			this->requestedScreen = waylandScreen;
		} else {
			qWarning()
			    << "Layershell screen does not correspond to a real screen. Letting the compositor pick.";
		}
	}

	this->init(shell->get_layer_surface(
	    window->waylandSurface()->object(),
	    output,
	    toWaylandLayer(s.layer),
	    s.mNamespace
	));

	auto size = constrainedSize(s.anchors, QHighDpi::toNativePixels(s.implicitSize, qwindow));
	this->set_size(size.width(), size.height());
	this->set_anchor(toWaylandAnchors(s.anchors));
	this->set_margin(
	    QHighDpi::toNativePixels(s.margins.top, qwindow),
	    QHighDpi::toNativePixels(s.margins.right, qwindow),
	    QHighDpi::toNativePixels(s.margins.bottom, qwindow),
	    QHighDpi::toNativePixels(s.margins.left, qwindow)
	);
	this->set_exclusive_zone(QHighDpi::toNativePixels(s.exclusiveZone, qwindow));
	if (!s.focusOnMap) this->holdKeyboardFocus(true);
	this->set_keyboard_interactivity(toWaylandKeyboardFocus(this->keyboardFocus()));

	this->committed = s;
	this->committed.keyboardFocus = this->keyboardFocus();
	this->bridge->surface = this;

	auto* control = this->renderControl();
	if (!control) return;
	QObject::connect(
	    control,
	    &qs::window::WindowRenderControl::committed,
	    this,
	    &LayerSurface::trackBuffer
	);
}

LayerSurface::~LayerSurface() {
	if (this->bridge && this->bridge->surface == this) {
		this->bridge->surface = nullptr;
	}

	// NOLINTNEXTLINE(misc-include-cleaner)
	if (this->predictionSync) wl_callback_destroy(this->predictionSync);
	this->dropScreensExcept(nullptr);
	this->destroy();
}

void LayerSurface::zwlr_layer_surface_v1_configure(quint32 serial, quint32 width, quint32 height) {
	this->ack_configure(serial);

	this->compositorSize = QSize(static_cast<qint32>(width), static_cast<qint32>(height));
	if (!this->configured) {
		this->configured = true;
		// An enter sent before the old role was destroyed can arrive after it.
		this->dropScreensExcept(this->requestedScreen);
		this->size = this->compositorSize;
		this->window()->resizeFromApplyConfigure(this->size);
#if QT_VERSION < QT_VERSION_CHECK(6, 9, 0)
		this->window()->sendRecursiveExposeEvent();
#else
		this->window()->updateExposure();
#endif
		return;
	}

	if (this->verifying) return;
	this->applyCompositorSize();
}

// Hyprland sends no wl_surface.leave when a layer surface unmaps, so a reused wl_surface still
// lists its old output, and Qt reports the oldest listed one as the window's screen.
void LayerSurface::dropScreensExcept(QtWaylandClient::QWaylandScreen* keep) {
	static const auto hyprland = qEnvironmentVariableIsSet("HYPRLAND_INSTANCE_SIGNATURE");
	if (!hyprland || !this->requestedScreen) return;

	auto* surface = this->window()->waylandSurface();
	if (!surface) return;

	auto& screens = surface->*(&SurfaceScreens::m_screens);
	screens.removeIf([keep](auto* screen) { return screen != keep; });
}

void LayerSurface::applyCompositorSize() {
	if (this->size == this->compositorSize) return;

	this->size = this->compositorSize;
	this->window()->applyConfigureWhenPossible();
}

// QWindow::close() destroys the platform window, and the layer shell integration is only set on
// the first one. A reused window would then map as an xdg_toplevel.
void LayerSurface::zwlr_layer_surface_v1_closed() { this->qwindow()->setVisible(false); }

bool LayerSurface::isExposed() const { return this->configured; }

void LayerSurface::applyConfigure() { this->window()->resizeFromApplyConfigure(this->size); }

QWindow* LayerSurface::qwindow() { return this->window()->window(); }

qs::window::WindowRenderControl* LayerSurface::renderControl() {
	auto* window = qobject_cast<QsQuickWindowBase*>(this->qwindow());
	return window ? window->renderControl() : nullptr;
}

void LayerSurface::commit() {
	const auto& p = this->bridge->state;
	auto& c = this->committed;

	if (p.implicitSize != c.implicitSize || p.anchors != c.anchors) {
		auto size =
		    constrainedSize(p.anchors, QHighDpi::toNativePixels(p.implicitSize, this->qwindow()));
		this->set_size(size.width(), size.height());
		this->resizeToRequest(
		    constrainedSize(c.anchors, QHighDpi::toNativePixels(c.implicitSize, this->qwindow())),
		    size
		);
	}

	if (p.anchors != c.anchors) {
		this->set_anchor(toWaylandAnchors(p.anchors));
	}

	if (p.margins != c.margins) {
		this->set_margin(
		    QHighDpi::toNativePixels(p.margins.top, this->qwindow()),
		    QHighDpi::toNativePixels(p.margins.right, this->qwindow()),
		    QHighDpi::toNativePixels(p.margins.bottom, this->qwindow()),
		    QHighDpi::toNativePixels(p.margins.left, this->qwindow())
		);
	}

	if (p.layer != c.layer) {
		this->set_layer(p.layer);
	}

	if (p.exclusiveZone != c.exclusiveZone) {
		this->set_exclusive_zone(QHighDpi::toNativePixels(p.exclusiveZone, this->qwindow()));
	}

	const auto keyboardFocus = this->keyboardFocus();
	if (keyboardFocus != c.keyboardFocus) {
		this->set_keyboard_interactivity(toWaylandKeyboardFocus(keyboardFocus));
	}

	c = p;
	c.keyboardFocus = keyboardFocus;
}

// Otherwise the commit carrying the request attaches a buffer of the old size.
// The threaded render loop can still commit a frame of the old size after the resize.
void LayerSurface::resizeToRequest(QSize previous, QSize requested) {
	if (!this->configured) return;
	if (!this->renderControl()) return;

	const auto size = QSize(
	    honoredExtent(previous.width(), this->size.width(), requested.width()),
	    honoredExtent(previous.height(), this->size.height(), requested.height())
	);

	if (size == this->size) return;

	this->size = size;
	this->window()->resizeFromApplyConfigure(size);
	++this->prediction;
	if (!std::exchange(this->verifying, true)) this->awaitPredictionCommit();
}

void LayerSurface::awaitPredictionCommit() {
	QObject::connect(
	    this->renderControl(),
	    &qs::window::WindowRenderControl::committed,
	    this,
	    &LayerSurface::syncPrediction,
	    Qt::SingleShotConnection
	);
}

// A commit that changes the size is answered before the sync, so silence means the old size stands.
void LayerSurface::syncPrediction() {
	// NOLINTBEGIN(misc-include-cleaner)
	static const wl_callback_listener listener = {
	    .done = [](void* data, wl_callback* callback, quint32 /*time*/) {
		    wl_callback_destroy(callback);
		    static_cast<LayerSurface*>(data)->onPredictionSynced();
	    },
	};

	this->syncedPrediction = this->prediction;
	this->predictionSync = wl_display_sync(this->window()->display()->wl_display());
	wl_callback_add_listener(this->predictionSync, &listener, this);
	// NOLINTEND(misc-include-cleaner)
}

void LayerSurface::onPredictionSynced() {
	this->predictionSync = nullptr;

	if (this->syncedPrediction != this->prediction) {
		this->awaitPredictionCommit();
		return;
	}

	this->verifying = false;
	this->applyCompositorSize();
}

void LayerSurface::releaseKeyboardFocus() {
	if (this->committed.keyboardFocus != WlrKeyboardFocus::OnDemand) return;

	this->holdKeyboardFocus(false);
	this->bridge->commitState();
}

void LayerSurface::holdKeyboardFocus(bool untilMapped) {
	auto* control = this->renderControl();
	if (!control) {
		static auto logged = false;
		if (!std::exchange(logged, true)) {
			qWarning() << "Layershell keyboard focus is only withheld or released with render control.";
		}

		return;
	}

	this->keyboardFocusHeld = true;
	this->awaitingMap = untilMapped;
	this->commitConnection = QObject::connect(
	    control,
	    &qs::window::WindowRenderControl::committed,
	    this,
	    &LayerSurface::onCommitted
	);
}

void LayerSurface::onCommitted(bool buffer) {
	if (this->awaitingMap && !buffer) return;

	QObject::disconnect(this->commitConnection);
	this->keyboardFocusHeld = false;
	this->awaitingMap = false;
	this->bridge->commitState();
}

void LayerSurface::trackBuffer(bool buffer) {
	if (!buffer) return;
	this->bufferSize = this->window()->surfaceSize();
	this->bufferScale = this->window()->scale();
}

// A commit without a buffer applies a pending resize, scale or configure to the attached one.
bool LayerSurface::bufferCurrent() {
	auto* window = this->window();
	return this->bufferSize == this->size && this->bufferSize == window->surfaceSize()
	    && this->bufferScale == window->scale();
}

void LayerSurface::withdrawKeyboardFocus() {
	if (this->committed.keyboardFocus == WlrKeyboardFocus::None) return;
	if (!this->bufferCurrent()) return;

	this->set_keyboard_interactivity(toWaylandKeyboardFocus(WlrKeyboardFocus::None));
	this->committed.keyboardFocus = WlrKeyboardFocus::None;
	this->window()->commit();
}

WlrKeyboardFocus::Enum LayerSurface::keyboardFocus() const {
	const auto focus = this->bridge->state.keyboardFocus;
	if (this->keyboardFocusHeld && focus == WlrKeyboardFocus::OnDemand) return WlrKeyboardFocus::None;
	return focus;
}

void LayerSurface::attachPopup(QtWaylandClient::QWaylandShellSurface* popup) {
#ifdef __FreeBSD__
	// FreeBSD uses an alternate RTTI matching strategy by default which does
	// not work across modules, preventing std::any from downcasting. On
	// FreeBSD, Qt is built with a patch to expose the surface role through a
	// pointer instead of an any, which does not have this problem.
	// See https://bugs.kde.org/show_bug.cgi?id=479679
	if (auto* xdgPopup = static_cast<::xdg_popup*>(popup->nativeResource("xdg_popup"))) {
		this->get_popup(xdgPopup);
		return;
	}
#endif
	auto role = popup->surfaceRole(); // NOLINT
	if (auto* popupRole = std::any_cast<::xdg_popup*>(&role)) {
		this->get_popup(*popupRole);
	} else {
		qWarning() << "Cannot attach popup" << popup << "to shell surface" << this
		           << "as the popup is not an xdg_popup.";
	}
}

} // namespace qs::wayland::layershell
