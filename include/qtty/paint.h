// qtty/paint.h -- L4 rendering: the custom paint device/engine (section 5.4).
// Advanced API: applications normally never touch this; tests, tools, and
// custom ICellPainted widgets do.
#pragma once
#include <functional>
#include <QWidget>
#include <QPainter>
#include <QPaintDevice>
#include <QtPlugin>
#include <QPaintEngine>
#include <QPen>
#include <QPointer>
#include <QVarLengthArray>
#include <QBrush>
#include <QFont>
#include <QTransform>
#include <QPolygonF>
#include <functional>
#include <optional>
#include "cell.h"

class QCoreApplication;
class QGlyphRun;

namespace Qtty {

class CellPaintEngine;

// section 5.3, and risk R5's stated mitigation: a widget that knows how to
// draw itself in cells says so, and qtty lets it, instead of sending its
// QPainter output through Channel B and hoping.
//
// Deliberately NOT a QObject. A widget already inherits one and two QObject
// bases are illegal, so the interface is a plain abstract class the widget
// inherits second.
//
// `cells` is the widget's own rectangle in buffer coordinates: it already
// carries the compositor's origin, so an implementation draws at cells.left()
// and cells.top() and maps nothing itself.
//
// The buffer handed over is the WHOLE frame, and the write is BOUNDED to what
// is visible: the buffer carries a clip of the widget's rectangle intersected
// with every ancestor's, so a write outside it is dropped rather than landing
// on a neighbour. An implementation may therefore draw its whole rect and let
// whatever is off screen or outside the viewport fall away, with no
// arithmetic of its own.
//
// `cells` IS STILL THE WIDGET'S WHOLE RECTANGLE, which is the half that
// matters for mapping content: an implementation lays its own rows out from
// cells.top(), so a rect clipped to the viewport would put its first row
// wherever the viewport began. Hence a widget scrolled half out gets a rect
// whose top is negative and a clip that keeps the visible part.
//
// This used to say the opposite -- that nothing enforced the boundary and an
// implementation writing outside it overwrote its neighbours. That was
// measured and true: a widget 9 rows tall in a 3-row viewport was handed all
// nine rows and wrote all nine, over everything below the scroll area, while
// obeying this comment exactly. The bound is the one Channel B has had since
// the twelve-widget sweep; this path was the one without it.
//
// A widget must not inherit both this and PixelSurface. It compiles, and the
// pixel path wins: qtty tests for a surface first, so paint_cells() is never
// called and the widget is harvested as an image with no warning. The two
// interfaces answer opposite questions -- "my content is cells" against "my
// content is pixels" -- and a class claiming both has not answered either.
class ICellPainted {
public:
	virtual ~ICellPainted() = default;
	virtual void paint_cells(CellBuffer &buffer, const QRect &cells) const = 0;
};

// section 5.7: the mirror of ICellPainted. That interface is for a widget
// that knows how to draw itself in CELLS; this is for one whose content is
// genuinely pixels -- a plot, a meter, a video still -- and which Channel B
// would mangle by snapping every primitive to the grid.
//
// An application paints into it with QPainter exactly as it would on the
// desktop, and in a TUI build qtty harvests the result as an image and hands
// it to the graphics plane with the widget's cell geometry. In a GUI build it
// is an ordinary QWidget and nothing happens, which is section 10.1's
// inertness rule again: the same code, both targets.
//
// A base class rather than an interface, because there is nothing for the
// application to implement -- painting is the whole contract, and it already
// knows how. Detected by dynamic_cast for the reason ICellPainted is: a
// qobject_cast would need Q_INTERFACES and therefore moc in the application.
//
// AND ON A TERMINAL THAT SHOWS NO PICTURES IT IS PAINTED IN CELLS, as any
// widget is. The half-block mosaic a picture becomes there has two pixels to
// a cell, which is right for a photograph and leaves a plot's axis labels
// unreadable; painted in cells its curves are dots, eight to a cell, its
// rules are rules and its text is text. A pixmap it draws is still a mosaic.
class PixelSurface : public QWidget {
public:
	using QWidget::QWidget;
	~PixelSurface() override;
};

// Whether a PixelSurface becomes a picture, which is the terminal's answer
// and so is set where a backend is: exec() and a FrameScheduler do it for
// every frame. True otherwise, so an application composing frames for a
// terminal of its own calls this as it calls set_wide_clusters().
void set_pixel_surfaces(bool pictures);
bool pixel_surfaces();

// Installs the one filter that lets an ICellPainted widget paint itself.
// Called by Qtty::setup(); an application never calls it.
void install_cell_paint_filter(QCoreApplication &app);

class CellPaintDevice : public QPaintDevice {
public:
	explicit CellPaintDevice(CellBuffer &b);
	~CellPaintDevice() override;
	QPaintEngine *paintEngine() const override;
	// metric() is virtual but NOT pure -- omitting it silently breaks the
	// alignment invariant (section 16, verification finding 3).
	int metric(PaintDeviceMetric m) const override;

