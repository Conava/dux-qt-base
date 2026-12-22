#include "icontheme.hpp"

#include <qcontainerfwd.h>
#include <qcoreapplication.h>
#include <qcoreevent.h>
#include <qdir.h>
#include <qfile.h>
#include <qfileinfo.h>
#include <qguiapplication.h>
#include <qicon.h>
#include <qobject.h>
#include <qsignalspy.h>
#include <qsize.h>
#include <qstring.h>
#include <qstringlist.h>
#include <qtenvironmentvariables.h>
#include <qtest.h>
#include <qtestcase.h>
#include <qtestsupport_core.h>
#include <qthreadpool.h>
#include <qwindow.h>

#include "../iconimageprovider.hpp"
#include "../icontheme.hpp"

namespace {
bool writeFile(const QString& path, const QByteArray& data) {
	auto file = QFile(path);
	return file.open(QFile::WriteOnly) && file.write(data) == data.size();
}

void sendToApplication(QEvent::Type type) {
	auto event = QEvent(type);
	QCoreApplication::sendEvent(QCoreApplication::instance(), &event);
}
} // namespace

QString TestIconTheme::folderOf(const QString& theme) const {
	return this->data.filePath("icons/" + theme + "/scalable/places/qs-test-icon.svg");
}

void TestIconTheme::initTestCase() {
	QVERIFY(this->data.isValid());

	for (const auto* theme: {"qs-test-a", "qs-test-b"}) {
		const auto dir = this->data.filePath(QString("icons/") + theme);
		QVERIFY(QDir().mkpath(dir + "/scalable/places"));
		QVERIFY(writeFile(dir + "/index.theme", "[Icon Theme]\nName=test\nDirectories=\n"));
		QVERIFY(writeFile(this->folderOf(theme), "<svg xmlns=\"http://www.w3.org/2000/svg\"/>"));
	}

	// The data dirs are read on every platform, the data home only where Qt follows XDG.
	qputenv("XDG_DATA_HOME", this->data.filePath("home").toUtf8());
	const auto dataDirs = QStringList(
	    {this->data.path(), this->data.filePath("1000"), this->data.filePath("scalable")}
	);
	qputenv("XDG_DATA_DIRS", dataDirs.join(QDir::listSeparator()).toUtf8());
}

void TestIconTheme::parsesRequests_data() {
	QTest::addColumn<QString>("id");
	QTest::addColumn<QString>("icon");
	QTest::addColumn<QString>("path");
	QTest::addColumn<QString>("fallback");

	// clang-format off
	QTest::newRow("name") << "folder" << "folder" << "" << "";
	QTest::newRow("fallback") << "folder?fallback=inode-directory" << "folder" << "" << "inode-directory";
	QTest::newRow("path") << "tray?path=/opt/app/icons" << "tray" << "/opt/app/icons" << "";
	QTest::newRow("path with ampersand") << "tray?path=/opt/a&b/icons" << "tray" << "/opt/a&b/icons" << "";
	QTest::newRow("path with key-like ampersand") << "tray?path=/tmp/a&b=c" << "tray" << "/tmp/a&b=c" << "";
	QTest::newRow("fallback with key-like ampersand") << "x?fallback=/tmp/a&b=c%2B+.png" << "x" << "" << "/tmp/a&b=c%2B+.png";
	QTest::newRow("path takes the rest") << "tray?path=/opt/app?fallback=folder" << "tray" << "/opt/app?fallback=folder" << "";
	QTest::newRow("revision") << "folder?rev=3" << "folder" << "" << "";
	QTest::newRow("fallback then revision") << "folder?fallback=inode-directory&rev=12" << "folder" << "" << "inode-directory";
	QTest::newRow("path then revision") << "tray?path=/opt/a&b/icons&rev=3" << "tray" << "/opt/a&b/icons" << "";
	QTest::newRow("revision not last") << "folder?rev=3&fallback=x" << "folder?rev=3&fallback=x" << "" << "";
	QTest::newRow("fragment after revision") << "folder?rev=3#frag" << "folder?rev=3#frag" << "" << "";
	QTest::newRow("empty revision") << "folder?rev=" << "folder?rev=" << "" << "";
	QTest::newRow("unknown key") << "folder?size=48" << "folder?size=48" << "" << "";
	QTest::newRow("question mark in file name") << "/tmp/what?.png" << "/tmp/what?.png" << "" << "";
	QTest::newRow("key-like file name") << "/tmp/a?b=c.png" << "/tmp/a?b=c.png" << "" << "";
	QTest::newRow("question mark then revision") << "/tmp/a?b.png?rev=3" << "/tmp/a?b.png" << "" << "";
	QTest::newRow("question mark then fallback") << "/tmp/a?b.png?fallback=missing&rev=3" << "/tmp/a?b.png" << "" << "missing";
	// clang-format on
}

