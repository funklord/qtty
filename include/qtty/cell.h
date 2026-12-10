// qtty/cell.h -- L2 cell model (section 5.2): grapheme clusters, wide cells,
// colours/attrs, region diff, and frame-attached image placements (section 5.7).
#pragma once
#include <QString>
#include <QVector>
#include <QRect>
#include <QRegion>
#include <QPixmap>
#include "color.h"

namespace Qtty {

struct Cell {
	QString ch = QStringLiteral(" ");   // ONE grapheme cluster, not one QChar
	Color fg, bg;
	Attrs attrs;
	quint8 width = 1;                   // 1, 2 (wide), or 0 (continuation cell)

	bool operator==(const Cell &o) const {
		return ch == o.ch && fg == o.fg && bg == o.bg && attrs == o.attrs && width == o.width;
	}
	bool operator!=(const Cell &o) const { return !(*this == o); }
};

// section 5.7 cell-anchored placement: a pixel image riding the cell grid.
struct CellImage {
	// QPixmap::cacheKey() -> upload-once identity. Qt returns qint64 and
	// this is unsigned because the value is an opaque handle rather than a
	// number: it is compared and used as a map key, never ordered or
	// arithmetic. The conversion is written out at every call site so it
	// reads as intended rather than as a narrowing the compiler noticed.
	quint64 key = 0;
	QRect   cell_rect;       // anchor + span, in cells
	QPixmap pixmap;
	// Stacking among placements (design.md section 5.7, which specifies this
	// field and does not mention `pixmap` -- the struct had diverged from the
	// document in both directions, and this is the half that was dropped).
	// Higher is nearer the viewer; equal z keeps the order the painter
	// produced them in, which is what makes the default of 0 mean "say
	// nothing about stacking" rather than "sit at the bottom".
	//
	// AFTER `pixmap`, and so is everything added since. Both producers in
	// cell_paint.cpp build a placement by aggregate initialisation naming
	// three members, so a field inserted before `pixmap` would either refuse
	// to compile or -- had the types happened to line up -- silently take
	// the pixmap's slot. design.md lists z before a pixmap it does not have;
	// the order here is the tree's, and the difference costs nothing because
	// nothing reads these by position.
	//
	// This said "LAST in the struct deliberately" until `clip` was added
	// after it, which is the same safe place for the same reason. The rule
	// was never about z being last; it is about nothing going before the
	// three a producer names.
	int     z = 0;

	// Which cells of this placement may actually be drawn, or a null
	// rectangle for no restriction. 8.502.
	//
	// It exists because a placement's only bound was the GRID. A pixel
	// surface inside a scroll area is clipped by its ancestors, and nothing
	// on the wire said so: a surface 9 rows tall in a viewport 3 rows tall
	// was placed over nine rows, across the label below the scroll area.
	// 8.501 fixed that by cropping the IMAGE at harvest time, which was
	// correct and cost the upload-once property -- the pixels then changed
	// whenever the clip did, so scrolling a half-visible surface re-uploaded
	// it instead of re-placing a stored image with a new source rectangle.
	//
	// So the clip travels instead of being applied. The image and cell_rect
	// stay whole, which is what keeps `key` a property of the PICTURE, and
	// each tier narrows what it draws: crop_placement() intersects it for
	// the kitty and sixel tiers, and the placeholder and half-block tiers
	// skip a cell outside it.
	//
	// `clip` is read only when `has_clip` is set, which is why the two
	// travel together everywhere below.
	//
	// A FLAG OF ITS OWN rather than QRect::isNull(), for the reason
	// CellBuffer's set_clip() gives thirty lines below -- and that reason
	// was reached by sabotage there, so it is not a style preference. A
	// zero-sized rectangle answers isNull() true, so "draw none of this"
	// cannot be spelled as a 0x0 clip: measured, QRect(0,0,0,0) and
	// QRect(5,5,0,0) are both null, position being no part of the test. Read
	// as "no clip", a surface with no room at all would draw in full -- the
	// exact case CellBuffer's own sabotage set QRect(0,0,0,0) for and
	// watched the suite pass.
	//
	// `has_clip` false is the quiet default, so an application appending its
	// own placement writes the three fields it knows about and gets no
	// restriction by saying nothing.
	bool    has_clip = false;
	QRect   clip;