	CellBuffer &buffer() const { return buf_; }

	// The device a frame is being rendered into, or null outside a render.
	// The ICellPainted filter needs it: a paint event says which widget is
	// painting and nothing about where the pixels go, and in a GUI build they
	// go to a screen and the filter must stand down.
	static CellPaintDevice *active();
	QPoint origin;                              // widget-space offset, px
	mutable QVector<CellImage> placements;      // section 5.7 funnel output, per frame

	// Adds a picture, remembering the cells under it; and, once a window is
	// drawn, cuts out of its pictures what it drew over them since. One
	// appended to `placements` directly is never cut.
	void place(const CellImage &image) const;
	void settle_placements();
	// A mark drawn as a character (CellPaintEngine::mark_glyph()), which
	// settle_placements() stands a cell off a word it touches.
	void marked(const QPoint &cell) const { marks_.append(cell); }
	// These cells have been given the terminal's own ground, which looks like
	// nothing drawn and is a panel: what is under it is covered.
	void cleared(const QRect &cells) const;
	// And a ground about to be shaded, faintly: what is under it stays.
	void shaded(int x, int y, const Color &to) const;
	// A separator's line, drawn in these cells: gone if words join it.
	void ruled(const QRect &cells) const;
	// One edge of a table in a document, one cell wide or tall, drawn once
	// the words are there: a row that has words keeps them and its uprights.
	void table_line(const QRect &cells, bool flat, const Color &ink) const;
	// One edge of a style sheet's border, and the cells it was written in: the
	// whole box goes if words join it. And a box the style draws in the same
	// cells, which are that box's from then on.
	struct Edge {
		struct Inked { QPoint at; Cell was, now; };
		QPointer<const QWidget> of;
		QPoint zero;                            // the widget's own, px
		QRect cells;
		bool across = false;
		bool corner = false;                    // a round one, between two
		bool met = false;                       // words were there before it
		QVector<Inked> inked;
	};
	void edged(const Edge &edge) const { edges_.append(edge); }
	void framed(const QRect &cells) const;
	// The cell a caret standing at this rectangle, in the device's pixels, has
	// in the text the last window drew, by the run it stands in or after;
	// nothing where its line has none.
	std::optional<QPoint> caret_cell(const QRectF &caret) const;

private:
	struct Under {
		int index = 0;                          // in `placements`
		QRect cells;
		QVector<Cell> was;
		QRegion cleared;                        // since, by somebody's ground
	};
	mutable QVector<Under> under_;
	mutable QVector<QPoint> marks_;
	mutable QVector<QRect> rules_;
	mutable QVector<Edge> edges_;
	void settle_rules();
	struct TableLine { QRect cells; bool flat; Color ink; };
	mutable QVector<TableLine> table_lines_;
	void settle_table_lines();
	void settle_edges();
	CellBuffer &buf_;
	CellPaintEngine *eng_;
	CellPaintDevice *outer_;                    // restored on destruction
};

class CellPaintEngine : public QPaintEngine {
public:
	// AllFeatures stops QPainter emulating text as paths (section 16, F-census).
	CellPaintEngine() : QPaintEngine(QPaintEngine::AllFeatures) {}

	bool begin(QPaintDevice *) override;
	bool end() override;
	Type type() const override { return QPaintEngine::User; }
	void updateState(const QPaintEngineState &) override;

