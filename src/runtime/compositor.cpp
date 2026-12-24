// src/runtime/compositor.cpp -- L6 composition (section 5.4 step 3, section 8.1) and
// FrameScheduler (section 5.4 steps 1-4, simplified per section 16.1 F9: full render + diff
// beats damage tracking at these sizes).
#include "qtty/runtime.h"
#include "../render/root_paint.h"
#include "frame_request.h"
#include "effects.h"
#include "../render/placement_cut.h"
#include "late_font.h"
#include "handover.h"
#include "hover.h"
#include <QLayout>
#include <QLoggingCategory>
#include "qtty/windows.h"
#include "qtty/grid.h"
#include "qtty/paint.h"
#include "qtty/application.h"
#include "qtty/graphics.h"
#include "qtty/overlay.h"
#include "title_keeper.h"
#include "../window_title.h"
#include "window_fit.h"
#include "placement_paint.h"
#include "../cell_geometry.h"
#include "../graphics/sixel_rows.h"
#include "../core/bidi.h"
#include <QtMath>
#include <QScopedValueRollback>
#include <QtWidgets>
#include <QWindow>
#include <algorithm>
#include <cstdlib>

namespace Qtty {

Q_LOGGING_CATEGORY(lc_frame, "qtty.frame", QtInfoMsg)

// A GROUND A LITTLE NEARER THE INK, which is what a desktop does and is no
// mark this library has given a meaning: reverse is selected, underline is
// current. Where the ground is not known, or sixteen colours have nothing a
// little nearer, the letters are bold instead. A selected cell is loud enough.
void apply_hover(const QWidget &root, CellBuffer &buf, const QPoint &origin) {
	const HoverMark &mark = hover_mark();
	QWidget *const w = mark.widget;
	if (!w || w->window() != &root || !w->isVisible() || !w->isEnabled()) return;
	QRect r = mark.rect & w->rect();
	for (const QWidget *p = w; p != &root; p = p->parentWidget())
		r = r.translated(p->pos()) & p->parentWidget()->rect();
	if (r.isEmpty()) return;
	lift_cells(buf, cells_of_rect(r, &root, origin));
}

void lift_cells(CellBuffer &buf, const QRect &in) {
	const QRect cells = in & QRect(0, 0, buf.cols(), buf.rows());
	if (cells.isEmpty()) return;
	const Capabilities can = capabilities();
	const bool fine = can.color >= Capabilities::Xterm256;
	for (int y = cells.top(); y <= cells.bottom(); ++y)
		for (int x = cells.left(); x <= cells.right(); ++x) {
			Cell &c = buf.at(x, y);
			if (c.attrs.testFlag(Attr::Reverse)) continue;
			std::optional<QRgb> under;
			if (c.bg.kind() == Color::Rgb) under = c.bg.value();
			else if (c.bg.kind() == Color::Default && can.background_known)
				under = can.background.rgb();
			if (!fine || !under) {
				if (c.ch != QLatin1String(" ")) c.attrs |= Attr::Bold;
				continue;
			}
			const int to = qGray(*under) < 128 ? 255 : 0;
			const auto near = [to](int v) { return v + (to - v) * 18 / 100; };
			c.bg = Color::rgb(qRgb(near(qRed(*under)), near(qGreen(*under)),
			                       near(qBlue(*under))));
		}
}


// design.md section 5.7's stacking, which the struct had lost. Painter's
// algorithm, so the LAST one drawn is the one on top -- which makes the paint
// order the stacking order, and z is what overrides it.
//
// Sorted by INDEX rather than by copying the placements into a sorted vector.
// A CellImage carries a QPixmap, so a sorted copy is a pile of implicitly
// shared handles built and destroyed once per frame to decide a paint order,
// and the indices answer the same question in an int apiece.
//
// std::stable_sort, not std::sort, and the distinction is the whole of what
// the default z means. Equal z has to keep the order the painter produced,
// because that order is the only statement anybody has made about two
// placements that both say nothing about stacking -- and today EVERY
// placement in this tree is one of those, nothing yet having a reason to set
// z. A plain sort would therefore leave the overwhelmingly common case, a
// whole frame at z 0, painting in an order the standard declines to specify:
// two overlapping pictures could stack one way under one libstdc++ and the
// other way under the next, from a buffer that said exactly the same thing
// both times, and no check here could catch it because there is nothing to
// compare against.
//
// ~~Overlay::visible_overlays() uses a plain std::sort over overlays, so
// equal-z OVERLAYS already have that gap.~~ **It uses std::stable_sort too
// since 2026-10-28**, so the two agree and the paragraph above now describes
// both. This asked for the change to be measured rather than swept along,
// because an overlay id IS that list's index and the terminal holds it
// between frames -- `present_overlay(id++)` below, retired by
// `clear_overlay()` -- so a different order is a different thing cleared.
//
// MEASURED, and the answer is that nothing moved. libstdc++ insertion-sorts
// below 16 elements, which is stable, so std::sort already produced creation
// order for every realistic overlay count and the two spellings are
// byte-identical there; they diverge only from n = 17 equal-z overlays. What
// changed is the direction this comment feared: an id was previously
// arbitrary among equal z and could differ between libstdc++ versions, and
// is now fixed by creation order. 8.624.
void paint_placements(QPainter &p, const QVector<CellImage> &images,
                      int cw, int ch) {
	QVector<int> order(images.size());
	for (int i = 0; i < order.size(); ++i) order[i] = i;
	std::stable_sort(order.begin(), order.end(), [&](int a, int b) {
		return images[a].z < images[b].z;
	});
	for (int i : order) {
		const CellImage &ci = images[i];
		// THE PRODUCER'S CLIP, applied as a painter clip rather than by
		// cropping the pixmap: this is the raster path a GUI build and
		// qtty-inspect take, and it has to agree with what the terminal
		// tiers draw or the two frontends disagree about a scrolled surface.
		// has_clip false is no restriction, which is every placement an
		// application makes by hand. 8.502.
		if (ci.has_clip) {
			p.save();
			p.setClipRect(QRect(ci.clip.x() * cw, ci.clip.y() * ch,
			                    ci.clip.width() * cw, ci.clip.height() * ch));
		}
		p.drawPixmap(QRect(QPoint(ci.cell_rect.x() * cw, ci.cell_rect.y() * ch),
		                   ci.drawn_px()), ci.pixmap);
		if (ci.has_clip) p.restore();
	}
}

// ----------------------------------------------------------------- Compositor
namespace {

// Whether a top-level can be composited at all. Anything the terminal cannot
// show is skipped rather than rendered into nowhere: a widget that is not
// visible, one of the platform's own bookkeeping windows, or a window with no
// size yet (section 5.4 step 3).
bool is_compositable(const QWidget *w) {
	return w && w->isVisible() && w->windowType() != Qt::Desktop && !w->size().isEmpty();
}

// Whether a top-level belongs in the window strip, asked in ONE place
// because two loops need it: the sweep over Qt's list, which decides
// membership, and the walk over the remembered order, which decides
// position. Written out twice it could not be broken by a single sabotage
// -- either copy alone keeps a window out, so an entry removing one left
// every check green and reported that the code was broken and nothing
// noticed.
//
// A POPUP is not a window to switch to, nor is a modal -- the modal is the
// whole input tree while it is up (section 8.3). Nor is a window that
// cannot take input at all: qtty's own overlay twins are frameless,
// always-on-top Qt::Tool windows carrying Qt::WindowTransparentForInput,
// and offering one as somewhere to go would put a person in a window where
// nothing they pressed could do anything. Measured when they briefly became
// strip members: every graphics fixture grew a strip row, which moved the
// damage under three checks that have nothing to do with windows.
bool strip_member(const QWidget *w) {
	// Nor what was a window and is a child again: a video view made one for as
	// long as it filled the screen kept the terminal after it had gone back.
	if (!w->isWindow() || !is_compositable(w)) return false;
	if (InputRouter::is_popup_layer(w)) return false;
	if (w->windowFlags().testFlag(Qt::WindowTransparentForInput)) return false;
	return !w->isModal();
}

// Where a layer goes inside the terminal rectangle (section 8.1).
//
// `flip` is for anchored layers -- menus, combo drop-downs, tooltips -- whose
// top-left IS the point they were opened at. section 8.1: "a menu opening at
// x=78 must flip left, which the desktop code never had to do". Flipping puts
// the far edge on the anchor, so the menu stays attached to the item it was
// opened from; sliding it along the edge, which qBound alone does, detaches it
// and can cover that item. Sliding stays as the fallback for a layer too big
// to fit on either side of its anchor, where there is nothing better to do.
QPoint placed_at(const QRect &g, int cols, int rows, int cw, int ch, bool flip) {
	const int limit_x = cols * cw, limit_y = rows * ch;
	int x = g.x(), y = g.y();
	if (flip) {
		if (x + g.width() > limit_x && x - g.width() >= 0) x -= g.width();
		if (y + g.height() > limit_y && y - g.height() >= 0) y -= g.height();
	}
	x = qBound(0, x, qMax(0, limit_x - g.width()));
	y = qBound(0, y, qMax(0, limit_y - g.height()));
	return QPoint((x / cw) * cw, (y / ch) * ch);          // snap the result to the grid
}

// A COMPLETER'S LIST, sized and placed for a desktop and re-fitted to the
// grid. QCompleter::complete() computes the popup's geometry itself, on
// every keystroke, with two pixel constants in it:
//
//     h   = sizeHintForRow(0) * rows + 3 + 3      a 3-pixel frame each side
//     pos = widget->mapToGlobal(0, height - 2)    overlapping the field
//
// Here a frame is a whole cell on each side, so a one-match list came out
// 25 pixels tall -- one row of content and two rows of frame in it -- and
// its viewport had no height left; and y = height - 2 lies inside the
// field's last row, which placed_at()'s snap rounds DOWN, onto the field.
// Measured with situ's editor (an editable combo, PopupCompletion,
// MatchContains), and again here: the list was on the router's stack,
// visible, took Down and Return, and the frame drew the combo and no list.
//
// Recognised by Qt's own marker, the one InputRouter::input_popups() reads:
// QCompleter::setPopup() points the list's focus proxy at the widget being
// edited, which is outside the list. Returns the corrected rectangle in
// Qt's coordinates, or an invalid one when `pop` is not such a list or
// there is nothing to correct.
//
// ANCHORED TO THE FIELD, NOT TO WHERE THE LIST LAST WAS, wherever the field
// says where it is. QLineEdit and QComboBox complete without a rectangle,
// so their list belongs under the field, and that is recomputed on every
// frame from the field itself. The first version took Qt's y as the
// anchor on the frames Qt had just placed the list, and it went stale two
// ways: a window re-laid-out while the list is open -- a terminal resized,
// or situ's --snapshot, which resizes after the keys -- moved the field
// and not the list, and a second Compositor (snapshot_of_screen() makes
// its own) read the first one's terminal position as Qt's. Measured with
// situ's editor at 90x12: the list's top border on the row BELOW the one
// under the field.
//
// Any other proxy -- a text editor calling complete(rect) at its caret --
// can only be placed from Qt's y, so it is fitted when `qt_placed` says
// Qt has just set it, and left alone otherwise.
//
// `screen_dy` maps Qt's y into the terminal's, and `limit_y` is the
// terminal's height in pixels: the list goes below the field when it fits
// there, above when there is more room above, and is cut to whole rows of
// the larger side otherwise -- it scrolls, which a QListView already does.
QRect completer_fit(QWidget *pop, bool qt_placed, int screen_dy, int limit_y,
                    int ch) {
	auto *view = qobject_cast<QAbstractItemView *>(pop);
	QWidget *field = pop->focusProxy();
	// A COMBO BOX'S OWN DROP-DOWN, where Qt hangs it below the field rather
	// than over the current item -- an editable combo, in the base style.
	// QComboBox::showPopup() has the same two faults as complete(): it puts
	// the list's top at the field's bottom PIXEL, which in a delegate
	// editor 18 pixels tall is inside the field's own row, so the snap laid
	// the list over the field; and it sizes the container for a frame of
	// PM_DefaultFrameWidth on every side, which is a cell across and half a
	// row down, so the last item sat on the bottom border. Measured with a
	// table cell's editable combo and three items: the list on the field's
	// row, `broadcast` drawn on the bottom border. The container is not the
	// view -- the view is inside it -- and the field is its parent.
	auto *owner = view ? nullptr : qobject_cast<QComboBox *>(pop->parentWidget());
	bool drop_down = false;
	if (owner && owner->view() && owner->view()->window() == pop) {
		QStyleOptionComboBox opt;
		opt.initFrom(owner);
		opt.editable = owner->isEditable();
		drop_down = !owner->style()->styleHint(QStyle::SH_ComboBox_Popup,
		                                       &opt, owner);
	}
	if (drop_down) { view = owner->view(); field = owner; }
	if (!view || !field || pop->isAncestorOf(field) || !view->model())
		return QRect();
	const int count = view->model()->rowCount(view->rootIndex());
	if (count <= 0) return QRect();
	// The completer's own cap, where it can be found. A QCompleter is not
	// reachable from its popup, so ask the two widgets that carry one;
	// anything else gets Qt's default of seven.
	int most = 7;
	QCompleter *c = nullptr;
	if (auto *e = qobject_cast<QLineEdit *>(field)) c = e->completer();
	else if (auto *b = qobject_cast<QComboBox *>(field)) c = b->completer();
	const bool follows_field = c && c->popup() == pop;
	if (follows_field) most = qMax(1, c->maxVisibleItems());
	else if (drop_down) most = qMax(1, owner->maxVisibleItems());
	else if (!qt_placed) return QRect();
	const int row_h = qMax(ch, view->sizeHintForRow(0));

	// THE FRAME, ASKED OF THE VIEW rather than assumed to be a cell. A
	// viewport with height is the list less its frame; at Qt's 25 pixels
	// the viewport is clamped to nothing and the difference says nothing,
	// so grow it first -- once, since a list this has fitted has a
	// viewport, which matters now that the fit runs on every frame.
	//
	// A drop-down's frame is the container's, measured while Qt sized it
	// unlaid-out and kept: ten pixels each way, so its view begins ten
	// pixels down. Sizing for a whole row each way is enough -- ten of
	// nineteen rounds onto the next row, so the items land under the top
	// border and the bottom border has a row of its own.
	//
	// The inset itself is made a whole row, or one item more than there is
	// room for lies half under the bottom border, and Qt 5 draws it there.
	if (drop_down && pop->layout()) {
		const QMargins had = pop->contentsMargins();
		const QMargins inset(0, qMax(0, ch - had.top()), 0, qMax(0, ch - had.bottom()));
		if (pop->layout()->contentsMargins() != inset)
			pop->layout()->setContentsMargins(inset);
	}
	if (!drop_down && view->viewport()->height() <= 0)
		pop->resize(pop->width(), row_h * qMin(most, count) + 4 * ch);
	const int frame = drop_down
	    ? 2 * ch + view->height() - view->viewport()->height()
	    : pop->height() - view->viewport()->height();

	// The field's edges are taken to the NEAREST row boundary, the rows the
	// field is drawn on. A delegate editor is the row's height less the
	// grid line -- 18 pixels in a 19-pixel cell, measured with situ's table
	// -- so its bottom edge lies inside its own row, and placed_at() would
	// snap the list back onto it. Rounding OUTWARD fixed that and was wrong
	// the other way: situ's field ends a pixel into the row below it (Qt
	// put the list at y=94, the field's bottom less two), and outward put
	// the list's border a row lower than tmux drew it, with the row under
	// the field left showing between them.
	const QPoint top_left = field->mapToGlobal(QPoint(0, 0));
	int x = pop->x(), below, above;
	if (follows_field || drop_down) {
		x = top_left.x();
		below = (top_left.y() + field->height() + ch / 2) / ch * ch;
		above = (top_left.y() + ch / 2) / ch * ch;
	} else {
		// complete(rect): Qt's y is the rectangle's bottom edge, inside the
		// row it points into, so the list goes from the next row boundary.
		below = (pop->y() + ch - 1) / ch * ch;
		above = below - ch;
	}
	const int room_below = limit_y - (below + screen_dy);
	const int room_above = above + screen_dy;
	int rows = qMin(most, count);
	int y = below;
	if (row_h * rows + frame > room_below && room_above > room_below) {
		rows = qMin(rows, qMax(1, (room_above - frame) / row_h));
		y = above - (row_h * rows + frame);
	} else {
		rows = qMin(rows, qMax(1, (room_below - frame) / row_h));
	}
	return QRect(x, y, pop->width(), row_h * rows + frame);
}

// The widget whose coordinates a caret rectangle is in. A QTextEdit, a
// QPlainTextEdit and any other scroll area that draws text, QScintilla's
// editor for one, answer ImCursorRectangle in their VIEWPORT's, which their
// own documentation does not say, so mapping it from the editor left out its
// frame: in every framed one the terminal's cursor stood a column left of
// the insertion point and a row above it, and on the border at the start of
// the document. An unframed one was right, the two being the same place.
const QWidget *caret_space(const QWidget *w) {
	const auto *const area = qobject_cast<const QAbstractScrollArea *>(w);
	return area && area->viewport() ? area->viewport() : w;
}

// An editor whose text is not Qt's: QScintilla's.
static bool draws_own_text(const QWidget *w) {
	return qobject_cast<const QAbstractScrollArea *>(w)
	    && w->testAttribute(Qt::WA_InputMethodEnabled)
	    && !qobject_cast<const QTextEdit *>(w)
	    && !qobject_cast<const QPlainTextEdit *>(w)
	    && !qobject_cast<const QAbstractItemView *>(w)
	    && !qobject_cast<const QGraphicsView *>(w);
}

// Where a widget says its caret is, and nothing from one that has not said.
// QWidget answers for a class that never took the question up, with a line down
// its own middle: beerssh's terminal accepts an input method and says no more,
// and the cursor stood in the middle of the window, away from the prompt.
QVariant caret_said(const QWidget *w) {
	const QVariant v = w->inputMethodQuery(Qt::ImCursorRectangle);
	return v.toRect() == QRect(w->width() / 2, 0, 1, w->height()) ? QVariant() : v;
}

// The text between the caret and the last place Qt and the grid agree about
// where they are: the start of the line as it is WRAPPED, or the last tab on
// it, whose stop Qt places from the line's start. Counting from the start of
// the paragraph put a caret on a second wrapped line of wide text where the
// first one's width would have had it, and counted a tab as one cell.
QString text_before_caret(const QWidget *w) {
	QString before;
	const auto *rich = qobject_cast<const QTextEdit *>(w);
	const auto *plain = qobject_cast<const QPlainTextEdit *>(w);
	if (rich || plain) {
		const QTextCursor caret = rich ? rich->textCursor() : plain->textCursor();
		const QTextBlock block = caret.block();
		const int at = caret.positionInBlock();
		const QTextLine line = block.layout()
		    ? block.layout()->lineForTextPosition(at) : QTextLine();
		const int from = line.isValid() ? line.textStart() : 0;
		before = block.text().mid(from, at - from);
	} else {
		const QVariant at = w->inputMethodQuery(Qt::ImCursorPosition);
		const QVariant around = w->inputMethodQuery(Qt::ImSurroundingText);
		if (!at.isValid() || !around.isValid()) return QString();
		before = around.toString().left(qMax(0, at.toInt()));
	}
	return before.mid(before.lastIndexOf(QLatin1Char('\t')) + 1);
}

// Puts a window's CONTENTS at `at`, for Qt as well as for us. move() does not:
// it places a frame, which a desktop draws and no terminal does, and once a
// window has WA_DontShowOnScreen Qt records the new place and leaves the
// platform's window where it was. geometry() then says one thing and
// mapFromGlobal() another, which is what a click and a popup go by. A program
// that calls restoreGeometry() and shows its window before exec() had every
// click land a row below the pointer: raidcfgd, 8.798.
static void place_window(QWidget *w, const QPoint &at) {
	if (QWindow *const on = w->windowHandle()) {
		if (!(on->flags() & Qt::FramelessWindowHint))
			on->setFlags(on->flags() | Qt::FramelessWindowHint);
		if (on->position() != at || on->size() != w->size())
			on->setGeometry(QRect(at, w->size()));
	}
	if (w->geometry().topLeft() != at)
		w->setGeometry(QRect(at, w->size()));
}

// A MESSAGE BOX IS WRAPPED TO THE TERMINAL, where any other dialog too wide
// for it is scrolled with the focus. Qt sizes one from the SCREEN, whose
// width here is a fiction, so on forty columns a question was laid out fifty
// cells wide: words off the end of each line, the third button out of sight,
// and nothing a key could do about the words, since a label takes no focus.
// Its text wraps at any width, which a form does not.
//
// Refitted when the terminal's width changes, and given back to Qt first, so
// that a box opened in a narrow window widens with it. Qt sizes the box
// again on a LayoutRequest -- setText() while it is up posts one -- and the
// next frame finds it wide and fits it again.
void fit_message_box(QWidget *w, int room, int ch) {
	auto *box = qobject_cast<QMessageBox *>(w);
	if (!box || !box->layout()) return;
	const char *const fitted = "_qtty_fitted";
	const QVariant was = box->property(fitted);
	if (was.isValid() && was.toInt() != room) {
		box->setProperty(fitted, QVariant());
		QEvent again(QEvent::LayoutRequest);
		QApplication::sendEvent(box, &again);
	}
	if (box->width() <= room) return;
	if (auto *text = box->findChild<QLabel *>(QStringLiteral("qt_msgbox_label")))
		text->setWordWrap(true);
	QLayout *all = box->layout();
	all->activate();
	// Never narrower than its buttons, which do not wrap: past that the box
	// is an ordinary dialog too wide for the terminal, and scrolls.
	const int width = qMax(room, all->totalMinimumSize().width());
	if (width >= box->width()) return;
	const int height = all->hasHeightForWidth()
	    ? all->totalHeightForWidth(width) : all->totalMinimumSize().height();
	box->setFixedSize(width, (height + ch - 1) / ch * ch);
	box->setProperty(fitted, room);
}

// A WINDOW IS NO LARGER THAN THE TERMINAL where its content can be smaller. A
// window manager would keep it on the screen, and the screen a program asks
// about here is one nothing exceeds. So resize(900, 700), a geometry remembered
// from a desktop and six tenths of availableGeometry() each gave a dialog laid
// out past the edges, with OK and Cancel off the bottom right.
//
// `fill` is for a window that has the terminal to itself, which has all of it
// however small it asked to be, as the first one always had: the main window
// opened by a login, or one the program resizes while it runs.
//
// A program that sets the same size again within a second, from its own
// resizeEvent() as it may be, would otherwise have it out with this once a
// frame for ever; it is let have its way, and the policy below scrolls it.
struct Fitted {
	QSize room, least;            // what it was fitted to, and its minimum then
	QSize asked;                  // the program's own size, had again with room
	QSize before, after;
	QElapsedTimer since;
};
QHash<const QWidget *, Fitted> g_fitted;

Fitted &fitted(QWidget *w) {
	if (!g_fitted.contains(w))
		QObject::connect(w, &QObject::destroyed, qApp,
		                 [w] { g_fitted.remove(w); });
	return g_fitted[w];
}

// How far widgets placed by hand reach, which no resize moves: a form drawn in
// Designer and given no layout. Only what was inside the window at the size the
// program gave it, a panel parked outside to slide in being no reason to grow.
QSize placed_by_hand(const QWidget *w, const QSize &asked) {
	const auto *main = qobject_cast<const QMainWindow *>(w);
	const QWidget *const in = main ? main->centralWidget() : w;
	if (!in || in->layout()) return QSize();
	const QPoint at = in == w ? QPoint() : in->mapTo(w, QPoint());
	QRect all;
	for (QObject *o : in->children()) {
		const auto *const child = qobject_cast<const QWidget *>(o);
		if (!child || child->isWindow() || child->isHidden()) continue;
		const QRect r = child->geometry().translated(at);
		if (QRect(QPoint(), asked).contains(r)) all |= r;
	}
	return all.isEmpty() ? QSize() : QSize(all.right() + 1, all.bottom() + 1);
}

void fit_window(QWidget *w, const QSize &room, bool fill) {
	if (qobject_cast<QMessageBox *>(w)) return;             // fit_message_box()
	Fitted &now = fitted(w);
	const QSize was = w->size();
	const bool same = now.room == room && now.least == w->minimumSize();
	if (same && was == now.after) return;
	if (same && was == now.before && now.since.elapsed() < 1000) {
		qCDebug(lc_frame, "window \"%s\" (%s) set itself to %dx%d px again after"
		        " it was fitted to %dx%d, and keeps that",
		        qPrintable(w->windowTitle()), w->metaObject()->className(),
		        was.width(), was.height(), now.after.width(), now.after.height());
		now.after = was;
		return;
	}
	// The terminal's own size is what InputRouter::on_resize() gives every
	// window, and nothing the program asked for.
	const bool given = was.width() == room.width()
	    && qAbs(was.height() - room.height()) <= GridMetrics::ch();
	if (!now.asked.isValid() || (now.after.isValid() && was != now.after && !given))
		now.asked = was;
	const QSize asked = now.asked;
	const QSize want = fill ? room : asked.boundedTo(room);
	if (want != was) w->resize(want);                 // not below its minimum
	const QSize floor = want.expandedTo(placed_by_hand(w, asked));
	if (floor != want) w->resize(floor);
	// Looked up again: a resizeEvent() is the program's, and may have opened
	// or deleted a window.
	Fitted &then = fitted(w);
	then.room = room;
	then.least = w->minimumSize();
	then.before = was;
	then.after = w->size();
	then.since.start();
	if (then.after != was)
		qCDebug(lc_frame, "window \"%s\" (%s) is %dx%d px instead of %dx%d, the"
		        " terminal having %dx%d for it",
		        qPrintable(w->windowTitle()), w->metaObject()->className(),
		        then.after.width(), then.after.height(), was.width(),
		        was.height(), room.width(), room.height());
}

// Whether a window has the terminal to itself: one of the program's own, or
// anything it made as large as the screen. A dialog or a palette that is not
// modal keeps the size it opened with.
bool fills_terminal(const QWidget *w) {
	return w->windowType() == Qt::Window
	    || (w->windowState() & (Qt::WindowMaximized | Qt::WindowFullScreen));
}

// Where a dialog goes when nobody has said. Centred in the terminal and
// snapped to the grid, never negative -- a dialog bigger than the terminal
// starts at the origin and section 7's scrolling takes over from there.
//
// This exists because Qt's answer is computed against a screen that does not
// exist. QDialog places an unparented dialog by centring it on the primary
// screen, and the offscreen plugin reports 800x800 whatever the terminal is,
// so `QMessageBox::information(nullptr, ...)` -- as ordinary an idiom as
// there is -- came out jammed into the bottom-right corner. Measured: at
// 80x24 Qt asked for +326+325 and the clamp gave +320+304; at 40x12 it asked
// for the same and the clamp gave +192+112, which is flush against both far
// edges. A dialog WITH a parent is already right, Qt centring it over the
// parent, where that parent is inside the terminal: over_nothing_shown().
QPoint centred_in(const QSize &size, int cols, int rows, int cw, int ch) {
	const int x = (cols * cw - size.width()) / 2;
	const int y = (rows * ch - size.height()) / 2;
	return QPoint(qMax(0, (x / cw) * cw), qMax(0, (y / ch) * ch));
}

// A DIALOG QT PUT OVER A WINDOW THAT IS NOWHERE ON THE TERMINAL, or over none.
// The offscreen platform's screen is ten thousand pixels wide, and a window of
// the program's own waits its turn on the strip in the middle of that: a file
// manager's "Cannot copy", asked over its "Copy Files", came up in the far
// corner, where it was three times not seen.
static bool over_nothing_shown(const QWidget *w, int width, int height) {
	const QWidget *const parent = w->parentWidget();
	return !parent
	    || !QRect(0, 0, width, height).intersects(parent->window()->geometry());
}

// The rectangle a layer has to keep inside the terminal, in the layer's own
// coordinates, or nothing if it is not pointing at anything.
//
// A QMenu never calls setFocus() on anything: it tracks its current item in
// QMenu::activeAction() and draws the highlight itself, so layer->focusWidget()
// is null for every menu ever opened. Following the focus alone therefore left
// a menu taller than the terminal frozen on its first screenful while Down
// walked invisibly past the fold -- measured with a 30-item menu 608 px tall in
// a 190 px terminal: after twenty Down presses the active item was "Item 19"
// and the frame was byte-identical to the one before. Qt does not intervene,
// because the offscreen QScreen is 800x800 and nothing tells it what the
// terminal's size is.
std::optional<QRect> follow_rect(QWidget *layer) {
	if (auto *menu = qobject_cast<QMenu *>(layer)) {
		if (QAction *a = menu->activeAction()) {
			const QRect r = menu->actionGeometry(a);
			if (!r.isNull()) return r;
		}
		return std::nullopt;
	}
	if (QWidget *fw = layer->focusWidget()) {
		// A TEXT widget is followed by its CARET, not by its rectangle.
		// Measured: a line edit sixty cells wide in a twenty-cell view
		// scrolls to the widget's RIGHT edge under the rectangle rule --
		// the "else if right > ..." below can do nothing else when the
		// widget is wider than the view -- which puts the caret, at the
		// left, outside it. The compositor then places no cursor at all,
		// measured as present at (1,1) in a sixty-cell view and absent in
		// the twenty. **The user types with nothing on screen saying
		// where**, in the one case the small-terminal design is for.
		//
		// The caret is what a person needs kept in view, and it is the
		// same rect the cursor placement already asks Qt for. Mapped from
		// the focus widget rather than from the inner editor that may own
		// it: that distinction is worth a cell when PLACING a cursor and
		// is not worth one when deciding what to scroll into view.
		//
		// AND ONLY FOR A WIDGET THAT ACTUALLY EDITS TEXT, which
		// `v.isValid()` does not say. Measured 2026-10-22: a QWidget
		// answers ImCursorRectangle with a one-pixel rect at its own
		// MIDDLE whether it edits anything or not --
		//
		//     QLineEdit    WA_InputMethodEnabled 1, rect valid 1
		//     QLabel       WA_InputMethodEnabled 0, rect valid 1
		//     QPushButton  WA_InputMethodEnabled 0, rect valid 1
		//     QListWidget  WA_InputMethodEnabled 0, rect valid 1
		//
		// -- so this branch took every focus widget and scrolled a
		// one-cell rect into view instead of the widget. On a window
		// 41 cells wide in a 20-cell terminal, tabbing to a button at
		// cells 30..40 scrolled to 16 and showed `<Right` with six of
		// its eleven cells off the screen. A focused control only
		// partly visible is the one thing this whole function exists
		// to prevent, and it fitted.
		//
		// WA_InputMethodEnabled, with the item-view exclusion, is the
		// predicate this tree already uses twice for the same question
		// -- cursor placement below and readline_edit() in the router --
		// because an item view over an editable model carries the
		// attribute while a caret is not what a user moves in it. One
		// spelling of one rule; the comment above says why a caret
		// rather than a rectangle, and this says which widgets have one.
		const QVariant v = fw->testAttribute(Qt::WA_InputMethodEnabled)
		                   && !qobject_cast<QAbstractItemView *>(fw)
		                   ? caret_said(fw)
		                   : QVariant();
		if (v.isValid()) {
			const QRect caret = v.toRect();
			if (caret.isValid())
				return QRect(caret_space(fw)->mapTo(layer, caret.topLeft()),
				             caret.size());
		}
		return QRect(fw->mapTo(layer, QPoint()), fw->size());
	}
	return std::nullopt;
}

} // namespace

// The routers that want telling when the drawn window moves.
//
// A Compositor constructed with a router IS the statement "this router serves
// the windows I draw", so the pairing comes from there rather than from
// InputRouter reading a global. A stack, pushed and popped with the
// compositor, for the same reason ~Compositor() clears the tab strip: a
// compositor's facts must not outlive it, and a suite builds many.
static QVector<InputRouter *> g_switch_routers;

Compositor::Compositor(QWidget *window, InputRouter *router)
    : win_(window), router_(router)
{
	if (router_) g_switch_routers.append(router_);
}


void Compositor::apply_priority(int cols, int rows) {
	// NO WINDOW, NO LAYER TO APPLY IT TO. The overload below asks the layer
	// for minimumSizeHint() before anything else, so this is a dereference
	// and not a lookup. See win_ in runtime.h.
	if (!win_) return;
	apply_priority(win_, root_, cols, rows);
}

// Hide the widgets the application marked Priority::Optional when the layer's
// layout minimum does not fit the terminal, and show them again when it does.
//
// Re-evaluated from scratch and not adjusted, so a terminal that grows brings
// the content back with no separate path to get wrong. But only when something
// it rests on has changed: showing and hiding a widget is an update, which is a
// frame, so doing it at every one drew them without end.
void Compositor::apply_priority(QWidget *layer, Layer &state, int cols, int rows) {
	const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
	const QSize term(cols * cw, rows * ch);
	const auto fits = [&] {
		const QSize m = layer->minimumSizeHint();
		return m.width() <= term.width() && m.height() <= term.height();
	};

	const auto what_it_rests_on = [&] {
		Layer::Asked now{term, layer->minimumSizeHint(), layer->focusWidget(), {}};
		for (const QPointer<QWidget> &w : std::as_const(state.dropped))
			now.without.append(w ? w->minimumSizeHint().expandedTo(w->minimumSize())
			                     : QSize());
		return now;
	};
	if (state.asked && *state.asked == what_it_rests_on()) return;

	// Put back first, then measure: a screen that fits ONLY because something
	// is hidden must not stay hidden for ever. Showing what this pass hid and
	// re-asking is the whole of the hysteresis, and it is why `state.dropped`
	// holds what we hid rather than what is hidden.
	bool changed = false;
	for (const QPointer<QWidget> &w : std::as_const(state.dropped)) {
		if (w) { w->show(); changed = true; }
	}
	state.dropped.clear();
	if (changed && layer->layout()) layer->layout()->activate();

	if (!fits()) {
		// The focused widget is never dropped, nor is any ancestor of it.
		// Hiding the widget that owns input moves focus somewhere the
		// application did not choose, and on a terminal there is no pointer to
		// put it back with.
		const QWidget *const focus = layer->focusWidget();
		const auto owns_focus = [&](const QWidget *w) {
			for (const QWidget *f = focus; f; f = f->parentWidget())
				if (f == w) return true;
			return false;
		};

		const auto all = layer->findChildren<QWidget *>();
		for (QWidget *w : all) {
			// findChildren() is recursive over the QObject TREE, not over this
			// window, so a dialog parented to the layer arrives in the list
			// along with everything inside it. Hiding content in another
			// top-level cannot make THIS one fit -- fits() asks this layer for
			// its own minimum -- so the drop was pure damage. Measured
			// 2026-09-02: a widget inside a child dialog went dark while the
			// root's minimum stayed at 95 px against a 57 px terminal.
			if (w->window() != layer->window()) continue;
			if (priority_of(w) != Priority::Optional) continue;
			if (!w->isVisible() || owns_focus(w)) continue;
			w->hide();
			state.dropped.append(w);
			changed = true;
			if (layer->layout()) layer->layout()->activate();
			if (fits()) break;                 // enough is enough: stop dropping
		}
	}

	// Dropping lowers the layout minimum, which is the whole point of it --
	// but the resize that provoked the drop was REFUSED before anything was
	// hidden, and nothing re-issues it. InputRouter::on_resize() resizes the
	// window and returns; the drop happens later, inside compose(). Measured
	// 2026-09-02 at a 20x3 terminal: the window stayed 200x133 px with two
	// optional widgets of six still up, against a minimum that had come down
	// to 57 and would have fitted -- and one row of the three carried
	// anything. At 20x1 the frame came out blank. So ask again, now that the
	// minimum has moved.
	//
	// Clamped to the terminal rather than set to it: a dialog smaller than the
	// screen must not be inflated to fill it, and a layer only ever needs to
	// come DOWN here, since a terminal that grows arrives through on_resize().
	//
	// Asked for whenever the pass changed something, not only when the layer
	// now fits, and that is deliberate. on_resize() does not test fits()
	// either -- it asks, and a layout that cannot go that small refuses the
	// last few pixels and keeps the rest. The one-row terminal is the case
	// that separates the two: nothing can make a 19-pixel screen hold a
	// 19-pixel label inside nine-pixel margins, so a fits() test would decline
	// to ask at all and leave a 133-pixel window on a 19-pixel screen, which
	// is the blank frame measured 2026-09-02. Asking gets 37 px -- still too
	// tall, and the row it does show now carries the label.
	const QSize want(qMin(layer->width(), term.width()),
	                 qMin(layer->height(), term.height()));
	if (changed && want != layer->size()) {
		layer->resize(want);
		if (layer->layout()) layer->layout()->activate();
	}
	state.asked = what_it_rests_on();
}

// design.md section 7's second half, for one layer. Follow the focus rather
// than binding a key: arrow keys belong to the focused widget and a chord
// would have to be learned, but Tab already walks the form -- so keeping the
// focused widget inside the terminal makes every widget reachable with the
// keys the application already answers. The offset is clamped to what actually
// overflows, so a layer that fits scrolls by nothing and this is invisible.
//
// What is followed is follow_rect()'s answer rather than focusWidget()
// directly, because a menu has no focus widget and its current item is the
// only thing a user moves in it.
//
// Nor is the focus a window merely opens with. Something has to have it, so a
// window nobody has touched gives it to its first tab stop, wherever that is:
// raidcfgd's is a check box in the far corner, and on eighty columns its list
// of drives opened with the names cut off the left. Qt's own scroll area is
// the precedent, following Tab and not the focus it starts with. A key is
// what says the focus is in use -- Space works the check box without moving
// anything -- and so does focus anywhere else, which somebody put there. A
// field is followed at once, its caret being where the typing will go.
bool Compositor::focus_is_in_use(QWidget *layer, Layer &state) const {
	if (state.following || !router_) return true;
	if (!state.keys_at_first) state.keys_at_first = router_->keys_seen();
	const QWidget *const fw = layer->focusWidget();
	if (*state.keys_at_first == router_->keys_seen() && fw
	    && !fw->testAttribute(Qt::WA_InputMethodEnabled)) {
		const QVector<QWidget *> stops = keyboard_reachable(layer);
		if (!stops.isEmpty() && stops.first() == fw) return false;
	}
	return state.following = true;
}

void Compositor::follow_focus(QWidget *layer, Layer &state, int cols, int rows) {
	const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
	const int max_x = qMax(0, (layer->width() + cw - 1) / cw - cols);
	const int max_y = qMax(0, (layer->height() + ch - 1) / ch - rows);
	if (const std::optional<QRect> r = follow_rect(layer)) {
		const QPoint at = r->topLeft();
		const int left = at.x() / cw, top = at.y() / ch;
		const int right = (at.x() + r->width() - 1) / cw;
		const int bottom = (at.y() + r->height() - 1) / ch;
		// A rect WIDER than the view shows its LEFT edge, and one taller
		// its top. Without this the second branch is the only one that
		// can fire and it scrolls to the far edge -- measured on a menu
		// thirty cells wide in a twenty-cell terminal, which drew its
		// shortcut column and nothing else: Ctrl+Z, Ctrl+Y, Ctrl+X, with
		// every item NAME off the left of the screen. A person navigates
		// it blind.
		//
		// Left and top because that is where meaning starts: a label, a
		// menu item and a line of text all begin there. The caret of a
		// focused text field is followed separately by follow_rect(), so
		// this rule does not fight it.
		const bool wider = right - left + 1 > cols;
		const bool taller = bottom - top + 1 > rows;
		if (wider)                                     state.scroll.setX(left);
		else if (left < state.scroll.x())              state.scroll.setX(left);
		else if (right > state.scroll.x() + cols - 1)  state.scroll.setX(right - cols + 1);
		if (taller)                                    state.scroll.setY(top);
		else if (top < state.scroll.y())               state.scroll.setY(top);
		else if (bottom > state.scroll.y() + rows - 1) state.scroll.setY(bottom - rows + 1);
	}
	state.scroll.setX(qBound(0, state.scroll.x(), max_x));
	state.scroll.setY(qBound(0, state.scroll.y(), max_y));
}

// ------------------------------------------------- several windows, as tabs
//
// See qtty/windows.h for why a terminal arranges them this way at all. What
// lives here is the part compose() needs: which windows there are, which one
// is showing, and the strip that says so.
namespace {

QPointer<QWidget> g_current;
QVector<QPointer<QWidget>> g_tabs;
// Where the current window sat in the strip when it was last drawn. Kept so
// that a window CLOSING sends the user to its neighbour rather than to the
// far end: see choose_current_window().
int g_current_index = 0;
// Where each tab's name sits, so a press can be turned back into a window.
// Rebuilt every frame, because a window can be opened or closed between two.
QVector<QPair<int, int>> g_tab_spans;      // first column, last column

// The box a terminal draws around a dialog, which a desktop's window manager
// draws and this platform has nobody to draw. Measured without it: a QDialog
// titled "Preferences" over a window of labelled rows composed to
//
//     | window row 1  Theme:   |
//     | window row 2  [ ] Dark |
//
// -- nothing corrupted, since the dialog's widgets erase what they cover, and
// no way for a person to tell which columns are the dialog. `setWindowTitle()`
// was written nowhere at all: window_name() below serves the F6 strip, and a
// modal is not in it.
//
// NOT draw_box() from grid_style.cpp, and the difference is the reason rather
// than an oversight: that one writes glyphs and keeps whatever background it
// finds, which is right for a frame drawn INSIDE a widget's own cleared area
// and wrong here, where every cell of the ring still holds the window behind.
// This clears the ring first and carries a title.
//
// ONLY WHEN IT FITS, which is the holder's decision of 2026-09-17: the ring
// needs a row above and below and a column either side, and on a terminal
// that has not got them section 7 is already dropping content to make the
// dialog fit at all. A frame that pushed a field off the screen would be
// chrome winning over the thing it frames.
static void frame_layer(CellBuffer &out, const QRect &cells,
                        const QString &title) {
	const QRect ring = cells.adjusted(-1, -1, 1, 1);
	if (ring.left() < 0 || ring.top() < 0) return;
	if (ring.right() >= out.cols() || ring.bottom() >= out.rows()) return;
	if (ring.width() < 2 || ring.height() < 2) return;
	const auto put = [&out](int x, int y, const QString &g) {
		if (!out.writable(x, y)) return;
		// THE GLYPH FIRST AND THE RESET AFTER, which is the order the
		// wide-cell invariant needs: set_glyph() has to see the cell as
		// it stands to find a partner outside it, and resetting first
		// destroys exactly that. The ring carries no colour and no
		// attribute of whatever it covers, which is what the reset is
		// for.
		out.set_glyph(x, y, g);
		Cell &c = out.at(x, y);
		c.fg = Color();
		c.bg = Color();
		c.attrs = Attrs();
	};
	for (int x = ring.left() + 1; x < ring.right(); ++x) {
		put(x, ring.top(), QStringLiteral("─"));
		put(x, ring.bottom(), QStringLiteral("─"));
	}
	for (int y = ring.top() + 1; y < ring.bottom(); ++y) {
		put(ring.left(), y, QStringLiteral("│"));
		put(ring.right(), y, QStringLiteral("│"));
	}
	put(ring.left(), ring.top(), QStringLiteral("┌"));
	put(ring.right(), ring.top(), QStringLiteral("┐"));
	put(ring.left(), ring.bottom(), QStringLiteral("└"));
	put(ring.right(), ring.bottom(), QStringLiteral("┘"));
	// The title sits IN the top rule with a space either side, which is what
	// every terminal dialog does, and is dropped whole rather than elided
	// when the rule is too short to hold it: half a title in a border reads
	// as a drawing fault, where a plain rule reads as a plain rule.
	if (title.isEmpty()) return;
	const QString label = QStringLiteral(" ") + title + QStringLiteral(" ");
	const int room = ring.width() - 3;             // corners, and one rule
	// IN CELLS, which this compared in code units -- and the rule above is
	// the one it broke. Measured 2026-10-22 on a dialog with a six-character
	// CJK title, which is six units and TWELVE cells: at fourteen, sixteen,
	// seventeen and eighteen columns the test let it through, the title ran
	// past the rule, and the ring's closing corner was overwritten by it. An
	// ASCII title of the same CELL width was dropped at those widths, which
	// is what this function says it does. From nineteen columns on, where
	// the title genuinely fits, both agree.
	//
	// The write below has always been per cluster, so nothing illegal
	// reached a cell: put() clips, so the overflow was silent and what the
	// user saw was a frame with a corner missing.
	if (text_cells(label) > room) return;
	int x = ring.left() + 2;
	for (const VisualCluster &v : visual_clusters(label, Qt::LayoutDirectionAuto)) {
		put(x, ring.top(), v.text);
		x += cluster_width(v.text);
	}
}

QString window_name(const QWidget *w, int index)
{
	const QString title = displayed_title(w);
	if (!title.isEmpty()) return title;
	// A window with no title still needs something to click. Its class is
	// more use than a number on its own, and an application that cares sets
	// a title -- which is the same thing a desktop would show.
	return QStringLiteral("%1 %2").arg(QString::fromLatin1(
	    w->metaObject()->className())).arg(index + 1);
}

// The order windows were first SEEN in, which is the order the strip shows
// them in. QApplication::topLevelWidgets() is not that: its order is Qt's
// own bookkeeping and is not promised to be stable. Measured, three windows
// created first, second, third across five runs of one program: four gave
// `[first, second, third]` and one gave `[first, third, second]`.
//
// A tab strip that reorders itself between frames is bad on its own -- the
// user's second tab becomes their third while they are looking at it -- and
// it also makes anything derived from the order unstable, which is how it
// was found: the neighbour rule below picked a different survivor run to
// run, and a focus check three hundred lines away in the suite failed one
// run in three.
//
// Entries are never reordered once made, and dead ones are dropped rather
// than reused, so a window that closes does not shuffle the rest.
QVector<QPointer<QWidget>> g_seen;

static void remember(QWidget *w)
{
	for (const QPointer<QWidget> &p : std::as_const(g_seen))
		if (p.data() == w) return;
	g_seen.append(w);
}

QVector<QWidget *> collect_window_tabs(QWidget *root)
{
	QVector<QWidget *> out;
	// The root only while it can be SEEN. It used to go in unconditionally,
	// so an application that hides its main window kept a tab for it -- and
	// the pick below, which takes the first tab when the current window has
	// gone, chose a window the terminal cannot draw. Measured: close the
	// window you are in with the main one hidden, and the strip says
	// "[primary]" over a frame that does not hold it.
	if (root && is_compositable(root)) out.append(root);
	// Everything else in the order it was first seen. The sweep over Qt's
	// list is still what finds a new window; what it decides is membership,
	// not position.
	for (QWidget *w : QApplication::topLevelWidgets()) {
		if (w != root && strip_member(w)) remember(w);
	}
	for (int i = 0; i < g_seen.size();) {
		QWidget *const w = g_seen.at(i).data();
		if (!w) {                       // gone for good: drop the slot
			g_seen.remove(i);
			continue;
		}
		++i;
		if (w != root && strip_member(w)) out.append(w);
	}
	return out;
}

// The windows the last frame had, the one raise() named since, and whether
// set_current_window() has been called since: that is an answer, not a guess.
QVector<QPointer<QWidget>> g_had;
QPointer<QWidget> g_raised;
bool g_chosen = false;

// A WINDOW THAT OPENS COMES TO THE FRONT, as a window manager brings it and
// as a new tab arrives in everything else that has them. One view is all a
// terminal shows, so a window left behind was a name in the strip and nothing
// else: raidcfgd's Settings button seemed to do nothing, and the Escape that
// would have closed the settings closed the main window instead. raise() is
// the same request for a window already open, which is how a program opens
// its settings the second time.
//
// Not the windows a program starts with, which have no order but the one
// exec() was given. Not a palette or a splash screen, which go with the
// window somebody is working in, nor one that says WA_ShowWithoutActivating.
// And not while a menu or a modal has the input, which would pull the view
// from under it: the window comes forward when that closes.
QWidget *asked_for(const QVector<QWidget *> &tabs, QWidget *root, bool held)
{
	if (held) return nullptr;
	const auto leads = [](QWidget *w) {
		return w->windowType() != Qt::Tool && w->windowType() != Qt::SplashScreen
		    && !w->testAttribute(Qt::WA_ShowWithoutActivating);
	};
	QWidget *pick = nullptr;
	// The first window may have been a login, hidden since.
	const bool begun = g_had.contains(root)
	    || (root && !root->isVisible() && g_current && g_had.contains(g_current));
	if (begun)
		for (QWidget *w : tabs)
			if (!g_had.contains(w) && leads(w)) pick = w;
	// Only one that was open already: Qt restacks a palette as it opens.
	if (g_raised && g_had.contains(g_raised) && tabs.contains(g_raised.data()))
		pick = g_raised.data();
	if (g_chosen) pick = nullptr;
	g_chosen = false;
	g_raised.clear();
	g_had.clear();
	for (QWidget *w : tabs) g_had.append(w);
	return pick;
}

QWidget *choose_current_window(const QVector<QWidget *> &tabs, QWidget *root,
                               bool held)
{
	if (QWidget *const asked = asked_for(tabs, root, held)) return asked;
	// A window that has gone takes the selection with it, back to the root
	// rather than to nothing: a frame with no current window would draw an
	// empty screen and give a user nowhere to click.
	if (g_current && tabs.contains(g_current.data())) return g_current.data();
	// RETURNED, not assigned. Assigning here made this the second way the
	// current window changes, and the only one that carried nothing with it:
	// a switch moves input, focus, the open menu and the terminal's title
	// (8.107, 8.108), and a window closing under the user went through none
	// of that. Measured -- close the window you are in and the title still
	// names it, nothing has focus, and the next keystroke goes nowhere.
	// compose() hands the answer to enter_window(), so both routes carry the
	// same things.
	// THE NEIGHBOUR, not the first. Landing at the far end of the strip is
	// what every tabbed thing a terminal user knows does NOT do -- a browser,
	// an editor, a multiplexer all select the tab beside the one that closed
	// -- and `tabs.first()` was an accident of writing the simplest thing
	// that was never a user's expectation. Measured before this: three
	// windows, switch to the third, close it, and the terminal showed the
	// FIRST.
	//
	// Anchored to WIDGETS rather than to a number. The first version kept the
	// departed window's index and clamped it into the new list, and a bare
	// index outlives the windows it described: carried across unrelated
	// windows in one process it picked by a number that meant nothing, and
	// the suite went intermittent -- 1369 checks on three runs and 1368 on
	// the fourth, a focus check failing because a different window had
	// become current. Walking the strip THIS list was drawn from, outwards
	// from where the current one sat, cannot do that: every candidate is a
	// window that still exists and is still on the strip.
	if (tabs.isEmpty()) return root;
	for (int step = 0; step < g_tabs.size(); ++step) {
		for (const int dir : {1, -1}) {
			const int at = g_current_index + dir * step;
			if (at < 0 || at >= g_tabs.size()) continue;
			QWidget *const candidate = g_tabs.at(at).data();
			if (candidate && tabs.contains(candidate)) return candidate;
		}
	}
	return tabs.first();
}

// How long to coalesce damage before sending a frame, when nobody has said.
//
// design.md section 5.4 has called this "configurable" since it was written
// and section 11 goes further -- "frame budget 16 ms local, 50 ms over ssh;
// FrameScheduler coalesces to whichever applies" -- while the number was a
// literal 16 inside one expression, reachable by nothing and adapting to
// nothing. Two claims in the design document that the code did not hold.
//
// QTTY_FRAME_MS first, in the shape and with the bounds QTTY_ESCAPE_MS and
// QTTY_PROBE_MS already use, because the person who needs a different number
// is on a link nobody here can measure. 0 is accepted and means "next time
// the event loop comes back"; the upper bound is a second, past which a
// program stops feeling like it is responding at all.
//
// Then the link. SSH_CONNECTION is what every tool uses for this and it is
// the only signal available: the client sets it in the session's
// environment, and there is nothing to ask the terminal. Its limits are
// real and are the reason the override comes first -- a tmux session
// started over ssh and later reattached locally keeps a stale value in the
// server's environment, and mosh sets neither variable, so the two errors
// are a local program pacing itself for a slow link and a slow link paced
// for a local one.
//
// Both errors are cheap, which is what makes the guess worth making at all.
// Nothing is incorrect either way: frames are coalesced more or less
// aggressively, and section 11's own numbers are the two answers. A wrong
// guess costs latency or bandwidth, never a wrong picture -- and the
// environment variable is in front of it for anyone the guess fails.
int default_frame_ms() {
	if (const char *env = ::getenv("QTTY_FRAME_MS")) {
		const int v = ::atoi(env);
		if (v >= 0 && v <= 1000) return v;
	}
	// Non-empty, not merely present: an exported-but-empty variable is a
	// shell artefact rather than a statement about the link.
	const char *const conn = ::getenv("SSH_CONNECTION");
	const char *const tty = ::getenv("SSH_TTY");
	if ((conn && *conn) || (tty && *tty)) return 50;   // section 11, remote
	return 16;                                         // section 11, local
}

} // namespace

QVector<QWidget *> window_tabs()
{
	QVector<QWidget *> out;
	for (const QPointer<QWidget> &w : std::as_const(g_tabs))
		if (w) out.append(w.data());
	return out.size() > 1 ? out : QVector<QWidget *>();
}

QWidget *current_window() { return g_current.data(); }

// Leaving a window dismisses whatever it had open. On a desktop Qt does this
// for you: a popup closes when its window deactivates. No window ever
// activates here (F4), so nothing fired -- and a menu opened in one window
// stayed drawn over the next one AND kept input, because a popup owns input
// above everything. Measured through qtty-replay: F6 with the File menu up
// drew the menu over the second window and `text zz` reached neither, the
// second window's field unchanged and the keystrokes going to a menu
// belonging to a window nobody could see.
//
// NOT QApplication::activePopupWidget(), which was tried first and is null
// here for the same reason activeWindow() is: a popup carrying
// WA_DontShowOnScreen has no platform window for Qt to register as active.
// The flags are what qtty itself goes by, and InputRouter::is_popup_layer()
// is the one predicate that decides it -- asking anything else would be a
// second opinion about which widgets are popups.
//
// A free function rather than something on the router, because the guide
// tells an application to bind next_window() itself, and a fix living in
// the F6 path would miss every application that took that advice.
static void dismiss_popups()
{
	// Bounded: closing a popup can open another in principle, and a loop
	// that trusts the stack to shrink is a loop that can fail to.
	for (int guard = 0; guard < 32; ++guard) {
		QWidget *found = nullptr;
		const auto tops = QApplication::topLevelWidgets();
		for (QWidget *w : tops)
			if (w->isVisible() && InputRouter::is_popup_layer(w)) {
				found = w;
				break;
			}
		if (!found) return;
		found->close();
	}
}

// Arriving in a window is this runtime's activation, and it has to do what
// activation does. A desktop Qt gives a window with no focus widget its first
// tab stop when it activates -- QApplicationPrivate::setActiveWindow calls
// focusNextPrevChild() -- and nothing activates here (F4), so a window opened
// after exec() had NO focus widget at all and keys went to whatever the
// previous window had focused. Measured through qtty-replay: `window`, F6,
// then `text zz`, and the zz appeared in the FIRST window's field, which the
// user could no longer see. Drawing followed the switch and input did not.
//
// keyboard_reachable() rather than a walk of nextInFocusChain() written here,
// because that function is what decides a tab stop for Tab itself: seeding
// focus somewhere Tab would not have gone is a second focus order.
// Becoming the current window: everything a switch carries EXCEPT closing
// what the old window had open.
//
// Split out because compose() reaches this too, when the window you were in
// has gone and a new one has to be picked -- and that is not the same event
// as a person switching. Measured: calling the full switch from compose()
// dismissed popups during composition, so the first frame after a menu
// opened closed it, and fifteen checks about menus and popup placement
// failed at once.
static void adopt_window(QWidget *w)
{
	if (!w) return;
	if (!w->focusWidget()) {
		const QVector<QWidget *> stops = keyboard_reachable(w);
		if (!stops.isEmpty()) stops.first()->setFocus(Qt::OtherFocusReason);
	}
	g_current = w;
	// Keys follow the picture. Without this the router kept the window it was
	// constructed with and a switch moved only what is drawn.
	if (!g_switch_routers.isEmpty()) g_switch_routers.last()->set_input_window(w);
	// And so does what the terminal calls itself, which is the window
	// manager's job on a desktop and nobody's here.
	TitleKeeper::follow(w);
	// Qtty::focusWidget() is what the application, the tests and the cursor
	// placement read, and it is set by the router after each key. A switch is
	// not a key, so nothing would have updated it and the accessor would name
	// a widget in the window we just left.
	set_focus_widget(w->focusWidget());
}

// A switch, as a person makes it: the window being left gives up whatever it
// had open first.
static void enter_window(QWidget *w)
{
	if (!w) return;
	g_chosen = true;
	// Closing a popup runs the application's own code, which may close or
	// delete the window being entered -- and adopt_window() dereferences it
	// on the next line. Same class as the router's key and mouse paths.
	QPointer<QWidget> alive(w);
	dismiss_popups();
	if (!alive) return;
	adopt_window(w);
}

void window_raised(QWidget *w) { g_raised = w; }

void window_asked(QWidget *w, const QSize &size) { fitted(w).asked = size; }

void set_current_window(QWidget *w)
{
	if (w) g_chosen = true;
	if (!w || w == g_current.data()) return;
	enter_window(w);
	request_frames();
}

void next_window()
{
	const QVector<QWidget *> t = window_tabs();
	const int i = t.indexOf(g_current.data());
	if (t.isEmpty()) return;
	enter_window(t.at((i < 0 ? 0 : i + 1) % t.size()));
}

void previous_window()
{
	const QVector<QWidget *> t = window_tabs();
	const int i = t.indexOf(g_current.data());
	if (t.isEmpty()) return;
	enter_window(t.at((i <= 0 ? t.size() : i) - 1));
}

// Said by setup()'s filter as each window opens. The windows a program opens
// before its first frame are otherwise all first seen in it, in whatever order
// Qt's list has: one, two, three came out as one, three, two.
void window_opened(QWidget *w)
{
	if (strip_member(w)) remember(w);
}

// The window a press in the strip selects, or null for a press anywhere
// else. The router asks before it does anything with the event, because a
// click on the strip belongs to no widget at all.
QWidget *window_tab_at(const QPoint &cell)
{
	if (cell.y() != 0 || g_tabs.size() < 2) return nullptr;
	for (int i = 0; i < g_tab_spans.size() && i < g_tabs.size(); ++i)
		if (cell.x() >= g_tab_spans[i].first && cell.x() <= g_tab_spans[i].second)
			return g_tabs[i].data();
	return nullptr;
}

// The strip itself, in row 0. Spelled like this style's own tab bar so the
// two do not look like different ideas: the current one in brackets, the
// rest plain, and a name elided rather than allowed to push the next one off
// the row.
static void draw_window_tabs(CellBuffer &out, const QVector<QWidget *> &tabs,
                             const QWidget *shown)
{
	g_tabs.clear();
	g_tab_spans.clear();
	// The row is the strip's, all of it. It used to be written only where a
	// tab label falls, which was invisible while the window below started at
	// row 1 -- and stopped being invisible the moment a scrolled window could
	// put its own border on row 0. What showed through was the window's frame
	// running out of the last tab to the right edge, which reads as part of
	// the strip and is not.
	// Through fill(), which carries the wide-cell guard at its ends: with a
	// clip in force this row does not reach both edges, and a two-column
	// cluster across the clip's boundary would lose half of itself.
	out.fill(QRect(0, 0, out.cols(), 1), Cell());
	// EVERY NAME SHORTENED ALIKE until all of them fit, and where they would
	// be stumps, as many as fit with the current one among them. Laid from the
	// left at full length, the windows past the edge were not there: eight in
	// eighty columns showed five, and the one somebody had just gone to with
	// F6 was none of them.
	QVector<QString> names;
	int longest = 0;
	for (int i = 0; i < tabs.size(); ++i) {
		names.append(window_name(tabs[i], i));
		longest = qMax(longest, text_cells(names.last()));
		g_tabs.append(tabs[i]);
		g_tab_spans.append({out.cols(), out.cols() - 1});
	}
	// Two cells for the brackets, and one at the end of the row so that the
	// last tab is not flush against the edge.
	const int row = out.cols() - 1;
	const auto wide = [&](int first, int last, int most) {
		int sum = 0;
		for (int i = first; i <= last; ++i)
			sum += qMin(text_cells(names.at(i)), most) + 2;
		return sum;
	};
	const int end = int(tabs.size()) - 1;
	const int here = qMax(0, int(tabs.indexOf(const_cast<QWidget *>(shown))));
	const int stump = 8;                       // cells a name is worth reading in
	int most = qMin(longest, qMax(stump, row));
	while (most > stump && wide(0, end, most) > row) --most;
	int first = 0, last = end;
	if (wide(first, last, most) > row) {
		// A mark at each end for the windows past it.
		const int room = row - 2;
		while (first < here && wide(first, here, most) > room) ++first;
		last = here;
		while (last < end && wide(first, last + 1, most) <= room) ++last;
		most = qMax(0, qMin(most, room - 2));  // a terminal of ten columns
	}
	// A press on a mark goes to the first window it stands for, and that one
	// is then the one shown.
	const auto more = [&](int x, int index, const QString &mark) {
		if (x >= out.cols()) return;
		out.text(x, 0, mark, Color(), Color(), Attrs());
		g_tab_spans[index] = {x, x};
	};
	int x = 0;
	if (first > 0) more(x++, first - 1, QStringLiteral("\u25c2"));
	for (int i = first; i <= last && out.cols() - x > 2; ++i) {
		// IN CELLS AND NOT IN QChars, which this measured and cut by the
		// wrong unit in both directions. A QString's size counts code
		// units: a CJK title of four characters is four units and EIGHT
		// cells, and an emoji is two units in one cell. Measured
		// 2026-10-22 on a twenty-cell strip -- a title of four CJK
		// characters was laid out as four cells and rendered as eight, so
		// the strip ran past the row it is drawn on, and `left()` cut an
		// emoji title between its two surrogates.
		//
		// elide_to_cells() puts the marker in itself, by the mode, so the
		// budget here is the whole name field rather than the name field
		// less an ellipsis.
		QString name = names.at(i);
		if (text_cells(name) > most) name = elide_to_cells(name, most);
		const bool current = i == here;
		const QString text = (current ? QStringLiteral("[") : QStringLiteral(" "))
		                   + name
		                   + (current ? QStringLiteral("]") : QStringLiteral(" "));
		const int from = x;
		// Through text(), which writes one CLUSTER per cell, gives a
		// two-column cluster its continuation, and returns the cells it
		// used rather than the characters it was handed. Writing QChar by
		// QChar put half a surrogate pair in a cell of its own -- a string
		// no terminal can decode -- and gave a wide cluster width 1, so the
		// row claimed twenty columns and held twenty-four.
		x += out.text(x, 0, text, Color(), Color(),
		              current ? Attrs(Attr::Reverse) : Attrs());
		g_tab_spans[i] = {from, x - 1};
	}
	if (last < end) more(x, last + 1, QStringLiteral("\u25b8"));
}

Compositor::~Compositor()
{
	restore_effects(effects_off_);
	g_tabs.clear();
	g_tab_spans.clear();
	g_switch_routers.removeAll(router_);
}

void Compositor::compose(CellBuffer &out) {
	const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
	out.images.clear();

	CellPaintDevice dev(out);
	// A window drawn over others, in cells, and how many pictures they have:
	// its own come after, and are over it.
	auto covers = [&](const QRect &cells, int below) {
		cut_placements(dev.placements, 0, below, cells);
	};
	auto cells_at = [&](const QWidget *w, QPoint at) {
		const QPoint first(qFloor(double(at.x()) / cw), qFloor(double(at.y()) / ch));
		return QRect(first, QSize(qMax(1, (w->width() + cw - 1) / cw),
		                          qMax(1, (w->height() + ch - 1) / ch)));
	};
	// Where the caret of an editor that draws its own text is, by that text,
	// in the last window that has one with the focus.
	std::optional<QPoint> own_caret;
	auto draw = [&](QWidget *w, QPoint at) {
		// Not a translucent one, which is drawn to be seen through: a
		// caption over a film does not blank the film it lies on.
		const QRect all = cells_at(w, at);
		const bool opaque = !w->testAttribute(Qt::WA_TranslucentBackground);
		if (opaque) covers(all, dev.placements.size());
		// A row or a column it only reaches into is its own as well. A fill
		// takes whole cells, so the window behind stood in the last row of
		// Mixxx's questions, between the buttons and the frame.
		const QRect whole(all.topLeft(), QSize(w->width() / cw, w->height() / ch));
		QVector<QPoint> partial;
		for (int y = all.top(); opaque && y <= all.bottom(); ++y)
			for (int x = all.left(); x <= all.right(); ++x)
				if (!whole.contains(x, y) && out.writable(x, y)) partial << QPoint(x, y);
		for (const QPoint &c : std::as_const(partial)) {
			out.set_glyph(c.x(), c.y(), QStringLiteral(" "));
			Cell &cell = out.at(c.x(), c.y());
			cell.fg = cell.bg = Color();
			cell.attrs = Attrs();
		}
		dev.origin = at;
		quiet_effects(w, effects_off_);
		const RootPrerender root(w);           // a window that is a surface
		QPainter p(&dev);
		w->render(&p, QPoint(), QRegion(),
		          QWidget::RenderFlags(QWidget::DrawWindowBackground | QWidget::DrawChildren));
		p.end();
		own_caret.reset();
		if (const QWidget *const ed = w->focusWidget(); draws_own_text(ed)) {
			const QRect said = caret_said(ed).toRect();
			if (said.isValid())
				own_caret = dev.caret_cell(
				    said.translated(caret_space(ed)->mapTo(w, QPoint()) + at));
		}
		dev.settle_placements();
		// In the window's colour, which its first cell has.
		if (!partial.isEmpty() && out.writable(all.left(), all.top())) {
			const Color ground = out.at(all.left(), all.top()).bg;
			for (const QPoint &c : std::as_const(partial))
				if (out.at(c.x(), c.y()).bg.kind() == Color::Default)
					out.at(c.x(), c.y()).bg = ground;
		}
		// Inside the lambda rather than after the walk, because the origin
		// is per-window: every top-level is drawn at its own position and
		// apply_blink() maps a widget rectangle into the buffer through that
		// same offset. Done once at the end it would map every secondary
		// window through the last origin used.
		apply_blink(*w, out, at);
		underline_current_item(*w, out, at);
		apply_hover(*w, out, at);
	};
	// section 5.4 step 3: walk QApplication::topLevelWidgets(), rather than
	// rendering the one window we were handed. The primary window is the base
	// layer and is drawn at the origin; every other plain top-level follows at
	// its own position, kept inside the terminal rectangle.
	//
	// There is no window manager here and so no true z-order to read, which is
	// why modals and popups are pulled out of this pass and stacked explicitly
	// below (section 8.1: treat them as an explicit stack "rather than trusting
	// window flags"). Within the plain layer the list order is all there is.
	// The tab strip, and which window it has chosen. Collected BEFORE the
	// policy below, because the policy belongs to the window being drawn and
	// this is what decides which one that is -- and because the strip takes a
	// row off the top, which is a row the policy does not have to spend.
	const QVector<QWidget *> tabs = collect_window_tabs(win_);
	const bool held = QApplication::activeModalWidget()
	    || (router_ && !router_->popups().isEmpty());
	QWidget *const shown = choose_current_window(tabs, win_, held);
	// AFTER the choice, so the value read above is the previous frame's --
	// where the window that has just gone used to sit. Recorded against the
	// STRIP's order rather than this list's, because that is the list the
	// walk above searches and the one the user is looking at.
	for (int at = 0; at < g_tabs.size(); ++at)
		if (g_tabs.at(at).data() == shown) {
			g_current_index = at;
			break;
		}
	const int strip = tabs.size() > 1 ? 1 : 0;

	// design.md section 7's policy in the order it names: drop what the
	// application said is optional FIRST, and only then scroll what is left.
	// Dropping can make a screen fit; scrolling never does, it only makes the
	// rest reachable.
	//
	// ON THE WINDOW BEING DRAWN, and it was on win_ -- the window this
	// compositor was constructed with -- however many windows the application
	// had. So a second window too big for the terminal got neither half: it
	// dropped nothing and it never scrolled to its focus. Measured with two
	// windows in a 30x8 terminal, the second 26 rows tall with the focus on
	// its last field: the frame held row0 to row2 and the field being typed
	// into was row11, off the bottom with no way to reach it. That is 8.101's
	// defect exactly, for every window except the first, and it is the same
	// shape as 8.107 -- the picture followed the switch and the machinery
	// behind it did not.
	QWidget *const base = shown ? shown : win_.data();
	// A FRAME WITH NO ROOT LAYER IS NO FRAME, and this is the one place that
	// can say so. Everything below reads `base` -- focusWidget(), the priority
	// pass, render() -- so a null one is a dereference three lines later
	// rather than an empty picture.
	//
	// Reachable only once win_ is a QPointer: `shown` is null when the strip
	// is empty, and the strip is empty when this compositor's window has been
	// destroyed and no other top-level is up. A raw win_ took the same branch
	// holding a freed address, passed collect_window_tabs()'s `if (root &&
	// ...)` -- a freed pointer is not a null one -- and read isVisible() out
	// of the dead widget. So the honest answer is nothing drawn: out was
	// cleared at the top, and a scheduler diffing against the previous frame
	// sees the screen go blank, which is what has actually happened.
	if (!base) return;
	// The pick above may have chosen a different window because the current
	// one has gone. Going through the switch is what carries input, focus,
	// the open menu and the title to it.
	if (base != g_current.data()) adopt_window(base);
	// A layer's dropped-widget list and scroll belong to that layer, the rule
	// input_layer_ and popup_layer_ already follow. Carrying one window's
	// state into another would show the new window scrolled to a position
	// computed from the old one's focus, and would hide widgets it never
	// dropped.
	//
	// PUT BACK WHAT WE HID BEFORE FORGETTING THAT WE HID IT, which the first
	// version of this did not -- and its comment claimed to follow the rule
	// the two resets below follow, while following half of it. `dropped`
	// holds what THIS policy hid, so discarding it without showing those
	// widgets leaves them hidden with no record anywhere that they were:
	// returning to the window finds an empty list, and the drop loop skips
	// them because they are already invisible. Measured, with an optional
	// widget in a 30x7 window:
	//
	//     small, then roomy again          the widget comes back
	//     small, visit another window,
	//       return, roomy                  HIDDEN, and hidden for good
	//
	// A window that is not being drawn loses nothing by having its optional
	// widgets shown: nobody is looking at it, and the policy re-drops them
	// on the frame it becomes current again if the terminal still demands
	// it.
	if (base != root_layer_) {
		for (const QPointer<QWidget> &w : std::as_const(root_.dropped))
			if (w) w->show();
		root_ = Layer{};
		root_layer_ = base;
	}
	// WHO HAS FOCUS, RE-READ RATHER THAN WAITED FOR. An application moving
	// focus itself -- `edit->setFocus()` in a slot, the commonest thing there
	// is -- changes Qt's per-window focus widget and tells nobody: measured,
	// a window that never activates emits no focusChanged signal and delivers
	// no FocusIn or FocusOut event, so there is no hook to connect to. The
	// record then disagreed with Qt until the next keystroke, and everything
	// that asks this library who has focus -- the reverse-video mark, the
	// widget-shortcut contexts, an application calling Qtty::focusWidget() --
	// got the widget that used to.
	//
	// Before anything is drawn, so the frame already carries the synthetic
	// focus events set_focus_widget() sends rather than showing them a frame
	// late.
	//
	// OF THE WINDOW THE KEYS GO TO, which with a modal dialog up is not the
	// base. This gave the focus back to the base at every frame, so a dialog
	// that was shown rather than exec()ed was told it had lost it as often:
	// no button of it was marked, and Qt's default button, which follows the
	// focus events, stood on another than Enter pressed (8.858).
	QWidget *const keys = router_ ? router_->input_scope() : nullptr;
	if (keys && keys != base && keys->isModal()) {
		if (keys->focusWidget() && keys->focusWidget() != focusWidget())
			set_focus_widget(keys->focusWidget());
	} else if (base->focusWidget() != focusWidget()) {
		set_focus_widget(base->focusWidget());
	}

	// To the rows below the strip, whose own row was the window's last one:
	// a status bar was off the bottom whenever a second window was open.
	if (run_is_driven())
		fit_window(base, QSize(out.cols() * cw, (out.rows() - strip) * ch),
		           base == win_ || fills_terminal(base));

	// THE WINDOW DRAWN AT THE ORIGIN IS AT THE ORIGIN, here as well as in
	// Qtty::exec(). This function draws `base` at base_at whatever its
	// geometry says, and places every popup from Qt's GLOBAL position plus
	// that same offset -- so the two agree only while the window's own
	// global position is (0,0). exec() moves it there; a frame composed any
	// other way did not, and a window one row down in Qt's coordinates drew
	// every popup one row below its widget. Reported by situ (8.787): with
	// the same binary and keys, the completer list sat directly under its
	// field in tmux and one row lower in snapshot_of_screen(). Moved rather
	// than offset for the reason the modal branch gives -- the router reads
	// positions from geometry, so where a window is drawn and where it says
	// it is must be one answer.
	place_window(base, QPoint());

	apply_priority(base, root_, out.cols(), out.rows() - strip);
	if (focus_is_in_use(base, root_))
		follow_focus(base, root_, out.cols(), out.rows() - strip);

	const QPoint root_at(-root_.scroll.x() * cw, -root_.scroll.y() * ch);
	// The router maps a click from a screen cell to a window position, and
	// the root is not drawn at the screen's origin once this scrolls. Told
	// here rather than asked for, because compose() is the only place that
	// knows -- and because the Compositor already holds the router.
	// The strip is part of the offset input has to undo, not just part of
	// the picture. It takes row 0 and everything below it moves down a row,
	// and nothing shared that with the router: measured, with two windows up
	// a button DRAWN at screen row 1 could not be clicked there at all --
	// the same fault the comment beside root_scroll_ already records for
	// scrolling, arriving by a second route the day tabs were added.
	//
	// Folded into the scroll rather than sent separately, because the router
	// already subtracts one offset and two would be two chances to apply the
	// wrong one.
	if (router_) router_->set_root_scroll(root_.scroll - QPoint(0, strip));
	// The window the strip chose, at the origin below it, scrolled by ITS OWN
	// offset. That offset used to be applied only when the window happened to
	// be win_, which was right while nothing else could scroll and wrong the
	// moment the policy above learned to scroll another window.
	const QPoint base_at = root_at + QPoint(0, strip * ch);
	draw(base, base_at);
	if (strip) {
		// AFTER the window, not before it. A scrolled window is drawn at a
		// negative offset, so whichever of its rows lands on screen row 0
		// would paint straight over the strip -- measured the moment the
		// policy above learned to scroll a second window, and reachable for
		// the first window too, since a scrolled primary with a strip up has
		// always been able to do this. The strip beats the window it labels
		// and loses to the modals and popups drawn after it, which is the
		// layering the rest of this function already has.
		draw_window_tabs(out, tabs, shown);
		covers(QRect(0, 0, out.cols(), 1), dev.placements.size());
	} else {
		// No strip means no tab to click, and the record of the last one has
		// to go with it. It is a file static, so without this it outlived the
		// frame that drew it and InputRouter went on treating a press in row
		// 0 as a tab selection -- measured, it swallowed the slider fixtures'
		// clicks, which land in row 0 of their own window and have nothing to
		// do with any strip.
		g_tabs.clear();
		g_tab_spans.clear();
	}

	QWidget *cursor_layer = base;
	QPoint cursor_origin = base_at;

	QVector<QWidget *> modals;
	const auto tops = QApplication::topLevelWidgets();
	for (QWidget *w : tops) {
		if (w == win_ || !is_compositable(w)) continue;
		if (InputRouter::is_popup_layer(w)) continue;     // the popup stack draws these
		if (w->isModal()) { modals.append(w); continue; } // the modal stack does
		// Every other plain top-level is a TAB now rather than a layer drawn
		// at its own position. It was the second that decided the frame:
		// measured, two windows drawn into one rectangle left only the last
		// one's contents and no way to reach the other. See qtty/windows.h.
		//
		// Nothing is drawn here; the bar above chose one and drew it.
		(void)w;
	}

	// section 8.1's mitigation: activeModalWidget() and activePopupWidget() as
	// an explicit z-ordered stack on top. Without it a modal QDialog was stamped
	// WA_DontShowOnScreen by the router and then drawn by nobody -- invisible
	// while still holding input, which is the worst of both.
	QWidget *const active_modal = QApplication::activeModalWidget();
	// A different layer owns input, so what the old one lost goes back. Hiding
	// is this class's doing and must not outlive the reason for it -- the same
	// hysteresis apply_priority() runs every frame, applied to a layer it is
	// not going to be called for again.
	if (active_modal != input_layer_) {
		for (const QPointer<QWidget> &w : std::as_const(input_.dropped))
			if (w) w->show();
		input_ = Layer();
		input_layer_ = active_modal;
	}
	if (active_modal && modals.removeAll(active_modal))
		modals.append(active_modal);                      // the active one is topmost
	// Which modals this compositor places, decided the FIRST time each is
	// seen and re-checked every frame after.
	//
	// The decision has to be taken first because compose() moves a modal to
	// where it draws it, and QWidget::move() sets WA_Moved -- so by the second
	// frame every dialog would look like one the application had positioned.
	// Measured that Qt leaves the flag clear after its own default placement
	// and sets it for an explicit move(), which is what makes the question
	// answerable at all.
	//
	// Re-checked, because an application may move its dialog later: the
	// position we last placed it at is remembered, and a geometry that no
	// longer matches means the application has spoken and we stop. That is
	// the popup stack's `placed` trick, for the same reason.
	QHash<QWidget *, ModalPlace> mine;
	for (QWidget *w : std::as_const(modals)) {
		QPoint at;
		fit_message_box(w, out.cols() * cw, ch);
		fit_window(w, QSize(out.cols() * cw, out.rows() * ch),
		           fills_terminal(w));
		//
		// And one Qt or the application placed is remembered by where it
		// was asked to be, as a popup is. What is written to it is where it
		// fits, and read back that was its place: a dialog over its window
		// went to the corner of a small terminal and stayed in the corner of
		// the large one it grew to.
		const auto had = modal_place_.constFind(w);
		const bool still = had != modal_place_.constEnd()
		    && had->placed == w->geometry().topLeft();
		const bool ours = still ? had->ours
		    : had == modal_place_.constEnd() && !w->testAttribute(Qt::WA_Moved)
		      && over_nothing_shown(w, out.cols() * cw, out.rows() * ch);
		QRect want = w->geometry();
		if (still) want.moveTopLeft(had->anchor);
		const QPoint anchor = want.topLeft();
		if (ours)
			want.moveTopLeft(centred_in(w->size(), out.cols(), out.rows(),
			                            cw, ch));
		// Off the edge by the width of its frame, where there is room for
		// one. A dialog with a parent is put over the middle of it by Qt, so
		// a tall one stood on the first row and had no frame and no title,
		// and its first line ran on from the menu bar's: KDiff3's settings.
		const QRect ring = cells_at(w, want.topLeft()).adjusted(-1, -1, 1, 1);
		if (ring.width() <= out.cols() && ring.height() <= out.rows())
			want.translate(
			    (qMax(0, -ring.left()) - qMax(0, ring.right() - out.cols() + 1)) * cw,
			    (qMax(0, -ring.top()) - qMax(0, ring.bottom() - out.rows() + 1)) * ch);
		if (w == active_modal) {
			// design.md section 7's policy runs on the layer that OWNS INPUT,
			// not on the root. A modal owns input while it is up (section
			// 8.3), so a modal too big for the terminal is the WORSE of the
			// two cases: there is no Tab away to a window that does scroll.
			// Measured 2026-09-02 with the same eight-field form built twice
			// -- in the root it dropped and scrolled and "Accept" reached the
			// frame at 30x6 and at 30x3, and in a modal it did neither.
			apply_priority(w, input_, out.cols(), out.rows());
			follow_focus(w, input_, out.cols(), out.rows());
			// MOVED to the scrolled position rather than merely drawn at it.
			// InputRouter::on_mouse() hit-tests a modal against its own
			// geometry() and maps the press through it, and only the ROOT's
			// offset is shared with the router -- so a modal drawn somewhere
			// its geometry does not say would take every click on the wrong
			// widget. Moving it keeps the place that reads the position and
			// the place that draws it saying the same thing.
			at = placed_at(want, out.cols(), out.rows(), cw, ch, false)
			     - QPoint(input_.scroll.x() * cw, input_.scroll.y() * ch);
			place_window(w, at);
		} else {
			at = placed_at(want, out.cols(), out.rows(), cw, ch, false);
			place_window(w, at);
		}
		mine.insert(w, {anchor, at, ours});
		// With the ring frame_layer() draws around it.
		covers(cells_at(w, at).adjusted(-1, -1, 1, 1), dev.placements.size());
		draw(w, at);
		// AFTER the layer, because the ring is cells the window behind
		// drew and the modal did not: drawn first, the dialog's own
		// background would have painted over it.
		//
		// Around every cell the dialog draws in. Counted in whole rows only,
		// one 26.9 rows tall had its ring through its last: the row with OK
		// and Cancel in it, in okular's settings.
		frame_layer(out, cells_at(w, at), displayed_title(w));
		if (w == active_modal) { cursor_layer = w; cursor_origin = at; }
	}
	// Only what is still up, so a closed dialog's record cannot dangle -- the
	// popup stack's rule, applied to the same hazard.
	modal_place_ = mine;

	// popups last: always the top of the stack, and flipped rather than slid.
	const auto popups = router_ ? router_->popups() : QVector<QWidget *>{};
	// The popup that owns input, which is the top of the stack and not the
	// whole of it: section 7's policy belongs to the layer input goes to, the
	// same rule the modal branch above follows. A menu with a submenu open is
	// not the layer being driven, so it does not scroll.
	QWidget *top_popup = nullptr;
	for (QWidget *pop : popups)
		if (is_compositable(pop)) top_popup = pop;
	if (top_popup != popup_layer_) {
		for (const QPointer<QWidget> &w : std::as_const(popup_.dropped))
			if (w) w->show();
		popup_ = Layer();
		popup_layer_ = top_popup;
	}

	QHash<QWidget *, PopupPlace> anchors;
	for (QWidget *pop : popups) {
		if (!is_compositable(pop)) continue;
		// Where the popup ASKED to be. A popup is MOVED to where it is drawn
		// rather than drawn at an offset -- InputRouter::on_mouse() hit-tests
		// it against its own geometry() and only the ROOT's offset is shared
		// with the router, so a popup drawn somewhere its geometry does not
		// say would take every click on the wrong item. That is the modal
		// branch's reason verbatim. But moving it destroys the answer to
		// "where does this belong", and a root that scrolls again while the
		// popup is up would then compound the offset instead of replacing it.
		// So the anchor is remembered, and `placed` is what tells a popup that
		// moved ITSELF -- a submenu following its parent -- from one this
		// function moved.
		const PopupPlace known = popup_place_.value(pop);
		const bool in_root = !pop->parentWidget()
		    || pop->parentWidget()->window() == base;
		// A completer's list re-fitted (completer_fit() says when). Where it
		// already sits where the last frame put that same fit, nothing is
		// set: the root is drawn at an offset, so the list's geometry is
		// the DRAWN position and not the fit, and setting the fit again
		// would move it twice on every frame for nothing.
		{
			const bool qt_placed = !popup_place_.contains(pop)
			    || known.placed != pop->geometry().topLeft();
			const QRect fit = completer_fit(pop, qt_placed,
			                                in_root ? base_at.y() : 0,
			                                out.rows() * ch, ch);
			const bool settled = !qt_placed && known.anchor == fit.topLeft()
			    && pop->size() == fit.size();
			if (fit.isValid() && !settled && fit != pop->geometry())
				pop->setGeometry(fit);
		}
		const QPoint anchor = known.placed == pop->geometry().topLeft()
		    ? known.anchor : pop->geometry().topLeft();

		// A popup anchored inside the ROOT moves with it. The root is the one
		// layer compose() does not move to where it draws it -- it is drawn at
		// -scroll -- so a popup left at its own geometry stays beside the
		// widget that used to be there. Measured 2026-09-02 with a menu that
		// fits exactly where it was opened, so that neither the clamp nor the
		// flip can explain it: the root scrolled four rows and the menu did
		// not, so it sat four rows below the widget it was opened at.
		//
		// A popup opened from a modal needs nothing: the modal IS moved to
		// where it is drawn, so a position mapped through it is already a
		// screen position.
		//
		// `base_at` RATHER THAN THE SCROLL, which is the same offset the
		// root is drawn at and fixes two things this expression got wrong
		// by computing its own.
		//
		// The tab strip was missing. The root is drawn at
		// `root_at + (0, strip * ch)` and compose() folds the strip into
		// the scroll it hands the router, saying there that "the strip is
		// part of the offset input has to undo, not just part of the
		// picture" -- and a popup undid the scroll alone. Measured: with
		// one window the anchor is on row 0 and the menu's first item on
		// row 3; with a second window up the anchor moves to row 1 and the
		// menu stays on row 3, so a menu opened at a widget was drawn a row
		// above it.
		//
		// And the window compared was win_ rather than the one being SHOWN.
		// That is 8.101's defect, which this file records as fixed for the
		// priority pass, the scroll and the drawing -- "right while nothing
		// else could scroll and wrong the moment the policy above learned
		// to scroll another window" -- left behind in this branch. A popup
		// opened from a second tab therefore got no compensation at all
		// while its window was the one drawn at -scroll.
		//
		// One expression now, taken from the variable the drawing uses, so
		// the two cannot drift again.
		const QPoint origin = in_root ? anchor + base_at : anchor;

		QPoint at = placed_at(QRect(origin, pop->size()), out.cols(), out.rows(),
		                      cw, ch, true);
		if (pop == top_popup) {
			// section 7's policy on the layer that owns input, which the popup
			// layer never got. A menu taller than the terminal is the case
			// with no way out at all: there is no Tab away from it, and Qt
			// will not paginate it either, because the offscreen QScreen is
			// 800x800 and nothing tells Qt how big the terminal is.
			apply_priority(pop, popup_, out.cols(), out.rows());
			follow_focus(pop, popup_, out.cols(), out.rows());
			at -= QPoint(popup_.scroll.x() * cw, popup_.scroll.y() * ch);
		}
		if (at != pop->geometry().topLeft()) pop->move(at);
		anchors.insert(pop, PopupPlace{anchor, at});
		draw(pop, at);
	}
	// Only what is still open: a closed popup's anchor is meaningless, and the
	// pointer would dangle if a menu were destroyed while this remembered it.
	popup_place_ = anchors;

	dev.origin = QPoint();
	out.images = dev.placements;

	// Hardware cursor from the focus widget of the layer that owns input
	// (section 5.5). A modal owns input while it is up (section 8.3), so it owns
	// the cursor too; a popup has no text cursor of its own.
	cursor_.reset();
	// Reset BESIDE the cell rather than anywhere else, because the pair is
	// one answer: Hidden is what "there is no caret" means on the wire, and
	// a shape left over from the last frame would be a stale request sitting
	// behind a cursor that has since moved to a different widget. Every path
	// below that sets a cell sets a shape with it.
	cursor_shape_ = CursorShape::Hidden;
	// design.md 5.5 adopts a generic trick -- ask the focus widget for
	// ImCursorRectangle rather than special-casing input classes -- on the
	// premise that "any widget that supports input methods reports its caret
	// this way". Measured 2026-09-01, and the premise is false in the
	// direction that matters: EVERY QWidget answers ImCursorRectangle, with
	// QWidget's own default of a one-pixel rectangle at its horizontal
	// centre. A check box, a radio button, a slider, a list, a tab bar and a
	// scroll bar all returned 1x19+120+0 in a 24-cell form, and each of them
	// got the terminal's hardware cursor parked in the middle of its label.
	//
	// A caret does not mean "this is focused", it means "type here" -- and a
	// screen reader says so out loud, which is the reason design.md gives for
	// placing it accurately in the first place.
	//
	// WA_InputMethodEnabled is the test that separates them, and it was
	// measured rather than assumed: of the nine widgets, exactly the line
	// edit and the spin box carry it, which is exactly the two that edit
	// text. Qt clears it on a read-only line edit, so one of those loses its
	// caret too, which is right.
	QWidget *fw = cursor_layer->focusWidget();
	if (fw && !fw->testAttribute(Qt::WA_InputMethodEnabled)) fw = nullptr;
	// AND NOT THE ITEM VIEW ITSELF, which carries that attribute the
	// moment its current item is editable -- which QStringListModel,
	// QStandardItemModel and every QTableWidget item are by default. The
	// attribute says the widget can accept input-method text, and the rule
	// above wants the narrower thing: a caret that exists right now.
	//
	// Measured on a focused QListView over the default list model: the
	// cursor was parked at cell (4,2), inside the first row, with no caret
	// anywhere on the screen -- the same fault the comment above records
	// fixing for a check box and a slider, arriving by a second route.
	// Nothing is lost by refusing it: while such a view IS editing, the
	// editor is a child QLineEdit and the FOCUS WIDGET, so it takes the
	// cursor on its own account -- measured, (4,3) on the editor with the
	// list at (4,2) before and after.
	if (qobject_cast<QAbstractItemView *>(fw)) fw = nullptr;
	if (fw) {
		const QVariant v = caret_said(fw);
		// A widget that delegates editing to an internal editor forwards this
		// query to it VERBATIM, so the rect comes back in the editor's own
		// coordinates rather than the focus widget's. Measured on QSpinBox:
		// the spin box and its inner QLineEdit both answer 10x20+17+0 while
		// the edit sits at +10, so mapping from the spin box put the terminal
		// cursor a cell to the left of the caret, on the frame instead of in
		// the field. The widget that owns the rect is the one that returned
		// it, so find it and map from there.
		QWidget *owner = fw;
		if (v.isValid())
			for (QWidget *child : fw->findChildren<QWidget *>())
				if (child->isVisible()
				    && child->inputMethodQuery(Qt::ImCursorRectangle) == v) {
					owner = child;
					break;
				}
		if (v.isValid()) {
			// The HORIZONTAL CENTRE, not the left edge. What Qt returns is
			// the caret's repaint rectangle rather than the caret: a
			// QLineEdit inflates it five pixels either side so a redraw
			// covers the glyph beside it, and taking topLeft() took the
			// inflation as the position. Measured on a 10-pixel cell, with
			// the caret walked along "abcdef" in a bracketed field whose
			// text begins at column 1:
			//
			//   caret at 0   rect 10x20+7+1    left -> col 0   centre -> 1
			//   caret at 1   rect 10x20+17+1   left -> col 1   centre -> 2
			//   caret at 6   rect 10x20+67+1   left -> col 6   centre -> 7
			//
			// The left reading was one cell out every time, sitting ON the
			// character before the caret instead of where typing goes -- and
			// on a one-cell field it sat on the bracket. A QSpinBox showed
			// the same fault from the other end: its editor answers
			// 10x20+-3+0, a rectangle starting outside the widget, whose
			// centre is the caret at +2.
			//
			// AND THE VERTICAL CENTRE, for the same reason, which this
			// comment used to deny: it said the top was right because
			// the rectangle is the line's full height and its top is the
			// caret's top. That holds only while the widget happens to
			// sit on a cell boundary, and a widget in a LAYOUT does not.
			// Measured on a 19-pixel cell, a QTableWidget's editor, with
			// the table at fixed geometry and then in a QVBoxLayout:
			//
			//   fixed    viewport at y=19   editor tops 19, 38, 57
			//            top -> rows 1,2,3        text drawn on 1,2,3
			//   layout   viewport at y=10   editor tops 10, 29, 48
			//            top -> rows 0,1,2        text drawn on 1,2,3
			//
			// Nine pixels above a cell boundary every time, so the
			// division floored to the row above and the terminal cursor
			// sat one row over the text being edited -- in every real
			// application, a view being in a layout rather than at fixed
			// geometry being the ordinary case.
			//
			// The caret rectangle is a whole line high -- measured 20 on
			// a 19-pixel cell, inflated like the horizontal one -- so its
			// centre is inside the line's own cell whatever the sub-cell
			// offset, and both readings agree where the widget IS
			// aligned. Taking an edge of an inflated rectangle was the
			// same mistake in both axes; it was found in one of them
			// first.
			const QRect cr = v.toRect();
			// AND CORRECTED BY WHAT THIS LIBRARY ACTUALLY DREW, because
			// the rectangle is in PIXELS and the pixels are Qt's. Qt
			// places the caret at the font's advance over the text before
			// it, and this library draws a two-column cluster in two
			// CELLS whatever the font says -- so on wide text the two
			// part company and the terminal's cursor sits on the text
			// rather than after it.
			//
			// Measured 2026-10-22 on a twenty-cell field, the caret at
			// the end:
			//
			//     abcd        drawn to cell 4, caret cell 5   right
			//     four CJK    drawn to cell 8, caret cell 7   two adrift
			//     ab + four   drawn to cell 10, caret cell 9  two adrift
			//
			// The error is the difference between the two advances, so
			// that is what is added back: ask the owner where the cursor
			// is in its own text, measure the text before it both ways,
			// and shift by the difference. It is zero for narrow text,
			// the font's advance being a whole cell by the check
			// grid_font_problem() makes at startup -- so nothing moves
			// for ASCII, which the fixture asserts rather than assumes.
			//
			// Not a fix for the WIDGET being sized in Qt's pixels, which
			// is section 0b's question about what a font's wide glyphs
			// must advance by. This is the caret alone, and the caret is
			// the thing a terminal user's eye follows.
			//
			// AND ONLY WHERE THE WHOLE PREFIX IS ON SCREEN, which the
			// first version of this did not ask and which cost more than
			// the fault it fixed. A field holding more text than it can
			// show is scrolled, Qt's rectangle is already clamped to the
			// visible part, and adding the difference over the WHOLE
			// prefix then pushes the caret off the widget: measured on a
			// twenty-cell field holding twenty wide characters, the
			// correction was +10 cells, the result landed outside the
			// buffer, and the bounds test below dropped the caret
			// ENTIRELY -- no cursor at all, which is worse than one two
			// cells out.
			//
			// The test is whether the text's own start is still inside
			// the widget: Qt put the caret at the font's advance over the
			// prefix, so subtracting that advance gives where the text
			// begins, and a negative answer means it begins off the left
			// edge. Where it does, Qt's reading is kept -- it is the only
			// one with the scroll offset in it.
			int adrift = 0;
			{
				const QString before = text_before_caret(owner);
				if (!before.isEmpty()) {
					const int qt_px = QFontMetrics(owner->font())
					                      .horizontalAdvance(before);
					if (cr.x() + cr.width() / 2 - qt_px >= 0)
						adrift = text_cells(before) * cw - qt_px;
				}
			}
			QPoint g = cursor_origin
			           + caret_space(owner)->mapTo(cursor_layer,
			                          QPoint(cr.x() + cr.width() / 2 + adrift,
			                                 cr.y() + cr.height() / 2));
			// ROUNDED ACROSS, as the text is. The engine puts a run in the
			// cell nearest its pixel, and Qt insets a field's text by two
			// pixels from whichever edge it is aligned to: 12 for a
			// left-aligned one, which either rounding calls cell 1, and
			// 138 for a right-aligned one, drawn from cell 14 while the
			// caret before its first digit stood on cell 13. A caret is
			// the boundary BEFORE a character, so down is still a floor.
			QPoint cell(qRound(g.x() / double(cw)), g.y() / ch);
			if (own_caret && draws_own_text(fw)) cell = *own_caret;
			// The start of a right-to-left line is the terminal's very
			// edge, and the cell after the last is none: it had no caret.
			if (cell.x() == out.cols()) --cell.rx();
			if (cell.x() >= 0 && cell.y() >= 0
			    && cell.x() < out.cols() && cell.y() < out.rows()) {
				cursor_ = cell;
				cursor_shape_ = shape_for(fw);
			}
		}
	}
}

// A bar by default, a block where the widget is OVERWRITING rather than
// inserting. That is the convention every terminal editor already follows
// and the one thing about a caret a terminal user reads without being told:
// a bar sits BETWEEN two characters, which is where an inserted one goes,
// and a block sits ON one, which is the character about to be replaced.
//
// It is derived from the widget rather than chosen by the application on
// purpose. `overwriteMode()` is a fact the application has already stated
// to Qt -- usually by handing the user an Insert key -- so the caret follows
// the mode with nothing added to any API, and an application that toggles
// the mode gets the caret change for free. Asking for a shape directly would
// be a second way to say the same thing, and two of them drift.
//
// QTextEdit and QPlainTextEdit are BOTH tested because neither derives from
// the other: they are siblings under QAbstractScrollArea, so a qobject_cast
// to the first answers false for the second. Nothing else in Qt Widgets has
// an overwrite mode -- QLineEdit has no such property at all, which is why
// it is the control the suite checks: a focused line edit must stay a bar
// however this is written.
//
// The FOCUS widget, not the rectangle's `owner`. The two differ for a widget
// that delegates editing to an inner QLineEdit -- a spin box, an item view --
// and in every one of those the inner editor is the line edit above, which
// has no overwrite mode to read. The mode belongs to the widget the
// application configured.
//
// AND NOTHING HERE PRODUCES CursorShape::Underline, deliberately. 8.249
// filed that as a gap and 8.250 answered it the other way: what this
// function can read is one property, overwriteMode(), which has two values
// and already has two shapes -- with Hidden for no caret at all, that is
// every condition qtty can see, spoken for. An underline needs a fourth
// condition invented for it.
//
// The one candidate anybody reaches for is read-only, and project.md's
// section 0b records marking read-only as an open scope question that
// "needs vocabulary". Answering it by choosing a caret shape would settle it
// sideways, in the place nobody would look for the decision -- and it would
// say something no terminal convention gives a reader any way to read. The
// other candidate, letting the application ask for a shape directly, the
// paragraph above already refuses: it would be a second way to say what
// overwriteMode() says, and two of them drift.
//
// AND READ-ONLY CANNOT BE WIRED HERE ANYWAY, which was found by sabotaging
// it and watching the check stay green. Qt reports no cursor rectangle for
// a read-only editor, and compose() above asks for a shape only inside the
// test that the rectangle lands on the grid -- so the caret is Hidden and
// this function is never called. Measured over nine focused states: three
// read-only ones, all three Hidden. Giving read-only a caret shape would
// take a change to that gate as well as to this, which is a larger
// decision than a caret.
//
// So Underline is not dead code. ITerminalBackend::set_cursor() is public,
// it takes the whole enum, and AnsiBackend encodes ESC[4 q for an
// application driving its own frame loop -- suite_backend checks those bytes
// on the wire. What has no producer is qtty's own chooser, and the suite
// asserts that, so a producer added later reddens a check and sends whoever
// added it here rather than leaving them to discover this paragraph.
CursorShape Compositor::shape_for(QWidget *fw) {
	if (auto *te = qobject_cast<QTextEdit *>(fw))
		return te->overwriteMode() ? CursorShape::Block : CursorShape::Bar;
	if (auto *pe = qobject_cast<QPlainTextEdit *>(fw))
		return pe->overwriteMode() ? CursorShape::Block : CursorShape::Bar;
	return CursorShape::Bar;
}

std::optional<QPoint> Compositor::cursor_cell() const { return cursor_; }
CursorShape Compositor::cursor_shape() const { return cursor_shape_; }

// ------------------------------------------------------------- FrameScheduler
// The interval an application asked for before any scheduler existed, and
// the schedulers running now. Both halves are needed and neither is enough,
// which is the argument set_quit_keys() already makes for its own pair: an
// application chooses how often to paint while building its window, long
// before exec() constructs a scheduler, and one that changes it from a slot
// is talking about the scheduler already driving the screen.
//
// -1 means "nobody has said", so that the measured default is asked for
// afresh -- QTTY_FRAME_MS and the ssh guess are read per scheduler, and
// caching the number here would freeze an answer the environment owns.
static int s_frame_ms_default = -1;
static QVector<FrameScheduler *> s_live_schedulers;

void set_frame_interval(int ms) {
	if (ms < 0) return;                  // refused, as the member refuses
	s_frame_ms_default = ms;
	for (FrameScheduler *f : std::as_const(s_live_schedulers))
		f->set_frame_interval(ms);
}

// A free function for the reason capabilities() and shell_out() are: an
// application under exec() never sees the scheduler, which exec() builds over
// its window and never hands back. The same process-wide list set_frame_
// interval() walks, so a program driving its own loop and one that does not
// reach the same object.
//
// No-op when nothing is driving a screen, which is the honest answer rather
// than an error: a program may call this from a slot that also runs in its
// desktop build, where there is no terminal to repaint.
void redraw() {
	for (FrameScheduler *f : std::as_const(s_live_schedulers)) f->redraw();
}

void request_frames() {
	// An Overlay may outlive the application, and this list with it.
	if (!QCoreApplication::instance()) return;
	for (FrameScheduler *f : std::as_const(s_live_schedulers)) f->request_frame();
}

int frame_interval() {
	return s_frame_ms_default >= 0 ? s_frame_ms_default : default_frame_ms();
}

FrameScheduler::FrameScheduler(ITerminalBackend *backend, Compositor *compositor,
                               QWidget *window)
    : backend_(backend), comp_(compositor), win_(window),
      // NOT frame_interval(), which inside this class names the MEMBER and
      // reads frame_ms_ before it exists -- measured, a scheduler built
      // after a process-wide set came out 0. The free function is spelled
      // out instead of qualified so the trap is visible rather than
      // avoided.
      frame_ms_(s_frame_ms_default >= 0 ? s_frame_ms_default
                                        : default_frame_ms()) {
	s_live_schedulers.append(this);
	// The terminal's answer about wide clusters, taken once, here, because
	// this is where qtty is handed a backend: exec() builds one of these,
	// and so does an application running its own loop with a scheduler.
	// Reading it per cluster instead would be a virtual call and a struct
	// copy for every character of every frame.
	if (backend_) set_wide_clusters(backend_->capabilities().unicode_wide);
	coalesce_.setSingleShot(true);
	coalesce_.setInterval(0);
	QObject::connect(&coalesce_, &QTimer::timeout, this, [this] {
		// NOT ONTO A TERMINAL THAT IS BEHIND. A frame sent there waits behind
		// those before it, and so does the answer to every key after it; held,
		// what goes out next is the newest state and not a film of the old
		// ones. The backend gives a lost answer up by itself, so this ends.
		if (const int behind = backend_->behind_ms(); behind > 0) {
			if (!holding_)
				qCDebug(lc_frame, "the terminal is %d ms behind, so frames"
				        " are held until it has caught up", behind);
			holding_ = true;
			coalesce_.start(kHeldMs);
			return;
		}
		holding_ = false;
		QElapsedTimer took;
		took.start();
		render_now();
		last_frame_ms_ = int(took.elapsed());
	});
	idle_.setInterval(kIdleSoonMs);               // catches timer-driven updates
	QObject::connect(&idle_, &QTimer::timeout, this, [this] {
		// `win_ &&` FIRST, and it is the whole of 8.246's third instance.
		// This timer is started in the constructor and stopped by nothing, so
		// a destroyed window is read here a tenth of a second later with no
		// other event required -- see win_ in runtime.h. An absent window is
		// not a visible one, so there is nothing to ask for.
		if (win_ && win_->isVisible()) {
			ticked_ = true;
			request_frame();
		}
	});
	idle_.start();
	since_last_.start();
	qApp->installEventFilter(this);
}

FrameScheduler::~FrameScheduler() {
	s_live_schedulers.removeAll(this);
	if (s_live_schedulers.isEmpty()) set_pixel_surfaces(true);
}

void FrameScheduler::idle_soon() {
	if (idle_.interval() != kIdleSoonMs) idle_.setInterval(kIdleSoonMs);
}

bool FrameScheduler::eventFilter(QObject *o, QEvent *e) {
	// Something is happening in the program, so what it changes without
	// asking for a paint is worth looking for soon. A widget's own timer
	// counts: a clock that only sets its state is the case the tick is for.
	if (!rendering_ && e->type() != QEvent::Paint && o->isWidgetType())
		idle_soon();
	if (e->type() == QEvent::UpdateRequest || e->type() == QEvent::LayoutRequest)
		if (qobject_cast<QWidget *>(o)) request_frame();
	// Qt answers this one by painting every dirty widget into the backing
	// store, and the frame just asked for paints them again: root_paint.h.
	// Sent on from here, since only its sender knows when it is over, and
	// through sendEvent() so every filter still sees it. One delivery at a
	// time: the second pass through here is our own.
	if (e->type() == QEvent::UpdateRequest && qobject_cast<QWidget *>(o)
	    && !UnseenPaint::active()) {
		const UnseenPaint unseen;
		QCoreApplication::sendEvent(o, e);
		return true;
	}
	return false;
}

QRegion FrameScheduler::pixel_damage(const QRegion &cells,
                                     const QVector<QRect> &was,
                                     const QVector<QRect> &now) {
	QRegion out = cells;
	for (const QRect &r : was) out += r;
	for (const QRect &r : now) out += r;
	return out;
}

void FrameScheduler::request_frame() {
	// Section 11's budget; coalesce bursts into one frame.
	const int wait = qMax(0, frame_ms_ - int(since_last_.elapsed()));
	if (!coalesce_.isActive()) coalesce_.start(wait);
}

void FrameScheduler::set_frame_interval(int ms) {
	// Refused rather than clamped. A caller passing a negative interval has
	// made a mistake, and quietly treating it as 0 would turn that mistake
	// into a program that renders as fast as its event loop will let it --
	// on a slow link, the exact failure the budget exists to prevent.
	if (ms < 0) return;
	frame_ms_ = ms;
	// A frame already coalescing is re-timed on the new interval rather than
	// left running on the old one. Without this the setting takes effect
	// "from the next frame", which is a rule nobody could discover and which
	// makes the first call after a burst of damage do nothing at all -- and
	// damage is exactly what is happening when an application decides the
	// link is slower than it thought.
	if (coalesce_.isActive()) {
		coalesce_.stop();
		request_frame();
	}
}

// Forget what the terminal is showing and draw the next frame whole.
//
// THE SAME RESET A HANDOVER DOES, plus the one thing a handover gets for
// free. After ESC[?1049h the terminal is holding no placements, so
// render_now() below zeroes live_overlay_ids_ and is right to. Here the
// terminal IS still holding them, so they are cleared explicitly first --
// zeroing the count without clearing would leave a tail of placements no
// later frame can retire, which is the fault the retire loop in render_now()
// was written for, reintroduced from the other end.
//
// Why anyone needs it: a screen can be corrupted by something this library
// did not do -- another process writing to the tty, a sequence dropped over a
// slow link -- and nothing here can detect that. prev_ then describes a
// screen that no longer exists and every cell diffs to nothing, which is the
// handover fault (8.237) arriving without a handover to notice. The only
// recourse before this was to resize the terminal to a different size and
// back, on_resize returning early when the size is unchanged.
void FrameScheduler::redraw() {
	if (auto *gfx = dynamic_cast<IGraphicsOutput *>(backend_))
		for (int id = 0; id < live_overlay_ids_; ++id)
			gfx->clear_overlay(id);
	live_overlay_ids_ = 0;
	prev_.reset();
	prev_overlays_.clear();
	backend_->forget_screen();
	render_now();
}

void FrameScheduler::render_now() {
	const bool tick = ticked_;
	ticked_ = false;
	const QScopedValueRollback<bool> drawing(rendering_, true);
	// The terminal was handed over and taken back since the last frame, so
	// everything remembered about what is ON it is worthless. ESC[?1049h
	// switches to the alternate screen and CLEARS it, and prev_ is the frame
	// that screen used to be showing -- so every cell diffs to nothing,
	// present() is never called, and the user comes back from a Ctrl+Z to a
	// blank window. Measured with the chat example through a real bash: 24
	// rows of content became one, while ESC[23;2H ESC[?25h went out over and
	// over, frames being produced the whole time and each one deciding it had
	// nothing to say.
	//
	// The overlay bookkeeping goes with it and for the same reason: it
	// records what the TERMINAL is holding, and the terminal is holding
	// nothing now. Left alone, live_overlay_ids_ would have the next frame
	// deleting ids that are already gone.
	//
	// Asked rather than told, which is the shape this tree keeps arriving at:
	// a backend cannot reach a scheduler it does not know about, and a count
	// compared against a local copy cannot be consumed by another reader the
	// way a flag can.
	if (const int handed = backend_->handovers(); handed != seen_handovers_) {
		seen_handovers_ = handed;
		prev_.reset();
		prev_overlays_.clear();
		live_overlay_ids_ = 0;
		// AND THE MOUSE STATE, which is the handover state that is not this
		// scheduler's: the grab, the hover and the double-click window. A press sets it and only a release clears
		// it, and the handover took the release away -- kLeave turns mouse
		// reporting off, so a button held while a shell or an editor had the
		// terminal has its release delivered there. Left alone, every mouse
		// event after the return goes to the widget that was pressed until
		// the next click's release happens to clear it.
		//
		// Through the internal fan-out in handover.h rather than through
		// `router_`, which is this class's private member: the fan-out
		// reaches every live router, and "the terminal changed hands" is a
		// property of the process rather than of whichever router a
		// particular scheduler holds. handover.h carries the rest of the
		// argument, including why the public seam section 0b weighed is not
		// needed.
		forget_mouse_state();
	}
	const QSize cells = backend_->size();
	// A terminal with no cells has no frame to be given. Without this the
	// buffer is empty, rasterize() answers a null QImage, and the software
	// composite path below opens a QPainter on it -- which fails and then
	// warns on every call, into the stderr that is the terminal. The ANSI
	// backend refuses a degenerate size at both of its own doors now; this
	// says the same thing for every backend, including one an application
	// injects through exec().
	if (cells.isEmpty()) return;
	// THE GRID IN THE TERMINAL'S OWN CELL SHAPE, once it has said what that
	// is (8.809). A change re-lays every window and asks for a full frame,
	// so this one is not drawn at metrics that have just moved.
	if (fit_grid_to_cell(backend_->capabilities().cell_px)) return;
	const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
	CellBuffer frame(cells.width(), cells.height());
	// Asked per frame and not once, since a terminal may answer late and a
	// plot drawn before it did is drawn again by the frame that follows.
	set_pixel_surfaces(backend_->capabilities().graphics >= Capabilities::Sixel);
	comp_->compose(frame);

	// Overlay tier selection (sections 5.7, 17.3).
	const auto overlays = Overlay::visible_overlays();
	const Capabilities caps = backend_->capabilities();
	const auto gmode = caps.graphics;
	// The terminal's own ground, for both of the sites below that paint one.
	// They took this library's constants instead until 8.250: the fallback by
	// omitting the argument, the rasteriser by carrying the pair as locals.
	// Resolved here, once, because this is where the backend is -- and out of
	// the same Capabilities an application reads, so the compositor cannot
	// hold a different opinion about the terminal from the one the program is
	// shown.
	const TerminalGround ground = TerminalGround::from(caps);
	auto *gfx = dynamic_cast<IGraphicsOutput *>(backend_);

	auto overlay_cell_rect = [&](Overlay *o) {
		return o->covers_terminal()
		    ? QRect(0, 0, frame.cols(), frame.rows())
		    : QRect(int(o->cell_rect().x()), int(o->cell_rect().y()),
		            int(o->cell_rect().width()), int(o->cell_rect().height()));
	};

	const bool software_composite = !overlays.isEmpty() && gfx
	    && (gmode == Capabilities::Sixel || gmode == Capabilities::ITerm2
	        || gmode == Capabilities::Kitty);

	if (!overlays.isEmpty() && !software_composite && gmode != Capabilities::KittyAlpha)
		for (Overlay *o : overlays)                       // fallback: half-blocks
			compose_halfblocks(frame, o->image(), overlay_cell_rect(o), ground);

	QRegion damage = prev_ ? frame.diff(*prev_)
	                       : QRegion(0, 0, frame.cols(), frame.rows());
	// By CONTENT, not by count. This compared frame.images.size() against
	// the previous frame's, which cannot express the case that matters: a
	// picture repainted in place keeps its cell geometry, so the cells under
	// it diff to nothing and the placement count is unchanged -- and the new
	// image was never presented at all. A PixelSurface showing a plot, a
	// meter or a video still simply froze, while both halves of the seam
	// stayed innocent, the compositor having built the right frame and
	// present() being correct about writing one it was never handed.
	const bool images_changed = !prev_ || frame.images != prev_->images;
	// And where they changed, the cells under them are damage. A backend puts
	// a picture over the cells after this diff -- as half blocks, as kitty's
	// placeholders, as sixel -- so what a picture leaves and what it arrives
	// on are the same to diff() before and after. A frame in which only
	// pictures moved was saved by an empty region meaning everything; one
	// that moved some text as well wrote the text and left the old pictures.
	if (prev_ && images_changed) {
		QVector<CellImage> gone = prev_->images, fresh;
		for (const CellImage &ci : frame.images)
			if (!gone.removeOne(ci)) fresh.append(ci);
		// Nothing came or went, and so the order did: any may be on top.
		if (gone.isEmpty() && fresh.isEmpty()) fresh = frame.images;
		const QRect screen(0, 0, frame.cols(), frame.rows());
		for (const CellImage &ci : gone) damage += ci.cell_rect & screen;
		for (const CellImage &ci : fresh) damage += ci.cell_rect & screen;
	}
	// An overlay that went away leaves nothing behind in the CELLS, so it
	// produces no damage and, on its own, would not even reach the branch
	// that talks to the terminal -- while its picture is still on the
	// screen. The count is therefore part of what makes a frame worth
	// sending.
	const bool overlays_retired = int(overlays.size()) < live_overlay_ids_;
	// And the backend's own answer, for the half of "worth sending" the
	// compositor cannot see. A sixel or iTerm2 placement that has stopped
	// moving gets its real pixels back on the next frame the backend is
	// handed -- and that frame carries the same cells as the mosaic it
	// replaces, so both tests above are false and the frame is dropped. The
	// picture then stays coarse until something unrelated repaints: measured
	// as a scroll that ends and never sharpens.
	//
	// The 100 ms idle tick in the constructor is the wakeup, so no timer is
	// added here. It asks for a frame while the window is visible whatever
	// else is happening, which is what it was put there for; what was
	// missing is a reason for that frame to reach the terminal.
	const bool deferred = backend_->deferred_ms() > 0;
	QVector<ShownOverlay> overlays_now;
	for (Overlay *o : overlays)
		overlays_now.append({o->image().cacheKey(), overlay_cell_rect(o), o->z()});
	const bool overlays_changed = overlays_now != shown_overlays_;
	// Nothing on the screen would be different: nothing is sent, on any
	// tier. Overlays used to make every frame one worth sending, so a still
	// one had its whole picture sent by every idle tick, ten a second for as
	// long as it was shown (8.826).
	const bool still = prev_ && damage.isEmpty() && !images_changed
	                && !overlays_retired && !overlays_changed && !deferred
	                && !(software_composite && pixels_ground_ != ground.default_bg);
	// A tick that found the frame it last sent looks again later. Anything
	// else, and anything still owed, is looked at soon.
	if (tick && still) {
		const int next = qMin(idle_.interval() * 2, kIdleLateMs);
		if (next != idle_.interval()) idle_.setInterval(next);
	} else {
		idle_soon();
	}

	if (still) {
		// Only the cursor below, which may have moved by itself.
	} else if (software_composite) {
		// One finished picture, kept between frames and repainted only where
		// the damage says. The placements and overlays are drawn every frame
		// but CLIPPED to the same region: they are composited over cells that
		// may have changed under them, and clipping is what stops that
		// costing the whole screen.
		const QSize want(frame.cols() * cw, frame.rows() * ch);
		QVector<QRect> now_over, was_over = prev_overlays_;
		for (Overlay *o : overlays) now_over.append(overlay_cell_rect(o));
		for (const CellImage &ci : frame.images) now_over.append(ci.cell_rect);
		if (prev_)
			for (const CellImage &ci : prev_->images) was_over.append(ci.cell_rect);
		QRegion pix = pixel_damage(damage, was_over, now_over);
		// A resized grid makes every pixel wrong at once, and there is no
		// previous image to repair -- so the region becomes everything and
		// the buffer is made afresh.
		//
		// A MOVED GROUND IS THE SECOND THING THAT DOES THAT, and until the
		// backend learned to re-ask at a handover there was no way for it to
		// happen, which is why only the size was tested. This buffer is
		// filled with the background and then repainted only where the
		// damage says, so every cell the damage does not reach keeps the old
		// background -- for the rest of the run, the fill being the only
		// thing that writes it. The visible result is a frame in two
		// backgrounds, split along whatever last changed.
		if (pixels_.size() != want || pixels_ground_ != ground.default_bg) {
			pixels_ = QImage(want, QImage::Format_ARGB32_Premultiplied);
			pixels_.fill(ground.default_bg);
			pixels_ground_ = ground.default_bg;
			pix = QRegion(0, 0, frame.cols(), frame.rows());
		}
		const QRect cells_r = pix.isEmpty()
		    ? QRect(0, 0, frame.cols(), frame.rows())
		    : pix.boundingRect();
		// Clipped to what the rasteriser actually painted, not to what it
		// was asked for. It widens the rectangle leftwards to the start of a
		// wide cluster, and clipping to the narrower one would give that
		// column fresh cell pixels with no overlay drawn back over them -- a
		// hole in the overlay one cell wide, on a wide glyph at the left
		// edge of the damage. Asking for the rectangle back is what stops
		// the expansion rule being written in two places.
		const QRect painted =
		    rasterize_into(pixels_, frame, QGuiApplication::font(), cells_r,
		                   ground);
		QImage &px = pixels_;
		QPainter p(&px);
		p.setClipRect(QRect(painted.x() * cw, painted.y() * ch,
		                    painted.width() * cw, painted.height() * ch));
		// Z-ordered, which vector order is not. The ordering lives in
		// paint_placements() rather than here because a check cannot put a
		// placement of its own choosing into a composed frame; that header
		// carries the argument.
		paint_placements(p, frame.images, cw, ch);
		for (Overlay *o : overlays) {
			const QRect r = overlay_cell_rect(o);
			p.drawImage(QRect(r.x() * cw, r.y() * ch, r.width() * cw, r.height() * ch),
			            o->image());
		}
		p.end();
		// A sixel that reaches the last row scrolls the screen
		// (sixel_rows.h), so what is there goes out as cells: its text, with
		// the pictures over it in half blocks.
		const int cell_h = caps.cell_px.isValid() && caps.cell_px.height() > 0
		    ? caps.cell_px.height() : ch;
		const int pixel_rows = gmode == Capabilities::Sixel
		    ? sixel_rows(frame.rows(), cell_h) : frame.rows();
		const QRect low(0, pixel_rows, frame.cols(), frame.rows() - pixel_rows);
		if (pix.isEmpty()) pix = QRegion(0, 0, frame.cols(), frame.rows());
		if (pix.intersects(low)) {
			CellBuffer cells = frame;
			cells.images.clear();
			for (const CellImage &ci : frame.images) {
				const QRect part = ci.has_clip ? low & ci.clip : low;
				compose_halfblocks(cells, ci.pixmap.toImage(), ci.cell_rect,
				                   ground, true, part);
			}
			for (Overlay *o : overlays)
				compose_halfblocks(cells, o->image(), overlay_cell_rect(o),
				                   ground, true, low);
			backend_->present(cells, pix & low);
		}
		pix -= low;
		if (!pix.isEmpty()) gfx->present_pixels(px, pix);
	} else {
		backend_->present(frame, damage);
		if (gmode == Capabilities::KittyAlpha && gfx) {   // terminal-blended alpha
			int id = 0;
			for (Overlay *o : overlays)
				gfx->present_overlay(id++, o->image(),
				                    overlay_cell_rect(o).topLeft(),
				                    qMax(1, o->z()));
			// And retire the ids that are no longer used. The id IS the
			// index in the z-sorted list, so a shrinking list leaves a tail
			// of placements the terminal is still showing -- measured on a
			// screen capture: an overlay presented and then dropped stayed
			// on the terminal at full size for as long as the program ran.
			// clear_overlay() has existed since the tier was written and
			// had no caller anywhere, which is the shape this project has
			// now met three times.
			for (int stale = id; stale < live_overlay_ids_; ++stale)
				gfx->clear_overlay(stale);
			live_overlay_ids_ = id;
		}
	}
	// The shape comes from the compositor rather than being decided here.
	// It was a literal Bar-or-Hidden written inline, which is the whole
	// reason CursorShape::Block and ::Underline had no producer anywhere in
	// the tree: the only chooser in qtty could not express them. The
	// compositor has the focus widget and so can answer; this has the
	// backend and cannot.
	backend_->set_cursor(comp_->cursor_cell(), comp_->cursor_shape());
	prev_ = std::make_unique<CellBuffer>(frame);
	// Beside prev_, and for the same reason: the next frame's damage cannot
	// be computed from this one's geometry alone.
	prev_overlays_.clear();
	for (Overlay *o : overlays) prev_overlays_.append(overlay_cell_rect(o));
	shown_overlays_ = overlays_now;
	since_last_.restart();
}

} // namespace Qtty
