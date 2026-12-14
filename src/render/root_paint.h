// root_paint.h -- a pixel surface that is itself the window being drawn.
//
// A surface is harvested by rendering it into an image from inside its own
// paint event, which works for every surface but one: the window the frame
// loop is rendering. Qt does not render a widget again from inside its own
// render() with a painter, so a PixelSurface or a RasterWidget that WAS the
// window harvested a transparent picture and drew nothing -- measured, a
// 4x2 surface filled red gave a placement whose pixels were all 0. An
// emulator's screen opened as a window of its own is exactly that case.
//
// So the root is painted into an image just BEFORE the frame renders it,
// where nothing is nested, and the harvest takes that image. Construct one
// of these around the root's render; it does nothing for any other window.
#pragma once
#include <QImage>
#include <QPointer>

class QWidget;

namespace Qtty {

class RootPrerender {
public:
	explicit RootPrerender(QWidget *root);
	~RootPrerender();
	RootPrerender(const RootPrerender &) = delete;
	RootPrerender &operator=(const RootPrerender &) = delete;
};

// The image painted for `w`, or a null one when `w` is not the root being
// drawn: scaled to `size` where it was painted at another.
QImage prerendered(const QWidget *w, const QSize &size);

} // namespace Qtty