	void drawTextItem(const QPointF &, const QTextItem &) override;
	void drawRects(const QRectF *, int) override;
	void drawRects(const QRect *, int) override;        // integer overloads matter
	void drawLines(const QLineF *, int) override;
	void drawLines(const QLine *, int) override;
	void drawPoints(const QPointF *, int) override;
	void drawPoints(const QPoint *, int) override;
	void drawPath(const QPainterPath &) override;
	void drawPixmap(const QRectF &, const QPixmap &, const QRectF &) override;
	void drawImage(const QRectF &, const QImage &, const QRectF &,
	               Qt::ImageConversionFlags) override;
	void drawPolygon(const QPointF *, int, PolygonDrawMode) override;
	// Overridden because QPaintEngine's own implementation calls
	// drawPixmap() once per TILE, and a partial tile at the far edge is a
	// strip whose edges round into a cell row it does not touch. See
	// cell_paint.cpp.
	void drawTiledPixmap(const QRectF &, const QPixmap &,
	                     const QPointF &) override;

	CellPaintDevice *device() const { return dev_; }

	// WHILE THIS IS SET, THE ENGINE RECORDS INSTEAD OF DRAWING: every filled
	// polygon's bounding rectangle is appended and nothing reaches the
	// cells. It exists for QLCDNumber, whose digits are seven-segment
	// polygons and whose displayed string has no accessor -- reading the
	// segments back is the only exact answer, and cell_paint.cpp's
	// draw_lcd() says why at length.
	//
	// Set around ONE widget's paint event and cleared immediately after, by
	// the filter that delivered it.
	void set_segment_sink(QVector<QRectF> *sink) { segment_sink_ = sink; }

	// WHILE THIS IS SET A FILLED RECTANGLE IS A MEASURE, and ends at an
	// eighth of a cell: set round one PixelSurface's paint event where there
	// are no pictures. Anywhere else a fill is mostly the panel under some
	// widget, which lying off the grid would grow a fringe.
	void set_fine_fills(bool fine) { fine_fills_ = fine; bars_lie_ = false; }

private:
	QVector<QRectF> *segment_sink_ = nullptr;
	bool fine_fills_ = false;
	bool bars_lie_ = false;                     // the last plain one did
	bool bare_only_ = false;                    // a stroke keeps off mixed grounds
	void outline_left_out(const QPolygonF &device_px,
	                      const std::optional<QRect> &clip);
	bool stamp_dots(const QRectF &device_px, const QImage &image,
	                const std::optional<QRect> &clip);
	// A round or square shape smaller than a cell, as a character.
	enum class Mark { Dot, Ring, Square };
	bool mark_glyph(const QRectF &logical, Mark kind,
	                const std::optional<QRect> &clip);
	void fill_bar(const QRectF &device_px, const Cell &body,
	              const std::optional<QRect> &clip);

	QRect to_cells(const QRectF &) const;
	// The painter's clip in cells, invalid when there is none. design.md
	// section 5.4 declares updateState() as `pen/brush/font/clip -> Attrs`;
	// clip was the one of those four that was not implemented.
	// `painters` false leaves the painter's own clip out and keeps the
	// system clip, which is the widget's bounds: drawTextItem() asks for
	// that for a label in a plot.
	std::optional<QRect> clip_cells(bool painters = true, bool nearest = false) const;
	bool is_thin(const QRectF &) const;
	void fill_rectf(const QRectF &, bool outline_only = false);
	void box(const QRect &cells, const std::optional<QRect> &clip = std::nullopt);
	void line(const QLineF &);
	void pen_line(const QLineF &);   // line(), which may be a border's
	std::optional<CellPaintDevice::Edge> begin_edge(const QRectF &device_px,
	                                                bool corner = false) const;
	void end_edge(std::optional<CellPaintDevice::Edge> &) const;
	void rect(const QRectF &);       // fill_rectf(), or a polygon where turned