	// The size the picture was DRAWN at, in the grid's pixels, where the
	// painter was told one: the target rectangle of a drawPixmap(). Unset
	// means the pixmap's own size. The two differ whenever an application
	// supplies another resolution than the grid's -- a plot rendered at the
	// terminal's, which Capabilities::cell_px makes possible, a picture
	// shown smaller than it is, a device pixel ratio of 2 -- and a tier
	// that scaled the pixmap by the ratio of the two cells scaled such a
	// one twice, to nine tenths of its cells on a 9x18 terminal.
	QSize   drawn;
	QSize drawn_px() const { return drawn.isValid() ? drawn : pixmap.size(); }

	// The identity this placement is actually known by, which is `key`
	// unless nobody set one.
	//
	// 0 IS NOT A KEY AND MUST NOT BE USED AS ONE. The comment on `key` above
	// says it is the pixmap's cacheKey, and the comment on `has_clip` below
	// says an application appending its own placement "writes the three
	// fields it knows about" -- so a `key` of 0 is not an application saying
	// "identity zero", it is an application that has not said. A real
	// cacheKey is never 0 for a pixmap that holds anything, so the two cases
	// cannot be confused, and deriving it here is carrying out what `key` is
	// documented to be rather than inventing a rule.
	//
	// IT WAS MEASURED COSTING A PICTURE. Two images of one size appended
	// with `key` left alone went out as ONE kitty transmission: equal keys
	// make equal ImageEncodeKeys, wire_id_for() handed back the id it
	// already held with minted = false, nothing was re-uploaded, and the
	// second placement drew the first one's pixels for as long as both were
	// on screen. That is 8.616's failure reached through the front door --
	// there a weak hash collided by accident, here the default collides
	// every time.
	//
	// And the same zero defeats the comparison below, which is the worse
	// half because it is silent earlier: Compositor decides whether a frame
	// is worth sending with `frame.images != prev_->images`, so a frame in
	// which only the PICTURE changed compares equal to its predecessor and
	// is never presented at all.
	quint64 identity() const {
		return key != 0 ? key : quint64(pixmap.cacheKey());
	}

