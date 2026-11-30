/*
64Gram fork: muted looping video as chat wallpaper / profile banner.
*/
#pragma once

#include "media/clip/media_clip_reader.h"

class QPainter;

namespace Ghost {

// Plays a local video file without sound, in a loop, scaled to cover.
class VideoBackdrop final {
public:
	VideoBackdrop(QString path, Fn<void()> repaint);

	// False while there is no frame yet (or the file is broken).
	bool paint(QPainter &p, QRect rect, bool paused);
	[[nodiscard]] bool failed() const;
	[[nodiscard]] const QString &path() const;

private:
	void clipCallback(::Media::Clip::Notification notification);

	const QString _path;
	const Fn<void()> _repaint;
	::Media::Clip::ReaderPointer _reader;

};

} // namespace Ghost

namespace VideoWallpaper {

// Enhanced setting "video_wallpaper": copy of the file in tdata.
[[nodiscard]] bool Active();
// Copies the file into tdata and turns the video wallpaper on.
bool Set(const QString &sourcePath);
void Clear();
[[nodiscard]] bool IsVideoFile(const QString &path);

// Paints over the chat background area of the widget.
bool Paint(QPainter &p, not_null<QWidget*> widget, QRect fill, bool paused);

} // namespace VideoWallpaper

namespace ProfileBanner {

// Enhanced setting "profile_banner": video behind own profile header,
// shown only in this client.
[[nodiscard]] QString Path();
bool Set(const QString &sourcePath);
void Clear();

} // namespace ProfileBanner
