#pragma once

#include <private/qwaylandshellsurface_p.h>
#include <private/qwaylandwindow_p.h>
#include <qobject.h>
#include <qpointer.h>
#include <qscreen.h>
#include <qsize.h>
#include <qtclasshelpermacros.h>
#include <qtwaylandclientexports.h>
#include <qtypes.h>
#include <qwayland-wlr-layer-shell-unstable-v1.h>
#include <qwindow.h>

#include "../../window/rendercontrol.hpp"
#include "shell_integration.hpp"
#include "wlr_layershell.hpp"

namespace qs::wayland::layershell {

struct LayerSurfaceState {
	QSize implicitSize;
	Anchors anchors;
	Margins margins;
	WlrLayer::Enum layer = WlrLayer::Top;
	qint32 exclusiveZone = 0;
	WlrKeyboardFocus::Enum keyboardFocus = WlrKeyboardFocus::None;
	bool focusOnMap = true;

	bool compositorPickesScreen = true;
	QString mNamespace = "quickshell";

	[[nodiscard]] bool isCompatible(const LayerSurfaceState& other) const {
		return other.mNamespace == this->mNamespace;
	}
};

class LayerSurface;

class LayerSurfaceBridge: public QObject {
public:
	LayerSurfaceState state;

	void commitState();
	void releaseKeyboardFocus();
	void withdrawKeyboardFocus();

	// Returns a bridge if attached, otherwise nullptr.
	static LayerSurfaceBridge* get(QWindow* window);

	// Creates or reuses a bridge on the given window and returns if it compatible, otherwise nullptr.
	static LayerSurfaceBridge* init(QWindow* window, LayerSurfaceState state);

	// If the hidden window can be shown again, on the given screen or one the compositor picks if null.
	[[nodiscard]] bool canReuse(const QScreen* screen) const;
	// If the compositor closed the surface. The window is replaced instead of shown again.
	[[nodiscard]] bool isClosed() const { return this->closed; }

private:
	explicit LayerSurfaceBridge(QWindow* parent): QObject(parent) {}

	LayerSurface* surface = nullptr;
	bool closed = false;
	bool mapped = false;
	// Null if the compositor picked the screen, or if the screen is gone.
	QPointer<QScreen> mappedScreen;

	friend class LayerSurface;
};

class LayerSurface
    : public QtWaylandClient::QWaylandShellSurface
    , public QtWayland::zwlr_layer_surface_v1 {
public:
	LayerSurface(LayerShellIntegration* shell, QtWaylandClient::QWaylandWindow* window);

	~LayerSurface() override;
	Q_DISABLE_COPY_MOVE(LayerSurface);

	[[nodiscard]] bool isExposed() const override;
	void applyConfigure() override;
	void setWindowGeometry(const QRect& /*geometry*/) override {}

	void requestXdgActivationToken(quint32 serial) override;

	void attachPopup(QtWaylandClient::QWaylandShellSurface* popup) override;

	void commit();
	void releaseKeyboardFocus();
	void withdrawKeyboardFocus();

private:
	void zwlr_layer_surface_v1_configure(quint32 serial, quint32 width, quint32 height) override;
	void zwlr_layer_surface_v1_closed() override;

	QWindow* qwindow();
	qs::window::WindowRenderControl* renderControl();
	void resizeToRequest(QSize previous, QSize requested);
	void applyCompositorSize();
	void awaitPredictionCommit();
	void syncPrediction();
	void onPredictionSynced();
	// Sends OnDemand as None until the next commit, or the next one with a buffer if `untilMapped`.
	void holdKeyboardFocus(bool untilMapped);
	void onCommitted(bool buffer);
	void trackBuffer(bool buffer);
	[[nodiscard]] bool bufferCurrent();
	[[nodiscard]] WlrKeyboardFocus::Enum keyboardFocus() const;

	LayerSurfaceBridge* bridge;
	bool configured = false;
	QSize size;
	QSize compositorSize;
	quint32 prediction = 0;
	quint32 syncedPrediction = 0;
	bool verifying = false;
	wl_callback* predictionSync = nullptr;
	QMetaObject::Connection commitConnection;
	bool keyboardFocusHeld = false;
	bool awaitingMap = false;
	QSize bufferSize;
	qreal bufferScale = 0;

	LayerSurfaceState committed;
};

} // namespace qs::wayland::layershell