	// The pixmap is deliberately NOT compared, and this is not an omission:
	// `key` is its cacheKey, so two placements have equal keys exactly when
	// they carry the same pixels. Comparing the key IS comparing the image,
	// at the cost of a quint64 rather than of a per-frame pixel walk.
	// COMPARED THROUGH identity(), so that the sentence above is true of a
	// placement an application built as well as of one harvest() produced.
	//
	// `z` IS compared, and omitting it is the trap this field walks into.
	// The frame loop decides whether a frame is worth sending with
	// `frame.images != prev_->images` (compositor.cpp), so a frame in which
	// only a z changed -- two pictures swapping which is on top, nothing else
	// moving -- would compare EQUAL to its predecessor, the cells under them
	// diff to nothing, and the reorder would never be presented. The stacking
	// would then be right in the buffer and wrong on the screen with both
	// halves innocent: the compositor composites what it was given, and
	// present() is correct about not writing a frame nobody handed it. That
	// is the same shape as comparing placements by COUNT, which this gate was
	// already fixed once for, arriving by a second route -- and one line here
	// is the whole of what closes it.
	// `has_clip` AND `clip` ARE COMPARED, for the reason the paragraph above
	// gives about z
	// and by the same route: Compositor decides whether a frame is worth
	// sending with `frame.images != prev_->images`, so a frame in which only
	// a clip changed -- a half-visible surface scrolled by one row, the
	// picture and its rectangle identical -- would compare EQUAL to its
	// predecessor and never be presented. The surface would then show the
	// wrong slice of itself until something else dirtied the frame.
	bool operator==(const CellImage &o) const {
		return identity() == o.identity() && cell_rect == o.cell_rect
		    && z == o.z && drawn_px() == o.drawn_px()
		    && has_clip == o.has_clip && (!has_clip || clip == o.clip);
	}
	bool operator!=(const CellImage &o) const { return !(*this == o); }
};

// Display width of one grapheme cluster: 2 for East Asian wide/fullwidth and
// emoji presentation, else 1. The table is deliberately simple; terminals
// disagree at the margins, and `Capabilities::unicode_wide` lets a backend
// override it (design.md section 5.2).
int cluster_width(QStringView cluster);

// Whether the terminal advances TWO columns for a wide cluster. This is what
// `Capabilities::unicode_wide` means, and until it was wired the field was a
// promise the header made and nothing kept: a backend could report `false`
// and every width in the tree carried on saying 2.
//
// It matters because the two ends have to agree. If qtty reserves two cells
// and the terminal advances one, everything to the right of that cluster
// sits one column left of where qtty believes it is -- for the rest of the
// line, and for every line after it that the diff decides is unchanged. The
// failure is not a wrong glyph; it is a screen that slides.
//
// So `false` makes every cluster one cell wide. That is the only thing a
// bool CAN say: the alternative reading of design.md's "override the table"
// is a backend supplying its own width function, which needs more than a
// flag and is not what the flag was declared as.
//
// Process-wide, and set from the backend's own answer by `FrameScheduler`,
// which is where qtty has a backend in hand. `set_terminal_palette()` is the
// same shape for the same reason -- a fact about the terminal that a hot
// path must read without a virtual call. An application driving its own
// frame loop through `render_once()` has no backend in the picture and calls
// this itself, the way it already presents its own frames.
void set_wide_clusters(bool honoured);
bool wide_clusters();

// Split text into grapheme clusters (QTextBoundaryFinder::Grapheme).
QVector<QString> to_clusters(const QString &text);

// How many CELLS a string occupies. A combining sequence is one grapheme
// cluster and a wide one occupies two (section 5.2), so counting QChars puts
// a CJK label one cell past the column it was given.
//
// PUBLIC because an application needs it. Anything that fits its own text to
// the terminal -- a status line, a set of key hints, a column of its own
// drawing -- is asking this library's question and was left to answer it
// twice: `make install` copies this directory only, so the shipped example
// summed the clusters itself from cluster_width() and to_clusters(). That is
// the parallel copy this library has already paid for once, in the comment
// over elide_to_cells() in core/cell_buffer.cpp, and asking every application
// to make the same one was the wrong side of the trade.
int text_cells(const QString &s);

// Shorten `s` to fit `cells` columns, counting clusters and their display
// width rather than QChar units, and reserving a cell for the marker.
//
// `mode` is Qt's and means what Qt means by it, including ElideNone, which
// truncates with no marker at all -- the caller has said not to elide, and an
// ellipsis is an elision. A budget of zero or less yields an empty string.
//
// Never chops a QChar: that splits a surrogate pair and breaks a grapheme,
// which gives an invalid string rather than a short one.
QString elide_to_cells(const QString &s, int cells,
                       Qt::TextElideMode mode = Qt::ElideRight);

class CellBuffer {
public:
	// THE DECLARED SIZE AND THE STORAGE ARE THE SAME NUMBER, which they
	// were not: `d_(cols * rows)` sized the storage from the raw product
	// while `c_` and `r_` kept whatever was asked for, and at() bounds-checks
	// against c_ and r_. So a product that did not match left writable()
	// saying yes about cells that did not exist. Measured 2026-10-21:
	//
	//     CellBuffer(65536, 65536)  product is 0 as int, so the storage was
	//                               EMPTY while cols() said 65536 and
	//                               writable(0,0) said true -- at(0,0) then
	//                               read and wrote past the end
	//     CellBuffer(-4, 2)         a container built from -8
	//     CellBuffer(-4, -2)        two negatives multiply to a POSITIVE, so
	//                               it allocated 8 cells and reported -4
	//                               columns, and cols() * rows() handed a
	//                               caller 8 for a buffer with no columns
	//
	// Qt's own asserts catch the first two in a debug build and are compiled
	// out of a release one, which is how this library ships -- so there it
	// was an unchecked read and write.
	//
	// Clamped to non-negative and multiplied as a qsizetype. A negative
	// becomes no cells, which is what the rest of this library already does
	// with a degenerate size; an enormous product now fails as an allocation
	// rather than silently, which is a defined failure instead of an
	// undefined one. c_ and r_ are declared before d_, so they are the
	// clamped values by the time it is sized.
	CellBuffer(int cols, int rows)
	    : c_(qMax(0, cols)), r_(qMax(0, rows)),
	      d_(qsizetype(c_) * qsizetype(r_)) {}
	int cols() const { return c_; }
	int rows() const { return r_; }

	Cell &at(int x, int y) {
		static Cell junk;
		if (x < 0 || y < 0 || x >= c_ || y >= r_) { junk = Cell{}; return junk; }
		return d_[y * c_ + x];
	}
	const Cell &at(int x, int y) const { return const_cast<CellBuffer *>(this)->at(x, y); }