	// What a brush fill puts in one cell. `erase` says the brush resolved to
	// a SURFACE the theme has left at the terminal's own background, which is
	// a cell to clear rather than a cell to colour -- the caller decides
	// whether the shape is big enough to stand for a surface, because that
	// test is about the shape and not about the colour.
	//
	// It exists so that fill_rectf() and fill_polygon() cannot disagree.
	// cell_paint.cpp already records three places giving three answers to the
	// palette-role question and only two of them being corrected; a fourth
	// copy is how that happens again.
	struct FillCell { Cell cell; bool erase = false; };
	//
	// `ink` is the caller saying this shape is a drawn thing rather than a
	// ground or a swatch. Such a shape in the text colour is filled with the
	// terminal's own.
	FillCell brush_cell(bool ink = false) const;
	// Does a rectangle in pixels reach across everything being painted, one
	// way or the other? Such a fill is a ground -- a letterbox, a stripe.
	bool spans_widget(const QRectF &m) const;
	// The colour a PEN writes, with the painter's opacity applied and a
	// gradient pen resolved the way a gradient brush is. Four drawing paths
	// need it, and each of them read pen_.color() directly before -- which
	// is how Qt::transparent came to be drawn as an opaque BLACK rule and
	// as opaque BLACK text.
	QColor pen_ink() const;

	// Channel B geometry (section 5.4). Every one of these takes points that
	// are already in DEVICE pixels with the compositor's origin added, so the
	// transform is applied once by the caller rather than once per helper.
	void stroke_segment(const QPointF &a, const QPointF &b,
	                    const std::optional<QRect> &clip);
	void stroke_dots(const QPointF &a, const QPointF &b,
	                 const std::optional<QRect> &clip);
	void stroke_polyline(const QPolygonF &device_px, bool close,
	                     const std::optional<QRect> &clip);
	// A PEN STYLE ON A CELL GRID, by skipping cells. project.md 8.697 for
	// why skipping rather than Unicode's dashed box-drawing family, and
	// 8.700 for where the phase lives: it resets per STROKE OPERATION and
	// carries across a polyline's segments, so the three callers of the
	// stroke road begin it and stroke_segment() only advances it.
	//
	// `cells` is how many cells the whole stroke will visit, which decides
	// whether it is long enough to dash at all -- asked of the stroke and
	// not of a segment, because a curve is made of segments each shorter
	// than any pattern and dashing them individually would leave every one
	// of them "on".
	void dash_begin(double cells);
	bool dash_step();
	// Cells of pattern consumed so far, and the pattern this stroke is
	// using. An empty pattern means solid, which is what a short stroke and
	// Qt::SolidLine both reduce to, so the step function has one test.
	double dash_at_ = 0.0;
	// The cell the dots of a stroke are in, and whether its dash is inked.
	QPoint dash_cell_{-1, -1};
	bool dash_on_ = true;
	QVarLengthArray<int, 6> dash_pattern_;
	// Both of the above. `source` names what `part` was cut from, 0 where
	// nothing does; `pixels` makes the part, where it is not kept.
	void picture(const QRectF &r, qint64 source, const QRect &part,
	             const std::function<QPixmap()> &pixels);
	double pen_width() const;                   // in the device's pixels
	void fill_polygon(const QPolygonF &device_px, bool winding,
	                  const std::optional<QRect> &clip);

