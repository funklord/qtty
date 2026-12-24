// src/render/cell_paint.cpp -- CellPaintDevice / CellPaintEngine (section 5.4).
#include "qtty/paint.h"
#include "film.h"
#include <utility>
#include <QtMath>
#include <QLoggingCategory>
#include "qtty/application.h"
#include "qtty/raster_widget.h"
#include "root_paint.h"
#include "placement_cut.h"
#include <QPointer>
#include <algorithm>
#include <cmath>
#include <limits>
#include <QVarLengthArray>
#include "content_hash.h"
#include "../standard_icons.h"
#include <QCache>
#include <QTextBoundaryFinder>
#include <QCoreApplication>
#include <QEvent>
#include <QSet>
#include <QWidget>
#include "../type_name.h"
#include "qtty/grid.h"
#include "qtty/theme.h"
#include "../cell_geometry.h"
#include "../core/bidi.h"
#include "../core/terminal_font.h"
#include <QGuiApplication>
#include <QPalette>
#include <QPainterPath>
#include <QFontMetricsF>
#include <QHash>
#include <QLabel>
#include <QAbstractButton>
#include <QAbstractSlider>
#include <QAbstractSpinBox>
#include <QComboBox>
#include <QGroupBox>
#include <QLCDNumber>
#include <QGraphicsView>
#include <QTableView>
#include <QTextEdit>
#include <QTextFrame>
#include <QTextTable>
#include <QToolButton>
#include <QLineEdit>
#include <QAction>
#include <QPaintEngine>
#include <dlfcn.h>

// A widget painted in a way the cell renderer cannot honour.
namespace {
Q_LOGGING_CATEGORY(lc_render, "qtty.render", QtInfoMsg)
Q_LOGGING_CATEGORY(lc_render_trace, "trace.qtty.render", QtInfoMsg)
}

namespace Qtty {

// The device currently being rendered into. Single-threaded by construction:
// rendering happens on the GUI thread and nowhere else (design.md section 5.4),
// which is the same assumption Color::to_xterm256()'s memo already rests on.
//
// Saved and restored rather than merely set and cleared, so that a nested
// render -- a tool rendering into its own buffer while a frame is in flight --
// puts the outer device back instead of leaving null behind it.
static CellPaintDevice *s_active = nullptr;

CellPaintDevice *CellPaintDevice::active() { return s_active; }

CellPaintDevice::CellPaintDevice(CellBuffer &b)
    : buf_(b), eng_(new CellPaintEngine), outer_(s_active) { s_active = this; }

CellPaintDevice::~CellPaintDevice() { s_active = outer_; delete eng_; }

// section 5.3, risk R5: a widget that implements ICellPainted paints itself
// into the buffer, and its ordinary painting is skipped entirely rather than
// being drawn first and overwritten -- Channel B output underneath would show
// wherever the cell painting left a cell alone.
//
// A paint event is the only hook Qt offers for replacing a widget's painting,
// and it says nothing about where the pixels are going. That is what
// CellPaintDevice::active() is for: in a GUI build there is no active cell
// device, the filter stands down, and the widget paints normally. Section
// 10.1's inertness rule made concrete.
// design.md section 8.4's Unsupported tier: "renders a labelled placeholder
// box". It promised one and nothing drew it -- measured, one of them came
// out as 42 glyphs, every one of them its own empty QFrame border, which is
// what any framed widget with no content draws. So an unsupported widget was
// indistinguishable from a bug, which is the one thing a placeholder exists
// to prevent.
//
// By class rather than by behaviour, because 8.4 names the classes and
// because there is nothing to detect at paint time: a widget that draws
// with OpenGL issues no primitive this engine ever sees. The
// walk is up the metaObject chain so an application's own subclass of one of
// these is recognised too, which is how they are actually used.
//
// QQuickView WAS in this list and could never match. It derives from QWindow,
// and both callers hand this a QWidget -- the object being painted, and its
// parentWidget() chain -- so no object reaching here can carry it anywhere in
// its metaObject chain, QWindow and QWidget being disjoint hierarchies.
// QQuickWidget is the reachable form of the same thing and is listed.
//
// The five that remain were checked against the installed Qt headers on
// 2026-11-11 and all exist. QAxWidget has no header on this machine because
// ActiveQt is Windows-only; it is a real QWidget there, so it stays.
static const char *unsupported_class(const QObject *o) {
	static const char *const names[] = {
		"QOpenGLWidget", "QQuickWidget", "QWebEngineView", "QVideoWidget",
		"QAxWidget", "QGLWidget",
	};
	for (const QMetaObject *m = o->metaObject(); m; m = m->superClass())
		for (const char *n : names)
			if (qstrcmp(m->className(), n) == 0) return n;
	return nullptr;
}

// A QOpenGLWidget DRAWS INTO A BUFFER OF ITS OWN, and hands it over on request:
// grabFramebuffer(), public since it has existed. So it can be shown as any
// picture is, where there is a context to draw with: the offscreen platform has
// one while there is an X display, which a terminal on a desktop has and a
// login over ssh has not. There the box stands, as it does in a frame that is
// only composed, so that a snapshot is the same on every machine.
//
// Looked up and not linked: QtOpenGLWidgets is the program's, and one that has
// such a widget has it loaded.
//
// Not a graphics view's viewport, which its view draws into and not itself:
// draw_scene() has that one. And not Qt 5's older QGLWidget, whose own such
// method answers with memory nobody has drawn in here (meshlab). That one is a box and was nothing.
//
// A QQuickWidget gives its picture by the same name, and draws it without
// OpenGL: setup() asks Qt Quick for its software renderer.
static QImage grab_gl(QWidget *w) {
	static const auto grab = reinterpret_cast<QImage (*)(QWidget *)>(
	    dlsym(RTLD_DEFAULT, "_ZN13QOpenGLWidget15grabFramebufferEv"));
	static const auto quick = reinterpret_cast<QImage (*)(const QWidget *)>(
	    dlsym(RTLD_DEFAULT, "_ZNK12QQuickWidget15grabFramebufferEv"));
	if (!is_tui_active()) return QImage();
	if (w->inherits("QQuickWidget")) return quick ? quick(w) : QImage();
	if (!grab) return QImage();
	const auto *const view = qobject_cast<const QGraphicsView *>(w->parentWidget());
	if (view && view->viewport() == w) return QImage();
	return grab(w);
}

// A QVideoWidget's film, which Qt 6 hands to anybody who asks its sink, a
// public object; its frames come whether or not anything shows them. Looked
// up as OpenGL's are, Qt Multimedia being the program's. The widget is asked
// to paint again at every frame, so it is drawn at the rate the film runs.
//
// A QVideoFrame is one shared pointer, and is passed as an object with a
// destructor of its own, so that it is returned as the library returns it.
namespace {
struct VideoFrame {
	void *d = nullptr;
	~VideoFrame() {
		static const auto done = reinterpret_cast<void (*)(VideoFrame *)>(
		    dlsym(RTLD_DEFAULT, "_ZN11QVideoFrameD1Ev"));
		if (done) done(this);
	}
};
} // namespace

static QImage grab_video(QWidget *w) {
	static const auto sink_of = reinterpret_cast<QObject *(*)(const QWidget *)>(
	    dlsym(RTLD_DEFAULT, "_ZNK12QVideoWidget9videoSinkEv"));
	static const auto frame_of = reinterpret_cast<VideoFrame (*)(const QObject *)>(
	    dlsym(RTLD_DEFAULT, "_ZNK10QVideoSink10videoFrameEv"));
	static const auto image_of = reinterpret_cast<QImage (*)(const VideoFrame *)>(
	    dlsym(RTLD_DEFAULT, "_ZNK11QVideoFrame7toImageEv"));
	if (!sink_of || !frame_of || !image_of || !is_tui_active()) return QImage();
	QObject *const sink = sink_of(w);
	if (!sink) return QImage();
	if (!w->property("qtty.film").toBool()) {
		w->setProperty("qtty.film", true);
		if (!QObject::connect(sink, SIGNAL(videoFrameChanged(QVideoFrame)), w,
		                      SLOT(update())))
			qCWarning(lc_render, "a %s's sink has no frame signal by the name"
			          " Qt 6 gives it; its film is shown only when the window"
			          " is drawn for another reason", w->metaObject()->className());
	}
	const VideoFrame frame = frame_of(sink);
	const QImage film = frame.d ? image_of(&frame) : QImage();
	// In its own shape, with black either side, unless the program asked for
	// it to be stretched or cropped: QVideoWidget's aspectRatioMode.
	return film_in_shape(film, w->size(),
	                     Qt::AspectRatioMode(w->property("aspectRatioMode").toInt()));
}

// AT MOST FOUR PIXELS TO ONE OF THE GRID'S, which is more than any terminal
// has. As fine as the film alone, a film of 1920x1080 in a widget one row high
// and 160 columns wide was a picture 91000 pixels long, 390 MB of it, made
// again at every frame.
QImage film_in_shape(const QImage &film, const QSize &widget,
                     Qt::AspectRatioMode mode) {
	if (film.isNull() || mode == Qt::IgnoreAspectRatio || widget.isEmpty())
		return film;
	const double k = qMin(4.0, qMax(double(film.width()) / widget.width(),
	                                double(film.height()) / widget.height()));
	QImage framed(QSize(qMax(1, qRound(widget.width() * k)),
	                    qMax(1, qRound(widget.height() * k))),
	              QImage::Format_RGB32);
	framed.fill(Qt::black);
	const QSize shown = film.size().scaled(framed.size(), mode);
	QPainter p(&framed);
	p.setRenderHint(QPainter::SmoothPixmapTransform);
	p.drawImage(QRect(QPoint((framed.width() - shown.width()) / 2,
	                         (framed.height() - shown.height()) / 2), shown), film);
	return framed;
}

static QImage grab_picture(QWidget *w) {
	return w->inherits("QVideoWidget") ? grab_video(w) : grab_gl(w);
}

std::function<QImage(QWidget *)> gl_picture = grab_picture;

// The box, and the name of what is missing from it. A frame says "something
// belongs here" and the label says what, which together are the difference
// between an unsupported widget and a broken one.
// Written cell by cell rather than through CellBuffer, which honours the
// device clip -- see the label below, which learned that the hard way.
static void put_cell(CellBuffer &buf, int x, int y, const QString &g) {
	if (buf.writable(x, y)) { Cell v; v.ch = g; buf.at(x, y) = v; }
}

// Just the border. Shared with the LCD below, which draws a frame of its own
// because it consumes the paint event that would have drawn Qt's.
static void draw_box(CellBuffer &buf, const QRect &c) {
	for (int x = c.left() + 1; x < c.right(); ++x) {
		put_cell(buf, x, c.top(), QStringLiteral("─"));
		put_cell(buf, x, c.bottom(), QStringLiteral("─"));
	}
	for (int y = c.top() + 1; y < c.bottom(); ++y) {
		put_cell(buf, c.left(), y, QStringLiteral("│"));
		put_cell(buf, c.right(), y, QStringLiteral("│"));
	}
	put_cell(buf, c.left(), c.top(), QStringLiteral("┌"));
	put_cell(buf, c.right(), c.top(), QStringLiteral("┐"));
	put_cell(buf, c.left(), c.bottom(), QStringLiteral("└"));
	put_cell(buf, c.right(), c.bottom(), QStringLiteral("┘"));
}

static void draw_placeholder(CellBuffer &buf, const QRect &c, const QString &what) {
	if (c.width() < 2 || c.height() < 2) {
		// Too small for a box. One shaded cell still says something is
		// here, which is all there is room to say. This used to cite the
		// pixmap substitution as the same answer for the same reason; that
		// rule has moved to the backend and a small image is a placement
		// now, so this is the last site where the shade means "something
		// the library cannot draw" rather than a bar with no length.
		if (buf.writable(c.left(), c.top())) {
			Cell v; v.ch = QStringLiteral("▒");
			buf.at(c.left(), c.top()) = v;
		}
		return;
	}
	const auto put = [&](int x, int y, const QString &g) {
		put_cell(buf, x, y, g);
	};
	draw_box(buf, c);

	// The label, centred, elided to the room between the borders. A name cut
	// without an ellipsis reads as a different class.
	const int room = c.width() - 2;
	if (room <= 0) return;
	const QString label = elide_to_cells(what, room);
	// CENTRED AND WRITTEN IN CELLS. `what` is a Qt class name and so ASCII
	// today, which is why this had no measured consequence -- unlike the
	// window ring's title, which is the application's and lost a corner over
	// the same arithmetic. It is the same class and it is corrected here
	// rather than left as the one instance a later reader has to rediscover.
	const int x0 = c.left() + 1 + qMax(0, (room - text_cells(label)) / 2);
	const int y = c.top() + c.height() / 2;
	// Written cell by cell like the border above, and not through
	// CellBuffer::text(), which honours the device clip -- measured, the box
	// appeared and the label did not, because a clip was in force from
	// whatever was drawing when this ran. The placeholder is not the
	// application's content and is not subject to the application's clip: it
	// is this library saying what it cannot draw.
	int at = x0;
	for (const QString &cl : to_clusters(label)) {
		put(at, y, cl);
		at += cluster_width(cl);
	}
}

// -- A QLCDNumber, READ BACK OFF ITS OWN SEGMENTS.
//
// QLCDNumber draws seven-segment digits as filled polygons and routes none
// of it through QStyle, so GridStyle cannot reach it and Channel B turned
// each segment into a box-drawing glyph. Measured, `display(1234.5)` in a
// 24x6 area came out as four rows of verticals, horizontals and diagonals
// inside the frame -- not a wrong number, but noise that reads as a corrupt
// frame. The drawing is in project.md 8.281, which may carry the glyphs.
//
// THE STRING IS NOT AVAILABLE. QLCDNumber keeps it in `digitStr`, which is
// private and has no accessor; `value()` is a double and is 0 for every
// display() of a string that does not parse -- which is every clock, the
// widget's most common use. Qt's own accessibility interface answers
// QString::number(value()) and is therefore wrong in exactly that case: a
// QLCDNumber showing "12:34:56" tells a screen reader "0". Copying Qt's
// expression would have copied the defect, and measuring is what showed it.
//
// So read what it DRAWS. The paint event is delivered to the widget by hand
// with the engine put into recording mode, so the segments arrive as
// bounding boxes and nothing reaches the cells; they are then grouped back
// into digits. That is exact by construction -- it is the same artifact a
// sighted user is looking at -- and it needs no agreement with Qt about
// formatting, overflow, base or rounding, all of which it gets for free
// because it never asks.
//
// Delivered by hand rather than rendered a second time. `lcd->render()` from
// inside the widget's own paint event takes the region VERBATIM instead of
// defaulting it to the widget's rectangle, so an omitted one returns from
// QWidgetPrivate::render without a word -- measured: no warning, no
// segments, a correctly drawn empty frame. Supplying the region worked and
// printed "QWidget::repaint: Recursive repaint detected" on every frame,
// because Qt has already set WA_WState_InPaintEvent by the time an event
// filter sees a paint. Recording in the engine has neither problem and
// paints the widget once instead of twice.
//
// Validated against nine string displays, where display(s) IS the oracle:
// "0123456789", "ABCDEF", "12:34", "11", "111", "1.5", "-42", "1:11" and
// "18" all decode to themselves. The two numeric cases the decoder cannot
// predict -- display(1234.5) in five digits and an overflowing
// display(99999) in three -- were checked against a pixel rendering read by
// eye, which is a witness the primitive stream is not part of.
// A=1 B=2 C=4 D=8 E=16 F=32 G=64, in the usual seven-segment lettering:
// A across the top, B and C down the right, D across the bottom, E and F
// down the left, G across the middle. Only the characters QLCDNumber can
// draw are here; anything else is a '?' rather than a guess, since a wrong
// digit is worse than a visible one missing.
static QChar lcd_char(int mask) {
	switch (mask) {
	case 63:  return QLatin1Char('0');
	case 6:   return QLatin1Char('1');
	case 91:  return QLatin1Char('2');
	case 79:  return QLatin1Char('3');
	case 102: return QLatin1Char('4');
	case 109: return QLatin1Char('5');
	case 125: return QLatin1Char('6');
	case 7:   return QLatin1Char('7');
	case 127: return QLatin1Char('8');
	case 111: return QLatin1Char('9');
	case 119: return QLatin1Char('A');
	case 124: return QLatin1Char('b');
	case 57:  return QLatin1Char('C');
	case 94:  return QLatin1Char('d');
	case 121: return QLatin1Char('E');
	case 113: return QLatin1Char('F');
	case 64:  return QLatin1Char('-');
	case 99:  return QChar(0x00B0);
	case 0:   return QLatin1Char(' ');
	}
	return QLatin1Char('?');
}

static QString lcd_decode(const QVector<QRectF> &segs) {
	if (segs.isEmpty()) return QString();
	// The segment length, taken over both directions. A bar spans the
	// digit's width and an upright spans half its height, and QLCDNumber
	// makes those the same length -- so the maximum is the segment length
	// whichever segments happen to be lit. Measuring it from the bars alone
	// read zero for "1:11", which has none.
	qreal seg = 0;
	for (const QRectF &r : segs)
		seg = qMax(seg, r.width() > r.height() ? r.width() : r.height());
	if (seg <= 0) return QString();
	// A dot is small and square, a segment long and thin. Separated first,
	// because a decimal point inside a digit's window would otherwise be
	// classified as one of that digit's segments -- measured, "1.5" decoded
	// as "15" until they were.
	QVector<QRectF> bars, dots;
	for (const QRectF &r : segs) {
		if (r.width() <= seg / 2 && r.height() <= seg / 2) dots.append(r);
		else bars.append(r);
	}
	const auto by_left = [](const QRectF &a, const QRectF &b) {
		return a.left() < b.left();
	};
	std::sort(bars.begin(), bars.end(), by_left);
	std::sort(dots.begin(), dots.end(), by_left);
	struct Item { qreal x; QChar ch; };
	QVector<Item> items;
	for (int i = 0; i < bars.size(); ) {
		// One digit's segments all fall inside a window one segment wide,
		// tested on the RIGHT edge: a '1' sits at its cell's right-hand
		// edge, so a left-edge test reaches into the next cell and swallows
		// it. Measured on "11" and "111", which are the adjacency this
		// has to survive.
		const qreal limit = bars[i].left() + seg + 3;
		const qreal gx = bars[i].left();
		QVector<QRectF> g;
		while (i < bars.size() && bars[i].right() <= limit) g.append(bars[i++]);
		if (g.isEmpty()) g.append(bars[i++]);      // never stall
		qreal cx0 = 0, cx1 = 0, y0 = g[0].top(), y1 = g[0].bottom();
		bool have_bar = false;
		for (const QRectF &r : g) {
			y0 = qMin(y0, r.top());
			y1 = qMax(y1, r.bottom());
			if (!have_bar && r.width() > r.height()) {
				cx0 = r.left();
				cx1 = r.right();
				have_bar = true;
			}
		}
		// The cell's horizontal extent comes from a bar, which spans it. A
		// digit with no bar lit is a '1' and nothing else -- and it is also
		// the one case where left and right cannot be told apart, both its
		// uprights sitting at the cell's right edge with no bar to say
		// where that edge is.
		if (!have_bar) { items.append({gx, QLatin1Char('1')}); continue; }
		const qreal ym = (y0 + y1) / 2, xm = (cx0 + cx1) / 2;
		int mask = 0;
		for (const QRectF &r : g) {
			const qreal ry = r.center().y(), rx = r.center().x();
			if (r.width() > r.height()) {
				if (ry < y0 + (y1 - y0) / 3)      mask |= 1;    // A
				else if (ry > y1 - (y1 - y0) / 3) mask |= 8;    // D
				else                              mask |= 64;   // G
			} else {
				const bool up = ry < ym;
				if (rx < xm) mask |= up ? 32 : 16;              // F / E
				else         mask |= up ? 2 : 4;                // B / C
			}
		}
		items.append({gx, lcd_char(mask)});
	}
	for (int i = 0; i < dots.size(); ) {
		const qreal x = dots[i].left();
		int n = 0;
		while (i < dots.size() && dots[i].left() <= x + seg / 2) { ++i; ++n; }
		items.append({x, n >= 2 ? QLatin1Char(':') : QLatin1Char('.')});
	}
	std::sort(items.begin(), items.end(),
	          [](const Item &a, const Item &b) { return a.x < b.x; });
	QString out;
	for (const Item &it : items) out += it.ch;
	return out;
}

// What a cell already holds, for what is drawn over it; below, with line().
static int rule_arms(const CellBuffer &b, int x, int y);
static bool is_dots(const QString &ch);
static int bar_end(const Cell &cell);
static void settle_edge(Cell &cell);
static void fill_quarters(CellBuffer &buf, int x, int y, int mask,
                          const Cell &fill);

// See set_pixel_surfaces() in paint.h.
static bool s_pixel_surfaces = true;

class CellPaintFilter : public QObject {
	friend class RootPrerender;                 // terminal_pixels()
public:
	bool eventFilter(QObject *o, QEvent *e) override {
		if (e->type() != QEvent::Paint) return false;
		CellPaintDevice *dev = CellPaintDevice::active();
		// No frame is being drawn: a GUI build, the program's own render --
		// or Qt filling a backing store nobody sees, which is dropped.
		if (!dev) return UnseenPaint::active();
		QWidget *w = qobject_cast<QWidget *>(o);
		if (!w) return false;
		// dynamic_cast, not qobject_cast: the latter needs Q_INTERFACES on the
		// widget and therefore moc. IGraphicsOutput is dispatched the same way.
		// A pixel surface is harvested rather than drawn: its content is
		// genuinely pixels, and Channel B would snap every primitive in it to
		// the grid. Guarded against its own render() below, which sends
		// another paint event straight back here.
		// Before the two interfaces below, because an unsupported widget
		// that also implemented one of them would be a contradiction -- and
		// because what it draws is exactly what must not reach Channel B.
		if (const char *what = unsupported_class(o)) {
			gl_shown_.remove(w);
			// A graphics view draws its scene into its viewport, with OpenGL
			// where that is one, and draws it as well on any painter it is
			// handed. So it is handed one, and no OpenGL is needed.
			// Qt 5 sends a real one no paint event, and the box stays there.
			if (auto *const view = scene_view(w)) {
				gl_shown_.insert(w);
				return draw_scene(view, w, dev);
			}
			// A web view is a frame around a Qt Quick widget that has the
			// page, and what else is laid on it is the program's own.
			if (qstrcmp(what, "QWebEngineView") == 0) {
				for (QObject *const c : w->children())
					if (c->isWidgetType() && c->inherits("QQuickWidget")
					    && !static_cast<QWidget *>(c)->isWindow()) {
						gl_shown_.insert(w);
						return true;
					}
			}
			if (qstrcmp(what, "QOpenGLWidget") == 0
			    || qstrcmp(what, "QQuickWidget") == 0
			    || qstrcmp(what, "QVideoWidget") == 0) {
				const QImage seen = gl_picture(w);
				if (!seen.isNull()) {
					gl_shown_.insert(w);
					return harvest(w, dev, 0, seen);
				}
			}
			draw_placeholder(dev->buffer(),
			                 cells_of_rect(w->rect(), w, dev->origin),
			                 QString::fromLatin1(what));
			return true;                           // consumed
		}
		// And the whole subtree under one, drawing nothing. The box above is
		// the widget's own paint; its CHILDREN paint separately and would go
		// straight over it -- measured, a QGraphicsView's viewport drew the
		// scene's text items across the placeholder's label, so the box said
		// QGraphicsView and then said "scene text" instead. Its scroll bars
		// would have followed. The ancestor has already said what is here.
		// Not across a window: a menu or a dialog whose PARENT is such a
		// widget is a window of its own, and was that widget's box.
		for (QWidget *p = w; !p->isWindow() && (p = p->parentWidget());)
			if (const char *pw = unsupported_class(p)) {
				// Its picture is there, and what is laid over it is drawn.
				if (gl_shown_.contains(p)) break;
#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
				// Qt 5 puts the framebuffer on the painter itself and sends
				// the widget no paint event, so it is asked from here.
				if (qstrcmp(pw, "QOpenGLWidget") == 0 && !gl_picture(p).isNull())
					break;
#endif
				// Drawn AGAIN, from the ancestor's rectangle, and not merely
				// consumed. Consuming a child's paint does not stop Qt
				// filling that child's BACKGROUND first, and the fill lands
				// inside the box: measured, the border survived and the
				// label did not, because a QGraphicsView's viewport is
				// inset by the frame and its fill cleared exactly the
				// interior. Redrawing on every consumed descendant makes the
				// placeholder the last thing written in its own area, which
				// is the only ordering that does not depend on how many
				// children a widget happens to have.
				draw_placeholder(dev->buffer(),
				                 cells_of_rect(p->rect(), p, dev->origin),
				                 QString::fromLatin1(pw));
				return true;
			}
		if (auto *lcd = qobject_cast<QLCDNumber *>(o)) {
			return draw_lcd(lcd, e, dev);
		}
		// A QLineEdit's CLEAR BUTTON, which said nothing at all. It is a
		// private QToolButton subclass whose paintEvent draws the icon
		// itself with drawPixmap(), so it never reaches QStyle and
		// grid_style.cpp's list of Qt's own furniture -- the dock's close
		// and float buttons, the calendar's month arrows -- could not
		// cover it. What a search field showed instead was the pixmap
		// substitution's shaded block:
		//
		//     [query            <block>]
		//
		// which is a cell of noise where an affordance belongs, and the
		// same library already draws a close mark twice: on a closable
		// tab and on a dock widget's title bar. Clearing a field is that
		// act, so it is that mark.
		//
		// IDENTIFIED BY THE ACTION, not by the widget or its class. The
		// button's objectName is empty and its class is shared with every
		// side widget QLineEdit::addAction() makes, so neither picks out
		// the clear button alone; Qt names the action
		// `_q_qlineeditclearaction`, which is identity read from the
		// object the same way the dock buttons' names are. An
		// application's own side widget keeps the substitution, and keeps
		// its tool tip as its label where the style can reach it.
		if (auto *icon_button = qobject_cast<QToolButton *>(o)) {
			const auto acts = icon_button->actions();
			for (const QAction *a : acts)
				if (a->objectName()
				    == QLatin1String("_q_qlineeditclearaction")) {
					// ONLY WHILE THERE IS SOMETHING TO CLEAR, asked of
					// the field rather than of the button. Qt fades the
					// button out on an empty field and hides it when the
					// ANIMATION finishes, so between those two moments it
					// is a visible widget at zero opacity -- and a
					// terminal has no opacity, so this drew a full mark
					// over an empty field. Measured: clear the text,
					// process events once, and the mark was still there.
					// The field's own emptiness is the condition Qt
					// decides from, and it does not depend on a timer.
					const auto *field =
					    qobject_cast<const QLineEdit *>(icon_button->parentWidget());
					if (field && field->text().isEmpty()) return true;
					const QRect cr = cells_of_rect(icon_button->rect(),
					                               icon_button, dev->origin);
					// Inside the field's closing bracket. Qt places the
					// button in pixels, and on a cell of 16 its two
					// cells are the field's last two.
					const bool rtl = icon_button->layoutDirection()
					                 == Qt::RightToLeft;
					int at = cr.left() + cr.width() / 2;
					if (field && field->hasFrame()) {
						const QRect fr = cells_of_rect(field->rect(), field,
						                               dev->origin);
						at = rtl ? qMax(at, fr.left() + 1)
						         : qMin(at, fr.right() - 1);
					}
					put_cell(dev->buffer(), at, cr.top() + cr.height() / 2,
					         QStringLiteral("✕"));
					return true;               // consumed
				}
		}
		// A raster widget is harvested as pixels on every terminal, and is
		// itself what decides how a terminal with no pictures shows them
		// (raster_widget.h). Its own render() comes back here: paint.
		if (auto *raster = dynamic_cast<RasterWidget *>(o)) {
			if (harvesting_) return false;
			RasterWidget::Paint how;
			how.cells = cells_of_rect(w->rect(), w, dev->origin);
			const QRect vis = visible_rect(w);
			how.visible = vis.isEmpty() ? QRect()
			                            : cells_of_rect(vis, w, dev->origin);
			how.harvest = [&](int max_pixels) { harvest(w, dev, max_pixels); };
			how.render = [&] { return render_plain(w); };
			raster->paint_terminal(dev, how);
			return true;                           // consumed
		}
		// A GRAPHICS VIEW'S SCENE IS PIXELS, and is shown as a PixelSurface
		// is: a picture where the terminal has them, and painted in cells
		// where it has not. The viewport alone, which is where the scene is;
		// the view's frame and its scroll bars are widgets like any others.
		// A scene in an OpenGL viewport is still out of reach.
		//
		// It was a labelled box until pictures were good enough to carry
		// one, and is in design.md 8.4's Generic row since: nine of the
		// sixty-four examples Qt ships showed nothing else.
		const auto *view = qobject_cast<const QGraphicsView *>(w->parentWidget());
		const bool scene = view && view->viewport() == w;
		if (scene && s_pixel_surfaces)
			return harvesting_ ? false : harvest(w, dev);
		// Not delivered from here, as a plot is below: the viewport's own
		// event() paints nothing, the view painting from a filter on it. So
		// what is true of a drawing's fills ends with the next widget.
		static_cast<CellPaintEngine *>(dev->paintEngine())->set_fine_fills(scene);
		if (scene) return false;
		if (auto *plot = s_pixel_surfaces
		        ? nullptr : dynamic_cast<PixelSurface *>(o)) {
			// Delivered here, as draw_lcd() delivers one and for its
			// reasons, so that what is true of a plot's fills ends with it.
			// One that paints its own cells has answered the question.
			if (!dynamic_cast<ICellPainted *>(o)) {
				auto *eng = static_cast<CellPaintEngine *>(dev->paintEngine());
				eng->set_fine_fills(true);
				static_cast<QObject *>(plot)->event(e);
				eng->set_fine_fills(false);
				return true;
			}
		}
		if (auto *surface = s_pixel_surfaces
		        ? dynamic_cast<PixelSurface *>(o) : nullptr) {
			if (harvesting_) return false;         // our own render(): paint
			// BOTH INTERFACES IS A CONTRACT VIOLATION paint.h names and
			// nothing reported. It compiles, the pixel path wins because
			// the surface is tested first, and paint_cells() is never
			// called -- so a widget that answered "my content is cells"
			// gets harvested as an image and the author has no way to
			// learn it. The two interfaces answer opposite questions and a
			// class claiming both has answered neither, which is a thing
			// to say rather than to resolve silently.
			//
			// ONCE PER CLASS, not per occurrence. This runs for every
			// widget of every frame, so a warning per call is one nobody
			// can read and one that would bury GridGuard's.
			//
			// KEYED ON THE DYNAMIC TYPE rather than on the QMetaObject,
			// for the reason dynamic_type_name() gives: a widget with no
			// Q_OBJECT answers metaObject() with a BASE class, so a
			// QMetaObject key would be QWidget's for every such widget
			// and the SECOND offending class in a program would be
			// reported as already told. The first version did exactly
			// that -- which is the same silent miss this warning exists
			// to end, one level up in the diagnostic itself.
			//
			// The extra cast is on the path that then rasterises the
			// widget into an image, so it is not the expensive part of
			// anything.
			if (dynamic_cast<ICellPainted *>(o)) {
				static QSet<QByteArray> told;
				const QByteArray key = dynamic_type_key(o);
				if (!told.contains(key)) {
					told.insert(key);
					qCWarning(lc_render, "qtty: %s implements both PixelSurface"
					         " and ICellPainted; the pixel path wins, so"
					         " paint_cells() is never called",
					         qPrintable(dynamic_type_name(o)));
				}
			}
			return harvest(surface, dev);
		}
		// dynamic_cast, not qobject_cast: the latter needs Q_INTERFACES on the
		// widget and therefore moc. IGraphicsOutput is dispatched the same way.
		auto *painted = dynamic_cast<ICellPainted *>(o);
		if (!painted) return false;

		// BOUNDED BY WHAT IS VISIBLE, which it was not. The rect handed over
		// is the widget's WHOLE rect, deliberately -- an implementation maps
		// its own content from cells.top() and cells.left(), and a rect
		// clipped to the viewport would put row 0 of that content wherever
		// the viewport happened to start. So the information stays and the
		// bound goes on the buffer instead, which is what CellClip and
		// CellBuffer::set_clip exist for and what Channel B has done since
		// the twelve-widget sweep in section 7.7.
		//
		// Measured before this, on a cell-painted widget 20 by 9 cells in a
		// viewport 3 rows tall: it was handed 20x9+0+1 and filled all nine
		// rows, over the label below the scroll area and every cell beside
		// it. The widget had obeyed its contract exactly -- qtty/paint.h and
		// the guide both say to draw inside the rect you are given -- so
		// there was no way for an application to get this right, which is
		// what makes it the library's fault and not a documentation gap.
		const CellClip bound(dev, cells_of_rect(visible_rect(w), w,
		                                        dev->origin));
		painted->paint_cells(dev->buffer(), cells_of_rect(w->rect(), w, dev->origin));
		return true;                               // consumed: no Channel B pass
	}

private:
	static QGraphicsView *scene_view(const QWidget *w) {
		auto *const view = qobject_cast<QGraphicsView *>(w->parentWidget());
		return view && view->viewport() == w ? view : nullptr;
	}