void TestIconTheme::parsesRequests() {
	QFETCH(const QString, id);
	QFETCH(const QString, icon);
	QFETCH(const QString, path);
	QFETCH(const QString, fallback);

	const auto request = IconImageProvider::parseRequest(id);
	QCOMPARE(request.icon, icon);
	QCOMPARE(request.path, path);
	QCOMPARE(request.fallback, fallback);
}

void TestIconTheme::buildsRequests() {
	QCOMPARE(IconImageProvider::requestString("folder"), "image://icon/folder");
	QCOMPARE(IconImageProvider::requestString("tray", "/opt/app"), "image://icon/tray?path=/opt/app");
	QCOMPARE(IconImageProvider::requestString("a", "", "b"), "image://icon/a?fallback=b");
}

void TestIconTheme::keepsEmptyPath() {
	QVERIFY(IconImageProvider::parseRequest("tray?path=").hasPath);
	QVERIFY(IconImageProvider::parseRequest("tray?path=&rev=3").hasPath);
	QVERIFY(!IconImageProvider::parseRequest("tray").hasPath);
	QVERIFY(!IconImageProvider::parseRequest("tray?fallback=folder").hasPath);
}

// setThemeName() stands in for the platform theme; the index learns of it only from the event,
// and announces it from the event loop.
void TestIconTheme::followsSystemTheme() {
	auto* index = IconThemeIndex::instance();
	auto themeChanges = QSignalSpy(index, &IconThemeIndex::themeChanged);
	auto revisionChanges = QSignalSpy(index, &IconThemeIndex::themeRevisionChanged);
	const auto revision = index->themeRevision();
	const auto started = index->started;
	const auto scans = index->revision();
	const auto first = QString(QIcon::themeName() == "qs-test-a" ? "qs-test-b" : "qs-test-a");
	const auto second = QString(first == "qs-test-a" ? "qs-test-b" : "qs-test-a");

	QIcon::setThemeName(first);
	QCoreApplication::processEvents();
	QCOMPARE(themeChanges.count(), 0);
	sendToApplication(QEvent::ThemeChange);
	QCOMPARE(themeChanges.count(), 0);
	QCoreApplication::processEvents();
	QCOMPARE(themeChanges.count(), 1);
	QCOMPARE(revisionChanges.count(), 1);
	QCOMPARE(index->themeRevision(), revision + 1);

	sendToApplication(QEvent::ThemeChange);
	QCoreApplication::processEvents();
	QCOMPARE(themeChanges.count(), 1);
	QCOMPARE(index->themeRevision(), revision + 1);

	// Qt 6.8 sends the palette event before it updates the icon theme name.
	sendToApplication(QEvent::ApplicationPaletteChange);
	QIcon::setThemeName(second);
	QCoreApplication::processEvents();
	QCOMPARE(themeChanges.count(), 2);
	QCOMPARE(index->themeRevision(), revision + 2);

	// Two events in one turn of the event loop announce once.
	QIcon::setThemeName(first);
	sendToApplication(QEvent::ThemeChange);
	sendToApplication(QEvent::ApplicationPaletteChange);
	QCoreApplication::processEvents();
	QCOMPARE(themeChanges.count(), 3);
	QCOMPARE(index->themeRevision(), revision + 3);

	// Following the platform theme alone starts no index.
	QCOMPARE(index->started, started);
	if (!started) QCOMPARE(index->revision(), scans);
}

