#include "iconimageprovider.hpp"
#include <algorithm>

#include <private/qiconloader_p.h>
#include <qbuffer.h>
#include <qbytearray.h>
#include <qchar.h>
#include <qcolor.h>
#include <qdir.h>
#include <qfile.h>
#include <qguiapplication.h>
#include <qicon.h>
#include <qimagereader.h>
#include <qlogging.h>
#include <qmath.h>
#include <qnamespace.h>
#include <qpainter.h>
#include <qpixmap.h>
#include <qregularexpression.h>
#include <qsize.h>
#include <qstring.h>
#include <qstringview.h>
#include <qtypes.h>

// "rev" only changes the string to get past Qt Quick's pixmap cache. It is read as the last
// parameter only, and "color" as the last one before it; a name or path that ends like a valid
// one of them is the one exception.
IconImageProvider::Request IconImageProvider::parseRequest(const QString& id) {
	auto rest = QStringView(id);

	const auto revIdx = std::max(rest.lastIndexOf(u"?rev="), rest.lastIndexOf(u"&rev="));
	if (revIdx != -1) {
		const auto revision = rest.sliced(revIdx + 5);
		const auto isDigit = [](QChar c) { return c >= u'0' && c <= u'9'; };
		if (!revision.isEmpty() && std::ranges::all_of(revision, isDigit)) rest = rest.first(revIdx);
	}

	QString color;
	const auto colorIdx = std::max(rest.lastIndexOf(u"?color="), rest.lastIndexOf(u"&color="));
	if (colorIdx != -1) {
		const auto value = rest.sliced(colorIdx + 7);
		const auto isHex = [](QChar c) {
			return (c >= u'0' && c <= u'9') || (c >= u'a' && c <= u'f') || (c >= u'A' && c <= u'F');
		};
		if (value.size() == 6 && std::ranges::all_of(value, isHex)) {
			color = value.toString();
			rest = rest.first(colorIdx);
		}
	}

	auto splitIdx = rest.indexOf(u"?path=");
	if (splitIdx != -1) {
		return {
		    .icon = rest.first(splitIdx).toString(),
		    .path = rest.sliced(splitIdx + 6).toString(),
		    .fallback = QString(),
		    .color = color,
		    .hasPath = true,
		};
	}

	splitIdx = rest.indexOf(u"?fallback=");
	if (splitIdx != -1) {
		return {
		    .icon = rest.first(splitIdx).toString(),
		    .path = QString(),
		    .fallback = rest.sliced(splitIdx + 10).toString(),
		    .color = color,
		    .hasPath = false,
		};
	}

	return {
	    .icon = rest.toString(),
	    .path = QString(),
	    .fallback = QString(),
	    .color = color,
	    .hasPath = false,
	};
}