	bool draw_scene(QGraphicsView *view, QWidget *w, CellPaintDevice *dev) {
		if (w->width() <= 0 || w->height() <= 0) return true;
		if (s_pixel_surfaces) {
			const QSize at = terminal_pixels(w->size());
			QImage img(at, QImage::Format_ARGB32_Premultiplied);
			img.fill(Qt::transparent);
			QPainter p(&img);
			p.setRenderHints(view->renderHints());
			view->render(&p, QRectF(QPointF(), QSizeF(at)), w->rect(),
			             Qt::IgnoreAspectRatio);
			p.end();
			return harvest(w, dev, 0, img);
		}
		// A device of its own on the same cells, the window's painter being at
		// work on the other, with the viewport's own bounds for its clip.
		CellPaintDevice cells(dev->buffer());
		cells.origin = dev->origin + w->mapTo(w->window(), QPoint());
		QPainter p(&cells);
		p.setClipRect(visible_rect(w));
		static_cast<CellPaintEngine *>(cells.paintEngine())->set_fine_fills(true);
		view->render(&p, w->rect(), w->rect(), Qt::IgnoreAspectRatio);
		p.end();
		for (const CellImage &image : std::as_const(cells.placements))
			dev->place(image);
		return true;
	}

	bool harvesting_ = false;
	QSet<const QWidget *> gl_shown_;            // as a picture, when last drawn

	// The digits, right-aligned the way the widget lays them out, and the
	// frame drawn here because consuming the paint event takes Qt's with it.
	bool draw_lcd(QLCDNumber *lcd, QEvent *paint, CellPaintDevice *dev) {
		if (lcd->width() <= 0 || lcd->height() <= 0) return true;
		auto *eng = static_cast<CellPaintEngine *>(dev->paintEngine());
		QVector<QRectF> segs;
		eng->set_segment_sink(&segs);
		// Delivered rather than posted, because this is the call
		// QCoreApplication was about to make: the widget's redirection to
		// the shared painter is already in place and ends when this
		// returns. Through QObject, whose event() is public where
		// QWidget's is protected -- and it is the same virtual, so the
		// widget's own paintEvent() still runs. Not through sendEvent(),
		// which would come straight back through this filter.
		static_cast<QObject *>(lcd)->event(paint);
		eng->set_segment_sink(nullptr);

		const QRect c = cells_of_rect(lcd->rect(), lcd, dev->origin);
		if (c.width() < 1 || c.height() < 1) return true;
		QRect inner = c;
		if (lcd->frameShape() != QFrame::NoFrame && c.width() >= 2
		    && c.height() >= 2) {
			draw_box(dev->buffer(), c);
			inner = c.adjusted(1, 1, -1, -1);
		}
		const QString text = lcd_decode(segs);
		if (text.isEmpty() || inner.width() < 1) return true;
		// Right-aligned, because that is where QLCDNumber puts a number
		// shorter than its digit count, and cut from the LEFT when the
		// cells are too few -- losing the most significant digits is
		// visibly wrong, where losing the least significant reads as a
		// different and plausible number.
		// In cells, like the placeholder above. lcd_decode() answers
		// digits, a point, a minus and a colon, so this is ASCII by
		// construction and had no measured consequence either; the same
		// correction for the same reason.
		//
		// NOT elide_to_cells(), which would put a marker in. The comment
		// above chose to lose the most significant digits precisely so
		// that the result reads as wrong rather than as a different
		// plausible number, and an ellipsis in a seven-segment display is
		// a glyph it cannot show. Taken from the right by cluster, which
		// is the same cut in the unit the grid uses.
		QString shown;
		{
			const QVector<QString> cls = to_clusters(text);
			int used = 0;
			for (int i = cls.size() - 1; i >= 0; --i) {
				const int w = cluster_width(cls[i]);
				if (used + w > inner.width()) break;
				shown.prepend(cls[i]);
				used += w;
			}
		}
		int at = inner.right() - text_cells(shown) + 1;
		const int y = inner.top() + inner.height() / 2;
		for (const QString &cl : to_clusters(shown)) {
			put_cell(dev->buffer(), at, y, cl);
			at += cluster_width(cl);
		}
		return true;                               // consumed
	}

	// The widget's size in the terminal's pixels: its cells times the cell
	// the terminal reported. Its own size where none was, or where what was
	// reported is no cell anybody reads -- the answer comes from outside and
	// sizes an allocation, so it is believed within four times the grid's.
	static QSize terminal_pixels(const QSize &grid_px) {
		const QSize cell = capabilities().cell_px;
		const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
		if (!cell.isValid() || cw <= 0 || ch <= 0
		    || cell.width() * 4 < cw || cell.width() > 4 * cw
		    || cell.height() * 4 < ch || cell.height() > 4 * ch)
			return grid_px;
		return QSize(qMax(1, qRound(double(grid_px.width()) * cell.width() / cw)),
		             qMax(1, qRound(double(grid_px.height()) * cell.height() / ch)));
	}

	// The widget painted into an image of its own size, as harvest() paints
	// one and with the same care for the paint attribute.
	QImage render_plain(QWidget *w) {
		const QImage root = prerendered(w, w->size());
		if (!root.isNull()) return root;
		QImage img(w->size().expandedTo(QSize(1, 1)),
		           QImage::Format_ARGB32_Premultiplied);
		img.fill(Qt::transparent);
		harvesting_ = true;
		const bool painting = w->testAttribute(Qt::WA_WState_InPaintEvent);
		if (painting) w->setAttribute(Qt::WA_WState_InPaintEvent, false);
		w->render(&img);
		w->setAttribute(Qt::WA_WState_InPaintEvent, painting);
		harvesting_ = false;
		return img;
	}