// Qt 6.8 sends ThemeChange to the windows, not to the application. A window being shown
// stands in where the platform theme sends no event at all.
void TestIconTheme::followsWindowEvents() {
	auto* index = IconThemeIndex::instance();
	auto themeChanges = QSignalSpy(index, &IconThemeIndex::themeChanged);
	auto window = QWindow();
	auto object = QObject();

	// Qt forwards a palette event sent to the application; let an earlier one settle.
	QCoreApplication::processEvents();
	themeChanges.clear();

	QIcon::setThemeName(QIcon::themeName() == "qs-test-a" ? "qs-test-b" : "qs-test-a");
	auto shown = QEvent(QEvent::Show);
	QCoreApplication::sendEvent(&object, &shown);
	QCoreApplication::processEvents();
	QCOMPARE(themeChanges.count(), 0);

	auto themed = QEvent(QEvent::ThemeChange);
	QCoreApplication::sendEvent(&window, &themed);
	QCoreApplication::processEvents();
	QCOMPARE(themeChanges.count(), 1);

	QIcon::setThemeName(QIcon::themeName() == "qs-test-a" ? "qs-test-b" : "qs-test-a");
	QCoreApplication::sendEvent(&window, &shown);
	QCoreApplication::processEvents();
	QCOMPARE(themeChanges.count(), 2);
}

// The announcement must not run while Qt delivers the event to the window.
void TestIconTheme::survivesHandlerDeletingWindow() {
	auto* index = IconThemeIndex::instance();
	auto* window = new QWindow();
	const auto context = QObject();
	const auto destroy = [&] {
		delete window;
		window = nullptr;
	};
	QCoreApplication::processEvents();
	QObject::connect(index, &IconThemeIndex::themeChanged, &context, destroy);

	QIcon::setThemeName(QIcon::themeName() == "qs-test-a" ? "qs-test-b" : "qs-test-a");
	auto themed = QEvent(QEvent::ThemeChange);
	QCoreApplication::sendEvent(window, &themed);
	QVERIFY(window != nullptr);

	auto palette = QEvent(QEvent::ApplicationPaletteChange);
	QCoreApplication::sendEvent(window, &palette);
	QVERIFY(window != nullptr);

	QCoreApplication::processEvents();
	QVERIFY(window == nullptr);
}

void TestIconTheme::reindexesStartedIndex() {
	auto* index = IconThemeIndex::instance();
	auto scans = QSignalSpy(index, &IconThemeIndex::revisionChanged);

	index->setTheme("qs-test-a");
	QTRY_COMPARE(index->file("qs-test-icon"), this->folderOf("qs-test-a"));

	scans.clear();
	QIcon::setThemeName("qs-test-b");
	sendToApplication(QEvent::ThemeChange);
	QVERIFY(scans.wait());
	QCOMPARE(index->file("qs-test-icon"), this->folderOf("qs-test-b"));
}