namespace {

// Null if the file has no ColorScheme-Text rule.
QPixmap recoloredSvg(const QString& path, const QString& color, const QSize& size, qreal scale) {
	if (!path.endsWith(u".svg")) return QPixmap();

	auto file = QFile(path);
	if (!file.open(QFile::ReadOnly)) return QPixmap();

	auto data = file.readAll();
	if (!data.contains("current-color-scheme")) return QPixmap();

	static const auto styleRegex = QRegularExpression(
	    R"(<style\s(?:[^>]*\s)?id\s*=\s*(["'])current-color-scheme\1[^>]*(?<!/)>(?<css>.*?)</style)",
	    QRegularExpression::DotMatchesEverythingOption
	);
	// The class is the whole selector: only comments may stand between it and the rule before.
	static const auto textRegex = QRegularExpression(
	    R"(((?:^|\}|<!\[CDATA\[)(?>\s+|/\*.*?\*/)*\.ColorScheme-Text\s*\{(?:[^{}]*[\s;])?color\s*:)[^;{}]*)",
	    QRegularExpression::DotMatchesEverythingOption
	);

	// Latin-1 keeps every byte, whatever the encoding of the file.
	auto svg = QString::fromLatin1(data);
	const auto style = styleRegex.match(svg);
	auto css = style.captured(u"css");
	if (!css.contains(textRegex)) return QPixmap();

	css.replace(textRegex, "\\1#" + color);
	svg.replace(style.capturedStart(u"css"), style.capturedLength(u"css"), css);
	data = svg.toLatin1();

	auto buffer = QBuffer(&data);
	auto reader = QImageReader(&buffer, "svg");
	const auto fileSize = reader.size();
	if (fileSize.isEmpty()) return QPixmap();

	reader.setScaledSize(fileSize.scaled(size * scale, Qt::KeepAspectRatio));
	auto pixmap = QPixmap::fromImage(reader.read());
	pixmap.setDevicePixelRatio(scale);
	return pixmap;
}

// Null if Qt's own lookup has to draw the icon.
QPixmap recoloredIcon(const QString& name, const QString& color, const QSize& size, qreal scale) {
	auto* loader = QIconLoader::instance();
	const auto info = loader->loadIcon(name);

	// A theme that is an icon font or an engine plugin has no valid XDG theme of its name.
	if (info.entries.empty() || !loader->theme().isValid()) return QPixmap();

	auto* entry = QIconLoaderEngine::entryForSize(info, size, qCeil(scale));
	auto recolored = recoloredSvg(entry->filename, color, size, scale);
	// Without a user theme the platform theme's engine comes first.
	if (!recolored.isNull() || !loader->hasUserTheme()) return recolored;
	return entry->pixmap(size, QIcon::Normal, QIcon::Off, scale);
}

// QIcon::fromTheme keeps the last 100 icons, each holding its full size decode of raster theme
// files. The image cache already keeps the scaled result.
QIcon themeIcon(const QString& name, const QString& color, const QSize& size, qreal scale) {
	if (QDir::isAbsolutePath(name)) return QIcon(name);

	if (!color.isEmpty()) {
		const auto recolored = recoloredIcon(name, color, size, scale);
		if (!recolored.isNull()) return QIcon(recolored);
	}

	return QIcon(QIconLoader::instance()->iconEngine(name));
}

} // namespace

QPixmap
IconImageProvider::requestPixmap(const QString& id, QSize* size, const QSize& requestedSize) {
	const auto request = IconImageProvider::parseRequest(id);

	QString path;
	if (request.hasPath) {
		const auto fileName = request.icon.sliced(request.icon.lastIndexOf('/') + 1);
		// A drive letter is already a root.
		const auto dir = QDir::isAbsolutePath(request.path) ? request.path : '/' + request.path;
		path = dir + '/' + fileName;
	}

	auto targetSize = requestedSize.isValid() ? requestedSize : QSize(100, 100);
	if (targetSize.width() == 0 || targetSize.height() == 0) targetSize = QSize(2, 2);

	// Requested sizes are already in device pixels.
	const auto scale = requestedSize.isValid() ? 1.0 : qGuiApp->devicePixelRatio();

	auto icon = themeIcon(request.icon, request.color, targetSize, scale);
	if (icon.isNull() && !request.fallback.isEmpty())
		icon = themeIcon(request.fallback, request.color, targetSize, scale);
	if (icon.isNull() && !path.isEmpty()) icon = QPixmap(path);

	auto pixmap = icon.pixmap(targetSize, scale);

	if (pixmap.isNull()) {
		qWarning() << "Could not load icon" << id << "at size" << targetSize << "from request";
		pixmap = IconImageProvider::missingPixmap(targetSize);
	}

	if (size != nullptr) *size = pixmap.size();
	return pixmap;
}

QPixmap IconImageProvider::missingPixmap(const QSize& size) {
	auto width = size.width() % 2 == 0 ? size.width() : size.width() + 1;
	auto height = size.height() % 2 == 0 ? size.height() : size.height() + 1;
	width = std::max(width, 2);
	height = std::max(height, 2);

	auto pixmap = QPixmap(width, height);
	pixmap.fill(QColorConstants::Black);
	auto painter = QPainter(&pixmap);

	auto halfWidth = width / 2;
	auto halfHeight = height / 2;
	auto purple = QColor(0xd900d8);
	painter.fillRect(halfWidth, 0, halfWidth, halfHeight, purple);
	painter.fillRect(0, halfHeight, halfWidth, halfHeight, purple);
	return pixmap;
}

QString IconImageProvider::requestString(
    const QString& icon,
    const QString& path,
    const QString& fallback
) {
	auto req = "image://icon/" + icon;

	if (!path.isEmpty()) {
		req += "?path=" + path;
	}

	if (!fallback.isEmpty()) {
		req += "?fallback=" + fallback;
	}

	return req;
}