	// `max_pixels`, where not 0, caps the picture's area: it is made smaller
	// and the terminal scales it up, which is a slow link's trade
	// (raster_widget.h's QTTY_RASTER_PIXELS).
	// `given`, where there is one, is the picture, and nothing is rendered.
	bool harvest(QWidget *w, CellPaintDevice *dev, int max_pixels = 0,
	             const QImage &given = QImage()) {
		if (w->width() <= 0 || w->height() <= 0) return true;
		// CLIPPED BY ITS ANCESTORS, which no tier below can do for it. The
		// backend crops every placement to the GRID (section 16.3), and that
		// is the only bound a placement had: a surface 9 rows tall in a
		// viewport 3 rows tall was placed at its full height, over the label
		// below the scroll area and over whatever else was in those six rows.
		// Measured, the same way the cell-painted arm above was -- a
		// placement of 20x9+0+1 for a viewport of 20x3+0+1.
		//
		// The clipping information is the widget's ANCESTRY, so the producer
		// is the only thing that holds it. Channel B has `CellClip` and the
		// cell-painted path above now has one; a placement is not a write
		// into the buffer, so it is cropped here instead.
		const QRect vis = visible_rect(w);
		// Defence in depth, and labelled as such: Qt sends no paint event to
		// a widget that is wholly scrolled out, so this is not the reason
		// such a widget makes no placement. What it stops is an empty
		// rectangle reaching QImage::copy() below, which yields a null image
		// and a placement carrying a picture of nothing. A sabotage entry
		// disabling it left the check green, and was withdrawn rather than
		// kept as a guard nothing defends.
		if (vis.isEmpty()) return true;
		// AT THE TERMINAL'S OWN RESOLUTION, where it has said what its cell
		// is. Rendered at the widget's size, which is the grid's pixels, a
		// picture was resampled on the way out to the terminal's cell:
		// bbq-predictor kept a picture path of its own for its graph rather
		// than be a PixelSurface, its own rendering at the terminal's cell
		// being what a surface did not give (8.800). The backend sends a
		// picture drawn at the terminal's size as it came, told so by
		// `drawn`.
		const QSize at = !given.isNull() ? given.size()
		    : capped_size(terminal_pixels(w->size()), max_pixels);
		QImage img = given;
		if (img.isNull()) {
			img = QImage(at, QImage::Format_ARGB32_Premultiplied);
			img.fill(Qt::transparent);
		}
		harvesting_ = true;
		// WA_WState_InPaintEvent is already set: Qt sets it before sending
		// the paint event, so an event filter always sees it set. Left
		// alone, QWidgetPrivate::drawWidget prints "QWidget::repaint:
		// Recursive repaint detected" and carries on -- once per surface
		// per frame, into a deferred message queue nobody asked to fill.
		// Measured on a plotting widget: the pixels were always right and
		// the warning was always there.
		const bool painting = w->testAttribute(Qt::WA_WState_InPaintEvent);
		if (painting) w->setAttribute(Qt::WA_WState_InPaintEvent, false);
		const QImage root = prerendered(w, at);
		if (!given.isNull()) {
			// It is drawn already.
		} else if (!root.isNull()) {
			QPainter copy(&img);
			copy.drawImage(0, 0, root);
		} else if (at == w->size()) {
			w->render(&img);
		} else {
			QPainter scaled(&img);
			scaled.scale(double(at.width()) / w->width(),
			             double(at.height()) / w->height());
			w->render(&scaled, QPoint(), QRegion(),
			          QWidget::DrawWindowBackground | QWidget::DrawChildren);
		}
		// Restored, because the nested render clears the attribute on its
		// own way out and the OUTER paint is still in progress.
		w->setAttribute(Qt::WA_WState_InPaintEvent, painting);
		harvesting_ = false;

		const QRect cells = cells_of_rect(w->rect(), w, dev->origin);
		// THE CLIP TRAVELS WITH THE PLACEMENT; the image and the rectangle
		// stay whole. 8.502, replacing 8.501's crop.
		//
		// 8.501 cropped the image here and shrank the rectangle to match,
		// because nothing on the wire could carry a clip. That was correct
		// and it cost the upload-once property: the pixels then changed
		// whenever the clip did, so scrolling a half-visible surface
		// re-uploaded it rather than re-placing a stored image with a new
		// source rectangle. `CellImage::clip` exists so the cheaper thing is
		// available, and `key` below is a property of the PICTURE again --
		// which is what it has to be for an upload to be reused at all.
		//
		// The two halves may not be separated. A clip with a cropped image
		// would narrow twice; a cropped image with no clip is 8.501; and a
		// clip the tiers ignore is the original fault. Every tier that reads
		// cell_rect reads this beside it -- crop_placement() for kitty and
		// sixel, compose_kitty_placeholders(), compose_halfblocks(), and
		// paint_placements() for the raster path.
		//
		// has_clip false where nothing clips, which is the common case and
		// is what an application appending its own placement produces by
		// saying nothing.
		const bool has_clip = vis != w->rect();
		const QRect clip = has_clip ? cells_of_rect(vis, w, dev->origin)
		                            : QRect();

		// Content-addressed, because a surface is repainted rather than
		// cached: a key taken from the widget would tell the kitty tier the
		// image had not changed and it would keep showing the first frame,
		// while a fresh key every frame would re-upload an unchanged plot on
		// every repaint. Hashing the pixels is what makes upload-once mean
		// what it says here.
		// HASHED IN PLACE. This built a QByteArray from constBits() first,
		// which deep-copies the whole image to hand the same bytes to the
		// same hash: 4.1 ms of a 14.7 ms harvest on Qt 6 and 4.4 ms of 26.1
		// on Qt 5, for a full-screen surface, on every frame. The hash takes
		// the pointer. 8.600.
		//
		// AND THE HASH IS OURS, not qHashBits, which was the remaining cost
		// here at 2.9 ms on Qt 6 and 11.0 ms on Qt 5. On Qt 5 that spelling
		// is `h = 31 * h + byte` and has constructible collisions -- a key
		// collision means wire_id_for() hands back the id it already holds
		// and the picture is never re-uploaded, so the terminal shows the
		// previous frame. content_hash() reads every byte exactly as before,
		// at 1.25 ms on both arms against 11.76 and 3.08, and 64 bits wide
		// on both where Qt 5's was 32. The reasoning and the measurements
		// are in that header. 8.616.
		// FIELD BY FIELD, not a partial aggregate. CellImage gives every
		// member a default and these sites want the defaults for the rest,
		// but -Wmissing-field-initializers warns about exactly that shape
		// and the warnings had been riding along since `clip` was added to
		// the struct -- 8.378 measured the tree at zero and offered that as
		// the reason a -Werror gate would start green. Assigning rather than
		// enumerating keeps it at zero without putting every call site on a
		// treadmill the next field would restart. 8.588.
		CellImage placement;
		placement.key = content_hash(img.constBits(),
		                             size_t(img.sizeInBytes()));
		placement.cell_rect = cells;
		placement.pixmap = QPixmap::fromImage(img);
		if (at != w->size()) placement.drawn = w->size();
		placement.has_clip = has_clip;
		placement.clip = clip;
		dev->place(placement);
		return true;                               // consumed: no Channel B pass
	}
};

// root_paint.h says why. One root at a time: the frame loop draws its
// windows one after another, never one inside another.
static QPointer<QWidget> s_root;
static QImage s_root_image;

// A picture is put over the cells after every window has been drawn into
// them, so one in a window showed through whatever was opened above it: a
// menu, a dialog, the strip of windows (8.829, seen in qtview). A placement
// has one clip, so what is left around the hole is up to four placements of
// the one picture, sharing its upload.
void cut_placements(QVector<CellImage> &images, int from, int to, const QRect &hole) {
	QVector<CellImage> kept;
	for (int i = 0; i < images.size(); ++i) {
		const CellImage &ci = images.at(i);
		const QRect seen = ci.has_clip ? ci.clip & ci.cell_rect : ci.cell_rect;
		const QRect gone = seen & hole;
		if (i < from || i >= to || gone.isEmpty()) { kept.append(ci); continue; }
		const QRect around[4] = {
			{QPoint(seen.left(), seen.top()), QPoint(seen.right(), gone.top() - 1)},
			{QPoint(seen.left(), gone.bottom() + 1), QPoint(seen.right(), seen.bottom())},
			{QPoint(seen.left(), gone.top()), QPoint(gone.left() - 1, gone.bottom())},
			{QPoint(gone.right() + 1, gone.top()), QPoint(seen.right(), gone.bottom())},
		};
		for (const QRect &r : around) {
			if (r.isEmpty()) continue;
			CellImage part = ci;
			part.has_clip = true;
			part.clip = r;
			kept.append(part);
		}
	}
	images = kept;
}

// WITHIN ONE WINDOW, what was drawn after a picture is over it: a caption on
// a film, a button on a game's screen, a badge on a thumbnail. The picture
// goes over the cells in the end, so it hid them all (8.833). The cells it
// covers are remembered as it is placed, and one that has another glyph or
// another ground once the window is done was drawn on top.
//
// By cells and not by widgets: a transparent container laid over the whole
// picture, which is how such controls are held, draws nothing and hides
// nothing. An attribute alone is not something drawn.
void CellPaintDevice::place(const CellImage &image) const {
	Under u;
	u.index = placements.size();
	u.cells = (image.has_clip ? image.clip & image.cell_rect : image.cell_rect)
	          & QRect(0, 0, buf_.cols(), buf_.rows());
	for (int y = u.cells.top(); y <= u.cells.bottom(); ++y)
		for (int x = u.cells.left(); x <= u.cells.right(); ++x)
			u.was.append(buf_.at(x, y));
	under_.append(u);
	placements.append(image);
}

void CellPaintDevice::cleared(const QRect &cells) const {
	for (Under &u : under_) u.cleared += cells & u.cells;
}

// A SHADE OVER A PICTURE LEAVES THE PICTURE. A cell has one ground, so the
// shade cannot be seen through it, and hiding the picture behind the shade is
// the worse half of that: okular dims the part of a page that is in view, at
// 100 of 255, and that half of its thumbnail was black. Below half strength,
// by left_out()'s argument; a stronger one covers, as a panel does.
void CellPaintDevice::shaded(int x, int y, const Color &to) const {
	const Color from = buf_.at(x, y).bg;
	for (Under &u : under_) {
		if (!u.cells.contains(x, y)) continue;
		Cell &was = u.was[(y - u.cells.top()) * u.cells.width()
		                  + x - u.cells.left()];
		if (was.bg == from) was.bg = to;
	}
}

void CellPaintDevice::ruled(const QRect &cells) const { rules_.append(cells); }

// Is there anything in these cells that is neither a line nor a curve?
static bool holds_content(const CellBuffer &b, int x, int y) {
	const QString &ch = b.at(x, y).ch;
	return ch != QStringLiteral(" ") && !is_dots(ch) && !bar_end(b.at(x, y))
	    && !rule_arms(b, x, y);
}

static bool meets_content(const CellBuffer &b, const QRect &cells) {
	for (int y = cells.top(); y <= cells.bottom(); ++y)
		for (int x = cells.left(); x <= cells.right(); ++x)
			if (holds_content(b, x, y)) return true;
	return false;
}

// A RULE THAT MEETS CONTENT IS NOT DRAWN, line()'s rule, for content that
// comes after it. A separator is a widget three pixels tall given a row, and
// what follows it in a layout may have that row too: hydra's settings had a
// line from "Cookies" to its choices and another before the arrow. Not where a
// box's corner or side is in the row, whose edge it cannot be told from.
void CellPaintDevice::settle_rules() {
	const QString flat = QStringLiteral("\u2500");
	for (const QRect &r : std::as_const(rules_)) {
		if (!meets_content(buf_, r)) continue;
		bool boxed = false;
		for (int x = qMax(0, r.left() - 1); x <= qMin(buf_.cols() - 1, r.right() + 1); ++x)
			boxed = boxed || (rule_arms(buf_, x, r.top())
			                  && buf_.at(x, r.top()).ch != flat);
		if (boxed) continue;
		for (int x = r.left(); x <= r.right(); ++x)
			if (buf_.at(x, r.top()).ch == flat)
				buf_.at(x, r.top()).ch = QStringLiteral(" ");
	}
	rules_.clear();
}

void CellPaintDevice::table_line(const QRect &cells, bool flat,
                            const Color &ink) const {
	const QRect in = cells & QRect(0, 0, buf_.cols(), buf_.rows());
	if (!in.isEmpty()) table_lines_.append({in, flat, ink});
}

// Does what this painter is on show a document with a table in it?
static bool shows_table(const QPainter *p) {
	const auto *w = p ? dynamic_cast<const QWidget *>(p->device()) : nullptr;
	if (!w) return false;
	if (const auto *label = qobject_cast<const QLabel *>(w))
		return label->text().contains(QLatin1String("<table"),
		                              Qt::CaseInsensitive);
	const auto *edit = qobject_cast<const QTextEdit *>(w->parentWidget());
	if (!edit || edit->viewport() != w) return false;
	const auto frames = edit->document()->rootFrame()->childFrames();
	for (const QTextFrame *f : frames)
		if (qobject_cast<const QTextTable *>(f)) return true;
	return false;
}

// The caret of the text this painter is on, which is a rectangle like an
// upright edge of a table, and as tall as its line.
static bool is_caret(const QPainter *p, const QRectF &r) {
	const auto *w = dynamic_cast<const QWidget *>(p->device());
	const auto *edit = w ? qobject_cast<const QTextEdit *>(w->parentWidget())
	                     : nullptr;
	if (!edit || !(edit->textInteractionFlags()
	               & (Qt::TextEditable | Qt::TextSelectableByKeyboard)))
		return false;
	const QRect caret = edit->cursorRect();
	return qAbs(caret.x() - r.x()) <= 2 && qAbs(caret.y() - r.y()) <= 1
	    && qAbs(caret.height() - r.height()) <= 1;
}

void CellPaintDevice::framed(const QRect &cells) const {
	const QRect inside = cells.adjusted(1, 1, -1, -1);
	const auto theirs = [&](const Edge::Inked &i) {
		return cells.contains(i.at) && !inside.contains(i.at);
	};
	for (Edge &e : edges_)
		e.inked.erase(std::remove_if(e.inked.begin(), e.inked.end(), theirs),
		              e.inked.end());
}

// Is what a widget's cell shows drawn by it or by something in it, and not by
// a neighbour laid over it? `child` is what is there of its own.
static bool shows_own(const QWidget *w, const QPoint &px, const QWidget **child) {
	*child = w->childAt(px);
	QPoint at = px;
	for (const QWidget *p = w; !p->isWindow() && p->parentWidget();
	     p = p->parentWidget()) {
		at = p->mapToParent(at);
		const QObjectList &all = p->parentWidget()->children();
		for (int i = all.indexOf(const_cast<QWidget *>(p)) + 1; i < all.size(); ++i) {
			const auto *over = qobject_cast<const QWidget *>(all.at(i));
			if (over && !over->isWindow() && !over->isHidden()
			    && over->geometry().contains(at))
				return false;
		}
	}
	return true;
}

// A STYLE SHEET'S BORDER IS WHOLE OR IT IS NOT THERE. It insets what is in it
// by its own pixel or two, so on the grid the words have the border's row, and
// diskcfgd's banner of one row read `-text---`. The words are drawn after the
// border, so it is judged once the window is done: a box with anything of its
// widget's own in a cell of its edges is taken back, all four of them, and the
// cells are what they were before it.
//
// The edges are one box while they come as Qt draws one: along the bottom, up
// the sides, along the top.
void CellPaintDevice::settle_edges() {
	const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
	const auto near = [](int a, int b) { return qAbs(a - b) <= 1; };
	for (int from = 0, to; from < edges_.size(); from = to) {
		QRect all = edges_.at(from).cells;
		QVector<int> rows, cols;
		for (to = from; to < edges_.size(); ++to) {
			const Edge &e = edges_.at(to);
			if (e.of != edges_.at(from).of || e.zero != edges_.at(from).zero)
				break;
			const bool touches = all.adjusted(-1, -1, 1, 1).intersects(e.cells);
			if (e.corner) {
				if (!touches) break;
				continue;
			}
			const int at = e.across ? e.cells.top() : e.cells.left();
			QVector<int> &had = e.across ? rows : cols;
			// The second line of a `double` border is in the first one's cells.
			if (!had.contains(at)) {
				if (had.size() == 2) break;
				if (e.across && !rows.isEmpty() && at > rows.first()) break;
			}
			if (e.across && !rows.isEmpty() && !(near(e.cells.left(), all.left())
			                                     && near(e.cells.right(), all.right())))
				break;
			if (!e.across && !touches) break;
			if (!had.contains(at)) had.append(at);
			all |= e.cells;
		}
		const QWidget *of = edges_.at(from).of;
		if (!of) continue;
		// A group box's name stands in its top line, and is why it has one.
		const bool named = qobject_cast<const QGroupBox *>(of) && all.height() >= 3;
		bool met = false;
		for (int i = from; i < to && !met; ++i) {
			const Edge &e = edges_.at(i);
			// An upright of one row is no line, only a colour under the words.
			if (e.corner || (!e.across && e.cells.height() < 2)) continue;
			met = e.met;
			for (int y = e.cells.top(); y <= e.cells.bottom() && !met; ++y)
				for (int x = e.cells.left(); x <= e.cells.right() && !met; ++x) {
					// Or a ground of something in it, which has wiped the line.
					bool wiped = false;
					for (const Edge::Inked &k : e.inked)
						wiped = wiped || (k.at == QPoint(x, y)
						                  && k.now.ch != QStringLiteral(" ")
						                  && buf_.at(x, y).ch == QStringLiteral(" "));
					const bool words = holds_content(buf_, x, y);
					if (!words && !wiped) continue;
					const QWidget *child = nullptr;
					met = shows_own(of, QPoint(x * cw + cw / 2, y * ch + ch / 2)
					                    - e.zero, &child)
					   && (child || (words && !(named && y == all.top())));
				}
		}
		if (!met) continue;
		qCDebug(lc_render_trace, "the border a style sheet gives a %s, %dx%d cells"
		        " at %d,%d, has something in its own cells and is not drawn",
		        qPrintable(dynamic_type_name(of)), all.width(), all.height(),
		        all.left(), all.top());
		for (int i = to - 1; i >= from; --i)
			for (int k = edges_.at(i).inked.size() - 1; k >= 0; --k) {
				const Edge::Inked &ink = edges_.at(i).inked.at(k);
				Cell &cell = buf_.at(ink.at.x(), ink.at.y());
				if (cell.bg == ink.now.bg) cell.bg = ink.was.bg;
				if (cell.ch != ink.now.ch || cell.fg != ink.now.fg) continue;
				cell.ch = ink.was.ch;
				cell.fg = ink.was.fg;
				cell.attrs = ink.was.attrs;
			}
	}
	edges_.clear();
}

// The line is all its widget is: a separator and not part of a drawing.
static bool is_separator(const QPainter *p) {
	const auto *w = p ? dynamic_cast<const QWidget *>(p->device()) : nullptr;
	if (!w) return false;
	const auto *const frame = qobject_cast<const QFrame *>(w);
	return (frame && frame->frameShape() == QFrame::HLine)
	    || w->height() * 2 < GridMetrics::ch();
}

// text_on()'s rule for whatever was drawn without it, which is all the style
// draws itself: a button's words and brackets, a frame, a check box. They were
// the terminal's pale ink on a program's pale notice (dirigent), beside a label
// on the same ground that could be read. Once the window is drawn, since a
// ground may be laid after what stands on it. Reversed cells too, whose words
// are the ground's colour on the ink's.
static void settle_inks(CellBuffer &buf) {
	for (int y = 0; y < buf.rows(); ++y)
		for (int x = 0; x < buf.cols(); ++x) {
			Cell &cell = buf.at(x, y);
			if (cell.fg.kind() != Color::Default || cell.bg.kind() != Color::Rgb)
				continue;
			if (cell.ch == QStringLiteral(" ") && !cell.attrs) continue;
			cell.fg = text_on(cell.fg, cell.bg);
		}
}

// A TEXT IN A FONT THAT IS NOT THE GRID'S has its letters in other cells than
// its pixels are in, and its lines too: openscad's editor, at 22 pixels a line
// on a grid of 19, had the caret in the row above what was typed.
std::optional<QPoint> CellPaintDevice::caret_cell(const QRectF &caret) const {
	const double x = caret.center().x();
	const CellPaintEngine::TextBand *in = nullptr;
	for (const auto &t : std::as_const(eng_->text_bands_)) {
		// The band begins a pixel above the baseline and before the run.
		const double base = t.band.top() + 1, left = t.band.left() + 1;
		if (t.col1 < t.col0 || base < caret.top() || base > caret.bottom()
		    || left > x + 1)
			continue;
		if (!in || t.band.left() >= in->band.left()) in = &t;
	}
	if (!in) return std::nullopt;
	const double from = in->band.left() + 1, wide = in->band.width() - 2;
	const int cells = in->col1 - in->col0 + 1;
	if (wide > 0 && x < from + wide)
		return QPoint(in->col0 + qRound(qMax(0.0, x - from) / wide * cells), in->row);
	return QPoint(in->col1 + 1 + qRound((x - from - wide) / GridMetrics::cw()),
	              in->row);
}

void CellPaintDevice::settle_placements() {
	settle_edges();
	settle_rules();
	settle_table_lines();
	// Qt leaves half a cell between a list's bullet and its words, which is
	// none here: the two touch. It stands in the blank cell on its other side.
	for (const QPoint &m : std::as_const(marks_)) {
		const auto letter = [&](int x) {
			return x >= 0 && x < buf_.cols() && !buf_.at(x, m.y()).ch.isEmpty()
			    && buf_.at(x, m.y()).ch.at(0).isLetterOrNumber();
		};
		const auto blank = [&](int x) {
			return x >= 0 && x < buf_.cols() && buf_.writable(x, m.y())
			    && buf_.at(x, m.y()).ch == QLatin1String(" ");
		};
		const int to = letter(m.x() + 1) && blank(m.x() - 1) ? m.x() - 1
		             : letter(m.x() - 1) && blank(m.x() + 1) ? m.x() + 1 : -1;
		if (to < 0) continue;
		Cell &from = buf_.at(m.x(), m.y()), &there = buf_.at(to, m.y());
		std::swap(from.ch, there.ch);
		std::swap(from.fg, there.fg);
		std::swap(from.attrs, there.attrs);
	}
	marks_.clear();
	settle_inks(buf_);
	const QString blank = QStringLiteral(" ");
	QHash<int, QVector<CellImage>> cut;
	for (const Under &u : std::as_const(under_)) {
		QVector<QRect> over;
		int i = 0, ruled = 0;
		for (int y = u.cells.top(); y <= u.cells.bottom(); ++y) {
			QRect run;
			const auto keep = [&] {
				if (run.isNull()) return;
				// The same columns as a run of the row above: one rectangle,
				// which is fewer pieces. Any run of it and not the last one
				// alone, or a border's two sides are two holes to a row and,
				// of a tall picture, the whole of it (below).
				const auto above = std::find_if(over.begin(), over.end(),
				                                [&](const QRect &r) {
					return r.bottom() == y - 1 && r.left() == run.left()
					    && r.right() == run.right();
				});
				if (above != over.end()) above->setBottom(y);
				else                     over.append(run);
				run = QRect();
			};
			for (int x = u.cells.left(); x <= u.cells.right(); ++x, ++i) {
				const Cell &was = u.was.at(i), &now = buf_.at(x, y);
				if (now.bg == was.bg && (now.ch == was.ch || now.ch == blank)
				    && !u.cleared.contains(QPoint(x, y)))
					continue;
				if (now.bg == was.bg && rule_arms(buf_, x, y)) ++ruled;
				// A space or two between words is part of the text.
				if (!run.isNull() && x - run.right() > 3) keep();
				if (run.isNull()) run = QRect(x, y, 1, 1);
				else              run.setRight(x);
			}
			keep();
		}
		// A page of text is one thing and not a hundred holes.
		if (over.size() > 32) {
			QRect all;
			for (const QRect &r : std::as_const(over)) all |= r;
			over = {all};
		}
		if (over.isEmpty()) continue;
		// A FRAME IS ROUND A PICTURE AND NOT OVER IT. One of a single column
		// has the frame's side in its own cells, and nothing was left of it:
		// the lightness strip of QColorDialog, thirteen pixels wide.
		if (ruled == u.was.size()) continue;
		QVector<CellImage> pieces{placements.at(u.index)};
		for (const QRect &r : std::as_const(over))
			cut_placements(pieces, 0, int(pieces.size()), r);
		cut.insert(u.index, pieces);
	}
	// All at once: a page of thumbnails with names on them moved every one
	// behind each that was cut.
	if (!cut.isEmpty()) {
		QVector<CellImage> kept;
		for (int i = 0; i < placements.size(); ++i) {
			const auto pieces = cut.constFind(i);
			if (pieces == cut.constEnd()) kept.append(placements.at(i));
			else kept += *pieces;
		}
		placements = kept;
	}
	under_.clear();
}

QSize capped_size(const QSize &at, int max_pixels) {
	if (max_pixels <= 0 || qint64(at.width()) * at.height() <= max_pixels) return at;
	const double f = std::sqrt(double(max_pixels)
	                           / (double(at.width()) * at.height()));
	return QSize(qMax(1, int(at.width() * f)), qMax(1, int(at.height() * f)));
}

static int s_unseen_paint = 0;
UnseenPaint::UnseenPaint() { ++s_unseen_paint; }
UnseenPaint::~UnseenPaint() { --s_unseen_paint; }
bool UnseenPaint::active() { return s_unseen_paint > 0; }

RootPrerender::RootPrerender(QWidget *root) {
	s_root = nullptr;
	s_root_image = QImage();
	if (!root || !dynamic_cast<PixelSurface *>(root)) return;
	if (root->width() <= 0 || root->height() <= 0) return;
	if (!dynamic_cast<RasterWidget *>(root) && !s_pixel_surfaces) return;
	// At the terminal's resolution where it said what that is, as harvest()
	// renders; a cell tier scales it down again.
	// Under the raster widget's cap too, as harvest() has it: painted large
	// and brought down, a game's own pixel-for-pixel drawing was never seen
	// and cost what the cap was set to save (8.824).
	const auto *raster = dynamic_cast<const RasterWidget *>(root);
	const QSize at = capped_size(CellPaintFilter::terminal_pixels(root->size()),
	                             raster ? raster_picture_cap(raster) : 0);
	QImage img(at, QImage::Format_ARGB32_Premultiplied);
	img.fill(Qt::transparent);
	// Painted as on a desktop: no frame is being drawn while this runs, so
	// the paint filter must not think one is.
	CellPaintDevice *const outer = s_active;
	s_active = nullptr;
	{
		QPainter p(&img);
		p.scale(double(at.width()) / root->width(),
		        double(at.height()) / root->height());
		root->render(&p, QPoint(), QRegion(),
		             QWidget::DrawWindowBackground | QWidget::DrawChildren);
	}
	s_active = outer;
	s_root = root;
	s_root_image = img;
}

RootPrerender::~RootPrerender() {
	s_root = nullptr;
	s_root_image = QImage();
}

QImage prerendered(const QWidget *w, const QSize &size) {
	if (!w || w != s_root || s_root_image.isNull()) return QImage();
	if (s_root_image.size() == size) return s_root_image;
	return s_root_image.scaled(size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
}

PixelSurface::~PixelSurface() = default;
void set_pixel_surfaces(bool pictures) { s_pixel_surfaces = pictures; }
bool pixel_surfaces() { return s_pixel_surfaces; }

void install_cell_paint_filter(QCoreApplication &app) {
	static CellPaintFilter *filter = nullptr;
	if (filter) return;
	filter = new CellPaintFilter;
	filter->setParent(&app);
	app.installEventFilter(filter);
}
QPaintEngine *CellPaintDevice::paintEngine() const { return eng_; }

int CellPaintDevice::metric(PaintDeviceMetric m) const {
	const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
	switch (m) {
	case PdmWidth:                  return buf_.cols() * cw;
	case PdmHeight:                 return buf_.rows() * ch;
	case PdmWidthMM:                return buf_.cols() * cw / 4;
	case PdmHeightMM:               return buf_.rows() * ch / 4;
	case PdmNumColors:              return 256;
	case PdmDepth:                  return 24;
	case PdmDpiX: case PdmPhysicalDpiX: return 96;
	case PdmDpiY: case PdmPhysicalDpiY: return 96;
	case PdmDevicePixelRatio:       return 1;
	case PdmDevicePixelRatioScaled: return int(1 * QPaintDevice::devicePixelRatioFScale());
	default:                        return 0;
	}
}

bool CellPaintEngine::begin(QPaintDevice *pdev) {
	dev_ = static_cast<CellPaintDevice *>(pdev);
	last_row_ = -1;
	last_end_col_ = 0;
	last_x_ = 0;
	last_clip_.reset();
	line_.clear();
	caret_ = QPointF(-1, -1);
	underline_bands_.clear();
	text_bands_.clear();
	return true;
}
bool CellPaintEngine::end() { dev_ = nullptr; return true; }

// Defined below, each beside the rule it implements. Declared here because
// the text, stroke and fill paths all need them and all come first.
static QColor brush_colour(const QBrush &b);
static Color ink_over(Color ink, int alpha, const Color &ground);
static bool too_faint(const Color &ink, int alpha, const Color &ground);

void CellPaintEngine::updateState(const QPaintEngineState &s) {
	if (s.state() & DirtyPen)       pen_ = s.pen();
	if (s.state() & DirtyBrush)     brush_ = s.brush();
	if (s.state() & DirtyFont)      font_ = s.font();
	if (s.state() & DirtyTransform) xf_ = s.transform();
	if (s.state() & DirtyOpacity)   opacity_ = s.opacity();
	if (s.state() & DirtyCompositionMode) comp_ = s.compositionMode();
}

// A coordinate past what an int holds came out as the smallest there is: an
// axis drawn "for ever" both ways, or a curve with a pole in it, was nowhere.
static double in_reach(double cells) {
	return qBound(-1e8, cells, 1e8);
}

// The clip in cells, or an invalid rect when there is none.
//
// design.md section 5.4 declares updateState() as carrying
// `pen/brush/font/clip -> Attrs`, and three of those four were implemented:
// an application's own setClipRect() was ignored outright, so a QPainter
// told to keep inside four cells filled twenty. Asked of the PAINTER rather than reassembled from the state flags,
// because Qt composes NoClip, ReplaceClip and IntersectClip itself and a
// second implementation of that composition is a second thing to get wrong.
//
// The bounding rectangle, not the region. That under-clips a region with a
// hole in it -- it draws a little more than it was allowed -- which is the
// safe direction HERE, and it is rare: of 3386 clip changes the suite makes,
// 13 involve more than one rectangle.
//
// "Safe" is not "more" as a general rule, and this sentence used to read as
// though it were -- against fill_polygon() below, which refuses to draw more
// for the opposite reason. 0b carried that as a contradiction. It is one
// rule from two sides: **never lose what the application drew, and never
// invent what it did not.** A clip erring outward admits a cell the clip
// only partly covers, so it keeps cells the application DREW IN; rounding
// the other way loses that drawing. A fill erring outward colours cells it
// drew NOTHING in. More is safe on this side and unsafe on that one because
// the rule is about the application's drawing, not about the direction.
//
// `nearest` rounds each edge instead, for a PICTURE, which is not lost with a
// cell: the rest of it is in the cells beside. Outward, a thumbnail in a list
// a few pixels off the grid took a row of the item below it, the text of
// both being placed by the nearest row (seen in qtview, 8.829).
std::optional<QRect> CellPaintEngine::clip_cells(bool painters, bool nearest) const {
	// Outward, which is the whole of why this does not reuse to_cells(): a
	// cell is atomic, so a clip covering part of one either admits that cell
	// or loses content that was inside it. to_cells() rounds each edge to the
	// NEAREST cell, which is right for placing a rectangle and wrong for
	// admitting one -- used here it made a clip eight pixels tall against a
	// nineteen-pixel cell round to nothing, and a QLineEdit's text vanished.
	const auto outward = [this, nearest](const QRectF &device_px) {
		const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
		const QRectF m = device_px.translated(dev_->origin);
		if (nearest) {
			const int x = qRound(in_reach(m.left() / cw));
			const int y = qRound(in_reach(m.top() / ch));
			return QRect(x, y, qRound(in_reach(m.right() / cw)) - x,
			             qRound(in_reach(m.bottom() / ch)) - y);
		}
		// No "+ 1". A QRectF's right() is EXCLUSIVE -- x + width, not
		// x + width - 1 -- so ceil(right / cw) is already one past the last
		// cell the rectangle covers, and adding another admitted a cell
		// nothing had drawn in. Measured: a widget six cells wide at column
		// two occupies pixels 20..79, ceil(80 / 10) is 8, and the clip came
		// out as columns 2..8 for a widget ending at column 7. That is where
		// the one-cell overhang came from -- a check box, a radio button, a
		// combo box and a group box each put the next character of their
		// label in the widget beside them, always exactly one cell.
		//
		// It was read as the "keep a straddling cluster whole" rule below,
		// which would have been a decision to reverse. It is arithmetic.
		//
		// Still outward, which is the point of the function: a rectangle
		// ending part-way into a cell still admits that cell, because
		// ceil() of a fraction rounds up. The eight-pixel clip against a
		// nineteen-pixel cell that this comment was written for gives
		// ceil(8 / 19) - 0 = 1 row, not none.
		const int l = int(std::floor(in_reach(m.left() / cw)));
		const int t = int(std::floor(in_reach(m.top() / ch)));
		return QRect(l, t, int(std::ceil(in_reach(m.right() / cw))) - l,
		             int(std::ceil(in_reach(m.bottom() / ch))) - t);
	};

	std::optional<QRect> clip;
	// The SYSTEM clip, which is the one Qt actually uses for widgets and the
	// one this engine never asked about. Measured: rendering a window sets it
	// on every child and leaves the user clip alone, so a scroll area's
	// content was clipped by Qt and unclipped by us. It is in device
	// coordinates already, so it does not go through the transform.
	const QRegion sys = systemClip();
	if (!sys.isEmpty()) clip = outward(QRectF(sys.boundingRect()));

	const QPainter *p = painter();
	if (painters && p && p->hasClipping()) {
		const QRect user = outward(xf_.mapRect(p->clipBoundingRect()));
		clip = clip ? clip->intersected(user) : user;
	}
	return clip;
}

QRect CellPaintEngine::to_cells(const QRectF &r) const {
	const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
	// A REVERSED RECT IS THE CALLER'S TO NORMALISE, and there is exactly
	// one caller that can receive a reversed rect: fill_rectf(), through
	// QPainter::fillRect, which does deliver them -- QColorDialog's swatch
	// grid arrives as `2x-2`, two pixels square with the vertical order
	// reversed. It normalises once and hands the result here.
	//
	// A normalised() in THIS function was written first and removed, which
	// is worth a sentence because the sabotage is what said so: reverting
	// it reddened not one check of 2074, since fill_rectf() had already
	// normalised and drawPixmap() -- the only other caller -- never sees a
	// negative extent at all. QPainter resolves a reversed TARGET rect
	// before the engine does, keeping the origin and taking the extent's
	// magnitude: traced, `QRectF(40, 57, -20, -38)` arrives there as
	// `20x38 at 40,57`, and raster Qt paints it at 40,57 too, so the
	// placement that looked two cells off is Qt's own definition and this
	// agrees with it.
	//
	// So the guard would have been code no input reaches and no check can
	// reach either. If a third caller appears, it normalises.
	QRectF m = xf_.mapRect(r).translated(dev_->origin);
	// Each EDGE is rounded, and the extent follows from the two. Rounding the
	// extent instead loses where the rectangle actually sits: a scroll area's
	// viewport is inset by one frame width, which is a whole column but only
	// half a row on a cell taller than it is wide, so its height rounded up
	// to a whole extra row and its background fill erased the bottom of the
	// frame drawn around it. Every framed QAbstractScrollArea -- text edit,
	// list, table, tree -- lost the bottom rule of its own border, with the
	// corners left standing because the frame drew those.
	// A SHAPE SMALLER THAN A CELL IN BOTH DIMENSIONS IS A MARK, and a mark
	// belongs to the cell it SITS IN rather than to the boundary nearest
	// its edges. Rounding the edges is right for the rectangles the
	// paragraph above is about -- a viewport, a panel, a frame -- whose
	// edges are meant to snap. It is wrong for something that fits inside
	// one cell, which has no edge that wants snapping.
	//
	// Measured on an HTML bullet list: Qt draws each bullet as a 5x5 path
	// at y 9.5 and y 26.5, which are inside cell rows 0 and 1, beside the
	// items they belong to. Rounding the top edge sent them to rows 1 and
	// 2 -- every bullet one row below its own text, and the last one onto
	// an empty row underneath the list, where a reader would take it for
	// something else.
	//
	// The discriminator is section 0b's own, written when that row was
	// filed: a mark is smaller than a cell in BOTH dimensions, which a
	// caret (1x19, a full row tall) and a rule (50x1, many cells wide) are
	// not. This changes WHERE a mark lands and not what it becomes; what
	// it should become is the choice that row reserves.
	// AND THE TEST IS PER AXIS, which the mark rule above was not: it asked
	// for a shape thinner than a cell in BOTH dimensions, and the two cases
	// are one case. An axis along which the shape does not span a cell has
	// no edge that wants snapping, whatever the other axis is doing. A mark
	// is what this gives when both axes are thin, so that rule is not lost
	// -- it is the corner of this one.
	//
	// Measured against raster Qt on a 10x19 cell, with the shape qtty's own
	// grid-snapping produces. A 1-pixel rule at the LAST pixel row of a
	// one-row widget is at y 18: rounding its edges sends it to row 1, below
	// the widget that drew it, where its only pixel is in row 0. Same
	// off-by-one at y 17, and at x 8 and x 9 for a vertical rule -- so a
	// bottom or right border drawn as a thin FILL lands outside the widget
	// it belongs to. That is the defect the extent rounding above was
	// written for, reaching the fill path by the one route the fix did not
	// cover: it stopped the extent rounding up, and left the EDGE rounding
	// to send a thin rule to the wrong side of a boundary.
	//
	// walk_segment() has used floor() for exactly this since a rule was
	// found in the row below its widget, and its comment names this
	// symptom. The line path was right and the fill path was not.
	const bool thin_x = m.width() < cw, thin_y = m.height() < ch;
	const int l = thin_x ? int(std::floor(in_reach(m.center().x() / cw)))
	                     : qRound(in_reach(m.left() / cw));
	const int t = thin_y ? int(std::floor(in_reach(m.center().y() / ch)))
	                     : qRound(in_reach(m.top() / ch));
	return QRect(l, t,
	             thin_x ? 1 : qMax(1, qRound(in_reach(m.right() / cw)) - l),
	             thin_y ? 1 : qMax(1, qRound(in_reach(m.bottom() / ch)) - t));
}

// Whether the text of two runs meets inside a character. ASCII never does, and
// nearly everything drawn is that.
static bool one_cluster(const QString &before, const QString &after) {
	if (before.isEmpty() || after.isEmpty() || after.at(0).unicode() < 0x300)
		return false;
	QTextBoundaryFinder at(QTextBoundaryFinder::Grapheme, before + after);
	at.setPosition(before.size());
	return !at.isAtBoundary();
}

// Text colour policy (section 6). The application palette is consulted for one
// thing only -- which ROLE produced this pen -- and what that role looks like
// on a terminal is theme()'s to say. That is the wiring project.md section 11
// item 3 asks for: theme() is the single source, and set_theme() therefore
// changes what gets drawn. Under CellTheme::terminal_default() every role
// resolves to Color::Default and the terminal's own scheme applies, which is
// the behaviour this replaced.
//
// A pen colour no role explains is Channel B output -- something the
// application coloured itself -- and passes through as true colour, carrying
// no authored ANSI-16 index because no role authored one.
// The rule itself is fg_for() in cell_geometry.h now, because CellItemDelegate
// and GridStyle's CE_ItemViewItem need the same answer and were each giving a
// different one -- and the wrapper that used to stand here went with it, its
// last caller having moved to text_style_for(). The comment stays because it
// records where the rule LIVES, which is the thing a reader of this file
// needs; the function was one indirection to the same place.

void CellPaintEngine::drawTextItem(const QPointF &p, const QTextItem &ti) {
	if (segment_sink_) return;
	QPointF q = xf_.map(p) + QPointF(dev_->origin);
	QFontMetricsF fm(ti.font());
	int col = qRound(in_reach(q.x() / GridMetrics::cw()));
	// THE ROW HOLDING MOST OF THE RUN, which is not the row its top edge is
	// nearest. A run of this font is 16 px on a 19 px cell -- thinner than
	// one cell, so it is placed by its centre, the same rule to_cells()
	// applies to a thin fill. Rounding the TOP is a 9.5 px offset where the
	// centre is half the run's own height, so the two agree except for a
	// 1.5 px window, and that window is where a widget that reserves room
	// above its text lands.
	//
	// Measured on a QCommandLinkButton, which is the case: its title is
	// drawn with top 10 and its description with top 24, on a 19 px cell.
	// Rounding sent the title to row 1 -- where the description already
	// correctly was -- and the description, drawn second, replaced it. The
	// button showed its explanatory line and nothing naming the thing you
	// press. Reading the engine's own text runs is what said so; the
	// grouping rule below was the plausible culprit and reported
	// `grouped=0` for both.
	const qreal body = fm.ascent() + fm.descent();
	int row = int(std::floor(in_reach((q.y() - fm.ascent() + body / 2)
	                                  / GridMetrics::ch())));
	std::optional<QRect> clip = clip_cells();
	// IN A PLOT A LABEL IS NOT CUT BY ITS OWN CLIP. A plot sets one hugging
	// each label in pixels, and a label is narrower in pixels than in cells
	// wherever its font is smaller than the grid's or proportional, so the
	// clip took its last letters: bbq-predictor's `100% rai`, `14:0`,
	// `bias-correcte` (8.800). It fits in pixels, so it was meant to be
	// seen whole -- lay_line()'s rule -- and the widget's own bounds, the
	// system clip, still hold it: that is the clip that keeps one widget's
	// text out of the next. Resolved before the row, since the row's
	// grouping below compares it with the clip the last run kept.
	const bool own_clip = fine_fills_ && clip && !clip->isEmpty()
	    && q.x() > clip->left() * GridMetrics::cw() - GridMetrics::cw() / 2.0
	    && q.x() + ti.width() < (clip->right() + 1) * GridMetrics::cw()
	                            + GridMetrics::cw() / 2.0;
	if (own_clip) clip = clip_cells(false);
	// RUNS ON ONE BASELINE ARE ONE LINE, whatever their font sizes. The
	// row above is computed from the run's own TOP -- baseline minus its
	// own ascent -- so two runs Qt placed on the same baseline land on
	// different rows the moment their ascents differ, which is any rich
	// text mixing sizes on a line.
	//
	// Measured through a QTextBrowser, before this:
	//
	//     x<sub>2</sub> world    "x  world" on row 0, a lone "2" on row 1
	//     24pt "hi" + " world"   "hi" on row 0, " world" on row 1
	//
	// Both are one line of text broken across two rows, and the gap left
	// behind reads as a missing character rather than as a subscript.
	//
	// The first run of a line decides the row and the rest adopt it, which
	// is narrower than recomputing the row from the baseline: that was
	// tried, fixed the same cases, and also moved the lines the pinned
	// limit is about and broke the caret's own row arithmetic -- two
	// checks, which is how the narrower rule was chosen.
	//
	// OVERLAP rather than an equal baseline, because Qt LOWERS a
	// subscript: its baseline is 20.7 where the line's is 19, so equality
	// left the subscript exactly where it was. A run whose top is above
	// the previous run's baseline overlaps it and is part of that line.
	// Bounded below by a cell row so a run on the NEXT line, whose top is
	// naturally above the previous baseline plus a row, is not swallowed.
	if (last_row_ >= 0 && clip == last_clip_
	    && q.y() - fm.ascent() < last_baseline_
	    && q.y() > last_baseline_ - GridMetrics::ch())
		row = last_row_;
	Attrs a;
	if (ti.font().bold()) a |= Attr::Bold;
	if (ti.font().italic()) a |= Attr::Italic;
	if (ti.font().underline()) a |= Attr::Underline;
	// Strike, which was missing here as it was missing from the rasteriser
	// in 8.58 -- the same attribute, dropped at a second door. A
	// QTextDocument carries it in the char format, so `<s>` in any rich
	// text reached the cells as ordinary characters and struck text was
	// indistinguishable from plain.
	if (ti.font().strikeOut()) a |= Attr::Strike;
	if (clip && (clip->isEmpty() || row < clip->top() || row > clip->bottom())) return;
	QString text = ti.text();
	// A RIGHT-TO-LEFT RUN IS PLACED REVERSED, which is the Unicode
	// bidirectional algorithm's last step (UAX #9, L2) done at the one place
	// that knows the run's direction. Qt's text layout has already resolved
	// levels and split the line into runs, and it hands them over left to
	// right at their visual positions -- but each run's text() is in LOGICAL
	// order, and laying it out left to right drew "abc " then the Arabic
	// after it as written, back to front on screen. Reversed by cluster, so
	// a combining mark stays on its base, and each paired character
	// mirrored (L4), so an opening bracket inside Arabic still faces its
	// text. The terminal is asked not to reorder again: kEnter's BDSM.
	if (ti.renderFlags() & QTextItem::RightToLeft) {
		auto clusters = to_clusters(shape_arabic(text));
		std::reverse(clusters.begin(), clusters.end());
		text.clear();
		// Every character with a mirror is in the BMP, so the cluster's
		// first QChar is the whole of what L4 can change; a surrogate
		// mirrors to itself.
		for (QString cl : clusters) {
			if (!cl.isEmpty()) cl[0] = cl[0].mirroredChar();
			text += cl;
		}
	}
	// place_run() writes cluster by cluster, so that a glyph landing on a
	// cell that is already reversed stays reversed. CellItemDelegate carries
	// the same rule for the row it draws and says why: text written over a reverse-video cell must
	// carry the attribute too, or the cell's own reverse video hides it.
	//
	// The engine has the same problem and had no answer. Qt fills a
	// QLineEdit's selection and then draws the text over it as two unrelated
	// calls, so the fill's attribute was set and the text's write replaced
	// it. Reverse is a property of the CELL rather than of whoever wrote it
	// last.
	// A run of wide clusters is narrower in PIXELS than it is in CELLS, and
	// Qt positions each run by the font's advances. Measured on this machine:
	// 'M' advances 10.0 -- exactly one cell -- while a CJK character advances
	// **16.0**, not 20, so three of them end at pixel 48 where six cells end
	// at 60. Qt then starts the next run at 48, which is column 4 or 5, on top
	// of the third cluster's own cells. A QLineEdit holding "<CJK>xy" lost its
	// third character entirely: the cells were written and then overwritten.
	//
	// Channel A never had this because GridStyle counts cells. Here the fix is
	// to remember where the last run ENDED in cells and start no earlier,
	// which is only applied when the runs are genuinely consecutive: same row,
	// and the new run's pixel origin at or right of the previous one's. Text
	// drawn leftwards after text drawn rightwards -- a right-aligned label
	// after a left-aligned one -- is left alone.
	//
	// STRICTLY right of, not at or right of. Qt draws a selected field's text
	// TWICE at the same origin -- once clipped to the selection, once for the
	// rest -- and `>=` read the second as a run consecutive with the first,
	// pushing it right by the width of the first. A QLineEdit holding "hi"
	// with everything selected rendered "hihi".
	//
	// It was invisible until the SE_LineEditContents fix, because the invalid
	// contents rect made the clip an empty region and Qt's selected run was
	// dropped entirely: two defects holding each other up, and correcting
	// either one alone shows the other. A genuinely consecutive run always
	// advances -- a zero-advance run is empty and returns above -- so nothing
	// this guard exists for is lost by demanding it.
	//
	// AND ONLY WITHIN ONE WIDGET. A window is drawn by a single
	// QWidget::render() with DrawChildren, so one QPainter pass covers every
	// widget in it and this rule joined runs belonging to two different
	// ones: a widget whose text began left of where an unrelated earlier
	// widget's text ended was pushed right, OUT of its own geometry, leaving
	// the text underneath it standing. Measured -- a QLineEdit holding "M"
	// laid over a QLabel holding "Wednesday" composed to "WednesdayM", and
	// moving the edit to column 4 changed nothing, because the column it was
	// given was being discarded. The item-view editor met it as its own
	// symptom: an editor opened over a cell did not erase the cell, so a
	// keyboard user could not read what they were typing.
	//
	// The system clip is the boundary, because Qt sets one on every child
	// when it renders a window -- the same fact clip_cells() already rests
	// on. Two runs of one text layout share it; two widgets do not.
	//
	// A line with right-to-left text in it does not come this way at all:
	// its runs are not handed over left to right, so "the one before" means
	// nothing, and lay_line() places them together instead.
	const bool same_line = row == last_row_ && clip == last_clip_;
	if (!same_line) line_.clear();
	// The same text drawn again over itself -- a field's selection, above --
	// is a second line on the first one's cells, not more of it.
	const qreal run_end = q.x() + ti.width();
	bool over_itself = false;
	for (const TextRun &r : std::as_const(line_))
		if (qMin(run_end, r.end) - qMax(q.x(), r.x) > GridMetrics::cw() / 2.0) {
			line_.clear();
			over_itself = true;
			break;
		}
	// AND NOT PUSHED ALONG WHEN IT IS DRAWN OVER ITSELF. A run lying on one
	// already drawn is a second line on its cells, as the loop above says,
	// so it does not continue it either: a label drawn eight times a pixel
	// apart for a halo, then once in its colour, had seven copies pushed to
	// after its end, where they wrote over whatever stood there (8.800).
	if (same_line && !over_itself && q.x() > last_x_) {
		// A SPACE LEFT BETWEEN THEM STAYS ONE. An editor that draws its own
		// text leaves the blanks out, and in a font narrower than the grid's
		// the run before it reaches over them: openscad's `center = true` was
		// `center=true`.
		const qreal gap = line_.isEmpty() ? 0 : q.x() - line_.last().end;
		const bool apart = gap >= 0.75 * fm.horizontalAdvance(QLatin1Char(' '));
		col = qMax(col, last_end_col_ + (apart ? 1 : 0));
	}
	// A CHARACTER IN SEVERAL RUNS IS ONE: Qt starts another where the font
	// changes, inside a family of emoji joined by ZWJ and before a skin tone.
	// Each part was laid over the one before, and only the last was seen.
	if (same_line && !over_itself && !line_.isEmpty() && !line_.last().rtl
	    && !(ti.renderFlags() & QTextItem::RightToLeft)
	    && std::fabs(q.x() - line_.last().end) < GridMetrics::cw() / 2.0
	    && one_cluster(line_.last().text, text)) {
		TextRun &had = line_.last();
		for (int k = 0; k < had.under.size(); ++k)
			dev_->buffer().at(had.under_at + k, row) = had.under.at(k);
		had.text += text;
		had.end = run_end;
		place_run(had, had.at, row, clip);
		last_end_col_ = had.col + had.cells;
		last_x_ = had.x;
		return;
	}
	// Pulled back where the widget's edge would cut what its own clip let
	// through, as lay_line() pulls back a line.
	if (own_clip) {
		const int right = clip ? clip->right() + 1 : dev_->buffer().cols();
		const int left = clip ? clip->left() : 0;
		const int cells = text_cells(text);
		if (col + cells > right) col = qMax(left, right - cells);
	}
	// The pen carries the state as well as the colour. Qt paints a disabled
	// widget with the palette's Disabled group, and text_style_for() now
	// recognises that group and answers with the role's ordinary colour plus
	// Attr::Dim -- the same sentence GridStyle writes through with_state(),
	// where before this channel wrote a 24-bit grey and no attribute.
	// Qt::transparent TEXT drew opaque BLACK, which is the worst of this
	// family: drawing a string in a transparent pen is an ordinary way to
	// hide it, and this made it visible. The alpha is the pen's own times
	// the painter's opacity, so both routes to invisibility are honoured.
	const QColor ink = pen_ink();
	if (ink.alpha() == 0) return;
	// THE WHOLE rgba, alpha included, because the alpha is part of which
	// role a colour is. This asked with qRgb() -- alpha discarded -- and
	// Fusion spells PlaceholderText 0x80000000, so the query was opaque
	// black, which is WindowText's colour: a field's hint resolved to the
	// BODY TEXT role and came out at its index 7, indistinguishable from a
	// field holding a value. text_style_for() strips the byte itself, once
	// it has an answer. 8.248.
	const TextStyle ts = text_style_for(ink.rgba());
	TextRun run;
	run.x = q.x();
	run.at = col;
	run.end = run_end;
	run.rtl = ti.renderFlags() & QTextItem::RightToLeft;
	run.text = text;
	run.color = ts.color;
	run.alpha = ink.alpha();
	run.attrs = a | ts.attrs;
	line_.append(run);
	const bool mixed = std::any_of(line_.cbegin(), line_.cend(),
	                               [](const TextRun &r) { return r.rtl; });
	if (mixed) lay_line(row, clip);
	else       place_run(line_.last(), col, row, clip);
	last_row_ = row;
	last_baseline_ = q.y();
	last_end_col_ = line_.last().col + line_.last().cells;
	last_x_ = q.x();
	last_clip_ = clip;
	// Qt draws an underline TWICE for a rich-text run: once as
	// QFont::underline() on the text item, which becomes Attr::Underline
	// above, and once as a separate line primitive just below the
	// baseline. Honouring both gives an underlined word with a rule of
	// box-drawing glyphs under it, on the next cell row -- measured
	// through a QTextBrowser, `<u>under</u>` produced "under" underlined
	// and a rule of five box-drawing horizontals beneath it.
	//
	// So remember the band that decoration will land in, and let line()
	// drop a line that falls inside it. Recorded rather than guessed: the
	// primitive is drawLines with one QLineF, found by probing the engine.
	//
	// A pixel more at either end: centred text starts on half a pixel as often
	// as not, and Qt draws its line from the whole one.
	const QRectF decoration(q.x() - 1, q.y() - 1,
	                        fm.horizontalAdvance(ti.text()) + 2,
	                        fm.descent() + 2);
	if (a & Attr::Underline) {
		// From just above the baseline down through the descent, across
		// the run's own advance. Qt puts the decoration a pixel or two
		// below the baseline.
		underline_bands_.append(decoration);
	}
	// AND THE SAME BAND FOR A RUN THAT IS NOT UNDERLINED, because Qt
	// spells a rich-text underline two ways and only one of them reaches
	// the text item. QTextCharFormat::setFontUnderline() sets
	// QFont::underline(); setUnderlineStyle() does not touch the font, so
	// the run arrives plain and the decoration is the only evidence.
	//
	// Measured through a QTextEdit, before this: a DotLine drew a rule of
	// box-drawing glyphs on the row BELOW the word, which reads as a
	// horizontal rule under the paragraph rather than a mark on the word,
	// and a WaveUnderline -- the squiggle every editor uses for a
	// misspelling -- drew NOTHING, its two-pixel fill being thinner than
	// half a cell and the row below already occupied by nothing at all.
	if (line_.last().cells > 0) {
		line_.last().band = int(text_bands_.size());
		text_bands_.append(TextBand{decoration, row, line_.last().col,
		                            last_end_col_ - 1});
	}
}

// Writes one run at `col`, trimmed to the clip by CLUSTER, and from the left
// as well as the right: a string that starts before the clip loses its
// leading clusters. Cut, not elided -- a clip is not a shortage of room and
// an ellipsis would be qtty inventing a character nobody drew.
//
// A wide cluster straddling the edge is kept whole where the cell past it is
// blank, under-clip rather than lose a glyph: a label's room in pixels may be
// half a cell short of its text. Where something is drawn there it is not, and
// the half inside is blank: a field of Chinese lost its bracket, and a scrolled
// area the border at its side.
void CellPaintEngine::place_run(TextRun &run, int col, int row,
                                const std::optional<QRect> &clip) {
	CellBuffer &buf = dev_->buffer();
	const QVector<QString> clusters = to_clusters(run.text);
	int first = -1, end = col, x = col;
	for (const QString &cl : clusters) {
		const int w = cluster_width(cl);
		if (!clip || (x + w - 1 >= clip->left() && x <= clip->right())) {
			if (first < 0) first = x;
			end = x + w;
		}
		x += w;
	}
	run.col = first < 0 ? col : first;
	run.cells = first < 0 ? 0 : end - first;
	// A cell more each way, since a write over half of a wide pair clears
	// the other half.
	run.under.clear();
	run.under_at = qMax(0, run.col - 1);
	const int under_end = qMin(buf.cols(), run.col + run.cells + 1);
	if (run.cells && row >= 0 && row < buf.rows())
		for (int i = run.under_at; i < under_end; ++i)
			run.under.append(buf.at(i, row));
	x = col;
	for (const QString &cl : clusters) {
		const int w = cluster_width(cl);
		if (run.cells && x >= run.col && x + w <= run.col + run.cells
		    && x + w <= buf.cols()) {
			if (clip && w == 2 && (x < clip->left() || x + 1 > clip->right())) {
				const bool before = x < clip->left();
				if (buf.at(before ? x : x + 1, row).ch != QStringLiteral(" ")) {
					buf.put_cluster(before ? x + 1 : x, row, QStringLiteral(" "),
					                Color(), Color(), run.attrs);
					x += w;
					continue;
				}
			}
			for (int i = 0; i < w; ++i) settle_edge(buf.at(x + i, row));
			const Attrs had = buf.at(x, row).attrs & Attrs(Attr::Reverse);
			// Blended per cell, so a translucent string over two different
			// grounds reads as two colours rather than one.
			const Color under = buf.at(x, row).bg;
			const Color use = ink_over(text_on(run.color, under), run.alpha, under);
			buf.put_cluster(x, row, cl, use, Color(), run.attrs | had);
		}
		x += w;
	}
	if (run.band >= 0 && run.cells)
		text_bands_[run.band] = TextBand{text_bands_[run.band].band, row,
		                                 run.col, run.col + run.cells - 1};
}

// The whole line again, now that it has one run more. The runs are sorted by
// the pixel Qt gave them, those that touch are set in adjacent cells, and
// each such stretch keeps the edge it was aligned to: Arabic is narrower or
// wider in pixels than in cells by its letters, so only one edge can be
// right, and it is the one nearer the clip's.
void CellPaintEngine::lay_line(int row, const std::optional<QRect> &clip) {
	CellBuffer &buf = dev_->buffer();
	for (int i = int(line_.size()) - 1; i >= 0; --i) {
		TextRun &r = line_[i];
		for (int k = 0; k < r.under.size(); ++k)
			buf.at(r.under_at + k, row) = r.under.at(k);
		r.under.clear();
	}
	// APPENDED, and not sized by the constructor and filled in. GCC 14.2 at
	// -Os with QT_NO_DEBUG, which is how this library ships, read that
	// vector's size() back as 0 -- its ipa-modref pass, gone under
	// -fno-ipa-modref and under clang, with nothing from UBSan -- and every
	// line with Arabic in it was drawn as nothing at all.
	QVector<int> order;
	order.reserve(line_.size());
	for (int i = 0; i < int(line_.size()); ++i) order.append(i);
	std::stable_sort(order.begin(), order.end(), [this](int a, int b) {
		return line_.at(a).x < line_.at(b).x;
	});
	const qreal cw = GridMetrics::cw();
	const int left = clip ? clip->left() : 0;
	const int right = clip ? clip->right() + 1 : buf.cols();
	int taken = std::numeric_limits<int>::min();
	for (int i = 0; i < order.size(); ) {
		// One run always, so that the loop ends whatever a transform made
		// of the positions: nothing is less than a NaN.
		int j = i, cells = 0;
		qreal end = line_.at(order.at(i)).x;
		do {
			end = qMax(end, line_.at(order.at(j)).end);
			cells += text_cells(line_.at(order.at(j)).text);
			++j;
		} while (j < order.size() && line_.at(order.at(j)).x - end < cw / 2);
		const qreal start = line_.at(order.at(i)).x;
		const qreal room_l = start - left * cw, room_r = right * cw - end;
		const bool starts_right = line_.at(order.at(j - 1)).rtl;
		const bool in_l = room_l > -cw / 2, in_r = room_r > -cw / 2;
		bool by_right = room_r < room_l;
		if (in_l && in_r && room_l < cw && room_r < cw) by_right = starts_right;
		else if (in_l != in_r) by_right = in_r;
		int col = by_right ? qRound(end / cw) - cells : qRound(start / cw);
		if (in_l && in_r) {
			// It fits in pixels, so it was meant to be seen whole. Where the
			// cells do not, what is lost is the end and not the beginning,
			// which for right-to-left text is on the left.
			if (col + cells > right) col = right - cells;
			if (col < left && !(cells > right - left && starts_right))
				col = left;
		}
		col = qMax(col, taken);
		for (; i < j; ++i) {
			TextRun &r = line_[order.at(i)];
			const int w = text_cells(r.text);
			place_run(r, col, row, clip);
			col += w;
		}
		taken = col;
	}
}

// While a segment sink is set these four draw nothing. A segment's OUTLINE
// arrives as four lines beside the filled polygon, and QLCDNumber's frame as
// rects and lines, so a sink that recorded only polygons and let the rest
// through would leave the noise this exists to remove.
// A rectangle that is still one once it is turned. fill_rectf() works in the
// bounding rectangle, which at thirty degrees is another shape altogether:
// the hour marks of Qt's analogclock came out as squares.
void CellPaintEngine::rect(const QRectF &r) {
	const bool upright = (qFuzzyIsNull(xf_.m12()) && qFuzzyIsNull(xf_.m21()))
	                  || (qFuzzyIsNull(xf_.m11()) && qFuzzyIsNull(xf_.m22()));
	if (upright) {
		std::optional<CellPaintDevice::Edge> e;
		if (brush_.style() != Qt::NoBrush)
			e = begin_edge(xf_.mapRect(r).normalized().translated(dev_->origin));
		fill_rectf(r);
		end_edge(e);
		return;
	}
	const QPointF corners[4] = { r.topLeft(), r.topRight(),
	                             r.bottomRight(), r.bottomLeft() };
	drawPolygon(corners, 4, OddEvenMode);
}

void CellPaintEngine::drawRects(const QRectF *r, int n) { if (segment_sink_) return; for (int i = 0; i < n; ++i) rect(r[i]); }
void CellPaintEngine::drawRects(const QRect *r, int n)  { if (segment_sink_) return; for (int i = 0; i < n; ++i) rect(QRectF(r[i])); }
void CellPaintEngine::drawLines(const QLineF *l, int n) { if (segment_sink_) return; for (int i = 0; i < n; ++i) pen_line(l[i]); }
void CellPaintEngine::drawLines(const QLine *l, int n)  { if (segment_sink_) return; for (int i = 0; i < n; ++i) pen_line(QLineF(l[i])); }

// A POINT IS A DOT, where a curve's are. Qt's own answer for an engine that has
// none is a rectangle a pixel square, and a rectangle's ground is a cell: one
// red pixel was a red block, and the dotted grid of designer's form was a slab
// with stripes in it. As wide as the pen, which is how a scatter is drawn.
//
// ONE IN THE COLOUR OF WHAT IT STANDS ON is no mark. QWizard ends its ruler
// with a pixel of the palette's Base, to round the line off, and a line's
// colours are the terminal's own: each page had a dot at its right edge.
void CellPaintEngine::drawPoints(const QPointF *points, int count) {
	if (segment_sink_) return;
	const std::optional<QRect> clip = clip_cells();
	if (clip && clip->isEmpty()) return;
	const QColor pen = pen_ink();
	const Color ground = bg_for(qRgb(pen.red(), pen.green(), pen.blue()));
	const CellBuffer &buf = dev_->buffer();
	for (int i = 0; i < count; ++i) {
		const QPointF at = xf_.map(points[i]) + QPointF(dev_->origin);
		const QPoint cell(int(std::floor(in_reach(at.x() / GridMetrics::cw()))),
		                  int(std::floor(in_reach(at.y() / GridMetrics::ch()))));
		if (QRect(0, 0, buf.cols(), buf.rows()).contains(cell)
		    && buf.at(cell.x(), cell.y()).bg == ground) continue;
		dash_begin(0);
		stroke_dots(at, at + QPointF(0.5, 0), clip);
	}
}

void CellPaintEngine::drawPoints(const QPoint *points, int count) {
	QVarLengthArray<QPointF, 256> at;
	for (int i = 0; i < count; ++i) at.append(QPointF(points[i]));
	drawPoints(at.constData(), int(at.size()));
}

// Whether a path is nothing but upright rectangles with no two overlapping,
// and which. Overlapping ones are a hole or a union, which the scanline is
// for.
static bool separate_rects(const QPainterPath &path, const QTransform &xf,
                           QVector<QRectF> *out) {
	if (xf.type() > QTransform::TxScale || path.elementCount() > 5 * 32)
		return false;
	for (const QPolygonF &p : path.toSubpathPolygons(QTransform())) {
		const QRectF r = p.boundingRect();
		if (p.size() != 5 || !p.isClosed() || r.isEmpty()) return false;
		for (int i = 0; i < 4; ++i) {
			const QPointF d = p.at(i + 1) - p.at(i);
			if (!qFuzzyIsNull(d.x()) && !qFuzzyIsNull(d.y())) return false;
			if (qFuzzyIsNull(d.x()) && qFuzzyIsNull(d.y())) return false;
		}
		for (const QRectF &had : std::as_const(*out))
			if (had.intersects(r)) return false;
		out->append(r);
	}
	return !out->isEmpty();
}

// Solid-brush paths are fills -- this is how QTextLayout paints selection
// regions (section 17.2) -- and brushless ones are strokes. Both were the
// bounding rectangle: a fill of the box around the shape, or box() drawn round
// it. QPainter::drawEllipse and QPainter::drawArc arrive here, so a circle was
// a rectangle and an arc was a rectangle.
//
// Flattened THROUGH the transform rather than before it. QPainterPath decides
// how finely to subdivide a curve from the size of the thing it is
// subdividing, so flattening in logical coordinates and mapping afterwards
// makes a path that is scaled up come out as visible straight runs.
// A PATH WITH ITS SMALL ROUNDED CORNERS MADE SQUARE ONES, or nothing where
// that leaves a curve in it. Within a cell or two the curve is a dot beside
// the rules it joins, or takes the corner's place: a box with
// `border-radius: 4px`, as half the style sheets there are have it, stood open
// at all four. Led on to where they meet, its two ends are a corner as any two
// rules are.
//
// Only what is a box's: a quarter turn between two lines of the path, or the
// half of one by itself, which is how Qt draws each side of a sheet's border.
// Without a line it is an ellipse.
static std::optional<QPainterPath> squared(const QPainterPath &path) {
	const int n = path.elementCount();
	const qreal cw = GridMetrics::cw(), ch = GridMetrics::ch();
	const bool lone = n == 4 && path.elementAt(1).type == QPainterPath::CurveToElement;
	const auto level = [](const QPointF &d) {
		return d.x() != 0 && std::abs(d.y()) <= 0.02 * std::abs(d.x());
	};
	const auto upright = [](const QPointF &d) {
		return d.y() != 0 && std::abs(d.x()) <= 0.02 * std::abs(d.y());
	};
	bool lines = lone;
	QPainterPath out;
	for (int i = 0; i < n; ++i) {
		const QPainterPath::Element e = path.elementAt(i);
		if (e.type == QPainterPath::MoveToElement) { out.moveTo(e); continue; }
		const QPointF a = out.currentPosition();
		if (e.type == QPainterPath::LineToElement) {
			lines = lines || QPointF(e) != a;
			out.lineTo(e);
			continue;
		}
		if (i + 2 >= n) return std::nullopt;
		const QPointF c2 = path.elementAt(i + 1), b = path.elementAt(i + 2);
		const QPointF leaves = QPointF(e) - a, comes = b - c2, off = b - a;
		i += 2;
		if (std::abs(off.x()) > 2 * cw || std::abs(off.y()) > ch)
			return std::nullopt;
		if (level(leaves) && upright(comes)) {
			out.lineTo(b.x(), a.y());
			out.lineTo(b);
		} else if (upright(leaves) && level(comes)) {
			out.lineTo(a.x(), b.y());
			out.lineTo(b);
		} else if (lone && (level(leaves) || upright(leaves)
		                    || level(comes) || upright(comes))) {
			// The side it belongs to, from the corner on: half the turn
			// covers sin 45 of the way there. A cell and a half of it, so
			// that it is seen to leave the corner's own cell.
			const bool first = level(leaves) || upright(leaves);
			const QPointF end = first ? a : b, way = (first ? b : a) - end;
			const QPointF to = (level(leaves) || level(comes)
			    ? QPointF(way.x(), 0) : QPointF(0, way.y())) / std::sqrt(0.5);
			const qreal had = std::max(std::abs(to.x()), std::abs(to.y()));
			const qreal least = 1.5 * (to.x() != 0 ? cw : ch);
			if (had <= 0) return std::nullopt;
			out = QPainterPath(end + to);
			out.lineTo(end + to - to / had * std::max(had, least));
		} else {
			return std::nullopt;
		}
	}
	if (!lines) return std::nullopt;
	return out;
}

// Whether a path of lines is an upright rectangle and nothing more.
static bool is_its_bounds(const QPainterPath &path) {
	const QRectF r = path.boundingRect();
	const auto at = [](qreal a, qreal b) { return std::abs(a - b) < 0.01; };
	if (r.isEmpty() || !at(path.elementAt(0).x, path.currentPosition().x())
	    || !at(path.elementAt(0).y, path.currentPosition().y())) return false;
	for (int i = 1; i < path.elementCount(); ++i) {
		const QPointF a = path.elementAt(i - 1), b = path.elementAt(i);
		if (path.elementAt(i).type != QPainterPath::LineToElement) return false;
		if (!(at(a.x(), b.x()) && (at(a.x(), r.left()) || at(a.x(), r.right())))
		    && !(at(a.y(), b.y()) && (at(a.y(), r.top()) || at(a.y(), r.bottom()))))
			return false;
	}
	return true;
}

void CellPaintEngine::drawPath(const QPainterPath &path) {
	if (segment_sink_) return;
	const std::optional<QRect> clip = clip_cells();
	if (clip && clip->isEmpty()) return;
	const QPointF origin(dev_->origin);
	// ROUND AND SMALLER THAN A CELL is a dot: a list's bullet, a status lamp.
	// The brush says whether it is full or a ring.
	bool round = false;
	for (int i = 0; i < path.elementCount() && !round; ++i)
		round = path.elementAt(i).type == QPainterPath::CurveToElement;
	const bool full = brush_.style() != Qt::NoBrush;
	std::optional<QPainterPath> box;
	if (round && pen_.style() != Qt::NoPen && xf_.type() <= QTransform::TxTranslate)
		box = squared(path);
	std::optional<CellPaintDevice::Edge> e;
	if (round && !full) {
		QRectF of = path.boundingRect();
		if (box) of |= box->boundingRect();
		const QRectF m = xf_.mapRect(of).translated(origin);
		if (m.width() <= 4 * GridMetrics::cw() && m.height() <= 2 * GridMetrics::ch())
			e = begin_edge(m, true);
	}
	if (round && (full || pen_.style() != Qt::NoPen)
	    && mark_glyph(path.boundingRect(), full ? Mark::Dot : Mark::Ring, clip)) {
		end_edge(e);
		return;
	}
	if (brush_.style() != Qt::NoBrush) {
		// A path too thin to cover a cell centre is what fill_rectf()'s thin
		// branch exists for -- a caret, a rule, a hairline -- and the scanline
		// cannot represent it: no cell centre is inside, so it would draw
		// nothing where this used to colour a blank cell. Kept on the old road
		// for exactly that case, which is also the only case where the
		// bounding rectangle and the shape are the same thing by construction.
		QVector<QRectF> rects;
		if (is_thin(path.boundingRect())) {
			fill_rectf(path.boundingRect());
		} else if (separate_rects(path, xf_, &rects)) {
			// A path that IS rectangles is filled as they are, its edges
			// rounded to cells. Qt spells a selection so as soon as the
			// line has right-to-left text in it, and the scanline below,
			// which takes every cell a shape touches, gave it one cell too
			// many: a field's text starts two pixels into a cell.
			for (const QRectF &r : std::as_const(rects)) fill_rectf(r);
		} else {
			for (const QPolygonF &poly : path.toFillPolygons(xf_))
				fill_polygon(poly.translated(origin),
				             path.fillRule() == Qt::WindingFill, clip);
		}
	}
	if (box && is_its_bounds(*box)) {
		// A box is one, as drawRect() has it.
		const QBrush had = std::exchange(brush_, QBrush(Qt::NoBrush));
		fill_rectf(box->boundingRect());
		brush_ = had;
	} else if (box)
		for (const QPolygonF &poly : box->toSubpathPolygons())
			for (int i = 0; i + 1 < poly.size(); ++i)
				line(QLineF(poly.at(i), poly.at(i + 1)));
	else if (pen_.style() != Qt::NoPen)
		for (const QPolygonF &poly : path.toSubpathPolygons(xf_))
			stroke_polyline(poly.translated(origin), false, clip);
	end_edge(e);
}

// WHAT A PICTURE'S PIXELS SAY and not whose they are. Its key decides whether
// a frame differs from the last and whether the terminal has the picture, and a
// QPixmap's own changes with every copy: a part cut out of a sheet, a QImage, a
// pixmap scaled in paintEvent() were each a new picture at every frame, so a
// program standing still sent them for ever.
static quint64 pixels_key(const QPixmap &pm) {
	QImage img = pm.toImage();
	if (img.depth() != 32)                     // others pad their rows
		img = img.convertToFormat(QImage::Format_ARGB32_Premultiplied);
	const quint64 of = content_hash(img.constBits(), size_t(img.sizeInBytes()))
	                 ^ (quint64(img.width()) << 32);
	return of ? of : 1;                        // 0 is no key
}

// As the transform and the opacity have it, `r` being where it is drawn, in
// pixels that fill the upright rectangle the turned one fits in.
static QPixmap as_painted(const QPixmap &pm, const QRectF &r, const QTransform &xf,
                          qreal opacity) {
	QPixmap out = pm;
	const double most = std::max({std::fabs(xf.m11()), std::fabs(xf.m12()),
	                              std::fabs(xf.m21()), std::fabs(xf.m22())});
	const auto none = [&](double v) { return std::fabs(v) < 1e-9 * most; };
	const auto sign = [&](double v) { return none(v) ? 0.0 : v < 0 ? -1.0 : 1.0; };
	const bool straight = none(xf.m12()) && none(xf.m21());
	const bool quarter = none(xf.m11()) && none(xf.m22());
	if (xf.isAffine() && (straight || quarter)) {
		// Mirrored or a quarter turned: the same pixels in other places.
		if (quarter || xf.m11() < 0 || xf.m22() < 0)
			out = pm.transformed(QTransform(sign(xf.m11()), sign(xf.m12()),
			                                sign(xf.m21()), sign(xf.m22()), 0, 0));
	} else {
		const QRectF at = xf.mapRect(r);
		// At the picture's own resolution where that is the finer, twice the
		// grid's at most.
		const double side = QLineF(xf.map(r.topLeft()), xf.map(r.topRight())).length();
		const double k = qMin(qBound(1.0, pm.width() / qMax(side, 1.0), 2.0),
		                      2048.0 / qMax(1.0, qMax(at.width(), at.height())));
		QImage turned(QSize(qMax(1, qRound(at.width() * k)),
		                    qMax(1, qRound(at.height() * k))),
		              QImage::Format_ARGB32_Premultiplied);
		turned.fill(Qt::transparent);
		QPainter p(&turned);
		p.setRenderHint(QPainter::SmoothPixmapTransform);
		p.setTransform(xf * QTransform::fromTranslate(-at.left(), -at.top())
		               * QTransform::fromScale(k, k));
		p.drawPixmap(r, pm, QRectF(pm.rect()));
		p.end();
		out = QPixmap::fromImage(turned);
	}
	if (opacity >= 1.0) return out;
	QImage faded(out.size(), QImage::Format_ARGB32_Premultiplied);
	faded.fill(Qt::transparent);
	QPainter p(&faded);
	p.setOpacity(opacity);
	p.drawPixmap(faded.rect(), out, out.rect());
	p.end();
	return QPixmap::fromImage(faded);
}

void CellPaintEngine::drawPixmap(const QRectF &r, const QPixmap &whole,
                                 const QRectF &sr) {
	if (segment_sink_) return;
	// The SOURCE rectangle: an application drawing one sprite out of an atlas
	// gets that sprite. Qt passes the whole pixmap for the forms without one.
	QRect part = sr.toRect();
	if (!part.isValid() || part == whole.rect()) part = QRect();
	picture(r, whole.cacheKey(), part, [&] {
		return part.isNull() || whole.isNull() ? whole : whole.copy(part);
	});
}

// Qt's own answer makes a pixmap of the image and draws that. The image's key
// is not asked: one laid over memory of the program's changes without it.
void CellPaintEngine::drawImage(const QRectF &r, const QImage &image,
                                const QRectF &sr, Qt::ImageConversionFlags flags) {
	if (segment_sink_) return;
	const QRect part = sr.toRect();
	picture(r, 0, QRect(), [&] {
		return QPixmap::fromImage(part.isValid() && part != image.rect()
		                              ? image.copy(part) : image, flags);
	});
}

void CellPaintEngine::picture(const QRectF &r, qint64 source, const QRect &part,
                              const std::function<QPixmap()> &pixels) {
	QRect c = to_cells(r);
	if (!c.isValid()) return;
	// Wholly outside the clip is nothing to draw. A partly-clipped placement
	// is left whole and CARRIES the clip, which the graphics tiers apply
	// (crop_placement, compose_halfblocks, the placeholders) -- the surface
	// path's rule, 8.502. This said the tiers crop every placement "to the
	// viewport already", and they crop only to the screen: a picture in a
	// list scrolled half out of its viewport was drawn over the widget below
	// it. Measured 2026-12-15 in BeerSSH with the chat example, a sticker
	// over the input line and the status line.
	std::optional<QRect> clip = clip_cells();
	if (clip && !clip->intersects(c)) return;
	if (const auto near = clip_cells(true, true); near && near->intersects(c))
		clip = near;
	const bool clipped = clip && !clip->contains(c);
	const qreal opacity = qBound(qreal(0), opacity_, qreal(1));
	if (opacity * 255 < 0.5) return;
	const bool changed = opacity < 1 || xf_.type() > QTransform::TxScale
	                     || xf_.m11() < 0 || xf_.m22() < 0;
	// Kept from frame to frame, since every frame draws it again: the key, and
	// the pixels where making them was work. Only a hurry: what is not there
	// is made again and is the same.
	struct Made { QPixmap pixels; quint64 key; };
	static thread_local QCache<QByteArray, Made> made(64 * 1024);     // KiB
	static thread_local bool registered = false;
	if (!registered) {
		registered = true;
		qAddPostRoutine([] { made.clear(); });
	}
	QByteArray from;
	if (source && xf_.isAffine()) {
		const qint64 of[] = {source, part.x(), part.y(), part.width(), part.height()};
		from.append(reinterpret_cast<const char *>(of), sizeof of);
		if (changed) {
			const double as[] = {xf_.m11(), xf_.m12(), xf_.m21(), xf_.m22(),
			                     r.width(), r.height(), opacity};
			from.append(reinterpret_cast<const char *>(as), sizeof as);
		}
	}
	QPixmap pm;
	quint64 key = 0;
	// One of the style's own icons goes by the name it was noted under, which
	// is what a terminal without pictures shows a glyph for.
	if (source && !changed && part.isNull() && standard_icon_of(quint64(source)) >= 0) {
		pm = pixels();
		key = quint64(source);
	} else if (const Made *had = from.isEmpty() ? nullptr : made.object(from)) {
		pm = had->pixels.isNull() ? pixels() : had->pixels;
		key = had->key;
	} else {
		pm = pixels();
		if (pm.isNull()) return;
		const bool worked = changed || !part.isNull();
		if (changed) {
			qCDebug(lc_render_trace, "a picture at cells %d,%d %dx%d is made for"
			        " its painter's transform and an opacity of %.2f", c.x(), c.y(),
			        c.width(), c.height(), opacity);
			pm = as_painted(pm, r, xf_, opacity);
		}
		key = pixels_key(pm);
		if (!from.isEmpty())
			made.insert(from, new Made{worked ? pm : QPixmap(), key},
			            worked ? 1 + pm.width() * pm.height() / 256 : 1);
	}
	if (pm.isNull()) return;
	// EVERY image is a placement, whatever its size. This gated on "two cells
	// or more in each direction" and substituted a glyph for anything smaller
	// -- section 8.6's "a picture is here" -- and the threshold was a guess at
	// a question this engine cannot answer.
	//
	// What the rule was reaching for is whether the thing is an ICON, whose
	// meaning is a shape too small to survive being made of cells, or a
	// PICTURE. Measured, the pixmap does not say: a 16x16 warning triangle is
	// 2 cells by 1 and an 82x19 dragged tab is 8 by 1, so neither cell extent
	// nor aspect separates them, and composed as mosaics neither is legible
	// as a shape. The question that CAN be answered is whether this terminal
	// can draw pictures at all -- which the BACKEND knows and this does not.
	// A rule applied where the information is not is a rule applied by guess.
	//
	// So the decision moves to where the answer lives, and nothing had to be
	// built for it: AnsiBackend already composes every placement as
	// half-blocks when the terminal has no graphics protocol, which is the
	// fallback tier running today for every such terminal. An icon now
	// reaches a graphics terminal as real pixels -- which is how every
	// terminal that can draw pictures shows a 16x16 icon -- and a text-only
	// one as the same mosaic the substitution drew, from the same numbers,
	// because the substitution's sampling moved into compose_halfblocks()
	// with it.
	//
	// Priced before it was done, on the encoders rather than on an opinion:
	// eight distinct 16x16 icons cost 11.2 KB of kitty uploads on the first
	// frame and 280 bytes of re-placement on every frame after, against
	// 12.3 KB for the one 48x48 severity icon the library already sends. The
	// whole toolbar is cheaper than one icon that was never in question.
	//
	// What the threshold did carry, and is kept: an image with no ink in it
	// at all draws nothing, rather than claiming a picture is there. The
	// alpha scan is skipped for a pixmap that has no alpha channel, which is
	// every photograph and every grab of a widget.
	if (pm.hasAlphaChannel()) {
		const QImage img = pm.toImage();
		bool any = false;
		const int sx = qMax(1, img.width() / 32), sy = qMax(1, img.height() / 32);
		for (int y = 0; y < img.height() && !any; y += sy)
			for (int x = 0; x < img.width(); x += sx)
				if (qAlpha(img.pixel(x, y)) >= 40) { any = true; break; }
		if (!any) return;
	}
	// A MARK STAMPED ON A PLOT, its ink within a cell both ways: a sample's dot
	// drawn once and laid at every reading. As a picture it was a pair of half
	// blocks over the curve it marks; it is dots, as the same mark drawn as a
	// fill is. A picture that small elsewhere is an icon, and stays one.
	const QRectF at = xf_.mapRect(r).translated(dev_->origin);
	if (fine_fills_ && at.width() <= 2 * GridMetrics::cw()
	    && at.height() <= GridMetrics::ch()
	    && stamp_dots(at, pm.toImage(), clip))
		return;
	CellImage tiled;                            // field by field: see 8.588
	tiled.key = key;
	tiled.cell_rect = c;
	tiled.pixmap = pm;
	tiled.drawn = xf_.mapRect(r).size().toSize().expandedTo(QSize(1, 1));
	if (clipped) {
		tiled.has_clip = true;
		tiled.clip = *clip;
		qCDebug(lc_render_trace,
		        "a picture at cells %d,%d %dx%d is shown only inside its"
		        " painter's clip, cells %d,%d %dx%d", c.x(), c.y(), c.width(),
		        c.height(), clip->x(), clip->y(), clip->width(), clip->height());
	}
	dev_->place(tiled);
}

// The colour of a stamp is that of its strongest ink and not its average: one
// that rings its dot in the plot's ground would come out dark. Ink matching
// a surface is that ring. False, with nothing drawn, for what is no mark: no
// ink but a surface's, or more of it than a cell holds.
bool CellPaintEngine::stamp_dots(const QRectF &at, const QImage &image,
                                 const std::optional<QRect> &clip) {
	const QImage img = image.convertToFormat(QImage::Format_ARGB32);
	QHash<QRgb, int> seen;
	QRgb ink = 0;
	int most = 0;
	int left = img.width(), right = -1, top = img.height(), bottom = -1;
	for (int y = 0; y < img.height(); ++y)
		for (int x = 0; x < img.width(); ++x) {
			const QRgb c = img.pixel(x, y);
			if (qAlpha(c) < 200) continue;
			if (role_of(c | 0xff000000u,
			            {QPalette::Window, QPalette::Base, QPalette::Button,
			             QPalette::AlternateBase}) != QPalette::NoRole) continue;
			left = qMin(left, x);
			right = qMax(right, x);
			top = qMin(top, y);
			bottom = qMax(bottom, y);
			const int n = ++seen[c];
			if (n <= most) continue;
			most = n;
			ink = c;
		}
	if (!most) return false;
	const double sx = at.width() / img.width(), sy = at.height() / img.height();
	const double wide = (right + 1 - left) * sx, tall = (bottom + 1 - top) * sy;
	if (wide > GridMetrics::cw()) return false;
	const double mid = at.top() + top * sy + tall / 2;
	const QPen had = pen_;
	pen_ = QPen(QColor(ink), qMax(1.0, tall));
	pen_.setCosmetic(true);                 // these are the device's pixels
	dash_begin(0);
	stroke_dots(QPointF(at.left() + left * sx, mid),
	            QPointF(at.left() + left * sx + wide, mid), clip);
	pen_ = had;
	return true;
}

// TILED, as ONE placement rather than one per tile. QPaintEngine's own
// implementation calls drawPixmap() for each tile, which is correct for a
// pixel canvas and wrong here in a way that is this file's own hazard:
// to_cells() rounds each EDGE, deliberately, so that a viewport or a panel
// snaps -- and a partial tile at the far edge is a strip a few pixels tall
// whose edges round into a cell row the strip does not touch.
//
// Measured against raster Qt. A 4x2-cell target tiled with an 8x8 pixmap
// produced four placements covering ELEVEN cells where raster paints eight:
// the bottom strip is 32x6 px at y 32..38, which is inside cell row 1, and
// its edges rounded to row 2 -- a row starting at y 38. A 2x1-cell target
// came out over four cells against raster's two, and twice named the same
// cell rect with different contents. Over-coverage, which fill_polygon()'s
// own comment calls worse than losing content, because a reader cannot tell
// which half is which.
//
// Who reaches it: an application calling QPainter::drawTiledPixmap in its
// own paintEvent. NOT a texture brush -- measured, a QBrush holding a
// pixmap is resolved to one cell colour by brush_cell() and makes no
// placement, which is design.md's rule for a gradient or texture brush.
// Nothing in the library calls this either.
//
// Composed first, then placed once. The tiling is Qt's own -- a raster
// QPainter on the composite, so the offset, the wrap and a tile larger than
// the target are its answers rather than a second implementation of them --
// and the placement's rect is the target the caller named, which is the rect
// whose rounding the caller can predict. One upload instead of one per tile
// is the cheaper answer as well: the four above become one.
void CellPaintEngine::drawTiledPixmap(const QRectF &r, const QPixmap &pm,
                                      const QPointF &offset) {
	if (segment_sink_) return;
	const QRectF rn = r.normalized();
	// Nothing to tile into, and nothing to tile with. A zero-extent target
	// is the fill_rectf() case: Qt paints no pixels for it, so neither does
	// this.
	if (rn.width() <= 0 || rn.height() <= 0 || pm.isNull()) return;
	const QSize px = rn.size().toSize();
	if (px.isEmpty()) return;

	// CACHED ACROSS FRAMES, and this is not an optimisation. A placement's
	// `key` IS its pixmap's cacheKey -- cell.h says so, and
	// `CellImage::operator==` compares the key rather than the pixels
	// BECAUSE of that -- so a freshly composed pixmap gets a fresh key every
	// frame and two identical frames stop comparing equal. The frame loop
	// decides whether to present at all with
	// `frame.images != prev_->images` (compositor.cpp), so the first version
	// of this function made an application with a tiled background re-present
	// every frame with nothing moving, and re-upload the whole composite each
	// time on a graphics terminal. Measured: three identical frames gave
	// three different keys where a plain drawPixmap gives one.
	//
	// Keyed on what the composite is a function of -- the source pixmap's
	// own cacheKey, the target size and the offset -- so the same tiling
	// hands back the same QPixmap and therefore the same key. `Compositor`
	// builds a CellPaintDevice per frame, so the cache cannot live on the
	// engine.
	//
	// Two entries, which is one more than the steady state: an application
	// has one tiled background and paints it at one size. Bounded by the
	// target rect, which is bounded by the widget being painted.
	//
	// thread_local rather than static, and the honest reason is smaller than
	// the one written here first: nothing in this library starts a thread and
	// a paint event reaches this on the GUI thread, so `static` would do.
	// thread_local costs nothing and removes the question, which is worth one
	// keyword and is not the same as a thread-safety guarantee -- the post
	// routine below runs on the thread Qt destroys the application on, so a
	// cache populated anywhere else would not be cleared by it.
	//
	// Cleared through qAddPostRoutine so the pixmaps go when the application
	// does rather than at static destruction order. The first version of this
	// comment said a QPixmap outliving QGuiApplication is "a crash at exit
	// rather than a leak", and that was asserted rather than measured: the
	// same program with and without the routine exits 0 on the offscreen
	// platform, holding a pixmap in a static past the application. Whether a
	// platform with a native pixmap backend differs was not measured, so the
	// line stays for the reason that IS measured.
	struct Tiling {
		qint64 src = 0;
		QSize size;
		QPointF offset;
		QPixmap composed;
	};
	static thread_local QVector<Tiling> cache;
	static thread_local bool registered = false;
	if (!registered) {
		registered = true;
		qAddPostRoutine([] { cache.clear(); });
	}
	for (int i = 0; i < cache.size(); ++i) {
		const Tiling &t = cache[i];
		if (t.src != pm.cacheKey() || t.size != px || t.offset != offset)
			continue;
		drawPixmap(rn, t.composed, QRectF(t.composed.rect()));
		return;
	}
	QPixmap composed(px);
	composed.fill(Qt::transparent);
	{
		QPainter into(&composed);
		into.drawTiledPixmap(QRect(QPoint(0, 0), px), pm, offset);
	}
	if (cache.size() >= 2) cache.removeFirst();
	cache.append({pm.cacheKey(), px, offset, composed});
	drawPixmap(rn, composed, QRectF(composed.rect()));
}

// The MODE, which this took and ignored. Qt sends a polyline, an odd-even
// polygon, a winding polygon and a convex polygon through one entry point and
// says which by the third argument; this passed outline_only = true for all
// four, so QPainter::drawPolyline came out as a closed box and a filled
// polygon drew no fill at all.
//
// The pen and the brush are honoured here rather than left to QPainter,
// because QPainter does not filter this call: QPainter::drawPolygon hands the
// engine the points whatever the pen and brush are, and the engine is what
// decides that Qt::NoPen means no outline.
void CellPaintEngine::drawPolygon(const QPointF *pts, int n, PolygonDrawMode mode) {
	if (n < 2) return;
	if (segment_sink_) {
		// Recording, not drawing. The bounding box is all a seven-segment
		// decode needs, and it is taken in mapped coordinates so that the
		// geometry is the one Qt actually laid out.
		QRectF b(xf_.map(pts[0]), xf_.map(pts[0]));
		for (int i = 1; i < n; ++i) {
			const QPointF m = xf_.map(pts[i]);
			b.setLeft(qMin(b.left(), m.x()));
			b.setRight(qMax(b.right(), m.x()));
			b.setTop(qMin(b.top(), m.y()));
			b.setBottom(qMax(b.bottom(), m.y()));
		}
		segment_sink_->append(b);
		return;
	}
	const std::optional<QRect> clip = clip_cells();
	if (clip && clip->isEmpty()) return;
	QPolygonF p;
	p.reserve(n);
	for (int i = 0; i < n; ++i) p << xf_.map(pts[i]) + QPointF(dev_->origin);
	const bool closed = mode != PolylineMode;
	// Fill first, then stroke. The fill writes whole cells and would erase an
	// outline drawn before it; the stroke writes only the glyph and leaves the
	// background the fill put there, which is how a filled shape keeps both.
	if (closed && brush_.style() != Qt::NoBrush) {
		// A border with a light and a dark side has mitred edges.
		auto e = begin_edge(p.boundingRect());
		fill_polygon(p, mode == WindingMode, clip);
		end_edge(e);
	}
	if (pen_.style() != Qt::NoPen) stroke_polyline(p, closed, clip);
}

// Is `role` one of the surfaces a widget sits ON, as opposed to something
// drawn over one? The distinction decides what an unthemed fill means: a
// surface the theme has not coloured is the terminal's own background and is
// erased, while a selection the theme has not coloured still has to be
// visible.
static bool is_surface_role(QPalette::ColorRole role) {
	return role == QPalette::Window || role == QPalette::Base
	    || role == QPalette::Button || role == QPalette::AlternateBase;
}

// A translucent BRUSH laid over one cell's ground: the cell's glyph and its
// colour are left alone, and the ground becomes the mix.
//
// One function because two fills need it and disagreed: fill_rectf() blended
// and fill_polygon() wrote the brush's colour opaque, so a chart's rain area
// at 60 of 255 came out solid cyan over the plot -- bbq-predictor's, 8.800 --
// where the same wash as a rectangle was a tint.
//
// A ground that is not a concrete colour is the terminal's own. Where the
// terminal has said what that is (OSC 11) the mix is taken against it, which
// is what the desktop shows; where it has not, the shade is laid down opaque
// as it always was, visible rather than guessed at.
static void wash(Cell &cell, const QColor &src, int alpha, const Color &opaque,
                 const std::optional<QRgb> &terminal_ground) {
	QRgb d;
	if (cell.bg.kind() == Color::Rgb) d = cell.bg.value();
	else if (cell.bg.kind() == Color::Default && terminal_ground) d = *terminal_ground;
	else { cell.bg = opaque; return; }
	auto mix = [alpha](int sv, int dv) { return (sv * alpha + dv * (255 - alpha)) / 255; };
	cell.bg = Color::rgb(qRgb(mix(src.red(), qRed(d)), mix(src.green(), qGreen(d)),
	                          mix(src.blue(), qBlue(d))));
}

// Can wash() mix over `under`, or would it lay the shade down opaque?
static bool can_mix(const Color &under, const std::optional<QRgb> &terminal_ground) {
	return under.kind() == Color::Rgb
	    || (under.kind() == Color::Default && terminal_ground);
}

// IN A PLOT, A FAINT SHADE OVER A GROUND NOTHING CAN MIX WITH IS LEFT OUT.
// Of the two things a cell can show there -- the ground untouched, or the
// shade opaque -- the true mix is nearer the ground below half its alpha
// and nearer the shade above, whatever the ground is; so below half, the
// ground is the better answer. Measured in bbq-predictor's forecast graph
// under tmux, which reports no background (8.800): the chance of rain at
// 60 of 255 came out a solid block over the rain bars it shades, and the
// spread behind the temperature solid blocks along the curve.
//
// A shape so left out is not nothing: where it was an area it is outlined,
// outline_left_out(), since in a plot an area is data too.
//
// Only in a plot, where what a shade lies over is data and the shade is
// the lesser thing. A widget's overlay -- beerssh's drop zone at 0.35, its
// strip at 0.22 -- is the signal itself, and keeps the visible fallback.
static bool left_out(bool in_plot, int alpha, const Color &under,
                     const std::optional<QRgb> &terminal_ground) {
	return in_plot && alpha * 2 < 255 && !can_mix(under, terminal_ground);
}

// An area whose shade had to be left out, as its edge: in the shade's own
// colour, in the cells where there was nothing to mix it with. The whole
// shape vanished before, and in bbq-predictor's graph it was the rain.
// An area, and so one that covers some cell whole. A band thinner than that,
// as the spread behind a curve is, would be a second curve.
void CellPaintEngine::outline_left_out(const QPolygonF &device_px,
                                       const std::optional<QRect> &clip) {
	qCDebug(lc_render_trace, "a shade of %d in 255 over a ground the terminal"
	        " has not reported is drawn as its outline, %.0fx%.0f px",
	        brush_colour(brush_).alpha(), device_px.boundingRect().width(),
	        device_px.boundingRect().height());
	const QPen had = pen_;
	const qreal strength = opacity_;
	QColor ink = brush_colour(brush_);
	ink.setAlpha(255);
	pen_ = QPen(ink, 1);
	opacity_ = 1;
	bare_only_ = true;
	stroke_polyline(device_px, true, clip);
	bare_only_ = false;
	opacity_ = strength;
	pen_ = had;
}

// The terminal's own background where it has said, for wash().
static std::optional<QRgb> terminal_ground() {
	const Capabilities can = capabilities();
	if (!can.background_known || !can.background.isValid()) return std::nullopt;
	return can.background.rgb();
}

// A shape that fits inside a cell both ways, drawn as the character that looks
// like it (project.md 8.856). Its ground is a whole cell, so filled as one an
// HTML list's bullet was a block, or on a dark ground nothing. The character
// and not a picture where the terminal has those too: it is in the terminal's
// own font beside the text it belongs to, and is copied with it.
//
// False, with nothing drawn, for what is no such mark, for a cell that has
// something in it already, and in a plot, whose marks are dots.
bool CellPaintEngine::mark_glyph(const QRectF &r, Mark kind,
                                 const std::optional<QRect> &clip) {
	if (fine_fills_ || comp_ == QPainter::CompositionMode_Clear) return false;
	const QRectF m = xf_.mapRect(r.normalized()).translated(dev_->origin);
	const double cw = GridMetrics::cw(), ch = GridMetrics::ch();
	const double least = qMin(m.width(), m.height()),
	             most = qMax(m.width(), m.height());
	// Three pixels at least, a colour dialog's swatches being two; and as wide
	// as it is tall, or nearly, since a dash is not a dot.
	if (least < 3 || most > 1.5 * least || m.width() > cw || m.height() >= ch)
		return false;
	const QColor drawn = kind == Mark::Ring ? pen_.color() : brush_colour(brush_);
	const int alpha = qBound(0, int(drawn.alpha() * opacity_ + 0.5), 255);
	if (alpha == 0) return false;
	const QPoint at(qFloor(m.center().x() / cw), qFloor(m.center().y() / ch));
	CellBuffer &b = dev_->buffer();
	if (at.x() < 0 || at.y() < 0 || at.x() >= b.cols() || at.y() >= b.rows())
		return true;
	if (clip && !clip->contains(at)) return true;
	Cell &cell = b.at(at.x(), at.y());
	if (cell.ch != QLatin1String(" ")) return false;
	// A surface's colour is a hole punched in something, not a mark.
	if (role_of(drawn.rgba(), {QPalette::Window, QPalette::Base,
	                           QPalette::Button, QPalette::AlternateBase})
	    != QPalette::NoRole)
		return false;
	const bool large = m.width() >= 0.75 * cw;
	const QString glyph =
	    kind == Mark::Square ? (large ? QStringLiteral("■") : QStringLiteral("▪"))
	    : kind == Mark::Ring ? (large ? QStringLiteral("○") : QStringLiteral("◦"))
	                         : (large ? QStringLiteral("●") : QStringLiteral("•"));
	const TextStyle style = text_style_for(drawn.rgba());
	const Color bg = cell.bg;
	b.set_glyph(at.x(), at.y(), glyph);
	b.at(at.x(), at.y()).fg = ink_over(style.color, alpha, bg);
	dev_->marked(at);
	return true;
}

// A rect covering less than half a cell in either direction: a caret, a rule,
// a hairline. to_cells() cannot represent it, since it rounds every extent up
// to at least one whole cell.
bool CellPaintEngine::is_thin(const QRectF &r) const {
	// Its caller normalises, for the reason to_cells() records. Unnormalised
	// this would be wrong in a way worth naming: `m.width() * 2 < cw` is
	// true of every negative number, so a reversed rect of any size would
	// read as thin.
	const QRectF m = xf_.mapRect(r).translated(dev_->origin);
	return m.width() * 2 < GridMetrics::cw() || m.height() * 2 < GridMetrics::ch();
}

// Fill classification (sections 6 and 17.2). The brush colour is matched back to
// the palette role that produced it, and the role is resolved through the
// active CellTheme -- theme() is the single source for what a cell is
// coloured, not QGuiApplication::palette().
//
// A surface role the theme leaves at Color::Default erases to the terminal's
// own background, which is what CellTheme::terminal_default() means and is the
// behaviour this replaced. A themed surface paints. A non-surface role the
// theme does not name, and any colour with no role behind it at all, keeps the
// application's own colour -- that is how a selection reaches the cells under
// the default theme, and how Channel B output reaches them at all.
// A filled rectangle ending where it ends, to an eighth of a cell: a bar
// standing on a baseline by its top, one lying along an axis by its end.
//
// ONE AXIS IS FINE AND THE OTHER WHOLE CELLS, the length and the thickness,
// since a cell holds one glyph and the blocks divide it one way at a time.
// Much longer one way than the other says which. A short bar says nothing,
// two cells wide and one tall being the least of a row of columns or the
// least of a column of rows, and goes as the last plain one of its plot did.
//
// The near end is a block of the bar's colour on the ground that was there.
// The far one is the same glyph reversed: the blocks fill a cell from below
// and from the left, and there is none for the other two sides.
void CellPaintEngine::fill_bar(const QRectF &m, const Cell &body,
                               const std::optional<QRect> &clip) {
	CellBuffer &buf = dev_->buffer();
	const double cw = GridMetrics::cw(), ch = GridMetrics::ch();
	const double wide = m.width() / cw, tall = m.height() / ch;
	// Next to nothing one way is a line somebody filled, as an axis often
	// is, when it is long; and when it is short a bar of nearly nought,
	// whose length is the side that is nearly nothing.
	const bool thin = qMin(wide, tall) < 0.2;
	const double longer = qMax(wide, tall);
	if (!thin && longer >= 2 && longer >= 3 * qMin(wide, tall))
		bars_lie_ = wide > tall;
	const bool lies = thin ? (longer > 6 ? wide > tall : wide < tall) : bars_lie_;
	if (thin && longer > 6) {
		const QPen had = pen_;
		const QTransform at = xf_;
		const QPoint origin = dev_->origin;
		pen_ = QPen(brush_colour(brush_));
		xf_ = QTransform();
		dev_->origin = QPoint();
		if (lies) line(QLineF(m.left(), m.center().y(), m.right(), m.center().y()));
		else      line(QLineF(m.center().x(), m.top(), m.center().x(), m.bottom()));
		pen_ = had;
		xf_ = at;
		dev_->origin = origin;
		return;
	}
	const double unit = lies ? cw : ch, across = lies ? ch : cw;
	const double from = (lies ? m.left() : m.top()) / unit;
	const double to = (lies ? m.right() : m.bottom()) / unit;
	const double side_a = (lies ? m.top() : m.left()) / across;
	const double side_b = (lies ? m.bottom() : m.right()) / across;
	// The thickness: the cells it covers more than half of, and one always.
	int first = qRound(side_a), last = qRound(side_b) - 1;
	if (last < first) first = last = int(std::floor((side_a + side_b) / 2));
	// LESS THAN HALF OF THE ONE CELL IT HAS, AND THAT CELL HOLDS SOMETHING:
	// the rule fill_rectf() keeps for any thin fill, that a mark which does
	// not cover a cell cannot stand for it and does not erase what is there.
	// The bar's own ends below already give way to a label; its body took
	// the cell whole. bbq-predictor's day strip is five pixels of a
	// nineteen-pixel row and its hour labels sit under it on the desktop,
	// so here they shared a row and every label went (8.800).
	const bool slight = first == last && side_b - side_a < 0.5;
	const int limit = lies ? buf.cols() : buf.rows();
	const int begin = qMax(0, int(std::floor(from + 1e-6)));
	const int end = qMin(limit - 1, int(std::ceil(to - 1e-6)) - 1);
	for (int i = begin; i <= end; ++i) {
		const double lo = qMax(from - i, 0.0), hi = qMin(to - i, 1.0);
		int eighths = qRound((hi - lo) * 8);
		// A trace still shows: something was measured and it was not nought.
		if (eighths == 0 && to - from < 1.0) eighths = 1;
		if (eighths <= 0) continue;
		for (int k = first; k <= last; ++k) {
			const int x = lies ? i : k, y = lies ? k : i;
			if (x < 0 || y < 0 || x >= buf.cols() || y >= buf.rows()) continue;
			if (clip && !clip->contains(x, y)) continue;
			Cell &cell = buf.at(x, y);
			if (slight && cell.ch != QStringLiteral(" ") && !bar_end(cell))
				continue;
			if (eighths >= 8) {
				buf.fill(QRect(x, y, 1, 1), body);
				continue;
			}
			// Whether it is the top or the right end, where the block is the
			// bar; from the other side the block is what the bar leaves.
			const bool near_end = lies ? lo < 1e-6 : hi > 1 - 1e-6;
			const int block = near_end ? eighths : 8 - eighths;
			// Over a label the end is dropped rather than the label, and the
			// end that stands on an axis rather than the axis.
			if (cell.ch != QStringLiteral(" ") && !is_dots(cell.ch)
			    && !bar_end(cell) && (!near_end || !rule_arms(buf, x, y)))
				continue;
			const Color ground = cell.bg;
			cell = Cell{};
			cell.ch = QChar(char16_t(lies ? 0x2590 - block : 0x2580 + block));
			cell.bg = ground;
			cell.fg = body.bg;
			if (!near_end) cell.attrs |= Attr::Reverse;
		}
	}
}

// A TEXT CURSOR A PROGRAM DRAWS FOR ITSELF, `m` in its widget's pixels: a cell
// or the left edge of one, filled by the widget the keys go to, which takes an
// input method and has not said where its cursor is. A terminal's is one, and
// beerssh's is black on its white paper: the paper is the terminal's own here
// and mostly black, so there was no cursor at all.
static bool own_cursor(const QPainter *p, const QRectF &m) {
	const auto *const w = p ? dynamic_cast<const QWidget *>(p->device()) : nullptr;
	return w && w->hasFocus() && w->testAttribute(Qt::WA_InputMethodEnabled)
	    && m.width() < 1.5 * GridMetrics::cw() && m.height() < 1.5 * GridMetrics::ch()
	    && m.height() * 2 > GridMetrics::ch()
	    && w->inputMethodQuery(Qt::ImCursorRectangle).toRect()
	           == QRect(w->width() / 2, 0, 1, w->height());
}

void CellPaintEngine::fill_rectf(const QRectF &r, bool outline_only) {
	// NO EXTENT IS NOT A THIN EXTENT. to_cells() rounds every side up to at
	// least one whole cell, which is what makes a 1-pixel caret or rule
	// land in a cell at all -- and applied to a rect of zero width or
	// height it invents a cell for something that covers no pixels.
	// Measured: fillRect(QRectF()) marked the cell at 0,0,
	// fillRect(QRect(2, 1, 0, 0)) marked the cell at 2,1, and an empty
	// QPainterPath marked one too, that one by way of drawPath()'s thin
	// branch filling its own bounding rectangle.
	//
	// Qt's raster engine draws no pixels for any of those, so this is the
	// cell rendering disagreeing with the pixel rendering it is supposed to
	// resolve -- and an application reaches it without trying: a selection
	// of nothing, a zero-length progress chunk, a `fillRect(rect & clip)`
	// whose intersection came out empty. What it drew was a cell of the
	// brush's colour, which on an empty row is a visible mark.
	//
	// A ONE-pixel extent is untouched and is a different thing: that is the
	// caret and the rule the thin branch below exists for, and it covers a
	// pixel somebody asked for.
	//
	// Found by a control written for another check entirely -- an empty
	// path, included so that "every slope drew something" could not pass
	// against an engine marking whatever it is handed. A fixture is
	// evidence about more than its assertion.
	// NORMALISED first, because a REVERSED rect is a real rect. The guard
	// read r.width() and r.height() directly and refused anything not
	// positive, which took QColorDialog's swatch grid out: measured, those
	// arrive as `2x-2` -- two pixels square with the vertical order
	// reversed -- and Qt normalises before filling, so they paint. The
	// dialog went from twenty-odd distinct cell grounds to one, with its
	// text intact, which is how a swatch grid reads as present and says
	// nothing. Read off a trace of what the engine was handed rather than
	// reasoned about: a rect whose corners arrive in the other order is
	// exactly what a plausible reading of "empty" refuses.
	// Normalised ONCE here and used for the rest of this function, rather
	// than normalised in the guard and then handed on reversed. The guard
	// alone was not enough: to_cells() maps the rect through the transform
	// and rounds its edges, and a reversed rect came out one cell where the
	// same rect forwards covers two -- the swatches that found this are two
	// pixels square, so they fit in one cell either way and the
	// under-coverage was invisible in the case that reported it.
	const QRectF rn = r.normalized();
	if (rn.width() <= 0 || rn.height() <= 0) return;
	QRect c = to_cells(rn);
	// Bounded by the BUFFER rather than by a pair of literals. The 400x200
	// cap that stood here carried no reason anywhere and was applied to the
	// UNCLIPPED cell rect, before the clip narrowed it -- so it needed not a
	// huge terminal but a huge LAYER, which is the ordinary state of a
	// window whose layout minimum exceeds the screen and which section 7
	// then scrolls.
	//
	// The cliff was exact and the failure total: measured on an 80-column
	// buffer, a fill 400 cells wide coloured all 80 visible cells and one
	// 401 wide coloured none. Channel A keeps drawing either way, so what a
	// user got past the cliff was text on the terminal's own ground with
	// every application colour, themed surface and selection fill gone.
	//
	// Whatever the cap was for, it can only have been the cost of the loops
	// below, and the buffer bounds those exactly -- nothing outside it can
	// be written. So the test is whether the rectangle reaches the buffer at
	// all, which is the same question asked correctly.
	const QRect bounds(0, 0, dev_->buffer().cols(), dev_->buffer().rows());
	if (!c.isValid() || !c.intersects(bounds)) return;
	const std::optional<QRect> clip = clip_cells();
	if (clip && clip->isEmpty()) return;

	// A rect thinner than half a cell does not cover the cell, so it cannot
	// stand for the cell's background -- to_cells() rounds it up to a whole
	// cell, and filling that cell erases whatever glyph is in it. The case
	// that found this is a text caret: QLineEdit paints it as a 1px-wide rect
	// in the Text colour AFTER drawing the line, so a focused editor blanked
	// the character the caret sat on. Reproduced as a QSpinBox whose value
	// vanished once it had focus and a key -- the value was in the widget and
	// in the trace, and a 1.0x19.0px fill at its cell removed it.
	//
	// Dropping it loses nothing: the caret is carried by the terminal's own
	// cursor, which Compositor::compose() places from the focus widget and
	// ITerminalBackend::set_cursor() emits. A thin fill may still colour a
	// cell that is empty, which is what keeps a rule drawn on a blank row.
	const bool thin = is_thin(rn);
	// A WAVE ARRIVES AS A FILL, not a line: Qt draws a squiggle as a short
	// wide rectangle, two pixels tall here. Same rule as line()'s -- inside
	// a text run's decoration band it IS that run's underline -- and
	// without it the mark was dropped as a hairline and a misspelling
	// looked exactly like a correctly spelled word.
	if (thin) {
		const QRectF m = xf_.mapRect(rn).translated(dev_->origin);
		if (m.width() <= 2 && m.height() * 2 > GridMetrics::ch())
			caret_ = m.topLeft();
		// Not even in a blank cell where a field has a ground of its own: at
		// the end of what is typed it was a black block.
		if (caret_ == m.topLeft() && painter()
		    && dynamic_cast<const QLineEdit *>(painter()->device())
		    && dev_->buffer().at(c.left(), c.top()).bg.kind() != Color::Default)
			return;
		const qreal mid = m.center().y();
		if (fold_into_underline(QPointF(m.left(), mid),
		                        QPointF(m.right(), mid)))
			return;
		if (!outline_only && !fine_fills_ && !brush_cell().erase
		    && shows_table(painter())
		    && !is_caret(painter(), m.translated(-QPointF(dev_->origin)))) {
			const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
			const bool along = m.width() > m.height();
			const QColor pen = brush_colour(brush_);
			QRect cells(QPoint(int(std::floor(in_reach(m.left() / cw))),
			                   int(std::floor(in_reach(m.top() / ch)))),
			            QPoint(int(std::ceil(in_reach(m.right() / cw))) - 1,
			                   int(std::ceil(in_reach(m.bottom() / ch))) - 1));
			if (along) cells.setBottom(cells.top());
			else       cells.setRight(cells.left());
			if (clip) cells &= *clip;
			dev_->table_line(cells, along,
			            line_for(qRgb(pen.red(), pen.green(), pen.blue())));
			return;
		}
		// A RULE ARRIVES AS A FILL TOO: each edge of a style sheet's
		// `border: 1px solid` is a rectangle one pixel thick. It coloured the
		// cells it passed, so a banner of three rows was a grey slab with its
		// text on the top edge (diskcfgd). It is the line it looks like. Two
		// cells long or more, since at one cell down it may be a caret, and
		// the two are the same rectangle; and not in a plot, whose thin bars
		// are data.
		const bool flat = m.height() * 2 < GridMetrics::ch()
		    && m.width() >= 2 * GridMetrics::cw();
		const bool upright = m.width() * 2 < GridMetrics::cw()
		    && m.height() >= 2 * GridMetrics::ch();
		if (!outline_only && !fine_fills_ && (flat || upright)) {
			if (brush_cell().erase) return;
			const QPen had = pen_;
			pen_ = QPen(brush_colour(brush_), 1);
			const QPointF in = rn.center();
			line(m.width() > m.height()
			     ? QLineF(rn.left(), in.y(), rn.right(), in.y())
			     : QLineF(in.x(), rn.top(), in.x(), rn.bottom()));
			pen_ = had;
			return;
		}
	}
	// A box keeps its shape and loses the cells outside the clip, rather than
	// being shrunk to fit: a smaller complete rectangle is a different frame,
	// and dropping the whole thing loses a border that is mostly visible.
	// box() keeps the UNCLAMPED rectangle deliberately: it draws borders at
	// the rectangle's own edges, and clamping first would move a border to
	// the buffer's edge and draw a frame the widget does not have.
	if (outline_only || brush_.style() == Qt::NoBrush) { box(c, clip); return; }
	// The fill path is clamped, and that is what pays for removing the
	// literal cap above. CellBuffer::fill() tests every write, so it was
	// never unsafe -- but it LOOPS the whole rectangle, and a layer wider
	// than the terminal is now the ordinary case rather than one the cap
	// refused. Bounded here, the loops below cost the buffer and not the
	// layer.
	c &= bounds;
	if (c.isEmpty()) return;
	if (clip) {
		c &= *clip;
		if (c.isEmpty()) return;
	}

	// Alpha, which this engine discarded entirely until it was measured
	// against a real application's overlay.
	//
	// A FULLY TRANSPARENT brush drew solid BLACK. brush_cell() takes
	// brush_.color().rgba(), which matches no palette role, and Color::rgb()
	// keeps the RGB bytes -- and for Qt::transparent those are zero. So
	// fillRect(r, Qt::transparent), an ordinary way of saying "leave this
	// alone", blacked the cells out instead.
	// The brush's own alpha TIMES the painter's opacity, which is how Qt
	// composes the two. Reading only the first drew a setOpacity(0.5) fill
	// fully opaque.
	const int alpha = qBound(0, int(brush_colour(brush_).alpha() * opacity_
	                               + 0.5), 255);
	if (alpha == 0) return;

	FillCell f = brush_cell(!thin && alpha == 255
	    && xf_.type() > QTransform::TxTranslate
	    && !spans_widget(xf_.mapRect(rn).translated(dev_->origin)));
	// In the terminal's own ink where its own colour is too near the ground.
	if (alpha == 255 && f.cell.bg.kind() == Color::Rgb
	    && dev_->buffer().at(c.left(), c.top()).bg.kind() == Color::Default
	    && seen_on_terminal(f.cell.bg) != f.cell.bg
	    && own_cursor(painter(), xf_.mapRect(rn))) {
		f.cell.bg = Color();
		f.cell.attrs |= Attr::Reverse;
		c.setWidth(1);                     // a font wider than the grid's
	}
	if (f.erase) {
		// ANY FILL THAT IS NOT THIN, as the opaque fill below has always
		// been. This asked for more than one cell in EACH direction, a guard
		// that arrived with a bulk conventions commit carrying no reason,
		// and 8.205 kept it only because nothing in the suite reached this
		// branch. A completer's list does: a one-match list has a viewport
		// one row tall, its ground is Base, which the default theme leaves
		// at Color::Default, and so the list's row erased nothing -- the
		// text under it showed through every cell its item did not write.
		// Measured in situ's editor as `|abroadcast (5) |`, the `a` being
		// the table cell beneath, and in suite_widgets over a row of x.
		// Settled in 8.787.
		// IN A PLOT, AND LESS THAN MOST OF A CELL, IT IS A HALO: a curve's
		// ground laid either side of it, which dots have no use for and which
		// tore holes the height of a row in a shaded window (bbq-predictor).
		// The plate under a label is as tall as the label, and still clears.
		const QRectF m = xf_.mapRect(rn);
		const bool halo = fine_fills_ && (m.width() < 0.7 * GridMetrics::cw()
		                                  || m.height() < 0.7 * GridMetrics::ch());
		if (!thin && !halo) {
			dev_->buffer().fill(c, Cell{});
			dev_->cleared(c);
		}
		return;
	}
	// A TRANSLUCENT brush drew opaque, which is worse than it sounds: an
	// overlay exists to shade what is under it, so discarding the alpha
	// REPLACES the thing the overlay was drawn for. Measured against
	// bbq-predictor's grill window -- QColor(0xff, 0x8b, 0x33, 80), a 31%
	// wash the pixel version shows the temperature curve through -- which
	// came out here as a solid orange block with the curve gone underneath.
	//
	// Blended per cell against what the cell already holds, so one wash over
	// two different grounds gives two different answers. That is what makes
	// a shaded curve legible rather than uniform, and it is the whole
	// behaviour being restored.
	//
	// The glyph and its colour are left alone. A cell holds one character;
	// tinting the text as well costs contrast and buys nothing, and a wash
	// that ERASED text would be the same defect one layer along.
	//
	// Where the ground is not a concrete colour -- a Default background is
	// the terminal's own and this layer does not know it -- the shade is
	// laid down opaque, as it was before. That keeps it visible rather than
	// dropping it, and leaves nothing looking worse than it did.
	if (!thin && alpha < 255) {
		const QColor src = brush_colour(brush_);
		const std::optional<QRgb> ground = terminal_ground();
		bool bare = false;
		for (int y = c.top(); y <= c.bottom(); ++y)
			for (int x = c.left(); x <= c.right(); ++x) {
				Cell &cell = dev_->buffer().at(x, y);
				if (left_out(fine_fills_, alpha, cell.bg, ground)) {
					bare = true;
					continue;
				}
				Cell after = cell;
				wash(after, src, alpha, f.cell.bg, ground);
				if (alpha * 2 < 255) dev_->shaded(x, y, after.bg);
				cell = after;
			}
		// Not one across the whole widget, whose edge says nothing.
		const QRectF m = xf_.mapRect(rn).translated(dev_->origin);
		if (bare && c.width() > 1 && c.height() > 1 && !spans_widget(m)) {
			// The middle of its outermost cells: a rectangle's far edge is
			// the near edge of the cell after it.
			const double cw = GridMetrics::cw(), ch = GridMetrics::ch();
			outline_left_out(QPolygonF(QRectF((c.left() + 0.5) * cw,
			                                  (c.top() + 0.5) * ch,
			                                  (c.width() - 1) * cw,
			                                  (c.height() - 1) * ch)), clip);
		}
		return;
	}
	// A plot's own bar, opaque and of a colour that is not a surface's.
	if (fine_fills_ && f.cell.bg.kind() != Color::Default) {
		const QRectF m = xf_.mapRect(rn).translated(dev_->origin);
		// A MARK IN A PLOT IS DOTS. A fill under half a cell both ways -- a
		// sample's square, a point of a scatter -- cannot stand for the cell it
		// is in, and a whole cell of its colour sat on the curve it marks:
		// bbq-predictor's observed readings read as a row of red blocks over
		// their own braille (8.800). It is drawn as the curve is, in dots, its
		// own size of them, along a line through its middle.
		//
		// And so is a sliver standing up, no taller than a cell: one dash of a
		// line somebody drew as fills, which a bar's whole cell made a block.
		const bool sliver = m.width() * 2 < GridMetrics::cw();
		if (sliver && m.height() <= GridMetrics::ch()) {
			const bool mark = m.height() * 2 < GridMetrics::ch();
			const QPointF in = m.center();
			const QPen had = pen_;
			pen_ = QPen(brush_colour(brush_),
			            qMax(1.0, mark ? m.height() : m.width()));
			dash_begin(0);
			if (mark) stroke_dots(QPointF(m.left(), in.y()),
			                      QPointF(m.right(), in.y()), clip);
			else      stroke_dots(QPointF(in.x(), m.top()),
			                      QPointF(in.x(), m.bottom()), clip);
			pen_ = had;
			return;
		}
		fill_bar(m, f.cell, clip);
		return;
	}
	if (!thin) { dev_->buffer().fill(c, f.cell); return; }
	if (mark_glyph(rn, Mark::Square, clip)) return;
	for (int y = c.top(); y <= c.bottom(); ++y)
		for (int x = c.left(); x <= c.right(); ++x) {
			Cell &cell = dev_->buffer().at(x, y);
			if (cell.ch == QStringLiteral(" ")) {
				cell.bg = f.cell.bg;
				cell.attrs |= f.cell.attrs;
			}
		}
}

// The colour a BRUSH stands for, which is not always QBrush::color().
//
// For a gradient brush that accessor answers black -- it is documented to
// return "the brush colour", and a gradient has none -- so a gradient-filled
// area came out here as a solid BLACK block. Measured on the ordinary way a
// chart shades an area, a vertical blue gradient: eight cells of #000000,
// which is a colour nothing in the drawing contains.
//
// Averaged over the gradient's own stops instead, weighted by the span each
// stop covers so a long tail counts for more than a pinned endpoint. That is
// not a gradient: a cell grid cannot show one, and evaluating per cell would
// need the gradient's coordinate space, which is a larger change than this
// defect justifies. It is the colour the area actually is, and being roughly
// right beats being exactly black.
static QColor brush_colour(const QBrush &b) {
	// A TEXTURE brush is the other case where QBrush::color() means nothing
	// and answers black -- the same trap the gradient below was. Averaged
	// over the texture's own pixels, weighted by their alpha so a mostly
	// transparent texture does not report the colour of the parts nobody
	// sees. Sampled on a bounded grid rather than read whole: this runs per
	// fill, and a texture is an image of any size.
	// AND A HATCH IS A TEXTURE WITH A NAME, so it is resolved the same way.
	//
	// The rule above names gradients and textures. A Dense or Cross pattern
	// is neither: its `color()` IS meaningful, so the colour was believed --
	// and the pattern, which is the other half of what the brush says, was
	// dropped. Measured 2026-11-02: Dense1 at about 94 per cent coverage and
	// Dense7 at about 6 rendered as the SAME fully tinted cells, so a chart
	// distinguishing filled regions by hatch had that distinction removed.
	// Section 6.1's own reasoning covers it -- "the colour the area actually
	// is" -- and a six-per-cent hatch is mostly ground.
	//
	// Rasterised and sampled rather than looked up in a table of coverages,
	// because Qt owns those bitmaps and a table of mine would be one more
	// thing to be wrong about. The sampling below yields the coverage as the
	// alpha, and 6.1's partial-alpha rule blends it against what the cell
	// already holds.
	QImage hatch;
	if (b.style() >= Qt::Dense1Pattern && b.style() <= Qt::DiagCrossPattern) {
		hatch = QImage(8, 8, QImage::Format_ARGB32);
		hatch.fill(Qt::transparent);
		QPainter hp(&hatch);
		hp.fillRect(hatch.rect(), b);
	}
	if (b.style() == Qt::TexturePattern || !hatch.isNull()) {
		const QImage img = !hatch.isNull()
		                       ? hatch
		                       : (b.textureImage().isNull()
		                              ? b.texture().toImage()
		                              : b.textureImage());
		if (img.isNull() || img.width() < 1 || img.height() < 1)
			return b.color();
		const int steps = 16;
		double r = 0, g2 = 0, bl = 0, wsum = 0;
		for (int iy = 0; iy < steps; ++iy)
			for (int ix = 0; ix < steps; ++ix) {
				const int px = ix * img.width() / steps;
				const int py = iy * img.height() / steps;
				const QRgb v = img.pixel(px, py);
				const double w = qAlpha(v) / 255.0;
				r += qRed(v) * w; g2 += qGreen(v) * w; bl += qBlue(v) * w;
				wsum += w;
			}
		if (wsum <= 0) return QColor(0, 0, 0, 0);   // wholly transparent
		return QColor(int(r / wsum), int(g2 / wsum), int(bl / wsum),
		              int(255.0 * wsum / (steps * steps)));
	}
	const QGradient *g = b.gradient();
	if (!g) return b.color();
	const QGradientStops stops = g->stops();
	if (stops.isEmpty()) return b.color();
	if (stops.size() == 1) return stops.first().second;
	double r = 0, gr = 0, bl = 0, al = 0, total = 0;
	for (int i = 0; i + 1 < stops.size(); ++i) {
		const double span = stops[i + 1].first - stops[i].first;
		if (span <= 0) continue;
		const QColor &c0 = stops[i].second, &c1 = stops[i + 1].second;
		r  += span * (c0.red()   + c1.red())   / 2.0;
		gr += span * (c0.green() + c1.green()) / 2.0;
		bl += span * (c0.blue()  + c1.blue())  / 2.0;
		al += span * (c0.alpha() + c1.alpha()) / 2.0;
		total += span;
	}
	if (total <= 0) return stops.first().second;
	return QColor(int(r / total), int(gr / total), int(bl / total),
	              int(al / total));
}

// See text_on().
Color seen_on_terminal(const Color &ink) {
	const std::optional<QRgb> ground = terminal_ground();
	if (!ground) return ink;
	const auto light = [](QRgb c) {
		return (qRed(c) * 299 + qGreen(c) * 587 + qBlue(c) * 114) / 1000;
	};
	const int under = light(*ground);
	const QRgb from = ink.value();
	if (qAbs(light(from) - under) >= 96) return ink;
	const int to = under < 128 ? 255 : 0;
	QRgb best = from;
	for (int part = 1; part <= 16 && qAbs(light(best) - under) < 96; ++part) {
		const auto mix = [&](int c) { return c + (to - c) * part / 16; };
		best = qRgb(mix(qRed(from)), mix(qGreen(from)), mix(qBlue(from)));
	}
	return Color::rgb(best);
}

// What a cell's colour is in rgb, the terminal's own where it has said (OSC 10
// and 11), and nothing where it has not or where the colour is one of its
// palette's.
static std::optional<QRgb> seen_as(const Color &c, bool ink) {
	if (c.kind() == Color::Rgb) return c.value();
	if (c.kind() != Color::Default) return std::nullopt;
	const Capabilities can = capabilities();
	const QColor own = ink ? can.foreground : can.background;
	if (!(ink ? can.foreground_known : can.background_known) || !own.isValid())
		return std::nullopt;
	return own.rgb();
}

// A resolved ink laid over what a cell already holds.
//
// The same rule a translucent FILL follows, wash(): blended where both colours
// are known, laid down unchanged where one is not, because guessing it would
// be worse than leaving the ink alone. It blended over a coloured cell alone
// until the terminal's own colours were counted as known: qps draws the line
// under each of its rows at a tenth of the text's strength, and on the
// terminal's ground that was a full white rule through the row.
static Color ink_over(Color ink, int alpha, const Color &ground) {
	if (ink.kind() == Color::Rgb && ground.kind() == Color::Default)
		ink = seen_on_terminal(ink);
	if (alpha >= 255) return ink;
	const std::optional<QRgb> over = seen_as(ink, true), under = seen_as(ground, false);
	if (!over || !under) return ink;
	const QRgb s = *over, d = *under;
	auto mix = [alpha](int sv, int dv) {
		return (sv * alpha + dv * (255 - alpha)) / 255;
	};
	return Color::rgb(qRgb(mix(qRed(s), qRed(d)), mix(qGreen(s), qGreen(d)),
	                       mix(qBlue(s), qBlue(d))));
}

// A faint rule that cannot be made faint is left out, by left_out()'s
// argument: below half its strength, no rule is nearer to it than a full one.
static bool too_faint(const Color &ink, int alpha, const Color &ground) {
	return alpha * 2 < 255 && (!seen_as(ink, true) || !seen_as(ground, false));
}

// The pen's colour with the painter's opacity folded in, and a gradient pen
// resolved through the same averaging a gradient brush gets. Normalised to
// opaque rgb for the same reason a fill's colour is: a terminal has no alpha
// channel, and the byte only made equal colours compare unequal.
QColor CellPaintEngine::pen_ink() const {
	QColor c = brush_colour(pen_.brush());
	const int a = qBound(0, int(c.alpha() * opacity_ + 0.5), 255);
	c.setAlpha(a);
	return c;
}

// The palette-role rule for a fill, in one place. See the declaration in
// qtty/paint.h for why it is not written out twice.
//
// A SHAPE FILLED IN THE TEXT COLOUR IS DRAWN IN THE TERMINAL'S. A light
// desktop's text is black, and that black was carried here as the literal
// colour, onto terminals that are mostly black: Qt's analogclock example
// showed one hand of three and none of its hour marks, and its stardelegate
// no stars at all. A pen in the same colour has been drawn in the terminal's
// own since line_for(), so the two halves of one drawing disagreed.
//
// Not for a ground, nor for a plain rectangle. Black is also what an image
// viewer letterboxes with and what a colour dialog's black swatch is, and
// QPainter does not say which was meant, so the caller answers from the
// shape: a polygon is a drawing, and so is a rectangle in a painter that has
// been scaled or turned, unless it reaches across its widget.
bool CellPaintEngine::spans_widget(const QRectF &m) const {
	const QRegion sys = systemClip();
	const QRectF all = sys.isEmpty()
	    ? QRectF(0, 0, dev_->buffer().cols() * GridMetrics::cw(),
	             dev_->buffer().rows() * GridMetrics::ch())
	    : QRectF(sys.boundingRect()).translated(dev_->origin);
	return m.width() >= all.width() - 1 || m.height() >= all.height() - 1;
}

CellPaintEngine::FillCell CellPaintEngine::brush_cell(bool ink) const {
	// CLEAR MEANS ERASE, AND IT IS THE ONE COMPOSITION MODE THIS ENGINE CAN
	// HONOUR EXACTLY. A cell written as Cell{} is the terminal's own ground,
	// which is what punching a hole asks for.
	//
	// Measured 2026-11-02: the mode was not tracked at all, so an
	// application filling a region under CompositionMode_Clear got the
	// region FILLED -- the opposite of what it asked, and the one error
	// worse than ignoring a request. Every other mode describes a blend a
	// cell has no channels for and is still ignored, which is the honest
	// answer rather than a guess.
	//
	// Through the same FillCell the surface-role rule uses, so the erase
	// behaves identically however it was reached -- including the guard that
	// refuses to erase a shape one cell wide or tall, which is 8.639's and
	// stays: an explicit Clear over a caret-sized region is indistinguishable
	// from the accident that guard exists for.
	if (comp_ == QPainter::CompositionMode_Clear)
		return FillCell{Cell{}, true};
	const QRgb col = brush_colour(brush_).rgba();
	// role_of(), not a copy of its list. This carried the same six roles in
	// the same order and asked `pal.color(role)` -- the palette's CURRENT
	// group, Active for the application palette -- so a disabled widget's
	// fill, which Qt takes from the Disabled group, matched no role and fell
	// through as a hard 24-bit colour. That is the #bebebe incident
	// cell_geometry.h records, and the pen path here was moved to the shared
	// helper for it while the fill path was left behind: three places giving
	// three answers, fixed in two.
	const QPalette::ColorRole matched =
	    role_of(col, {QPalette::Window, QPalette::Base, QPalette::Button,
	                  QPalette::AlternateBase, QPalette::Highlight,
	                  QPalette::ToolTipBase});

	if (ink && matched == QPalette::NoRole) {
		const QPalette::ColorRole text =
		    role_of(col, {QPalette::WindowText, QPalette::Text,
		                  QPalette::ButtonText});
		if (text != QPalette::NoRole) {
			Cell v;
			v.bg = theme().foreground(text);
			if (v.bg.kind() == Color::Default) v.attrs = Attr::Reverse;
			return FillCell{v, false};
		}
	}

	// Normalised to OPAQUE rgb, because a Color is a terminal colour and a
	// terminal has no alpha channel. Storing the byte anyway made two cells
	// of the same visible colour compare unequal whenever their brushes
	// differed in transparency -- which the frame diff reads as a change and
	// retransmits -- and it let a check comparing whole QRgb values pass
	// against a fill that had stopped blending, the difference being in the
	// one byte nothing draws. Found by the sabotage harness refusing to make
	// that check fail.
	Color bg = matched == QPalette::NoRole
	               ? Color::rgb(qRgb(qRed(col), qGreen(col), qBlue(col)))
	               : theme().background(matched);
	Attrs mark;
	if (bg.kind() == Color::Default) {
		if (is_surface_role(matched)) return FillCell{Cell{}, true};
		// A HIGHLIGHT the theme has not coloured is reverse video, not the
		// desktop's blue.
		//
		// qtty/theme.h states the rule this restores: the default theme keeps
		// every role at Color::Default and "marks emphasis with attrs, not
		// colour". GridStyle already obeys it -- State_Selected is
		// Attr::Reverse at the item view, the menu item and the tab -- and
		// this one line did not, so one program showed a selection two ways:
		// measured side by side, a QLineEdit's came out bg=#308cc6 while the
		// list beside it came out reverse.
		//
		// The fallback below is right for what it was written for and this is
		// not it. It exists for a colour with NO palette role behind it --
		// Channel B output, something the application coloured itself -- and
		// Highlight is a role, matched, whose themed answer was "the
		// terminal's own scheme". Taking the desktop's literal RGB overrode
		// the theme rather than standing in for it, and made the most common
		// highlight in the program depend on which desktop launched it.
		if (matched == QPalette::Highlight) mark = Attr::Reverse;
		else bg = Color::rgb(col);                  // unthemed fill, kept
	}
	Cell v;
	v.bg = bg;
	v.attrs = mark;
	return FillCell{v, false};
}

void CellPaintEngine::box(const QRect &c, const std::optional<QRect> &clip) {
	if (c.width() < 2 || c.height() < 2) return;
	CellBuffer &b = dev_->buffer();
	// Per cell, so that a box crossing the clip's edge keeps the part inside
	// it and loses the part outside. Shrinking the rectangle instead would
	// draw a smaller complete frame, which is a different frame; dropping it
	// would lose a border that is mostly visible.
	const auto put = [&](int x, int y, const QString &g) {
		if (clip && !clip->contains(x, y)) return;
		b.set_glyph(x, y, g);
	};
	for (int x = c.left() + 1; x < c.right(); ++x) {
		put(x, c.top(), QStringLiteral("─"));
		put(x, c.bottom(), QStringLiteral("─"));
	}
	for (int y = c.top() + 1; y < c.bottom(); ++y) {
		put(c.left(), y, QStringLiteral("│"));
		put(c.right(), y, QStringLiteral("│"));
	}
	put(c.left(), c.top(), QStringLiteral("┌"));
	put(c.right(), c.top(), QStringLiteral("┐"));
	put(c.left(), c.bottom(), QStringLiteral("└"));
	put(c.right(), c.bottom(), QStringLiteral("┘"));
}

// A horizontal mark inside a text run's decoration band IS that run's
// underline, whatever Qt chose to draw it with. Sets the attribute on the
// run's own cells and answers true, so the caller drops the mark.
//
// The alternative is what the tree did before: a line became a rule of
// box-drawing glyphs on the row BELOW the word, and a two-pixel fill --
// which is how Qt draws a wave -- was dropped as a hairline and became
// nothing at all. Neither says "this word is marked", which is the whole
// content of an underline.
//
// TIGHT, because the risk is an application's own rule under a heading.
// The band runs from one pixel above the baseline to two below the
// descent and no wider than the run's advance, and the mark must lie
// inside it at both ends -- a rule drawn a line below, which is where a
// rule normally goes, is outside it.
bool CellPaintEngine::fold_into_underline(const QPointF &a, const QPointF &b) {
	for (const TextBand &t : text_bands_) {
		if (!t.band.contains(a) || !t.band.contains(b)) continue;
		if (t.col1 < t.col0) continue;
		CellBuffer &buf = dev_->buffer();
		for (int x = t.col0; x <= t.col1; ++x)
			if (buf.writable(x, t.row))
				buf.at(x, t.row).attrs |= Attr::Underline;
		return true;
	}
	return false;
}

// ---- rules that meet, and dots that share a cell ---------------------------

// Which ways a rule leaves a cell, and the glyph for each set of them.
enum Arm { ArmLeft = 1, ArmRight = 2, ArmUp = 4, ArmDown = 8 };
static const char16_t rule_glyphs[16] = {
	u' ', u'─', u'─', u'─', u'│', u'┘', u'└', u'┴',
	u'│', u'┐', u'┌', u'┬', u'│', u'┤', u'├', u'┼',
};

// The arms of the rule a cell holds, 0 for anything else. A plain rule says
// nothing about whether it ends there, so its neighbour on each side is
// asked: the bottom of a chart's left axis is a corner because the line
// along the bottom goes one way from it and not both.
static int rule_arms(const CellBuffer &b, int x, int y) {
	const QString &ch = b.at(x, y).ch;
	if (ch.size() != 1) return 0;
	const char16_t u = ch.at(0).unicode();
	const auto holds = [&b](int nx, int ny, int arm) {
		const QString &n = b.at(nx, ny).ch;
		if (n.size() != 1) return false;
		for (int mask = 1; mask < 16; ++mask)
			if (n.at(0).unicode() == rule_glyphs[mask]
			    && ((arm & (ArmLeft | ArmRight)) ? n.at(0) == QChar(u'─')
			                                        || (mask & arm)
			                                     : n.at(0) == QChar(u'│')
			                                        || (mask & arm)))
				return true;
		return false;
	};
	if (u == u'─' || u == u'│') {
		const bool flat = u == u'─';
		const int back = flat ? ArmLeft : ArmUp, on = flat ? ArmRight : ArmDown;
		int arms = 0;
		if (holds(x - (flat ? 1 : 0), y - (flat ? 0 : 1), on)) arms |= back;
		if (holds(x + (flat ? 1 : 0), y + (flat ? 0 : 1), back)) arms |= on;
		return arms ? arms : back | on;
	}
	for (int mask = 1; mask < 16; ++mask)
		if (u == rule_glyphs[mask]) return mask;
	return 0;
}

// A TABLE'S EDGES STAND WHERE ITS WORDS LEAVE ROOM. A document gives a cell a
// few pixels for its border and its padding, which is no row and no column
// here, so the line over a cell is in the row of its words: `Open---Ctrl+O`.
// A row with words in it has none, then, and its uprights where the cell is
// free; a row without has both, joined.
void CellPaintDevice::settle_table_lines() {
	if (table_lines_.isEmpty()) return;
	struct Mark { int arms = 0; Color ink; };
	QHash<QPair<int, int>, Mark> marks;
	// The whole row's words and not this cell's: an empty cell beside a full
	// one had its box in the row of the other's words.
	QHash<int, QRect> rows;
	for (const TableLine &e : std::as_const(table_lines_))
		if (e.flat) rows[e.cells.top()] |= e.cells;
	for (const TableLine &e : std::as_const(table_lines_)) {
		if (!e.flat || meets_content(buf_, rows.value(e.cells.top()))) continue;
		const int y = e.cells.top();
		for (int x = e.cells.left(); x <= e.cells.right(); ++x) {
			Mark &m = marks[qMakePair(x, y)];
			if (x > e.cells.left())  m.arms |= ArmLeft;
			if (x < e.cells.right()) m.arms |= ArmRight;
			m.ink = e.ink;
		}
	}
	// The cell's own edge and its neighbour's are two pixels apart and often
	// two columns. From the left, one of the two is enough.
	std::stable_sort(table_lines_.begin(), table_lines_.end(),
	                 [](const TableLine &a, const TableLine &b) {
		return a.cells.left() < b.cells.left();
	});
	const auto upright = [&marks](int x, int y) {
		return marks.value(qMakePair(x, y)).arms & (ArmUp | ArmDown);
	};
	for (const TableLine &e : std::as_const(table_lines_)) {
		if (e.flat) continue;
		const int x = e.cells.left();
		for (int y = e.cells.top(); y <= e.cells.bottom(); ++y) {
			if (buf_.at(x, y).ch != QStringLiteral(" ") || upright(x - 1, y))
				continue;
			Mark &m = marks[qMakePair(x, y)];
			if (!(m.arms & (ArmLeft | ArmRight))) m.arms = ArmUp | ArmDown;
			if (y > e.cells.top())    m.arms |= ArmUp;
			if (y < e.cells.bottom()) m.arms |= ArmDown;
			m.ink = e.ink;
		}
	}
	// An upright ends a pixel or two short of the line it meets, which may be
	// in the next row.
	const auto places = marks.keys();
	for (const auto &at : places) {
		if (!(marks[at].arms & (ArmLeft | ArmRight))) continue;
		for (const int step : {-1, 1}) {
			const auto beside = marks.find(qMakePair(at.first, at.second + step));
			if (beside == marks.end() || !(beside->arms & (ArmUp | ArmDown)))
				continue;
			beside->arms |= step < 0 ? ArmDown : ArmUp;
			marks[at].arms |= step < 0 ? ArmUp : ArmDown;
		}
	}
	for (auto at = marks.cbegin(); at != marks.cend(); ++at) {
		const int x = at.key().first, y = at.key().second;
		if (buf_.at(x, y).ch != QStringLiteral(" ")) continue;
		buf_.set_glyph(x, y, QString(QChar(rule_glyphs[at->arms])));
		buf_.at(x, y).fg = at->ink;
	}
	table_lines_.clear();
}

// The four quarters of a cell, as bits: upper left, upper right, lower left,
// lower right. The glyph for each set of them.
static const char16_t quarter_glyphs[16] = {
	u' ', 0x2598, 0x259D, 0x2580, 0x2596, 0x258C, 0x259E, 0x259B,
	0x2597, 0x259A, 0x2590, 0x259C, 0x2584, 0x2599, 0x259F, 0x2588,
};

// The quarters a cell's glyph fills with its foreground, 0 for anything
// that is not one of those glyphs.
static int quarters_of(const Cell &cell) {
	if (cell.ch.size() != 1 || (cell.attrs & Attr::Reverse)) return 0;
	for (int mask = 1; mask < 15; ++mask)
		if (cell.ch.at(0).unicode() == quarter_glyphs[mask]) return mask;
	return 0;
}

static int bits_in(int mask) {
	int n = 0;
	for (; mask; mask &= mask - 1) ++n;
	return n;
}

// How many eighths of a cell a fill's edge covers -- the end of a bar, the
// slope of a polygon -- and 0 where there is none.
static int bar_end(const Cell &cell) {
	if (cell.ch.size() != 1) return 0;
	if (const int quarters = quarters_of(cell)) return 2 * bits_in(quarters);
	const int u = cell.ch.at(0).unicode();
	const int block = u >= 0x2581 && u <= 0x2587 ? u - 0x2580
	                : u >= 0x2589 && u <= 0x258f ? 0x2590 - u : 0;
	return block && (cell.attrs & Attr::Reverse) ? 8 - block : block;
}

// A cell a glyph is about to be written in, where the edge of a fill is: the
// cell has one glyph, so the edge gives way and leaves the colour that had
// most of the cell. The terminal's own ink is no colour a ground can be
// given, so it stays as reverse video.
static void settle_edge(Cell &cell) {
	const int covered = bar_end(cell);
	if (!covered) return;
	const Color fill = cell.fg, ground = cell.bg;
	cell = Cell{};
	cell.bg = covered >= 4 ? fill : ground;
	if (covered >= 4 && fill.kind() == Color::Default) cell.attrs = Attr::Reverse;
}

// Lay `fill` over some quarters of a cell, as fill_polygon() does along a
// shape's edge. What the cell held keeps the rest: its ground, or the other
// shape whose edge is already there.
static void fill_quarters(CellBuffer &buf, int x, int y, int mask,
                          const Cell &fill) {
	if (!buf.writable(x, y)) return;
	Cell &cell = buf.at(x, y);
	const int held = quarters_of(cell);
	if (!held && cell.ch != QStringLiteral(" ")) {
		// Text, a rule or a curve. It stays, on whichever ground has more.
		if (bits_in(mask) >= 2 && !is_dots(cell.ch) && !bar_end(cell)) {
			cell.bg = fill.bg;
			cell.attrs |= fill.attrs;
		}
		return;
	}
	struct Paint { Color color; bool ink; };
	const Paint front{fill.bg, bool(fill.attrs & Attr::Reverse)};
	Paint back{cell.bg, bool(cell.attrs & Attr::Reverse)};
	if (held) {
		const Paint other{cell.fg, cell.fg.kind() == Color::Default};
		if (other.ink == front.ink && other.color == front.color) mask |= held;
		else if (2 * bits_in(held & ~mask) > 4 - bits_in(mask)) back = other;
	}
	if (mask == 15 || (front.ink && back.ink)) {
		buf.fill(QRect(x, y, 1, 1), fill);
		return;
	}
	cell = Cell{};
	// Ink is a foreground and nothing else, so over ink the glyph is the
	// ink's part and the fill is the ground.
	if (back.ink) mask = 15 & ~mask;
	cell.ch = QChar(quarter_glyphs[mask]);
	cell.fg = back.ink ? Color() : front.color;
	cell.bg = back.ink ? front.color : back.color;
}

static bool is_dots(const QString &ch) {
	return ch.size() == 1 && ch.at(0).unicode() >= 0x2800
	    && ch.at(0).unicode() <= 0x28ff;
}

// The line under a table's row where the rows are one cell tall. It has no
// cell of its own: it was dropped whole wherever the row held a letter, and
// struck the row through where it held none, so the empty rows of a table
// looked crossed out.
static bool grid_of_short_rows(const QPainter *p, double y) {
	const auto *port = p ? dynamic_cast<const QWidget *>(p->device()) : nullptr;
	const auto *view = port ? qobject_cast<const QTableView *>(port->parentWidget())
	                        : nullptr;
	if (!view || view->viewport() != port || !view->showGrid()) return false;
	const int row = view->rowAt(int(y - p->deviceTransform().dy()));
	return row < 0 || view->rowHeight(row) <= GridMetrics::ch();
}

// The cells the line COVERS, not the ones it touches. A cell the line
// enters by a pixel is not a cell the line is in, and painting it writes a
// rule where nothing was drawn.
//
// This is the same half-cell test fill_rectf() already applies across a
// rect's thin axis, applied along a line's length instead: a rect thinner
// than half a cell does not stand for that cell's background, and a line
// overlapping less than half a cell does not stand for that cell's rule.
//
// Measured on a mnemonic. Qt underlines the marked letter with a line one
// cell long that starts a pixel early -- traced as (39.00,16.50) to
// (49.00,16.50) against cw = 10 -- so flooring both ends gave cells 3 and
// 4. Cell 4 held the letter and was skipped by the blank test below; cell
// 3 was the gap between a check box's indicator and its label, and every
// check box, radio button and group box with a mnemonic rendered a rule
// in that gap, between the indicator and the first letter. The letter
// keeps its underline attribute either way, which arrives through the
// font rather than through here.
//
// A line wholly inside one cell keeps that cell: it is the only cell it
// can be in, and a short rule on a blank row is a thing this draws on
// purpose.
static QPair<int, int> covered(double lo, double hi, int size) {
	int first = int(std::floor(in_reach(lo / size)));
	int last = int(std::floor(in_reach(hi / size)));
	if (first < last && (first + 1) * double(size) - lo < size / 2.0) ++first;
	if (last > first && hi - last * double(size) < size / 2.0) --last;
	return QPair<int, int>(first, last);
}

// The widget whose style sheet draws this, and none for a control: a button or
// a field is one row with its border on either side of what it says, and has
// nothing else to say that it is one. A slider's groove has its handle on it.
static const QWidget *sheet_bordered(const QPainter *p) {
	const auto *w = p ? dynamic_cast<const QWidget *>(p->device()) : nullptr;
	if (!w || qstrcmp(w->style()->metaObject()->className(), "QStyleSheetStyle") != 0
	    || qobject_cast<const QAbstractButton *>(w)
	    || qobject_cast<const QLineEdit *>(w) || qobject_cast<const QComboBox *>(w)
	    || qobject_cast<const QAbstractSpinBox *>(w)
	    || qobject_cast<const QAbstractSlider *>(w))
		return nullptr;
	return w;
}

// Around the drawing of what may be an edge of a style sheet's border, or the
// round corner of one: which cells it is in, and what it did to them. `m` is
// where it is drawn, in device pixels.
std::optional<CellPaintDevice::Edge> CellPaintEngine::begin_edge(const QRectF &m,
                                                                 bool corner) const {
	const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
	const bool flat = m.height() * 2 < ch && m.width() >= 2 * cw;
	const bool upright = m.width() < cw && m.height() * 2 >= ch;
	if (fine_fills_ || !(corner || flat || upright)) return std::nullopt;
	const QWidget *w = sheet_bordered(painter());
	const std::optional<QRect> clip = clip_cells();
	if (!w || (clip && clip->isEmpty())) return std::nullopt;
	const CellBuffer &b = dev_->buffer();
	QRect seen(0, 0, b.cols(), b.rows());
	if (clip) seen &= *clip;
	CellPaintDevice::Edge e;
	e.of = w;
	e.zero = painter()->deviceTransform().map(QPoint(0, 0)) + dev_->origin;
	e.corner = corner;
	e.across = flat;
	// Across it, the cell its middle is in, as line() has it: the last pixel of
	// a row ends where the next row starts.
	const int col = qFloor(m.center().x() / cw), row = qFloor(m.center().y() / ch);
	const auto x = flat ? covered(m.left(), m.right(), cw) : qMakePair(col, col);
	const auto y = upright ? covered(m.top(), m.bottom(), ch) : qMakePair(row, row);
	e.cells = QRect(QPoint(x.first, y.first), QPoint(x.second, y.second)) & seen;
	if (e.cells.isEmpty()) return std::nullopt;
	e.met = !corner && meets_content(b, e.cells);
	const QRect touched = QRect(QPoint(qFloor(m.left() / cw), qFloor(m.top() / ch)),
	                            QPoint(qFloor(m.right() / cw), qFloor(m.bottom() / ch)))
	                      & seen;
	for (int r = touched.top(); r <= touched.bottom(); ++r)
		for (int c = touched.left(); c <= touched.right(); ++c)
			e.inked.append({QPoint(c, r), b.at(c, r), Cell()});
	return e;
}

void CellPaintEngine::end_edge(std::optional<CellPaintDevice::Edge> &e) const {
	if (!e) return;
	for (int i = e->inked.size() - 1; i >= 0; --i) {
		CellPaintDevice::Edge::Inked &k = e->inked[i];
		k.now = dev_->buffer().at(k.at.x(), k.at.y());
		if (k.now.ch == k.was.ch && k.now.fg == k.was.fg && k.now.bg == k.was.bg)
			e->inked.removeAt(i);
	}
	if (e->met || !e->inked.isEmpty()) dev_->edged(*e);
}

// A border drawn dashed or dotted, which Qt draws as lines and not as fills.
// Only along the widget's own edge: a chart's dashed grid is lines too, and
// keeps them behind its labels.
void CellPaintEngine::pen_line(const QLineF &l) {
	std::optional<CellPaintDevice::Edge> e;
	if (pen_.style() != Qt::SolidLine && pen_.style() != Qt::NoPen) {
		const auto *w = painter() ? dynamic_cast<const QWidget *>(painter()->device())
		                          : nullptr;
		const QRectF m = QRectF(l.p1(), l.p2()).normalized();
		const qreal by = pen_.widthF() + 1;
		if (w && (m.top() <= by || m.bottom() >= w->height() - by
		          || m.left() <= by || m.right() >= w->width() - by))
			e = begin_edge(xf_.mapRect(m).translated(dev_->origin));
	}
	line(l);
	end_edge(e);
}

void CellPaintEngine::line(const QLineF &l) {
	// Qt::transparent drew an opaque BLACK rule, because this read
	// pen_.color() and Color::rgb() kept bytes that are zero for it. An
	// invisible line has to draw nothing at all: it clears the run it
	// covers, so returning after that would leave a wiped row behind.
	const QColor pi = pen_ink();
	if (pi.alpha() == 0) return;
	// Qt's own underline decoration for the text run just drawn, which is
	// already carried as Attr::Underline on those cells. Drawing it as
	// well puts a rule of box-drawing glyphs on the row below the word.
	// Narrow on purpose: horizontal, and inside the band the last
	// underlined run occupies, so an application's own rule under a
	// heading is untouched.
	{
		const QPointF a = xf_.map(l.p1()) + QPointF(dev_->origin);
		const QPointF b2 = xf_.map(l.p2()) + QPointF(dev_->origin);
		// QTextLayout::drawCursor()'s direction tick: two lines of two
		// pixels from the caret's own edge, in its top four. Each became a
		// rule in the caret's cell, so moving through Arabic put a dash
		// between two words, over the space that was there.
		if (qAbs(a.x() - caret_.x()) < 0.5 && qAbs(b2.x() - a.x()) <= 2
		    && qAbs(b2.y() - a.y()) <= 2 && a.y() >= caret_.y()
		    && a.y() <= caret_.y() + 4)
			return;
		if (qFuzzyCompare(a.y(), b2.y())) {
			for (const QRectF &band : underline_bands_)
				if (band.contains(QPointF(a.x(), a.y()))
				    && band.contains(QPointF(b2.x(), b2.y())))
					return;
			if (fold_into_underline(a, b2)) return;
		}
	}
	const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
	QLineF m(xf_.map(l.p1()) + QPointF(dev_->origin), xf_.map(l.p2()) + QPointF(dev_->origin));
	CellBuffer &b = dev_->buffer();
	// The cell a pixel is IN, not the boundary it is nearest. Rounding put a
	// rule on the last pixel row of a widget into the row below it: a toolbar
	// 19 pixels tall draws its bottom border at y = 17 and 18, and qRound(17/19)
	// is 1 -- so the border was written across a row the toolbar does not
	// occupy, over whatever lived there. Measured as "<Save>----------" on a
	// central widget's own row, and it is the same shape as the caret fault in
	// section 7.2: a sub-cell mark landing in a neighbour's cell.
	//
	// Flooring also fixes the span's far end, which ran one column past the
	// buffer -- a line to x=399 asked for column qRound(39.9) = 40 on a
	// 40-column buffer. CellBuffer::at() returns a scratch cell out of range,
	// so it wrote nowhere rather than corrupting anything; it was invisible
	// for that reason rather than harmless by design.
	const auto cell_of = [](double px, int size) {
		return int(std::floor(in_reach(px / size)));
	};

	// A rule goes where a rule fits, and nowhere else.
	//
	// Writing only into a blank cell is right and is not enough: it cannot
	// tell a space a LABEL wrote from a cell nothing has touched, so a rule
	// crossing a row of text filled the gaps between the words. Measured,
	// that is what a QTableView's grid did to its own labels -- "a label far
	// wider than its column" came out with a rule in place of every space.
	//
	// So a rule that meets any content is not drawn at all. That is this
	// tree's existing answer for chrome a cell grid cannot represent, applied
	// where it had not reached: CE_HeaderSection draws no chrome and only its
	// label, PE_PanelToolBar draws nothing, PE_IndicatorToolBarHandle draws
	// nothing because its extent is nil, and draw_box() refuses a rectangle
	// under two cells because a border needs a cell of its own. A horizontal
	// grid line between two ONE-CELL rows has no cell of its own either.
	//
	// The blast radius was measured over the whole suite rather than assumed:
	// 510 horizontal rules land on entirely clear cells and are untouched
	// here; 8 land on entirely occupied ones and already drew nothing; and
	// every one of the 426 that were partial belongs to a table's grid, as do
	// all 102 vertical rules, which run down columns already carrying the
	// horizontal grid they crossed.
	//
	// What this does not do is make a table grid possible. That needs the
	// buffer to know a cell was WRITTEN, which is a per-cell flag and a change
	// to the model every tier reads -- and the choice then stops being "a
	// broken grid or none" and becomes a real one. Until then a table renders
	// the way a TUI table usually does, with whitespace between its columns.
	//
	// CONTENT IS NOT ANOTHER RULE, which it was taken for: a chart's left
	// axis met the one along the bottom at their corner and was not drawn,
	// and no grid had lines both ways. Two rules that cross are joined. Nor
	// is it a curve, which the rule passes behind.
	const auto clear_run = [&b](int fixed, int from, int to, bool horizontal) {
		for (int i = from; i <= to; ++i) {
			const int x = horizontal ? i : fixed, y = horizontal ? fixed : i;
			const QString &ch = b.at(x, y).ch;
			if (ch == QStringLiteral(" ") || is_dots(ch) || bar_end(b.at(x, y)))
				continue;
			if (!rule_arms(b, x, y)) return false;
		}
		return true;
	};
	// One cell of a rule, joined to a rule already there. False where a
	// curve is, or the end of a bar, which keep their cell.
	const auto put_rule = [&b](int x, int y, int arms, bool first, bool last,
	                           bool horizontal) {
		if (is_dots(b.at(x, y).ch) || bar_end(b.at(x, y))) return false;
		const int crossed = rule_arms(b, x, y);
		if (!crossed) {
			b.set_glyph(x, y, QString(QChar(rule_glyphs[arms])));
			return true;
		}
		if (first) arms &= ~(horizontal ? ArmLeft : ArmUp);
		if (last)  arms &= ~(horizontal ? ArmRight : ArmDown);
		b.set_glyph(x, y, QString(QChar(rule_glyphs[arms | crossed])));
		return true;
	};
	// A table's grid runs through cells an application has coloured, in one
	// grey chosen for the ground between them. Where that grey cannot be seen
	// on a cell's own ground, the rule takes black or white there.
	// Not for a translucent pen, which asked to be faint.
	const auto readable = [&pi](const Color &ink, const Color &ground) {
		if (pi.alpha() < 255 || ground.kind() == Color::Default
		    || has_minimum_contrast(ink, ground))
			return ink;
		const Color black = Color::rgb(qRgb(0, 0, 0));
		return has_minimum_contrast(black, ground)
		    ? black : Color::rgb(qRgb(255, 255, 255));
	};
	const std::optional<QRect> clip = clip_cells();
	if (clip && clip->isEmpty()) return;
	// A rule is a line that stays in ONE cell row, and the second half of
	// that sentence had to be added when the walk below arrived. The dy test
	// alone is an ABSOLUTE one: a line 200 px across dropping 9 px satisfies
	// it and still straddles a row boundary, and this branch draws such a
	// line as one flat rule at the row of its FIRST point -- so a chart
	// segment sloping gently across the screen came out in the wrong row with
	// none of its slope, which is a wrong picture rather than a coarse one.
	//
	// Nothing that was working moves, and that is measured rather than
	// argued. Counted over the whole suite: 1597 calls reach here, 1481 take
	// the horizontal branch and 111 the vertical, and the number of them that
	// straddle a cell row or a cell column is ZERO -- every rule widget
	// chrome draws has a dy or a dx of exactly nought, so its two ends are in
	// the same cell by construction. The 5 that are left are the diagonals
	// the checks in suite_render add, and before the branch below existed
	// they drew nothing at all.
	const bool one_row = cell_of(m.y1(), ch) == cell_of(m.y2(), ch);
	const bool one_col = cell_of(m.x1(), cw) == cell_of(m.x2(), cw);
	if (qAbs(m.dy()) < ch / 2.0 && one_row) {
		const int y = cell_of(m.y1(), ch);
		auto span = covered(qMin(m.x1(), m.x2()), qMax(m.x1(), m.x2()), cw);
		span.first = qMax(span.first, -1);     // its ends stay out of sight
		span.second = qMin(span.second, b.cols());
		if (clip) {
			if (y < clip->top() || y > clip->bottom()) return;
			span.first = qMax(span.first, clip->left());
			span.second = qMin(span.second, clip->right());
			if (span.first > span.second) return;
		}
		if (grid_of_short_rows(painter(), m.y1() - dev_->origin.y())) return;
		if (!clear_run(y, span.first, span.second, true)) return;
		if (is_separator(painter()))
			dev_->ruled(QRect(span.first, y, span.second - span.first + 1, 1));
		const Color ink = line_for(qRgb(pi.red(), pi.green(), pi.blue()));
		// THE PEN'S STYLE, on this road too, by the argument the weight line
		// below makes: both roads must carry it or a dash would appear on a
		// diagonal and not on a rule, which is the angle-dependence that
		// ruled out the Unicode dashed family in the first place (8.697).
		// Found by measuring rather than by reading: the first version of
		// this change touched only stroke_segment(), the diagonal dashed and
		// every horizontal line stayed solid -- which is the case 8.658
		// measured.
		dash_begin(span.second - span.first + 1);
		for (int x = span.first; x <= span.second; ++x) {
			if (!dash_step() || too_faint(ink, pi.alpha(), b.at(x, y).bg)) continue;
			if (!put_rule(x, y, ArmLeft | ArmRight, x == span.first,
			              x == span.second, true)) continue;
			b.at(x, y).fg = readable(ink_over(ink, pi.alpha(), b.at(x, y).bg),
			                         b.at(x, y).bg);
			// The pen's weight, as stroke_segment() carries it. Both roads
			// must, or weight would appear on a diagonal and not on a rule
			// -- which is the angle-dependence that ruled out the heavy
			// box-drawing family in the first place.
			if (pen_width() > 1.0) b.at(x, y).attrs |= Attr::Bold;
		}
	} else if (qAbs(m.dx()) < cw / 2.0 && one_col) {
		const int x = cell_of(m.x1(), cw);
		auto span = covered(qMin(m.y1(), m.y2()), qMax(m.y1(), m.y2()), ch);
		span.first = qMax(span.first, -1);
		span.second = qMin(span.second, b.rows());
		if (clip) {
			if (x < clip->left() || x > clip->right()) return;
			span.first = qMax(span.first, clip->top());
			span.second = qMin(span.second, clip->bottom());
			if (span.first > span.second) return;
		}
		if (!clear_run(x, span.first, span.second, false)) return;
		const Color ink = line_for(qRgb(pi.red(), pi.green(), pi.blue()));
		dash_begin(span.second - span.first + 1);
		for (int y = span.first; y <= span.second; ++y) {
			if (!dash_step() || too_faint(ink, pi.alpha(), b.at(x, y).bg)) continue;
			if (!put_rule(x, y, ArmUp | ArmDown, y == span.first,
			              y == span.second, false)) continue;
			b.at(x, y).fg = readable(ink_over(ink, pi.alpha(), b.at(x, y).bg),
			                         b.at(x, y).bg);
			if (pen_width() > 1.0) b.at(x, y).attrs |= Attr::Bold;
		}
	} else {
		// Everything that is neither a row nor a column, which until this
		// existed fell off the end of the function and drew nothing. The two
		// branches above are left exactly as they were: their behaviour was
		// measured over the whole suite -- 510 horizontal rules landing on
		// clear cells, 8 on occupied ones, 426 partial, and 102 vertical --
		// and a diagonal is a case they never saw rather than one they got
		// wrong.
		// Its own stroke, so its own phase: this is the third and last
		// caller of the stroke road (8.700) and the only one that draws a
		// single segment.
		dash_begin(std::max(std::abs(m.dx()) / GridMetrics::cw(),
		                    std::abs(m.dy()) / GridMetrics::ch()));
		stroke_dots(m.p1(), m.p2(), clip);
	}
}

// ---- Channel B geometry: diagonals, polylines and polygons -----------------
//
// What this replaced, measured on a custom paintEvent:
//
//     horizontal line   renders as a rule
//     vertical line     renders as a rule
//     diagonal line     NOTHING
//     polyline, curve   NOTHING
//     filled polygon    the box of its bounding rectangle
//
// line() had exactly two branches and a diagonal matched neither, so it fell
// off the end of the function; drawPath() and drawPolygon() both reduced to
// fill_rectf() of the bounding rectangle, which replaces a curve by the box
// around it and a FLAT curve -- whose bounding rectangle collapses to one row
// -- by nothing at all, because box() refuses a rectangle under two cells.
//
// THE GLYPH REPERTOIRE, and why it stops where it does.
//
// The cells go to a TERMINAL, so what draws them is the user's terminal font
// and qtty cannot measure it -- the grid is the terminal's and does not depend
// on the glyph, but whether anything appears in the cell does. Coverage is
// therefore the question, and the only proxy available is what a machine has
// installed. Counted here with `fc-list :charset=NNNN:spacing=100` over the 21
// monospace families on this one that are not DOS bitmap fonts (`fc-list`
// reports 102 and 81 of them are the `Px ` CP437 set, which every terminal
// glyph below is in by construction and which nobody sets a terminal to):
//
//     U+2500, U+2502   the light rules       10, 11 of 21
//     U+2588, U+2592   full and medium       10,  9 of 21 -- drawPixmap()
//                      shade                                already emits the
//                                                           second of these
//     U+2581..U+2587   the eighth blocks          8 of 21
//     U+2596..U+259F   the quadrants              8 of 21
//     U+2571, U+2572   the light diagonals        5 of 21
//     U+1FB00..        the sextants               3 of 21
//     U+2800..U+28FF   braille                    1 of 21 -- Agave
//
// READ THAT AS AN ORDERING AND NOT AS A RATE. The denominator is one machine's
// font directory and it is noisy at both ends: the 21 include an emoji font, a
// SignWriting font and OCR A, none of which anybody reads a terminal in. What
// survives the noise is the ORDER, which is the same however the population is
// drawn -- box drawing is the most widely carried, the diagonals are a tier
// below it, and braille is alone at the bottom.
//
// BRAILLE WAS OUT ON THAT TABLE, AND THE TABLE ASKED THE WRONG MACHINE. The
// argument was that DejaVu Sans Mono, the font qtty measures its grid with,
// has none -- but that font never draws a cell on a terminal. The terminal
// does, with its own font and with whatever it falls back to. Looked at
// 2026-12-11: xterm with its default bitmap font, with DejaVu Sans Mono and
// with Liberation Mono, and kitty, all draw U+2800..U+28FF, a column each,
// two of those fonts carrying none of it. bbq-predictor drew its graph in it
// in three terminals before this library did.
//
// So a curve is dots, two across and four down to a cell, and the diagonals
// above are gone: eight times the places a point can be, where one glyph a
// cell turned every chart into a staircase. What has no braille is the
// Linux console, whose fonts hold 512 glyphs; ansi_backend.cpp sends it a
// dot at the right height instead. The pixel tiers draw the dots themselves.
//
// A RULE STAYS A RULE. A horizontal or a vertical line is a box-drawing
// glyph, whole and joined where two meet, and so is an outline that is
// mostly those: a rounded box read better as four rules than as dots.
//
// The eighth blocks were considered for the top edge of a filled area and not
// taken. They are no better covered than the quadrants, and the fill below
// carries a BACKGROUND colour instead -- which needs no glyph at all, cannot
// be missing from any font, and composes with whatever character is already in
// the cell rather than replacing it.

// A segment clipped to `r`, or false when none of it is inside. Liang-Barsky,
// which answers in the segment's own parameter and so cannot move an endpoint
// off the line.
//
// This is what BOUNDS the walk below, and it is not tidiness. fill_rectf()
// records the same finding from the other side: a layer wider than the
// terminal is the ordinary state of a window whose layout minimum exceeds the
// screen, so a segment running corner to corner across one can be arbitrarily
// long while nothing outside the buffer can be written. Clipped first, the
// number of cells a segment can visit is bounded by the buffer's own extent.
static bool clip_segment(QPointF &a, QPointF &b, const QRectF &r) {
	// Rejected outright rather than clipped. An infinity or a NaN makes every
	// comparison below false, so the clip would pass it through unchanged and
	// the walk would then convert it to an int, which is undefined. An
	// application can produce one -- a chart dividing by an empty data range
	// is the ordinary way -- and the honest answer to a coordinate that names
	// no point is to draw nothing.
	if (!std::isfinite(a.x()) || !std::isfinite(a.y())
	 || !std::isfinite(b.x()) || !std::isfinite(b.y())) return false;
	const double dx = b.x() - a.x(), dy = b.y() - a.y();
	const double p[4] = {-dx, dx, -dy, dy};
	const double q[4] = {a.x() - r.left(), r.right() - a.x(),
	                     a.y() - r.top(),  r.bottom() - a.y()};
	double t0 = 0.0, t1 = 1.0;
	for (int i = 0; i < 4; ++i) {
		if (p[i] == 0.0) {
			if (q[i] < 0.0) return false;           // parallel and outside
			continue;
		}
		const double t = q[i] / p[i];
		if (p[i] < 0.0) { if (t > t1) return false; if (t > t0) t0 = t; }
		else            { if (t < t0) return false; if (t < t1) t1 = t; }
	}
	const QPointF from = a;
	a = QPointF(from.x() + dx * t0, from.y() + dy * t0);
	b = QPointF(from.x() + dx * t1, from.y() + dy * t1);
	return true;
}

// The cells a segment passes through, in order, with how far it travels inside
// each. Amanatides and Woo's grid traversal: every step advances to whichever
// of the next column boundary or the next row boundary the segment reaches
// first, so it visits exactly the cells the segment enters -- no cell missed,
// and none invented. A sampled walk can promise neither at a shallow slope,
// where consecutive samples straddle a column, nor at a steep one, where they
// straddle a row.
//
// `visit` is called as (cell x, cell y, span across in px, span down in px,
// first, last).
//
// TERMINATION, named because this walks coordinates an application supplied.
// `t` is the segment's own parameter, every step raises it to the next
// boundary crossing, and the loop ends when it reaches 1 or when the cell
// holding the far endpoint is reached. That is the bound, and it is enough for
// any finite segment. `cap` is the second one: the caller clips to the buffer
// first, so the cells a legitimate segment can visit are bounded by the
// buffer's own extent and a run that exceeds the cap is a run that should not
// exist. Non-finite input cannot reach here -- clip_segment() refuses it --
// which is what makes the first bound trustworthy rather than merely stated.
template <class Visit>
static void walk_segment(const QPointF &a, const QPointF &b, double cw, double ch,
                         int cap, Visit &&visit) {
	const double dx = b.x() - a.x(), dy = b.y() - a.y();
	// floor(), for the reason line() records: the cell a pixel is IN, not the
	// boundary it is nearest. Rounding put a rule on the last pixel row of a
	// widget into the row below it.
	int cx = int(std::floor(a.x() / cw)), cy = int(std::floor(a.y() / ch));
	const int end_x = int(std::floor(b.x() / cw)), end_y = int(std::floor(b.y() / ch));
	const int step_x = dx > 0 ? 1 : (dx < 0 ? -1 : 0);
	const int step_y = dy > 0 ? 1 : (dy < 0 ? -1 : 0);
	const double never = std::numeric_limits<double>::infinity();
	// Infinity where the segment does not move in that axis at all, which is
	// what stops a horizontal segment ever taking a row step: min() never
	// picks it, and the increment below never runs.
	double at_x = never, at_y = never, per_x = never, per_y = never;
	if (step_x) {
		at_x = ((cx + (step_x > 0 ? 1 : 0)) * double(cw) - a.x()) / dx;
		per_x = double(cw) / std::fabs(dx);
	}
	if (step_y) {
		at_y = ((cy + (step_y > 0 ? 1 : 0)) * double(ch) - a.y()) / dy;
		per_y = double(ch) / std::fabs(dy);
	}
	double t = 0.0;
	for (int guard = 0; guard <= cap; ++guard) {
		const double out = std::min(1.0, std::min(at_x, at_y));
		const double in_x = a.x() + dx * t,   in_y = a.y() + dy * t;
		const double out_x = a.x() + dx * out, out_y = a.y() + dy * out;
		// Both conditions, not either. `out >= 1` is the parametric end and
		// `cx == end_x && cy == end_y` is the geometric one; floating point
		// makes each of them arrive first in different cases, and a segment
		// ending exactly on a cell boundary has an end cell the walk never
		// enters, which only the first can see.
		const bool last = out >= 1.0 || (cx == end_x && cy == end_y);
		visit(cx, cy, std::fabs(out_x - in_x), std::fabs(out_y - in_y),
		      guard == 0, last);
		if (last) return;
		t = out;
		if (at_x < at_y) { cx += step_x; at_x += per_x; }
		else             { cy += step_y; at_y += per_y; }
	}
}

// The glyph for a segment crossing one cell, chosen from how far it travels
// INSIDE that cell rather than from the line's overall slope. The difference
// shows at a shallow slope: a line dropping one row every three columns is a
// run of rules with a single diagonal at each step, and a per-line glyph would
// make it either a staircase of rules with a visible break at every step or a
// run of diagonals that are not diagonal.
//
// The comparison is against half a cell in each axis, which is the same
// half-cell test fill_rectf() applies across a thin rect and covered() applies
// along a rule's length -- stated as a ratio here because a cell is 10 x 19 px
// and comparing raw pixel spans would call every 45-degree line vertical.
// A PEN STYLE AS SKIPPED CELLS. project.md 8.697 decided it and 8.700
// settled the shape; both are summarised where the members are declared.
//
// THE PATTERN IS QT'S, QUANTISED, which is a derivation and not a choice.
// Qt spells its styles as dash patterns in units of pen width -- DashLine
// 4-2, DotLine 1-2, DashDotLine 4-2-1-2, DashDotDotLine 4-2-1-2-1-2 -- and
// those are pixel units, where a four-pixel dash on a ten-pixel cell is
// invisible. So each element takes at least one cell and the structure is
// kept: the dot-dash alternation survives, the element count survives, and
// nothing about the pattern is invented here. Picking cell counts that look
// right would be this tree deciding what the application meant.
static QVarLengthArray<int, 6> dash_cells(Qt::PenStyle style) {
	switch (style) {
	case Qt::DashLine:        return {2, 1};
	case Qt::DotLine:         return {1, 1};
	case Qt::DashDotLine:     return {2, 1, 1, 1};
	case Qt::DashDotDotLine:  return {2, 1, 1, 1, 1, 1};
	// A CUSTOM PATTERN IS DASHED AND NOT SOLID, which is the lesser of two
	// wrongs rather than a reading of the pattern. An application that set
	// one asked for a broken line, and showing it solid loses that outright;
	// showing it as the middle density loses only the proportions. Reading
	// QPen::dashPattern() and quantising it would be the faithful answer and
	// is not attempted here, since every element of a Qt pattern can be
	// under a cell wide and the result would be a pattern of this tree's
	// invention wearing the application's numbers.
	case Qt::CustomDashLine:  return {2, 1};
	default:                  return {};
	}
}

void CellPaintEngine::dash_begin(double cells) {
	dash_at_ = 0.0;
	dash_cell_ = QPoint(-1, -1);
	dash_on_ = true;
	dash_pattern_ = dash_cells(pen_.style());
	// AND A STROKE SHORTER THAN ONE PERIOD IS SOLID, which is the one part
	// of this with no prior art behind it and is named as such in 8.700. A
	// DashDotDotLine period is six cells; a four-cell line would show its
	// first two and read as a line with most of itself missing, which is
	// 8.658's objection holding where Unicode's dashed family does not reach
	// -- a dash needs room to be legible as a dash. The figure follows from
	// the pattern rather than from taste.
	int period = 0;
	for (int n : dash_pattern_) period += n;
	if (period == 0 || cells < period) dash_pattern_.clear();
}

// One cell of pattern, and the answer for THIS cell. Called once per cell
// the stroke covers, including cells that are clipped away or already hold
// a glyph: the phase measures distance along the line, not what got drawn,
// so a line crossing a label keeps its dashes in step on the far side.
bool CellPaintEngine::dash_step() {
	if (dash_pattern_.isEmpty()) return true;
	int period = 0;
	for (int n : dash_pattern_) period += n;
	int at = int(dash_at_) % period;
	dash_at_ += 1.0;
	for (int i = 0; i < dash_pattern_.size(); ++i) {
		if (at < dash_pattern_[i]) return (i % 2) == 0;
		at -= dash_pattern_[i];
	}
	return true;
}

static QString segment_glyph(double across, double down, double dx, double dy,
                             int cw, int ch) {
	const double fx = across / cw, fy = down / ch;
	if (fy * 2.0 < fx) return QStringLiteral("─");
	if (fx * 2.0 < fy) return QStringLiteral("│");
	// Screen coordinates: y grows downwards, so a segment going right and
	// down leans the way U+2572 does. A degenerate segment -- a polygon with
	// a repeated vertex, which is common in generated geometry -- has no
	// direction at all and gets the rule, which is what line() already draws
	// for a zero-length QLineF.
	if (dx == 0.0 && dy == 0.0) return QStringLiteral("─");
	return (dx >= 0) == (dy >= 0) ? QStringLiteral("╲") : QStringLiteral("╱");
}

// In the device's pixels. A plot of metres scaled to the window has a pen a
// hundredth wide, and a drawing of millimetres shrunk to it has one of twenty:
// taken as they stand, the second was a slab.
double CellPaintEngine::pen_width() const {
	if (pen_.isCosmetic()) return pen_.widthF();
	return pen_.widthF() * std::sqrt(std::fabs(xf_.determinant()));
}

// A stroke at the resolution braille has, two dots across a cell and four
// down. Its cells are shared: two curves that cross leave both their dots,
// in the colour of the later. It passes OVER a rule drawn before it, as it
// does on a desktop -- a chart's grid would otherwise cut a gap in every
// series it crossed -- and behind any other character, which is a label.
void CellPaintEngine::stroke_dots(const QPointF &a, const QPointF &b,
                                  const std::optional<QRect> &clip) {
	const QColor pen = pen_ink();
	if (pen.alpha() == 0) return;
	const Color ink = line_for(qRgb(pen.red(), pen.green(), pen.blue()));
	CellBuffer &buf = dev_->buffer();
	const double dw = GridMetrics::cw() / 2.0, dh = GridMetrics::ch() / 4.0;
	const std::optional<QRgb> ground = bare_only_ ? terminal_ground() : std::nullopt;
	QPointF from = a, to = b;
	if (!clip_segment(from, to, QRectF(0, 0, buf.cols() * 2 * dw,
	                                   buf.rows() * 4 * dh))) return;
	// The dots a segment covers and not those it grazes, which is
	// stroke_segment()'s rule and its reasons; one wholly inside a dot
	// keeps it, or a dense curve would be made of nothing.
	struct Dot { int x, y; double share; };
	QVarLengthArray<Dot, 512> run;
	walk_segment(from, to, dw, dh, 2 * buf.cols() + 4 * buf.rows() + 4,
	             [&](int x, int y, double across, double down, bool, bool) {
		run.append({x, y, std::max(across / dw, down / dh)});
	});
	int kept = 0, best = 0;
	for (int i = 0; i < run.size(); ++i) {
		if (run[i].share >= 0.5) ++kept;
		if (run[i].share > run[best].share) best = i;
	}
	// A pen wider than a dot is as many dots, on the axis it crosses.
	// No more of them than there are to draw: a pen that zooming made a
	// million wide took seconds a frame.
	const int thick = int(qBound(1.0, std::round(pen_width() / dw),
	                             2.0 * qMax(2 * buf.cols(), 4 * buf.rows())));
	const bool flat = std::fabs(b.x() - a.x()) >= std::fabs(b.y() - a.y());
	for (int i = 0; i < run.size(); ++i) {
		if (kept > 0 ? run[i].share < 0.5 : i != best) continue;
		// The dash pattern is counted in cells, by the stroke's own road and
		// not the dots': one step for each cell entered.
		const QPoint at(int(std::floor(run[i].x / 2.0)),
		                int(std::floor(run[i].y / 4.0)));
		if (at != dash_cell_) {
			dash_cell_ = at;
			dash_on_ = dash_step();
		}
		if (!dash_on_) continue;
		for (int k = 0; k < thick; ++k) {
			const int px = run[i].x + (flat ? 0 : k - thick / 2);
			const int py = run[i].y + (flat ? k - thick / 2 : 0);
			if (px < 0 || py < 0) continue;
			const int x = px / 2, y = py / 4;
			if (x >= buf.cols() || y >= buf.rows()) continue;
			if (clip && !clip->contains(x, y)) continue;
			Cell &cell = buf.at(x, y);
			if (bare_only_ && can_mix(cell.bg, ground)) continue;
			const bool dots = is_dots(cell.ch);
			settle_edge(cell);
			if (!dots && cell.ch != QStringLiteral(" ")
			    && !rule_arms(buf, x, y)) continue;
			// Unicode numbers the first three rows down the left and then
			// down the right, and added the fourth row afterwards.
			static const uchar bit[4][2] = {
				{ 0x01, 0x08 }, { 0x02, 0x10 }, { 0x04, 0x20 }, { 0x40, 0x80 },
			};
			const char16_t had = dots ? cell.ch.at(0).unicode() : char16_t(0x2800);
			cell.ch = QChar(char16_t(had | bit[py % 4][px % 2]));
			cell.fg = ink_over(ink, pen.alpha(), cell.bg);
			if (pen_width() > 1.0) cell.attrs |= Attr::Bold;
			else if (!dots) cell.attrs &= ~Attrs(Attr::Bold);
		}
	}
}

void CellPaintEngine::stroke_segment(const QPointF &a, const QPointF &b,
                                     const std::optional<QRect> &clip) {
	// An invisible pen writes no glyph. Guarded before anything touches a
	// cell rather than at the write: this path sets `ch` as well as `fg`,
	// so a transparent stroke that got as far as the loop would leave a
	// visible mark whatever colour it was given.
	const QColor seg_pen = pen_ink();
	if (seg_pen.alpha() == 0) return;
	// Resolved ONCE per segment, not once per cell. Reading it inside the
	// loop below cost a QColor construction -- and for a gradient pen, an
	// average over its stops -- for every cell of every stroke, against a
	// 16 ms frame budget. Nothing in the loop can change the pen.
	const int seg_alpha = seg_pen.alpha();
	const Color seg_ink = line_for(qRgb(seg_pen.red(), seg_pen.green(),
	                                    seg_pen.blue()));
	const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
	CellBuffer &buf = dev_->buffer();
	QPointF from = a, to = b;
	if (!clip_segment(from, to, QRectF(0, 0, buf.cols() * double(cw),
	                                   buf.rows() * double(ch)))) return;
	const double dx = b.x() - a.x(), dy = b.y() - a.y();
	// The clip has already bounded the walk to the buffer; this is the cap
	// walk_segment() cannot reach. Every step advances one column or one row,
	// so a segment inside the buffer visits at most cols + rows cells, and the
	// slack is for the boundary cases at each end.
	const int cap = buf.cols() + buf.rows() + 4;
	// `share` is how much of the cell the segment crosses, on whichever axis
	// it crosses more. Collected rather than decided as it goes, because the
	// trim below is a property of the RUN and cannot be judged while the run
	// is still being built.
	struct Visited { int x, y; double across, down, share; };
	QVarLengthArray<Visited, 256> run;
	walk_segment(from, to, cw, ch, cap,
	             [&](int x, int y, double across, double down, bool, bool) {
		run.append({x, y, across, down, std::max(across / cw, down / ch)});
	});
	if (run.isEmpty()) return;

	// The cells the segment COVERS, not the ones it touches -- covered()'s
	// rule, generalised from a rule's length to a walk in two axes. A cell the
	// segment enters by a pixel is not a cell the segment is in: measured on a
	// mnemonic, Qt underlines the marked letter with a line that starts a
	// pixel early, and without that rule every check box, radio button and
	// group box with a mnemonic drew a rule in the gap between its indicator
	// and its label.
	//
	// It is applied to EVERY cell here and not only to the two ends, which is
	// where this had to differ from covered(), and the case that forced it is
	// a grid traversal's oldest one. When a segment passes exactly through a
	// lattice corner -- which a corner-to-corner diagonal on a square cell
	// grid does at every single step -- the walk reaches the column boundary
	// and the row boundary at the same parameter, takes them one at a time,
	// and so visits an extra cell that the segment's interior never enters at
	// all. Measured before the rule was widened: a diagonal across a 10 x 10
	// buffer drew twenty cells rather than ten, a doubled trace one row below
	// where the line is, and it overwrote a column of text the line does not
	// touch. Those cells have zero span in both axes, so the same half-cell
	// question that catches the mnemonic catches them, asked of the middle of
	// the run rather than only its ends.
	//
	// No gap can open. Where a segment crosses a cell boundary inside a
	// column, the two cells' shares of that column sum to one, so at most one
	// of them can be under a half -- and where they are exactly equal both are
	// kept. What the trim removes is a duplicate, never the only candidate.
	//
	// And a segment wholly inside ONE cell keeps that cell whatever its share:
	// it is the only cell it can be in, and a polyline dense enough to be a
	// curve is made almost entirely of such segments, so trimming them would
	// delete the curve rather than tidy it. The `best` fallback is that rule
	// stated so it also covers a short segment straddling two cells, which
	// covered() answers by trimming the first end and then finding the second
	// is no longer a second.
	int kept = 0, best = 0;
	for (int i = 0; i < run.size(); ++i) {
		if (run[i].share >= 0.5) ++kept;
		if (run[i].share > run[best].share) best = i;
	}
	for (int i = 0; i < run.size(); ++i) {
		if (kept > 0 ? run[i].share < 0.5 : i != best) continue;
		// The pen's STYLE, one cell of pattern at a time. Placed after the
		// trim and before the clip: a cell the trim rejected is a duplicate
		// and was never on the line, while a cell clipped away or already
		// occupied was -- so the first must not advance the phase and the
		// others must, or a line crossing a label comes back out of step.
		const bool inked = dash_step();
		const int x = run[i].x, y = run[i].y;
		if (!inked) continue;
		if (clip && !clip->contains(x, y)) continue;
		if (x < 0 || y < 0 || x >= buf.cols() || y >= buf.rows()) continue;
		Cell &cell = buf.at(x, y);
		// Per cell, where a rule is all or nothing, and the difference is
		// deliberate. line()'s clear_run() refuses a rule that meets ANY
		// content, because a table's grid line crossing a row of text
		// otherwise filled the gaps between the words and that reads as
		// corruption. A curve is not a rule: it crosses whatever a chart has
		// already drawn -- an axis label, a legend -- and dropping the whole
		// segment because one cell holds a character loses the curve rather
		// than tidying it. Skipping that one cell reads as the curve passing
		// behind the label, which is what it is doing.
		if (cell.ch != QStringLiteral(" ")) continue;
		cell.ch = segment_glyph(run[i].across, run[i].down, dx, dy, cw, ch);
		// The pen, by line_for()'s rule: an application's own colour is
		// carried and Qt's frame greys are not. A curve is the case that
		// makes this matter -- a chart draws several series and they are
		// told apart by colour, so a plot rendered in one ink is a plot with
		// its legend removed.
		cell.fg = ink_over(seg_ink, seg_alpha, cell.bg);
		// AND THE PEN'S WEIGHT, WHICH WAS DROPPED ENTIRELY UNTIL NOW.
		//
		// A stroke becomes a line of cells whatever its pen width -- that is
		// this function's design and it is right, since a three-pixel line
		// drawn two rows thick reads as a bar rather than a line. But the
		// width was then thrown away: measured against an independent raster
		// render, pens of 0, 1 and 3 pixels all marked the same 20 cells, so
		// an application distinguishing series or emphasis by pen weight had
		// that distinction silently removed. The shipped example does
		// exactly that -- `example/chat/chat.h` draws its stickers with pens
		// of 3 and 4 beside hairlines -- and every one of them came out the
		// same.
		//
		// Attr::Bold carries it. It is the one expression of weight that
		// works on ALL FOUR segment glyphs: the heavy box-drawing family has
		// no diagonals, so a heavy line would change weight with its angle,
		// which is worse than one weight throughout. It collides with
		// nothing -- Bold otherwise arrives only from a bold FONT, and a
		// drawn segment has no font -- and the double-line family that would
		// have been the other candidate already means focus.
		//
		// Above one pixel, because Qt spells a hairline as 0 and as 1 and
		// both are the ordinary case.
		if (pen_width() > 1.0) cell.attrs |= Attr::Bold;
	}
}

void CellPaintEngine::stroke_polyline(const QPolygonF &pts, bool close,
                                      const std::optional<QRect> &clip) {
	// THE WHOLE STROKE'S LENGTH IN CELLS, before any of it is drawn, because
	// the short-stroke rule is about the stroke and not a segment: a curve is
	// made of segments each shorter than any pattern, and asking per segment
	// would leave every one of them "on". Measured the way walk_segment()
	// counts -- a segment visits about max(dx/cw, dy/ch) cells -- which needs
	// no walk.
	const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
	double cells = 0.0;
	const auto add = [&](const QPointF &a, const QPointF &b) {
		cells += std::max(std::abs(b.x() - a.x()) / cw,
		                  std::abs(b.y() - a.y()) / ch);
	};
	for (int i = 0; i + 1 < pts.size(); ++i) add(pts[i], pts[i + 1]);
	if (close && pts.size() > 2 && pts.first() != pts.last())
		add(pts.last(), pts.first());
	dash_begin(cells);

	// DOTS UNLESS IT IS MOSTLY RULES, asked of the whole stroke so that one
	// outline is drawn one way. A rounded box is four rules with a little
	// curve at each corner; a series that holds steady for a while is not.
	double straight = 0.0;
	const auto rule = [&](const QPointF &a, const QPointF &b) {
		const double across = std::abs(b.x() - a.x()) / cw,
		             down = std::abs(b.y() - a.y()) / ch;
		if (std::min(across, down) < 0.01) straight += std::max(across, down);
	};
	for (int i = 0; i + 1 < pts.size(); ++i) rule(pts[i], pts[i + 1]);
	if (close && pts.size() > 2 && pts.first() != pts.last())
		rule(pts.last(), pts.first());
	// A left out area's edge is one whatever its slope: it stands for data.
	const bool dots = bare_only_ || cells - straight > cells / 3;
	const auto draw = [&](const QPointF &a, const QPointF &b) {
		if (dots) stroke_dots(a, b, clip);
		else      stroke_segment(a, b, clip);
	};
	for (int i = 0; i + 1 < pts.size(); ++i) draw(pts[i], pts[i + 1]);
	if (close && pts.size() > 2 && pts.first() != pts.last())
		draw(pts.last(), pts.first());
}

// The cells a polygon covers, filled with the brush.
//
// Scanline against each cell row's CENTRE, so a cell is filled when the
// polygon covers its middle. That is the same question to_cells() answers for
// a rectangle by rounding each edge to the nearest cell, asked in a form that
// works for a shape with no edges to round -- and it is why the two agree on a
// rectangle, which matters because drawPath() has always sent QTextLayout's
// selection rectangles down the fill road.
//
// The alternative this replaced was filling the BOUNDING RECTANGLE, and the
// case against it is not that it is coarse. A triangle's bounding rectangle is
// twice its area, so half the cells it colours are cells nothing was drawn in
// -- it invents content rather than losing it, and a reader cannot tell which
// half is which. Drawing nothing at all would at least be honest. This is
// neither: the polygon's own cells, and no others.
//
// THE SAME RULE clip_cells() obeys by drawing MORE: never lose what the
// application drew, and never invent what it did not. There a cell only
// partly inside the clip holds real drawing, so admitting it keeps content;
// here a cell inside the bounding rectangle holds none, so claiming it
// invents some. 0b carried the two as a contradiction about direction; the
// direction is a consequence, not the rule. 8.656.
void CellPaintEngine::fill_polygon(const QPolygonF &pts, bool winding,
                                   const std::optional<QRect> &clip) {
	if (pts.size() < 3) return;
	const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
	CellBuffer &buf = dev_->buffer();
	const QRectF box_px = pts.boundingRect();
	if (!std::isfinite(box_px.left()) || !std::isfinite(box_px.top())
	 || !std::isfinite(box_px.right()) || !std::isfinite(box_px.bottom())) return;

	QRect cells(int(std::floor(in_reach(box_px.left() / cw))),
	            int(std::floor(in_reach(box_px.top() / ch))),
	            0, 0);
	cells.setRight(int(std::floor(in_reach(box_px.right() / cw))));
	cells.setBottom(int(std::floor(in_reach(box_px.bottom() / ch))));
	QRect bounded = cells & QRect(0, 0, buf.cols(), buf.rows());
	if (clip) bounded &= *clip;
	if (bounded.isEmpty()) return;

	const FillCell f = brush_cell(
	    int(brush_colour(brush_).alpha() * opacity_ + 0.5) >= 255);
	// The same test fill_rectf() applies, asked of the polygon's own cell
	// extent rather than of a scanline's: a surface role the theme has left at
	// the terminal's own background erases, and a shape one cell wide or one
	// cell tall is a rule or a caret rather than a surface and must not.
	const bool erasing = f.erase;
	if (erasing && (cells.width() <= 1 || cells.height() <= 1)) return;
	const Cell written = erasing ? Cell{} : f.cell;

	// THE BRUSH'S ALPHA, WHICH THIS DROPPED: every cell got the colour
	// opaque, where fill_rectf() has blended since 6.1. A translucent shape
	// is washed over what is there instead, and a wholly transparent one
	// draws nothing, as Qt draws nothing.
	//
	// ONCE A CELL, AND BY HOW MUCH OF IT THE SHAPE COVERS. The coverage
	// pass below finds a cell once for every pixel row it covers, so a wash
	// counts the pixels instead and mixes each cell once, at the brush's
	// alpha times the share of the cell that is under the shape. That is
	// the average the desktop's own pixels make of the cell, which an
	// opaque shape cannot have -- a cell holds one ground -- and a
	// translucent one can. A band two pixels thick along a curve is then
	// the faint thing it is on the desktop, where washing the whole cell
	// made bbq-predictor's range-behind-the-mean a dark-red smear over its
	// own curve, and an area's edge is a lighter cell rather than a step.
	const QColor src = brush_colour(brush_);
	bool bare_area = false;                     // left out of a whole cell
	const int alpha = qBound(0, int(src.alpha() * opacity_ + 0.5), 255);
	if (alpha <= 0) return;                     // a shape Qt draws nothing of
	const bool washing = !erasing && alpha < 255;
	const std::optional<QRgb> ground = washing ? terminal_ground() : std::nullopt;
	// AN OPAQUE SHAPE'S EDGE IS DRAWN IN QUARTERS OF A CELL, where the font
	// has the glyphs: a cell the shape covers part of holds the block nearest
	// that part, over the ground it had. Whole cells made a clock's hand a
	// staircase three cells wide and five rating stars one bar. Halves on the
	// Linux console, whole cells where there is nothing past ASCII.
	const TerminalFont font = terminal_font();
	const bool quarters = !erasing && !washing && !font.ascii;
	QVector<int> covered;              // per cell, or per quarter of one
	if (washing) covered.resize(bounded.width());
	if (quarters) covered.resize(bounded.width() * 4);
	const auto put = [&](int from, int to, int y) {
		if (!washing && !quarters)
			buf.fill(QRect(from, y, to - from + 1, 1), written);
	};
	// The pixels of one sample row's span that fall in each cell.
	const auto count = [&](int first_px, int last_px, bool lower) {
		for (int x = qMax(first_px / cw, bounded.left());
		     x <= qMin(last_px / cw, bounded.right()); ++x) {
			const auto within = [&](int from, int to) {
				return qMax(0, qMin(last_px, to - 1) - qMax(first_px, from) + 1);
			};
			const int left = x * cw, middle = left + cw / 2;
			int *const at = covered.data()
			              + (x - bounded.left()) * (quarters ? 4 : 1);
			if (washing) {
				at[0] += within(left, left + cw);
				continue;
			}
			at[lower ? 2 : 0] += within(left, middle);
			at[lower ? 3 : 1] += within(middle, left + cw);
		}
	};
	// The cells the shape only grazes, kept for the end: they are noise along
	// the edge of a body and part of a line.
	struct Graze { int x, y, mask, share; };
	QVector<Graze> grazes;
	bool drew = false, body = false;
	const auto lay_quarters = [&](int y) {
		const int upper = (ch + 1) / 2, lower = ch - upper;
		const int narrow = cw / 2, wide = cw - narrow;
		const int area[4] = { narrow * upper, wide * upper,
		                      narrow * lower, wide * lower };
		for (int x = bounded.left(); x <= bounded.right(); ++x) {
			const int *const c = covered.constData() + (x - bounded.left()) * 4;
			int share[4] = { c[0], c[1], c[2], c[3] };
			const int total = share[0] + share[1] + share[2] + share[3];
			if (total <= 0) continue;
			int mask = 0, most = 0;
			for (int q = 0; q < 4; ++q) {
				if (share[q] * 2 >= area[q]) mask |= 1 << q;
				if (share[q] * area[most] > share[most] * area[q]) most = q;
			}
			if (font.console) {        // it has the halves one above the other
				mask = (2 * (share[0] + share[1]) >= area[0] + area[1] ? 3 : 0)
				     | (2 * (share[2] + share[3]) >= area[2] + area[3] ? 12 : 0);
			}
			// A shape thinner than a quarter still shows, where it has a
			// tenth of the cell. Less is its corner reaching over from the
			// cell beside, which has it -- unless the shape is thin all
			// over, as a ring is, and then a twentieth counts; or no cell
			// has even that.
			const bool graze = !mask && total * 10 < cw * ch;
			// Every quarter with as much of it, or a level band is a comb.
			if (!mask && font.console) mask = most < 2 ? 3 : 12;
			if (!mask)
				for (int q = 0; q < 4; ++q)
					if (4 * share[q] * area[most] >= 3 * share[most] * area[q])
						mask |= 1 << q;
			if (graze) {
				grazes.append({x, y, mask, total});
				continue;
			}
			drew = true;
			body = body || total * 2 > cw * ch;
			if (mask == 15) buf.fill(QRect(x, y, 1, 1), written);
			else fill_quarters(buf, x, y, mask, written);
		}
	};

	// Hoisted out of the row loop and cleared per row: a chart's area polygon
	// has one vertex per sample and this runs once per cell row, so a vector
	// allocated inside would be allocated once per row of every fill.
	QVector<double> crossings;
	QVector<int> directions, order;
	// Hoisted for the reason the four above are: the coverage pass below runs
	// once per PIXEL row of every cell row it touches, so a vector allocated
	// inside it would be allocated nineteen times a row.
	QVector<double> cov_xs;
	QVector<int> cov_dirs, cov_ord, cov_edges;

	// COVERAGE, ASKED PER PIXEL ROW, WHICH IS 0b'S UNDER-COVERAGE ROW CLOSED.
	//
	// The scanline below samples each cell row once, at its middle, which is
	// right for a shape covering cell centres and wrong for a slanted one:
	// 8.649 measured a filled band losing half to two thirds of its cells
	// against an independent raster render -- 6 cells of 20 for a 3-pixel
	// band at a gentle slope -- and that is an area chart's body.
	//
	// 8.384's row-band pass exists for the case where the sample line finds
	// NOTHING, and 8.649 tried extending it to every row: it over-covered,
	// marking a cell raster leaves blank, because the band marks every cell an
	// EDGE touches rather than where the shape actually is. 8.386 forbids that
	// direction outright -- the fill may mark fewer cells than raster and must
	// never invent one -- and the suite caught it in a minute.
	//
	// So ask the shape instead of the edge, at every pixel row of the cell
	// row. **This cannot over-cover, by construction**: a span found at a
	// sample y means the shape covers pixels at that y inside the marked
	// cell's columns, and a cell containing a covered pixel is one raster
	// inks. More samples can only move the answer towards raster from below,
	// never past it.
	//
	// By OVERLAP rather than by centre, and the difference is deliberate. The
	// scanline's own rule is that a cell belongs to a span when its centre
	// does, which is the right question to ask of one sample line. Coverage is
	// a different question -- does the shape touch this cell at all -- and
	// raster answers it by inking any cell with a covered pixel, so overlap is
	// what agrees with it.
	//
	// It SUPPLEMENTS the two passes below rather than replacing them: marking
	// is idempotent, nothing existing changes behaviour, and the thin-shape
	// rescue keeps the case it was written for.
	const auto mark_covered = [&](int y) {
		const double top = double(y) * ch, bot = double(y + 1) * ch;
		// THE EDGES THIS ROW CAN POSSIBLY MEET, COLLECTED ONCE, because
		// otherwise every sample tests every edge and the cost is the whole
		// polygon times nineteen times the rows it covers.
		//
		// Measured before this filter, on a 401-vertex area fill over
		// section 11's own 200x60 grid: **14.73 ms a fill, 92 per cent of
		// the 16 ms frame budget** -- which is not a price this is worth,
		// however exact it is.
		//
		// The filter is exact rather than a heuristic: an edge whose y-range
		// does not meet this cell row cannot cross any sample line inside
		// it, so dropping it changes no crossing. An edge that spans the row
		// entirely -- a shape's vertical side -- does meet it and is kept.
		cov_edges.clear();
		for (int i = 0; i < pts.size(); ++i) {
			const QPointF &p1 = pts[i], &p2 = pts[(i + 1) % pts.size()];
			if (qMax(p1.y(), p2.y()) < top || qMin(p1.y(), p2.y()) >= bot)
				continue;
			cov_edges.append(i);
		}
		if (cov_edges.size() < 2) return;
		for (double s = top + 0.5; s < bot; s += 1.0) {
			cov_xs.clear();
			cov_dirs.clear();
			for (int k = 0; k < cov_edges.size(); ++k) {
				const int i = cov_edges[k];
				const QPointF &p1 = pts[i], &p2 = pts[(i + 1) % pts.size()];
				// Half-open in y, as the scanline is and for the same
				// reason: a vertex exactly on the sample line must not be
				// counted twice and turn the parity inside out.
				if ((p1.y() <= s) == (p2.y() <= s)) continue;
				const double t = (s - p1.y()) / (p2.y() - p1.y());
				cov_xs.append(p1.x() + t * (p2.x() - p1.x()));
				cov_dirs.append(p2.y() > p1.y() ? 1 : -1);
			}
			if (cov_xs.size() < 2) continue;
			cov_ord.resize(cov_xs.size());
			for (int i = 0; i < cov_ord.size(); ++i) cov_ord[i] = i;
			std::sort(cov_ord.begin(), cov_ord.end(),
			          [&](int l, int r) { return cov_xs[l] < cov_xs[r]; });
			int wind = 0;
			for (int i = 0; i + 1 < cov_ord.size(); ++i) {
				wind += winding ? cov_dirs[cov_ord[i]] : 1;
				const bool inside = winding ? (wind != 0) : (wind % 2 != 0);
				if (!inside) continue;
				const double lo = cov_xs[cov_ord[i]];
				const double hi = cov_xs[cov_ord[i + 1]];
				// BY COVERED PIXEL CENTRES, NOT BY GEOMETRIC OVERLAP, and
				// the difference is one cell of over-coverage that this
				// file's own raster comparison caught.
				//
				// Overlap says a cell is covered if the span reaches into
				// it at all. Raster does not ink a pixel it merely grazes:
				// it inks one whose COVERAGE passes a threshold, so a span
				// ending a fraction of a pixel inside a cell leaves that
				// cell blank there and marked here. Measured on
				// suite_render's own slanted band: 23 cells against
				// raster's 22, which 8.386 forbids outright.
				//
				// So ask which PIXELS the span covers -- a pixel is covered
				// when its centre is inside -- and mark the cells those
				// pixels are in. That is the same question raster asks, one
				// step coarser, and it cannot claim a cell whose every
				// pixel centre is outside the shape.
				const int first_px = int(std::ceil(in_reach(lo - 0.5)));
				const int last_px = int(std::ceil(in_reach(hi - 0.5))) - 1;
				if (last_px < first_px) continue;
				if (washing || quarters) {
					count(qMax(first_px, 0), last_px, s - top > (ch + 1) / 2);
					continue;
				}
				int first = first_px / cw;
				int last = last_px / cw;
				if (last < first) last = first;
				const int from = qMax(first, bounded.left());
				const int to = qMin(last, bounded.right());
				if (to >= from) put(from, to, y);
			}
		}
	};

	for (int y = bounded.top(); y <= bounded.bottom(); ++y) {
		if (washing || quarters) std::fill(covered.begin(), covered.end(), 0);
		mark_covered(y);
		if (quarters) { lay_quarters(y); continue; }
		const double sample = (double(y) + 0.5) * ch;
		crossings.clear();
		directions.clear();
		for (int i = 0; i < pts.size(); ++i) {
			const QPointF &p1 = pts[i], &p2 = pts[(i + 1) % pts.size()];
			// Half-open in y -- [min, max) -- which is what stops a vertex
			// landing exactly on the sample line being counted twice and
			// turning the parity inside out for the rest of the row. A
			// horizontal edge contributes nothing, which is correct: it
			// crosses the sample line nowhere.
			if ((p1.y() <= sample) == (p2.y() <= sample)) continue;
			const double t = (sample - p1.y()) / (p2.y() - p1.y());
			crossings.append(p1.x() + t * (p2.x() - p1.x()));
			directions.append(p2.y() > p1.y() ? 1 : -1);
		}
		// 8.384'S ROW-BAND PASS WAS HERE AND IS GONE, SUBSUMED.
		//
		// It existed because one sample line per row cannot see a shape
		// lying between two of them, and it answered by asking which cells
		// each EDGE passes through within the row. That is an approximation
		// of coverage, and mark_covered() above computes coverage itself, at
		// every pixel row -- so every case the band rescued is now found
		// exactly rather than approximately. Measured with the band removed:
		// all twelve cases of a thickness-by-slope sweep match an
		// independent raster render, and the whole suite is green.
		//
		// AND IT WAS OVER-COVERING, WHICH IS WHY THIS IS A REMOVAL RATHER
		// THAN A DEAD BRANCH LEFT IN PLACE. Marking every cell an edge
		// touches claims cells the shape does not reach: on suite_render's
		// own slanted band it marked cell 17 of row 1, where raster's best
		// alpha is 0 -- nothing drawn at all. 8.386 forbids that direction
		// outright. The check beside that fixture could not see it because it
		// asserted a CONSTANT, `slanted(6) < 20`, pinning the under-coverage
		// instead of comparing against raster; the under-coverage it pinned
		// hid an over-coverage underneath. It compares against raster now.
		// Sorted together, so a winding count stays paired with its crossing.
		// An index sort rather than a struct, so the three vectors can be
		// reused across rows.
		order.resize(crossings.size());
		for (int i = 0; i < order.size(); ++i) order[i] = i;
		std::sort(order.begin(), order.end(),
		          [&](int l, int r) { return crossings[l] < crossings[r]; });

		int wind = 0;
		for (int i = 0; i + 1 < order.size(); ++i) {
			wind += winding ? directions[order[i]] : 1;
			const bool inside = winding ? (wind != 0) : (wind % 2 != 0);
			if (!inside) continue;
			const double lo = crossings[order[i]], hi = crossings[order[i + 1]];
			// A cell is in the span when its CENTRE is, which is the same
			// question the row sample above asks, asked along the other axis.
			int first = int(std::ceil(in_reach(lo / cw - 0.5)));
			int last = int(std::floor(in_reach(hi / cw - 0.5)));
			// THE SUB-CELL SPAN RESCUE WAS HERE AND IS GONE, SUBSUMED --
			// the same removal 8.384's row-band pass got, for the same
			// reason, and it was the remaining half of that pair.
			//
			// It existed because a span narrower than a cell contains no
			// centre, so asking only about centres lost it: a 3-pixel
			// diagonal band over 20 cells drew 20 cells at slopes of 1 and
			// 4 and NONE at 0.25, 0.5 and 2, the shape and the grid both
			// being regular. It answered by marking the one cell the span's
			// midpoint falls in.
			//
			// mark_covered() above makes that unreachable. It runs
			// unconditionally for every row, before this scanline, and
			// marks by OVERLAP at every pixel row -- and this scanline's
			// own sample, (y + 0.5) * ch, is one of those pixel rows. So at
			// the very y this span was found, coverage has already marked
			// every cell the span touches, which is a superset of the one
			// cell the midpoint falls in. The rescue could not add a cell.
			//
			// Measured rather than argued, three ways: removing it changes
			// no line of the whole suite's output; a band swept over six
			// thicknesses from 0.4 to 3.0 px is identical at every one; and
			// a 7-pixel sliver built so that every row's span lies strictly
			// between two cell centres still marks 12 cells over 6 of 6
			// rows without it. project.md 8.720.
			// THROUGH fill() rather than cell by cell, which is how this
			// run gets the wide-cell guard: a fill ending in the middle of
			// a two-column cluster used to leave the other half behind,
			// and that guard lives at fill()'s own edges.
			//
			// writable(), which is what fill() asks and so what
			// fill_rectf() has always honoured. It carries the buffer's
			// OWN clip as well as its bounds, and Channel A sets that one
			// around a widget it is drawing (CellClip) -- so a fill
			// reached from inside a style path stops where the widget
			// does.
			{
				const int from = qMax(first, bounded.left());
				const int to = qMin(last, bounded.right());
				if (to >= from) put(from, to, y);
			}
		}
		if (washing)
			for (int x = bounded.left(); x <= bounded.right(); ++x) {
				const int share = qMin(covered[x - bounded.left()], cw * ch);
				const int a = (alpha * share + cw * ch / 2) / (cw * ch);
				if (a <= 0 || !buf.writable(x, y)) continue;
				// Over a ground nothing can mix with the shade is laid
				// down opaque, and so only where the shape is most of the
				// cell: a band grazing it would otherwise be a solid cell.
				const Color &under = buf.at(x, y).bg;
				if (!can_mix(under, ground) && share * 2 < cw * ch) continue;
				if (left_out(fine_fills_, a, under, ground)) {
					bare_area = bare_area || share >= cw * ch;
					continue;
				}
				wash(buf.at(x, y), src, a, written.bg, ground);
			}
	}
	if (bare_area) outline_left_out(pts, clip);
	for (const Graze &g : grazes)
		if (!drew || (!body && g.share * 20 >= cw * ch))
			fill_quarters(buf, g.x, g.y, g.mask, written);
}

} // namespace Qtty
