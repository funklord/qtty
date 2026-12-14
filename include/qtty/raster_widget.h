// qtty/raster_widget.h -- a QWidget for raster graphics, drawn on a terminal
// as well as that terminal can draw it (design.md section 5.7, project.md
// 8.803).
//
// THE SAME WIDGET AS A QT PROGRAM ALREADY USES for an emulator's screen, a
// remote desktop, a video: a QWidget that paints its picture with QPainter
// in paintEvent(). Subclass it as you would QWidget and paint as you would
// there; everything about the picture -- its scale, its letterbox, where a
// click lands in it -- stays the program's, in its own paintEvent() and
// mouse handlers. In a desktop build it is a QWidget and nothing else.
//
// What it adds is how the painted pixels reach a terminal. A PixelSurface
// (paint.h), its base, is sent as a picture where the terminal shows
// pictures and is otherwise painted IN CELLS, which keeps a plot's text
// text and its rules rules; a frame of pixels painted in cells is a few
// misplaced blocks. This one is always harvested as pixels, and a terminal
// that cannot show them gets the best of a ladder:
//
//   Picture    real pixels: kitty, sixel or iTerm2, at the terminal's own
//              resolution
//   Halfblock  two pixels a cell, upper half block, two colours
//   Quadrant   four pixels a cell, 2x2, the two best colours of the four
//   Braille    eight dots a cell, 2x4: dots in the terminal's own ink where
//              it has no colour, the cell's two halves where it has
//   Shade      one pixel a cell: a coloured space (pure ASCII), or a shade
//              from light to full where there is no colour
//   Ascii      one pixel a cell as a character of a brightness ramp
//
// each DITHERED into the palette the terminal was negotiated down to -- 256,
// 16, none -- rather than rounded to the nearest colour, which turns a
// 16-colour picture into flat blots. Auto takes the best the terminal can
// show, and a tier it cannot show steps down the ladder: Quadrant on the
// Linux console, whose font has none, is Halfblock; a picture with no colour
// is Braille; a terminal with nothing past ASCII gets coloured spaces.
//
// WHO DECIDES. The settings below are the program's defaults. The terminal
// and the link are the USER's, and the environment wins over the program:
//
//   QTTY_RASTER_TIER     auto picture halfblock quadrant braille shade ascii
//   QTTY_RASTER_DITHER   auto none ordered diffusion
//   QTTY_RASTER_FPS      at most this many frames a second; 0, no cap
//   QTTY_RASTER_PIXELS   a picture of at most this many pixels, the
//                        terminal scaling it up past that; 0, no cap
//
// so somebody on a slow ssh link turns a program's pictures down without the
// program growing an option.
#pragma once
#include <QImage>
#include <QRect>
#include <functional>
#include <memory>
#include "backend.h"
#include "paint.h"

namespace Qtty {

class CellPaintDevice;

class RasterWidget : public PixelSurface {
public:
	enum class Tier { Auto, Picture, Halfblock, Quadrant, Braille, Shade, Ascii };
	// Auto: none at 256 colours and above, where the palette is fine enough
	// and a dither would change cells on every frame that a flat picture
	// leaves alone; ordered below. Ordered is the same on every frame, so a
	// still part of a moving picture does not shimmer; diffusion is finer
	// and does.
	enum class Dither { Auto, None, Ordered, Diffusion };
	// How the painted widget is brought down to a cell tier's pixels.
	// Auto and Smooth average, which keeps a game's one-pixel lines; Nearest
	// picks, which keeps its hard edges and drops lines between them.
	enum class Smoothing { Auto, Nearest, Smooth };

	explicit RasterWidget(QWidget *parent = nullptr, Qt::WindowFlags f = {});
	~RasterWidget() override;

	void set_tier(Tier);
	Tier tier() const;
	void set_dither(Dither);
	Dither dither() const;
	void set_smoothing(Smoothing);
	Smoothing smoothing() const;
	void set_max_fps(int);
	int max_fps() const;
	void set_max_picture_pixels(int);
	int max_picture_pixels() const;

	// The tier a terminal showing `caps` gets, the user's choice over the
	// program's: for a settings page that says which is in use.
	// `pictures` is whether this frame may carry pictures at all, which the
	// frame loop decides (pixel_surfaces()).
	Tier resolve_tier(const Capabilities &caps, bool pictures) const;
	// The tier the last terminal frame drew it in; Auto before one did.
	Tier tier_drawn() const;

	// The frame loop's door in, called from the paint filter. Not for a
	// program: `harvest` sends the widget as a picture and `render` paints
	// it into an image of the size given.
	struct Paint {
		std::function<void(int max_pixels)> harvest;
		std::function<QImage()> render;
		QRect cells;               // the widget's whole rectangle, in cells
		QRect visible;             // the part its ancestors let through
	};
	void paint_terminal(CellPaintDevice *dev, const Paint &how);

private:
	struct Private;
	std::unique_ptr<Private> d;
};

} // namespace Qtty