// A handler that spins the event loop lets the scan of the replaced theme finish under it.
void TestIconTheme::keepsStaleScanFromHandlers() {
	auto* index = IconThemeIndex::instance();
	const auto context = QObject();

	index->setTheme("qs-test-b");
	QTRY_VERIFY(!index->scanInProgress);
	QTRY_COMPARE(index->file("qs-test-icon"), this->folderOf("qs-test-b"));

	auto published = QStringList();
	const auto record = [&] { published.append(index->file("qs-test-icon")); };
	QObject::connect(index, &IconThemeIndex::revisionChanged, &context, record);

	QIcon::setThemeName("qs-test-a");
	sendToApplication(QEvent::ThemeChange);
	QCoreApplication::processEvents();

	auto handled = false;
	const auto wait = [&] {
		if (handled) return;
		handled = true;
		// The scan may have finished, and been published, before this announcement.
		published.clear();
		QVERIFY(QTest::qWaitFor([&] { return !index->scanInProgress; }));
	};
	QObject::connect(index, &IconThemeIndex::themeChanged, &context, wait);

	QIcon::setThemeName("qs-test-b");
	sendToApplication(QEvent::ThemeChange);
	QCoreApplication::processEvents();

	QVERIFY(handled);
	QVERIFY(!published.contains(this->folderOf("qs-test-a")));
	QTRY_COMPARE(index->file("qs-test-icon"), this->folderOf("qs-test-b"));
}

// A scan can finish ahead of the follow that replaces its theme. The follow still wins.
void TestIconTheme::replacesScanFinishedBeforeFollow() {
	auto* index = IconThemeIndex::instance();

	index->setTheme("qs-test-b");
	QTRY_VERIFY(!index->scanInProgress);
	QTRY_COMPARE(index->file("qs-test-icon"), this->folderOf("qs-test-b"));

	QIcon::setThemeName("qs-test-a");
	sendToApplication(QEvent::ThemeChange);
	QCoreApplication::processEvents();
	QVERIFY(QThreadPool::globalInstance()->waitForDone());

	QIcon::setThemeName("qs-test-b");
	sendToApplication(QEvent::ThemeChange);
	QVERIFY(QTest::qWaitFor([&] { return !index->scanInProgress && !index->scanQueued; }));
	QCOMPARE(index->file("qs-test-icon"), this->folderOf("qs-test-b"));
}

// The index ends on the theme a handler set, not on the one being announced.
void TestIconTheme::keepsThemeSetByHandler() {
	auto* index = IconThemeIndex::instance();
	const auto context = QObject();

	index->setTheme("qs-test-b");
	QTRY_VERIFY(!index->scanInProgress);
	QTRY_COMPARE(index->file("qs-test-icon"), this->folderOf("qs-test-b"));

	auto handled = false;
	const auto setBack = [&] {
		if (handled) return;
		handled = true;
		index->setTheme("qs-test-b");
	};
	QObject::connect(index, &IconThemeIndex::themeChanged, &context, setBack);

	index->setTheme("qs-test-a");
	QCOMPARE(QIcon::themeName(), "qs-test-b");
	QVERIFY(QTest::qWaitFor([&] { return !index->scanInProgress && !index->scanQueued; }));
	QCOMPARE(index->file("qs-test-icon"), this->folderOf("qs-test-b"));
}

// A system change read before its announcement still counts when the theme is then set.
void TestIconTheme::announcesSetOverPendingChange() {
	auto* index = IconThemeIndex::instance();
	index->setTheme("qs-test-a");
	QCoreApplication::processEvents();
	auto themeChanges = QSignalSpy(index, &IconThemeIndex::themeChanged);

	QIcon::setThemeName("qs-test-b");
	sendToApplication(QEvent::ThemeChange);
	index->setTheme("qs-test-a");
	QCOMPARE(themeChanges.count(), 1);

	QIcon::setThemeName("qs-test-b");
	sendToApplication(QEvent::ThemeChange);
	index->setTheme("qs-test-b");
	QCOMPARE(themeChanges.count(), 2);

	QCoreApplication::processEvents();
	QCOMPARE(themeChanges.count(), 2);
}

