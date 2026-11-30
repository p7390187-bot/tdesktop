/*
64Gram fork: muted looping video as chat wallpaper / profile banner.
*/
#include "ghost/video_backdrop.h"

#include "settings.h"
#include "core/enhanced_settings.h"
#include "ui/painter.h"

#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QPointer>

namespace Ghost {

VideoBackdrop::VideoBackdrop(QString path, Fn<void()> repaint)
: _path(std::move(path))
, _repaint(std::move(repaint)) {
	if (QFile::exists(_path)) {
		_reader = ::Media::Clip::MakeReader(_path, [=](
				::Media::Clip::Notification notification) {
			clipCallback(notification);
		});
	} else {
		_reader.setBad();
	}
}

const QString &VideoBackdrop::path() const {
	return _path;
}

bool VideoBackdrop::failed() const {
	return _reader.isBad();
}

void VideoBackdrop::clipCallback(::Media::Clip::Notification notification) {
	using namespace ::Media::Clip;
	if (notification == Notification::Reinit && _reader) {
		if (_reader->state() == State::Error) {
			LOG(("Video backdrop: could not play '%1'.").arg(_path));
			_reader.setBad();
		}
	}
	if (_repaint) {
		_repaint();
	}
}

bool VideoBackdrop::paint(QPainter &p, QRect rect, bool paused) {
	if (!_reader || !_reader->ready() || rect.isEmpty()) {
		return false;
	}
	const auto w = _reader->width();
	const auto h = _reader->height();
	if (w <= 0 || h <= 0) {
		return false;
	}
	const auto scale = std::max(
		rect.width() / float64(w),
		rect.height() / float64(h));
	const auto ratio = style::DevicePixelRatio();
	const auto size = QSize(
		std::max(int(std::ceil(w * scale)), 1),
		std::max(int(std::ceil(h * scale)), 1));
	auto request = ::Media::Clip::FrameRequest();
	request.frame = size * ratio;
	request.outer = size * ratio;
	request.factor = ratio;
	if (!_reader->started()) {
		_reader->start(request);
	}
	const auto frame = _reader->current(request, paused ? 0 : crl::now());
	if (frame.isNull()) {
		return false;
	}
	p.save();
	p.setClipRect(rect);
	const auto left = rect.x() + (rect.width() - size.width()) / 2;
	const auto top = rect.y() + (rect.height() - size.height()) / 2;
	p.drawImage(QRect(QPoint(left, top), size), frame);
	p.restore();
	return true;
}

} // namespace Ghost

namespace VideoWallpaper {
namespace {

[[nodiscard]] QString SettingKey() {
	return u"video_wallpaper"_q;
}

struct State {
	std::unique_ptr<Ghost::VideoBackdrop> backdrop;
	std::vector<QPointer<QWidget>> widgets;
};

[[nodiscard]] State &Instance() {
	static auto result = State();
	return result;
}

void RepaintAll() {
	auto &widgets = Instance().widgets;
	widgets.erase(
		ranges::remove_if(widgets, [](const QPointer<QWidget> &w) {
			return !w;
		}),
		end(widgets));
	for (const auto &widget : widgets) {
		widget->update();
	}
}

} // namespace

bool IsVideoFile(const QString &path) {
	const auto suffix = QFileInfo(path).suffix().toLower();
	return (suffix == u"mp4"_q)
		|| (suffix == u"webm"_q)
		|| (suffix == u"mov"_q)
		|| (suffix == u"mkv"_q)
		|| (suffix == u"avi"_q)
		|| (suffix == u"gif"_q);
}

bool Active() {
	const auto path = GetEnhancedString(SettingKey());
	return !path.isEmpty() && QFile::exists(path);
}

bool Set(const QString &sourcePath) {
	const auto folder = cWorkingDir() + u"tdata/video_wallpaper/"_q;
	QDir(folder).removeRecursively();
	QDir().mkpath(folder);
	const auto target = folder
		+ u"wallpaper."_q
		+ QFileInfo(sourcePath).suffix().toLower();
	if (!QFile::copy(sourcePath, target)) {
		LOG(("Video wallpaper: could not copy '%1'.").arg(sourcePath));
		return false;
	}
	Instance().backdrop = nullptr;
	SetEnhancedValue(SettingKey(), target);
	EnhancedSettings::Write();
	RepaintAll();
	return true;
}

void Clear() {
	Instance().backdrop = nullptr;
	SetEnhancedValue(SettingKey(), QString());
	EnhancedSettings::Write();
	RepaintAll();
	QDir(cWorkingDir() + u"tdata/video_wallpaper/"_q).removeRecursively();
}

bool Paint(QPainter &p, not_null<QWidget*> widget, QRect fill, bool paused) {
	if (!Active()) {
		return false;
	}
	auto &state = Instance();
	const auto path = GetEnhancedString(SettingKey());
	if (!state.backdrop || state.backdrop->path() != path) {
		state.backdrop = std::make_unique<Ghost::VideoBackdrop>(
			path,
			RepaintAll);
	}
	if (state.backdrop->failed()) {
		return false;
	}
	const auto known = ranges::any_of(
		state.widgets,
		[&](const QPointer<QWidget> &w) { return w.data() == widget; });
	if (!known) {
		state.widgets.push_back(widget.get());
	}
	return state.backdrop->paint(p, fill, paused);
}

} // namespace VideoWallpaper

namespace ProfileBanner {
namespace {

[[nodiscard]] QString Folder() {
	return cWorkingDir() + u"tdata/profile_banner/"_q;
}

} // namespace

QString Path() {
	const auto path = GetEnhancedString(u"profile_banner"_q);
	return (!path.isEmpty() && QFile::exists(path)) ? path : QString();
}

bool Set(const QString &sourcePath) {
	QDir(Folder()).removeRecursively();
	QDir().mkpath(Folder());
	const auto target = Folder()
		+ u"banner."_q
		+ QFileInfo(sourcePath).suffix().toLower();
	if (!QFile::copy(sourcePath, target)) {
		LOG(("Profile banner: could not copy '%1'.").arg(sourcePath));
		return false;
	}
	SetEnhancedValue(u"profile_banner"_q, target);
	EnhancedSettings::Write();
	return true;
}

void Clear() {
	SetEnhancedValue(u"profile_banner"_q, QString());
	EnhancedSettings::Write();
	QDir(Folder()).removeRecursively();
}

} // namespace ProfileBanner