	// A write outside this rectangle is dropped; a null rectangle means no
	// clip. READS are never clipped -- at() is the raw accessor and the
	// snapshot, diff and test paths all go through it.
	//
	// It exists because Channel A had no bound at all. Measured across twelve
	// widget kinds at six sizes each: a QPushButton one cell wide wrote
	// "<OK>" and put three cells of it in the widget beside it; a QGroupBox
	// one row tall spent twelve cells outside itself; a QTabBar's tabs were
	// drawn at their own widths regardless of the bar's. Section 7.7 had one
	// instance of this recorded as a fault of its own -- it is one fault,
	// twelve times, and the fix is a bound rather than twelve corrections.
	// "Is there a clip" is a flag of its own rather than QRect::isNull(),
	// which a zero-sized rectangle also answers true to. A widget resized to
	// nothing produces exactly that rectangle, and reading it as "no clip"
	// would let the one case with no room at all draw without a bound --
	// found by a sabotage that set QRect(0, 0, 0, 0) expecting everything to
	// vanish and watched the suite pass.
	void set_clip(const QRect &r) { clip_ = r; has_clip_ = true; }
	void clear_clip() { has_clip_ = false; clip_ = QRect(); }
	QRect clip() const { return clip_; }
	bool has_clip() const { return has_clip_; }
	bool writable(int x, int y) const {
		return x >= 0 && y >= 0 && x < c_ && y < r_
		    && (!has_clip_ || clip_.contains(QPoint(x, y)));
	}

	void fill(const QRect &r, const Cell &v);

	// Write one grapheme cluster at (x,y), handling wide-cell continuation:
	// a width-2 cluster claims (x,y) and marks (x+1,y) as continuation; any
	// write over half of a wide pair clears the partner first (section 5.2 -- the
	// classic corruption source, unit-tested).
	void put_cluster(int x, int y, const QString &cluster,
	                Color fg = {}, Color bg = {}, Attrs attrs = {});

	// Write one cluster at (x,y), keeping the colours and attributes the cell
	// already has. The same operation as put_cluster() without the colours,
	// and it shares the partner clearing: `at(x, y).ch = g` does not, which
	// is how five box-drawing sites in this library came to write a glyph
	// into a continuation cell -- where to_text() and the wire both skip it,
	// so the border had a hole in it -- or over a lead, which then claimed
	// two columns for a one-column glyph.
	void set_glyph(int x, int y, const QString &cluster);

	// Write a string of clusters starting at (x,y); returns cells consumed.
	//
	// RIGHT-TO-LEFT TEXT IS WRITTEN IN VISUAL ORDER, Arabic letters in their
	// joined forms, because the terminal is asked not to reorder anything
	// itself. `direction` is the paragraph's, which decides the order of a
	// string mixing scripts; Auto takes it from the first letter that has
	// one. Text with no right-to-left character in it is unaffected.
	int text(int x, int y, const QString &s,
	         Color fg = {}, Color bg = {}, Attrs attrs = {},
	         Qt::LayoutDirection direction = Qt::LayoutDirectionAuto);

	// Damage vs a previous frame, as a cell-space region.
	QRegion diff(const CellBuffer &prev) const;
	int diff_cells(const CellBuffer &prev) const;

	QString to_text() const;             // glyphs only, one row per line

	// The full section 9 snapshot: the glyph plane, then an attribute plane
	// and a colour plane over the same grid, then a legend naming what each
	// colour letter stands for.
	//
	// to_text() alone was what the fixtures recorded, and it drops everything
	// except the character -- so the reverse video, bold and dim that most of
	// the Channel A work produces could not be snapshotted at all. A fixture
	// that cannot see a selection is one that goes green when a selection
	// stops being drawn.
	//
	// The planes line up with the glyph plane COLUMN for column, so a column
	// can be read straight down across all three. That needs the attribute
	// and colour planes to carry one character per CELL while the glyph plane
	// carries one per CLUSTER: a wide cluster is one glyph occupying two
	// columns, so its continuation cell contributes no glyph and does
	// contribute an attribute and a colour. Skipping it in all three left the
	// planes a character short under every wide cluster.
	QString to_snapshot() const;

	// Frame payload: placements collected for this frame (section 5.7). Travels with
	// the buffer through present().
	QVector<CellImage> images;

private:
	void clear_wide_partner(int x, int y);
	int c_, r_;
	QRect clip_;
	bool has_clip_ = false;
	QVector<Cell> d_;
};

} // namespace Qtty
