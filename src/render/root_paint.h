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
#include <functional>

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

// A picture `at` pixels large made smaller, in its own shape, until it has at
// most `max_pixels`; 0 is no limit. One function because a root's picture is
// painted before the harvest that caps it, and the two sizes have to agree or
// the painted one is resampled to the other.
QSize capped_size(const QSize &at, int max_pixels);

class RasterWidget;
// The cap on the picture `w` would go out as now, the user's over the
// program's: 0 for none, or where this terminal is drawn in cells.
int raster_picture_cap(const RasterWidget *w);

// WHILE ONE OF THESE LIVES, A WIDGET'S PAINT OUTSIDE A FRAME IS DROPPED.
//
// Qt paints a widget that asked for an update into its window's backing
// store, which under qtty is a buffer nobody is ever shown, and then the
// frame paints it again into the cells. The first was counted once and found
// not to matter (design.md 5.6), on forms. For a game it is half of all the
// painting, at full size, sixty times a second (hull, 2026-12-16).
//
// FrameScheduler holds one around Qt's handling of UpdateRequest and around
// nothing else, so a grab() or a render() of the program's own is painted as
// ever. Qt still clears its record of what was dirty, which is what makes the
// next update() ask again.
class UnseenPaint {
public:
	UnseenPaint();
	~UnseenPaint();
	UnseenPaint(const UnseenPaint &) = delete;
	UnseenPaint &operator=(const UnseenPaint &) = delete;
	static bool active();
};

// What a QOpenGLWidget shows, or a null image where it has nothing to draw
// with; cell_paint.cpp says where that is. A variable for the suite, which has
// no OpenGL.
extern std::function<QImage(QWidget *)> gl_picture;

} // namespace Qtty
