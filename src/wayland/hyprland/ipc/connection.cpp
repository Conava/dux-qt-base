#include "connection.hpp"
#include <algorithm>
#include <functional>
#include <optional>
#include <utility>

#include <qbytearrayview.h>
#include <qcontainerfwd.h>
#include <qdir.h>
#include <qfileinfo.h>
#include <qjsonarray.h>
#include <qjsondocument.h>
#include <qjsonobject.h>
#include <qlocalsocket.h>
#include <qlogging.h>
#include <qloggingcategory.h>
#include <qobject.h>
#include <qproperty.h>
#include <qqml.h>
#include <qscopeguard.h>
#include <qtenvironmentvariables.h>
#include <qtimer.h>
#include <qtmetamacros.h>
#include <qtypes.h>
#include <qvariant.h>

#include "../../../core/logcat.hpp"
#include "../../../core/model.hpp"
#include "../../../core/qmlscreen.hpp"
#include "../../toplevel/wlr_toplevel.hpp"
#include "hyprland_toplevel.hpp"
#include "monitor.hpp"
#include "toplevel_mapping.hpp"
#include "workspace.hpp"

namespace qs::hyprland::ipc {

namespace {
QS_LOGGING_CATEGORY(logHyprlandIpc, "quickshell.hyprland.ipc", QtWarningMsg);
QS_LOGGING_CATEGORY(logHyprlandIpcEvents, "quickshell.hyprland.ipc.events", QtWarningMsg);

// Refreshes prune what a reply lacks, so a bad reply must not count as an empty one.
std::optional<QJsonArray> parseArrayReply(const QByteArray& resp, const char* request) {
	auto error = QJsonParseError();
	const auto document = QJsonDocument::fromJson(resp, &error);
	if (error.error == QJsonParseError::NoError && document.isArray()) return document.array();

	qCWarning(logHyprlandIpc) << "Ignoring unparseable" << request
	                          << "response:" << error.errorString();
	return std::nullopt;
}
} // namespace

QBindable<HyprlandMonitor*> HyprlandIpc::bindableFocusedMonitor() const {
	return &this->bFocusedMonitor;
}

QBindable<HyprlandWorkspace*> HyprlandIpc::bindableFocusedWorkspace() const {
	return &this->bFocusedWorkspace;
}

QBindable<HyprlandToplevel*> HyprlandIpc::bindableActiveToplevel() const {
	return &this->bActiveToplevel;
}

HyprlandIpc::HyprlandIpc() {
	auto his = qEnvironmentVariable("HYPRLAND_INSTANCE_SIGNATURE");
	if (his.isEmpty()) {
		qWarning() << "$HYPRLAND_INSTANCE_SIGNATURE is unset. Cannot connect to hyprland.";
		return;
	}

	auto runtimeDir = qEnvironmentVariable("XDG_RUNTIME_DIR");
	auto hyprlandDir = runtimeDir + "/hypr/" + his;

	if (!QFileInfo(hyprlandDir).isDir()) {
		hyprlandDir = "/tmp/hypr/" + his;
	}

	if (!QFileInfo(hyprlandDir).isDir()) {
		qWarning() << "Unable to find hyprland socket. Cannot connect to hyprland.";
		return;
	}

	this->bFocusedWorkspace.setBinding([this]() -> HyprlandWorkspace* {
		if (!this->bFocusedMonitor) return nullptr;
		return this->bFocusedMonitor->bindableActiveWorkspace().value();
	});

	this->mRequestSocketPath = hyprlandDir + "/.socket.sock";
	this->mEventSocketPath = hyprlandDir + "/.socket2.sock";

	// clang-format off
	QObject::connect(&this->eventSocket, &QLocalSocket::errorOccurred, this, &HyprlandIpc::eventSocketError);
	QObject::connect(&this->eventSocket, &QLocalSocket::stateChanged, this, &HyprlandIpc::eventSocketStateChanged);
	QObject::connect(&this->eventSocket, &QLocalSocket::readyRead, this, &HyprlandIpc::eventSocketReady);
	QObject::connect(&this->reconnectTimer, &QTimer::timeout, this, &HyprlandIpc::reconnectEventSocket);

	auto *instance = HyprlandToplevelMappingManager::instance();
	QObject::connect(instance, &HyprlandToplevelMappingManager::toplevelAddressed, this, &HyprlandIpc::toplevelAddressed);

	// clang-format on

	this->reconnectTimer.setSingleShot(true);

	this->makeRequest("j/status", [&, this](bool success, QByteArray resp) {
		if (success) {
			this->bUsingLua = [&]() {
				if (resp == "unknown request") return false;
				auto json = QJsonDocument::fromJson(resp).object();
				auto provider = json.value("configProvider");
				return provider == "lua";
			}();
		} else {
			qCWarning(logHyprlandIpc) << "Hyprland ipc status request failed.";
		}

		this->eventSocket.connectToServer(this->mEventSocketPath, QLocalSocket::ReadOnly);
		this->refreshMonitors(true);
		this->refreshWorkspaces(true);
		this->refreshToplevels();
	});
}

QString HyprlandIpc::requestSocketPath() const { return this->mRequestSocketPath; }
QString HyprlandIpc::eventSocketPath() const { return this->mEventSocketPath; }

void HyprlandIpc::eventSocketError(QLocalSocket::LocalSocketError error) const {
	if (this->reconnecting) {
		qCDebug(logHyprlandIpc) << "Unable to reconnect to hyprland event socket:" << error;
	} else if (!this->valid) {
		qWarning() << "Unable to connect to hyprland event socket:" << error;
	} else {
		qWarning() << "Hyprland event socket error:" << error;
	}
}

void HyprlandIpc::eventSocketStateChanged(QLocalSocket::LocalSocketState state) {
	if (state == QLocalSocket::ConnectedState) {
		this->eventReader.setDevice(&this->eventSocket);
		qCInfo(logHyprlandIpc) << "Hyprland event socket connected.";

		if (this->reconnecting) {
			this->reconnecting = false;
			this->reconnectDelay = 0;

			// Events sent while disconnected are lost. Requesting after connecting misses no later event.
			this->refreshMonitors(true);
			this->refreshWorkspaces(true);
			this->refreshToplevels();
			this->refreshActiveToplevel();
		}

		emit this->connected();
	} else if (this->valid) {
		// A peer close goes through ClosingState, so valid is already false at UnconnectedState.
		qCWarning(logHyprlandIpc) << "Hyprland event socket disconnected.";
		this->reconnecting = true;
	}

	if (state == QLocalSocket::UnconnectedState && this->reconnecting) {
		this->reconnectDelay = std::clamp(this->reconnectDelay * 2, 100, 5000);
		qCInfo(logHyprlandIpc) << "Reconnecting to hyprland event socket in" << this->reconnectDelay
		                       << "ms.";
		this->reconnectTimer.start(this->reconnectDelay);
	}

	this->valid = state == QLocalSocket::ConnectedState;
}

void HyprlandIpc::reconnectEventSocket() {
	this->eventSocket.connectToServer(this->mEventSocketPath, QLocalSocket::ReadOnly);
}

void HyprlandIpc::eventSocketReady() {
	while (true) {
		this->eventReader.startTransaction();
		auto rawEvent = this->eventReader.readUntil('\n');
		if (!this->eventReader.commitTransaction()) return;

		rawEvent.chop(1); // remove trailing \n
		auto splitIdx = rawEvent.indexOf(">>");
		auto event = QByteArrayView(rawEvent.data(), splitIdx);
		auto data = QByteArrayView(
		    rawEvent.data() + splitIdx + 2,     // NOLINT
		    rawEvent.data() + rawEvent.length() // NOLINT
		);
		qCDebug(logHyprlandIpcEvents) << "Received event:" << rawEvent << "parsed as" << event << data;

		this->event.name = event;
		this->event.data = data;
		this->onEvent(&this->event);
		emit this->rawEvent(&this->event);
	}
}

void HyprlandIpc::toplevelAddressed(
    wayland::toplevel::wlr::ToplevelHandle* handle,
    quint64 address
) {
	auto* waylandToplevel = wayland::toplevel::ToplevelManager::instance()->forImpl(handle);

	if (!waylandToplevel) return;

	auto* attached = qobject_cast<HyprlandToplevel*>(
	    qmlAttachedPropertiesObject<HyprlandToplevel>(waylandToplevel, false)
	);

	auto* hyprToplevel = this->findToplevelByAddress(address, true);

	if (attached) {
		if (attached->address()) {
			qCDebug(logHyprlandIpc) << "Toplevel" << attached->addressStr() << "already has address"
			                        << address;

			return;
		}

		attached->setAddress(address);
		attached->setHyprlandHandle(hyprToplevel);
	}

	hyprToplevel->setWaylandHandle(waylandToplevel->implHandle());
}

void HyprlandIpc::makeRequest(
    const QByteArray& request,
    const std::function<void(bool, QByteArray)>& callback
) {
	auto* requestSocket = new QLocalSocket(this);
	qCDebug(logHyprlandIpc) << "Making request:" << request;

	auto connectedCallback = [this, request, requestSocket, callback]() {
		auto responseCallback = [this, requestSocket, callback]() {
			auto response = requestSocket->readAll();
			QObject::disconnect(requestSocket, nullptr, this, nullptr);
			requestSocket->deleteLater();
			callback(true, std::move(response));
		};

		QObject::connect(requestSocket, &QLocalSocket::readyRead, this, responseCallback);

		requestSocket->write(request);
		requestSocket->flush();
	};

	auto errorCallback =
	    [this, requestSocket, request, callback](QLocalSocket::LocalSocketError error) {
		    qCWarning(logHyprlandIpc) << "Error making request:" << error << "request:" << request;
		    QObject::disconnect(requestSocket, nullptr, this, nullptr);
		    requestSocket->deleteLater();
		    callback(false, {});
	    };

	QObject::connect(requestSocket, &QLocalSocket::connected, this, connectedCallback);
	QObject::connect(requestSocket, &QLocalSocket::errorOccurred, this, errorCallback);

	requestSocket->connectToServer(this->mRequestSocketPath);
}

void HyprlandIpc::dispatch(const QString& request) {
	this->makeRequest(
	    ("dispatch " + request).toUtf8(),
	    [request](bool success, const QByteArray& response) {
		    if (!success) {
			    qCWarning(logHyprlandIpc) << "Failed to request dispatch of" << request;
			    return;
		    }

		    if (response != "ok") {
			    qCWarning(logHyprlandIpc)
			        << "Dispatch request" << request << "failed with error" << response;
		    }
	    }
	);
}

ObjectModel<HyprlandMonitor>* HyprlandIpc::monitors() { return &this->mMonitors; }

ObjectModel<HyprlandWorkspace>* HyprlandIpc::workspaces() { return &this->mWorkspaces; }

ObjectModel<HyprlandToplevel>* HyprlandIpc::toplevels() { return &this->mToplevels; }

QVector<QByteArrayView> HyprlandIpc::parseEventArgs(QByteArrayView event, quint16 count) {
	auto args = QVector<QByteArrayView>();

	for (auto i = 0; i < count - 1; i++) {
		auto splitIdx = event.indexOf(',');
		if (splitIdx == -1) break;
		args.push_back(event.sliced(0, splitIdx));
		event = event.sliced(splitIdx + 1);
	}

	if (!event.isEmpty()) {
		args.push_back(event);
	}

	while (args.length() < count) {
		args.push_back(QByteArrayView());
	}

	return args;
}

QVector<QString> HyprlandIpcEvent::parse(qint32 argumentCount) const {
	auto args = QVector<QString>();

	for (auto arg: this->parseView(argumentCount)) {
		args.push_back(QString::fromUtf8(arg));
	}

	return args;
}

QVector<QByteArrayView> HyprlandIpcEvent::parseView(qint32 argumentCount) const {
	return HyprlandIpc::parseEventArgs(this->data, argumentCount);
}

QString HyprlandIpcEvent::nameStr() const { return QString::fromUtf8(this->name); }
QString HyprlandIpcEvent::dataStr() const { return QString::fromUtf8(this->data); }

HyprlandIpc* HyprlandIpc::instance() {
	static HyprlandIpc* instance = nullptr; // NOLINT

	if (instance == nullptr) {
		instance = new HyprlandIpc();
	}

	return instance;
}

void HyprlandIpc::onEvent(HyprlandIpcEvent* event) {
	if (event->name == "configreloaded") {
		this->refreshMonitors(true);
		this->refreshWorkspaces(true);
		this->refreshToplevels();
	} else if (event->name == "monitoraddedv2") {
		auto args = event->parseView(3);

		auto id = args.at(0).toInt();
		auto name = QString::fromUtf8(args.at(1));

		// hyprland will often reference the monitor before creation, in which case
		// it will already exist.
		auto* monitor = this->findMonitorByName(name, false);
		auto existed = monitor != nullptr;

		if (monitor == nullptr) {
			monitor = new HyprlandMonitor(this);
		}

		qCDebug(logHyprlandIpc) << "Monitor added with id" << id << "name" << name
		                        << "preemptively created:" << existed;

		monitor->updateInitial(id, name, QString::fromUtf8(args.at(2)));

		if (!existed) {
			this->mMonitors.insertObject(monitor);
		}

		// refresh even if it already existed because workspace focus might have changed.
		this->refreshMonitors(false);
	} else if (event->name == "monitorremoved") {
		const auto& mList = this->mMonitors.valueList();
		auto name = QString::fromUtf8(event->data);

		auto monitorIter = std::ranges::find_if(mList, [&](HyprlandMonitor* m) {
			return m->bindableName().value() == name;
		});

		if (monitorIter == mList.end()) {
			qCWarning(logHyprlandIpc) << "Got removal for monitor" << name
			                          << "which was not previously tracked.";
			return;
		}

		auto index = monitorIter - mList.begin();
		auto* monitor = *monitorIter;

		qCDebug(logHyprlandIpc) << "Monitor removed with id" << monitor->bindableId().value() << "name"
		                        << monitor->bindableName().value();
		this->mMonitors.removeAt(index);

		// delete the monitor object in the next event loop cycle so it's likely to
		// still exist when future events reference it after destruction.
		// If we get to the next cycle and things still reference it (unlikely), nulls
		// can make it to the frontend.
		monitor->deleteLater();
	} else if (event->name == "createworkspacev2") {
		auto args = event->parseView(2);

		auto address = QString::fromUtf8(args.at(0));
		auto name = QString::fromUtf8(args.at(1));

		qCDebug(logHyprlandIpc) << "Workspace created with address" << address << "name" << name;

		auto* workspace = this->findWorkspaceByName(name, false, address);
		auto existed = workspace != nullptr;

		if (workspace == nullptr) {
			workspace = new HyprlandWorkspace(this);
		}

		workspace->updateInitial(address, name);

		if (!existed) {
			this->refreshWorkspaces(false);
			this->mWorkspaces.insertObjectSorted(workspace, &HyprlandIpc::compareWorkspaces);
		}
	} else if (event->name == "destroyworkspacev2") {
		auto args = event->parseView(2);

		auto address = QString::fromUtf8(args.at(0));
		auto name = QString::fromUtf8(args.at(1));

		const auto& mList = this->mWorkspaces.valueList();

		auto workspaceIter = std::ranges::find_if(mList, [&](HyprlandWorkspace* m) {
			return m->bindableAddress().value() == address;
		});

		if (workspaceIter == mList.end()) {
			qCWarning(logHyprlandIpc) << "Got removal for workspace id" << address << "name" << name
			                          << "which was not previously tracked.";
			return;
		}

		auto index = workspaceIter - mList.begin();
		auto* workspace = *workspaceIter;

		qCDebug(logHyprlandIpc) << "Workspace removed with id" << address << "name" << name;
		this->mWorkspaces.removeAt(index);

		// workspaces have not been observed to be referenced after deletion
		delete workspace;

		for (auto* monitor: this->mMonitors.valueList()) {
			if (monitor->bindableActiveWorkspace().value() == nullptr) {
				// removing a monitor will cause a new workspace to be created and destroyed after removal,
				// but it won't go back to a real workspace afterwards and just leaves a null, so we
				// re-query monitors if this appears to be the case.
				this->refreshMonitors(false);
				break;
			}
		}
	} else if (event->name == "focusedmon") {
		auto args = event->parseView(2);
		auto name = QString::fromUtf8(args.at(0));
		auto workspaceName = QString::fromUtf8(args.at(1));

		HyprlandWorkspace* workspace = nullptr;
		if (workspaceName != "?") { // what the fuck
			workspace = this->findWorkspaceByName(
			    workspaceName,
			    false,
			    this->eventWorkspaceAddress(workspaceName)
			);
		}

		auto* monitor = this->findMonitorByName(name, true);
		this->setFocusedMonitor(monitor);
		monitor->setActiveWorkspace(workspace);
		qCDebug(logHyprlandIpc) << "Monitor" << name << "focused with workspace"
		                        << (workspace ? workspace->bindableAddress().value() : "<unk>");
	} else if (event->name == "workspacev2") {
		auto args = event->parseView(2);
		auto id = QString::fromUtf8(args.at(0));
		auto name = QString::fromUtf8(args.at(1));

		if (this->bFocusedMonitor != nullptr) {
			auto* workspace = this->findWorkspaceByName(name, true, id);
			this->bFocusedMonitor->setActiveWorkspace(workspace);
			qCDebug(logHyprlandIpc) << "Workspace" << id << "activated on"
			                        << this->bFocusedMonitor->bindableName().value();
		}
	} else if (event->name == "activespecialv2") {
		auto args = event->parseView(3);
		auto address = QString::fromUtf8(args.at(0));
		auto name = QString::fromUtf8(args.at(1));
		auto monitorName = QString::fromUtf8(args.at(2));

		auto* monitor = this->findMonitorByName(monitorName, true);
		auto* workspace = name.isEmpty() ? nullptr : this->findWorkspaceByName(name, true, address);
		monitor->setSpecialWorkspace(workspace);
		qCDebug(logHyprlandIpc) << "Special workspace" << (workspace ? address : "<none>")
		                        << "activated on" << monitorName;
	} else if (event->name == "moveworkspacev2") {
		auto args = event->parseView(3);
		auto id = QString::fromUtf8(args.at(0));
		auto name = QString::fromUtf8(args.at(1));
		auto monitorName = QString::fromUtf8(args.at(2));

		auto* workspace = this->findWorkspaceByName(name, true, id);
		auto* monitor = this->findMonitorByName(monitorName, true);

		qCDebug(logHyprlandIpc) << "Workspace" << id << "moved to monitor" << monitorName;
		workspace->setMonitor(monitor);
	} else if (event->name == "renameworkspace") {
		auto args = event->parseView(2);
		auto address = QString::fromUtf8(args.at(0));
		auto name = QString::fromUtf8(args.at(1));

		const auto& mList = this->mWorkspaces.valueList();

		auto workspaceIter = std::ranges::find_if(mList, [&](HyprlandWorkspace* m) {
			return m->bindableAddress().value() == address;
		});

		if (workspaceIter == mList.end()) return;

		qCDebug(logHyprlandIpc) << "Workspace with address" << address << "renamed from"
		                        << (*workspaceIter)->bindableName().value() << "to" << name;

		(*workspaceIter)->bindableName().setValue(name);
	} else if (event->name == "changeworkspaceid") {
		auto args = event->parseView(2);
		auto oldAddress = QString::fromUtf8(args.at(0));
		auto newAddress = QString::fromUtf8(args.at(1));

		const auto& mList = this->mWorkspaces.valueList();

		auto workspaceIter = std::ranges::find_if(mList, [&](HyprlandWorkspace* m) {
			return m->bindableAddress().value() == oldAddress;
		});

		if (workspaceIter == mList.end()) return;
		auto* workspace = *workspaceIter;

		qCDebug(logHyprlandIpc) << "Workspace with address" << oldAddress << "changed id to"
		                        << newAddress;

		// Hyprland names a workspace after its new id unless it was renamed.
		auto name = workspace->bindableName().value();
		if (name == oldAddress) name = newAddress;

		// The list is sorted by id, so the workspace moves to its new place in it.
		this->mWorkspaces.removeObject(workspace);
		workspace->updateInitial(newAddress, name);
		this->mWorkspaces.insertObjectSorted(workspace, &HyprlandIpc::compareWorkspaces);
	} else if (event->name == "fullscreen") {
		if (auto* workspace = this->bFocusedWorkspace.value()) {
			workspace->bindableHasFullscreen().setValue(event->data == "1");
		}

		// In theory knowing the current workspace would be enough to determine where
		// the fullscreen state changed, but this falls apart if you move a fullscreen
		// window between workspaces.
		this->refreshWorkspaces(false);
	} else if (event->name == "openwindow") {
		auto args = event->parseView(4);
		auto ok = false;
		auto windowAddress = args.at(0).toULongLong(&ok, 16);

		if (!ok) return;

		this->closedDuringToplevelRequest.remove(windowAddress);

		auto workspaceName = QString::fromUtf8(args.at(1));
		auto windowClass = QString::fromUtf8(args.at(2));
		auto windowTitle = QString::fromUtf8(args.at(3));

		auto* workspace =
		    this->findWorkspaceByName(workspaceName, false, this->eventWorkspaceAddress(workspaceName));
		if (!workspace) {
			qCWarning(logHyprlandIpc) << "Got openwindow for workspace" << workspaceName
			                          << "which was not previously tracked.";
			return;
		}

		auto* toplevel = this->findToplevelByAddress(windowAddress, false);
		const bool existed = toplevel != nullptr;

		if (!toplevel) toplevel = new HyprlandToplevel(this);
		toplevel->updateInitial(windowAddress, windowTitle, workspaceName);

		workspace->insertToplevel(toplevel);

		if (!existed) {
			this->mToplevels.insertObject(toplevel);
			this->resolvePendingActiveToplevel(toplevel);
			qCDebug(logHyprlandIpc) << "New toplevel created with address" << windowAddress << ", title"
			                        << windowTitle << ", workspace" << workspaceName;
		}
	} else if (event->name == "closewindow") {
		auto args = event->parseView(1);
		auto ok = false;
		auto windowAddress = args.at(0).toULongLong(&ok, 16);

		if (!ok) return;

		if (this->requestingToplevels) this->closedDuringToplevelRequest.insert(windowAddress);
		if (this->pendingActiveAddress == windowAddress) this->pendingActiveAddress = 0;

		const auto& mList = this->mToplevels.valueList();
		auto toplevelIter = std::ranges::find_if(mList, [&](HyprlandToplevel* m) {
			return m->address() == windowAddress;
		});

		if (toplevelIter == mList.end()) {
			qCWarning(logHyprlandIpc) << "Got closewindow for address" << windowAddress
			                          << "which was not previously tracked.";
			return;
		}

		auto* toplevel = *toplevelIter;
		if (toplevel == this->bActiveToplevel.value()) this->bActiveToplevel = nullptr;
		auto index = toplevelIter - mList.begin();
		this->mToplevels.removeAt(index);

		// Remove from workspace
		auto* workspace = toplevel->bindableWorkspace().value();
		if (workspace) {
			workspace->toplevels()->removeObject(toplevel);
		}

		delete toplevel;
	} else if (event->name == "movewindowv2") {
		auto args = event->parseView(3);
		auto ok = false;
		auto windowAddress = args.at(0).toULongLong(&ok, 16);
		const auto workspaceAddress = QString::fromUtf8(args.at(1));
		auto workspaceName = QString::fromUtf8(args.at(2));

		auto* toplevel = this->findToplevelByAddress(windowAddress, false);
		if (!toplevel) {
			qCWarning(logHyprlandIpc) << "Got movewindowv2 event for client with address" << windowAddress
			                          << "which was not previously tracked.";
			return;
		}

		HyprlandWorkspace* workspace =
		    this->findWorkspaceByName(workspaceName, false, workspaceAddress);
		if (!workspace) {
			qCWarning(logHyprlandIpc) << "Got movewindowv2 event for workspace" << args.at(2)
			                          << "which was not previously tracked.";
			return;
		}

		auto* oldWorkspace = toplevel->bindableWorkspace().value();
		toplevel->setWorkspace(workspace);

		if (oldWorkspace) {
			oldWorkspace->removeToplevel(toplevel);
		}

		workspace->insertToplevel(toplevel);
	} else if (event->name == "windowtitlev2") {
		auto args = event->parseView(2);
		auto ok = false;
		auto windowAddress = args.at(0).toULongLong(&ok, 16);
		auto windowTitle = QString::fromUtf8(args.at(1));

		if (!ok) return;

		// Unmapped windows can get a title and never get closewindow, so don't create them here.
		// openwindow carries the title anyway.
		auto* toplevel = this->findToplevelByAddress(windowAddress, false);
		if (!toplevel) {
			qCDebug(logHyprlandIpc) << "Got windowtitlev2 event for client with address" << windowAddress
			                        << "which was not previously tracked.";
			return;
		}

		toplevel->bindableTitle().setValue(windowTitle);
	} else if (event->name == "activewindowv2") {
		auto args = event->parseView(1);
		auto ok = false;
		auto windowAddress = args.at(0).toULongLong(&ok, 16);

		if (!ok) return;

		this->activeWindowEvents++;
		this->pendingActiveAddress = 0;

		// Did not observe "activewindowv2" event before "openwindow",
		// but better safe than sorry, so create if missing.
		auto* toplevel = this->findToplevelByAddress(windowAddress, true);
		this->bActiveToplevel = toplevel;
	} else if (event->name == "urgent") {
		auto args = event->parseView(1);
		auto ok = false;
		auto windowAddress = args.at(0).toULongLong(&ok, 16);

		if (!ok) return;

		// It happens that Hyprland sends urgent before "openwindow"
		auto* toplevel = this->findToplevelByAddress(windowAddress, true);
		toplevel->bindableUrgent().setValue(true);
	}
}

QString HyprlandIpc::eventWorkspaceAddress(const QString& workspace) const {
	return this->workspaceAddresses ? workspace : QString();
}

HyprlandWorkspace* HyprlandIpc::findWorkspaceByName(
    const QString& name,
    bool createIfMissing,
    const QString& address
) {
	const auto& mList = this->mWorkspaces.valueList();
	HyprlandWorkspace* workspace = nullptr;

	if (!address.isEmpty()) {
		auto workspaceIter = std::ranges::find_if(mList, [&](HyprlandWorkspace* m) {
			return m->bindableAddress().value() == address;
		});

		workspace = workspaceIter == mList.end() ? nullptr : *workspaceIter;
	}

	if (!workspace) {
		auto workspaceIter = std::ranges::find_if(mList, [&](HyprlandWorkspace* m) {
			return m->bindableName().value() == name;
		});

		workspace = workspaceIter == mList.end() ? nullptr : *workspaceIter;
	}

	if (workspace) {
		return workspace;
	} else if (createIfMissing) {
		qCDebug(logHyprlandIpc) << "Workspace" << name
		                        << "requested before creation, performing early init with address"
		                        << address;

		auto* workspace = new HyprlandWorkspace(this);
		workspace->updateInitial(address, name);
		this->mWorkspaces.insertObjectSorted(workspace, &HyprlandIpc::compareWorkspaces);
		return workspace;
	} else {
		return nullptr;
	}
}

void HyprlandIpc::refreshWorkspaces(bool canCreate) {
	if (this->requestingWorkspaces) {
		// The pending reply can predate whatever asked for this refresh.
		this->rerunWorkspaces = true;
		this->rerunWorkspacesCanCreate |= canCreate;
		return;
	}

	this->requestingWorkspaces = true;

	this->makeRequest("j/workspaces", [this, canCreate](bool success, const QByteArray& resp) {
		this->requestingWorkspaces = false;
		auto rerun = qScopeGuard([this] {
			if (!std::exchange(this->rerunWorkspaces, false)) return;
			this->refreshWorkspaces(std::exchange(this->rerunWorkspacesCanCreate, false));
		});

		if (!success) return;

		qCDebug(logHyprlandIpc) << "Parsing workspaces response";
		const auto json = parseArrayReply(resp, "j/workspaces");
		if (!json) return;

		const auto& mList = this->mWorkspaces.valueList();
		auto addresses = QVector<QString>();

		for (auto entry: *json) {
			auto object = entry.toObject().toVariantMap();

			this->workspaceAddresses = object.contains("address");
			auto address = object.value("address").toString();
			if (address.isEmpty()) address = QString::number(object.value("id").toInt());

			auto workspaceIter = std::ranges::find_if(mList, [&](HyprlandWorkspace* m) {
				return m->bindableAddress().value() == address;
			});

			// Only fall back to name-based filtering as a last resort, for workspaces where
			// no ID has been determined yet.
			if (workspaceIter == mList.end()) {
				auto name = object.value("name").toString();

				workspaceIter = std::ranges::find_if(mList, [&](HyprlandWorkspace* m) {
					return m->bindableAddress().value().isEmpty() && m->bindableName().value() == name;
				});
			}

			auto* workspace = workspaceIter == mList.end() ? nullptr : *workspaceIter;
			auto existed = workspace != nullptr;

			if (!existed) {
				if (!canCreate) continue;
				workspace = new HyprlandWorkspace(this);
			}

			workspace->updateFromObject(object);

			if (!existed) {
				this->mWorkspaces.insertObjectSorted(workspace, &HyprlandIpc::compareWorkspaces);
			}

			addresses.push_back(address);
		}

		if (canCreate) {
			auto removedWorkspaces = QVector<HyprlandWorkspace*>();

			for (auto* workspace: mList) {
				if (!addresses.contains(workspace->bindableAddress().value())) {
					removedWorkspaces.push_back(workspace);
				}
			}

			for (auto* workspace: removedWorkspaces) {
				this->mWorkspaces.removeObject(workspace);
				delete workspace;
			}
		}
	});
}

HyprlandToplevel* HyprlandIpc::findToplevelByAddress(quint64 address, bool createIfMissing) {
	const auto& mList = this->mToplevels.valueList();
	HyprlandToplevel* toplevel = nullptr;

	auto toplevelIter =
	    std::ranges::find_if(mList, [&](HyprlandToplevel* m) { return m->address() == address; });

	toplevel = toplevelIter == mList.end() ? nullptr : *toplevelIter;

	if (!toplevel && createIfMissing) {
		qCDebug(logHyprlandIpc) << "Toplevel with address" << address
		                        << "requested before creation, performing early init";

		toplevel = new HyprlandToplevel(this);
		toplevel->updateInitial(address, "", "");
		this->mToplevels.insertObject(toplevel);
		this->resolvePendingActiveToplevel(toplevel);
	}

	return toplevel;
}

void HyprlandIpc::refreshToplevels() {
	if (this->requestingToplevels) {
		this->rerunToplevels = true;
		return;
	}

	this->requestingToplevels = true;

	// The reply can predate toplevels created by events while it is pending, so only prune known ones.
	auto knownAddresses = QVector<quint64>();
	for (auto* toplevel: this->mToplevels.valueList()) {
		knownAddresses.push_back(toplevel->address());
	}

	this->makeRequest("j/clients", [this, knownAddresses](bool success, const QByteArray& resp) {
		this->requestingToplevels = false;
		const auto closed = std::exchange(this->closedDuringToplevelRequest, {});
		auto rerun = qScopeGuard([this] {
			if (std::exchange(this->rerunToplevels, false)) this->refreshToplevels();
		});

		if (!success) return;

		qCDebug(logHyprlandIpc) << "Parsing j/clients response";
		const auto json = parseArrayReply(resp, "j/clients");
		if (!json) return;

		const auto& mList = this->mToplevels.valueList();
		auto addresses = QVector<quint64>();

		for (auto entry: *json) {
			auto object = entry.toObject().toVariantMap();

			bool ok = false;
			auto address = object.value("address").toString().toULongLong(&ok, 16);

			if (!ok) {
				qCWarning(logHyprlandIpc) << "Invalid address in j/clients entry:" << object;
				continue;
			}

			auto toplevelsIter =
			    std::ranges::find_if(mList, [&](HyprlandToplevel* m) { return m->address() == address; });

			auto* toplevel = toplevelsIter == mList.end() ? nullptr : *toplevelsIter;
			auto exists = toplevel != nullptr;

			if (!exists && closed.contains(address)) {
				qCDebug(logHyprlandIpc) << "Skipping j/clients entry for closed window" << address;
				continue;
			}

			if (!exists) toplevel = new HyprlandToplevel(this);
			auto* oldWorkspace = toplevel->bindableWorkspace().value();
			toplevel->updateFromObject(object);

			if (!exists) {
				qCDebug(logHyprlandIpc) << "New toplevel created with address" << address;
				this->mToplevels.insertObject(toplevel);
				this->resolvePendingActiveToplevel(toplevel);
			}

			auto* workspace = toplevel->bindableWorkspace().value();
			if (oldWorkspace && oldWorkspace != workspace) oldWorkspace->removeToplevel(toplevel);
			if (workspace) workspace->insertToplevel(toplevel);

			addresses.push_back(address);
		}

		auto removedToplevels = QVector<HyprlandToplevel*>();

		for (auto* toplevel: mList) {
			if (knownAddresses.contains(toplevel->address()) && !addresses.contains(toplevel->address()))
			{
				removedToplevels.push_back(toplevel);
			}
		}

		for (auto* toplevel: removedToplevels) {
			qCDebug(logHyprlandIpc) << "Toplevel with address" << toplevel->address()
			                        << "no longer exists, removing";

			if (toplevel == this->bActiveToplevel.value()) this->bActiveToplevel = nullptr;
			this->mToplevels.removeObject(toplevel);
			if (auto* workspace = toplevel->bindableWorkspace().value())
				workspace->removeToplevel(toplevel);
			delete toplevel;
		}
	});
}

void HyprlandIpc::refreshActiveToplevel() {
	const auto events = this->activeWindowEvents;

	this->makeRequest("j/activewindow", [this, events](bool success, const QByteArray& resp) {
		if (!success) return;

		// A focus event handled while this was pending is newer than the reply.
		if (this->activeWindowEvents != events) return;

		auto error = QJsonParseError();
		const auto object = QJsonDocument::fromJson(resp, &error).object();
		if (error.error != QJsonParseError::NoError) return;

		auto ok = false;
		const auto address = object.value("address").toString().toULongLong(&ok, 16);
		this->pendingActiveAddress = 0;

		// The reply is empty when no window is focused.
		if (!ok) {
			this->bActiveToplevel = nullptr;
			return;
		}

		// Creating it here could revive a window closed after the reply was sent.
		auto* toplevel = this->findToplevelByAddress(address, false);
		if (!toplevel) {
			this->pendingActiveAddress = address;
			return;
		}

		this->bActiveToplevel = toplevel;
	});
}

void HyprlandIpc::resolvePendingActiveToplevel(HyprlandToplevel* toplevel) {
	if (this->pendingActiveAddress == 0 || toplevel->address() != this->pendingActiveAddress) return;
	this->pendingActiveAddress = 0;
	this->bActiveToplevel = toplevel;
}

HyprlandMonitor*
HyprlandIpc::findMonitorByName(const QString& name, bool createIfMissing, qint32 id) {
	const auto& mList = this->mMonitors.valueList();

	auto monitorIter = std::ranges::find_if(mList, [&](HyprlandMonitor* m) {
		return m->bindableName().value() == name;
	});

	if (monitorIter != mList.end()) {
		return *monitorIter;
	} else if (createIfMissing) {
		qCDebug(logHyprlandIpc) << "Monitor" << name
		                        << "requested before creation, performing early init";
		auto* monitor = new HyprlandMonitor(this);
		monitor->updateInitial(id, name, "");
		this->mMonitors.insertObject(monitor);
		return monitor;
	} else {
		return nullptr;
	}
}

HyprlandMonitor* HyprlandIpc::monitorFor(QuickshellScreenInfo* screen) {
	// Wayland monitors appear after hyprland ones are created and disappear after destruction
	// so simply not doing any preemptive creation is enough, however if this call creates
	// the HyprlandIpc singleton then monitors won't be initialized, in which case we
	// preemptively create one.

	if (screen == nullptr) return nullptr;
	return this->findMonitorByName(screen->name(), !this->monitorsRequested);
}

void HyprlandIpc::setFocusedMonitor(HyprlandMonitor* monitor) {
	auto* oldMonitor = this->bFocusedMonitor.value();
	if (monitor == oldMonitor) return;

	if (this->bFocusedMonitor != nullptr) {
		QObject::disconnect(this->bFocusedMonitor, nullptr, this, nullptr);
	}

	if (monitor != nullptr) {
		QObject::connect(monitor, &QObject::destroyed, this, &HyprlandIpc::onFocusedMonitorDestroyed);
	}

	this->bFocusedMonitor = monitor;
}

void HyprlandIpc::onFocusedMonitorDestroyed() {
	this->bFocusedMonitor = nullptr;
	emit this->focusedMonitorChanged();
}

void HyprlandIpc::refreshMonitors(bool canCreate) {
	if (this->requestingMonitors) {
		this->rerunMonitors = true;
		this->rerunMonitorsCanCreate |= canCreate;
		return;
	}

	this->requestingMonitors = true;

	this->makeRequest("j/monitors", [this, canCreate](bool success, const QByteArray& resp) {
		this->requestingMonitors = false;
		auto rerun = qScopeGuard([this] {
			if (!std::exchange(this->rerunMonitors, false)) return;
			this->refreshMonitors(std::exchange(this->rerunMonitorsCanCreate, false));
		});

		if (!success) return;

		this->monitorsRequested = true;

		qCDebug(logHyprlandIpc) << "parsing monitors response";
		const auto json = parseArrayReply(resp, "j/monitors");
		if (!json) return;

		const auto& mList = this->mMonitors.valueList();
		auto names = QVector<QString>();

		for (auto entry: *json) {
			auto object = entry.toObject().toVariantMap();
			auto name = object.value("name").toString();

			auto monitorIter = std::ranges::find_if(mList, [&](HyprlandMonitor* m) {
				return m->bindableName().value() == name;
			});

			auto* monitor = monitorIter == mList.end() ? nullptr : *monitorIter;
			auto existed = monitor != nullptr;

			if (monitor == nullptr) {
				if (!canCreate) continue;
				monitor = new HyprlandMonitor(this);
			}

			monitor->updateFromObject(object);

			if (!existed) {
				this->mMonitors.insertObject(monitor);
			}

			names.push_back(name);
		}

		auto removedMonitors = QVector<HyprlandMonitor*>();

		for (auto* monitor: mList) {
			if (!names.contains(monitor->bindableName().value())) {
				removedMonitors.push_back(monitor);
			}
		}

		for (auto* monitor: removedMonitors) {
			this->mMonitors.removeObject(monitor);
			// see comment in onEvent
			monitor->deleteLater();
		}
	});
}

bool HyprlandIpc::compareWorkspaces(HyprlandWorkspace* a, HyprlandWorkspace* b) {
	return a->bindableId().value() > b->bindableId().value();
}

} // namespace qs::hyprland::ipc