void TestIconTheme::setsTheme() {
	auto* index = IconThemeIndex::instance();
	index->setTheme("qs-test-b");
	QTRY_COMPARE(index->file("qs-test-icon"), this->folderOf("qs-test-b"));

	auto themeChanges = QSignalSpy(index, &IconThemeIndex::themeChanged);
	const auto revision = index->themeRevision();

	index->setTheme("qs-test-a");
	QCOMPARE(QIcon::themeName(), "qs-test-a");
	QCOMPARE(themeChanges.count(), 1);
	QCOMPARE(index->themeRevision(), revision + 1);
	QTRY_COMPARE(index->file("qs-test-icon"), this->folderOf("qs-test-a"));

	index->setTheme("qs-test-a");
	QCOMPARE(themeChanges.count(), 1);
	QCOMPARE(index->themeRevision(), revision + 1);
}

void TestIconTheme::ranksFiles_data() {
	QTest::addColumn<QString>("icon");
	QTest::addColumn<QStringList>("files");
	QTest::addColumn<QString>("expected");

	const auto theme = this->data.filePath("icons/qs-test-sizes/");
	const auto hicolor = this->data.filePath("icons/hicolor/");
	const auto numbered = this->data.filePath("1000/icons/qs-test-sizes/");
	const auto scalable = this->data.filePath("scalable/icons/qs-test-sizes/");
	const auto file = [&](const QString& dir, const QString& icon) {
		return theme + dir + "/apps/qs-test-" + icon;
	};

	// clang-format off
	QTest::newRow("large over small") << "qs-test-large"
		<< QStringList({file("48x48", "large.png"), file("512x512", "large.png"), file("1024x1024", "large.png")})
		<< file("512x512", "large.png");
	QTest::newRow("largest below preferred") << "qs-test-below"
		<< QStringList({file("48x48", "below.png"), file("256x256", "below.png"), file("128x128", "below.png")})
		<< file("256x256", "below.png");
	QTest::newRow("hicolor scale") << "qs-test-hicolor"
		<< QStringList({file("64x64", "hicolor.png"), file("48x48@2", "hicolor.png")})
		<< file("48x48@2", "hicolor.png");
	QTest::newRow("papirus scale") << "qs-test-papirus"
		<< QStringList({file("1024x1024", "papirus.png"), file("256x256@2x", "papirus.png")})
		<< file("256x256@2x", "papirus.png");
	QTest::newRow("breeze scale") << "qs-test-breeze"
		<< QStringList({theme + "apps/32/qs-test-breeze.png", theme + "apps/16@3x/qs-test-breeze.png"})
		<< theme + "apps/16@3x/qs-test-breeze.png";
	QTest::newRow("vector design size") << "qs-test-vector"
		<< QStringList({theme + "apps/24@3x/qs-test-vector.svg", theme + "apps/64/qs-test-vector.svg"})
		<< theme + "apps/64/qs-test-vector.svg";
	QTest::newRow("svgz over small png") << "qs-test-svgz"
		<< QStringList({file("256x256", "svgz.png"), file("scalable", "svgz.svgz")})
		<< file("scalable", "svgz.svgz");
	QTest::newRow("svg over small png") << "qs-test-small"
		<< QStringList({file("383x383", "small.png"), file("scalable", "small.svg")})
		<< file("scalable", "small.svg");
	QTest::newRow("preferred png over svg") << "qs-test-preferred"
		<< QStringList({file("scalable", "preferred.svg"), file("128x128", "preferred.png"), file("256x256", "preferred.png"), file("512x512", "preferred.png")})
		<< file("512x512", "preferred.png");
	QTest::newRow("scaled png over svgz") << "qs-test-scaled"
		<< QStringList({file("scalable", "scaled.svgz"), file("192x192@2", "scaled.png")})
		<< file("192x192@2", "scaled.png");
	QTest::newRow("preferred png outside apps") << "qs-test-mimetype"
		<< QStringList({theme + "scalable/mimetypes/qs-test-mimetype.svg", theme + "512x512/mimetypes/qs-test-mimetype.png"})
		<< theme + "512x512/mimetypes/qs-test-mimetype.png";
	QTest::newRow("svg over scalable png") << "qs-test-unsized"
		<< QStringList({file("scalable", "unsized.png"), file("scalable", "unsized.svg")})
		<< file("scalable", "unsized.svg");
	QTest::newRow("theme svg over hicolor png") << "qs-test-inherited"
		<< QStringList({file("scalable", "inherited.svg"), hicolor + "512x512/apps/qs-test-inherited.png"})
		<< file("scalable", "inherited.svg");
	QTest::newRow("symbolic svg over png") << "qs-test-mark-symbolic"
		<< QStringList({file("scalable", "mark-symbolic.svg"), file("512x512", "mark-symbolic.png")})
		<< file("scalable", "mark-symbolic.svg");
	QTest::newRow("directional symbolic svg over png") << "qs-test-mark-symbolic-rtl"
		<< QStringList({file("scalable", "mark-symbolic-rtl.svg"), file("512x512", "mark-symbolic-rtl.png")})
		<< file("scalable", "mark-symbolic-rtl.svg");
	QTest::newRow("dotted symbolic svg over png") << "qs-test-mark.symbolic"
		<< QStringList({file("scalable", "mark.symbolic.svg"), file("512x512", "mark.symbolic.png")})
		<< file("scalable", "mark.symbolic.svg");
	QTest::newRow("svg over png in symbolic folder") << "qs-test-folder"
		<< QStringList({theme + "symbolic/apps/qs-test-folder.svg", theme + "symbolic/512x512/apps/qs-test-folder.png"})
		<< theme + "symbolic/apps/qs-test-folder.svg";
	QTest::newRow("symbolic png alone") << "qs-test-lone-symbolic"
		<< QStringList({file("512x512", "lone-symbolic.png")})
		<< file("512x512", "lone-symbolic.png");
	QTest::newRow("number outside the theme is no size") << "qs-test-numbered"
		<< QStringList({numbered + "16x16/apps/qs-test-numbered.png", numbered + "scalable/apps/qs-test-numbered.svg"})
		<< numbered + "scalable/apps/qs-test-numbered.svg";
	QTest::newRow("scalable outside the theme is no folder") << "qs-test-outside"
		<< QStringList({scalable + "48x48/apps/qs-test-outside.svg", scalable + "512x512/apps/qs-test-outside.png"})
		<< scalable + "512x512/apps/qs-test-outside.png";
	QTest::newRow("closest of huge sizes") << "qs-test-huge"
		<< QStringList({file("2048x2048", "huge.png"), file("1024x1024", "huge.png")})
		<< file("1024x1024", "huge.png");
	QTest::newRow("scalable svgz over sized svg") << "qs-test-scalable"
		<< QStringList({file("384x384", "scalable.svg"), file("scalable", "scalable.svgz")})
		<< file("scalable", "scalable.svgz");
	QTest::newRow("zero scale is no size") << "qs-test-zero"
		<< QStringList({file("48x48@0", "zero.png"), file("32x32", "zero.png")})
		<< file("32x32", "zero.png");
	QTest::newRow("svg over svgz") << "qs-test-svg"
		<< QStringList({file("scalable", "svg.svgz"), file("scalable", "svg.svg")})
		<< file("scalable", "svg.svg");
	// clang-format on
}