	CellPaintDevice *dev_ = nullptr;
	QPen pen_; QBrush brush_; QFont font_; QTransform xf_;
	// QPainter::setOpacity(), which multiplies a brush's own alpha. Tracked
	// because it was NOT: a half-opaque fill drew fully opaque, which is the
	// same defect as discarding a colour's alpha byte arriving by a second
	// route. Folded into the alpha the fill blends with, rather than into the
	// colour, so palette-role matching still sees the brush's own colour.
	qreal opacity_ = 1.0;
	// THE COMPOSITION MODE, AND ONLY ONE OF ITS VALUES MATTERS HERE.
	// CompositionMode_Clear means erase, which this engine can express
	// exactly -- a cell written as Cell{} is the terminal's own ground. The
	// rest describe blends a cell has no channels for. Tracked because it
	// was not: an application punching a hole got the hole FILLED, which is
	// the opposite of what it asked. 8.660.
	QPainter::CompositionMode comp_ = QPainter::CompositionMode_SourceOver;
	// Where the last text item on this row ended, in CELLS. Qt positions each
	// run by the FONT's advances, and a run of wide clusters is narrower in
	// pixels than it is in cells -- so the run after it starts on top of its
	// tail. See drawTextItem() for the measurement.
	int last_row_ = -1, last_end_col_ = 0;
	qreal last_x_ = 0;
	// The baseline the last run was drawn on, so a run that shares it
	// shares its row however different the two fonts are. See
	// drawTextItem() for the two cases that measured it.
	qreal last_baseline_ = 0;
	// And WHOSE run it was. One QPainter pass draws a whole window --
	// QWidget::render() with DrawChildren -- so without this the rule above
	// joined two runs belonging to two different widgets, and the second was
	// pushed out of its own geometry. The system clip is the widget
	// boundary: rendering a window sets it on every child, which
	// clip_cells() already relies on.
	std::optional<QRect> last_clip_;
	// THE RUNS OF THE LINE BEING DRAWN, kept because one holding right-to-
	// left text cannot be placed a run at a time: Qt hands its runs over out
	// of visual order, and shapes Arabic from a proportional font, so a run
	// is as wide as its cells only by luck. lay_line() takes them up and
	// puts them down again together. `under` is what the run covered.
	struct TextRun {
		qreal x = 0, end = 0;                   // device pixels
		bool  rtl = false;
		QString text;                           // in visual order
		Color color;
		int   alpha = 255;
		Attrs attrs;
		int   at = 0;                           // the column asked for
		int   col = 0, cells = 0;               // as written, clip applied
		int   under_at = 0;
		QVector<Cell> under;
		int   band = -1;                        // in text_bands_
	};
	QVector<TextRun> line_;
	// Where the last caret was drawn, in device pixels: beside right-to-left
	// text Qt hangs a tick on it that says which way typing goes.
	QPointF caret_{-1, -1};
	void place_run(TextRun &run, int col, int row,
	               const std::optional<QRect> &clip);
	void lay_line(int row, const std::optional<QRect> &clip);
	// The underline bands of every run in this pass that carried
	// Attr::Underline, in device pixels, so line() can tell Qt's own
	// underline decoration from a rule the application drew.
	//
	// A LIST rather than the last one, and that took a failing check to
	// learn: Qt draws all the text items first and their decorations
	// afterwards, so with two runs the underline arrives after a later run
	// has already replaced the remembered band. Cleared when the pass
	// resets, beside last_row_.
	QVector<QRectF> underline_bands_;

	// Every text run's band, with the cells it was drawn in. The list above
	// is the SUPPRESSION half -- a decoration under a run that already
	// carries Attr::Underline is dropped -- and this is the other half: a
	// decoration under a run that does NOT carry it becomes the attribute
	// instead of a rule on the next row.
	//
	// It exists because Qt spells a rich-text underline two ways.
	// QTextCharFormat::setFontUnderline() sets QFont::underline() and the
	// text item carries it; setUnderlineStyle() does not touch the font at
	// all, so the run arrives plain and only the decoration says anything.
	// Measured through a QTextEdit: a DotLine drew a rule of box-drawing
	// glyphs on the row BELOW the word, and a WaveUnderline -- the squiggle
	// every editor uses for a misspelling -- drew nothing whatever.
	struct TextBand {
		QRectF band;                 // where the decoration will land
		int row = 0, col0 = 0, col1 = -1;   // the cells the run occupies
	};
	QVector<TextBand> text_bands_;
	friend class CellPaintDevice;
	bool fold_into_underline(const QPointF &a, const QPointF &b);
};

// QPainter::drawGlyphRun() as text, where `painter` draws into cells; false,
// having drawn nothing, where it does not. qtty/qpainter_drawglyphrun.h makes
// Qt's own call this.
bool draw_glyph_run(QPainter &painter, const QPointF &position, const QGlyphRun &run);

} // namespace Qtty

// Declared so an application can use qobject_cast, which is what design.md
// section 5.3 reaches for. qtty itself dispatches with dynamic_cast, and that
// is not an oversight: qobject_cast across an interface needs Q_INTERFACES on
// the widget and therefore moc, while dynamic_cast needs neither and works on
// a widget that merely inherits the class. IGraphicsOutput is already
// dispatched exactly this way. Accepting both costs one macro and turns away
// nobody.
Q_DECLARE_INTERFACE(Qtty::ICellPainted, "org.qtty.ICellPainted/1.0")