void TestIconTheme::ranksFiles() {
	QFETCH(const QString, icon);
	QFETCH(const QStringList, files);
	QFETCH(const QString, expected);

	for (const auto& file: files) {
		QVERIFY(QDir().mkpath(QFileInfo(file).path()));
		QVERIFY(writeFile(file, ""));
	}

	auto* index = IconThemeIndex::instance();
	index->setTheme("qs-test-sizes");
	index->scan();
	QVERIFY(QTest::qWaitFor([&] { return !index->scanInProgress && !index->scanQueued; }));
	QCOMPARE(index->file(icon), expected);
}

// Without a bound this scan takes hours.
void TestIconTheme::indexesCrossLinkedFolders() {
	constexpr int folders = 12;
	const auto theme = this->data.filePath("icons/qs-test-linked/");
	const auto folder = [&](int i) { return theme + QString("folder%1").arg(i); };

	for (auto i = 0; i < folders; i++) {
		QVERIFY(QDir().mkpath(folder(i)));
		QVERIFY(writeFile(folder(i) + QString("/qs-test-linked%1.svg").arg(i), ""));
		for (auto j = 0; j < folders; j++) {
			if (i == j) continue;
			QVERIFY(QFile::link(folder(j), folder(i) + QString("/link%1").arg(j)));
		}
	}

	auto* index = IconThemeIndex::instance();
	index->setTheme("qs-test-linked");
	QVERIFY(QTest::qWaitFor([&] { return !index->scanInProgress && !index->scanQueued; }));
	for (auto i = 0; i < folders; i++) {
		QVERIFY(!index->file(QString("qs-test-linked%1").arg(i)).isEmpty());
	}
}

// A replaced scan may finish before its theme is set again. Its files are stale by then.
void TestIconTheme::dropsCancelledScan() {
	const auto dir = this->data.filePath("icons/qs-test-cancel/scalable/places/");
	QVERIFY(QDir().mkpath(dir));
	QVERIFY(writeFile(dir + "qs-test-cancel-old.svg", ""));

	auto* index = IconThemeIndex::instance();
	index->setTheme("qs-test-b");
	QVERIFY(QTest::qWaitFor([&] { return !index->scanInProgress && !index->scanQueued; }));

	index->setTheme("qs-test-cancel");
	QVERIFY(QThreadPool::globalInstance()->waitForDone());
	QVERIFY(QFile::rename(dir + "qs-test-cancel-old.svg", dir + "qs-test-cancel-new.svg"));

	const auto context = QObject();
	auto stale = false;
	const auto record = [&] { stale = stale || !index->file("qs-test-cancel-old").isEmpty(); };
	QObject::connect(index, &IconThemeIndex::revisionChanged, &context, record);

	index->setTheme("qs-test-b");
	index->setTheme("qs-test-cancel");
	QVERIFY(QTest::qWaitFor([&] { return !index->scanInProgress && !index->scanQueued; }));
	QVERIFY(!stale);
	QCOMPARE(index->file("qs-test-cancel-new"), dir + "qs-test-cancel-new.svg");
}

// Requests are in device pixels; the test runs at a ratio of 2.
void TestIconTheme::drawsRequestedPixels() {
	const auto file = this->data.filePath("pixels.svg");
	const auto* svg = "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"16\" height=\"16\">"
	                  "<rect width=\"16\" height=\"16\"/></svg>";
	QVERIFY(writeFile(file, svg));

	IconImageProvider provider;
	QSize size;
	const auto pixmap = provider.requestPixmap(file, &size, QSize(96, 96));
	QCOMPARE(pixmap.size(), QSize(96, 96));
	QCOMPARE(pixmap.devicePixelRatio(), 1.0);
	QCOMPARE(size, QSize(96, 96));
}

// Without a requested size the default size follows the application's ratio.
void TestIconTheme::drawsDefaultSize() {
	const auto file = this->data.filePath("default.svg");
	const auto* svg = "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"16\" height=\"16\">"
	                  "<rect width=\"16\" height=\"16\"/></svg>";
	QVERIFY(writeFile(file, svg));

	IconImageProvider provider;
	QSize size;
	const auto pixmap = provider.requestPixmap(file, &size, QSize());
	QCOMPARE(pixmap.devicePixelRatio(), qGuiApp->devicePixelRatio());
	QCOMPARE(pixmap.deviceIndependentSize(), QSizeF(100, 100));
	QCOMPARE(size, pixmap.size());
}

QTEST_MAIN(TestIconTheme);
