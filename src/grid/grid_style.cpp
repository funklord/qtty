// src/grid/grid_style.cpp -- GridMetrics, GridStyle, focus ownership (sections 5.3-5.5).
#include "../runtime/frame_request.h"
#include "qtty/grid.h"
#include <QLoggingCategory>
#include "qtty/delegate.h"
#include "qtty/paint.h"
#include "qtty/runtime.h"          // keyboard_conventions(), for the tip below
#include "qtty/application.h"      // terminal_focused(), for the focus mark
#include "../cell_geometry.h"
#include "../core/bidi.h"
#include "../type_name.h"
#include "../window_title.h"
#include "../standard_icons.h"
#include "../runtime/input_state.h"
#include "../runtime/late_font.h"
#include "../runtime/hover.h"      // lift_cells(), for a drop onto an item
// QAction, which this file uses through QToolButton::defaultAction() and had
// never included. It compiled because something else drags it in -- and that
// is luck rather than a fact about this file: Qt 6 MOVED QAction from
// QtWidgets to QtGui, which is exactly the kind of reorganisation that
// changes what a header brings with it. Found by building against Qt 5.15,
// where nothing here drags it in and the type is incomplete at the point of
// use. Including what the file uses is right on every version and is not a
// position on which versions are supported (section 8.1).
#include <QPointer>
#include <QFocusEvent>
#include <QStatusTipEvent>
#include <QAction>
#include <QApplication>
#include <QFileDialog>
#include <QFontDatabase>
#include <QLayout>
#include <QFormLayout>
#include <dlfcn.h>
#include <typeinfo>
#include <QStyleFactory>
#include <QStyleOption>
#include <QStyleOptionButton>
#include <QStyleOptionComboBox>
#include <QStyleOptionSpinBox>
#include <QAbstractSpinBox>
#include <QPainter>
#include <QHash>
#include <QIconEngine>
#include <QPixmapCache>
#include <QAbstractItemView>
#include <QItemDelegate>
#include <QComboBox>
#include <QCommandLinkButton>
#include <QDial>
#include <QMouseEvent>
#include <QProgressBar>
#include <QStylePainter>
#include <QTextBoundaryFinder>
#include <QSpinBox>
#include <QLabel>
#include <QLineEdit>
#include <QMdiSubWindow>
#include <QtMath>
#include <QTextDocumentFragment>
#include <QTextDocument>          // Qt::mightBeRichText(), before Qt 6
#include <QToolButton>
#include <QToolBar>
#include <QWidget>
#include <QCoreApplication>
#include <QFontMetricsF>
#include <QFontInfo>
#include <QRawFont>
// For CE_Splitter, which asks the handle's neighbours whether they draw
// their own edges before drawing one of its own.
#include <QSplitter>
#include <QSplitterHandle>
#include <QFrame>
#include <QHeaderView>
// For polish(), which takes Qt's size grip out of a status bar.
#include <QStatusBar>
#include <QMainWindow>
#include <QDockWidget>
#include <QTableView>
#include <utility>
#include <QTreeView>

// A font, a cell or a geometry the grid refused.
namespace {
Q_LOGGING_CATEGORY(lc_grid, "qtty.grid", QtInfoMsg)
}

namespace Qtty {

// What a tool button actually shows: its icon's glyph, its text, or both.
// Built in one place because sizeFromContents() and drawComplexControl() must
// agree exactly -- a label measured without the glyph is drawn into a box one
// cell too narrow, and the elide would then eat the last letter rather than
// the thing that did not fit.
// ---- standard icons that keep their identity (standard_icons.h) --------
//
// A registry of the pixmaps this style's own icons produced, keyed by
// cacheKey -- which is exactly what a placement carries.
//
// BOUNDED, AND IT TURNS OVER WHOLESALE. A placement's key is resolved in the
// frame that made it, so only recent entries can ever be wanted; and a cache
// that only grows is the shape this project has paid for twice, in 16,739
// temporary files and in 693 GB of orphaned logs. Past the cap the whole map
// goes rather than half of it, because evicting the oldest needs an order
// this does not otherwise keep, and losing identity degrades to exactly the
// state before this existed -- a pixmap nobody can name.
//
// The cap is the deferral's, 256, for no better reason than that this
// project already chose that number once for a buffer of recent things and a
// second arbitrary number is worse than a shared one.
namespace {
constexpr int kMaxNotedIcons = 256;
QHash<quint64, int> g_noted_icons;
int g_forgotten_icons = 0;
}

void note_standard_icon(quint64 key, int which) {
	if (g_noted_icons.size() >= kMaxNotedIcons) {
		g_forgotten_icons += g_noted_icons.size();
		g_noted_icons.clear();
	}
	g_noted_icons.insert(key, which);
}

int standard_icon_of(quint64 key) {
	return g_noted_icons.value(key, -1);
}

int standard_icons_noted() { return g_noted_icons.size(); }
int standard_icons_forgotten() { return g_forgotten_icons; }

namespace {

// AN ICON THAT RENDERS AT THE SIZE IT WAS ASKED FOR, which Qt's own standard
// icons do not. A QIcon never scales PAST its largest available pixmap:
// measured 2026-10-21, SP_MessageBoxWarning offers 32x32 and nothing else on
// Qt 5.15.15, so pixmap(38) came back 32 -- and 38 is what
// PM_MessageBoxIconSize answers, two whole rows. The message box therefore
// asked for 2 rows of icon, was given 1.68, and its dialog came out 51 px:
// 2.68 rows, which 8.466 had to make the height check step over. Qt 6.8.2
// offers 16, 32 and 128 and honours 38, which is why this only ever showed
// on one version.
//
// So the engine takes whatever the base style will give and draws it into
// the requested rectangle itself. Scaling a 32-pixel icon to 38 is a blur
// nobody will see at this size on a character grid, and a dialog that is a
// whole number of rows tall is the thing being bought.
//
// AND IT IS THE MINT POINT, which is the other half and the reason the
// override exists at all. See standard_icons.h.
class GridIconEngine : public QIconEngine {
public:
	GridIconEngine(QStyle::StandardPixmap which, QIcon base)
	    : which_(which), base_(std::move(base)) {}

	// A CLONE KEEPS WHAT IT HAS RENDERED. Dropping the cache here made a
	// copy of an icon render afresh, which costs a render and mints a
	// second identity for the same picture -- and Qt clones on paths that
	// are not obvious from the call site, so the cheap assumption that a
	// clone is rare is not one to rest on.
	QIconEngine *clone() const override {
		return new GridIconEngine(*this);
	}

	// EXACTLY WHAT WAS ASKED, which is what an engine that renders at any
	// size should report: QIcon asks this before asking for the pixmap, and
	// a smaller answer is the engine declaring a cap it does not have.
	//
	// It is NOT, measured, what decides the size that arrives. Halving this
	// changed nothing a message box could see -- a sabotage of it reported
	// "the named check PASSED against broken code" -- so QIcon does not
	// resize the engine's answer down to it on that path. The size the
	// pixmap is BUILT at below is the lever, and that is what the entry
	// defending this sabotages. Said here because the obvious guess was
	// wrong and the next reader will make it too.
	QSize actualSize(const QSize &size, QIcon::Mode, QIcon::State) override {
		return size;
	}

	void paint(QPainter *p, const QRect &rect, QIcon::Mode mode,
	           QIcon::State state) override {
		p->drawPixmap(rect, pixmap(rect.size(), mode, state));
	}

	// CACHED PER SIZE, MODE AND STATE, which is what the engine is
	// described as doing and what QPixmapIconEngine did for the icons this
	// replaces. Without it one QIcon asked twice rendered twice and minted
	// two identities -- measured, the suite's own info line read "asked
	// twice DISAGREES" -- which wastes a render, churns the registry, and
	// loses a property the icons had before this existed.
	QPixmap pixmap(const QSize &size, QIcon::Mode mode,
	               QIcon::State state) override {
		const Asked k{size, mode, state};
		if (const auto it = cache_.constFind(k); it != cache_.constEnd())
			return it.value();
		QPixmap out(size);
		if (size.isEmpty()) return out;
		out.fill(Qt::transparent);
		const QPixmap src = base_.pixmap(size, mode, state);
		if (!src.isNull()) {
			const QPixmap fit = src.size() == size
			    ? src
			    : src.scaled(size, Qt::KeepAspectRatio,
			                 Qt::SmoothTransformation);
			QPainter p(&out);
			p.drawPixmap((size.width() - fit.width()) / 2,
			             (size.height() - fit.height()) / 2, fit);
		}
		// Noted even when the base gave nothing: an empty icon this style
		// minted is still one it can name, and a caller asking what a
		// transparent placement was should get an answer rather than a
		// silence it cannot tell from somebody else's pixmap.
		note_standard_icon(quint64(out.cacheKey()), int(which_));
		cache_.insert(k, out);
		return out;
	}

private:
	// What a caller asked for, as one key. An engine is cloned per QIcon
	// copy, so the cache lives and dies with the icon and needs no bound of
	// its own: a QIcon asks for a handful of sizes in its life.
	struct Asked {
		QSize size;
		QIcon::Mode mode;
		QIcon::State state;
		bool operator==(const Asked &o) const {
			return size == o.size && mode == o.mode && state == o.state;
		}
	};
	// Qtty::HashSeed, because the two Qts want different signatures here and
	// qt_compat.h is where this tree keeps that. See there for what it cost
	// to find out.
	friend Qtty::HashSeed qHash(const Asked &a, Qtty::HashSeed seed = 0) {
		return Qtty::hash_multi(seed, a.size.width(), a.size.height(),
		                        int(a.mode), int(a.state));
	}
	QStyle::StandardPixmap which_;
	QIcon base_;
	QHash<Asked, QPixmap> cache_;
};

} // namespace

// A rectangle no caller can read wrongly. QCommonStyle insets by
// PM_DefaultFrameWidth -- a whole CELL here against Fusion's one pixel -- on
// all four sides, so on a widget too small to hold it the subtraction goes
// past zero and the answer comes back with a negative dimension.
//
// A negative dimension is not merely unhelpful, it LIES ABOUT ITS AREA:
// -12 by -5 multiplies to a positive 60, which is the trap 8.474 fixed in
// CellBuffer from the other end. isEmpty() is already true for such a rect,
// so nothing reads it as space; what a caller can read wrongly is the
// numbers.
//
// BOTH rect surfaces funnel through this. subElementRect() and
// subControlRect() each wrap a helper that computes the answer, and the
// wrapper is the only place it is clamped. The first attempt put the clamp
// at the final return of subElementRect() instead, and the two branches
// that correct a case of their own returned before reaching it: 16 of 18
// invalid rects corrected, 2 left.
//
// AND THE PER-SITE SHAPE FAILED A SECOND TIME before it was given up. The
// complex side became a wrapper at 8.477, and the sub-element side was left
// as a clamp per `return` with every branch correct by its own reasoning.
// 8.576 is what that cost: an arm added later answered a check indicator
// reaching one cell outside a narrow item, under a comment here that said
// every exit was covered. Nobody can audit "every exit" on each edit and a
// compiler will not do it either, so neither surface asks them to.
//
// AND IT IS INSIDE THE THING IT DESCRIBES, which is a second question and
// was a second fault. A rect can be positive, clear of its neighbours and
// still name cells the widget does not own: measured 2026-10-22, a check box
// and a radio button narrower than three cells answered a 30-pixel
// indicator and a 30-pixel click rect, and a group box narrower than five
// placed its indicator, its title and its CONTENTS outside itself -- the
// last of which is what QGroupBox turns into its contents margins, so the
// children of a narrow box are laid out past its own edge.
//
// CLIPPED rather than declined, deliberately. Declining a part that will not
// fit is a judgement about what a narrow control should SHOW -- 8.470's
// "chrome goes where chrome fits", which that entry records as a convention
// change and the copyright holder's rather than a fix. Clipping changes no
// picture at all, the paint device already clipping to the widget, and makes
// the rect say what the widget actually has.
//
// The option's own rect is the bound, and an empty one is left alone: a
// caller that passed no rect is not asking to be clipped to nothing.
static QRect valid_rect(const QRect &r, const QStyleOption *opt = nullptr) {
	const QRect c(r.x(), r.y(), qMax(0, r.width()), qMax(0, r.height()));
	if (!opt || opt->rect.isEmpty()) return c;
	return c.intersected(opt->rect);
}

// How many cells of border a combo box can afford. Read by subControlRect()
// and by drawComplexControl() from this one place, for the reason
// tool_button_label() below exists: the arrow is drawn where the hit test
// says it is, so the two must agree exactly or a click lands on the frame.
//
// A combo needs a cell for its value and a cell for its arrow. The two
// border cells are what yield when the width cannot hold all four, which is
// the choice this style already makes for setFrame(false) -- the arrow stays,
// because a combo with no arrow would not read as a combo, and the border is
// what moves.
//
// It had no floor at all before, and below four cells the arrow marched left
// out of its own rectangle. Measured 2026-10-20 on an editable combo, in
// CELLS from the left:
//
//     width   arrow rect   what a click reached
//     1 cell  -1..0        the frame, the field being outside the widget
//     2 cells 0..0         the opening bracket's cell
//     3 cells 1..1         THE FIELD'S ONLY CELL -- so clicking the value
//                          opened the popup and there was no edit region
//     4 cells 2..2         correct, and the first width that was
//
// The three-cell case is the one that cost something: an editable combo
// there had nowhere a click could place a cursor.
static int combo_edge_cells(const QStyleOption *opt, int width_px) {
	const auto *cb = qstyleoption_cast<const QStyleOptionComboBox *>(opt);
	const int cw = GridMetrics::cw();
	const int want = (!cb || cb->frame) ? 1 : 0;
	return width_px >= (2 * want + 2) * cw ? want : 0;
}

// How a spin box's cells are divided, read by subControlRect() and by
// drawComplexControl() from this one place -- combo_edge_cells()'s reason
// above, and the spin box is the control that lesson was NOT applied to.
//
// 8.472 measured its arrows overlapping the field below five cells and left
// it there, on the ground that "which arrow a three-cell spin box should
// keep is a decision rather than a transliteration". It is not a decision:
// the arithmetic in that sentence was wrong. Five cells hold two borders, a
// value and two arrows; collapsing the borders leaves THREE, and three is a
// value and two arrows exactly. Measuring the feared cost dissolved the
// question instead of answering it.
//
// What the unfloored version actually produced, measured 2026-10-21 in cells
// from the left of a framed spin box with buttons:
//
//     width   up      down    field   what was drawn
//     1 cell  -2..-1  -1..0   1..1    both arrows OUTSIDE the widget
//     2 cells -1..0   0..0    1..1    up outside, down on the value's cell
//     3 cells 0..0    1..1    1..1    up over the OPENING BRACKET, down
//                                     sharing the value's only cell
//     4 cells 1..1    2..2    1..2    up sharing a cell with the value,
//                                     and painted over by it
//
// Two orders of yielding, and both are already settled in this file rather
// than chosen here. THE BORDERS GO FIRST, which is combo_edge_cells()'s
// rule -- "the border is what moves". THEN THE ARROWS, which is the scroll
// bar's: at one cell it "gives the cell to the thumb and declines both
// arrows", because the keyboard steps the control at every width and an
// affordance a click cannot reach is a trap rather than a hint. A spin box
// whose value cannot be READ is the worse failure of the two, which 8.473
// paid for.
struct SpinCells { int edge; int arrows; };

static SpinCells spin_cells(const QStyleOption *opt, int cells) {
	const auto *sb = qstyleoption_cast<const QStyleOptionSpinBox *>(opt);
	const int want_edge = (!sb || sb->frame) ? 1 : 0;
	const int want_arrows =
	    (!sb || sb->buttonSymbols != QAbstractSpinBox::NoButtons) ? 2 : 0;
	// In CELLS rather than pixels, unlike the combo's helper, because the
	// drawing site below already works in cells and the rect site has the
	// width to divide. One conversion either way, and this is the side that
	// cannot round twice.
	const int edge = cells >= 2 * want_edge + want_arrows + 1 ? want_edge : 0;
	const int arrows = cells - 2 * edge >= want_arrows + 1 ? want_arrows : 0;
	return { edge, arrows };
}

// Underlines the mnemonic of a label just written at (x, y): character
// `index` of `full`, where eliding left it. By the CELL that character
// landed on, which is not its index once a wide cluster stands before it or
// a right-to-left label has put it somewhere else. "\u6587\u4ef6(&F)",
// the usual form of a Chinese or Japanese menu, marked the second half of a
// character two cells before its letter.
static void mark_mnemonic(CellPaintDevice *dev, int x, int y,
                          const QString &shown, const QString &full, int index,
                          Qt::LayoutDirection direction) {
	const int cell = cell_of_index(shown, full, index, direction);
	if (cell >= 0 && dev->buffer().writable(x + cell, y))
		dev->buffer().at(x + cell, y).attrs |= Attr::Underline;
}

// A mark for one of Qt's own standard icons on a button that has no words, or
// nothing. Only what a button does: the severity icons are section 0b's, and
// a folder or a disk says what a thing is.
static QString standard_mark(const QIcon &icon, Qt::LayoutDirection dir) {
	if (icon.isNull()) return QString();
	const bool rtl = dir == Qt::RightToLeft;
	switch (standard_icon_of(quint64(icon.pixmap(QSize(16, 16)).cacheKey()))) {
	case QStyle::SP_MediaPlay:           return QStringLiteral("►");
	case QStyle::SP_MediaPause:          return QStringLiteral("‖");
	case QStyle::SP_MediaStop:           return QStringLiteral("■");
	case QStyle::SP_MediaSkipForward:
	case QStyle::SP_MediaSeekForward:    return QStringLiteral("»");
	case QStyle::SP_MediaSkipBackward:
	case QStyle::SP_MediaSeekBackward:   return QStringLiteral("«");
	case QStyle::SP_TitleBarMinButton:   return QStringLiteral("_");
	case QStyle::SP_TitleBarMaxButton:   return QStringLiteral("□");
	case QStyle::SP_TitleBarNormalButton: return QStringLiteral("▫");
	case QStyle::SP_TitleBarCloseButton:
	case QStyle::SP_DockWidgetCloseButton:
	case QStyle::SP_BrowserStop:         return QStringLiteral("✕");
	case QStyle::SP_BrowserReload:       return QStringLiteral("↻");
	case QStyle::SP_ArrowUp:
	case QStyle::SP_FileDialogToParent:  return QStringLiteral("▴");
	case QStyle::SP_ArrowDown:           return QStringLiteral("▾");
	case QStyle::SP_ArrowLeft:           return QStringLiteral("◂");
	case QStyle::SP_ArrowRight:          return QStringLiteral("▸");
	case QStyle::SP_ArrowBack:           return rtl ? QStringLiteral("▸") : QStringLiteral("◂");
	case QStyle::SP_ArrowForward:        return rtl ? QStringLiteral("◂") : QStringLiteral("▸");
	default:                             return QString();
	}
}

// A tool tip as a name for what it is of: its first line, and the words of it
// where it is written in HTML. Qt Creator's were `[<div style="w]`.
static QString tip_words(const QString &tip) {
	const QString plain = Qt::mightBeRichText(tip)
	    ? QTextDocumentFragment::fromHtml(tip).toPlainText() : tip;
	return plain.trimmed().section(QLatin1Char('\n'), 0, 0).trimmed();
}

static QString tool_button_label(const QStyleOptionToolButton *tb, const QWidget *w) {
	// A button whose whole content is an ARROW -- the scroll and navigation
	// buttons Qt builds, and any QToolButton given an arrowType -- rendered
	// as an empty pair of brackets: it has no text and no icon, and nothing
	// here asked what kind of arrow it was. Answered in the label helper
	// rather than at the drawing site so that sizeFromContents() measures the
	// same string that gets drawn, which is what the tool button's menu
	// marker had to be taught separately.
	if (tb->features & QStyleOptionToolButton::Arrow) {
		switch (tb->arrowType) {
		case Qt::UpArrow:    return QStringLiteral("▴");
		case Qt::DownArrow:  return QStringLiteral("▾");
		case Qt::LeftArrow:  return QStringLiteral("◂");
		case Qt::RightArrow: return QStringLiteral("▸");
		default:             break;
		}
	}
	// A dock widget's title buttons, which carry no text and no icon this
	// style can reach -- so they came out as two identical empty brackets, a
	// close and a float that could not be told apart. They DO carry Qt's own
	// object names, which is identity read from the widget rather than from a
	// picture: the same shape as the arrowType case above, and the reason this
	// is not the iconography question it was filed as. The close mark is the
	// one PE_IndicatorTabClose already chose for a button drawn as a pixmap
	// that said nothing about what pressing it does.
	if (w) {
		const QString n = w->objectName();
		if (n == QLatin1String("qt_dockwidget_closebutton"))
			return QStringLiteral("✕");
		if (n == QLatin1String("qt_dockwidget_floatbutton"))
			return QStringLiteral("↗");
		const bool rtl = tb->direction == Qt::RightToLeft;
		// THE FILE DIALOG'S SIX, which carry a tool tip and a picture, and
		// are two cells wide because the dialog fixes their size. The tip is
		// what an icon-only button shows here and two cells of it is
		// nothing: the bar read `B...FP...C...L...D...` in every program that
		// opens a file. Marks instead, for this dialog alone -- the names
		// are Qt's but ordinary enough that an application may use one.
		if (qobject_cast<const QFileDialog *>(w->window())) {
			if (n == QLatin1String("backButton"))
				return rtl ? QStringLiteral("▸") : QStringLiteral("◂");
			if (n == QLatin1String("forwardButton"))
				return rtl ? QStringLiteral("◂") : QStringLiteral("▸");
			if (n == QLatin1String("toParentButton"))
				return QStringLiteral("▴");
			if (n == QLatin1String("newFolderButton"))
				return QStringLiteral("+");
			if (n == QLatin1String("listModeButton"))
				return QStringLiteral("∷");
			if (n == QLatin1String("detailModeButton"))
				return QStringLiteral("≡");
		}
		// A TOOLBAR'S EXTENSION BUTTON, which is the third widget along in
		// this family and the one where the cost is highest. It appears when
		// a toolbar's actions do not fit and holds every one that did not --
		// measured, a five-action toolbar at twelve cells shows two and puts
		// three behind this button -- so it is the only route to them, and
		// it drew NOTHING. Not the empty bracket pair the dock and calendar
		// buttons gave: `PM_ToolBarExtensionExtent` is one cell, which is
		// too narrow for the brackets, so an empty label left an empty cell
		// and a terminal user had no way to know the three actions existed.
		//
		// On a terminal an overflowing toolbar is the ORDINARY case rather
		// than an edge one, which is what makes this worth a mark: eighty
		// columns and five text actions overflow at once, where a desktop
		// window is wide enough that most users never see the button.
		//
		// Reached by objectName for the reason the calendar's arrows are:
		// this Qt gives the button a PIXMAP and leaves arrowType at NoArrow,
		// so `features` carries no Arrow bit and the branch above cannot see
		// it. Measured -- arrowType 0, features 0x0, text empty, icon
		// present.
		//
		// The direction follows the toolbar, matching the vocabulary the
		// rest of this function uses: a horizontal bar overflows to the
		// right and a vertical one downwards.
		if (n == QLatin1String("qt_toolbar_ext_button")) {
			const auto *bar =
			    qobject_cast<const QToolBar *>(w->parentWidget());
			return bar && bar->orientation() == Qt::Vertical
			    ? QStringLiteral("▾")
			    : tb->direction == Qt::RightToLeft ? QStringLiteral("◂")
			                                       : QStringLiteral("▸");
		}
		// And a MENU BAR'S, the same button for the same reason: one cell
		// wide, the way to every menu that did not fit, and drawn as the
		// closing half of an empty pair of brackets.
		if (n == QLatin1String("qt_menubar_ext_button"))
			return tb->direction == Qt::RightToLeft ? QStringLiteral("◂")
			                                        : QStringLiteral("▸");
	}
	QString text = strip_mnemonic(tb->text);
	// An icon-only action, which is the common toolbar shape and had nothing
	// to draw: SH_ToolButtonStyle is pinned to text-only because a terminal
	// draws no icon, so an action carrying only a picture carried nothing at
	// all. Measured on a four-action toolbar -- "[Cut]" and "[Find]" rendered
	// and the two icon-only actions occupied four cells between them and drew
	// nothing.
	//
	// The tool tip is where such an action already keeps its words: it is
	// what Qt shows on hover, what a screen reader announces, and what an
	// application has therefore already written. A word beats the letter
	// design.md's Compact::IconsToLetters asks for, and it costs the
	// application nothing new -- which is why this is unconditional rather
	// than a hint. section 8 records that divergence.
	if (text.isEmpty() && w) {
		text = tip_words(w->toolTip());
		if (text.isEmpty()) {
			if (auto *btn = qobject_cast<const QToolButton *>(w))
				if (QAction *a = btn->defaultAction()) text = tip_words(a->toolTip());
		}
		text = strip_mnemonic(text);
	}
	const QString glyph = glyph_for(w, tb->icon);
	// Neither words nor a glyph of the application's: an icon alone, which
	// drew an empty pair of brackets -- play, minimise and close in snurra
	// (8.832). A mark where it is one of Qt's own icons, and otherwise the
	// name a screen reader would give it, which is there for just this.
	if (text.isEmpty() && glyph.isEmpty()) {
		text = standard_mark(tb->icon, tb->direction);
		if (text.isEmpty() && w) text = strip_mnemonic(w->accessibleName());
	}
	if (glyph.isEmpty()) return text;
	if (text.isEmpty()) return glyph;
	return glyph + QLatin1Char(' ') + text;
}

// The words of a push button with none, by the same order: its tool tip, a
// mark, the name a screen reader gives it.
static QString push_button_label(const QStyleOptionButton *b, const QWidget *w) {
	QString text = strip_mnemonic(b->text);
	if (!text.isEmpty() || b->icon.isNull()) return text;
	if (w) text = strip_mnemonic(tip_words(w->toolTip()));
	if (text.isEmpty()) text = standard_mark(b->icon, b->direction);
	if (text.isEmpty() && w) text = strip_mnemonic(w->accessibleName());
	return text;
}

// A BUTTON WITH A PICTURE AND NOTHING ELSE SHOWS THE PICTURE, between its
// brackets. Qt's imagecomposition and diagramscene examples choose images
// and shapes by such buttons and each was "[]". The size is the icon size the
// button was given, in cells: two by one for a toolbar's sixteen pixels.
// No size at all is the common case, PM_ToolBarIconSize being nothing here.
static QSize icon_size(const QSize &asked) {
	const int ch = GridMetrics::ch();
	return asked.isEmpty() ? QSize(ch, ch) : asked;
}
static QSize icon_cells(const QSize &given) {
	const QSize asked = icon_size(given);
	return QSize(qMax(2, qRound(asked.width() / double(GridMetrics::cw()))),
	             qMax(1, qRound(asked.height() / double(GridMetrics::ch()))));
}

QPixmap icon_on_ground(const QPixmap &pm, const QPalette &palette, const Cell *cell) {
	const Capabilities can = capabilities();
	if (pm.isNull() || !can.background_known || !pm.hasAlphaChannel()) return pm;
	int under = qGray(can.background.rgb());
	if (cell && cell->attrs.testFlag(Attr::Reverse))
		under = cell->fg.kind() == Color::Default && can.foreground_known
		    ? qGray(can.foreground.rgb()) : cell->fg.luminance(true);
	else if (cell && cell->bg.kind() != Color::Default)
		under = cell->bg.luminance(false);
	const QColor ground = palette.color(QPalette::Button);
	// Kept, since a list asks this of each picture in each frame.
	const QString key = QStringLiteral("qtty-icon-%1-%2-%3")
	    .arg(pm.cacheKey()).arg(under).arg(ground.rgba());
	QPixmap out;
	if (QPixmapCache::find(key, &out)) return out;
	const QImage img = pm.toImage().scaled(16, 16)
	                     .convertToFormat(QImage::Format_ARGB32);
	int seen = 0, inked = 0;
	for (int y = 0; y < img.height(); ++y)
		for (int x = 0; x < img.width(); ++x) {
			const QRgb v = img.pixel(x, y);
			// What shows is as strong as it is laid on: a disabled icon is
			// a dark one at half strength. A soft shadow is no ink at all.
			if (qAlpha(v) < 64) continue;
			++inked;
			if (qAbs(qGray(v) - under) * qAlpha(v) >= 48 * 255) ++seen;
		}
	out = pm;
	if (seen * 4 < inked) {
		qCDebug(lc_grid, "an icon of %dx%d pixels, %d of 256 seen on the ground"
		        " it is on, gets %s behind it", pm.width(), pm.height(), seen,
		        qPrintable(ground.name()));
		out = QPixmap(pm.size());
		out.setDevicePixelRatio(pm.devicePixelRatio());
		out.fill(ground);
		QPainter(&out).drawPixmap(0, 0, pm);
	}
	QPixmapCache::insert(key, out);
	return out;
}

// Draws it in `box`, whole cells of the widget in its own pixels.
static void draw_button_icon(QPainter *p, const QStyleOption *opt, const QIcon &icon,
                             const QSize &given, const QRect &box) {
	if (box.width() < 1 || box.height() < 1) return;
	const QSize asked = icon_size(given);
	const bool on = opt->state & QStyle::State_On;
	const QPixmap pm = icon_on_ground(
	    icon.pixmap(asked, opt->state & QStyle::State_Enabled ? QIcon::Normal
	                                                          : QIcon::Disabled,
	                on ? QIcon::On : QIcon::Off), opt->palette);
	if (pm.isNull()) return;
	p->save();
	p->setClipRect(box, Qt::IntersectClip);
	p->drawPixmap(decoration_rect(box, pm, asked), pm);
	p->restore();
}

static int s_cw = 8, s_ch = 16;
int GridMetrics::cw() { return s_cw; }
int GridMetrics::ch() { return s_ch; }
// A CELL IS A POSITIVE NUMBER OF PIXELS, and a non-positive one is refused
// rather than stored. This is public API -- setup() is its caller but nothing
// stops an application from calling it -- and the whole library divides by
// these two numbers. Measured 2026-10-21 with
// `grep -rE '[/%] *(GridMetrics::)?c[wh]\b' src include`: 83 divisions and
// modulos, on 67 lines across eight files, one of them a public header.
// Guarding 83 sites against a value that is never legitimate is the wrong
// half to defend.
//
// So a zero was not a bad answer, it was a CRASH. Measured 2026-10-21: after
// set(0, 0), set(0, 19) or set(10, 0), is_aligned() divides by zero and the
// process dies on SIGFPE before anything renders. A negative pair survives
// and answers nonsense instead -- cells(2, 2) came back -20x-38, and
// is_aligned() said TRUE of a rectangle aligned to nothing, which is the
// worse of the two because it is a wrong answer rather than a stop.
//
// Refused rather than clamped to one, which is the idiom this library
// already uses for a degenerate size: the ANSI backend refuses one at both
// of its doors, FrameScheduler refuses a zero-cell terminal, and
// CellBuffer refuses a negative one since 8.474. A one-pixel cell would be
// an invention; keeping the cell that was working is not.
//
// And said rather than swallowed, because a diagnostic that vanishes
// without trace is the opposite defect. The warning goes through this
// library's own deferring handler, so it reaches a terminal when one is
// given back rather than onto a frame.
void GridMetrics::set(int cw, int ch) {
	if (cw <= 0 || ch <= 0) {
		qCWarning(lc_grid, "qtty: a cell of %dx%d was refused -- a cell is a positive"
		         " number of pixels, so %dx%d is kept", cw, ch, s_cw, s_ch);
		return;
	}
	s_cw = cw;
	s_ch = ch;
}

// A QPointer, for the reason InputRouter gives for `grab_` and `hovered_`: a
// widget can be destroyed while something still points at it. This is
// process-wide state refreshed only on input, so the gap it has to survive is
// a widget destroyed by something that is NOT input -- a timer, a network
// reply, an application closing a dialog of its own accord -- and
// FrameScheduler's idle tick exists precisely to render in that window. A
// bare pointer never crashed here, because every use is a comparison rather
// than a dereference; what it could do is quieter, and worse for being
// quiet. Qt reuses heap addresses, so a new widget landing where the old one
// was compares EQUAL and draws itself focused while focus is elsewhere.
//
// It also makes the public accessor honest: focusWidget() answers null once
// the widget is gone, rather than a pointer its caller must not follow.
static QPointer<QWidget> s_focus;
QWidget *focusWidget() { return s_focus.data(); }
// Who was last sent a FocusIn, by this or by Qt. A window shown before the run
// is active to Qt, which then sends the events itself at setFocus(), and a
// field was told twice that it had lost the focus.
static QPointer<QWidget> s_told;
void note_focus_told(QWidget *now) { s_told = now; }
// Setting focus DELIVERS the two events Qt's platform layer would have
// delivered, because nothing else will. Qt sends a QFocusEvent only for an
// ACTIVE window and no qtty window ever activates -- every one carries
// WA_DontShowOnScreen (F4) -- so focusInEvent() and focusOutEvent() never ran
// anywhere, and neither did anything Qt builds on them.
//
// The one that costs an application most is QLineEdit::editingFinished(),
// which Qt emits from focusOutEvent: measured, a form only ever heard about a
// field the user pressed Return in, because Return reaches the signal by
// another path. An item view's inline editor is the same fault with a worse
// ending -- QAbstractItemView closes an editor when it loses focus, so the
// editor stayed open on a row the user had left and the edit was never
// committed.
//
// This is the same sentence runtime.h already writes about this library:
// InputRouter owns everything the platform layer would normally own. Focus
// was on that list and only half of it was being done -- the model was kept
// and the notifications were not.
//
// THE LIMIT, which is real and is better written here than rediscovered: this
// restores DELIVERY, not the predicate. QWidget::hasFocus() reads Qt's own
// focus_widget, which is only set for an active window, so it still answers
// false inside a synthetic focusInEvent(). Qtty::focusWidget() is the answer
// to "who has focus" and remains so.
//
// s_focus is assigned BEFORE the events go out, so a handler that moves focus
// again re-enters with the new value already in place and the equality guard
// above stops the recursion rather than the stack.
// Whether the tip now on the status bar is one this put there. An empty tip
// CLEARS whatever the bar holds, so it is sent only to take back a tip of
// our own -- never over a message the application itself wrote.
static bool s_tip_shown = false;

void set_focus_widget(QWidget *w, Qt::FocusReason reason) {
	QWidget *const before = s_focus.data();
	if (before == w) return;
	s_focus = w;
	// A QPointer HELD ACROSS THE FocusOut, because delivering that event is
	// this function's whole purpose and it RUNS THE APPLICATION -- which may
	// destroy the widget that is about to be sent the FocusIn.
	//
	// The comment above s_focus says what the FocusOut buys: Qt sends a
	// QFocusEvent only for an ACTIVE window and no qtty window ever
	// activates, so QLineEdit::editingFinished() never fired and a form only
	// ever heard about the field the user pressed Return in. An
	// editingFinished slot that rebuilds or clears a form is ordinary Qt, so
	// the sequence is one a person performs by pressing Tab: focus is in
	// field A, it moves to field B, A's slot rebuilds the form, and the
	// widgets it rebuilt -- B among them -- are gone by the time the line
	// below sends B its FocusIn. What every caller hands in is a widget the
	// application owns and may delete -- eleven of input_router.cpp's
	// fifteen call sites pass a `focusWidget()` straight through, and the
	// compositor and application.cpp pass one each.
	//
	// The loud failure is a heap-use-after-free inside
	// QCoreApplication::sendEvent. The quiet one is the reason s_focus is a
	// QPointer rather than a bare pointer, and it is the same argument
	// twelve lines up met from the other side: Qt reuses heap addresses, so
	// the replacement the rebuild allocated where B stood is told it has the
	// focus, while s_focus -- correctly -- says nobody has. Nothing crashes
	// and a widget draws itself focused in a form the focus has left.
	//
	// The one that loses it needs no such guard: nothing runs between reading
	// s_told and sending to it, and it is a QPointer as s_focus is.
	//
	// The status-tip block below has re-read s_focus since it was written --
	// for re-entrancy rather than for this -- so that use was protected by
	// accident. This is the same re-read at the FIRST use instead of the
	// third.
	const QPointer<QWidget> gaining(w), leaving(before);
	if (s_told && s_told != w) {
		QWidget *const told = s_told;
		s_told.clear();
		QFocusEvent out(QEvent::FocusOut, reason);
		QCoreApplication::sendEvent(told, &out);
	}
	// Not where the FocusOut has moved it on: that one has been told.
	if (gaining && s_focus == gaining && s_told != gaining) {
		s_told = gaining;
		QFocusEvent in(QEvent::FocusIn, reason);
		QCoreApplication::sendEvent(gaining.data(), &in);
	}
	// QApplication SAYS SO AS WELL, or a program that keeps its Copy and Paste
	// by the focus never heard that it moved. After the events, as Qt has it,
	// and not where Qt has moved it itself and has said so.
	if (qApp && s_focus.data() == gaining.data()
	    && (!gaining || qt_focus_widget() != gaining.data()))
		emit qApp->focusChanged(leaving.data(), gaining.data());
	// A STATUS TIP FOLLOWS FOCUS, which is what Qt does on hover and what a
	// terminal user can never ask for: there is no pointer to rest anywhere.
	// So every `setStatusTip()` an application has already written is
	// invisible here -- text it wrote to explain a control, shown to nobody.
	//
	// Sent exactly as Qt sends it on hover: a QStatusTipEvent at the widget,
	// which nothing handles until it reaches a QMainWindow, whose own
	// event() puts it in the status bar. An application that has a status
	// bar therefore needs no code at all, and one that has none is
	// unaffected, the event dying unhandled at the top.
	//
	// The parent chain is walked for the first non-empty tip, because a tip
	// on a group box describes the fields inside it -- again Qt's own rule
	// for the mouse.
	//
	// UNDER THE CONVENTIONS, because it changes what an unmodified
	// application shows: a program using its status bar for its own messages
	// would find them replaced as the user tabs. The same clearing Qt does
	// when the mouse leaves, and the same reason it is opt-in here.
	//
	// AFTER THE EVENTS, and only if the focus is still where this call put
	// it. A widget that moves focus on from its own focusInEvent -- a
	// container handing it to the field inside it -- re-enters here, and
	// the inner call runs to the end before this one resumes. Without the
	// guard the outer call would then send the tip of the widget focus has
	// already left, and the bar would explain the wrong control, with
	// s_tip_shown recording the wrong answer as well.
	if (w && s_focus.data() == w && keyboard_conventions()) {
		QString tip;
		for (const QWidget *p = w; p && tip.isEmpty(); p = p->parentWidget())
			tip = p->statusTip();
		if (!tip.isEmpty() || s_tip_shown) {
			QStatusTipEvent ev(tip);
			QCoreApplication::sendEvent(w, &ev);
			s_tip_shown = !tip.isEmpty();
		}
	}
}

// Reverse video on the control that owns focus. design.md F10 settled this in
// the spike -- "moving focus to a button changes exactly the button's cells to
// reverse-video" -- and until now exactly two controls did it, the push button
// and the tool button.
//
// Measured 2026-09-01, with focus moved to each of nine widgets in turn and
// the whole frame compared cell by cell including attributes: not one of the
// other seven changed a cell it owned. What hid it is that the terminal's
// hardware cursor landed on every one of them, for a reason that is itself
// wrong -- see Compositor::compose().
//
// The mark goes on the control's own glyph -- the check box's brackets, the
// slider's handle, the scroll bar's thumb -- and not on everything the widget
// covers. A whole reversed scroll bar says "focused" by shouting, where this
// style already spells pressed, checked and selected the same quiet way.
//
// A line edit is deliberately not in the list: it has a real caret, which
// says where typing goes as well as that typing goes here, and reversing the
// field would hide it.
// Every Channel A draw stays inside the widget it is drawing. Measured over
// twelve widget kinds at six sizes each, with the widget's minimum cleared so
// the rectangle asked for is the rectangle it got: a one-cell QPushButton put
// three of "<OK>" outside itself, a one-row QGroupBox twelve cells, a QTabBar
// drew its tabs at their own widths whatever the bar's width was. Section 7.7
// had recorded one instance of this as a fault in its own right; it is one
// fault, and this is the bound rather than a dozen separate corrections.
//
// The WIDGET's rectangle rather than the option's, because a control is
// entitled to draw over its own frame inset -- CE_PushButtonLabel already
// takes w->rect() deliberately, to put its brackets where the bevel would be.
// An option rect is a hint about where the part goes; the widget rect is the
// promise about what belongs to somebody else.
//
// Cut, not elided, which is the rule Channel B's clip already states: a clip
// is not a shortage of room, and an ellipsis would be qtty inventing a
// character nobody drew.
// CellClip, painted_widget() and visible_rect() live in cell_geometry.h
// now: CellItemDelegate needs the same clip, and it was reachable only
// from this file. The comments that record why each is shaped as it is
// moved with them.

// A widget's rectangle cut down by every ancestor's, in the widget's own
// coordinates. On a pixel screen a parent clips its children and nothing here
// did: measured on a QListWidget six cells wide and ONE ROW tall, Qt gives the
// horizontal scroll bar y = -10 inside the list -- there is no room for it, so
// the layout puts it above the top edge -- and its arrows and thumb were drawn
// on the row above, over whatever widget was there.
//
// Qt is not wrong to place it there; a scroll bar that does not fit has to go
// somewhere, and on a screen the parent's clip makes the question moot. This
// is the clip.
//
// Stops at a window, because a top-level's logical parent is a different
// top-level and does not clip it -- a dialog is not bounded by the widget that
// opened it. An empty intersection means a child wholly outside its parent,
// and it draws nothing, which is what a screen would show.
// The offset is accumulated on the way up rather than asked for per ancestor.
// mapTo() walks the parent chain itself, so calling it once per level makes
// this quadratic in the depth -- and it runs on every style call. Measured:
// the 200x60 table render went 1.39 ms to 2.49 ms with the mapTo version.
// Whoever is actually being painted, which is not always the widget the style
// was handed. QComboMenuDelegate::paint() passes the COMBO BOX while painting
// into the drop-down's own view, so clipping to the style's `w` clipped a
// popup to the one-row combo that opened it -- measured, a four-item
// drop-down drew its first item and three blank lines. The paint device knows,
// and cells_of() has always asked it; the clip has to ask the same question or
// the two disagree about which widget the drawing belongs to.


// THE TERMINAL'S OWN FOCUS IS THE SECOND HALF OF THIS PREDICATE, and it was
// missing. Qt's is QWidget::hasFocus(), which is two questions and not one:
//
//     QApplication::focusWidget() == this      who the keys go to
//     ...and it is null unless a window is active
//
// Measured under xcb on a real display, activating a second window: the
// per-window record QWidget::window()->focusWidget() keeps pointing at the
// edit, while QApplication::focusWidget() goes null and hasFocus() goes
// false. Qtty::focusWidget() is the first of those and had no counterpart
// for the second, so a control kept its reverse-video mark after the user
// switched terminal window or tab -- the frame said "type here" at a
// terminal that was not receiving anything typed.
//
// Which mark goes, and which stays, is that measurement rather than taste.
// A deactivation clears State_HasFocus and State_Active; it does NOT clear
// a selection, QLineEdit::hasSelectedText() answering 1 on both sides of
// it. So everything below this line is the focus MARK -- the reverse video
// on the control that owns focus, the box on a focused frame, the underline
// on a view's or a tab bar's current item -- and State_Selected's own
// reverse video is deliberately untouched.
//
// The colour group Qt also moves is not reachable and would not show:
// application.h has the numbers.
static bool owns_focus(const QWidget *w) {
	return w && w == s_focus.data() && terminal_focused();
}
static Attrs focus_attrs(const QWidget *w) {
	return owns_focus(w) ? Attrs(Attr::Reverse) : Attrs();
}

// The same question asked the way Qt asks it. QWidget::hasFocus() walks the
// FOCUS PROXY CHAIN before comparing, and owns_focus() above is a pointer
// test that does not -- so a widget Qt considers focused is answered no here
// whenever it delegates its focus to another.
//
// It is not a rare arrangement. Swept over nine standard widgets with the
// focus put on each: a QKeySequenceEdit, an editable QComboBox, a QSpinBox,
// a QDateTimeEdit and a QFontComboBox each hold an internal QLineEdit whose
// proxy is the outer widget, a QScrollArea proxies its viewport, and a
// QTabWidget is the proxy of its own bar. Most of those draw nothing that
// depends on the answer -- an inner editor is frameless, so PE_PanelLineEdit
// returns before it asks -- which is why owns_focus() has not been changed
// wholesale: that would move marks on widgets nobody has measured. This is
// used where the answer is known to matter.
// PUBLIC, because a custom widget needs exactly this and the guide used to
// tell it to write the pointer test instead -- see grid.h. Internal callers
// go through the same function rather than a copy of it: two spellings of
// "is this focused" is how a custom widget's mark comes to disagree with a
// standard one's, which is the disagreement this answers.
bool has_focus(const QWidget *w) {
	if (!w || !terminal_focused()) return false;
	const QWidget *const f = s_focus.data();
	if (!f) return false;
	for (const QWidget *p = w; p; p = p->focusProxy())
		if (p == f) return true;
	return false;
}
static bool focus_reaches(const QWidget *w) { return has_focus(w); }

// Will the terminal's own cursor mark this focus? Compositor::compose()
// places it on the focus widget and only when that widget carries
// WA_InputMethodEnabled, which is Qt's marker for "accepts typed text" --
// so a control that is focused WITHOUT that attribute gets no caret, and
// anything that relies on the caret to show focus shows nothing at all.
static bool caret_will_mark_focus() {
	const QWidget *const f = s_focus.data();
	return f && f->testAttribute(Qt::WA_InputMethodEnabled);
}

// The CURRENT item of a view that has the keys -- the one an arrow key moves
// and Space or Return acts on. It was drawn nowhere at all: measured with a
// full to_snapshot() so that a colour-only difference could not hide, moving
// the current item of a three-item QListView changed ZERO cells, in
// ExtendedSelection with the selection cleared and in NoSelection, with the
// list confirmed as Qtty::focusWidget() and with CellItemDelegate installed
// and again without it. A user pressing an arrow key saw nothing move.
//
// Neither half of the question can be read off the option:
//
// - Qt sets State_HasFocus on the current item only when the view itself
//   hasFocus(), and no window activates here (project.md F4), so it is never
//   set. Measured on every item of both renders: hasfocus=0 throughout. The
//   router-owned focus is the one that answers, exactly as it does for the
//   push button, the tab bar and the scroll bar above.
// - The option carries no "this one is current" flag, so it is asked of the
//   view, which is why this needs a view at all.
//
// The widget a style is handed for an item is the VIEW, not its viewport:
// measured, w == opt.widget == the QListView and the QTableView, on the
// delegate's path and on the one Qt's own delegate takes. QAbstractItemView
// sets option->widget to itself and both delegates pass that straight
// through, so there is no viewport to climb out of and no parent to consult.
//
// Underline, not reverse, and the tab bar is the precedent: reverse already
// means "selected", and which item the keys would act on is a different fact
// from which items are chosen. A view with the keys shows its current item
// underlined; the same item selected as well is underlined AND reversed.
//
// Not static: the style's fill and the delegate's label land in the SAME
// cells, so they ask one function. Declared in cell_geometry.h beside
// with_state(), defined here because the body needs QAbstractItemView and that
// header is included by most of the tree.
bool item_view_current(const QStyleOptionViewItem *vi, const QWidget *w) {
	if (!vi || !vi->index.isValid() || !owns_focus(w)) return false;
	const auto *view = qobject_cast<const QAbstractItemView *>(w);
	return view && vi->index == view->currentIndex();
}

// The current item of a view that paints with QItemDelegate, the one from
// before styles drew items. It asks the style for the focus rectangle alone,
// and only where State_HasFocus is set, which it never is here: in
// lxqt-leave, whose list selects nothing either, the arrows moved something
// that could not be seen. So its words are underlined after it has painted.
void underline_current_item(QWidget &root, CellBuffer &buf, const QPoint &origin) {
	QWidget *const focus = focusWidget();
	auto *view = qobject_cast<QAbstractItemView *>(focus);
	if (!view && focus) view = qobject_cast<QAbstractItemView *>(focus->parentWidget());
	if (!view || view->window() != root.window() || !view->isVisibleTo(&root)) return;
	const QModelIndex index = view->currentIndex();
	if (!index.isValid()) return;
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
	const QAbstractItemDelegate *const paints = view->itemDelegateForIndex(index);
#else
	const QAbstractItemDelegate *const paints = view->itemDelegate(index);
#endif
	if (!qobject_cast<const QItemDelegate *>(paints)) return;
	const QRect seen = view->visualRect(index) & view->viewport()->rect();
	if (seen.isEmpty()) return;
	const QRect cells = cells_of_rect(seen, view->viewport(), origin)
	                    & QRect(0, 0, buf.cols(), buf.rows());
	for (int y = cells.top(); y <= cells.bottom(); ++y) {
		int first = cells.right() + 1, last = -1;
		for (int x = cells.left(); x <= cells.right(); ++x)
			if (buf.at(x, y).ch != QStringLiteral(" ")) {
				first = qMin(first, x);
				last = x;
			}
		for (int x = first; x <= last; ++x)
			buf.at(x, y).attrs |= Attr::Underline;
	}
}

// ------------------------------------------------- font provisioning (5.3/R3)

// One sentence, one place. Both the announcement and the refusal below have to
// say this and they used to carry a copy each -- which is the parallel-copy
// hazard code-style.md names, and it showed itself immediately: sabotaging one
// copy left `make test-platforms`' minimal arm green, because the other was
// still printing it.
static QString no_font_at_all(const QFont &font) {
	return QStringLiteral("'%1' resolved to no font at all; the font database"
	                      " offers %2 families")
	       // Through an instance rather than statically, because the
	       // static spelling does not exist on Qt 5: `families()` is a
	       // const MEMBER there and a static function on Qt 6, so
	       // QFontDatabase::families() is a compile error against 5.15
	       // and the instance is the only spelling both accept.
	       //
	       // AND QT 6 DEPRECATES THE CONSTRUCTOR, which this comment
	       // denied until clang was pointed at the tree for the first
	       // time. It claimed Qt 6 "keeps the constructor without
	       // deprecating it", citing 0 warnings under -Wall -Wextra
	       // -Wdeprecated-declarations on 6.8 and 5.15 alike. The
	       // measurement was real and had one witness: qfontdatabase.h
	       // carries QT_DEPRECATED_VERSION_X_6_0("Call the static
	       // functions instead") on it, and on that header with those
	       // flags g++ 14 reports 0 while clang 19 reports 2. A verdict
	       // that is a property of the compiler rather than of the
	       // source. 8.603.
	       //
	       // So this is a deprecated call, knowingly, and the only way
	       // to be clean on both front ends is a QT_VERSION conditional
	       // -- which would settle the question section 8.1 reserves,
	       // about which Qt versions are supported, as a side effect of
	       // quieting a warning in a diagnostic string. That decision is
	       // not this function's to take.
	       .arg(font.family()).arg(QFontDatabase().families().size());
}

// WHICH FAMILIES WOULD ACTUALLY WORK, because "set QTTY_FONT to a
// fixed-pitch font" is advice a reader cannot act on without guessing.
// 8.764 gave the refusal its two levers and left the obvious next question
// unanswered: WHICH font. On a desktop the answer is "almost any mono
// family"; on a minimal container or an embedded image it may be one or
// none, and finding out meant one process start per guess.
//
// So this asks the only question that decides it -- would
// grid_font_problem() accept this family at this size -- rather than
// guessing from a name. A family called "... Mono" may have fractional
// metrics at the size in use, and one that is not called Mono may not.
//
// At the SIZE IN USE, not a nominal one: integrality is a property of the
// pair, which is why 8.762's guard is on the metrics rather than the ratio.
//
// Capped, because a desktop answers with dozens and a fatal message is the
// process's last words rather than a catalogue. Ordered as the database
// reports, which is alphabetical here and is at least stable.
//
// Public because an application can use it for more than this message: a
// font picker that lists only families the grid can lay is strictly better
// than one that offers every family and refuses half of them.
//
// `QFontDatabase().families()` through an instance, which is the spelling
// no_font_at_all() above explains at length -- the static does not exist on
// Qt 5 and the constructor is deprecated on Qt 6, and choosing between them
// would settle a reserved question to quiet a warning.
QStringList grid_font_candidates(int pixels, int limit) {
	QStringList out;
	const int size = pixels > 0 ? pixels : 16;
	const QStringList families = QFontDatabase().families();
	for (const QString &family : families) {
		QFont f(family);
		f.setPixelSize(size);
		f.setHintingPreference(QFont::PreferFullHinting);
		if (!grid_font_problem(f).isEmpty()) continue;
		out.append(family);
		if (limit > 0 && out.size() >= limit) break;
	}
	return out;
}

QString grid_font_substitution(const QFont &font) {
	const QFontInfo info(font);
	if (info.family().compare(font.family(), Qt::CaseInsensitive) == 0)
		return QString();
	// What is tested here is "Qt resolved this to a different name", and the
	// first version of this sentence said "is not installed" -- a cause it
	// never asked about. Under the `minimal` platform, which ships no font
	// database, an INSTALLED DejaVu Sans Mono resolves to '' and the message
	// sent the reader to install a font they already had. The count is the
	// part that separates the two: nothing resolves when there is nothing to
	// resolve against.
	if (info.family().isEmpty()) return no_font_at_all(font);
	return QStringLiteral("'%1' resolved to '%2', which is not the family"
	                      " asked for")
	       .arg(font.family(), info.family());
}

QString grid_font_leading(const QFont &font) {
	const QFontMetricsF fm(font);
	const qreal lead = fm.lineSpacing() - fm.height();
	if (qAbs(lead) < 0.01) return QString();
	return QStringLiteral("'%1' has %2 px of leading -- its line height is %3 "
	                      "px and it lays text out every %4 px, so a text "
	                      "editor's lines will not sit one to a row")
	    .arg(QFontInfo(font).family())
	    .arg(lead, 0, 'g', 3)
	    .arg(fm.height(), 0, 'g', 4)
	    .arg(fm.lineSpacing(), 0, 'g', 4);
}

// The application's choice, if it made one. A family and a size rather than
// a QFont, so that the hinting below stays qtty's: it decides whether the
// metrics are integral at all, which is not a preference to hand out.
static QString s_font_family;
static int s_font_pixels = 0;

void set_font(const QString &family, int pixel_size) {
	const QString had_family = s_font_family;
	const int had_pixels = s_font_pixels;
	s_font_family = family;
	s_font_pixels = pixel_size;
	// AND SAY SO WHEN IT IS TOO LATE TO MATTER. setup() reads these two and
	// nothing else does, so a call afterwards stores a family nobody asks
	// for again: the application chooses a font, the grid keeps the old one,
	// and there is nothing to attribute that to. grid.h has said "before
	// setup()" all along, and an unenforced precondition is one the next
	// person meets rather than reads.
	//
	// AND APPLIED WHEN IT IS LATE, which 8.414 recorded as the holder's half
	// and 8.516 took on their instruction. The warning this replaces said
	// the call "has no effect", which was true and is the thing that was
	// wrong: the style sibling in application.cpp meets the same shape for
	// QStyle and makes the late call WORK, on the stated grounds that doing
	// it afterwards is an ordinary thing for a Qt program to want. A font
	// picker in a preferences dialog is equally ordinary.
	//
	// THE STATICS GO BACK IF IT IS REFUSED, which is what makes a bad choice
	// cost nothing. apply_font_now() declines a font the grid cannot be laid
	// on -- warning rather than the qFatal setup() uses, since a combo box
	// must not be able to kill a running program -- and then these two have
	// to forget it as well, or the next legitimate re-measure would pick the
	// refused family out of the statics and refuse again.
	// ASKED OF setup(), not of the session. is_tui_active() is what 8.414
	// used and 8.512 showed to be a different question: a program composing
	// its own frames has no backend, so that flag is false while setup() has
	// run -- and the call would have gone back to being stored and ignored
	// in silence, in the one configuration the header names as supported.
	if (!setup_has_run()) return;         // setup() will read the statics
	if (apply_font_now()) return;
	s_font_family = had_family;
	s_font_pixels = had_pixels;
}

// Path to the family it holds, so a file is registered ONCE however often
// this is asked. Qt keeps every registration, so asking twice is a second
// copy of the font in the database rather than a no-op -- and
// grid_font_request() asks on every call.
static QHash<QString, QString> s_font_files;

QString add_font_file(const QString &path) {
	const auto seen = s_font_files.constFind(path);
	if (seen != s_font_files.constEnd()) return *seen;
	// A font database needs a GUI application. Without one this would
	// answer -1 and look like a bad file, which is a different fault with
	// a different remedy -- so it is separated rather than folded in.
	if (!qobject_cast<QGuiApplication *>(QCoreApplication::instance())) {
		qCWarning(lc_grid, "qtty: add_font_file(%s) needs a QGuiApplication, so no "
		         "font was registered", qPrintable(path));
		return QString();
	}
	const int id = QFontDatabase::addApplicationFont(path);
	if (id < 0) return QString();
	const QStringList families = QFontDatabase::applicationFontFamilies(id);
	// A file Qt accepts and takes no family from is not a usable answer:
	// the caller would get an empty family, set_font() would take it, and
	// grid_font_request() reads an empty family as "unset". Removing it
	// again keeps the database as it was rather than leaving a
	// registration nothing can name.
	if (families.isEmpty()) {
		QFontDatabase::removeApplicationFont(id);
		return QString();
	}
	s_font_files.insert(path, families.first());
	return families.first();
}

bool grid_font_size_chosen() {
	if (s_font_pixels > 0) return true;
	bool ok = false;
	const int want = qgetenv("QTTY_FONT_SIZE").toInt(&ok);
	return ok && want > 0 && want <= 512;
}

QFont grid_font_for_cell(const QFont &base, QSize cell, bool keep_size) {
	if (!cell.isValid() || cell.width() <= 0 || cell.height() <= 0) return base;
	QFont plain = base;
	plain.setLetterSpacing(QFont::AbsoluteSpacing, 0);
	// String advances, which count letter spacing where a QChar's does not
	// (measured: 'M' 9 and "MMMMMMMMMM" 100 at a spacing of 1).
	const auto advance = [](const QFont &f) {
		return QFontMetricsF(f).horizontalAdvance(QStringLiteral("M"));
	};
	QFont pick = plain;
	if (!keep_size) {
		int best = -1, best_dh = INT_MAX, best_dw = INT_MAX;
		for (int p = 6; p <= 64; ++p) {
			QFont f = plain;
			f.setPixelSize(p);
			if (!grid_font_problem(f).isEmpty()) continue;
			const int dh = qAbs(qRound(QFontMetricsF(f).height()) - cell.height());
			const int dw = qAbs(qRound(advance(f)) - cell.width());
			if (dh < best_dh || (dh == best_dh && dw < best_dw)) {
				best = p;
				best_dh = dh;
				best_dw = dw;
			}
		}
		if (best > 0) pick.setPixelSize(best);
	}
	const int h = qRound(QFontMetricsF(pick).height());
	const int a = qRound(advance(pick));
	if (h <= 0 || a <= 0) return pick;
	const int want = h == cell.height()
	               ? cell.width()
	               : qRound(double(h) * cell.width() / cell.height());
	const int spacing = want - a;
	if (spacing == 0) return pick;
	const bool dual = !QFontInfo(pick).fixedPitch();
	if (dual || qAbs(spacing) * 2 > a) return pick;
	QFont spaced = pick;
	spaced.setLetterSpacing(QFont::AbsoluteSpacing, spacing);
	return grid_font_problem(spaced).isEmpty() ? spaced : pick;
}

QFont grid_font_request() {
	// The application first, then the user's environment, then the default
	// this library has always installed. An empty QTTY_FONT is read as
	// unset rather than as a request for the empty family, which is what a
	// shell leaves behind when somebody clears a variable.
	QString family = s_font_family;
	int pixels = s_font_pixels;
	if (family.isEmpty()) {
		const QByteArray env = qgetenv("QTTY_FONT");
		if (!env.isEmpty()) family = QString::fromLocal8Bit(env);
	}
	// And a FILE, which is the user's and the distributor's way to supply a
	// family the machine has not installed. Read after QTTY_FONT so that
	// naming both means "this family, out of this file".
	//
	// The ENVIRONMENT is what makes a file the default family, not
	// add_font_file() -- an application that registers a file has asked Qt
	// to know about it and gets the family back to do as it likes with,
	// which is a different act from saying "lay the grid on this". Keeping
	// them apart is also what lets this be asked again after the variable
	// is cleared and get the old answer back.
	if (family.isEmpty()) {
		const QByteArray file = qgetenv("QTTY_FONT_FILE");
		if (!file.isEmpty())
			family = add_font_file(QString::fromLocal8Bit(file));
	}
	if (pixels <= 0) {
		bool ok = false;
		const int want = qgetenv("QTTY_FONT_SIZE").toInt(&ok);
		// A size that is not a number, or is absurd, is ignored rather
		// than obeyed: the alternative is a cell of zero pixels, which
		// divides into everything the grid computes.
		if (ok && want > 0 && want <= 512) pixels = want;
	}
	if (family.isEmpty()) family = QStringLiteral("DejaVu Sans Mono");
	if (pixels <= 0) pixels = 16;
	QFont f(family);
	f.setPixelSize(pixels);
	f.setHintingPreference(QFont::PreferFullHinting);
	return f;
}

QString grid_font_problem(const QFont &font) {
	const QFontInfo info(font);
	// Asked before fixed-pitch, because "which is not fixed pitch" about an
	// empty family is a statement about nothing: fixedPitch() is false for a
	// font that was never resolved, so the message accused a font of being
	// proportional when none had been found.
	if (info.family().isEmpty()) return no_font_at_all(font);

	// Real-valued metrics, because the integer ones have already rounded and
	// would report 10 for an advance of 9.6. Integrality is the property the
	// whole grid rests on, so it is the one to ask about directly.
	const QFontMetricsF fm(font);

	// A DUAL-WIDTH font is a grid font, and the only kind that carries wide
	// text. fontconfig calls Noto Sans Mono CJK and TakaoGothic "dual" rather
	// than "mono", so fixedPitch() is false and they were refused -- yet their
	// narrow glyphs share one advance and their wide ones advance exactly
	// twice it, which is the terminal's own model. Any other font's wide
	// glyphs come from a fallback at one em, never two cells: measured with
	// a word-wrapped 12-cell CJK label, DejaVu Sans Mono put 31 of 36
	// characters on the screen. Accepted only when the wide advance is
	// EXACTLY double; the narrow probe below still refuses a proportional
	// font, whose 'i' and 'M' differ.
	//
	// ASKED LAST, behind everything that can say no for nothing. A glyph a
	// font lacks sends Qt through its whole fallback list, 37 ms here, and
	// grid_font_candidates() runs this over every family on the machine:
	// 2334 of them took three minutes, and a program refused its font can
	// wait that long to be told which fonts would do. So the font ITSELF
	// is asked first, which falls back to nothing, whether it has an 'M' at
	// all -- 1831 of those do not -- and one whose 'i' is narrower is not
	// dual either.
	const QChar wide(u'一');
	const bool dual = !info.fixedPitch()
	               && QRawFont::fromFont(font).supportsCharacter(QChar(u'M'))
	               && qFuzzyCompare(fm.horizontalAdvance(QChar(u'i')),
	                                fm.horizontalAdvance(QChar(u'M')))
	               && fm.inFont(wide)
	               && qFuzzyCompare(fm.horizontalAdvance(wide),
	                                2 * fm.horizontalAdvance(QChar(u'M')));
	if (!info.fixedPitch() && !dual)
		return QStringLiteral("'%1' resolved to '%2', which is not fixed pitch")
		       .arg(font.family(), info.family());
	const qreal height = fm.height();
	if (!qFuzzyCompare(height, qRound(height)))
		return QStringLiteral("line height is %1 px, which is not a whole number")
		       .arg(height);
	// UNREACHABLE THROUGH THE API THIS PROTECTS, measured 2026-10-25 and
	// kept. It needs a height that is integral AND non-positive, so exactly
	// zero -- and Qt refuses a pixel size of 0 or less outright, leaving the
	// size unset and the height at the default 18.641. Every small size it
	// does accept gives a FRACTIONAL height, 1 px -> 1.156 and 2 px ->
	// 2.328, which the integrality check above rejects first. So the two
	// guards together leave this one nothing to catch from set_font() or
	// QTTY_FONT_SIZE.
	//
	// It stays because a font FILE with zero metrics would reach it, which
	// is not this API's to prevent, and because it is one line.
	if (qRound(height) <= 0)
		return QStringLiteral("line height is %1 px").arg(height);

	// A spread of characters rather than a pair: 'i' against 'M' is the check
	// this replaced, and it passes on a font that is fixed-pitch for Latin and
	// proportional anywhere else. These cover thin, wide, punctuation and
	// digits, which is where a not-quite-monospace font gives itself away.
	const QString probe = QStringLiteral("MilW@#0oX|._");
	const qreal advance = fm.horizontalAdvance(QChar(u'M'));
	if (!qFuzzyCompare(advance, qRound(advance)))
		return QStringLiteral("advance is %1 px, which is not a whole number")
		       .arg(advance);
	if (qRound(advance) <= 0)
		return QStringLiteral("advance is %1 px").arg(advance);
	for (const QChar c : probe) {
		const qreal a = fm.horizontalAdvance(c);
		if (!qFuzzyCompare(a, advance))
			return QStringLiteral("'%1' advances %2 px against %3 px for 'M'")
			       .arg(c).arg(a).arg(advance);
	}
	return QString();
}

// ------------------------------------------------------------------ GridGuard

static int s_violations = 0;
static GridGuard *s_guard = nullptr;

static int s_forgiven = 0;

int GridGuard::violations() { return s_violations; }
int GridGuard::forgiven() { return s_forgiven; }
// See the header: zero violations means nothing was wrong OR nothing was
// watching, and only this tells them apart.
bool GridGuard::installed() { return s_guard != nullptr; }
// Counts what it discards. See the header for why: without this the tally a
// run ends with says nothing about the run, only about whatever happened
// after the last caller stopped looking.
void GridGuard::reset() { s_forgiven += s_violations; s_violations = 0; }

// Is `mo`'s class defined in the same loaded module as QWidget's? That is
// "did Qt write this", asked without naming anything: dladdr answers which
// object a symbol's address lies in, and a QMetaObject is a static object
// of the library that declared the class.
//
// False on any failure, which is the safe direction: an unanswerable
// question leaves the widget checked rather than forgiven.
static bool defined_by_qt(const void *type_of_theirs) {
	if (!type_of_theirs) return false;
	// CACHED BY TYPE, because this is asked from GridGuard's event filter
	// and that runs on every geometry change of every widget. dladdr()
	// walks the loaded objects, which is cheap once and not cheap hundreds
	// of thousands of times -- measured, the answer is a property of the
	// CLASS and cannot change while the process runs, so asking twice is
	// asking the same question twice.
	static QHash<const void *, bool> answered;
	const auto seen = answered.constFind(type_of_theirs);
	if (seen != answered.constEnd()) return *seen;
	Dl_info theirs{}, ours{};
	if (!dladdr(type_of_theirs, &theirs)) return false;
	// A FUNCTION rather than QWidget::staticMetaObject, and the difference
	// is not academic. A data symbol imported from a shared library gets a
	// COPY RELOCATION into the executable, so the address the library sees
	// for its own staticMetaObject and the address this file sees are the
	// same object in one binary and two in another -- measured exactly
	// that way: a probe said Qt owned QMainWindowLayout and the suite,
	// linking the same library, said it did not. A function address cannot
	// be copied and always lies in the module that defines it.
	if (!dladdr(reinterpret_cast<const void *>(&QLayout::closestAcceptableSize),
	            &ours))
		return false;
	const bool qts = theirs.dli_fbase != nullptr
	              && theirs.dli_fbase == ours.dli_fbase;
	answered.insert(type_of_theirs, qts);
	return qts;
}

// Is this widget placed by a layout of Qt's own, rather than by one the
// application wrote down? See is_exempt() for what it is for.
static bool placed_by_qt(const QWidget *w) {
	const QWidget *const parent = w ? w->parentWidget() : nullptr;
	const QLayout *const layout = parent ? parent->layout() : nullptr;
	if (!layout) return false;
	// The C++ TYPE rather than the QMetaObject, because a QLayout subclass
	// needs no Q_OBJECT: without one metaObject() answers QLayout's, which
	// is Qt's, so an application's own layout was forgiven. Measured -- the
	// control below went green for the wrong reason. typeid names the
	// dynamic type whether or not moc has heard of it.
	if (!defined_by_qt(&typeid(*layout))) return false;
	// The five an application can instantiate. A widget in one of these is
	// in a layout the application chose and can change.
	static const char *const public_layouts[] = {
		"QBoxLayout",                  // and QVBoxLayout, QHBoxLayout
		"QGridLayout", "QFormLayout", "QStackedLayout",
	};
	for (const char *k : public_layouts)
		if (layout->inherits(k)) return false;
	return true;
}

// What a QMainWindow arranges, and what is in a dock. An author can do nothing
// about where those go, so the guard says nothing of them, and they were not
// snapped either: a window with docks had each at a pixel of its own, a title
// written over the line above it and a frame's right side past the screen.
static bool of_a_main_window(const QWidget *w) {
	const QWidget *const in = w->parentWidget();
	if (const auto *dock = qobject_cast<const QDockWidget *>(in))
		return w == dock->widget() || w == dock->titleBarWidget();
	// A dock is the program's whatever it is called: Qt Designer calls its own
	// qt_designer_propertyeditor and the like, and one's title was gone.
	return qobject_cast<const QMainWindow *>(in) && placed_by_qt(w)
	       && (qobject_cast<const QDockWidget *>(w)
	           || !w->objectName().startsWith(QLatin1String("qt_")));
}

bool GridGuard::is_exempt(const QWidget *w) {
	// Widgets Qt builds for itself, which the application never constructs
	// and cannot size. Measured F5 named two of these -- QHeaderView and
	// QScrollBar -- and the class is larger than that: running the guard over
	// the whole suite turned up a combo box's popup container, scroller and
	// list view, a splitter handle, a tab widget's stacked page area, a tab
	// bar's two scroll buttons, and a scroll area's viewport and its
	// scrollbar containers. Every one is internal, and none of them is
	// reachable to be fixed from the style, which is why design.md section
	// 5.3 reaches for ICellPainted or fixed sizing for this class instead.
	//
	// The test is a principle rather than a list, and deliberately so. A list
	// of nine class names is one somebody adds a tenth to without deciding
	// anything, and that is how an exemption grows until the guard reports
	// nothing. Qt marks most of its own internal children two ways and both
	// are stable: an objectName beginning "qt_", and a class name carrying
	// "Private". Anything descended from such a widget is inside Qt's own
	// construction and is exempt with it.
	//
	// The principle is not complete, and saying so is better than pretending.
	// Qt has private widget classes that follow neither convention -- declared
	// in a .cpp, exported nowhere, named like ordinary public classes. They
	// are the named residue below, and the point of naming them HERE rather
	// than folding them into the principle is that each one is then visibly
	// an exception with a reason attached, instead of a list entry somebody
	// appended. An addition should be as hard to make as this comment is to
	// write.
	//
	// What is NOT exempt is the case worth catching: a widget the
	// application made, at a geometry the application can change.
	static const char *const by_class[] = {
		// F5 measured these two: they ignore style metrics and size
		// themselves, so they land off the grid however the style is written.
		"QHeaderView", "QScrollBar",
		// The corner between a table's two headers. A private class in
		// qtableview.cpp -- no qt_ objectName, no "Private" in the name --
		// that QTableView constructs and sizes, and that an application
		// cannot reach. It sits at its construction-time 10x19+10+10 when
		// both headers are hidden, which is off any row grid taller than 10.
		// Found the first time a QTableView was exercised at all; it had
		// never appeared because nothing had built one.
		"QTableCornerButton",
	};
	for (const QObject *o = w; o; o = o->parent()) {
		const QString name = o->objectName();
		if (name.startsWith(QLatin1String("qt_"))) return true;
		const QLatin1String cls(o->metaObject()->className());
		if (cls.contains(QLatin1String("Private"))) return true;
		// The same thing said a third way: QMdi is a namespace in
		// qmdisubwindow.cpp, holding what a maximised window puts in the
		// menu bar, its icon at 16 by 16 pixels whatever the style says.
		if (cls.startsWith(QLatin1String("QMdi::"))) return true;
		for (const char *k : by_class)
			if (o->inherits(k)) return true;
	}
	// AND A WIDGET QT'S OWN LAYOUT PLACES, which is the principle's third
	// form and the one that covers a QMainWindow.
	//
	// Measured on a window shaped like netcfgd's -- menu bar, toolbar, tab
	// widget, dock, status bar -- the guard reported nine violations and
	// forgave none. Named, they are four widgets: the dock's editor at
	// 600x131+0+21, the QDockWidget at 600x156+0+200, the QStatusBar at
	// 600x24+0+356, and a QLabel the application put in that status bar.
	// The first three are placed by QMainWindowLayout and QDockWidgetLayout
	// -- layouts an application cannot instantiate, name or configure -- so
	// an author told to fix them has nowhere to stand. That is eight of the
	// nine warnings, in the commonest shape a Qt application takes.
	//
	// The test is ownership of the PLACEMENT rather than of the class, and
	// it is two questions because either alone is wrong:
	//
	//   * the layout is defined inside Qt, asked by comparing which loaded
	//     module holds its C++ type against the one holding QLayout's own
	//     code. Without this an application's OWN QLayout subclass would be
	//     forgiven, and a custom layout is exactly where a program puts
	//     widgets off the grid.
	//
	//     TWO INSTRUMENTS WERE WRONG BEFORE THIS ONE, and both were caught
	//     by the controls rather than by reading. Comparing against
	//     `&QWidget::staticMetaObject` compares against a COPY: a data
	//     symbol imported from a shared library is copy-relocated into the
	//     executable, so a probe said Qt owned QMainWindowLayout and the
	//     suite, linking the same library, said it did not. And asking the
	//     QMetaObject answers about the nearest class carrying Q_OBJECT --
	//     a QLayout subclass needs none, so an application's own layout
	//     reported QLayout's meta-object and passed for Qt's.
	//   * and it is not one of the five layouts an application can write
	//     down. That set is closed and public -- QBoxLayout and its two
	//     subclasses, QGridLayout, QFormLayout, QStackedLayout -- so this
	//     is a list that shrinks rather than one somebody appends to, which
	//     is the objection the comment above makes to lists.
	//
	// A static Qt build defeats the first question, every class then living
	// in the executable; the second still applies, and the exemption is
	// then wider than it is here. Said rather than hidden.
	if (placed_by_qt(w)) return true;
	// A QTabBar's scroll buttons are named rather than qt_-prefixed, and are
	// created and sized by the tab bar. Reached through the parent so a
	// QToolButton the application puts in a tab bar is still checked.
	if (w && w->parent() && w->parent()->inherits("QTabBar")
	    && w->inherits("QToolButton"))
		return true;
	// Overlay's GUI twin. Not Qt's -- ours -- but the same test applies and
	// is the reason the residue is named rather than folded into the
	// principle: it is a top-level qtty builds for the GUI path and sizes in
	// PIXELS on purpose, so the grid has nothing to say about it, and the
	// application never constructs it and cannot size it. Reported as a
	// 640x480 default by every test that composites while not inside exec(),
	// which is where it was found.
	if (w && w->objectName() == QLatin1String("qtty_overlay_twin")) return true;
	return false;
}

bool GridGuard::eventFilter(QObject *obj, QEvent *event) {
	if (event->type() == QEvent::Resize || event->type() == QEvent::Move
	    || event->type() == QEvent::Show) {
		if (QWidget *w = qobject_cast<QWidget *>(obj)) {
			// A widget that has never been shown has a geometry nothing
			// draws from, and Qt gives it one anyway. A QMenu handed to a
			// tool button sits at its construction-time 100x30 until it is
			// popped up, at which point the compositor positions and snaps
			// it -- so the reported geometry is one the application should
			// not be setting, and an author told to fix it would resize a
			// menu that nothing reads. That is the deforming-the-source
			// failure the style gate taught this tree.
			//
			// Not an exemption by class, which would be wrong: a menu that
			// IS on screen must be checked like anything else. It is a
			// question of WHEN, so Show joins the triggers -- otherwise a
			// widget laid out while hidden and shown at an unchanged
			// geometry would escape, there being no resize to catch.
			if (event->type() != QEvent::Show && w->isHidden()) return false;
			// A top-level is asked about its SIZE and not its position. In
			// qtty a window's own x and y mean nothing: there is no window
			// manager, and Compositor::compose() decides where each
			// top-level is drawn and snaps that to the grid on the way
			// (section 8.1). Qt assigns a position anyway -- centring a
			// dialog over its parent -- and checking it reported every
			// dialog in the suite for a coordinate nothing reads.
			const QRect g = w->geometry();
			const QRect asked = w->isWindow() ? QRect(QPoint(), g.size()) : g;
			// ALIGNMENT FIRST, exemption second, and the order is the
			// difference between a cost proportional to the guard's
			// FINDINGS and one proportional to every geometry event in
			// the program. Nearly every widget is on the grid, so asking
			// "is this one forgiven" before "is it even wrong" spends the
			// expensive question on the answer that changes nothing.
			//
			// It is what let a dladdr() reach the hot path at all: 8.276
			// caches that lookup, and this makes it unreachable for a
			// widget with nothing wrong with it. Neither is a substitute
			// for the other -- the cache bounds what one class costs, and
			// this bounds how often any of it is asked.
			//
			// Counted rather than timed, because a timing on a shared
			// machine measures the machine: over one suite run,
			// is_exempt() is called 15,361 times with the old order and
			// 6,653 with this one. A suite is the friendly case, too --
			// it builds off-grid widgets deliberately, where an
			// application mostly does not.
			//
			// Safe to swap because both are pure: is_exempt() reads the
			// widget tree and is_aligned() reads a rectangle.
			if (!GridMetrics::is_aligned(asked) && !is_exempt(w)) {
				++s_violations;
				// NAMED BY ITS DYNAMIC TYPE, which is the whole point of
				// this message: it exists so an author can find the widget
				// whose geometry they can correct, and
				// metaObject()->className() is the nearest class that
				// declared Q_OBJECT. A custom widget needs no signals,
				// slots or properties and so often declares none, at which
				// point this warning said `QWidget` about every one of
				// them. See type_name.h. 8.585.
				qCWarning(lc_grid, "qtty: %s '%s' geometry %dx%d+%d+%d is off the "
				         "%dx%d grid",
				         qPrintable(dynamic_type_name(w)),
				         qPrintable(w->objectName()),
				         g.width(), g.height(), g.x(), g.y(),
				         GridMetrics::cw(), GridMetrics::ch());
			}
		}
	}
	return false;                                // never consume
}

void GridGuard::install(QCoreApplication &app) {
	if (s_guard) return;
	s_guard = new GridGuard;
	s_guard->setParent(&app);
	app.installEventFilter(s_guard);
}


// A framed widget that owns focus gets the double-line box. The two sets live
// in the same Unicode block, so a font with one has the other, and saying it
// with glyphs rather than with an attribute matters here: the contents of a
// focused list are already using reverse video to say which row is selected,
// and a reversed border would be competing with them for the same signal.
// The attributes are ORed rather than assigned: a box drawn over a filled
// region keeps the fill's reverse video, and this used to write the glyph and
// nothing else -- so a disabled list view's frame stayed at full brightness
// around dimmed contents.
static void draw_box(CellBuffer &b, const QRect &c, bool focused = false,
                     Attrs a = Attrs()) {
	if (c.width() < 2 || c.height() < 2) return;
	const QString h  = focused ? QStringLiteral("═") : QStringLiteral("─");
	const QString v  = focused ? QStringLiteral("║") : QStringLiteral("│");
	const QString tl = focused ? QStringLiteral("╔") : QStringLiteral("┌");
	const QString tr = focused ? QStringLiteral("╗") : QStringLiteral("┐");
	const QString bl = focused ? QStringLiteral("╚") : QStringLiteral("└");
	const QString br = focused ? QStringLiteral("╝") : QStringLiteral("┘");
	// Through writable(), because at() is the RAW accessor and is deliberately
	// not clipped -- reads go through it too. Adding the buffer's clip and
	// leaving this alone left every box in the library still unbounded, which
	// a probe found immediately: a QGroupBox six cells wide and one row tall
	// drew a complete twelve-cell box on the two rows BELOW itself, because
	// subControlRect gives it a frame rect that needs a height it does not
	// have. The clip caught the group box's title and not its frame.
	auto put = [&](int x, int y, const QString &g) {
		if (!b.writable(x, y)) return;
		b.set_glyph(x, y, g);
		b.at(x, y).attrs |= a;
	};
	for (int x = c.left() + 1; x < c.right(); ++x) {
		put(x, c.top(), h);
		put(x, c.bottom(), h);
	}
	for (int y = c.top() + 1; y < c.bottom(); ++y) {
		put(c.left(), y, v);
		put(c.right(), y, v);
	}
	put(c.left(), c.top(), tl);
	put(c.right(), c.top(), tr);
	put(c.left(), c.bottom(), bl);
	put(c.right(), c.bottom(), br);
}

// The row a one-line control's text is on. A control the application made a
// row and a half tall -- a spin box with a minimum height of 30 -- covers two,
// and Qt centres the text in its pixels, so which of them depends on where
// the control sits. A box needs three rows to have one inside it: at two its
// border went through the value, as in Qt's easing example.
static int one_line_row(const QStyleOption *opt, QPainter *p, CellPaintDevice *dev,
                        const QWidget *w, const QRect &c) {
	if (c.height() != 2) return c.top() + c.height() / 2;
	const int ch = GridMetrics::ch();
	const QRect middle(opt->rect.left(),
	                   opt->rect.top() + (opt->rect.height() - ch + 1) / 2,
	                   GridMetrics::cw(), ch);
	return qBound(c.top(), cells_of(middle, p, dev, w).top(), c.bottom());
}

// The marks of an MDI window's title bar, each over the middle of where the
// style says its button is, which is what the window's own hit test asks.
static void draw_title_buttons(CellBuffer &b, const QRect &c, const QWidget *w,
                               int after, Attrs a) {
	QStyleOptionTitleBar bar;
	bar.initFrom(w);
	bar.rect = QRect(0, 0, w->width(),
	                 w->style()->pixelMetric(QStyle::PM_TitleBarHeight, &bar, w));
	bar.titleBarFlags = w->windowFlags();
	bar.titleBarState = int(w->windowState());
	bar.subControls = QStyle::SC_All;
	const struct { QStyle::SubControl part; const char16_t mark; } buttons[] = {
		{ QStyle::SC_TitleBarCloseButton, u'\u2715' },
		{ QStyle::SC_TitleBarMaxButton, u'\u25a1' },
		{ QStyle::SC_TitleBarNormalButton, u'\u25ab' },
		{ QStyle::SC_TitleBarMinButton, u'_' },
	};
	for (const auto &button : buttons) {
		const QRect at = w->style()->subControlRect(QStyle::CC_TitleBar, &bar,
		                                            button.part, w);
		if (at.isEmpty()) continue;
		const int x = c.left() + at.center().x() / GridMetrics::cw();
		if (x <= after || x >= c.right()) continue;
		b.put_cluster(x, c.top(), QString(QChar(button.mark)), Color(), Color(), a);
	}
}

// Where a button's words are, for Qt to write them itself, as it does under a
// style sheet: the cells they have between their brackets. Qt's own inset is
// the frame's width on all four sides, a cell, and left a button of one row no
// height to write in: one given `color: red` was not on the screen at all.
static QRect button_words(const QStyleOptionButton *b, const QWidget *w) {
	const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
	const bool menu = b->features & QStyleOptionButton::HasMenu;
	const int room = qMax(cw, b->rect.width() - (menu ? 3 : 2) * cw);
	const int words = text_cells(strip_mnemonic(push_button_label(b, w))) * cw;
	const bool plain = b->icon.isNull() && words > 0 && !menu;
	return QRect(b->rect.left() + cw, b->rect.top(),
	             plain ? qMin(words, room) : room, ch);
}

// A control's own ground, where a program or its style sheet gives it one that
// is no surface of the palette's: a field turned pink for a wrong entry, which
// said nothing here. Only that; the palette's own are the theme's to decide.
static void lay_own_ground(CellBuffer &b, const QRect &c, const QStyleOption *opt,
                           QPalette::ColorRole role) {
	const QBrush &brush = opt->palette.brush(role);
	if (brush.style() != Qt::SolidPattern || brush.color().alpha() < 255
	    || role_of(brush.color().rgba(), ground_roles()) != QPalette::NoRole)
		return;
	Cell v;
	v.bg = bg_for(brush.color().rgba());
	b.fill(c, v);
}

static bool under_a_sheet(const QWidget *w) {
	return w && qstrcmp(w->style()->metaObject()->className(),
	                    "QStyleSheetStyle") == 0;
}

// The two cells of such a button's brackets. A sheet that gives it padding
// puts the words where it likes, in the middle of two rows as a rule: they are
// at the button's own ends then, in the row the words are in.
static QPair<QPoint, QPoint> button_ends(const QStyleOptionButton *given,
                                         QPainter *p, CellPaintDevice *dev,
                                         const QWidget *w) {
	// Of the whole button: the bevel is asked for less its margin, and the
	// label for the words' part of it.
	QStyleOptionButton whole(*given);
	whole.rect = w->rect();
	const QStyleOptionButton *const b = &whole;
	const QRect ours = button_words(b, w);
	const QRect words = w->style()->subElementRect(QStyle::SE_PushButtonContents,
	                                               b, w);
	if (words == ours) {
		const QRect at = cells_of(ours, p, dev, w);
		const bool menu = b->features & QStyleOptionButton::HasMenu;
		return {at.topLeft() - QPoint(1, 0), at.topRight() + QPoint(menu ? 2 : 1, 0)};
	}
	const int ch = GridMetrics::ch();
	const QRect all = widget_cells(b->rect, p, dev, w);
	const int down = qRound((words.top() + (words.height() - ch) / 2.0
	                         - b->rect.top()) / ch);
	const int row = qBound(all.top(), all.top() + down, all.bottom());
	return {QPoint(all.left(), row), QPoint(all.right(), row)};
}

// What a tab is called. One with an icon and no words, a sidebar's, is called
// by its tool tip, as such a button is: okular's three were empty brackets.
static QString tab_label(const QStyleOptionTab *t, const QWidget *w) {
	if (!t->text.isEmpty()) return t->text;
	const auto *const bar = qobject_cast<const QTabBar *>(w);
	if (!bar) return QString();
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
	const int index = t->tabIndex;
#else
	const auto *const numbered = qstyleoption_cast<const QStyleOptionTabV4 *>(t);
	const int index = numbered ? numbered->tabIndex : -1;
#endif
	return tip_words(bar->tabToolTip(index));
}

// Declared in cell_geometry.h, which says what it is for.
QStringList text_rows(const QString &text, int cells, int most, bool wrap,
                      Qt::TextElideMode mode) {
	if (most == 1 || cells < 1) return { elide_to_cells(text, cells, mode) };
	QStringList out;
	const auto last = [&] { return most > 0 && out.size() == most - 1; };
	const auto rest = [&](int from) {
		out << elide_to_cells(text.mid(from), cells, mode);
		return out;
	};
	for (int from = 0; from < text.size() || out.isEmpty(); ) {
		if (last()) return rest(from);
		int end = from;
		while (end < text.size() && text.at(end) != QLatin1Char('\n')
		       && text.at(end) != QChar::LineSeparator) ++end;
		const QString line = text.mid(from, end - from);
		if (!wrap || text_cells(line) <= cells) {
			out << elide_to_cells(line, cells, mode);
			from = end + 1;
			continue;
		}
		// Between words, and never within one: a number in two rows reads
		// as two, so a word wider than its row is elided there, as Qt has
		// it. The space a line is broken at may hang past the edge.
		QTextBoundaryFinder words(QTextBoundaryFinder::Line, line);
		int start = 0, at = 0, wide = 0, between = 0;
		for (const QString &cl : to_clusters(line)) {
			const int w = cluster_width(cl);
			if (wide + w > cells && between > start && cl != QLatin1String(" ")) {
				QString row = line.mid(start, between - start);
				while (row.endsWith(QLatin1Char(' '))) row.chop(1);
				out << elide_to_cells(row, cells, mode);
				start = between;
				if (last()) return rest(from + start);
				wide = text_cells(line.mid(start, at - start));
			}
			at += int(cl.size());
			wide += w;
			words.setPosition(at);
			if (words.isAtBoundary()) between = at;
		}
		out << elide_to_cells(line.mid(start), cells, mode);
		from = end + 1;
	}
	return out;
}

// The pieces a row may be broken between.
static QStringList words_of(const QString &text) {
	QStringList out;
	QTextBoundaryFinder breaks(QTextBoundaryFinder::Line, text);
	for (int from = 0, to; from >= 0 && from < text.size(); from = to) {
		to = int(breaks.toNextBoundary());
		out << text.mid(from, to < 0 ? -1 : to - from).trimmed();
	}
	return out;
}

// How many pixels the cells of a text's wide clusters are past the width the
// font gives them. Qt measures by the font and a CJK character is narrower in
// it than the two cells it is drawn in.
static int wide_excess(const QString &text, const QFontMetrics &fm) {
	int past = 0;
	for (const QString &cl : to_clusters(text))
		if (cluster_width(cl) == 2)
			past += qMax(0, 2 * GridMetrics::cw() - fm.horizontalAdvance(cl));
	return past;
}

// What Qt's measure of a combo box is short of its widest item in cells.
static int combo_excess(const QComboBox *box) {
	const auto policy = box->sizeAdjustPolicy();
	if (policy != QComboBox::AdjustToContents
	    && policy != QComboBox::AdjustToContentsOnFirstShow) return 0;
	const QFontMetrics fm = box->fontMetrics();
	int by_font = 0, by_cells = 0;
	for (int i = 0; i < box->count(); ++i) {
		const int icon = box->itemIcon(i).isNull()
		    ? 0 : box->iconSize().width() + 4;             // QComboBox's own
		const int wide = fm.horizontalAdvance(box->itemText(i)) + icon;
		by_font = qMax(by_font, wide);
		by_cells = qMax(by_cells, wide + wide_excess(box->itemText(i), fm));
	}
	return by_cells - by_font;
}

// The columns a spin box needs past Qt's measure of it. Its prefix, its suffix
// and a date's own words are in every value it shows.
static int spin_excess(const QAbstractSpinBox *box) {
	QString always = box->text();
	if (const auto *whole = qobject_cast<const QSpinBox *>(box))
		always = whole->prefix() + whole->suffix();
	else if (const auto *real = qobject_cast<const QDoubleSpinBox *>(box))
		always = real->prefix() + real->suffix();
	return wide_excess(always, box->fontMetrics());
}

// Whether a pixel of a table's rows is its own grid line's: Qt adds one to
// what the row's items ask for, which on this grid put a blank or a ruled row
// between two of them every nineteen.
bool row_pays_for_grid(const QWidget *view) {
	const auto *table = qobject_cast<const QTableView *>(view);
	return table && table->showGrid();
}

// Whether a tab stands in a bar down the left or the right side.
static bool side_tab(QTabBar::Shape shape) {
	return shape == QTabBar::RoundedWest || shape == QTabBar::RoundedEast
	    || shape == QTabBar::TriangularWest || shape == QTabBar::TriangularEast;
}

GridStyle::GridStyle() : QProxyStyle(QStyleFactory::create(QStringLiteral("Fusion"))) {}
GridStyle::GridStyle(QStyle *base) : QProxyStyle(base) {}

// Which way a slider runs, for the metrics that measure along its axis. A
// null option means no slider is asking -- Qt queries these metrics without
// one -- and horizontal is the answer that matches what those callers expect.
static bool slider_vertical(const QStyleOption *opt) {
	if (auto *sl = qstyleoption_cast<const QStyleOptionSlider *>(opt))
		return sl->orientation == Qt::Vertical;
	return false;
}

int GridStyle::pixelMetric(PixelMetric m, const QStyleOption *o, const QWidget *w) const {
	const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
	switch (m) {
	// Vertical space is precious and horizontal space is not, which is the
	// rule the spacings below already state -- one column between items and
	// nothing between rows. The margins said the opposite: a whole ROW above
	// the first widget and another below the last, on a screen with
	// twenty-four of them.
	//
	// It cost more than the eight per cent. Measured on an 80x1 terminal, a
	// window with a plain QVBoxLayout rendered ENTIRELY BLANK -- the menu bar
	// sat at y=19, one row below the only row there was. That was written up
	// as Qt's default nine-pixel margins rounding badly and it was neither
	// Qt's nor rounding: it was this line.
	//
	// Left and right keep a column. A column of eighty is cheap where a row
	// of twenty-four is not, and the indent is what stops text touching the
	// screen edge.
	// AND IT YIELDS BELOW THREE COLUMNS, set by the copyright holder
	// 2026-10-19 after 8.458 measured what the paragraph above costs at the
	// other end of its own assumption. Two columns of margin leave nothing
	// for content on a terminal one or two wide, so the indent that "stops
	// text touching the screen edge" becomes the entire screen.
	//
	// THE TERMINAL'S WIDTH, not the widget's, and that is measured rather
	// than chosen. A window whose layout minimum exceeds the screen does
	// not shrink to fit -- traced, `resize(cells(1, 4))` on a form holding
	// one label leaves a 60-pixel window, and section 7 scrolls it. So the
	// widget is six columns wide while the user can see one, and a clamp on
	// `w->width()` would never fire in the case that reported this. Worse,
	// it would fire inconsistently: the margin is asked for repeatedly, and
	// the early queries see 10 px where the later ones see 60, so the answer
	// would depend on which query Qt kept.
	//
	// The widget is the fallback for when there is no terminal at all -- no
	// run, as in most of this suite -- where it is the only room there is to
	// measure, and where nothing is being scrolled to confuse it.
	case PM_LayoutLeftMargin: case PM_LayoutRightMargin: {
		const QSize term = terminal_cells();
		const int room = term.isEmpty() ? (w ? w->width() / cw : 0)
		                                : term.width();
		return room > 0 && room < 3 ? 0 : cw;
	}
	case PM_LayoutTopMargin:  case PM_LayoutBottomMargin:  return 0;
	case PM_LayoutHorizontalSpacing:                       return cw;
	case PM_LayoutVerticalSpacing:                         return 0;
	case PM_ScrollBarExtent:                               return cw;
	// The close button QTabBar builds for a closable tab. Qt sizes it from
	// these and nothing overrode them, so it came out 20x20 -- off the grid
	// vertically, and reported by the guard as a widget the application
	// cannot reach to fix, which is exactly the class that would otherwise
	// have to be exempted by name. A cell is the right size for it: what it
	// holds is one glyph.
	case PM_TabCloseIndicatorWidth:                        return cw;
	case PM_TabCloseIndicatorHeight:                       return ch;
	case PM_DefaultFrameWidth:                             return cw;   // section 16.3: must be cell-safe
	case PM_ButtonMargin:                                  return cw;
	case PM_FocusFrameHMargin: case PM_FocusFrameVMargin:  return 0;
	case PM_MenuPanelWidth:                                return cw;
	// The menu BAR gets none, and the two were sharing a case. A panel width
	// is applied on every side, so a horizontal cell used as a VERTICAL inset
	// put every item at y=10 in a bar 19 tall: each one straddled two rows
	// and hung below the bar it belonged to, and nothing was drawn where the
	// bar was. A popup menu genuinely wants its border, which is why it keeps
	// cw; a menu bar has no border to draw on a grid.
	case PM_MenuBarPanelWidth:                             return 0;
	case PM_IndicatorWidth:                                return 3 * cw;
	case PM_IndicatorHeight:                               return ch;
	case PM_ExclusiveIndicatorWidth:                       return 3 * cw;
	case PM_ExclusiveIndicatorHeight:                      return ch;
	// section 17.1 audit -- every metric that shapes geometry lands on the grid:
	case PM_SplitterWidth:                                 return cw;
	// An MDI subwindow's title bar, which Qt sizes at 24 pixels against a
	// 19-pixel row -- measured. Off the grid, so the bar straddled two rows
	// and its title landed in neither: two frame lines and no name, in a
	// window whose whole point is being one of several. One row, like every
	// other thing here that holds a line of text.
	case PM_TitleBarHeight:                                return ch;
	// And its border has a cell on each side. Qt's four pixels round to none
	// where a cell is ten wide, and what was in the window stood on the
	// border; at eight they were a cell on the left and none on the right.
	// Nor was a press in those cells within four pixels of the edge, so no
	// window could be made larger. No more than half a row, since the top's
	// are taken from the title and a press there is to move the window.
	case PM_MdiSubWindowFrameWidth:                        return qMin(cw, ch / 2);
	case PM_MenuHMargin:                                   return 0;
	// The vertical half of a popup's frame, which PM_MenuPanelWidth cannot
	// supply: it is one number and a cell is not square. A panel of `cw` is a
	// whole column and 10/19 of a row, so a combo box's popup came out 3.05
	// cells tall -- measured, 220x58 px with its list view at y=10 -- and the
	// second item drew ON the frame's bottom border:
	//
	//     +--------------------+
	//     | v alpha            |
	//     +   beta             +
	//
	// the same fault as the group box in another widget. This margin makes the
	// vertical frame up to a whole row, so the panel costs one column on each
	// side and one row on each side.
	case PM_MenuVMargin:                                   return ch - cw;
	case PM_MenuBarHMargin: case PM_MenuBarVMargin:        return 0;
	case PM_MenuBarItemSpacing:                            return 2 * cw;
	case PM_TabBarTabHSpace:                               return 2 * cw;
	case PM_TabBarTabVSpace:                               return 0;
	case PM_TabBarBaseHeight: case PM_TabBarBaseOverlap:   return 0;
	case PM_TabBarTabShiftHorizontal:
	case PM_TabBarTabShiftVertical:                        return 0;
	case PM_ProgressBarChunkWidth:                         return cw;
	// Along the axis and across it, which these did not distinguish. Qt
	// treats PM_SliderLength as the handle's size ALONG the slider, so
	// 3 * cw for a vertical one is 30 px against a 19 px row -- 1.58 rows,
	// fractional on the axis it measures. The drawing paints a handle ONE
	// cell long, so that is what the metric says, and the thickness is the
	// cell across the axis.
	case PM_SliderThickness: case PM_SliderControlThickness:
		return slider_vertical(o) ? cw : ch;
	case PM_SliderLength:
		return slider_vertical(o) ? ch : cw;
	case PM_CheckBoxLabelSpacing:
	case PM_RadioButtonLabelSpacing:                       return cw;
	case PM_ToolBarItemMargin: case PM_ToolBarItemSpacing: return 0;
	case PM_ToolBarFrameWidth:                             return 0;
	// A terminal toolbar cannot be dragged, so its grip is nothing rather
	// than the nine pixels Fusion reserves -- which was pushing every tool
	// button off the grid by most of a cell. The separator and the overflow
	// arrow each get a whole cell, being things that are actually drawn.
	case PM_ToolBarHandleExtent:                           return 0;
	case PM_ToolBarSeparatorExtent:                        return cw;
	case PM_ToolBarExtensionExtent:                        return cw;
	// Icons are not drawn at all (see SH_ToolButtonStyle below), so reserving
	// room for one spends cells on nothing.
	case PM_ToolBarIconSize:                               return 0;
	// The one metric in this switch that was never gridded, and it cost a
	// message box half a cell of height it could not use: Fusion answers 48
	// px, which is 2.53 rows and 4.8 columns, so the dialog came out 3.5
	// cells tall. Two whole rows keeps it a PICTURE -- 4x2 cells, still above
	// the "two cells in each direction" the placement rule wants -- and makes
	// the dialog 3.0 cells. Whether it should be a glyph instead is a
	// different question and the copyright holder's; this is the same
	// rounding every other metric here already does.
	case PM_MessageBoxIconSize:                            return 2 * ch;
	// One number for both ways, so a row: a line between two docks has the row
	// it is dragged by, and at a column's width it was in another's.
	case PM_DockWidgetSeparatorExtent:                     return ch;
	case PM_HeaderMargin:                                  return 0;
	case PM_HeaderGripMargin:                              return cw;
	// A header's default SECTION size, which is where every row and column of
	// an item view comes from: a QTableView takes its row height from the
	// vertical header's default and its column width from the horizontal
	// one's, whether or not either header is shown.
	//
	// Fusion answers 30 px for the vertical one. That is 1.58 rows at ch = 19,
	// so a four-row table put its model rows on buffer rows 1, 3, 4 and 6 --
	// a blank line between the first two and none between the next -- and a
	// selected row reversed TWO buffer rows, its own and the top of the one
	// below. Measured, with the section size left at the default: rows at
	// pixel 0, 30, 60, 90 on a 19-pixel grid.
	//
	// The horizontal one is 100 px, and it is on the grid HERE only because
	// this machine's cell happens to be 10 px wide. It is the same wrong
	// number as the vertical one; nothing on this machine can see it, which
	// is why the check that pins it asks at a second cell size rather than
	// dividing this one by cw. Ten columns is the same default said in the
	// unit the grid is measured in.
	case PM_HeaderDefaultSectionSizeVertical:              return ch;
	// A tree's indent band is both the expander's picture and its hit
	// target: QTreeView::drawBranches and itemDecorationRect build the same
	// rectangle from this. QCommonStyle answers a hardcoded 20 px, so the
	// band is a whole number of cells only where cw divides 20 -- at cw = 8
	// it rounds to three cells, the glyph is drawn in a cell whose centre is
	// past the band's right edge, and the expander cannot be clicked at any
	// level. Two columns, which is the same 20 px on this machine said in
	// the unit the grid is measured in, so nothing here moves.
	case PM_TreeViewIndentation:                           return 2 * cw;
	// The sort indicator's cell. QCommonStyle answers `fontMetrics.height()
	// * 5 / 8`, a pixel count that need not be a whole column -- and both
	// SE_HeaderLabel and SE_HeaderArrow are derived from it by INDEPENDENT
	// roundings, so where it lands on a half cell the arrow takes the
	// label's last cell. That cell is the ellipsis whenever the label was
	// elided, so a truncated column would read as a complete one that
	// happens to be sorted. One column, which no rounding can disagree
	// about. Not reachable at this machine's 10x19 or at the 8x16 default
	// -- it needs the mark to land on a half column -- which is exactly why
	// the metric rather than a rendering is what is asserted.
	case PM_HeaderMarkSize:                                return cw;
	// A menu's two strips, both of which QCommonStyle answers as 10 px --
	// no whole number of rows at either cell size. They are HEIGHTS, and
	// each is added to the y-origin of every item below it, so an ungridded
	// one displaces the whole menu rather than just itself.
	//
	// The tearoff is reachable today: QMenu::setTearOffEnabled(true) puts it
	// into base_y for every item. The scroller is not -- a menu scrolls only
	// under SH_Menu_Scrollable, which nothing here turns on, and a combo's
	// popup is never shortened because every qtty window carries
	// WA_DontShowOnScreen, so Qt does not bound it to a screen. Answered
	// anyway, because the two are the same number in the same arithmetic and
	// fixing one while leaving the other is how a pair drifts.
	case PM_MenuScrollerHeight:
	case PM_MenuTearoffHeight:                             return ch;
	case PM_HeaderDefaultSectionSizeHorizontal:            return 10 * cw;
	default:                                               return QProxyStyle::pixelMetric(m, o, w);
	}
}

// section 5.3: a size for every ContentsType, rather than one rule for all of
// them. Snapping the proxy's answer up was the first version and it is wrong in
// the direction that matters: Fusion sizes a control for a mouse, so a check
// box asks for 25 pixels against a 19-pixel cell and a push button for 27, and
// rounding those up gives two and three ROWS for a control that occupies one.
//
// Measured before this was written, at cw=10 ch=19: check box and radio button
// came out 38 (2 cells), push button, line edit and combo box 57 (3 cells).
// Only QLabel was right, and only because its height already equals the line
// height. A dialog of five controls was therefore twice as tall as it needed to
// be, and -- the reason this surfaced -- a control two cells tall puts its
// indicator on one row and its text on the other, which is the off-by-one
// vertical centring section 16 recorded and could not place.
//
// So a single-line control is one cell tall by construction. The width still
// snaps up, because a width is a count of characters and rounding one down
// truncates text.
// The close button on a closable tab. QTabBar places it inside the tab rect
// at a pixel offset, so it lands between columns however it is sized -- and
// the guard reports it, correctly, as a widget the application cannot reach.
//
// Answered rather than exempted, which is the choice worth recording. An
// exemption would silence the report and leave the button drawn half in one
// cell and half in the next; snapping the rectangle the style is asked for
// puts it in a cell, which is where a one-glyph button belongs. The
// exemption list exists for widgets nothing can place, and this is not one
// of them: the style is asked, so the style can answer.
QRect GridStyle::subElementRect(SubElement se, const QStyleOption *opt,
                                const QWidget *w) const {
	return valid_rect(sub_element_rect(se, opt, w), opt);
}

QRect GridStyle::sub_element_rect(SubElement se, const QStyleOption *opt,
                                  const QWidget *w) const {
	if (se == SE_PushButtonContents)
		if (const auto *b = qstyleoption_cast<const QStyleOptionButton *>(opt))
			if (b->rect.height() >= GridMetrics::ch())
				return button_words(b, w);
	QRect r = QProxyStyle::subElementRect(se, opt, w);
	// The vertical half of a framed widget's inset, which
	// PM_DefaultFrameWidth cannot supply: it is one number and a cell is not
	// square. QFrame insets its contents -- and QAbstractScrollArea its
	// VIEWPORT -- by that number on all four sides, so a view's first model
	// row sat ten pixels down a nineteen-pixel row. Measured: the viewport's
	// origin was 10,10. Same fault and same remedy as PM_MenuVMargin, which
	// exists because PM_MenuPanelWidth could not say the vertical half
	// either.
	//
	// Only an inset this style produced: a Box or Panel frame is inset by
	// its own lineWidth and is not ours to move, and NoFrame has none.
	//
	// And nothing below THREE rows. Two borders and a content row is the
	// smallest thing this can describe: at exactly two rows the subtraction
	// gives a height of zero, which is not a rectangle Qt should be handed
	// -- QRect calls it invalid, and QFrame derives its four widths from it.
	// Below that the frame keeps Fusion's answer, which is wrong by less
	// than an empty viewport is.
	// A QTabWidget's page must clear the frame that is actually DRAWN.
	//
	// The frame around a tab widget's pane is one cell wide here, because
	// PM_DefaultFrameWidth is a cell; the page rect the base style computes
	// is inset by its own pixel frame width, two pixels. So the page began
	// inside the drawn border, and a framed child -- an item view, which is
	// a QFrame and carries a StyledPanel by default -- put its own edge in
	// the column next to the tab's. Reported from fuzzypickles as a chat tab
	// that "opens with two corners and runs two rules down both panes", and
	// reproduced exactly: their panes are QTreeWidget and QListWidget.
	//
	// This is not the border-merging question, which is a policy and is
	// open. It is an inset disagreeing with the border it exists to clear.
	// AND ON BOTH AXES, which this arm did not do for its first fix. The
	// paragraph above argues from the border that is DRAWN, and a drawn
	// border has a top and a bottom as surely as it has sides -- but only
	// the horizontal inset was stated in cells, while r.top() and
	// r.height() kept the base style's two PIXELS. Two pixels of a
	// nineteen-pixel row round to none, so a tab page began on the pane's
	// own top rule and a framed child drew its corner into it.
	//
	// Found by rendering netcfgd's nesting for 8.747: with the group box's
	// margins repaired, its title row came to rest on the pane's top rule,
	// `interface` reading along a border rather than above one. The
	// horizontal fault fuzzypickles reported, turned ninety degrees, and
	// invisible for as long as it was because the fixture that found the
	// first one scans a ROW for two vertical bars -- a scan that cannot
	// ask the question about the axis it runs along.
	//
	// Each axis falls back on its own, so a pane too short to clear its
	// border still keeps whatever the base style said about the other one.
	//
	// And none at all in document mode, where no border is drawn.
	const auto *const tabs = qstyleoption_cast<const QStyleOptionTabWidgetFrame *>(opt);
	if (se == SE_TabWidgetTabContents && opt && !(tabs && tabs->lineWidth <= 0)) {
		const int cw = GridMetrics::cw();
		const int ch = GridMetrics::ch();
		const QRect pane = QProxyStyle::subElementRect(SE_TabWidgetTabPane,
		                                              opt, w);
		const bool wide = pane.isValid() && pane.width() > 2 * cw;
		const bool tall = pane.isValid() && pane.height() > 2 * ch;
		if (wide || tall)
			return QRect(wide ? pane.left() + cw : r.left(),
			             tall ? pane.top() + ch : r.top(),
			             wide ? pane.width() - 2 * cw : r.width(),
			             tall ? pane.height() - 2 * ch : r.height());
	}
	if ((se == SE_FrameContents || se == SE_ShapedFrameContents) && opt) {
		const int ch = GridMetrics::ch();
		const int fw = pixelMetric(PM_DefaultFrameWidth, opt, w);
		if (r.top() - opt->rect.top() == fw
		    && opt->rect.bottom() - r.bottom() == fw) {
			// Below three rows there is no room for two border rows AND a
			// content row, so the content takes the whole rectangle. This
			// used to keep Fusion's answer instead, with an r.isValid()
			// guard above and a `height() >= 3 * ch` floor here, and the
			// comment said Fusion's was "wrong by less than an empty
			// viewport is".
			//
			// Measured, Fusion's answer IS an empty viewport: it insets by
			// PM_DefaultFrameWidth on all four sides, which at two rows
			// leaves nearly nothing and at one row is NEGATIVE. A
			// QListWidget two rows tall drew its frame, drew its scroll
			// bar, and drew no items at all -- 14 of 840 calls in the suite
			// returned an invalid base rect and 229 more took the floor.
			//
			// The isValid() guard was the worse half, and it is the same
			// mistake SE_LineEditContents below says in as many words that
			// it refused to copy: r is invalid in precisely the case that
			// needs correcting, so guarding on it declines exactly there.
			if (opt->rect.height() >= 3 * ch)
				return QRect(r.left(), opt->rect.top() + ch, r.width(),
				             opt->rect.height() - 2 * ch);
			// Below that, override ONLY where Qt's own answer is smaller
			// than a single row -- which is where it stops being a viewport
			// at all. The frame's border rows are given up rather than the
			// content, because a list that shows its items inside a broken
			// border is usable and a perfect border around nothing is not.
			//
			// Both halves of the condition are load-bearing. `r.height() <
			// ch` is what separates a real shortage from a frame that is
			// merely tight; the height being a whole number of rows is what
			// keeps this away from a widget that has not been laid out yet.
			//
			// That second half is the one that had to be measured. Qt asks
			// a widget about its frame before anything has sized it, at
			// QWidget's default 100x30 -- and 30 px is not a whole number of
			// 19 px rows, while every laid-out height in this style is,
			// because GridSnap put it there. Without the test, a combo
			// box's popup answered that question about its own unlaid-out
			// self, collapsed its margins, and the collapse shrank it and
			// kept it collapsed: measured, 76 px became 56, which is three
			// rows less one pixel and no longer a whole number of anything.
			if (opt->rect.height() > 0 && opt->rect.height() % ch == 0
			    && r.height() < ch)
				return QRect(r.left(), opt->rect.top(),
				             r.width(), opt->rect.height());
		}
	}
	// The VERTICAL half of a line edit's inset, from the same number and for
	// the same reason. QLineEdit puts PM_DefaultFrameWidth into lineWidth and
	// QCommonStyle insets by it on all four sides, so a one-row field's
	// contents rect comes out 19 - 2 * 10 = -1 pixels tall. QRect calls that
	// invalid, and Qt then hands it to setClipRect() and to the alignment
	// arithmetic without asking.
	//
	// Centred text survived it by cancellation -- a symmetric inset drops out
	// of the centring formula exactly -- which is why nothing noticed. Top-
	// and bottom-aligned text reads the rect's own y and height instead, and
	// landed a row outside the clip: measured, a one-row field with
	// AlignTop rendered BLANK, all six characters of it.
	//
	// The HORIZONTAL inset is kept and is not incidental: PE_PanelLineEdit
	// writes '[' at the first cell and ']' at the last, so a column each side
	// is exactly what the drawing reserves. Only the second axis needs
	// saying, as PM_MenuVMargin already does for PM_MenuPanelWidth.
	//
	// No isValid() guard here, deliberately: r is invalid in precisely the
	// case being fixed, and copying the one above would make this a no-op at
	// one row -- the whole of the defect. The frameless test is
	// r.top() > opt->rect.top(), which is false exactly when lineWidth is 0,
	// so a combo's and a spin box's inner editors are untouched by
	// construction rather than by a class list.
	if (se == SE_LineEditContents && opt && r.top() > opt->rect.top()) {
		const int ch = GridMetrics::ch();
		// Nothing below three rows, as above: two borders and a content row.
		const int v = opt->rect.height() >= 3 * ch ? ch : 0;
		return QRect(r.left(), opt->rect.top() + v,
		             r.width(), opt->rect.height() - 2 * v);
	}
	// The cells the check box is DRAWN in. Both CE_ItemViewItem here and
	// CellItemDelegate put "[x]" at one cell of indent, so cells 1, 2 and 3
	// of the item. QCommonStyle builds this rectangle from PM_IndicatorWidth
	// -- which this style answers correctly, three cells -- and a margin of
	// PM_FocusFrameHMargin + 1, i.e. one PIXEL, so it lands at cells 0, 1
	// and 2. One cell apart from the picture at every cell size, which is
	// not the parity accident the scroll bar's arrows had.
	//
	// Measured before this: clicking the blank indent cell toggled the item
	// and clicking the box's own closing bracket did nothing.
	//
	// Full item height on purpose. The box is drawn on one row and the item
	// may be taller, but those columns hold nothing else -- the text starts
	// after them -- so a click anywhere in them means the box, and demanding
	// the exact row would mean deriving it twice, once here and once in each
	// of the two drawing paths.
	//
	// And at the trailing edge under RightToLeft, by leading_edge(), because
	// Qt puts it there: measured, Fusion answers 3..16 on a 180px item going
	// one way and 163..176 going the other, while this answered 10..39 in
	// both. A check box on the wrong side is not a cosmetic mirror -- this
	// rectangle is what QAbstractItemView tests a click against, so the
	// column that toggles the item was the one the box was not drawn in.
	if (se == SE_ItemViewItemCheckIndicator && opt) {
		const int cw = GridMetrics::cw();
		if (r.isValid())
			// CLAMPED TO THE ITEM, which it was not. The box is three cells
			// at one cell of indent, so an item narrower than four cells
			// got a rectangle running past its own right edge -- measured,
			// a three-cell item answered 10,0 30x19 against an item of
			// 0,0 30x19, one cell over. This rectangle is what a click on
			// the check box is tested against, so the escape means a press
			// one cell OUTSIDE a narrow checkable item toggles it.
			//
			// Intersected rather than declined -- by the wrapper, which is
			// where the one clamp lives: part of the box is visible in a
			// narrow item and a click there should still reach it,
			// which is the difference from the scroll bar's arrows at
			// 8.549 -- those are not drawn at all below two cells, so they
			// decline the cell instead.
			//
			// 8.566 gave the TEXT rectangle of this same family its guard;
			// this is the adjacent element, missed because the fault is
			// containment rather than a negative dimension. Qt's own answer
			// stays inside at every width -- 3,2 14x14 -- so there was
			// nothing upstream to inherit this from.
			return QRect(leading_edge(opt->rect.left(), opt->rect.right(),
			                          cw, 3 * cw, opt->direction),
			             opt->rect.top(), 3 * cw, opt->rect.height());
	}
	// AND THE CELLS THE TEXT IS DRAWN IN, which nothing here answered and
	// which is not only about drawing: Qt's own delegate places an inline
	// EDITOR at this rectangle, so F2 on an editable item opened a field
	// whose text sat one CELL left of the text it was replacing. Measured on
	// a QListWidget: the delegate draws 's' in column 2 and the editor drew
	// it in column 1, so a rename jumped the name sideways as it began and
	// back as it ended.
	//
	// The arithmetic is CE_ItemViewItem's own -- one cell of indent, four
	// more when the item carries a check indicator, which is the box and the
	// space after it -- for the same reason the check rectangle above
	// carries it: two places deriving one picture is how they come to
	// disagree, and the picture is the one the user sees.
	//
	// GridStyle draws CE_ItemViewItem itself and never asks this, so the
	// only consumer under a cell device is the editor. A GUI build never
	// installs this style at all, which is where the inertness rule does the
	// work a painter check would do in drawControl().
	if (se == SE_ItemViewItemText && opt) {
		const int cw = GridMetrics::cw();
		int in = cw;
		if (auto *vi = qstyleoption_cast<const QStyleOptionViewItem *>(opt)) {
			if (vi->features & QStyleOptionViewItem::HasCheckIndicator)
				in += 4 * cw;
		}
		// The text region keeps its WIDTH and changes which end it starts
		// at, which is what Qt does: the indent and the box are at the
		// leading edge, so the label has the rest of the row whichever way
		// round that is. This is also where an inline editor is placed, so
		// an unmirrored answer put a rename box over the check column.
		if (opt->rect.width() > in)
			return QRect(leading_edge(opt->rect.left(), opt->rect.right(), in,
			                          opt->rect.width() - in, opt->direction),
			             opt->rect.top(),
			             opt->rect.width() - in, opt->rect.height());
	}
	if (se == SE_TabBarTabRightButton || se == SE_TabBarTabLeftButton) {
		const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
		r.moveLeft(qRound(double(r.left()) / cw) * cw);
		r.moveTop(qRound(double(r.top()) / ch) * ch);
		// Nothing else. A version of this moved the button to the cell
		// before the tab's closing bracket, on the theory that snapping put
		// it in a cell but not the right one -- and removing that again
		// changed no rendered cell, because once the bracket spans the whole
		// tab (CE_TabBarTab) Qt's own position is already inside it. The
		// sabotage said so, and the line came out: a fix that cannot be shown
		// to do anything is a fix for a defect that was somewhere else.
		//
		// Down the side the second row is the button's (CT_TabBarTab). Qt
		// puts it at the end a tab's words run to, which for a bar on the
		// right is the top: the row the words are on.
		if (const auto *t = qstyleoption_cast<const QStyleOptionTab *>(opt))
			if (side_tab(t->shape) && t->rect.height() >= 2 * ch
			    && r.top() < t->rect.top() + ch)
				r.moveTop(t->rect.top() + ch);
	}
	// Measured 2026-10-21, each widget asked only for ITS OWN sub-elements
	// at 1, 2, 3, 6 and 14 cells: 18 of 90 answers came back with a negative
	// dimension, and valid_rect() above says why that matters.
	//
	//     pushbutton  SE_PushButtonContents    120x-1 at EVERY width
	//     pushbutton  SE_PushButtonFocusRect   118x-5 at every width
	//     checkbox    SE_CheckBoxContents      -30x19 below four cells
	//     radio       SE_RadioButtonContents   -30x19 below four cells
	//
	// Clamped rather than given a shape, deliberately. Nothing in this
	// library consults those four -- CE_PushButtonLabel and CE_CheckBox are
	// drawn here, so the base style's label path never runs -- and inventing
	// a contents rect for a sub-element with no consumer would be choosing a
	// layout nobody asked for. Clamping removes the invalid value and leaves
	// the shape to whoever finds a use for it.
	return r;
}

// One row for a title, none without one. A check box in the title takes the
// same row, which is why this asks the option rather than the text alone.
static int title_rows(const QStyleOptionComplex *opt) {
	if (auto *gb = qstyleoption_cast<const QStyleOptionGroupBox *>(opt))
		return (!gb->text.isEmpty()
		        || (gb->subControls & QStyle::SC_GroupBoxCheckBox)) ? 1 : 0;
	return 0;
}

// THE SAME FUNNEL AS subElementRect()'s, and the group box is why it is
// needed on this surface too. Measured 2026-10-22, with the widget's own
// option rather than SC_All: below five cells a checkable group box answered
// an indicator, a title and a contents rect reaching past its right edge,
// and the contents rect is what QGroupBox turns into its contents margins --
// so the children of a narrow box were laid out outside it. The same
// qMax(cw, width - inset) floor that put the spin box's arrows on its value
// in 8.479, one control along.
//
// Wrapped rather than clamped at each `return`, because 8.477 measured what
// per-site clamping costs: the clamp at the final return fixed 16 of 18
// negative rects and the two branches that correct a case of their own
// returned before reaching it.
QRect GridStyle::subControlRect(ComplexControl cc, const QStyleOptionComplex *opt,
                                SubControl sc, const QWidget *w) const {
	const QRect r = sub_control_rect(cc, opt, sc, w);
	// ONE SUB-CONTROL'S ANSWER OUTLIVES THE QUESTION, so the funnel cannot
	// have its vertical axis.
	//
	// QGroupBox asks for SC_GroupBoxContents exactly once, from
	// calculateFrame() by way of setTitle(), and turns the answer into
	// contents margins it caches for the widget's whole life; no resize
	// asks again. In a constructor the box is still a fresh widget's
	// 100x30 -- one and a half rows, too short for a title row, the
	// frame's top row and a row of contents -- so the rectangle lies
	// entirely BELOW opt->rect and the intersection empties it. QGroupBox
	// reads an empty rect as margins of (0, 0, width, height).
	//
	// Measured on netcfgd's reported nesting, a 48x11-cell titled box:
	// margins (0, 0, 100, 30) where (10, 38, 10, 19) was due. Its child
	// then started on the title's own row and lost ten columns at the
	// right, so the child's frame painted over the title -- "interface"
	// rendering as a bare "i" -- over the frame's top row, and over its
	// own bottom rule.
	//
	// 8.476 added the funnel for a NARROW box, where it is right and where
	// the pins record its answers, so the horizontal axis keeps it. The
	// vertical axis is handed back raw: clamping a rectangle against a
	// transient size poisons a value that outlives it, and a collapsed
	// width still answers QRect() so a declined part stays declined.
	if (cc == CC_GroupBox && sc == SC_GroupBoxContents
	    && opt && !opt->rect.isEmpty()) {
		const int left = qMax(r.left(), opt->rect.left());
		const int right = qMin(r.right(), opt->rect.right());
		if (right < left) return QRect();
		return QRect(left, r.top(), right - left + 1, r.height());
	}
	return valid_rect(r, opt);
}

QRect GridStyle::sub_control_rect(ComplexControl cc,
                                  const QStyleOptionComplex *opt,
                                  SubControl sc, const QWidget *w) const {
	const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
	// AN MDI WINDOW'S BUTTONS ARE A CELL EACH, inside the border's corner. Qt
	// spaces them by pixels, which put two in neighbouring cells at one cell
	// size and a gap between them at another. Its answer still says whether
	// the window has the button at all.
	if (cc == CC_TitleBar && opt
	    && (sc == SC_TitleBarCloseButton || sc == SC_TitleBarMaxButton
	        || sc == SC_TitleBarNormalButton || sc == SC_TitleBarMinButton)) {
		const auto had = [&](SubControl of) {
			return !QProxyStyle::subControlRect(cc, opt, of, w).isEmpty();
		};
		if (!had(sc)) return QRect();
		int from_end = 1;                      // the corner
		for (SubControl of : { SC_TitleBarCloseButton, SC_TitleBarMaxButton,
		                       SC_TitleBarNormalButton, SC_TitleBarMinButton }) {
			if (of == sc) break;
			if (had(of)) ++from_end;
		}
		const QRect r = opt->rect;
		return visualRect(opt->direction, r,
		                  QRect(r.left() + (r.width() / cw - 1 - from_end) * cw,
		                        r.top(), cw, r.height()));
	}
	if (cc == CC_SpinBox && opt) {
		// The same fault as the combo below, in the same place, and it cost
		// more: the spin box's internal QLineEdit came out 280x13+3+3 inside a
		// one-cell spin box -- Fusion's three-pixel inset and a thirteen-pixel
		// height in a nineteen-pixel cell -- so the value did not reach the
		// buffer at all. A spin box whose value can be changed and cannot be
		// read.
		const QRect r = opt->rect;
		// The arrows change SIDE with the layout direction, and Qt does it
		// by mirroring the rect: measured with Qt's own subControlRect on a
		// 120px box, SC_SpinBoxUp is at 108..121 under LeftToRight and at
		// -2..11 under RightToLeft. This file answers in cells and cannot
		// inherit that, so the mirror is here -- and in the drawing below,
		// which is the same pair as the scroll bar's.
		const bool rtl = opt->direction == Qt::RightToLeft;
		// AND THE OPTION'S OWN TWO FLAGS, which neither this nor the drawing
		// read: `frame` and `buttonSymbols`. A spin box asked for neither --
		// `setFrame(false)`, `setButtonSymbols(NoButtons)`, which is what a
		// table-cell editor or a compact form asks for -- got a frame and a
		// pair of arrows anyway, and the two cells they stand in were taken
		// out of the edit field for nothing.
		//
		// Derived from the same two values here and in the drawing, because
		// the comment below records what a disagreement between them costs:
		// an arrow drawn in a cell a click does not reach.
		//
		// AND THE WIDTH, through spin_cells(), which the first version of
		// this did not ask: both flags were read and the floor was not, so
		// an arrow could be placed outside the widget or on top of the
		// value. That helper's comment has the table.
		const SpinCells div = spin_cells(opt, r.width() / qMax(1, cw));
		const int edge = div.edge * cw;
		const int arrows = div.arrows * cw;
		// The frame rows, in ONE expression shared by the edit field and by
		// the two arrow cells. It was the field's alone: 9c34bf8 inset the
		// field so it stopped painting over the border, and left the arrows
		// claiming the full height. Measured at 18x3 -- the top row drew a
		// plain `----` border and answered SC_SpinBoxUp and SC_SpinBoxDown
		// for the two cells of it above the arrows, so clicking the border
		// stepped the value and the bottom border did it too. The glyphs are
		// drawn on the middle row only, which is why the box looked right.
		//
		// Qt's own QCommonStyle insets these by PM_SpinBoxFrameWidth for the
		// same reason. Half a fix is worse than neither here: the border is
		// drawn correctly and the click is wrong, which is this file's
		// standing "an arrow drawn in a cell a click does not reach" fault
		// pointed the other way -- a cell a click reaches with no arrow in it.
		const bool inner = edge && r.height() >= 3 * ch;
		// Written out per side rather than derived from an offset, after
		// the derived version put SC_SpinBoxUp one cell inside where the
		// arrow is drawn -- which is the same off-by-one this arm was
		// written to fix, reintroduced by being clever about the mirror.
		const auto cell_at = [&](int x) {
			return QRect(x, inner ? r.top() + ch : r.top(), cw,
			             inner ? r.height() - 2 * ch : qMax(ch, r.height()));
		};
		switch (sc) {
		case SC_SpinBoxEditField: {
			// NOT qMax(cw, ...), which is what manufactured the overlap: a
			// floor on the field alone widened it over a neighbour rather
			// than making room. spin_cells() guarantees a cell is left, so
			// the subtraction stands on its own; the qMax(0) is for a
			// widget narrower than one cell, where an empty rect is the
			// honest answer and a cell-wide one would stick out.
			return QRect(rtl ? r.left() + edge + arrows : r.left() + edge,
			             inner ? r.top() + ch : r.top(),
			             qMax(0, r.width() - 2 * edge - arrows),
			             inner ? r.height() - 2 * ch : qMax(ch, r.height()));
		}
		// A cell each, side by side, rather than a cell split in half. The
		// halves were r.height()/2 apart -- nine pixels on a nineteen-pixel
		// cell -- so both rectangles covered the same cell and only the first
		// could be clicked.
		case SC_SpinBoxUp:
			// An empty rect when there are no buttons, which is what Qt's own
			// styles answer: a control that is not drawn is not one a click
			// can reach, and a rect for it would be a cell that swallows a
			// press meant for the text.
			if (!arrows) return QRect();
			return cell_at(rtl ? r.left() + edge + cw
			                   : r.right() + 1 - edge - 2 * cw);
		case SC_SpinBoxDown:
			if (!arrows) return QRect();
			return cell_at(rtl ? r.left() + edge : r.right() + 1 - edge - cw);
		case SC_SpinBoxFrame:
			return r;
		default:
			break;
		}
	}
	// The tool button's menu area. It draws a down-arrow glyph in the cell before its
	// closing bracket -- the affordance that says a menu is there -- and Qt
	// asked SC_ToolButtonMenu, which QCommonStyle builds from
	// PM_MenuButtonIndicator: 12 px, ungridded. At a ten-pixel cell the live
	// band is the last 12 px, which is the closing BRACKET and not the
	// arrow. Measured: pressing the arrow cell fired the default action and
	// opened nothing.
	//
	// The arrow's cell, and only that. The bracket is the button's own
	// frame, drawn for a button with no menu as well, so it belongs to the
	// button -- one meaning per cell, which is the rule the spin box's two
	// arrows established here.
	// AND THE BUTTON'S OWN PART, which was left to the base style and is
	// the half this arm did not do. QCommonStyle answers SC_ToolButton as
	// the rect less PM_MenuButtonIndicator -- 12 px again -- so on a
	// one-cell button it came back **-2 pixels wide**, and at every width
	// it ran 8 px into the arrow's cell. Two parts of one control claiming
	// one cell is what the hit test resolves by bit order rather than by
	// intent: SC_ToolButton is the lower bit, so the arrow's cell answered
	// "button".
	//
	// Measured 2026-10-21, and it had never been asked: the sub-control
	// sweep in 8.476 and the negativity tally in 8.477 cover the spin box,
	// the combo, both scroll bars and the group box, and the TOOL BUTTON is
	// in neither. "120 of 120 clean" was true of what it asked.
	//
	// The closing bracket's cell is claimed by neither part, deliberately.
	// The arrow sits one cell in from the end, so the button's own region
	// is everything before the arrow PLUS the bracket after it, and a
	// rectangle cannot be two pieces. The comment above says the bracket
	// belongs to the button, and that stays true of the drawing; what a
	// click on it reaches is QToolButton's business either way, since a
	// press anywhere in a button triggers it. Declining a cell is this
	// file's existing answer for a part it cannot place -- the scroll bar
	// declines both arrows at one cell rather than putting them where they
	// are not drawn.
	if (cc == CC_ToolButton && opt
	    && (sc == SC_ToolButtonMenu || sc == SC_ToolButton)) {
		if (auto *tb = qstyleoption_cast<const QStyleOptionToolButton *>(opt)) {
			if (tb->features & QStyleOptionToolButton::MenuButtonPopup) {
				const QRect r = opt->rect;
				const bool rtl = opt->direction == Qt::RightToLeft;
				// Two cells at the least: one for the arrow and one for
				// the bracket it sits inside. Below that the arrow's cell
				// is off the widget -- it was answered as -10 -- and the
				// drawing cannot place it either, so both parts decline.
				if (r.width() < 2 * cw) return QRect();
				if (sc == SC_ToolButtonMenu)
					// Inside the bracket at whichever end the layout
					// direction puts it, paired with the drawing below.
					return rtl
					       ? QRect(r.left() + cw, r.top(), cw, r.height())
					       : QRect(r.right() + 1 - 2 * cw, r.top(), cw,
					               r.height());
				const int rest = r.width() - 2 * cw;
				if (rest <= 0) return QRect();
				return QRect(rtl ? r.left() + 2 * cw : r.left(), r.top(),
				             rest, r.height());
			}
		}
	}
	// The scroll bar is drawn whole in cells and its hit test was left to
	// Fusion, which answers in pixels from PM_ScrollBarExtent. The two
	// disagreed about the one thing a user does with a scroll bar.
	//
	// Measured on a six-row vertical bar at value 50 of 100, clicking the
	// centre of each drawn row: 49, 40, 50, 50, 60, 51. Row 3 is drawn as
	// track and did nothing -- Fusion's thumb is PM_ScrollBarSliderMin, 26
	// px, which is 1.37 rows, so it covered a row the picture said was
	// track. The fixture that pinned this behaviour clicked rows 0, 1, 2, 4
	// and 5 and skipped 3.
	//
	// The arithmetic below is the DRAWING's, deliberately: thumb_len and
	// thumb_pos are copied from drawComplexControl's CC_ScrollBar arm
	// because the hit test has to agree with the picture, and two
	// derivations of one layout is what put this file's spin box arrows in
	// the same cell.
	if (cc == CC_ScrollBar && opt) {
		if (auto *sb = qstyleoption_cast<const QStyleOptionSlider *>(opt)) {
			const QRect r = opt->rect;
			const bool vert = sb->orientation == Qt::Vertical;
			const int cell = vert ? ch : cw;
			const int len = (vert ? r.height() : r.width()) / qMax(1, cell);
			// NO CELLS, NO SUB-CONTROLS. A rect shorter than one cell
			// divides to a length of zero, and both arms below are written
			// for a length of one or more -- so such a bar used to fall out
			// of here to QProxyStyle, which hands back Fusion's PIXEL
			// rectangles. That is what the paragraph above forbids, and the
			// one-cell fix closed it for one cell and left it open for zero.
			// Null is the honest answer: there is no cell for a sub-control
			// to occupy, which is what the len == 1 arm already returns for
			// every sub-control that is not the one cell.
			if (len <= 0) return QRect();
			// ONE cell, matching what drawComplexControl puts in it. That
			// arm learned about a one-cell bar and this one did not, so it
			// fell through to Fusion's pixel rectangles -- which is exactly
			// what the paragraph above forbids, and it went wrong
			// ASYMMETRICALLY, which is the tell: a single cell's centre
			// falls inside one of Fusion's arrow rectangles horizontally and
			// between them vertically, so a one-cell horizontal bar always
			// stepped and a one-cell vertical bar never did.
			//
			// The cell carries the glyph's meaning. At the minimum it is
			// drawn as a step-forward arrow, so it IS the add line; at the
			// maximum it is the sub line; between the two it is the thumb,
			// which a click does not move.
			if (len == 1) {
				const bool at_min = sb->sliderPosition <= sb->minimum;
				const bool at_max = sb->sliderPosition >= sb->maximum;
				const SubControl mine = at_min ? SC_ScrollBarAddLine
				                      : at_max ? SC_ScrollBarSubLine
				                               : SC_ScrollBarSlider;
				if (sc == mine || sc == SC_ScrollBarGroove) return r;
				return QRect();
			}
			if (len >= 2) {
				const int track = len - 2;
				// In 64 bits: a track times the position in a long file or
				// a picture of many rows is past 32.
				const qint64 span = qint64(sb->maximum) - sb->minimum;
				// A BAR WITH NOTHING TO SCROLL FILLS ITS TRACK, which is
				// Qt's answer and was not this one's. Measured on Fusion
				// with the option QScrollBar itself fills: at range 4..4 it
				// gives SC_ScrollBarSlider 92 px of a 92 px groove, 100 per
				// cent. This left thumb_len at 1, so a bar with nothing to
				// scroll drew a single cell at the start -- which is what a
				// bar scrolled TO the start looks like, so the picture said
				// "there is more below" about a view that was complete.
				//
				// AND NO TRACK MEANS NO THUMB, which qMax(1, track) got
				// wrong in the one case it was not written for. At two cells
				// the bar is two arrows with nothing between them -- drawn as
				// two arrow heads, measured -- while this answered a one-cell
				// thumb at cell 1, which is the ADD LINE's cell. Two parts of
				// one control claiming one cell is resolved by the hit test's
				// bit order rather than by intent, so the click was right by
				// luck and the rect was a phantom nothing drew. `track` is the
				// same number wherever there IS a track, which is what the
				// paragraph above is about.
				int thumb_len = track, thumb_pos = 0;
				if (span > 0 && track > 0) {
					thumb_len = int(qBound(qint64(1), qint64(track) * sb->pageStep
					                / qMax(qint64(1), span + sb->pageStep),
					                qint64(track)));
					thumb_pos = int((track - thumb_len)
					          * (qint64(sb->sliderPosition) - sb->minimum) / span);
					// Mirrored here TOO, and that is the point of doing both
					// in one change: this is the hit-test geometry and the
					// other is the drawing. Fixing one alone would put the
					// thumb where a click does not reach it, which is worse
					// than a bar that reads backwards consistently.
					//
					// The layout direction is a SECOND reversal and it does
					// not arrive in upsideDown. Qt mirrors a scroll bar by
					// mirroring the RECT -- QCommonStyle::subControlRect
					// ends in visualRect() -- so the flag is 0 in both
					// directions and there is nothing here to read it from.
					// Measured with Qt's own subControlRect on a 260px
					// horizontal bar at 10 of 100: the thumb is at 35..60
					// under LeftToRight and 199..224 under RightToLeft,
					// with upsideDown 0 both times. This file draws the bar
					// whole, so no rect of Qt's is involved and the
					// reversal has to be made here.
					if (sb->upsideDown
					    != (!vert && sb->direction == Qt::RightToLeft))
						thumb_pos = track - thumb_len - thumb_pos;
				}
				// A run of whole cells along the axis, full width across it.
				const auto band = [&](int first, int count) {
					if (count <= 0) return QRect();
					return vert
					    ? QRect(r.left(), r.top() + first * ch, r.width(), count * ch)
					    : QRect(r.left() + first * cw, r.top(), count * cw, r.height());
				};
				// The parts change ends with the layout, as the thumb
				// does: Qt mirrors all of their rectangles, and the arrow
				// at the left goes left whichever way the page reads.
				const bool rtl = !vert && sb->direction == Qt::RightToLeft;
				const QRect before = band(1, thumb_pos);
				const QRect after = band(1 + thumb_pos + thumb_len,
				                         track - thumb_pos - thumb_len);
				switch (sc) {
				case SC_ScrollBarSubLine: return band(rtl ? len - 1 : 0, 1);
				case SC_ScrollBarAddLine: return band(rtl ? 0 : len - 1, 1);
				case SC_ScrollBarSlider:  return band(1 + thumb_pos, thumb_len);
				case SC_ScrollBarSubPage: return rtl ? after : before;
				case SC_ScrollBarAddPage: return rtl ? before : after;
				case SC_ScrollBarGroove:  return band(1, track);
				case SC_ScrollBarFirst:
				case SC_ScrollBarLast:    return QRect();
				default: break;
				}
			}
		}
	}
	// The slider is drawn as ONE handle cell over the whole length, and Qt
	// maps a THREE-cell handle over `length - 3 cells`. Two mappings of value
	// to position, so a click on the handle the user can see misses it
	// wherever they disagree -- and the miss does not reach the groove
	// either: Fusion centres a seven-pixel groove on the widget, which at the
	// hint width of two cells spans 6..12 and contains neither cell centre,
	// 5 nor 15. Measured at that width, every row of a six-row vertical
	// slider left the value at 50. The control could not be moved by mouse
	// at all.
	//
	// The arithmetic is the drawing's, including the upsideDown flip, for
	// the reason the scroll bar's is: the hit test has to agree with the
	// picture.
	if (cc == CC_Slider && opt) {
		if (auto *sl = qstyleoption_cast<const QStyleOptionSlider *>(opt)) {
			const QRect r = opt->rect;
			const bool vert = sl->orientation == Qt::Vertical;
			const int cell = vert ? ch : cw;
			const int len = (vert ? r.height() : r.width()) / qMax(1, cell);
			// NO CELLS, NO SUB-CONTROLS -- the same hole as the scroll
			// bar's above, and found with it: this arm is written for a
			// length of one or more, so a sub-cell slider reached Fusion's
			// pixel rectangles by the identical route.
			if (len <= 0) return QRect();
			if (len >= 1) {
				// One derivation, shared with the drawing. See
				// slider_cell() for what the two copies were missing.
				const int pos = slider_cell(sl, len);
				switch (sc) {
				case SC_SliderHandle:
					return vert
					    ? QRect(r.left(), r.top() + pos * ch, r.width(), ch)
					    : QRect(r.left() + pos * cw, r.top(), cw, r.height());
				case SC_SliderGroove: return r;
				default: break;
				}
			}
		}
	}
	if (cc == CC_GroupBox && opt) {
		// Fusion answers a 25-pixel contents top -- a title's height in
		// pixels -- and 25 is 1.3 cells. GridSnap rounds to NEAREST, so the
		// first child inside the box rounded DOWN onto the frame's own top
		// row and drew through it:
		//
		//     +[ ]-Option 0--------+   the frame's own top border
		//     |                    |
		//     +[ ]-Option 2--------+   and its bottom one
		//
		// Measured on a group box squeezed to five rows; at six it was fine,
		// which is why it took a small terminal to see. This is the overlap
		// section 7.8 named as the risk to measure before writing any
		// snapping -- "whether closing a layout's gap can overlap two
		// widgets" -- arriving in the wild, and the answer is not to change
		// the rounding but to hand it rectangles it cannot round wrong.
		//
		// A titled box therefore spends one row on the title, one on the
		// frame's top border, and starts its contents on the row after. An
		// untitled one has no title row to spend.
		const QRect r = opt->rect;
		const int title = title_rows(opt);
		const bool checkable = opt->subControls & SC_GroupBoxCheckBox;
		// A title in the middle or at the far end takes its check box
		// along, in whole cells.
		int moved = 0, title_wide = 0;
		if (const auto *gb = qstyleoption_cast<const QStyleOptionGroupBox *>(opt);
		    gb && checkable
		    && gb->textAlignment & (Qt::AlignHCenter | Qt::AlignRight)) {
			title_wide = opt->fontMetrics.size(Qt::TextShowMnemonic,
			                                   gb->text).width();
			const int spare = r.width() / cw - 4
			                - text_cells(strip_mnemonic(gb->text));
			moved = qMax(0, gb->textAlignment & Qt::AlignRight
			                ? spare : spare / 2) * cw;
		}
		switch (sc) {
		// The indicator's own cells. QCommonStyle places it at eight PIXELS
		// in -- cell 1 at a ten-pixel cell, cell 2 at a four-pixel one --
		// and draws it AFTER the title, so it overwrote whatever the title
		// had put there. Measured on a fourteen-cell box titled "Advanced":
		// the buffer read "[x]anced".
		//
		// At the TRAILING edge under RightToLeft, by leading_edge(), because
		// Qt puts it there and the title already moved without it. Measured
		// on a real Fusion group box by diffing checked against unchecked --
		// which localises the indicator's own mark without the frame's ink,
		// and builds no style option, after 8.429 -- the mark moves at
		// x=3..12 of 200 one way round and x=187..196 the other, an exact
		// mirror. This style drew `[x]` in cells 0..2 both ways while its
		// title went to the far end, leaving the indicator detached from the
		// words it belongs to and on the side no built-in style uses.
		//
		// One change moves the picture as well as the hit target: Qt's
		// CC_GroupBox asks this rectangle and draws PE_IndicatorCheckBox
		// into it, so the two cannot part company here -- which is the
		// opposite of the spin box and the tool button, where the drawing
		// carries its own arithmetic.
		case SC_GroupBoxCheckBox:
			return checkable
			    ? QRect(leading_edge(r.left(), r.right(), moved, 3 * cw,
			                         opt->direction),
			            r.top(), 3 * cw, ch)
			    : QRect();
		// And the title starts after it. Reserving the cells is the half
		// that makes the fix sound at any cell size: moving the indicator
		// alone would leave the title centred across it again on a box
		// narrow enough, which is exactly the case this was found in.
		case SC_GroupBoxLabel: {
			const int in = checkable ? moved + 4 * cw : 0;
			// And the label keeps its WIDTH and changes which end it starts
			// at, so the cells it gives up to the indicator are the ones on
			// the indicator's side.
			// Where the pair was moved the title is no wider than its
			// words, or Qt would move it again within its rectangle.
			const int wide = qMax(cw, moved ? title_wide : r.width() - in);
			return title ? QRect(leading_edge(r.left(), r.right(), in, wide,
			                                  opt->direction),
			                     r.top(), wide, ch)
			             : QRect();
		}
		case SC_GroupBoxFrame:
			return QRect(r.left(), r.top() + title * ch,
			             r.width(), qMax(2 * ch, r.height() - title * ch));
		// NO FLOOR ON THE HEIGHT, deliberately, and it is the one place in
		// this function where a negative dimension is the correct answer.
		// QGroupBox converts this rectangle into contents MARGINS -- four
		// differences between it and opt->rect -- and a margin is constant
		// across sizes only if the height is allowed to go negative. A
		// qMax(ch, ...) here made the bottom margin a function of the box's
		// height at the moment it was asked, and the moment it is asked is
		// the constructor's. See subControlRect() below for what that cost.
		case SC_GroupBoxContents:
			return QRect(r.left() + cw, r.top() + (title + 1) * ch,
			             qMax(cw, r.width() - 2 * cw),
			             r.height() - (title + 2) * ch);
		default:
			break;
		}
	}
	if (cc == CC_ComboBox && opt) {
		// The cell layout drawComplexControl draws: an opening bracket, the
		// text, the arrow, a closing bracket. The edit field is what is left
		// between them, and it has to be stated here or Qt places the internal
		// QLineEdit at the proxy style's pixel offsets -- two pixels in from a
		// border this style never draws.
		const QRect r = opt->rect;
		// The arrow changes SIDE with the layout direction, like the spin
		// box's and the tool button's. Measured with Qt's own
		// subControlRect on a 180px combo: SC_ComboBoxArrow is at 159..177
		// under LeftToRight and at 2..20 under RightToLeft, and the edit
		// field moves with it. The fifth control of this family and the one
		// 8.284 missed -- section 0b's right-to-left row still named it,
		// which is how it was found.
		const bool rtl = opt->direction == Qt::RightToLeft;
		// The option's `frame`, for the reason the spin box above gives:
		// `setFrame(false)` is what a combo in a table cell or a toolbar
		// asks for, and it got a frame anyway. The arrow stays -- a combo
		// with no arrow would not read as a combo -- so only the border
		// cell moves, and it moves here and in the drawing together.
		const int edge = combo_edge_cells(opt, r.width()) * cw;
		// Shared with the arrow below, for the reason the spin box above
		// gives: the arrow claimed the frame rows, so the border cell above
		// it answered SC_ComboBoxArrow and a click there opened the popup.
		const bool inner = edge && r.height() >= 3 * ch;
		switch (sc) {
		case SC_ComboBoxEditField: {
			// AT ONE CELL THERE IS ROOM FOR ONE THING, and the arrow is the
			// one that says "combo box" -- the same choice the border makes
			// when it yields above. A field with no cells is the honest
			// answer: a combo one cell wide has nowhere to put a cursor, and
			// a rect that overlapped the arrow instead made a click on the
			// value open the popup.
			if (r.width() < 2 * cw) return QRect();
			return QRect(rtl ? r.left() + edge + cw : r.left() + edge,
			             inner ? r.top() + ch : r.top(),
			             qMax(cw, r.width() - 2 * edge - cw),
			             inner ? r.height() - 2 * ch : qMax(ch, r.height()));
		}
		case SC_ComboBoxArrow:
			return QRect(rtl ? r.left() + edge : r.right() + 1 - edge - cw,
			             inner ? r.top() + ch : r.top(), cw,
			             inner ? r.height() - 2 * ch : qMax(ch, r.height()));
		case SC_ComboBoxFrame:
		case SC_ComboBoxListBoxPopup:
			return r;
		default:
			break;
		}
	}
	return QProxyStyle::subControlRect(cc, opt, sc, w);
}

// HOW FAR QT'S MEASURE OF A ONE-LINE LABEL LIES PAST ITS CELLS (8.859,
// 8.861), in pixels, or 0. Qt measures such a label with the ink of its last
// glyph, so a `k` or a `w` whose stroke passes its advance makes a word a pixel
// more than its cells, and a control's width rounded up from Qt's took a cell
// it never draws in: hull-gui's last tab drew `[Network ]` beside
// `[Details]`, and Qt Creator's menu bar put four cells after `View` and
// `Window` and two after the rest, on kitty's 8x16 cell. Only on a grid fitted
// to the terminal's cell, where the font is a size the ink does not stay
// inside; at the font's own cell it does. The label is drawn a character to a
// cell whatever its ink, so this much is taken off before rounding.
static int ink_past_cells(Q_DECL_UNUSED QStyle::ContentsType t, const QStyleOption *o,
                          int cw) {
	QString text;
	int flags = Qt::TextShowMnemonic;
	if (const auto *b = qstyleoption_cast<const QStyleOptionButton *>(o))
		text = b->text;
	else if (const auto *tb = qstyleoption_cast<const QStyleOptionTab *>(o))
		text = tb->text;
	else if (const auto *mi = qstyleoption_cast<const QStyleOptionMenuItem *>(o)) {
		// A menu bar's item only: a menu's row carries its shortcut after a
		// tab and is laid out by its own sum below.
		if (mi->menuItemType != QStyleOptionMenuItem::Normal
		    && mi->menuItemType != QStyleOptionMenuItem::SubMenu)
			return 0;
		if (mi->text.contains(QLatin1Char('\t'))) return 0;
		text = mi->text;
	} else if (const auto *hd = qstyleoption_cast<const QStyleOptionHeader *>(o)) {
		text = hd->text;
		flags = 0;
	}
	if (text.isEmpty() || text.contains(QLatin1Char('\n'))) return 0;
	const int cells = text_cells(flags ? strip_mnemonic(text) : text);
	const int over = o->fontMetrics.size(flags, text).width() - cells * cw;
	return cells > 0 && over > 0 ? over : 0;
}

QSize GridStyle::sizeFromContents(ContentsType t, const QStyleOption *o, const QSize &cs,
                                  const QWidget *w) const {
	const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
	const QSize s = QProxyStyle::sizeFromContents(t, o, cs, w);
	const int over = (t == CT_TabBarTab || t == CT_MenuBarItem || t == CT_PushButton
	                  || t == CT_CheckBox || t == CT_RadioButton
	                  || t == CT_HeaderSection) ? ink_past_cells(t, o, cw) : 0;
	const int width = ((s.width() - over + cw - 1) / cw) * cw;
	if (over > 0 && width < ((s.width() + cw - 1) / cw) * cw)
		qCDebug(lc_grid, "contents type %d: %d px of Qt's measure lie past the"
		        " label's cells, so it is %d cells wide and not %d", int(t), over,
		        width / cw, (s.width() + cw - 1) / cw);
	const int snapped = ((s.height() + ch - 1) / ch) * ch;

	// WIDE TEXT NEEDS THE CELLS IT WILL BE DRAWN IN, which the proxied
	// width cannot say. Qt measures a label by the FONT's advance, and a
	// two-column glyph does not advance by two cells -- so a size rounded
	// up from Qt's pixels is short for every control whose label this style
	// draws. Measured 2026-10-22 with a six-character CJK label, each
	// widget clipped to its own hint:
	//
	//     push button   13 cells given, 14 wanted -- `<...>` and a
	//                   character lost to an ellipsis
	//     check box     15 given, 16 wanted -- `[ ] ` and the last
	//     radio         15 given, 16 wanted -- the same
	//     tab           12 given, 14 wanted -- `[...]` and TWO lost
	//
	// The remedy is the one CT_ToolButton and a vertical CT_TabBarTab
	// already use: count the label in cells and add the chrome this style
	// draws round it. Taken as a FLOOR under the proxied answer rather than
	// instead of it, so nothing narrower than Qt asked for is ever handed
	// back and no ASCII size moves -- measured, Qt's own width for an
	// eight-cell ASCII button is eleven cells, where the floor is ten.
	//
	// A QLabel is NOT in this list and cannot be: its sizeHint is Qt's own,
	// built from the same metrics and reaching no style. That is section
	// 0b's question about what a font's wide glyphs must advance by, and
	// the same measurement found it losing a character too.
	const auto label_floor = [&](int chrome) {
		int cells = 0;
		if (const auto *b = qstyleoption_cast<const QStyleOptionButton *>(o))
			cells = text_cells(strip_mnemonic(b->text));
		else if (const auto *tb = qstyleoption_cast<const QStyleOptionTab *>(o))
			cells = text_cells(strip_mnemonic(tb->text));
		else if (const auto *mi =
		             qstyleoption_cast<const QStyleOptionMenuItem *>(o))
			cells = text_cells(strip_mnemonic(mi->text));
		else if (const auto *hd =
		             qstyleoption_cast<const QStyleOptionHeader *>(o))
			cells = text_cells(hd->text);
		return cells > 0 ? (cells + chrome) * cw : 0;
	};

	switch (t) {
	// Controls that hold exactly one line of text, whatever a desktop style
	// would give them for a mouse target.
	case CT_CheckBox:
	case CT_RadioButton:
		// `[ ] ` -- the three-cell indicator and a space, which is where
		// CE_CheckBox puts the label.
		return QSize(qMax(width, label_floor(4)), ch);
	case CT_PushButton: {
		const auto *b = qstyleoption_cast<const QStyleOptionButton *>(o);
		if (b && b->text.isEmpty() && !b->icon.isNull()
		    && !qobject_cast<const QCommandLinkButton *>(w)) {
			const QString label = push_button_label(b, w);
			const QSize icon = icon_cells(b->iconSize);
			return label.isEmpty()
			    ? QSize((icon.width() + 2) * cw, icon.height() * ch)
			    : QSize((text_cells(label) + 2) * cw, ch);
		}
		// `<label>`, and a menu's mark before the closing bracket.
		const bool menu = b && (b->features & QStyleOptionButton::HasMenu);
		return QSize(qMax(width, label_floor(menu ? 3 : 2)), ch);
	}
	case CT_MenuBarItem:
		// A LEADING CELL, which is where CE_MenuBarItem starts the label
		// and the whole of its budget: it elides to `c.width() - 1`. The
		// item was short by three cells for a six-character wide title --
		// measured, four characters and an ellipsis -- and the comment at
		// that drawing site says what a short item costs there: "a menu
		// bar item's clip is the BAR, not the item, so an over-long title
		// is not cut at all: it writes into the next item's cells."
		return QSize(qMax(width, label_floor(1)), ch);
	case CT_LineEdit:
		return QSize(width, ch);
	// AND ROOM FOR WHAT IT SHOWS, where Qt's measure is short of it: by the
	// font, for wide characters; and for a special value, to which Qt adds
	// none of the blank that stands for the chrome in every other's measure.
	case CT_ComboBox:
		if (const auto *box = qobject_cast<const QComboBox *>(w))
			return QSize(((s.width() + combo_excess(box) + cw - 1) / cw) * cw, ch);
		return QSize(width, ch);
	case CT_SpinBox:
		if (const auto *box = qobject_cast<const QAbstractSpinBox *>(w)) {
			const SpinCells div = spin_cells(o, INT_MAX);
			const int special = box->specialValueText().isEmpty() ? 0
			    : text_cells(box->specialValueText()) + 2 * div.edge + div.arrows;
			return QSize(qMax(((s.width() + spin_excess(box) + cw - 1) / cw) * cw,
			                  special * cw), ch);
		}
		return QSize(width, ch);
	// A tab bar down the side is a column of rows, not a rotated strip. Qt
	// hands a West or East tab its contents size already rotated -- narrow
	// and tall -- so taking that width gave a tab two cells wide and the
	// label elided to "[...", which is what a vertical tab bar rendered as.
	// Measured from the text like a tool button, the bar becomes as wide as
	// its longest label and each tab is one row, which is what a terminal
	// application with side tabs looks like.
	case CT_TabBarTab:
		if (auto *t = qstyleoption_cast<const QStyleOptionTab *>(o)) {
			if (side_tab(t->shape)) {
				int cells = 0;
				for (const QString &cl : to_clusters(strip_mnemonic(tab_label(t, w))))
					cells += cluster_width(cl);
				// A ROW for a close button, where the tab carries one. This
				// branch rebuilds the size from the text and so discards the
				// proxied one -- which is where Qt reserves room for the
				// button -- and the button then has nowhere of its own:
				// SE_TabBarTabRightButton centres it over the label and
				// snaps it to the next row, which on a one-row tab is the
				// NEXT TAB. Measured on a squeezed West bar: the second tab
				// rendered "[Adva" then the close glyph then "ced".
				//
				// A row rather than a column because that is where Qt puts
				// it once there is room: given two rows a vertical tab draws
				// its label on the first and its button on the second, which
				// is what this now asks for.
				const int rows = (t->rightButtonSize.isValid()
				                  || t->leftButtonSize.isValid()) ? 2 : 1;
				return QSize((cells + 2) * cw, rows * ch);   // + two brackets
			}
			if (t->text.isEmpty())
				return QSize(qMax(width, (text_cells(tab_label(t, w)) + 2) * cw), ch);
		}
		// A horizontal tab, which took the proxied width and so was short
		// for a wide label by the same two cells the vertical one counts.
		// And long by a cell where its last letter leaned out, which
		// ink_past_cells() has taken off `width` (8.859).
		return QSize(qMax(width, label_floor(2)), ch);   // `[label]`

	// Measured from the row CE_ItemViewItem DRAWS, the way CT_TabBarTab and
	// CT_ToolButton above are: one cell of indent, four more for "[x] " when
	// there is an indicator, then the label in clusters. Fusion's answer
	// absorbs the indicator's two-pixel margin in the ceiling, so a
	// CHECKABLE item came out a cell short -- measured at nine cells for a
	// row this style draws in ten -- and a column sized to its contents
	// elided the last character. A plain item was already right, which is
	// why the derived width is taken with qMax rather than outright: it
	// widens the case that is short and moves nothing else, including a
	// decorated item, whose icon CellItemDelegate draws and this does not.
	case CT_ItemViewItem:
		if (auto *vi = qstyleoption_cast<const QStyleOptionViewItem *>(o)) {
			int cells = CellItemDelegate::indent_cells();
			if (vi->features & QStyleOptionViewItem::HasCheckIndicator)
				cells += CellItemDelegate::check_cells();
			const bool beside = decoration_beside(vi->decorationPosition);
			const bool picture = vi->features & QStyleOptionViewItem::HasDecoration;
			// A ROW FOR EACH LINE OF THE TEXT, broken where the painting
			// breaks it: the view gives the width in the option where it
			// wraps, and none where it is asking for that very width.
			int room = vi->rect.width() / cw - cells
			         - grid_sep_cells(w, vi->index.column());
			if (picture && beside)
				room -= qMax(1, qRound(vi->decorationSize.width()
				                       / double(cw))) + 1;
			bool wrap = vi->features & QStyleOptionViewItem::WrapText;
			// Except under an icon, where Qt breaks it at the icon's width
			// when it is given no other, and no word is broken. LXQt's
			// settings measure a page's name so and take off the rows that
			// their own width saves; told of one row, they had one for all.
			if (wrap && !beside && !vi->rect.isValid()) {
				room = vi->decorationSize.width() / cw;
				for (const QString &word : words_of(vi->text))
					room = qMax(room, text_cells(word));
			}
			wrap = wrap && room > 0;
			const QStringList lines = text_rows(vi->text, wrap ? room : INT_MAX,
			                                    0, wrap);
			int longest = 0;
			for (const QString &line : lines)
				longest = qMax(longest, text_cells(line));
			cells += longest;
			const int rows = int(lines.size());
			// NO MORE ROWS THAN THAT, where the icon sits BESIDE the text. A decorated item
			// measured 38 pixels against a 19-pixel row -- the base style
			// wants 16 for the icon plus margins, and the snap above then
			// takes it to two rows. A terminal draws that icon as a glyph in
			// the item's own row, so the second row shows nothing and the
			// list shows half as much: measured in Qt's own QFileDialog,
			// where every file was followed by a blank line.
			//
			// TWO conditions, and the second was learned by breaking a
			// check that was right. Not where the decoration is ABOVE the
			// text -- that is icon mode, where the icon is the item and the
			// text its caption, and one row would have nowhere to put it.
			// And not where the decoration is TALLER than a row: an
			// application setting a decorationSize of two rows has asked for
			// an avatar, and a style that shrinks it to one is overruling a
			// request rather than declining to waste a row on a 16-pixel
			// icon.
			const bool fits = !picture || vi->decorationSize.height() <= ch;
			// AND A CELL FOR THE SEPARATOR, where polish() took the grid
			// over. The column pays for its own separator in whole cells
			// rather than in Qt's pixel, which is what puts the section
			// boundary back on the grid; CE_ItemViewItem draws into the cell
			// this reserves. Only for such a view -- a list or a tree has no
			// grid to take over and must not be widened.
			cells += grid_sep_cells(w, vi->index.column());
			// Less the pixel a table adds for its grid line, so that the
			// row is whole cells with it.
			const int high = beside && fits ? rows * ch
			                                : qMax(rows * ch, snapped);
			return QSize(qMax(width, cells * cw),
			             high - (row_pays_for_grid(w) ? 1 : 0));
		}
		return QSize(width, snapped);
	case CT_HeaderSection:
		// One cell in for a horizontal heading and none for a vertical
		// one, which is CE_HeaderLabel's own budget -- it lines the
		// heading up with the column of data below it, and the data is
		// drawn at one cell of indent. Measured: a six-character wide
		// heading came back four characters and an ellipsis.
		// AND THE SEPARATOR CELL, which this counted and CE_HeaderLabel
		// subtracted -- so the two disagreed by exactly one cell and
		// every column sized by its own heading lost a character.
		// Reported by netcfgd from a real window: `securi...` over `psk`
		// with ninety columns unused to the right. project.md 8.744.
		//
		// resizeColumnsToContents() takes the wider of the header's hint
		// and the cells', so a heading longer than anything under it
		// decides the width -- and the heading is then drawn with a
		// budget of width less the indent LESS THE SEPARATOR. 8.714 added
		// the separator to CT_ItemViewItem's hint and to the label's
		// budget and not to this one.
		if (const auto *hd = qstyleoption_cast<const QStyleOptionHeader *>(o)) {
			const bool across = hd->orientation == Qt::Horizontal;
			const int sep = across
			    ? grid_sep_cells(w ? w->parentWidget() : nullptr,
			                     hd->section) : 0;
			const int icon = hd->icon.isNull() ? 0
			    : icon_cells(QSize()).width() + 1;
			return QSize(qMax(width, label_floor((across ? 1 : 0) + sep + icon)),
			             ch);
		}
		return QSize(width, ch);
	case CT_ProgressBar:
	case CT_Slider:
		return QSize(width, ch);

	// A tool button is measured from its TEXT, not from what toolButtonStyle
	// asked for. QToolBar defaults to Qt::ToolButtonIconOnly and a terminal
	// draws no icon, so the base style returned an icon-sized button of about
	// two cells and the label had nowhere to go -- a toolbar rendered as "]]".
	// Pinning SH_ToolButtonStyle reaches only the widgets that follow the
	// style; measuring it here reaches the rest, and keeps the measurement and
	// the drawing in one place, which is what a style is for.
	//
	// It sits outside the group above rather than in it: those cases fall
	// through to a shared return, and a case with a body in the middle of them
	// is a trap for whoever adds the next one.
	case CT_ToolButton:
		if (auto *tb = qstyleoption_cast<const QStyleOptionToolButton *>(o)) {
			int cells = 0;
			for (const QString &cluster : to_clusters(tool_button_label(tb, w)))
				cells += cluster_width(cluster);
			// A button carrying a menu is measured for the marker that says
			// so, or the marker is drawn into the last cell of the label and
			// the elide eats a letter to make room for something the
			// measurement never admitted was there.
			const bool menu = tb->features & QStyleOptionToolButton::HasMenu;
			int rows = 1;
			if (cells == 0 && !tb->icon.isNull()) {
				cells = icon_cells(tb->iconSize).width();
				rows = icon_cells(tb->iconSize).height();
			}
			return QSize((cells + 2 + (menu ? 2 : 0)) * cw, rows * ch);
		}
		return QSize(width, ch);

	// A menu item is one row, except a separator, which is also one row but
	// asks for a few pixels and would otherwise round to nothing.
	case CT_MenuItem:
		// THE CHROME IS THE OPTION'S, computed the way CE_MenuItem lays it
		// out rather than as a constant: one leading cell, two more for a
		// check column -- present when this item is checkable, and also
		// when a SIBLING is and this one is not, which is how a menu keeps
		// its labels in a column -- and one for a submenu arrow. The
		// accelerator is deliberately absent: that drawing drops it rather
		// than letting it take the row, on the rule that "a command's NAME
		// is what identifies it".
		//
		// Measured short by a cell for a wide label with no chrome at all,
		// which is the case Qt's own answer should have covered.
		if (const auto *mi = qstyleoption_cast<const QStyleOptionMenuItem *>(o)) {
			// Only the leading cell is load-bearing today, which is
			// measured rather than assumed: a sabotage removing the check
			// column's two cells left the gate green, because Qt's own
			// answer for a checkable item already carries the mark's
			// pixels and covers the wide label with them. The entry
			// written for it was withdrawn rather than left passing. The
			// terms stay because they say what CE_MenuItem draws, and the
			// one thing this file has paid for repeatedly is a size and a
			// drawing derived from two different sums.
			int chrome = 1;
			if (mi->checkType != QStyleOptionMenuItem::NotCheckable)
				chrome += 2;
			else if (mi->menuHasCheckableItems)
				chrome += 2;
			if (mi->menuItemType == QStyleOptionMenuItem::SubMenu) ++chrome;
			// A section has a space each side of its name and some rule.
			if (mi->menuItemType == QStyleOptionMenuItem::Separator) chrome = 3;
			return QSize(qMax(width, label_floor(chrome)), ch);
		}
		return QSize(width, ch);

	// These genuinely carry more than a line -- an item view row with a
	// multi-line delegate, a group box around other widgets, a whole menu --
	// so the snap-up is the right rule and the only one that cannot clip.
	// A SIZE GRIP IS A MOUSE AFFORDANCE THAT BREAKS THE SCREEN HERE. Qt puts
	// one in the corner of every QMainWindow's status bar and of any dialog
	// that asks, and it costs three things, measured on a 30x7 window whose
	// status bar reads "wlan0 up, dhcp lease 12h, gw 192.168.1.1":
	//
	//   * it takes the last TWO cells of the status bar, so the message is
	//     cut two characters earlier than the terminal required;
	//   * cell 29 comes out opaque black -- the only Rgb colour in a frame
	//     whose every role answers Default, so it is a mark the theme did
	//     not choose and a user cannot read. It is the BASE STYLE's
	//     CE_SizeGrip: answering that element below removes the cell and
	//     letting it fall through brings it back, measured both ways, and
	//     a grip with no area never asks for it at all;
	//   * and dragging it WORKS. One drag up and to the left took the window
	//     from 30x7 cells to 22x4, and the bottom three rows of the terminal
	//     went blank and stayed blank: nothing resizes a window back except
	//     the terminal itself changing size.
	//
	// So it is not inert furniture to be tidied away -- it is a way for a
	// mouse user to shrink the application off the screen by dragging an
	// unexplained black square. Zero rather than a drawn nothing, because
	// the space and the drag are the larger two costs and both go with the
	// size: a grip with no cells is never hit and never asked to paint,
	// which is the same measurement run again (the Rgb cell goes too).
	//
	// Both halves are needed and 8.264 records why it took three tries to
	// see that: the reading that said CE_SizeGrip changed nothing was taken
	// from a probe the rebuild had not relinked, so it reported the previous
	// library. A grip this style hands no cells never paints, so only an
	// application that sizes one itself reaches CE_SizeGrip -- and that is
	// the fixture the check for it uses.
	case CT_SizeGrip:
		return QSize(0, 0);

	// The page, the tabs and the border the page is inside of, by the cells
	// SE_TabWidgetTabContents takes for it. Qt's own answer has four pixels
	// for a border, so a dialog at its smallest was a row short in every page
	// of a tab widget, and a layout short of a row takes it out of what it
	// has: SMPlayer's preferences had a combo box on a group's bottom border.
	case CT_TabWidget: {
		const auto *const tabs = qstyleoption_cast<const QStyleOptionTabWidgetFrame *>(o);
		if (!tabs) return QSize(width, snapped);
		const int border = tabs->lineWidth > 0 ? 2 : 0;  // none in document mode
		return QSize(((cs.width() + cw - 1) / cw + border) * cw,
		             ((cs.height() + ch - 1) / ch + border) * ch);
	}

	// A maximised MDI window's buttons, in the corner of the menu bar, which
	// is one row: two cells each, a mark and a space.
	case CT_MdiControls: {
		int count = 0;
		if (const auto *mc = qstyleoption_cast<const QStyleOptionComplex *>(o))
			count = int((mc->subControls & SC_MdiMinButton) != 0)
			      + int((mc->subControls & SC_MdiNormalButton) != 0)
			      + int((mc->subControls & SC_MdiCloseButton) != 0);
		return QSize(2 * qMax(1, count) * cw, ch);
	}

	case CT_GroupBox:
	case CT_Menu:
	case CT_ScrollBar:
	case CT_Splitter:
	default:
		return QSize(width, snapped);
	}
}

// with_state() was here, file-static, and is now in cell_geometry.h beside
// the other rules this file shares with CellItemDelegate. It moved because
// the delegate needs the same answer and was giving a different one: a
// disabled item view drew its padding dim from the fill below and then had
// the label written over it with no attributes at all.

// The ground a BANDED row is drawn on, or Color() when this row is not one.
//
// Qt's alternating-row switch arrives as QStyleOptionViewItem::Alternate, a
// FEATURE the view sets on every other row when setAlternatingRowColors() is
// on, and QCommonStyle reads it in PE_PanelItemViewRow. Both of the elements
// GridStyle answers for an item view ignored it, so the switch reached no
// cell in this library at all: measured on QListView, QTableView and
// QTreeView, with and without CellItemDelegate, every row came out the
// ordinary ground. 8.261.
//
// SELECTION WINS, and on a terminal the reason is stronger than the one
// QCommonStyle has for the same precedence. A selection here is Attr::Reverse
// rather than a colour, so banding a selected row would reverse the BAND --
// the odd rows of a selection coming out a different colour from the even
// ones, and at Ansi16 a reverse of the authored 8 rather than of the ground,
// which is the pairing nobody chose. The current item and a disabled one DO
// keep their band, because those marks are attributes that compose with a
// ground instead of replacing it.
//
// A ground the theme does not name comes back Color::Default and both callers
// write nothing, which is the contract every other surface role already has:
// under terminal_default() a banded row is the terminal's own ground, exactly
// as a selected row is the terminal's own ground plus a reverse.
static Color alternate_ground(const QStyleOptionViewItem *vi) {
	if (!vi || !(vi->features & QStyleOptionViewItem::Alternate)) return Color();
	if (vi->state & QStyle::State_Selected) return Color();
	return theme().background(QPalette::AlternateBase);
}

// A STATUS BAR RESERVES A CELL FOR A GRIP THAT HAS NONE, so the size rule at
// CT_SizeGrip cannot finish the job on its own. QStatusBar::reformat() lays
// the resizer out with `box->addSpacing(1)` beside it, and that one pixel
// survives the grip being sized to nothing -- one pixel is a whole cell on a
// grid. Measured: the status bar's label came out 290 px wide with the grip
// enabled and 300 with it disabled, on a 300 px bar at a ten-pixel cell.
// Hiding the resizer does not help, because reformat() reserves the spacing
// for its EXISTENCE rather than for its visibility, and QStatusBar shows it
// again at the next reformat -- both measured.
//
// polish() is Qt's own hook for a style to adjust a widget and it runs before
// the first layout. An application that insists can call
// setSizeGripEnabled(true) again after showing; what it gets then is a 0x0
// grip that no press can reach, because the size rule still holds. That is
// the layering on purpose: the size removes the hazard, and this removes the
// cost.
// Every standard icon this style hands out, on the engine above. The base
// style still decides what the picture IS -- this decides that it arrives at
// the size the style asked for and that it can be named afterwards.
//
// Not filtered to the values qtty cares about. A table of interesting ones
// would be a second place to keep in step with the first, and the engine
// costs a QIcon either way; the 28 calls this style sees are a message box's
// severity icon and a dock widget's two title-bar buttons, and all three
// want both properties.
QIcon GridStyle::standardIcon(StandardPixmap which, const QStyleOption *opt,
                              const QWidget *w) const {
	const QIcon base = QProxyStyle::standardIcon(which, opt, w);
	// A NULL ICON STAYS NULL, and wrapping one was a regression this change
	// introduced and nearly shipped. QIcon::isNull() asks the ENGINE, so an
	// engine that answers for a base icon with nothing in it makes a null
	// icon look present: measured 2026-10-21, 11 of the 81 StandardPixmap
	// values are null in Fusion -- SP_VistaShield, SP_DialogRetryButton and
	// nine others -- and every one of them came back non-null with a blank
	// 38x38 pixmap behind it.
	//
	// A widget that asks isNull() to decide whether to show an icon would
	// then reserve cells for nothing. The placement path's own alpha scan
	// would stop the blank picture reaching a terminal, so the symptom was
	// spent space rather than ink, which is exactly the kind that goes
	// unnoticed.
	//
	// Returned unwrapped rather than answered with an isNull() override,
	// because there is nothing to render at any size and nothing to name:
	// the cheapest correct engine for a null icon is no engine.
	if (base.isNull()) return base;
	return QIcon(new GridIconEngine(which, base));
}

// Two of Qt's widgets answer for themselves what a style answers for the
// rest, and in pixels: a dial the value under the pointer, by its angle round a
// circle, and a command link the drawing of its words, in two fonts. This
// style draws the dial as a line, and a cell has one size of letter.
//
// Qt's own classes only. One a program has derived draws and answers itself.
class OwnWay : public QObject {
public:
	using QObject::QObject;

protected:
	bool eventFilter(QObject *obj, QEvent *event) override {
		auto *w = qobject_cast<QWidget *>(obj);
		if (!w || w->style()->styleHint(kGridStyleHint, nullptr, w)
		          != kGridStyleAnswer) return false;
		if (typeid(*w) == typeid(QDial)) return turn(static_cast<QDial *>(w), event);
		if (typeid(*w) == typeid(QCommandLinkButton)
		    && event->type() == QEvent::Paint)
			return write(static_cast<QCommandLinkButton *>(w));
		return false;
	}

private:
	// The column pressed is the value, by the same line it is drawn on; the
	// rest is QDial's.
	static bool turn(QDial *dial, QEvent *event) {
		const auto type = event->type();
		if (type != QEvent::MouseButtonPress && type != QEvent::MouseMove
		    && type != QEvent::MouseButtonRelease) return false;
		auto *mouse = static_cast<QMouseEvent *>(event);
		const bool left = type == QEvent::MouseMove
		    ? mouse->buttons() & Qt::LeftButton
		    : mouse->button() == Qt::LeftButton;
		if (!dial->isEnabled() || !left || dial->minimum() == dial->maximum())
			return false;
		const int cw = GridMetrics::cw();
		const int value = QStyle::sliderValueFromPosition(
		    dial->minimum(), dial->maximum(),
		    qFloor(event_position(mouse).x() / double(cw)),
		    qMax(1, dial->width() / cw - 1), dial->invertedAppearance());
		if (type == QEvent::MouseButtonRelease) {
			dial->setValue(value);
			dial->setSliderDown(false);
		} else {
			dial->setSliderPosition(value);
			if (type == QEvent::MouseButtonPress) dial->setSliderDown(true);
		}
		event->accept();
		return true;
	}

	// The title, and the description under it broken by cells: Qt broke it
	// for a smaller font, and what did not fit in the cells was lost.
	static bool write(QCommandLinkButton *link) {
		QStylePainter p(link);
		auto *dev = cell_target(&p);
		if (!dev) return false;
		QStyleOptionButton opt;
		opt.initFrom(link);
		if (link->isDown()) opt.state |= QStyle::State_Sunken;
		if (link->isChecked()) opt.state |= QStyle::State_On;
		p.drawControl(QStyle::CE_PushButton, opt);
		const QRect all = widget_cells(link->rect(), &p, dev, link);
		const CellClip bound(dev, widget_cells(visible_rect(link), &p, dev, link));
		const bool held = owns_focus(link)
		    || opt.state & (QStyle::State_Sunken | QStyle::State_On);
		const Attrs a = label_attrs(&opt, link, held ? Attrs(Attr::Reverse) : Attrs());
		const int in = 3, room = all.width() - in;       // Qt's place for an icon
		if (!link->icon().isNull() && room > 0)
			draw_button_icon(&p, &opt, link->icon(), QSize(),
			                 QRect(0, 0, (in - 1) * GridMetrics::cw(),
			                       GridMetrics::ch()));
		QStringList rows(elide_to_cells(strip_mnemonic(link->text()), room));
		const int left = all.height() - 1;
		if (left > 0 && !link->description().isEmpty())
			rows += text_rows(link->description(), room, left, true);
		for (int i = 0; i < rows.size(); ++i) {
			const int x = leading_edge(all.left(), all.right(), in,
			                           text_cells(rows.at(i)), opt.direction);
			dev->buffer().text(x, all.top() + i, rows.at(i), Color(), Color(),
			                   i ? a : a | Attr::Bold, opt.direction);
		}
		mark_mnemonic(dev, leading_edge(all.left(), all.right(), in,
		                                text_cells(rows.at(0)), opt.direction),
		              all.top(), rows.at(0), strip_mnemonic(link->text()),
		              mnemonic_index(link->text()), opt.direction);
		return true;
	}
};

void GridStyle::polish(QWidget *w) {
	if (qobject_cast<QDial *>(w) || qobject_cast<QCommandLinkButton *>(w)) {
		static QPointer<OwnWay> own;
		if (!own) own = new OwnWay(qApp);
		w->installEventFilter(own);               // once, however often asked
	}
	// DEFERRED, AND THE IMMEDIATE VERSION CRASHED. polish() arrives from
	// inside the status bar's OWN setSizeGripEnabled(true): the QStatusBar
	// constructor calls it, it calls reformat(), reformat() activates the
	// box layout, and QLayout::activate() calls ensurePolished() on the
	// bar. Calling setSizeGripEnabled(false) at that point deletes the grip
	// AND -- through the second reformat() it triggers -- the layout that is
	// mid-activate, so Qt returns into freed memory.
	//
	// Measured 2026-10-20, SIGSEGV in QLayout::totalMinimumSize() under both
	// Qt 5.15.15 and Qt 6.8.2, with plain Fusion and plain Windows
	// unaffected -- so it was this style's, not Qt's. Two shapes, because
	// where polish() first arrives decides which:
	//
	//     new QStatusBar          crashes in the CONSTRUCTOR
	//     QMainWindow::statusBar() constructs, then crashes on sizeHint()
	//
	// The suite reached neither for months: every fixture goes through
	// QMainWindow::statusBar() and none had ever asked a status bar for its
	// size hint, so the one public path an application takes by itself --
	// building a status bar for a window that is not a QMainWindow -- was
	// the one nothing rendered.
	//
	// A queued call to the bar itself, so the removal happens once Qt's own
	// call has unwound. The bar is the context object, so a bar destroyed
	// before the event runs discards it rather than reviving a dead
	// pointer. The documented escape is unaffected and says why: an
	// application that insists asks again AFTER showing, by which time this
	// has run.
	if (auto *bar = qobject_cast<QStatusBar *>(w))
		QMetaObject::invokeMethod(bar,
		    [bar] { bar->setSizeGripEnabled(false); },
		    Qt::QueuedConnection);
	// A TOOL BUTTON FIXED TO A SQUARE gets its width on the grid. The file
	// dialog fixes its six to the height of one, 19 pixels, and six of those
	// side by side round to cells unevenly: the second was one cell wide and
	// the third drawn over it.
	if (auto *button = qobject_cast<QToolButton *>(w))
		if (const int width = button->minimumWidth();
		    width > 0 && width == button->maximumWidth()
		    && width % GridMetrics::cw())
			button->setFixedWidth((width / GridMetrics::cw() + 1)
			                      * GridMetrics::cw());
	// A TOOL BOX'S HEADING IS ONE ROW. Qt makes it eight pixels taller than
	// its words, which rounds to one row where a cell is 19 pixels tall and to
	// two at 16, with nothing in the second. Its class is Qt's own.
	if (w->inherits("QToolBoxButton")) w->setFixedHeight(GridMetrics::ch());
	// A TABLE'S GRID IS TAKEN OVER RATHER THAN LEFT TO QT, because Qt's
	// costs a pixel and a terminal cannot spend a pixel.
	//
	// QTableView::sizeHintForColumn() adds ONE PIXEL for the grid line when
	// showGrid() is on, and on a cell grid that pixel becomes a whole extra
	// CELL: measured 2026-11-09, three ResizeToContents columns of "ab" came
	// out 31 pixels each against a 10-pixel cell, and twelve one-character
	// columns came out 21 each with positions drifting 0, 21, 42 ... 168 --
	// nine of twelve off the grid, the error accumulating one column at a
	// time. With showGrid off they are 30 and 20, and none is off the grid.
	//
	// So the grid goes off and this style draws the separator itself, in a
	// cell the column is widened to pay for -- see sizeFromContents() for
	// the cell and CE_ItemViewItem for the glyph. The three belong together
	// and none of them is useful alone: the width without the glyph loses
	// the separators a table reads by, and the glyph without the width
	// clips a character off every column.
	//
	// THE ORIGINAL IS RECORDED, so an application that turned its own grid
	// off is not given separators it never asked for. A dynamic property
	// rather than a member, because this style is one object and the views
	// are many.
	//
	// AND ONLY WHERE THERE IS DRIFT TO FIX. The pixel above is added by
	// sizeHintForColumn(), so it reaches a column only if that is where the
	// column's width comes from -- ResizeToContents. A table whose widths
	// the application set has no drift, and taking its grid over would cost
	// it Qt's separators while grid_sep_cells() declines to draw ours:
	// a loss on both sides for a defect it does not have.
	//
	// The ordering this depends on: a resize mode set after the view is
	// first polished is not seen here, and such a table keeps Qt's grid and
	// its drift. Qt polishes on first show, and a mode is normally set when
	// the view is built, so the ordinary case is covered; the check in
	// suite_widgets.cpp builds its table that way and would go red if this
	// stopped firing.
	if (auto *tv = qobject_cast<QTableView *>(w)) {
		const QHeaderView *hh = tv->horizontalHeader();
		bool content_sized = false;
		for (int c = 0; hh && c < hh->count() && !content_sized; ++c)
			content_sized = hh->sectionResizeMode(c)
			                == QHeaderView::ResizeToContents;
		if (tv->showGrid() && content_sized) {
			tv->setProperty("_qtty_grid", true);
			tv->setShowGrid(false);
		}
	}
	// A calendar's bar is filled with the highlight and its buttons clear
	// the cells they draw in, so all that showed of it was a block at each
	// end of the month. The buttons say what they are by themselves.
	if (w && w->objectName() == QLatin1String("qt_calendar_navigationbar"))
		w->setAutoFillBackground(false);
	// A scroll bar's step in CELLS, which Qt leaves at 20 pixels against a
	// cell of 19. See snap_scroll_steps() for the measurement; the router
	// calls it again on a wheel, where a scroll mode changed after polish
	// shows up.
	snap_scroll_steps(qobject_cast<QAbstractScrollArea *>(w));
	QProxyStyle::polish(w);
}

void GridStyle::drawPrimitive(PrimitiveElement pe, const QStyleOption *opt, QPainter *p,
                              const QWidget *w) const {
	if (auto *dev = cell_target(p)) {
		QRect c = cells_of(opt->rect, p, dev, w);
		const QWidget *pw = painted_widget(p, w);
		const CellClip bound(dev, pw ? widget_cells(visible_rect(pw), p, dev, pw) : c);
		switch (pe) {
		// WHERE A DROP WOULD LAND (8.860), which a view draws while
		// Qtty::exec_drag() carries something over it. Left to the base
		// style it was a rule, and a rule keeps off a run holding words, so
		// over the items it drew nothing at all -- and it is the items it is
		// about. Onto an item, the item is lifted as the pointer's hover
		// lifts a row, being where the pointer is. Between two, Qt's line
		// lies on the upper row's lower edge, which is where an underline is
		// drawn; above the first row there is no upper row in the view, so
		// the first row carries it, which is also what `below it` would
		// show -- the one place the two cannot be told apart.
		case PE_IndicatorItemViewItemDrop: {
			auto &b = dev->buffer();
			if (opt->rect.height() > 1) {
				QRect on = c;
				if (b.has_clip()) on &= b.clip();
				lift_cells(b, on);
				return;
			}
			const QRect at = cells_of(QRect(opt->rect.left(), opt->rect.top(),
			                                qMax(1, opt->rect.width()), 1), p, dev, w);
			int row = at.top() - 1;
			if (!b.writable(at.left(), row)) row = at.top();
			for (int x = at.left(); x <= at.right(); ++x)
				if (b.writable(x, row)) b.at(x, row).attrs |= Attr::Underline;
			return;
		}
		case PE_IndicatorCheckBox:
			// Three states, three glyphs. A tristate box at PartiallyChecked
			// arrives as State_NoChange and drew "[ ]" -- identical to
			// unchecked, so the middle state existed in the model and not on
			// the screen, and the only way to tell was to click and watch it
			// cycle somewhere unexpected. Qt sets State_On for Checked and
			// State_NoChange for the middle, and neither for Unchecked.
			dev->buffer().text(c.left(), c.top(),
			    (opt->state & State_NoChange) ? QStringLiteral("[-]")
			    : (opt->state & State_On)     ? QStringLiteral("[x]")
			                                  : QStringLiteral("[ ]"),
			    Color(), Color(), with_state(opt) | focus_attrs(w));
			return;
		case PE_IndicatorRadioButton:
			dev->buffer().text(c.left(), c.top(),
			    (opt->state & State_On) ? QStringLiteral("(o)") : QStringLiteral("( )"),
			    Color(), Color(), with_state(opt) | focus_attrs(w));
			return;
		case PE_FrameWindow: case PE_Frame: case PE_FrameGroupBox:
		case PE_PanelMenu: case PE_FrameMenu:
		// A tab pane is a frame like the others, and letting the base style
		// draw it was the whole of section 7.7's gradient finding. Fusion fills a
		// pane with a gradient, and the engine recovers a role by comparing
		// the brush colour against each role's for exact equality -- so the
		// stop colour #fbfbfb, which is no role, fell through to a
		// true-colour background and put a near-white block behind every tab
		// page. On a dark terminal that is exactly as bad as it sounds.
		//
		// Drawing the box here means Fusion never runs and there is no fill
		// to classify. That is the third of the three fixes 7.7 recorded --
		// suppress the fill for a region Channel A has already drawn as a box
		// -- and it needed no new mechanism, only this case label.
		case PE_FrameTabWidget:
			// A framed widget is the only thing an item view, a text edit or
			// a scroll area gives this style to mark, and until now nothing
			// marked them: focus moved into a list and not one cell changed.
			// The tab pane is in this group and never matches, because a
			// QTabWidget hands focus to its tab bar through a focus proxy --
			// which the bar's own case answers.
			//
			// A FLAT frame draws only its top. That is what Qt documents
			// for a flat group box -- "only the top part of the frame is
			// drawn in most styles" -- and this drew the whole box either
			// way, so `setFlat(true)` changed nothing at all: 36 border
			// cells with it and 36 without, measured.
			//
			// The flag is read off the OPTION rather than by casting to
			// QGroupBox, because a style is handed what to draw and not
			// who asked for it -- and any frame that declares itself flat
			// means the same thing by it.
			if (const auto *fo =
			        qstyleoption_cast<const QStyleOptionFrame *>(opt))
				if (fo->features & QStyleOptionFrame::Flat) {
					for (int x = c.left(); x <= c.right(); ++x)
						dev->buffer().put_cluster(x, c.top(),
						                          QStringLiteral("─"),
						                          Color(), Color(),
						                          with_state(opt));
					return;
				}
			draw_box(dev->buffer(), c, owns_focus(w), with_state(opt));
			dev->framed(c);
			// AND THE WINDOW'S NAME ON ITS TOP BORDER, which is where a
			// terminal has always put it. An MDI subwindow's title bar is a
			// row of its own on a desktop; here that row IS the top border,
			// and the two were fighting over it -- measured, the title was
			// written and the frame was then drawn again over it, so two
			// subwindows showed two identical boxes and nothing to tell them
			// apart.
			//
			// Drawn HERE rather than in CC_TitleBar for that reason: the
			// frame is painted after the title bar, and twice, so the only
			// way the name survives is to be part of the frame.
			if (pe == PE_FrameWindow && w && !w->windowTitle().isEmpty()
			    && c.width() > 6) {
				const QString name =
				    elide_to_cells(displayed_title(w), c.width() - 6);
				int x = c.left() + 2;
				// The current one of several is bold, as its bar is coloured on
				// a desktop.
				const bool mdi = qobject_cast<const QMdiSubWindow *>(w);
				const Attrs a = with_state(opt)
				    | (mdi && (opt->state & State_Active) ? Attrs(Attr::Bold)
				                                          : Attrs());
				dev->buffer().put_cluster(x++, c.top(), QStringLiteral(" "),
				                          Color(), Color(), a);
				x += dev->buffer().text(x, c.top(), name, Color(), Color(), a,
				                        opt->direction);
				dev->buffer().put_cluster(x, c.top(), QStringLiteral(" "),
				                          Color(), Color(), a);
				// And the bar's buttons, which a press reaches and nothing
				// showed.
				if (mdi) draw_title_buttons(dev->buffer(), c, w, x, a);
			}
			return;
		// A one-row line edit is bracketed, the way the combo box and the spin
		// box below already are and for the reason written there: the control
		// has to be visibly a control, and at one row a frame cannot say so --
		// draw_box() needs two rows and silently draws nothing below that. An
		// empty field was invisible until tabbed through, and a form of them
		// was a blank screen.
		//
		// hasFrame() is what makes it safe, and it needs no class list and no
		// parent test. Bracketing every panel call gave an editable combo box
		// and a spin box a SECOND closing bracket inside their own, because
		// each contains a QLineEdit that reaches this primitive -- measured,
		// and the reason this was deferred. Those two answer false because
		// they draw the boundary themselves, and an application that calls
		// setFrame(false) answers false and is obeyed. The widget says
		// whether it wants a boundary; this only asks.
		case PE_PanelLineEdit: {
			// A line edit that says it has NO frame gets none, at either
			// height. The one-row path below already asked; the box path
			// did not, and the two disagreeing is the whole defect.
			//
			// A QSpinBox is where it shows. Its internal QLineEdit is
			// frameless by construction -- the spin box draws the frame
			// and the editor sits inside it -- so drawing one anyway put
			// two borders in adjacent columns and a spin box opened with
			// two corners. Measured: the spin box says hasFrame=1, its
			// editor says hasFrame=0, and the editor got a box regardless.
			const auto *le = qobject_cast<const QLineEdit *>(w);
			// CLEAR THE GROUND FIRST, frame or none. A panel is what a
			// widget paints to say "these cells are mine now", and this
			// one painted nothing at all -- so a line edit laid over
			// anything left what was under it standing. It cost the item
			// views the worst of it: an editor opened over a table cell
			// did not erase the cell, so `Wednesday` with `M` typed into
			// it read `MWednesday` and a keyboard user could not see what
			// they were typing. Same lens as CC_ToolButton's clear below,
			// which was written when a toolbar's own background showed
			// through between a label and its bracket.
			//
			// Before the early return as well as after it: setFrame(false)
			// asks for no BOUNDARY, which is not the same as asking to be
			// transparent, and the frameless editor is exactly the one an
			// item view opens.
			//
			// Not where its paper is glass, which a program lays over a ground
			// it has drawn itself: Qt Creator's search field.
			if (opt->palette.color(QPalette::Base).alpha() > 0) {
				Cell field;
				field.bg = bg_for(opt->palette.color(QPalette::Base).rgba());
				dev->buffer().fill(c, field);
				dev->cleared(c);
			}
			if (le && !le->hasFrame()) return;
			if (c.height() >= 3) {
				draw_box(dev->buffer(), c, owns_focus(w), with_state(opt));
				return;
			}
			const int row = one_line_row(opt, p, dev, w, c);
			if (le && le->hasFrame()) {
				// A CARET OR A MARK, NEVER NEITHER. A one-row editor shows
				// focus with the terminal's cursor and draws nothing of its
				// own, which is right for a QLineEdit and wrong for a
				// control that will not be given the cursor.
				//
				// QKeySequenceEdit is the case that found it, and it is the
				// purest "type here" widget Qt ships: it holds a QLineEdit
				// whose focus proxy is the outer widget, so the focus lands
				// on the outer -- which does not carry
				// WA_InputMethodEnabled, because it takes raw key presses
				// rather than input-method text. Measured, focused and
				// unfocused rendered the same cells to the attribute:
				// nothing marked it and no cursor was placed on it, so the
				// field a user is about to type a shortcut into said
				// nothing. `focus_invisible()` named it and named nothing
				// else in a sweep of twenty-five standard controls.
				//
				// The condition is the property rather than the class, so a
				// third-party widget in the same position is covered: this
				// panel belongs to the focused control, and that control
				// will get no caret.
				Attrs a = with_state(opt);
				if (focus_reaches(w) && !caret_will_mark_focus())
					a |= Attr::Reverse;
				dev->buffer().put_cluster(c.left(), row, QStringLiteral("["),
				                          Color(), Color(), a);
				dev->buffer().put_cluster(c.right(), row, QStringLiteral("]"),
				                          Color(), Color(), a);
			}
			return;
		}
		case PE_PanelToolBar:
			// Nothing. Fusion paints a background and a border along the
			// bottom edge, and that border sits at y = ch exactly -- one pixel
			// into the row BELOW the toolbar, which Channel B then drew as a
			// full-width rule through whatever lived there. Measured: a
			// toolbar over a central widget wrote "<Save>----------" across
			// the button's own row.
			//
			// A toolbar has no frame on a grid. Its extent is legible from the
			// buttons in it, and a rule drawn in a neighbour's cells is not a
			// frame, it is damage.
			return;
		case PE_IndicatorToolBarHandle:
			return;                                    // extent is nil, so is this
		case PE_IndicatorToolBarSeparator:
			for (int y = c.top(); y <= c.bottom(); ++y)
				dev->buffer().put_cluster(c.left(), y, QStringLiteral("│"),
				                          Color(), Color(), with_state(opt));
			return;
		// The line between two docks, one cell of it whichever way it goes: a
		// row's height is two columns wide. The state is the line's own way,
		// not that of the docks it is between.
		case PE_IndicatorDockWidgetResizeHandle:
			if (!(opt->state & State_Horizontal))
				for (int y = c.top(); y <= c.bottom(); ++y)
					dev->buffer().put_cluster(c.left(), y, QStringLiteral("│"),
					                          Color(), Color(), with_state(opt));
			else
				for (int x = c.left(); x <= c.right(); ++x)
					dev->buffer().put_cluster(x, c.top(), QStringLiteral("─"),
					                          Color(), Color(), with_state(opt));
			return;
		case PE_IndicatorBranch: {                    // tree expanders (section 17.2)
			QString g = QStringLiteral(" ");
			if (opt->state & State_Children)
				g = (opt->state & State_Open) ? QStringLiteral("▾")
				  : opt->direction == Qt::RightToLeft ? QStringLiteral("◂")
				                                      : QStringLiteral("▸");
			// AND IT CARRIES ITS ROW'S SELECTION. It took with_state() alone,
			// which is Dim and nothing else, so on a selected row every cell
			// was reversed except this one -- measured on a tree whose top
			// item was current and selected:
			//
			//     |# [x] parent   |   .B.BBBBBBBBBBBBBB.
			//
			// where `#` is the expander and B is reverse-and-underline. A hole
			// in the row's mark, and the third instance of one family: the
			// closable tab's close mark and the tool button's brackets were
			// the others, each a glyph drawn for part of a control without the
			// marks of the region it belongs to.
			//
			// State_Selected is the option's own and exact -- measured,
			// sel=1 on the selected row's branch and 0 on the others.
			//
			// THE UNDERLINE HALF IS NOT REACHABLE HERE, and the obvious route
			// was tried and does not work. Qt hands this primitive a real
			// QStyleOptionViewItem -- the cast succeeds -- with `index`
			// LEFT INVALID, measured on every branch it draws. So
			// item_view_current(), which is the one predicate the fill and the
			// delegate share, returns false for want of an index and cannot
			// be asked. Reaching the row another way -- matching this rect's
			// band against visualRect(currentIndex()) -- would be a THIRD
			// opinion about which item is current, in a file whose own
			// comment on that function explains why there are two and not
			// three. Left undone deliberately: on a row that is current and
			// selected the expander is reversed where its neighbours are
			// reversed and underlined, which is a smaller difference than the
			// bare cell it replaces and does not need a second mechanism to
			// fix.
			Attrs a = with_state(opt);
			if (opt->state & State_Selected) a |= Attr::Reverse;
			// Beside the label, which is the other end of the branch when the
			// tree runs right to left.
			dev->buffer().text(opt->direction == Qt::RightToLeft
			                       ? c.left() : c.right(),
			                   c.top(), g, Color(), Color(), a);
			return;
		}
		case PE_IndicatorTabClose: {
			// Drawn by the base style as a pixmap, so it arrived as the
			// tiny-icon substitute: a closable tab offered a shaded block to
			// click on, which says nothing about what clicking it does.
			//
			// AND IT CARRIES ITS TAB'S MARKS, which it did not: the close
			// button is a widget of its own, parented to the QTabBar, so the
			// option handed here has no State_Selected on it and with_state()
			// maps only Dim. On a SELECTED tab every cell is reverse except
			// this one, which measured as a one-cell hole in the highlight --
			// `RRRRRRRRRRRRRRRR.R`, the closing bracket after it reversed and
			// the mark itself not. Nothing said so: the check that covers a
			// closable tab asserts where the mark sits and not how it looks.
			//
			// The guide states the rule this broke -- reverse means current
			// unless something else needs it, and "the tab bar set that
			// precedent" -- so a tab is marked as a REGION, which is the same
			// argument CE_TabBarTab already makes for drawing its brackets
			// across the whole tab rather than around its label.
			//
			// Taken from the bar rather than recomputed: the tab's own
			// attributes are Reverse when selected and Underline as well when
			// the bar owns the keys, and asking the bar for the same two facts
			// is what stops this growing a second opinion about them.
			Attrs a = with_state(opt);
			if (auto *bar = qobject_cast<const QTabBar *>(
			        w ? w->parentWidget() : nullptr)) {
				// Both sides, because which one holds the button is
				// SH_TabBar_CloseButtonPosition's answer rather than ours.
				for (int i = 0; i < bar->count(); ++i) {
					if (bar->tabButton(i, QTabBar::RightSide) != w
					    && bar->tabButton(i, QTabBar::LeftSide) != w)
						continue;
					if (i == bar->currentIndex()) {
						a |= Attr::Reverse;
						if (owns_focus(bar)) a |= Attr::Underline;
					}
					break;
				}
			}
			dev->buffer().text(c.left(), c.top(), QStringLiteral("✕"),
			                   Color(), Color(), a);
			return;
		}
		case PE_IndicatorHeaderArrow:
			// A sort indicator, which fell through to the base style and was
			// drawn as a PIXMAP -- so it arrived at the cell painter as an
			// image too small to place and came out as the tiny-icon
			// substitute, a shaded block. A column sorted ascending and one
			// sorted descending were the same meaningless mark.
			if (auto *h = qstyleoption_cast<const QStyleOptionHeader *>(opt)) {
				if (h->sortIndicator == QStyleOptionHeader::None) return;
				// SortDown is ASCENDING. Measured, not read off the enum:
				// QHeaderView sets sortIndicator to SortDown when the order
				// is Qt::AscendingOrder, so taking the name at face value
				// drew an A-to-Z column with a downward arrow and a Z-to-A
				// one with an upward arrow -- confidently backwards, which is
				// worse than the shaded block this replaced, that at least
				// claimed nothing.
				dev->buffer().text(c.left(), c.top(),
				    h->sortIndicator == QStyleOptionHeader::SortDown
				        ? QStringLiteral("▴") : QStringLiteral("▾"),
				    Color(), Color(), with_state(opt));
			}
			return;
		case PE_IndicatorArrowDown:  dev->buffer().text(c.left(), c.top(), QStringLiteral("▾"),
		                     Color(), Color(), with_state(opt)); return;
		case PE_IndicatorArrowUp:    dev->buffer().text(c.left(), c.top(), QStringLiteral("▴"),
		                     Color(), Color(), with_state(opt)); return;
		case PE_IndicatorArrowLeft:  dev->buffer().text(c.left(), c.top(), QStringLiteral("◂"),
		                     Color(), Color(), with_state(opt)); return;
		// More columns to the right, in a column view. Qt draws a triangle
		// in a highlighted box, which came out as two dots on a white cell.
		case PE_IndicatorColumnViewArrow: {
			const bool rtl = opt->direction == Qt::RightToLeft;
			const bool on = opt->state & State_Selected;
			const QString mark = rtl ? QStringLiteral("◂") : QStringLiteral("▸");
			dev->buffer().put_cluster(c.left() + (c.width() - 1) / 2,
			                          c.top() + (c.height() - 1) / 2, mark,
			                          Color(), Color(), with_state(opt)
			                          | (on ? Attrs(Attr::Reverse) : Attrs()));
			return;
		}
		case PE_IndicatorArrowRight: dev->buffer().text(c.left(), c.top(), QStringLiteral("▸"),
		                     Color(), Color(), with_state(opt)); return;
		// Suppress pixel-noise primitives; selection is handled semantically
		// in CE_ItemViewItem, focus by the router-owned focus attr.
		case PE_FrameFocusRect:
			return;
		// EXCEPT FOR AN APPLICATION'S OWN DELEGATE, which is the one
		// caller that reaches these. Both were suppressed outright, and
		// the cost is a whole practice: a QStyledItemDelegate that paints
		// its own rows -- the ordinary way to draw anything Qt's delegate
		// cannot -- had NO route to a selection or a focus mark here.
		// CE_ItemViewItem carries them, and a custom delegate does not
		// call it; it draws its panel through this primitive, which is
		// what Qt's documentation tells it to do, and got nothing back.
		//
		// Measured on this project's own example, whose chat list uses a
		// custom delegate: the frame with the focus on the message list
		// and the frame with it in the input box were byte-identical, so
		// `focus_invisible()` named the list -- the library's own
		// example failing the report its guide tells applications to
		// assert empty.
		//
		// The SAME rule CE_ItemViewItem applies, asked through the same
		// helper rather than copied: reverse for a selected row,
		// underline for the current one, and the current mark only while
		// the view owns the focus. qtty's own path does not come through
		// here -- CE_ItemViewItem writes its cells directly -- so there
		// is nothing to double-draw.
		case PE_PanelItemViewItem:
		case PE_PanelItemViewRow: {
			// THE BAND IS DRAWN HERE AS WELL AS IN CE_ItemViewItem, and the
			// two are one rule asked twice rather than two answers. Measured
			// on all three view classes: the VIEW draws this panel itself,
			// before any delegate runs, so it is the only site an
			// application's own delegate passes through -- the same gap the
			// marks below were added for. CE_ItemViewItem then fills the
			// item's rectangle with the same ground, because its fill
			// REPLACES a cell whenever the item carries any attribute at
			// all: without that half the current item and every disabled one
			// would punch a hole in the band written here.
			//
			// PE_PanelItemViewItem is deliberately NOT banded. It is the
			// item's own panel, drawn inside the row, and QCommonStyle reads
			// Alternate at the row for the same reason: a band is a property
			// of the row rather than of what sits in it.
			if (pe == PE_PanelItemViewRow) {
				const Color ground = alternate_ground(
				    qstyleoption_cast<const QStyleOptionViewItem *>(opt));
				if (ground.kind() != Color::Default) {
					Cell band;
					band.bg = ground;
					dev->buffer().fill(c, band);
				}
			}
			Attrs mark = (opt->state & State_Selected) ? Attrs(Attr::Reverse)
			                                           : Attrs();
			// THE INDEX HAS TO BE ASKED FOR, which took measuring: the
			// option a delegate is handed carries `index` UNSET --
			// counted, ten paints and not one valid index -- so
			// item_view_current() can never answer through this door
			// and the first version of this branch was dead code that
			// read as working. The view maps a point back to a row, and
			// the rect being painted is that row's.
			const auto *view = qobject_cast<const QAbstractItemView *>(w);
			if (view && owns_focus(w)) {
				const QModelIndex at =
				    view->indexAt(opt->rect.center());
				if (at.isValid() && at == view->currentIndex())
					mark |= Attr::Underline;
			}
			if (!mark) return;
			for (int y = c.top(); y <= c.bottom(); ++y)
				for (int x = c.left(); x <= c.right(); ++x)
					if (dev->buffer().writable(x, y))
						dev->buffer().at(x, y).attrs |= mark;
			return;
		}
		default:
			break;
		}
	}
	QProxyStyle::drawPrimitive(pe, opt, p, w);       // GUI path, untouched
}


void GridStyle::drawControl(ControlElement ce, const QStyleOption *opt, QPainter *p,
                            const QWidget *w) const {
	if (auto *dev = cell_target(p)) {
		QRect c = cells_of(opt->rect, p, dev, w);
		const QWidget *pw = painted_widget(p, w);
		const CellClip bound(dev, pw ? widget_cells(visible_rect(pw), p, dev, pw) : c);
		switch (ce) {
		// A FRAME IS THE STYLE'S TO DRAW, WHATEVER SHAPE IT IS.
		//
		// QCommonStyle routes CE_ShapedFrame by shape: StyledPanel reaches
		// drawPrimitive(PE_Frame), which this style answers with box-drawing
		// glyphs, while Box, Panel and WinPanel go to qDrawShadeRect, whose
		// four lines arrive through Channel B. Both are now visible -- the
		// line widening above is what stopped the second being erased -- but
		// they do not look alike: measured, a Box frame came out with a
		// vertical rule in each corner cell where a StyledPanel has a proper
		// corner, because four separate rules have no corners to draw.
		//
		// Sending every box-like shape down the same road fixes that and is
		// design.md D3's own rule, the style knowing WHAT it draws. HLine and
		// VLine stay with the base style: they are rules rather than boxes,
		// and draw_box() needs two rows.
		case CE_ShapedFrame:
			if (const auto *fo =
			        qstyleoption_cast<const QStyleOptionFrame *>(opt)) {
				switch (fo->frameShape) {
				case QFrame::Box:
				case QFrame::Panel:
				case QFrame::StyledPanel:
				case QFrame::WinPanel:
					// Nothing inside a box two rows tall, so a label's goes
					// through its words: Qt's draggabletext example.
					if (c.height() < 3 && qobject_cast<const QLabel *>(w)) return;
					drawPrimitive(PE_Frame, opt, p, w);
					return;
				case QFrame::HLine:
				case QFrame::VLine: {
					// Qt shades one as an outline, an L: one line here.
					const QRect r = opt->rect;
					const bool across = fo->frameShape == QFrame::HLine;
					if (across ? c.height() > 1 : c.width() > 1) break;
					p->save();
					p->setPen(QPen(opt->palette.color(opt->state & State_Sunken
					                                  || opt->state & State_Raised
					                                  ? QPalette::Dark
					                                  : QPalette::WindowText), 1));
					if (across)
						p->drawLine(QLineF(r.left(), r.center().y(),
						                   r.right() + 1, r.center().y()));
					else
						p->drawLine(QLineF(r.center().x(), r.top(),
						                   r.center().x(), r.bottom() + 1));
					p->restore();
					return;
				}
				default:
					break;
				}
			}
			break;
		case CE_PushButtonBevel:
			// Which is the label's brackets, and drawn with it. But a style
			// sheet that colours a button has Qt write the words, and asks
			// here for the rest: without them nothing said it was a button.
			if (auto *b = qstyleoption_cast<const QStyleOptionButton *>(opt);
			    b && under_a_sheet(w)
			    && !qobject_cast<const QCommandLinkButton *>(w)) {
				const Attrs ba = label_attrs(opt, w,
				    (((opt->state & (State_HasFocus | State_Sunken | State_On))
				      || owns_focus(w)) ? Attrs(Attr::Reverse) : Attrs())
				    | ((b->features & QStyleOptionButton::DefaultButton)
				       ? Attrs(Attr::Bold) : Attrs()));
				const auto [first, last] = button_ends(b, p, dev, w);
				lay_own_ground(dev->buffer(), widget_cells(w->rect(), p, dev, w),
				               opt, QPalette::Button);
				dev->buffer().put_cluster(first.x(), first.y(),
				                          QStringLiteral("<"), Color(), Color(), ba);
				if (b->features & QStyleOptionButton::HasMenu)
					dev->buffer().put_cluster(last.x() - 1, last.y(),
					                          QStringLiteral("▾"), Color(), Color(), ba);
				dev->buffer().put_cluster(last.x(), last.y(),
				                          QStringLiteral(">"), Color(), Color(), ba);
			}
			return;
		case CE_PushButtonLabel:
			if (auto *b = qstyleoption_cast<const QStyleOptionButton *>(opt)) {
				QRect bc = w ? widget_cells(w->rect(), p, dev, w) : c;
				// A sheet that says nothing of this button, or only its font,
				// leaves the words to this, and has had the bevel above draw
				// brackets for its own: `<OK>    >`.
				if (under_a_sheet(w) && !qobject_cast<const QCommandLinkButton *>(w)) {
					const auto [first, last] = button_ends(b, p, dev, w);
					for (const QPoint &at : {first, last, last - QPoint(1, 0)}) {
						Cell &had = dev->buffer().at(at.x(), at.y());
						if (had.ch != QStringLiteral("<") && had.ch != QStringLiteral(">")
						    && had.ch != QStringLiteral("▾")) continue;
						had.ch = QStringLiteral(" ");
						had.attrs = Attrs();
					}
				}
				// A command link draws its own title and description after
				// this, and asks here for a button with no words: a stray
				// "<>" above its title. What it needs is to say it is held
				// or has the focus, in the cells its words are put in.
				if (qobject_cast<const QCommandLinkButton *>(w) && b->text.isEmpty()) {
					Cell v;
					v.attrs = with_state(opt);
					if ((opt->state & (State_HasFocus | State_Sunken | State_On))
					    || owns_focus(w)) v.attrs |= Attr::Reverse;
					if (v.attrs) dev->buffer().fill(bc, v);
					return;
				}
				// State_HasFocus never arrives in TUI mode (F4): router focus.
				//
				// Sunken and On join it, which the tool button one case down
				// already does and this did not. A button held under the
				// pointer looked exactly like one at rest, so pressing it
				// gave no feedback at all until whatever it does happens --
				// the same shape as the disabled control, in the other
				// direction. A checkable button that is checked was equally
				// invisible, and Qt reports both in the same option.
				//
				// owns_focus() rather than s_focus directly, so that the
				// focus half goes when the TERMINAL loses focus and the
				// other two do not: pressed and checked are facts about
				// the button, and a terminal the user has switched away
				// from does not un-press anything.
				bool foc = (opt->state & (State_HasFocus | State_Sunken | State_On))
				           || owns_focus(w);
				// The DEFAULT button is the one Enter activates -- and it
				// does activate it here, measured on a dialog whose focus
				// was elsewhere: Enter fired the default and not the
				// focused one. Nothing said WHICH, so a terminal user
				// pressing Enter could not tell what would happen.
				//
				// Marked with an attribute rather than another bracket. A
				// second pair of brackets costs two columns on a screen
				// that is short of them, and would collide with the
				// bracketing that already means "this is a button"; bold
				// costs nothing and is what a terminal has for emphasis.
				Attrs extra = foc ? Attrs(Attr::Reverse) : Attrs();
				if (b->features & QStyleOptionButton::DefaultButton)
					extra |= Attrs(Attr::Bold);
				// A MENU IS AN AFFORDANCE OR IT IS NOTHING, which the tool
				// button arm settles in those words and which did not
				// reach here: a QPushButton with setMenu() drew exactly
				// like one without, so the only way to find the menu was
				// to press the button and see what happened. Qt reports it
				// in this same option, one feature bit along from
				// DefaultButton.
				//
				// The arrow's cell comes out of the LABEL's room rather
				// than being added beside the bracket. A button is already
				// as wide as the layout gave it, and the closing bracket
				// is what says where it ends -- the same trade the elide
				// below makes for the same reason.
				const bool menu = b->features & QStyleOptionButton::HasMenu;
				// Elided to the room BETWEEN the brackets, so the closing
				// one survives. This wrote the whole label and let the clip
				// cut it: a button squeezed below its label rendered
				// "<Save Ch" -- no bracket, no ellipsis, nothing to say it
				// had been cut. Same fault the tab had, in another control,
				// and the bracket is what says where the button ends.
				const QString body =
				    elide_to_cells(push_button_label(b, w),
				                   qMax(0, bc.width() - 2 - (menu ? 1 : 0)));
				// The label is written APART from the brackets and the
				// arrow, which are the control's and not its text: in one
				// string they would be reordered with an Arabic label.
				const Attrs ba = label_attrs(opt, w, extra);
				if (body.isEmpty() && !b->icon.isNull() && bc.width() > 2) {
					const int row = bc.top() + (bc.height() - 1) / 2;
					dev->buffer().put_cluster(bc.left(), row, QStringLiteral("<"),
					                          Color(), Color(), ba);
					dev->buffer().put_cluster(bc.right(), row, QStringLiteral(">"),
					                          Color(), Color(), ba);
					const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
					const QRect all = w ? w->rect() : opt->rect;
					draw_button_icon(p, opt, b->icon, b->iconSize,
					                 QRect(all.left() + cw, all.top(),
					                       (bc.width() - 2) * cw,
					                       bc.height() * ch));
					return;
				}
				int x = bc.left();
				x += dev->buffer().text(x, bc.top(), QStringLiteral("<"),
				                        Color(), Color(), ba);
				x += dev->buffer().text(x, bc.top(), body, Color(), Color(),
				                        ba, opt->direction);
				dev->buffer().text(x, bc.top(),
				                   menu ? QStringLiteral("▾>")
				                        : QStringLiteral(">"),
				                   Color(), Color(), ba);
			}
			return;
		case CE_MenuItem:
			if (auto *mi = qstyleoption_cast<const QStyleOptionMenuItem *>(opt)) {
				if (mi->menuItemType == QStyleOptionMenuItem::Separator) {
					for (int x = c.left(); x <= c.right(); ++x)
						dev->buffer().put_cluster(x, c.top(), QStringLiteral("─"),
						                          Color(), Color(), with_state(opt));
					// A section's name, over the start of its rule.
					const QString name = elide_to_cells(strip_mnemonic(mi->text),
					                                    c.width() - 3);
					if (!name.isEmpty())
						dev->buffer().text(leading_edge(c.left(), c.right(), 0,
						                                text_cells(name) + 2,
						                                opt->direction),
						                   c.top(), QLatin1Char(' ') + name
						                   + QLatin1Char(' '), Color(), Color(),
						                   label_attrs(opt, w, mi->font, Attrs()),
						                   opt->direction);
					return;
				}
				const Attrs a = with_state(opt, (opt->state & State_Selected)
				                                ? Attrs(Attr::Reverse) : Attrs());
				// The fill carries the state and not the font: bold on a
				// space is nothing to look at and something to read in a
				// snapshot. The label carries both.
				const Attrs la = label_attrs(opt, w, mi->font, a);
				if (a) {                              // highlight spans the row
					Cell v; v.attrs = a;
					dev->buffer().fill(QRect(c.left(), c.top(), c.width(), 1), v);
				}
				// A checkable item's mark, which was not drawn at all: a
				// menu is where a toggle usually lives, and "Word Wrap" with
				// no tick beside it says nothing about whether it is on. The
				// state was in the action and nowhere on the screen.
				//
				// One cell, and the shape says which kind of toggle it is --
				// a tick for an independent one, a bullet for a member of an
				// exclusive group, matching the checkbox and radio button
				// this style already draws. The cell is reserved whenever the
				// item is checkable, so a run of checkable items aligns; an
				// ordinary item in the same menu RESERVES it too, so every
				// label in the menu aligns.
				//
				// This said the ragged version was "the cost of deciding per
				// item, Qt handing the style one item at a time" -- and that
				// was not true. Qt hands the style one item at a time AND
				// tells it about the menu: QStyleOptionMenuItem carries
				// menuHasCheckableItems for exactly this, so the information
				// was in the option all along. A recorded limitation whose
				// stated cause is false is worse than an unrecorded one,
				// because it tells the next reader not to look.
				// FROM THE LEADING EDGE, so a menu that runs right to left has
				// its marks and labels at the right, its shortcuts and its
				// submenu arrows at the left, and the arrow pointing the way
				// the submenu opens. Offsets until each is written: `at` is
				// where a piece of that width lands.
				const auto at = [&](int offset, int cells) {
					return leading_edge(c.left(), c.right(), offset, cells,
					                    opt->direction);
				};
				int label_at = 1;
				if (mi->checkType == QStyleOptionMenuItem::NotCheckable
				    && mi->menuHasCheckableItems)
					label_at += 2;
				if (mi->checkType != QStyleOptionMenuItem::NotCheckable) {
					const bool one_of = mi->checkType
					                  == QStyleOptionMenuItem::Exclusive;
					const QString mark = !mi->checked ? QStringLiteral(" ")
					                   : one_of       ? QStringLiteral("•")
					                                  : QStringLiteral("✓");
					dev->buffer().text(at(label_at, 1), c.top(), mark, Color(), Color(), la);
					label_at += 2;
				}
				const QStringList parts = mi->text.split(QLatin1Char('\t'));
				QString label = parts.value(0);
				// strip_mnemonic(), for the reason the menu BAR one case
				// down already gives: remove('&') does not know that a
				// doubled ampersand is a literal one, so "A && B" rendered
				// as "A  B". The bar was fixed and the item was not, and
				// they are the same rule -- one spelling, in one place.
				const int mn = mnemonic_index(parts.value(0));
				label = strip_mnemonic(label);
				// The last cell the label may use. The row ends at
				// c.right() -- the item-view path one case down says the
				// same with `- text_at + 1` -- less the arrow cell a submenu
				// spends, and less the shortcut and one cell of gap.
				//
				// Both halves were wrong. The budget was one short, so an
				// eleven-cell label in eleven cells of room lost its
				// last character to an ellipsis. And the shortcut, written AFTER the label,
				// landed on the label's tail including its ellipsis: "Save
				// As\tCtrl+S" in twelve cells rendered "SaveCtrl+S", which
				// reads as a complete item called "Save" rather than a
				// truncated one. A menu that lies about which command it is
				// offering is worse than one that elides.
				int last = c.width() - 1;
				if (mi->menuItemType == QStyleOptionMenuItem::SubMenu) --last;
				// The shortcut is dropped rather than allowed to take the
				// whole row. Reserving room for it can leave the label a
				// budget of zero or less, and elide_to_cells returns nothing
				// for that -- so the accelerator alone became the item's
				// name. Measured: "Save As\tCtrl+S" in eight cells rendered
				// "Ctrl+S". A command's NAME is what identifies it and the
				// accelerator is redundant beside it, so the name wins the
				// room and the shortcut goes.
				bool room_for_shortcut = parts.size() > 1;
				if (room_for_shortcut) {
					const int reserved = last - parts[1].size() - 1;
					if (reserved - label_at + 1 > 0) last = reserved;
					else                             room_for_shortcut = false;
				}
				const QString shown = elide_to_cells(label,
				                                     last - label_at + 1);
				const int label_x = at(label_at, text_cells(shown));
				dev->buffer().text(label_x, c.top(), shown,
				                   Color(), Color(), la, opt->direction);
				// The mnemonic, underlined -- and it is a working key here,
				// not decoration: measured, pressing 'o' in an open menu
				// carrying "&Open" triggers it. After the write, because
				// writing a run sets each cell's attributes; guarded
				// against the elision having cut the marked letter off.
				mark_mnemonic(dev, label_x, c.top(), shown, label, mn,
				              opt->direction);
				if (room_for_shortcut) {              // right-aligned shortcut
					const QString sc = parts[1];
					dev->buffer().text(at(c.width() - 1 - int(sc.size()),
					                      int(sc.size())), c.top(), sc,
					                   Color(), Color(),
					                   // Dim on the bar of the current item is
					                   // pale grey on white: its chord as plain
					                   // as its name there.
					                   la & Attrs(Attr::Reverse) ? la
					                                             : la | Attr::Dim);
				}
				if (mi->menuItemType == QStyleOptionMenuItem::SubMenu)
					dev->buffer().text(at(c.width() - 1, 1), c.top(),
					                   opt->direction == Qt::RightToLeft
					                       ? QStringLiteral("◂")
					                       : QStringLiteral("▸"),
					                   Color(), Color(), a);
				return;
			}
			break;
		case CE_MenuBarItem:
			if (auto *mi = qstyleoption_cast<const QStyleOptionMenuItem *>(opt)) {
				const bool hot = opt->state & (State_Selected | State_Sunken);
				// strip_mnemonic(), not remove('&'): the ad-hoc version that
				// stood here turned "A && B" into "A  B" rather than
				// "A & B", because it did not know that a doubled ampersand
				// is a literal one. One spelling of the rule, in one place.
				// Budgeted, like every sibling in this function. This wrote
				// the label whole and relied on the clip -- and a menu bar
				// item's clip is the BAR, not the item, so an over-long
				// title is not cut at all: it writes into the next item's
				// cells. Qt sizes the items to fit, so it takes an imposed
				// width to reach; the rule is applied here anyway rather
				// than left as the one unbudgeted write among four.
				const QString label =
				    elide_to_cells(strip_mnemonic(mi->text),
				                   qMax(0, c.width() - 1));
				// The MNEMONIC, underlined -- the oldest convention a
				// terminal menu bar has, and it was missing while the key
				// worked. Measured: Alt+F on a bar carrying "&File" opens
				// the menu, so the affordance was real and invisible.
				//
				// Marked only here and not on a push button, deliberately:
				// a button's mnemonic does NOT activate it -- measured,
				// Alt+S on "&Save" clicks nothing -- and underlining a key
				// that does nothing is worse than leaving it bare.
				const int mn = mnemonic_index(mi->text);
				dev->buffer().text(c.left() + 1, c.top(), label, Color(), Color(),
				                   label_attrs(opt, w, mi->font,
				                               hot ? Attrs(Attr::Reverse) : Attrs()),
				                   opt->direction);
				// After the text, because writing the run sets each cell's
				// attributes -- marking first would be overwritten. Guarded
				// against a label the elision cut short, where the marked
				// letter is no longer on screen to mark.
				mark_mnemonic(dev, c.left() + 1, c.top(), label,
				              strip_mnemonic(mi->text), mn, opt->direction);
				return;
			}
			break;
		case CE_MenuBarEmptyArea:
		case CE_MenuEmptyArea:
			return;
		// The base style's grip lands on a cell as an opaque black ground:
		// measured, one Rgb cell in the corner of a status bar whose every
		// other cell answers Default, present when this falls through and
		// gone when it returns. There is nothing for a terminal user to
		// drag, so there is nothing to draw.
		//
		// CT_SizeGrip above gives a grip no cells, and a widget with no area
		// is never asked to paint -- so this runs only for a grip an
		// application sized itself, which is exactly the escape that case
		// documents and exactly the fixture its check uses.
		case CE_SizeGrip:
			return;
		// THE SAME ANSWER AS PE_PanelToolBar, AND THE PATH A DOCKED BAR
		// ACTUALLY TAKES. QToolBar::paintEvent() asks for CE_ToolBar and
		// reaches the panel primitive only when the bar is floating or
		// expanding, so answering the primitive alone left the base style
		// painting every docked toolbar in the tree.
		//
		// Measured on a 30x7 window with an Open and a Save button: cells 12
		// to 29 of the toolbar's own row came out carrying a horizontal rule
		// on an #f4f4f4 ground, eighteen Rgb cells under a theme whose every
		// role answers Default -- and the rule visible only where no button
		// covered it, so it read as a line starting after the last button
		// rather than as a frame. With this case the same window renders
		// none.
		//
		// The separator was the tell. Its own glyph is this style's and its
		// ground was #f4f4f4: a cell written twice, once by the code that
		// meant to and once by something with no business painting.
		case CE_ToolBar:
			return;
		case CE_RubberBand:
			// A RUBBER BAND MARKS ITS CELLS RATHER THAN COVERING THEM.
			// QCommonStyle draws one as a filled rectangle with a frame,
			// which on a grid puts box-drawing glyphs and a ground where
			// the content is -- measured, a band over four rows of a list
			// replaced every one of them, so a drag to select hid exactly
			// the rows it was selecting. Practice 13 of the guide names
			// rubber-band selection as what a drag falls back to, so this
			// is a documented route with nothing readable at the end of it.
			//
			// XOR rather than set, which is the terminal's own idiom and
			// not a flourish: a band is a PROVISIONAL selection and it is
			// dragged across rows that may already be selected. Setting
			// reverse would make it invisible over those; toggling shows
			// it against both grounds, and a row inside the band always
			// differs from the same row outside it.
			//
			// The glyphs are left exactly as they were, which is the whole
			// point: read the cell, change the attribute, write it back.
			for (int y = c.top(); y <= c.bottom(); ++y) {
				for (int x = c.left(); x <= c.right(); ++x) {
					if (!dev->buffer().writable(x, y)) continue;
					Cell v = dev->buffer().at(x, y);
					v.attrs ^= Attrs(Attr::Reverse);
					dev->buffer().fill(QRect(x, y, 1, 1), v);
				}
			}
			return;
		case CE_ItemViewItem:                          // list/table/tree cells
			if (auto *vi = qstyleoption_cast<const QStyleOptionViewItem *>(opt)) {
				Attrs mark = (opt->state & State_Selected) ? Attrs(Attr::Reverse)
				                                           : Attrs();
				// The current item, underlined, by the rule item_view_current()
				// states and CellItemDelegate asks the same way.
				if (item_view_current(vi, w)) mark |= Attr::Underline;
				const Attrs a = with_state(opt, mark);
				// Qt::FontRole arrives in the option, and reaches the label
				// whether or not CellItemDelegate is installed. The fill
				// stays state-only, as in a menu item.
				const Attrs la = label_attrs(opt, w, vi->font, a);
				// Qt::ForegroundRole and Qt::BackgroundRole, by the rule
				// cell_geometry.h now shares with CellPaintEngine: a colour
				// no palette role explains is one the application chose, and
				// it passes through. Without them a model that coloured a row
				// got nothing here and nothing from the delegate either,
				// while the same colour on a QLabel came out -- three answers
				// to one question in one program.
				Color fg = fg_for(vi->palette.color(QPalette::Text).rgba());
				Color bg;
				if (vi->backgroundBrush.style() != Qt::NoBrush)
					bg = bg_for(vi->backgroundBrush.color().rgba());
				// Otherwise the alternating-row band, by the rule
				// alternate_ground() states. A model that named a background
				// wins over it: the palette's alternate ground is a default
				// and the model's colour is a choice, which is the
				// precedence QCommonStyle applies too.
				//
				// This is the half that makes the band survive the item. The
				// fill below REPLACES the cells it covers whenever the item
				// carries any attribute, so a current or disabled row would
				// otherwise wipe the band PE_PanelItemViewRow wrote; and the
				// text is written with this same ground, so the label and
				// the fill under it cannot disagree about which row this is.
				else
					bg = alternate_ground(vi);
				// Or the view's own, which the fill below would take away: a
				// selected row was black on black under a theme that names
				// its surfaces, and a hole in a view a sheet has coloured.
				// Not a selected row's band, though, which the reverse would
				// make a colour of its own.
				if (bg.kind() == Color::Default)
					bg = (opt->state & State_Selected)
					     && (vi->features & QStyleOptionViewItem::Alternate)
					   ? theme().background(QPalette::Base)
					   : dev->buffer().at(c.left(), c.top()).bg;
				// The whole item, not its top row. A one-cell fill was
				// indistinguishable from a correct one while every item in
				// the suite was one cell tall, and wrong the moment a
				// delegate returned a taller sizeHint: the row highlighted
				// its first line and left the rest on the ordinary ground.
				//
				// A background role fills too, and has to: a row given a
				// colour is a coloured ROW, and colouring only the cells its
				// text happens to occupy leaves a stripe the width of the
				// label.
				// WHERE THE TEXT GOES, before anything is drawn: the columns
				// left of the box, the picture and the separator, and the
				// rows the alignment gives it. A picture above the text
				// takes its rows first. An item one row tall is one row of
				// text, whatever it holds.
				const bool checkable =
				    vi->features & QStyleOptionViewItem::HasCheckIndicator;
				const bool pictured =
				    (vi->features & QStyleOptionViewItem::HasDecoration)
				    && !vi->icon.isNull();
				const bool beside = decoration_beside(vi->decorationPosition);
				const int dw = qMax(1, qRound(vi->decorationSize.width()
				                              / double(GridMetrics::cw())));
				const int dh = qMax(1, qRound(vi->decorationSize.height()
				                              / double(GridMetrics::ch())));
				const int above = pictured && !beside
				    ? qMin(dh, qMax(0, c.height() - 1)) : 0;
				const int room = c.width() - 1 - (checkable ? 4 : 0)
				    - (pictured && beside ? dw + 1 : 0)
				    - (c.width() > 1 ? grid_sep_cells(w, vi->index.column()) : 0);
				const int rows = qMax(1, c.height() - above);
				// A day's name in a calendar whose columns are two cells:
				// "Su" and "Sa", where an ellipsis made both "S...".
				const bool day = w && room < 3 && w->objectName()
				    == QLatin1String("qt_calendar_calendarview");
				// The view's own elide mode, which Qt puts in the option and
				// this discarded: every item was elided on the right however
				// the application had asked. A path column set to ElideLeft
				// showed the directory and hid the filename.
				const QStringList lines = day
				    ? QStringList(vi->text.left(room))
				    : text_rows(vi->text, room, rows,
				                vi->features & QStyleOptionViewItem::WrapText,
				                vi->textElideMode);
				// A tree's branch marks stand on an item's first row, so its
				// words do too.
				const Qt::Alignment held = qobject_cast<const QTreeView *>(w)
				    ? Qt::Alignment(Qt::AlignTop) : vi->displayAlignment;
				const int text_top = c.top() + above
				    + aligned_row(rows, int(lines.size()), held);
				const int one_row = c.top() + aligned_row(c.height(), 1, held);
				// The current item's underline is one line, under its words.
				// On every row of a tall item it was a set of rules beside
				// the icon, in Qt's easing example.
				if (a || bg.kind() != Color::Default) {
					Cell v;
					v.bg = bg;
					v.attrs = a & ~Attrs(Attr::Underline);
					dev->buffer().fill(c, v);
					v.attrs = a;
					if (a & Attr::Underline)
						dev->buffer().fill(QRect(c.left(), text_top, c.width(),
						                         int(lines.size())), v);
				}
				// On the ground the cell has now, which a style sheet or the
				// application may have laid before the item was asked.
				if (c.isValid() && dev->buffer().writable(c.left(), c.top()))
					fg = text_on(fg, dev->buffer().at(c.left(), c.top()).bg);
				// AND THE CONTENT BOX NOW EXCLUDES THE SEPARATOR CELL, where
				// polish() took the grid over.
				//
				// Shrunk ONCE, here, rather than at each of the three
				// leading_edge() calls below -- the check box, the
				// decoration and the label -- because a cell reserved at one
				// of them and not the others is a layout that disagrees with
				// itself. The first version of this change reserved the cell
				// in sizeFromContents() and nowhere else, so the label still
				// reached the last cell and the separator then overwrote its
				// last character: content loss, which is what the extra cell
				// exists to prevent.
				//
				// AFTER the fill and not before: the row's background spans
				// the whole column including the separator, or a selected
				// row shows an unfilled gap at every column boundary.
				const int sep_x = c.right();
				const int sep = c.width() > 1
				    ? grid_sep_cells(w, vi->index.column()) : 0;
				if (sep) c.setRight(c.right() - sep);
				// The check indicator, which was not drawn at all: an item
				// view whose items are checkable showed the text and nothing
				// else, so the state a user is there to set was invisible and
				// unsettable by eye. Qt says whether an item has one and what
				// it is; the glyphs are the checkbox's, because a check is a
				// check wherever it appears.
				// Laid out from the LEADING edge by leading_edge(), so the
				// indent, the box and the label are at the right-hand end
				// under RightToLeft -- and at the same cells the two
				// rectangles above answer, which is the pairing this family
				// keeps failing: an element drawn where no click reaches.
				int used = 1;                      // the indent
				if (checkable) {
					const QString box =
					    vi->checkState == Qt::Checked            ? QStringLiteral("[x]")
					    : vi->checkState == Qt::PartiallyChecked ? QStringLiteral("[-]")
					                                            : QStringLiteral("[ ]");
					dev->buffer().text(leading_edge(c.left(), c.right(), used,
					                                3, vi->direction),
					                   one_row, box, fg, bg, la);
					used += 4;                     // the box and one space
				}
				// THE SEPARATOR, in the cell sizeFromContents() reserved
				// for it, where polish() took the grid over.
				//
				// Qt draws its own grid line at the RIGHT edge of every
				// column including the last -- measured cell by cell, a
				// three-column table rendering as `.ab|ab|ab|` -- so one per
				// item and no last-column test is needed, which is just as
				// well: viewItemPosition is Invalid for every item of a
				// QTableWidget and set only for a tree, so a design resting
				// on it would have worked on the view this is not about.
				//
				// Written into the buffer rather than through the painter,
				// because the rule road refuses a line that meets any
				// content -- which is why the HEADER row has never had
				// separators and the data rows have.
				// AND IT CARRIES THE ITEM'S OWN INK, which the first
				// version did not: set_glyph() leaves a cell's foreground
				// alone, so the separator was a glyph with no colour of its
				// own sitting on whatever the fill had put there -- and the
				// suite's contrast floor caught it, a pair of the library's
				// own colours failing the minimum. The text's colour
				// contrasts with the item's background by construction,
				// since the text is drawn in it.
				if (sep && c.isValid())
					draw_grid_separator(dev->buffer(), sep_x, c.top(),
					                    c.bottom(), fg);
				// THE DECORATION, which this drew nowhere while
				// CellItemDelegate placed one -- the THIRD field found split
				// between the two writers, after textElideMode and
				// displayAlignment, and the default is the broken one again
				// because the delegate is the optional extra. Measured on a
				// QListWidget carrying an icon: the delegate reserved three
				// cells and placed the picture, and this put the label at
				// column 1 with no cells for it and nothing placed, so a
				// program that did not install the delegate showed no icons
				// in any item view.
				//
				// Through the painter rather than into the buffer, because
				// CellPaintEngine::drawPixmap IS the funnel -- two cells or
				// more each way becomes a real placement and anything
				// smaller substitutes a glyph. A second copy of that
				// decision here would be a second answer to one question.
				// The delegate's own comment says so at its call.
				if (pictured) {
					const int dcw = GridMetrics::cw(), dch = GridMetrics::ch();
					// BESIDE takes columns from the row run; ABOVE takes
					// ROWS and leaves the run alone, which is the shape the
					// sizing half has always kept an item's extra rows for.
					// Reserving columns either way took a four-cell icon-mode
					// item whole: measured, its caption went from ` cap` to
					// nothing at all, because the run had no cells left and
					// the label elided to the empty string.
					const int at = beside
					    ? leading_edge(c.left(), c.right(), used, dw,
					                   vi->direction)
					    : leading_edge(c.left(), c.right(), 0, dw,
					                   vi->direction);
					const QRect box(opt->rect.left() + (at - c.left()) * dcw,
					                opt->rect.top()
					                + (beside && dh == 1 ? one_row - c.top() : 0)
					                  * dch, dw * dcw, dh * dch);
					const QPixmap pm = icon_on_ground(
					    vi->icon.pixmap(vi->decorationSize), opt->palette,
					    dev->buffer(), at, c.top());
					// Inside the item, as QCommonStyle has it: a picture
					// taller than its row lay over the rows below.
					p->save();
					p->setClipRect(opt->rect, Qt::IntersectClip);
					p->drawPixmap(decoration_rect(box, pm, vi->decorationSize), pm);
					p->restore();
					if (beside) used += dw + 1;    // the picture and one space
				}
				const int text_at = leading_edge(c.left(), c.right(), used,
				                                 room, vi->direction);
				// And displayAlignment, discarded the same way. A model that
				// right-aligns a numeric column is not being decorative: it
				// is asking for the digits to line up, which is the whole
				// reason the convention exists. Left-aligned, "7" and "1234"
				// share a column and agree about nothing.
				//
				// CellItemDelegate has honoured this all along, so a program
				// that installed qtty's delegate was right and the same
				// program without it was wrong -- and the delegate is the
				// optional extra, so the default was the broken one. The two
				// writers agree now; the arithmetic is the delegate's.
				//
				// Made VISUAL first, which it was not: Qt::AlignLeft on an
				// item means the leading edge, and QCommonStyle maps it
				// through QStyle::visualAlignment before drawing. Without
				// that a right-to-left list left its labels on the left
				// while every built-in style moves them.
				//
				// Written as an offset from text_at rather than from
				// c.right(), because the two are the same cell going one way
				// and `used` cells apart going the other.
				const Qt::Alignment al =
				    QStyle::visualAlignment(vi->direction, vi->displayAlignment);
				for (int i = 0; i < lines.size(); ++i) {
					int text_x = text_at;
					const int shown_cells = text_cells(lines.at(i));
					if (al & Qt::AlignRight)
						text_x = text_at + room - shown_cells;
					else if (al & Qt::AlignHCenter)
						text_x = text_at + (room - shown_cells) / 2;
					dev->buffer().text(text_x, text_top + i, lines.at(i), fg, bg,
					                   la, vi->direction);
				}
				return;
			}
			break;
		case CE_HeaderSection:
			return;                                    // no chrome; label only
		// A TOOL BOX SECTION IS A DISCLOSURE, not a tab with a corner.
		// QCommonStyle draws the shape as a polygon with a diagonal, and on
		// a grid that arrived as a rule in #7b7b7b ending in a box-drawing
		// diagonal: measured on a three-section box, 76 Rgb cells under a
		// theme whose every role answers Default, a rule trailing each
		// title and a stray one on a row of its own.
		//
		// The shape draws nothing, the way a header section does. What says
		// where a section is and whether it is open belongs in the label,
		// because on a terminal one row is all there is.
		case CE_ToolBoxTabShape:
			return;
		case CE_ToolBoxTabLabel:
			if (auto *tb = qstyleoption_cast<const QStyleOptionToolBox *>(opt)) {
				// The same pair a tree uses for a node that can be opened,
				// deliberately: a tool box IS a disclosure list, and a
				// terminal user who has met one in a tree has met this.
				const bool open = opt->state & State_Selected;
				const QString mark = open ? QStringLiteral("\u25be")
				    : opt->direction == Qt::RightToLeft
				        ? QStringLiteral("\u25c2") : QStringLiteral("\u25b8");
				const QString label =
				    elide_to_cells(strip_mnemonic(tb->text),
				                   qMax(0, c.width() - 2));
				// Reverse for the open section, which is what CE_TabBarTab
				// spells for the current tab, and the focus mark on top of
				// it -- a QToolBox's tab is a QAbstractButton and a Tab
				// stop, so it needs to say when it has the keys.
				Attrs a = open ? Attrs(Attr::Reverse) : Attrs();
				const Attrs ta = label_attrs(opt, w, a | focus_attrs(w));
				const int label_x = leading_edge(c.left(), c.right(), 2,
				                                 text_cells(label),
				                                 opt->direction);
				dev->buffer().text(leading_edge(c.left(), c.right(), 0, 1,
				                                opt->direction),
				                   c.top(), mark, Color(), Color(), ta);
				dev->buffer().text(leading_edge(c.left(), c.right(), 1, 1,
				                                opt->direction),
				                   c.top(), QStringLiteral(" "),
				                   Color(), Color(), ta);
				dev->buffer().text(label_x, c.top(), label,
				                   Color(), Color(), ta, opt->direction);
				// AND THE MNEMONIC UNDERLINED, which matters more here than
				// on a menu item. A section header is Qt::NoFocus and in
				// nobody's tab chain, so a letter in its title is the only
				// key that opens the section -- measured, a box titled
				// "&One", "&Two", "T&hree" opens each from Alt and
				// pointer_only() then names none of them. A key that is the
				// only way in and is not marked on the screen is a key
				// nobody finds.
				//
				// Offset by the two cells the mark and its space take, and
				// guarded against the elide having cut the letter off, which
				// is the same shape CE_MenuItem and the tool button use.
				mark_mnemonic(dev, label_x, c.top(), label,
				              strip_mnemonic(tb->text),
				              mnemonic_index(tb->text), opt->direction);
				return;
			}
			break;
		case CE_HeaderLabel:
			if (auto *h = qstyleoption_cast<const QStyleOptionHeader *>(opt)) {
				// One cell in, which is where CE_ItemViewItem starts an item's
				// text. The two are read as a COLUMN and they did not line up:
				// measured on a two-column table, "Name" began at column 0 and
				// the "r0" under it at column 1, so every heading sat one cell
				// to the left of the data it names. A header is only a label
				// because of what is below it.
				// And the same ALIGNMENT as the data, which this ignored.
				// The comment above is about the two lining up as a column,
				// and that argument does not stop at the left edge: a model
				// that right-aligns a numeric column right-aligns its
				// heading too, and the heading stayed left while the numbers
				// under it moved. Measured on a table whose header and cells
				// both asked for AlignRight:
				//
				//     ' Size         '      before
				//     '           7  '
				//     '        1234  '
				//
				// The arithmetic is CE_ItemViewItem's, for the same reason
				// the starting column is.
				const int head_sep = h->orientation == Qt::Horizontal
				    ? grid_sep_cells(w ? w->parentWidget() : nullptr,
				                     h->section) : 0;
				// A heading's icon, at its leading edge with a space after it:
				// a mark where it is one of Qt's own, else the picture.
				const QString mark = standard_mark(h->icon, opt->direction);
				const int pictured = h->icon.isNull() ? 0
				    : mark.isEmpty() ? icon_cells(QSize()).width() + 1 : 2;
				const QString label = elide_to_cells(h->text, c.width()
				    - (h->orientation == Qt::Horizontal ? 1 : 0) - head_sep
				    - pictured);
				// AlignRight only, and CENTRING is deliberately still
				// ignored. Qt centres a horizontal header by default, and
				// the decision above -- line the heading up with the data --
				// is a decision to override that default. Honouring the
				// centre would undo it for every ordinary table, which two
				// checks in the suite said immediately when this first
				// honoured all three alignments.
				//
				// Right is different because it is not a default: a model
				// that asks for it is expressing the same intent about the
				// heading as it did about the cells, and the heading now
				// follows the data to the other edge instead of only to the
				// near one.
				// And from the LEADING edge, by the leading_edge() and the
				// visualAlignment() CE_ItemViewItem uses, because "the
				// arithmetic is CE_ItemViewItem's" above is a promise this
				// did not keep once that arithmetic learned about direction.
				//
				// 8.420 mirrored the data and left the heading here, which
				// broke the one invariant this whole case exists for.
				// Measured on the fixture the suite already had, a
				// right-aligned column at 14x5 under RightToLeft:
				//
				//     before 8.420   head ends 13   data ends 13   lined up
				//     after  8.420   head ends 13   data ends  2   eleven out
				//
				// The indent is the same half: a heading one cell in from
				// the LEFT sits one cell off a row whose own indent has
				// moved to the other end, which is the AlignLeft case and
				// was out by one even before.
				//
				// Identical to the old expressions under LeftToRight --
				// at = L+1 + room - fits is R+1-fits when room is width-1 --
				// so this moves nothing that was right.
				// AND ONLY A HORIZONTAL HEADER IS INDENTED, which is what
				// every argument above is about: a heading and the column of
				// data BELOW it. A VERTICAL header names a row, and that
				// row's data is to the RIGHT -- there is nothing under it to
				// line up with, so the indent buys nothing there and costs
				// the label.
				//
				// It costs the whole label, because Qt sizes a vertical
				// header to exactly fit its widest text. One cell of indent
				// therefore guarantees the text never fits, at every length.
				// Measured 2026-10-20 on a two-row table:
				//
				//     label          header   drawn
				//     'r'            1 cell   nothing at all
				//     'r1'           2 cells  an ellipsis, alone
				//     'row'          3 cells  r + an ellipsis
				//     'row-1'        5 cells  row + an ellipsis
				//     'a-longer-one' 12 cells a-longer-o + an ellipsis
				//
				// So no application could show row labels: every one of them
				// lost at least its last character and a short one lost
				// everything. A horizontal header escapes because its
				// section width is the COLUMN's, which is sized by the view
				// and is normally wider than the heading -- which is why this
				// stood while the rule looked right.
				//
				// The orientation is read off the option rather than by
				// casting to QHeaderView, because a style is handed what to
				// draw and not who asked. QStyleOptionHeader defaults to
				// Horizontal, so a caller that sets nothing keeps the
				// indent it had.
				const int indent = h->orientation == Qt::Horizontal ? 1 : 0;
				// AND THE SEPARATOR CELL, by the promise two comments above:
				// "the arithmetic is CE_ItemViewItem's". That item now
				// reserves its last cell for the column separator, so a
				// heading that did not would share no edge with its data --
				// which is exactly what the suite said when this change
				// reserved the cell on the data side alone, in all four
				// direction-and-alignment configurations.
				//
				// The view rather than the header carries the property, the
				// header being its child.
				const int sep = h->orientation == Qt::Horizontal
				    ? grid_sep_cells(w ? w->parentWidget() : nullptr,
				                     h->section) : 0;
				const int room = c.width() - indent - sep - pictured;
				const int from = leading_edge(c.left(), c.right() - sep,
				                              indent + pictured, room,
				                              opt->direction);
				// A row's name beside that row's words, where they are.
				const int row = c.top() + (h->orientation == Qt::Vertical
				    ? aligned_row(c.height(), 1, h->textAlignment) : 0);
				if (pictured && room >= 0) {
					const int wide = pictured - 1;
					const int left = leading_edge(c.left(), c.right() - sep,
					                              indent, wide, opt->direction);
					const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
					if (!mark.isEmpty())
						dev->buffer().text(left, row, mark, Color(), Color(),
						                   with_state(opt));
					else
						draw_button_icon(p, opt, h->icon, QSize(),
						    QRect(opt->rect.left() + (left - c.left()) * cw,
						          opt->rect.top() + (row - c.top()) * ch,
						          wide * cw, ch));
				}
				const int fits = text_cells(label);
				const Qt::Alignment hal =
				    QStyle::visualAlignment(opt->direction, h->textAlignment);
				int at = from;
				// A heading nobody aligned is centred by Qt and led by the
				// edge its column starts at here, which is the right one when
				// the table runs that way: read as "not right", it stood at
				// the far side of its column from the data.
				if ((hal & Qt::AlignRight)
				    || (opt->direction == Qt::RightToLeft
				        && !(hal & Qt::AlignLeft)))
					at = from + room - fits;
				dev->buffer().text(at, row, label, Color(), Color(),
				                   label_attrs(opt, w, Attr::Bold),
				                   opt->direction);
				// AND THE SEPARATOR, on the heading's row too.
				//
				// NOT COSMETIC, and the suite is what established it. The
				// invariant that a heading shares an edge with its data is
				// measured as the RIGHTMOST INK on each row, and a
				// separator is ink: drawing one on the data rows alone put
				// the data's rightmost cell one column right of the
				// heading's and broke the check in all four
				// direction-and-alignment configurations. Measured with the
				// arithmetic instrumented -- the text moved correctly to
				// column 10 on both sides and the data's reading of 11 was
				// this glyph.
				//
				// It also closes something older. Qt's own grid never
				// reached a header row at all, because the rule road
				// refuses a line that meets any content and a heading is
				// content -- so a table rendered with separators between
				// its data and none between its headings. One writer, one
				// rule, every row. project.md 8.708.
				if (sep)
					draw_grid_separator(dev->buffer(), c.right(), c.top(),
					                    c.bottom(),
					                    fg_for(opt->palette.color(
					                        QPalette::WindowText).rgba()));
				return;
			}
			break;
		case CE_TabBarTab:                             // shape + label in one
			if (auto *t = qstyleoption_cast<const QStyleOptionTab *>(opt)) {
				const bool sel = opt->state & State_Selected;
				// The marker was drawn literally here and nowhere else was it
				// missing entirely -- measured, "&General" came out
				// "[&Genera..." , the ampersand both visible AND stealing the
				// cell that made the label elide a character early.
				// The brackets span the WHOLE tab, not just its text. Qt
				// sizes a tab wider than its label -- a closable one wider
				// still, to hold the close button -- and drawing "[One]" at
				// the left of a thirteen-cell tab left eight cells for the
				// tab bar's base rule to show through: "[One]-------X-". A
				// tab is a region you can click, and the bracket is what says
				// where it ends.
				QString inner = strip_mnemonic(tab_label(t, w));
				const int room = qMax(0, c.width() - 2);
				inner = elide_to_cells(inner, room);
				// Padded in CELLS, which is the unit `room` is in.
				// `inner.size()` counts QChars: a wide cluster is one QChar
				// and two cells, so a tab titled with a single CJK character
				// was padded as though it were one cell wide, the label
				// overran the tab, and the outer elide below dropped the
				// CLOSING BRACKET for an ellipsis. Measured on a tab whose
				// one-character CJK title fits it exactly: the bracket came
				// back as an ellipsis. A tab that is not
				// truncated then looks as though it is, and the bracket is
				// what says where a tab ends -- which the comment above
				// argues at length and this arithmetic then undid.
				const QString pad(qMax(0, room - text_cells(inner)),
				                  QLatin1Char(' '));
				// Underline rather than reverse, because reverse is taken:
				// the selected tab already carries it, and the tab bar owning
				// focus is a different fact from which tab is current. A bar
				// that has the keys shows its current tab underlined as well
				// as reversed; one that does not shows it reversed alone.
				Attrs ta = sel ? Attrs(Attr::Reverse) : Attrs();
				if (sel && owns_focus(w)) ta |= Attr::Underline;
				// The title apart from its brackets and padding, for the
				// reason the push button gives. A tab too narrow for the
				// pair says so with an ellipsis rather than half of it.
				const Attrs la = label_attrs(opt, w, ta);
				if (c.width() < 2) {
					dev->buffer().text(c.left(), c.top(),
					                   elide_to_cells(QStringLiteral("[]"),
					                                  c.width()),
					                   Color(), Color(), la);
					return;
				}
				dev->buffer().text(c.left(), c.top(), QStringLiteral("["),
				                   Color(), Color(), la);
				// The spare cells hold the close button, which Qt puts at the
				// trailing end: on the left when the bar runs right to left,
				// where it was drawn over the title's first letter.
				const int title_at = c.left() + 1
				    + (opt->direction == Qt::RightToLeft ? int(pad.size()) : 0);
				const int pad_at = opt->direction == Qt::RightToLeft
				    ? c.left() + 1 : title_at + text_cells(inner);
				dev->buffer().text(title_at, c.top(), inner, Color(), Color(),
				                   la, opt->direction);
				dev->buffer().text(pad_at, c.top(), pad, Color(), Color(), la);
				dev->buffer().text(c.left() + 1 + qMax(room, text_cells(inner)),
				                   c.top(), QStringLiteral("]"),
				                   Color(), Color(), la);
				// THE MNEMONIC, underlined, but only while the key
				// answers. 8.37 recorded a tab's letter as doing nothing
				// and left it unmarked on the rule this file states for
				// the push button: "underlining a key that does nothing
				// is worse than leaving it bare". The key answers under
				// the conventions as of 8.155 -- measured 2026-10-22,
				// Alt+S on a tab labelled "&Second" switches to it with
				// the bundle on and does nothing with it off -- so the
				// mark follows the answer rather than the label.
				//
				// Read off the STRIPPED text, which is what was drawn:
				// the index mnemonic_index() returns counts the literal
				// characters, and the cell is that many CELLS along
				// rather than that many characters, a wide label being
				// two apiece.
				//
				// Invisible on the current tab, which is the right place
				// for it to be: a selected tab with the focus already
				// underlines its whole label, and the tab a user wants a
				// letter for is one of the others.
				const int mn = keyboard_conventions()
				               ? mnemonic_index(t->text) : -1;
				mark_mnemonic(dev, title_at, c.top(), inner,
				              strip_mnemonic(t->text), mn, opt->direction);
				return;
			}
			break;
		case CE_ProgressBar:
			if (auto *pb = qstyleoption_cast<const QStyleOptionProgressBar *>(opt)) {
				// minimum == maximum is Qt's indeterminate bar: the range
				// is unknown and the desktop animates it. It was drawn as a
				// bar at 0% with "0%" written across it, which does not read
				// as "working" -- it reads as stalled, which is the one thing
				// it is not. A distinct shade and no number says the length
				// of the job is unknown, without inventing an animation a
				// frame-diffing renderer would repaint the screen for.
				// The bar itself, and not only its percentage. Drawn with
				// put_cluster and no attributes, a disabled progress bar was
				// identical to a running one while the number over it was
				// dim -- one widget carrying both answers, which is the
				// disabled-item-view fault at a control that happens not to
				// write its glyphs through text().
				const Attrs bar = with_state(opt);
				const int span = pb->maximum - pb->minimum;
				const bool unknown = span <= 0;
				const double frac = span > 0 ? double(pb->progress - pb->minimum) / span : 0.0;
				// Vertical bars fill upward, and were drawn as a horizontal
				// bar in their top row with the rest of the widget left
				// blank -- a meter reading nothing, in the orientation an
				// application picks precisely because it has a tall space.
				// Qt reports the orientation in the state flags.
				const bool horizontal = pb->state & State_Horizontal;
				const int extent = horizontal ? c.width() : c.height();
				const int filled = qRound(frac * extent);
				// ACROSS THE CROSS AXIS, not one cell of it. The loop below
				// walks the bar's LENGTH and wrote a single row or column,
				// so a bar thicker than one cell painted a line and left
				// the rest of its own rect showing the window ground --
				// measured in both orientations:
				//
				//     horizontal 10x3     |#####:::::|   and two blank rows
				//     vertical    6x4     |#     |       and five blank columns
				//
				// This is the defect the comment above records, on the other
				// axis: "a meter reading nothing, in the orientation an
				// application picks precisely because it has a tall space."
				// An application that gave the bar its width chose that as
				// deliberately as it chose the height, and the cells inside a
				// widget's rect are the widget's to paint -- unpainted ones
				// are not a style's answer, they are the ground showing
				// through a control.
				//
				// Every check here used a fixture exactly one cell thick --
				// `setGeometry(0, 0, cw, ch * 4)` for the vertical one -- so
				// the question could not arise in either orientation.
				// THE WIDGET'S OWN EXTENT IN CELLS, not the cell rect's. They
				// differ whenever a rect straddles a boundary: a bar one row
				// tall starting at y=103 with a 19-pixel row covers parts of
				// rows 5 and 6, and cells_of() reports both -- so filling the
				// cell rect drew a one-row bar two rows tall. Measured by the
				// disabled-widget sweep, whose fixture sets spacing to zero
				// and therefore packs widgets off the grid on purpose: the
				// second row landed in the NEXT widget's band and reported a
				// disabled scroll bar with 24 of 48 cells undimmed. The
				// fixture was right and the first version of this fill was
				// wrong.
				//
				// Dividing the pixel extent is what separates the two: 19/19
				// is one row however the rect is placed, and a four-row bar is
				// four. Never below one, because a bar shorter than a row
				// still has to draw.
				const int cross = horizontal
				    ? qMax(1, opt->rect.height() / GridMetrics::ch())
				    : qMax(1, opt->rect.width() / GridMetrics::cw());
				const auto lay = [&](int along, const QString &g) {
					for (int k = 0; k < cross; ++k) {
						if (horizontal)
							dev->buffer().put_cluster(c.left() + along,
							                          c.top() + k, g,
							                          Color(), Color(), bar);
						else
							dev->buffer().put_cluster(c.left() + k,
							                          c.top() + along, g,
							                          Color(), Color(), bar);
					}
				};
				if (unknown) {
					for (int i = 0; i < extent; ++i)
						lay(i, QStringLiteral("▒"));
					return;
				}
				for (int i = 0; i < extent; ++i) {
					// Upward: the bottom cell is the first to fill, which is
					// what a column of liquid does and what a bar drawn from
					// the top would get exactly backwards.
					//
					// And invertedAppearance, which this ignored: an inverted
					// bar filled from the same end as an ordinary one, so a
					// meter an application had deliberately reversed read
					// backwards at every value. It is the third control in
					// this file found doing that -- the dial and the scroll
					// bar were the other two -- and the only one whose option
					// names the property outright rather than folding it into
					// an upsideDown flag that means something different per
					// control.
					//
					// An exclusive or, because the two reversals compose: a
					// vertical bar already fills from the far end, so
					// inverting it fills from the near one.
					//
					// AND A THIRD REVERSAL, the layout direction. A
					// horizontal bar fills from the right in a
					// right-to-left layout and a vertical one is
					// unaffected; measured against plain Qt with Fusion,
					// which puts every lit pixel of a 25% bar in the left
					// half under LeftToRight and in the right half under
					// RightToLeft. This file drew both the same, so a
					// right-to-left meter read as its own complement.
					const bool rtl = pb->direction == Qt::RightToLeft;
					const bool from_start = (horizontal && !rtl)
					                        != pb->invertedAppearance;
					const bool on = from_start ? i < filled : i >= extent - filled;
					const QString g = on ? QStringLiteral("█") : QStringLiteral("░");
					lay(i, g);
				}
				// A value BELOW the minimum is Qt's "no progress yet", and a
				// freshly constructed QProgressBar is in it -- value -1
				// against a minimum of 0. QProgressBar::text() returns an
				// empty string for exactly that case, and the fallback below
				// read the empty string as "nobody supplied text, so compute
				// one": a fresh or reset bar wrote -1% across itself.
				//
				// The fallback is kept for the case it was written for, an
				// option built by hand with no text in it, which is how this
				// style is driven from a QStyleOption directly. What is
				// separated out is Qt's own refusal to name a percentage.
				//
				// Of a QProgressBar an empty text is always its own answer:
				// setFormat("") asks for a bar with no words.
				const bool no_progress = pb->progress < pb->minimum
				    || (pb->text.isEmpty() && qobject_cast<const QProgressBar *>(w));
				// AND ONLY IF IT FITS WHOLE. The label was centred by
				// subtracting half its length from the middle, which goes
				// NEGATIVE when it is wider than the bar -- so the leading
				// digits fell outside the widget and the tail was left
				// reading as a different number:
				//
				//     value  25%   at 2 cells |5%|   reads as five
				//     value  50%   at 2 cells |0%|   reads as zero
				//     value 100%   at 3 cells |00%|  reads as zero, on a
				//                                    job that has finished
				//
				// That is the one kind of wrong worth more than a missing
				// mark: not absent information but confident misinformation,
				// and a finished bar reporting 0% is the worst of it.
				//
				// NEITHER TRUNCATION IS SAFE FOR A NUMBER, which is why this
				// omits rather than elides. Keeping the tail gives 0% for
				// fifty; keeping the head gives 5 for fifty; an ellipsis
				// gives no number at all while still claiming the cells. A
				// bar with no room for its figure still shows its fill,
				// which is the same fact at lower precision and cannot be
				// read as another value.
				//
				// Measured in COLUMNS rather than in QChars, which is the
				// rule this library asks of custom widgets: a percentage is
				// ASCII today and pb->text is whatever an application set.
				if (pb->textVisible && !no_progress) {
					const QString label = pb->text.isEmpty()
					    ? QStringLiteral("%1%").arg(qRound(frac * 100)) : pb->text;
					int wide = 0;
					for (const QString &cl : to_clusters(label))
						wide += cluster_width(cl);
					// AND THE CENTRING ITSELF WAS WRONG, which the guard
					// above only half hid. `c.center().x() - wide / 2` is not
					// the centred START: QRect::center() rounds down, so for a
					// two-cell bar it is the LEFT cell, and subtracting half
					// the label puts the first character outside the widget
					// even when the label fits exactly. Measured after the
					// guard landed and before this line changed -- `5%` in two
					// cells still drew `%`, and `100%` in four still drew
					// `00%`, which is the same wrong number with a narrower
					// cause.
					//
					// left + (width - wide) / 2 is the centred start, is never
					// negative while the guard holds, and gives 0 in both of
					// those cases.
					if (wide <= c.width())
						dev->buffer().text(c.left() + (c.width() - wide) / 2,
						                   c.top(), label, Color(), Color(),
						                   label_attrs(opt, w, Attr::Reverse));
				}
				return;
			}
			break;
		case CE_Splitter: {
			// A handle between two FRAMED panes is a third rule beside
			// their two. Reported from fuzzypickles, whose chat tab splits
			// two framed panes and came out `>|<` -- the left pane's edge,
			// this bar, and the right pane's edge, three vertical rules
			// side by side where a terminal wants one.
			//
			// Not simply dropped, because between two UNFRAMED panes the
			// bar is the only thing saying where the split is or that it
			// can be dragged. So the question is whether the neighbours
			// draw an edge here already, and that is asked of the widgets
			// rather than of the cells: Qt paints a parent before its
			// children, so at this moment the panes' borders are not in
			// the buffer yet and looking there would always find it empty.
			//
			// The widget handed here is the SPLITTER, not the handle --
			// measured, not assumed: a cast to QSplitterHandle fails and
			// the className is QSplitter. So the handle is identified by
			// the rectangle being painted, and its two neighbours are the
			// panes either side of it.
			bool neighbours_draw_edges = false;
			{
				const auto *sp = qobject_cast<const QSplitter *>(w);
				// The second branch is DELIBERATELY uncovered. Measured on
				// this Qt, `w` is always the QSplitter -- a cast to
				// QSplitterHandle fails and the class name says QSplitter --
				// so the handle case never occurs and coverage names these
				// three lines every run. It is kept because which of the two
				// Qt hands over is Qt's choice and not this project's, and
				// three lines is cheap against a version that chooses the
				// other. Recorded so the next reader does not delete it as
				// dead or waste a session trying to reach it.
				if (!sp)
					if (const auto *h =
					        qobject_cast<const QSplitterHandle *>(w))
						sp = h->splitter();
				if (sp) {
					const auto framed = [](QWidget *x) {
						const auto *f = qobject_cast<QFrame *>(x);
						return f && f->frameShape() != QFrame::NoFrame;
					};
					// EVERY pane, not the two beside this handle, because
					// the style cannot tell which handle it is drawing.
					//
					// The first version tried: it walked the handles and
					// took the one whose geometry met `opt->rect`. Coverage
					// showed those lines never executed, and measuring said
					// why -- `opt->rect` is the handle's OWN rect, origin
					// (0,0), while `handle(i)->geometry()` is its position
					// in the splitter. Measured: `opt->rect=0,0 10x114`
					// against `handle1=184,0 10x114`. Two coordinate
					// spaces, so the test could only succeed for a handle
					// at the very left, and a fallback nobody noticed was
					// doing all the work.
					//
					// ALL rather than ANY, which is the change that fallback
					// needed. A splitter whose panes are all framed needs no
					// bar anywhere; one with any UNFRAMED pane has at least
					// one junction where the bar is the only thing marking
					// the split, and drawing it there matters more than the
					// doubled rule it costs beside a framed neighbour.
					// Losing the separator is worse than doubling one.
					neighbours_draw_edges = sp->count() > 0;
					for (int i = 0; i < sp->count(); ++i)
						if (!framed(sp->widget(i))) {
							neighbours_draw_edges = false;
							break;
						}
				}
			}
			if (neighbours_draw_edges) return;
			const bool horizontal_handle = opt->rect.width() < opt->rect.height();
			const QString g = horizontal_handle ? QStringLiteral("│") : QStringLiteral("─");
			const Attrs a = with_state(opt);
			for (int y = c.top(); y <= c.bottom(); ++y)
				for (int x = c.left(); x <= c.right(); ++x)
					dev->buffer().put_cluster(x, y, g, Color(), Color(), a);
			return;
		}
		case CE_ScrollBarAddLine: case CE_ScrollBarSubLine:
		case CE_ScrollBarAddPage: case CE_ScrollBarSubPage:
		case CE_ScrollBarSlider:
			return;                                    // drawn whole in CC_ScrollBar
		default:
			break;
		}
	}
	QProxyStyle::drawControl(ce, opt, p, w);
}

void GridStyle::drawComplexControl(ComplexControl cc, const QStyleOptionComplex *opt,
                                   QPainter *p, const QWidget *w) const {
	if (auto *dev = cell_target(p)) {
		QRect c = cells_of(opt->rect, p, dev, w);
		const QWidget *pw = painted_widget(p, w);
		const CellClip bound(dev, pw ? widget_cells(visible_rect(pw), p, dev, pw) : c);
		switch (cc) {
		case CC_ScrollBar:                             // section 16 F5: self-drawn whole
			if (auto *sb = qstyleoption_cast<const QStyleOptionSlider *>(opt)) {
				const bool vert = sb->orientation == Qt::Vertical;
				const int len = vert ? c.height() : c.width();
				// UNREACHABLE, and said so rather than removed: cells_of()
				// goes through cells_of_rect(), which takes qMax(1, ...) of
				// both dimensions, so a cell rect is never smaller than one
				// cell and len is never below 1. Branch coverage names this
				// every time and a session chased it once -- the note is
				// cheaper than the next chase.
				//
				// The measuring side is NOT the same: subControlRect divides
				// pixels by the cell size directly, which does reach zero,
				// and its guard is real and defended by a check.
				if (len <= 0) return;
				// ONE cell says a bar is there, which is more than a blank
				// cell says. This returned below two, so an application
				// using qtty's own "qtty.cells" hint to ask for a one-cell
				// scroll bar got an invisible control -- and so did a table
				// with both bars in a two-row slot, the horizontal one
				// taking the vertical one's second row.
				//
				// The premise that nothing sensible fits already fails a
				// cell higher up: at TWO cells the loop below draws both
				// arrow heads and no position at all, so the guard was not
				// withholding position, only the last "a bar is here".
				// CC_ToolButton settles the same question three arms away
				// and the other way -- two cells of [] say a button is here
				// and nothing else, and that is more than two blank cells
				// say.
				//
				// The glyph carries what one cell can: which end the view
				// is at, or that it is somewhere between.
				if (len == 1) {
					const int range = sb->maximum - sb->minimum;
					QString g;
					if (range <= 0)
						g = QStringLiteral("░");
					else if (sb->sliderPosition <= sb->minimum)
						g = vert ? QStringLiteral("▼") : QStringLiteral("▶");
					else if (sb->sliderPosition >= sb->maximum)
						g = vert ? QStringLiteral("▲") : QStringLiteral("◀");
					else
						g = QStringLiteral("█");
					dev->buffer().put_cluster(c.left(), c.top(), g, Color(),
					                          Color(),
					                          with_state(opt) | focus_attrs(w));
					return;
				}
				const int track = len - 2;
				// In 64 bits: a track times the position in a long file or
				// a picture of many rows is past 32.
				const qint64 span = qint64(sb->maximum) - sb->minimum;
				// A BAR WITH NOTHING TO SCROLL FILLS ITS TRACK, which is
				// Qt's answer and was not this one's. Measured on Fusion
				// with the option QScrollBar itself fills: at range 4..4 it
				// gives SC_ScrollBarSlider 92 px of a 92 px groove, 100 per
				// cent. This left thumb_len at 1, so a bar with nothing to
				// scroll drew a single cell at the start -- which is what a
				// bar scrolled TO the start looks like, so the picture said
				// "there is more below" about a view that was complete.
				//
				// AND NO TRACK MEANS NO THUMB, which qMax(1, track) got
				// wrong in the one case it was not written for. At two cells
				// the bar is two arrows with nothing between them -- drawn as
				// two arrow heads, measured -- while this answered a one-cell
				// thumb at cell 1, which is the ADD LINE's cell. Two parts of
				// one control claiming one cell is resolved by the hit test's
				// bit order rather than by intent, so the click was right by
				// luck and the rect was a phantom nothing drew. `track` is the
				// same number wherever there IS a track, which is what the
				// paragraph above is about.
				int thumb_len = track, thumb_pos = 0;
				if (span > 0 && track > 0) {
					thumb_len = int(qBound(qint64(1), qint64(track) * sb->pageStep
					                / qMax(qint64(1), span + sb->pageStep),
					                qint64(track)));
					thumb_pos = int((track - thumb_len)
					          * (qint64(sb->sliderPosition) - sb->minimum) / span);
					// invertedAppearance, which this ignored: an inverted bar
					// drew identically to an ordinary one, so its thumb sat
					// at the wrong end of the track at every value.
					//
					// `if (upsideDown)` and NOT the dial's `if (!upsideDown)`
					// -- three controls share QStyleOptionSlider and none of
					// them agrees about this flag. Measured, printing what Qt
					// put in the option:
					//
					//     QScrollBar   both orientations   upsideDown == inverted
					//     QDial                            upsideDown == !inverted
					//     QSlider      vertical            upsideDown == !inverted
					//
					// So the right line here is the slider's and the wrong one
					// is the dial's, which was written an hour earlier in this
					// same file. Copying either without measuring gets one of
					// the two backwards.
					// The drawing's half of the pair above: the layout
					// direction reverses a horizontal bar and reaches this
					// arm through no flag of Qt's.
					if (sb->upsideDown
					    != (!vert && sb->direction == Qt::RightToLeft))
						thumb_pos = track - thumb_len - thumb_pos;
				}
				const Attrs a = with_state(opt);
				for (int i = 0; i < len; ++i) {
					QString g;
					if (i == 0)            g = vert ? QStringLiteral("▲") : QStringLiteral("◀");
					else if (i == len - 1) g = vert ? QStringLiteral("▼") : QStringLiteral("▶");
					else {
						const int t = i - 1;
						g = (t >= thumb_pos && t < thumb_pos + thumb_len)
						    ? QStringLiteral("█") : QStringLiteral("░");
					}
					// Focus marks the thumb, which is the part that moves.
					// The arrow heads and the track are the same whoever
					// owns the keys.
					const Attrs at = (i > 0 && i < len - 1
					                  && i - 1 >= thumb_pos
					                  && i - 1 < thumb_pos + thumb_len)
					                 ? a | focus_attrs(w) : a;
					if (vert) dev->buffer().put_cluster(c.left(), c.top() + i, g,
					                                   Color(), Color(), at);
					else      dev->buffer().put_cluster(c.left() + i, c.top(), g,
					                                   Color(), Color(), at);
				}
				return;
			}
			break;
		// An MDI window's title bar is its top border, which PE_FrameWindow
		// draws with the name on it. The base style's was left under that: its
		// colours behind the name, white on white where the window was not
		// the current one.
		case CC_TitleBar:
			dev->buffer().fill(QRect(c.left(), c.top(), c.width(), 1), Cell{});
			return;
		// And a maximised one's, which Qt puts in the menu bar: white boxes
		// two rows high there, over the end of the row below.
		case CC_MdiControls:
			dev->buffer().fill(QRect(c.left(), c.top(), c.width(), 1), Cell{});
			for (const auto &button : { std::pair(SC_MdiMinButton, u'_'),
			                            std::pair(SC_MdiNormalButton, u'\u25ab'),
			                            std::pair(SC_MdiCloseButton, u'\u2715') }) {
				if (!(opt->subControls & button.first)) continue;
				const QRect at = subControlRect(CC_MdiControls, opt, button.first, w);
				dev->buffer().put_cluster(
				    c.left() + at.center().x() / GridMetrics::cw(), c.top(),
				    QString(QChar(button.second)), Color(), Color(), with_state(opt));
			}
			return;
		case CC_ComboBox: {
			// A box needs three rows to have a line inside it, and since
			// sizeFromContents made a combo one cell tall it never has them.
			// Bracket it instead, which is what CE_PushButtonLabel already
			// does for a button and what a TUI reader expects: the control
			// has to be visibly a control, and at one row a frame cannot say
			// so. Before this it rendered as bare text with a marker, wearing
			// the one-cell indent where the frame used to be.
			const int row = one_line_row(opt, p, dev, w, c);
			const Attrs a = with_state(opt) | focus_attrs(w);
			CellBuffer &b = dev->buffer();
			// The option's `frame`, read here and in subControlRect from the
			// same expression. See there.
			// From combo_edge_cells(), which subControlRect() reads too --
			// the pairing the comment below depends on. A width that cannot
			// hold both borders, a value and an arrow draws no border at
			// all, so `framed` follows the cells rather than the option.
			const int edge = combo_edge_cells(opt, opt->rect.width());
			const bool framed = edge > 0;
			lay_own_ground(b, c, opt, QPalette::Button);
			if (framed) {
				if (c.height() >= 3) {
					draw_box(b, c, false, a);
				} else {
					b.put_cluster(c.left(), row, QStringLiteral("["),
					              Color(), Color(), a);
					b.put_cluster(c.right(), row, QStringLiteral("]"),
					              Color(), Color(), a);
				}
			}
			// Paired with subControlRect above: the arrow is drawn where
			// the hit test says it is, or a click lands on the frame -- so
			// it moves with `edge` as that does.
			b.put_cluster(opt->direction == Qt::RightToLeft ? c.left() + edge
			                                                : c.right() - edge,
			              row, QStringLiteral("▾"), Color(), Color(), a);
			return;                                    // label via CE_ComboBoxLabel
		}
		case CC_ToolButton:
			if (auto *tb = qstyleoption_cast<const QStyleOptionToolButton *>(opt)) {
				// Bracketed like a tab, which is the nearest thing already in
				// this style: a row of adjacent labels, one of which may be
				// current. A push button's angle brackets would read as a
				// dialog button sitting in a toolbar.
				const int row = c.top() + c.height() / 2;
				// Clear first. A toolbar draws its own background through
				// Channel B before its children, and the leftover showed
				// between the label and the closing bracket -- "[Cut-]".
				dev->buffer().fill(c, Cell{});
				dev->cleared(c);
				// owns_focus() for the focus third of this, and the
				// push button one case up says why the other two stay.
				const bool on = (tb->state & State_On)
				                 || (tb->state & State_Sunken)
				                 || owns_focus(w);
				// A bracket goes where a bracket fits, which is the rule the
				// rendering side already states for a rule. Two cells hold
				// "[]" and nothing else, so a dock widget's title buttons --
				// which Qt sizes in pixels, at not quite two cells each --
				// spent their whole budget on chrome and drew a pair of empty
				// boxes. Below three cells the content wins and the brackets
				// are dropped, for the reason the one-row line edit keeps its
				// two: the control is still visibly a control, and an empty
				// box is not one.
				// ...unless there is nothing to put in the cells. Dropping
				// the brackets buys room for content, and with no content it
				// buys an invisible control instead -- which is what an
				// icon-only action with no words became when this rule was
				// first written for the dock buttons. Two cells of "[]" say
				// "a button is here" and nothing else, and that is more than
				// two blank cells say.
				// AND "A BRACKET FITS" HAS TO MEAN ROOM FOR THE CONTENT
				// TOO, which a cell count alone cannot say. At exactly three
				// cells the brackets leave one, and a two-character label
				// elides into it as a bare ellipsis: measured 2026-10-20, a
				// tool button reading "Hi" drew `Hi` at two cells and `[...]`
				// at THREE -- one more cell carrying strictly less, which is
				// the one thing a width rule must never do.
				//
				// Settled by this rule's own argument rather than by a new
				// one: dropping the brackets buys room for content, and a
				// lone ellipsis is not content. So the question is asked of
				// the elided label instead of the width -- bracket when
				// something of the label survives inside them, and spend the
				// cells on content when nothing does. A one-character label
				// still brackets at three cells, `[H]`, because there it
				// does survive.
				const QString label = tool_button_label(tb, w);
				const QString inside =
				    elide_to_cells(label, qMax(0, c.width() - 2));
				const bool carries =
				    inside.size() > 1
				    || (inside.size() == 1 && inside.at(0) != QChar(0x2026));
				const bool bracket = label.isEmpty() || carries;
				// THE MARK GOES ON THE WHOLE GLYPH, brackets and menu arrow
				// included. It went on the label alone, so a focused tool
				// button read `[Tool]` with only the four middle cells
				// reversed while a focused push button reverses all of
				// `<Push>` -- two buttons, two different marks, and the guide
				// states one rule for both: "reverse video on the control's
				// own glyph: a push button's brackets, a check box's
				// brackets". The brackets ARE the glyph here, by this case's
				// own argument three comments up -- "two cells of `[]` say a
				// button is here".
				//
				// Measured focused against unfocused with two buttons in one
				// window, which is what makes the question askable: with a
				// single widget qtty seeds focus to the first tab stop and
				// both arms of the comparison come back focused.
				//
				// Found by pointing the closable tab's lens at its siblings --
				// a glyph drawn for one part of a control, missing the marks
				// of the region it belongs to. Same defect, one widget along.
				const Attrs mark = with_state(opt)
				                   | (on ? Attrs(Attr::Reverse) : Attrs());
				if (bracket) {
					dev->buffer().put_cluster(c.left(), row, QStringLiteral("["),
					                          Color(), Color(), mark);
					dev->buffer().put_cluster(c.right(), row, QStringLiteral("]"),
					                          Color(), Color(), mark);
				}
				// A menu is an affordance or it is nothing: a tool button
				// with a dropdown looked exactly like one without, so the
				// only way to discover it was to press it. The base style
				// draws this with PE_IndicatorArrowDown, which this style
				// answers -- but nothing reaches that primitive, because the
				// combo box, the spin box, the scroll bar and this are all
				// drawn whole here.
				const bool menu = tb->features & QStyleOptionToolButton::HasMenu;
				if (menu)
					dev->buffer().put_cluster(
					    opt->direction == Qt::RightToLeft ? c.left() + 1
					                                      : c.right() - 1,
					    row, QStringLiteral("▾"),
					    Color(), Color(), mark);
				const int inner = c.width() - (bracket ? 2 : 0) - (menu ? 2 : 0);
				if (inner > 0 && label.isEmpty() && !tb->icon.isNull()) {
					const int cw = GridMetrics::cw();
					const bool rtl = opt->direction == Qt::RightToLeft;
					draw_button_icon(p, opt, tb->icon, tb->iconSize,
					                 QRect(opt->rect.left()
					                       + (1 + (menu && rtl ? 2 : 0)) * cw,
					                       opt->rect.top(), inner * cw,
					                       c.height() * GridMetrics::ch()));
					return;
				}
				if (inner > 0) {
					const QString shown = elide_to_cells(label, inner);
					// AND PAST THE ARROW WHEN THE ARROW IS ON THIS SIDE.
					// The arrow mirrors just above and the label did not, so
					// under RightToLeft both were written to the same cell
					// and the label -- drawn second -- erased the arrow.
					// Measured on an eight-cell button with a menu:
					//
					//     left-to-right  [Cut  v]
					//     right-to-left  [Cut   ]
					//
					// so a mirrored tool button carried no sign that it had
					// a menu at all, while SC_ToolButtonMenu had correctly
					// moved to that same cell -- the cell showing the
					// label's first letter opened the menu. That is this
					// case's own standing fault inverted: not an arrow in a
					// cell no click reaches, but a click reaching a cell
					// with no arrow left in it.
					const int at = c.left() + (bracket ? 1 : 0)
					             + (menu && opt->direction == Qt::RightToLeft
					                ? 1 : 0);
					dev->buffer().text(at, row, shown, Color(), Color(),
					                   label_attrs(opt, w, on ? Attrs(Attr::Reverse)
					                                          : Attrs()),
					                   opt->direction);
					// The mnemonic, where the label IS the action's text.
					// A toolbar action's Alt key works -- measured, Alt+C
					// on "&Cut" triggers it -- and nothing said which
					// letter.
					//
					// Read off the ACTION, not the option. Measured: by
					// the time a tool button reaches this style its
					// `tb->text` is already "Cut" -- Qt strips the marker
					// before handing the option over -- so an index taken
					// from it is always -1 and the mark never appears. The
					// ampersand survives only on the QAction.
					//
					// Guarded on the label being that same text, because
					// tool_button_label() falls back to the TOOL TIP for an
					// icon-only action, and an index from the action would
					// then mark a letter of a different string.
					int mn = -1;
					if (const auto *btn = qobject_cast<const QToolButton *>(w))
						if (const QAction *act = btn->defaultAction())
							if (label == strip_mnemonic(act->text()))
								mn = mnemonic_index(act->text());
					mark_mnemonic(dev, at, row, shown, label, mn,
					              opt->direction);
				}
				return;
			}
			break;
		case CC_Slider:
			if (auto *sl = qstyleoption_cast<const QStyleOptionSlider *>(opt)) {
				const bool vert = sl->orientation == Qt::Vertical;
				const int len = vert ? c.height() : c.width();
				const int pos = slider_cell(sl, len);
				// A vertical slider's minimum is at the BOTTOM, which the
				// option says and this did not read: `upsideDown` is set by
				// QSlider to !invertedAppearance() for a vertical one, so it
				// is true by default. Drawn top-down, the whole control was
				// upside down -- 0 at the top, 100 at the bottom, and the
				// handle moving the wrong way under the arrow keys.
				//
				// Measured against Qt's own SC_SliderHandle for the same
				// widget: value 0 at y=84 of a six-row slider and value 100
				// at y=0, against this drawing's row 0 and row 5.
				//
				// The flag rather than the orientation, because a horizontal
				// slider with invertedAppearance set is the same question and
				// carries the same answer. It lives in slider_cell() now,
				// with the layout direction it was missing.
				// The groove carries the state; the handle also says whether
				// it is being held. Qt sets State_Sunken on a slider whose
				// handle has been grabbed, and this style already spells
				// "pressed" as reverse video at the tool button and the menu
				// bar item -- so the drag was a state in the model with
				// nothing on the screen, and the handle looked the same
				// whether it was being moved or merely sat where it was left.
				const Attrs a = with_state(opt);
				const Attrs held = ((opt->state & State_Sunken) ? Attrs(Attr::Reverse)
				                                                : Attrs())
				                   | focus_attrs(w) | a;
				for (int i = 0; i < len; ++i) {
					const bool handle = i == pos;
					const QString g = handle ? QStringLiteral("●")
					                : (vert ? QStringLiteral("│") : QStringLiteral("─"));
					const Attrs at = handle ? held : a;
					if (vert) dev->buffer().put_cluster(c.left(), c.top() + i, g,
					                                   Color(), Color(), at);
					else      dev->buffer().put_cluster(c.left() + i, c.top(), g,
					                                   Color(), Color(), at);
				}
				return;
			}
			break;
		case CC_Dial:
			// A dial is a slider that has been bent into a circle, and the
			// circle is the one part a cell grid cannot show. It carries the
			// same three numbers -- minimum, maximum, position -- in the same
			// QStyleOptionSlider, so it is drawn in the vocabulary a terminal
			// user already has from the slider above rather than in a new one
			// invented for it.
			//
			// Before this it fell through to the base style, which drew a
			// rotary knob into cells: two box-drawing characters, meaning
			// nothing and moving with the value in no legible way. It also
			// marked focus NOWHERE, which is the gap the widget sweep found
			// -- and not because the focus rect was suppressed: Fusion's dial
			// never asks for one, measured by making PE_FrameFocusRect draw a
			// mark, which changed every other widget and left the dial
			// identical.
			//
			// On the MIDDLE row of its rect rather than the top, because a
			// dial's rect is square-ish and a groove along its top edge reads
			// as a border.
			if (auto *dl = qstyleoption_cast<const QStyleOptionSlider *>(opt)) {
				const int len = c.width();
				// The SAME flag as the slider above, read with the OPPOSITE
				// polarity, and copying that line is how this gets broken.
				// Measured on a dial of each kind, printing what Qt put in
				// the option:
				//
				//     invertedAppearance(false)   upsideDown = 1
				//     invertedAppearance(true)    upsideDown = 0
				//
				// so a dial has it set by DEFAULT, where a horizontal slider
				// does not. `if (upsideDown) mirror`, which is right for the
				// slider, would put 0 at the right-hand end of every ordinary
				// dial. The slider's own comment records that exact fault
				// found the other way round -- the whole control upside down
				// -- which is why the flag was checked here at all rather
				// than assumed to be about vertical layout.
				QStyleOptionSlider line = *dl;
				line.upsideDown = !dl->upsideDown;
				const int pos = slider_cell(&line, len);
				const int row = c.top() + c.height() / 2;
				const Attrs a = with_state(opt);
				const Attrs held = ((opt->state & State_Sunken) ? Attrs(Attr::Reverse)
				                                                : Attrs())
				                   | focus_attrs(w) | a;
				for (int i = 0; i < len; ++i) {
					const bool handle = i == pos;
					const QString g = handle ? QStringLiteral("●")
					                         : QStringLiteral("─");
					dev->buffer().put_cluster(c.left() + i, row, g,
					                          Color(), Color(),
					                          handle ? held : a);
				}
				return;
			}
			break;
		case CC_SpinBox: {
			// Same as the combo above, and for the same reason.
			const int row = one_line_row(opt, p, dev, w, c);
			const Attrs a = with_state(opt) | focus_attrs(w);
			CellBuffer &b = dev->buffer();
			// The option's own two flags, read here and in subControlRect
			// from the same expressions. See there for what ignoring them
			// cost.
			// Through spin_cells(), which is also where the WIDTH enters:
			// the two flags were read here and in subControlRect() from
			// matching expressions, and neither asked whether what they
			// asked for fitted. See that helper for the table.
			const SpinCells div = spin_cells(opt, c.width());
			const int edge = div.edge;
			const bool framed = edge != 0;
			const bool buttons = div.arrows != 0;
			lay_own_ground(b, c, opt, QPalette::Base);
			if (framed) {
				if (c.height() >= 3) {
					draw_box(b, c, false, a);
				} else {
					b.put_cluster(c.left(), row, QStringLiteral("["),
					              Color(), Color(), a);
					b.put_cluster(c.right(), row, QStringLiteral("]"),
					              Color(), Color(), a);
				}
			}
			// Two cells, two arrows, and the reason is that a click has to be
			// able to reach both. A single plus-minus glyph said "this steps"
			// and nothing more, while SC_SpinBoxUp and SC_SpinBoxDown were
			// 10x19 rectangles at the SAME cell offset by half a row --
			// +100+0 and +100+9 -- so on a one-cell spin box they
			// overlapped, Qt picked the first, and
			// **no cell decremented**. Measured: clicking the arrow cell gave
			// 51 from 50, and no click anywhere gave 49.
			//
			// Half a row cannot be hit on a grid, so the fix is not a better
			// rectangle but a second cell. The glyphs are the tree's own
			// arrows, the ones tool_button_label() uses for an arrowType.
			// On the LEFT in a right-to-left layout, which is where Qt
			// puts them and where subControlRect above now says they are.
			// The two have to agree or the arrow is drawn in a cell a
			// click does not reach, which is this file's spin box fault
			// from the other side.
			const bool rtl = opt->direction == Qt::RightToLeft;
			if (buttons) {
				b.put_cluster(rtl ? c.left() + edge + 1 : c.right() - edge - 1,
				              row, QStringLiteral("▴"), Color(), Color(), a);
				b.put_cluster(rtl ? c.left() + edge : c.right() - edge, row,
				              QStringLiteral("▾"), Color(), Color(), a);
			}
			return;                                    // value text via child edit
		}
		default:
			break;
		}
	}
	QProxyStyle::drawComplexControl(cc, opt, p, w);
}

int GridStyle::styleHint(StyleHint hint, const QStyleOption *opt, const QWidget *w,
                        QStyleHintReturn *ret) const {
	if (hint == kGridStyleHint) return kGridStyleAnswer;
	switch (hint) {
	case SH_DialogButtonBox_ButtonsHaveIcons:
		// qtty draws no icons, so a button that reserves width for one spends
		// cells on something invisible. Worse, this hint comes from the
		// platform theme: measured, offscreen answers 0 and xcb answers 1, so
		// the same dialog laid its buttons out two cells apart depending on
		// the desktop the program was started from -- a "Cancel" button 90px
		// wide became 110. It was found by running the suite under a second
		// platform and watching one snapshot fixture shift.
		//
		// This is the ONLY such divergence, which is a measurement rather than
		// a hope: all 121 style hints and all 96 pixel metrics were compared
		// across the two platforms, and the other 216 agree.
		return 0;
	case SH_DialogButtonLayout:
		// Button ORDER, and the desktop was choosing it: offscreen answers
		// WinLayout and a gtk3 platform theme answers GnomeLayout, which puts
		// Cancel first. Measured -- the prefs_dialog fixture came back as
		// "<Cancel><OK>" under gtk3.
		//
		// Pinning to the value this library has always produced is not a
		// choice about button order; it is a refusal to let the order change
		// underneath a program. Changing it would be the decision, and this
		// is not that. It matters more here than on a desktop because a
		// terminal program is routinely run over ssh, where the machine
		// holding the desktop theme is not the machine anybody is looking at.
		return 0;                                  // QDialogButtonBox::WinLayout
	case SH_WindowFrame_Mask:
		// The corners of an MDI window have no pixels cut off here, so what is
		// behind it has no slivers beside them to paint: at a cell of 5x10
		// they were a rule across the whole area on the row of its title.
		return 0;
	case SH_ToolButtonStyle:
		// QToolBar defaults to Qt::ToolButtonIconOnly, and a terminal draws no
		// icon -- so a toolbar rendered as an empty strip. Measured: two
		// actions laid out correctly, 60x19 and 70x19, and not one glyph on
		// the screen. Text-only is the only setting that says anything here,
		// and it is the same judgement as pinning the dialog-button icon hint
		// above: space is not reserved for what cannot be drawn.
		//
		// A style hint rather than a change to QToolBar, because this is
		// exactly what the hint is for: an application that sets a style on
		// its toolbar explicitly still wins.
		return Qt::ToolButtonTextOnly;
	// No scroll arrows on a tab bar that overflows. Qt gives it two
	// QToolButtons sized from PM_TabBarScrollButtonWidth -- 16 px, which is
	// no whole number of columns at either cell size -- and those two are
	// exempt from BOTH GridGuard and GridSnap, a QToolButton child of a
	// QTabBar being on is_exempt's list. So they were the one class of
	// off-grid widget nothing reports and nothing repairs, and they are
	// clickable. Measured: an overflowing bar carried two of them, both off
	// the grid on both axes.
	//
	// Refusing them costs the mouse a way to page the bar and leaves
	// elision, which is what a terminal tab bar does anyway; the keyboard
	// reaches every tab regardless. Two cells of arrow that cannot be
	// addressed in cells are worth less than that.
	case SH_TabBar_PreferNoArrows:                         return 1;
	// QMenu leaves a section's name out of the menu's width for a style that
	// answers no, which the one wrapped here may.
	case SH_Menu_SupportsSections:                         return 1;
	// A click on a slider goes to the cell clicked. QCommonStyle gives the
	// absolute set to the MIDDLE button and paging to the left one, which on
	// a terminal is close to unusable: the middle button is usually spent on
	// paste, so the cells this style went to the trouble of making
	// addressable -- SC_SliderHandle is exactly the cell the handle is drawn
	// in -- were reachable only by dragging.
	//
	// Settled by the copyright holder 2026-09-05; section 0b carried it as
	// an open question. A cell is a coarse target and a terminal slider has
	// few of them, so "go where I pointed" is the behaviour a reader
	// expects from a picture made of cells, and paging by a fraction of a
	// six-cell range is not.
	case SH_Slider_AbsoluteSetButtons:                     return Qt::LeftButton;
	case SH_Slider_PageSetButtons:                         return Qt::MiddleButton;
	case SH_LineEdit_PasswordCharacter:
		// Same shape: U+25CF under offscreen, U+2022 under gtk3, so what a
		// password field showed depended on the desktop. Both are one cell
		// wide, so this is about determinism rather than about which glyph is
		// better -- and a snapshot suite whose output a desktop can change is
		// not a snapshot suite.
		return 0x25CF;
	default:
		break;
	}
	return QProxyStyle::styleHint(hint, opt, w, ret);
}

// ------------------------------------------------------------- icon glyphs
// design.md section 8.6. A flat map rather than anything cleverer: the
// population is an application's own icon names, and it is read once per
// icon drawn.
static QHash<QString, QString> &glyph_registry() {
	static QHash<QString, QString> map;
	return map;
}

void set_icon_glyph(const QString &icon_name, const QString &glyph) {
	if (icon_name.isEmpty()) return;             // nothing to key on
	glyph_registry().insert(icon_name, glyph);
	request_frames();
}

QString icon_glyph(const QString &icon_name) {
	return glyph_registry().value(icon_name);
}

void clear_icon_glyphs() { glyph_registry().clear(); }

QString glyph_for(const QWidget *w, const QIcon &icon) {
	return glyph_for(w, icon.isNull() ? QString() : icon.name());
}

QString glyph_for(const QWidget *w, const QString &icon_name) {
	// The property first. It is per-instance, so it answers the case a name
	// cannot: two widgets sharing one standard icon for different meanings.
	if (w) {
		const QVariant v = w->property("qtty.glyph");
		if (v.isValid()) {
			const QString g = v.toString();
			if (!g.isEmpty()) return g;
		}
		// ...and the action behind it, which is the object an application
		// actually holds. A toolbar's QToolButton is built by Qt from a
		// QAction the application created, so requiring the property on the
		// button would mean requiring it on a widget the application never
		// sees. Measured: this is the route that works, because QIcon::name()
		// is empty unless an icon THEME resolved the icon, and qtty pins the
		// platform theme off.
		if (auto *tb = qobject_cast<const QToolButton *>(w)) {
			if (QAction *a = tb->defaultAction()) {
				const QVariant av = a->property("qtty.glyph");
				if (av.isValid()) {
					const QString g = av.toString();
					if (!g.isEmpty()) return g;
				}
			}
		}
	}
	// A themed icon has a name and one built from a pixmap does not, so an
	// unnamed icon finds nothing -- which is the honest answer rather than a
	// wrong glyph.
	return icon_glyph(icon_name);
}

// --------------------------------------------------------- adaptation (7 T2)
static const char *const k_priority = "qtty.priority";

void set_priority(QWidget *w, Priority p) {
	if (!w) return;
	// Cleared rather than set to Required, so that a widget carrying no hint
	// and a widget explicitly told it is required are the same object. An
	// application that sets the property back is not left with a stale one.
	if (p == Priority::Required) w->setProperty(k_priority, QVariant());
	else                         w->setProperty(k_priority, int(p));
}

Priority priority_of(const QWidget *w) {
	if (!w) return Priority::Required;
	const QVariant v = w->property(k_priority);
	if (!v.isValid()) return Priority::Required;
	// An out-of-range value is Required, which is the safe direction: a typo
	// in a .ui file must not make a widget disappear.
	return v.toInt() == int(Priority::Optional) ? Priority::Optional
	                                            : Priority::Required;
}

// ------------------------------------------------------------------ GridSnap
// GridGuard's other half (section 7.8). See grid.h for why the policy is
// round-to-nearest and nothing else.
static GridSnap *s_snap = nullptr;
static int s_snapped = 0;
static int s_repolished = 0;
static QObject *s_snapping = nullptr;

QRect GridSnap::snap(const QRect &px) {
	const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
	const int l = qRound(double(px.left()) / cw) * cw;
	const int t = qRound(double(px.top()) / ch) * ch;
	const int r = qRound(double(px.right() + 1) / cw) * cw;
	const int b = qRound(double(px.bottom() + 1) / ch) * ch;
	// qMax(0, ...) rather than qMax(cw, ...): a widget under half a cell wide
	// rounds away to nothing, and growing it to a whole cell is the case
	// measured overlapping its neighbour.
	return QRect(l, t, qMax(0, r - l), qMax(0, b - t));
}

int GridSnap::snapped() { return s_snapped; }
int GridSnap::frames_repolished() { return s_repolished; }
void GridSnap::reset() { s_snapped = 0; s_repolished = 0; }
bool GridSnap::installed() { return s_snap != nullptr; }

// design.md section 7's third Tier-2 hint: "qtty.cells" says how many cells a
// widget needs, in the application's own words, without branching on target.
// A no-op in a GUI build, where nothing reads the property.
//
// Applied as a MINIMUM rather than a fixed size, which is the non-destructive
// reading of "this field needs twenty columns": fewer makes it useless and
// more is fine, so it composes with stretch instead of fighting it, and it
// feeds the small-terminal policy -- a layout that cannot honour its minimums
// is exactly what makes section 7.8 drop and scroll.
//
// Read HERE rather than in the style, and that is a divergence from design.md
// section 5.1, which says the style reads it because "the style receives the
// QWidget*". It does -- but only for the widgets Qt asks it about, and
// QStyle::ContentsType has **no entry for a label, a text edit, a view, or an
// application's own QWidget subclass**. Twenty-four values and not one of
// them is the case the document's own example uses. A style-side reader would
// silently do nothing for most of the tree, which is worse than not having
// the property. section 8.8 records it.
// A FRAME THINNER THAN A CELL IS A FRAME THAT GETS ERASED, so raise it to a
// cell. Settled by the copyright holder 2026-11-02, answering the question
// 8.645 parked.
//
// `QFrame::frameWidth()` asks the style only for `StyledPanel`, where
// `PM_DefaultFrameWidth` is a whole cell. For Box, Panel and WinPanel it is
// `lineWidth + midLineWidth` -- Qt's own number, 2 px measured -- while this
// style draws a border one CELL wide. The border and the contents then share
// cell 0, and for a QAbstractScrollArea the contents win: the viewport's
// background is a surface role the default theme leaves at Color::Default,
// which erases, and it erases the border drawn before it.
//
// Measured: `setFrameShape(QFrame::Box)` on a QPlainTextEdit, a QTextEdit or
// a QListWidget drew NO side of its four. The experiment that named the cause
// rather than guessing it -- with a theme that names its surfaces, or with
// the viewport's `autoFillBackground` off, the same frame came out at 46
// inked edge cells instead of 3, both arms agreeing.
//
// Raising `lineWidth` to a cell is all it takes, and the reason it is this
// small is that the arithmetic downstream is already right: at a frame width
// of `cw` a Box frame is indistinguishable from a StyledPanel to
// `sub_element_rect()`'s vertical fix-up, whose gate is that the inset EQUALS
// `PM_DefaultFrameWidth`. So the horizontal inset becomes a cell here and the
// vertical one is corrected there, by code that has been doing it for
// StyledPanel all along.
//
// TERMINAL BUILD ONLY, WITH NO CONDITIONAL, because `GridSnap` is installed
// by `setup()` and nothing else installs it. A desktop build never reaches
// this function, so a widget's `lineWidth` is untouched there -- which is
// what keeps G2's promise that qtty is inert when not active.
//
// HLine and VLine are left alone deliberately: their frame width is the
// rule's own thickness rather than an inset, so raising it would turn a
// one-pixel rule into a ten-pixel bar. StyledPanel is left alone because the
// style already answers for it.
static void raise_frame_line(QWidget *w) {
	// A QAbstractScrollArea AND NOTHING ELSE, which is narrower than the
	// first version and is where the fault actually is. The eraser is the
	// VIEWPORT: a widget with no viewport never had its border overwritten,
	// and raising its line makes it worse rather than better. Measured, a
	// plain QFrame with a Box frame drew one clean box before and a DOUBLED
	// one after -- Qt draws Box as two lines, and once they are a cell apart
	// they land in different cells. So the widening is applied exactly where
	// the erase happens and nowhere else.
	auto *f = qobject_cast<QAbstractScrollArea *>(w);
	if (!f) return;
	switch (f->frameShape()) {
	case QFrame::Box:
	case QFrame::Panel:
	case QFrame::WinPanel:
		break;
	default:
		return;
	}
	// ONLY A LINE THE APPLICATION HAS NOT CHOSEN. Qt's default is 1; anything
	// else was set deliberately, and widening somebody's explicit 3 to a cell
	// is overriding a decision rather than accommodating a grid.
	//
	// It also makes a second pass a no-op by construction rather than by
	// arithmetic, which is worth having since Polish is not the only event
	// that reaches here. **That second reason is NOT why this line was
	// added, and the record of it was wrong for a while**: a check appeared
	// to show a widget reaching lineWidth 8464 under a deliberately widened
	// version of this function, and the figure was a use-after-free in the
	// check -- it read the widget after the window owning it had been
	// destroyed. The guard is right for the first reason; the second is a
	// bonus, not a measurement.
	if (f->lineWidth() != 1) return;
	const int cw = GridMetrics::cw();
	if (f->frameWidth() >= cw) return;         // already a cell or wider
	// RAISED BY ASKING QT, NOT BY ARITHMETIC OF MINE, and the first version
	// did the arithmetic and was wrong. It set `lineWidth` to a cell on the
	// belief that `frameWidth()` is `lineWidth + midLineWidth`; for Box it is
	// `2 * lineWidth + midLineWidth`, because a Box is two lines with the mid
	// line between them. Measured: `lineWidth 10, frameWidth 20` -- the
	// contents inset by TWO cells and the frame drawn as two boxes a cell
	// apart, a doubled rule down each side.
	//
	// So step the line up and let `frameWidth()` say when a cell has been
	// reached. The formula is Qt's, it differs per shape, and it is not worth
	// remembering when the object will answer. Bounded by the cell: each step
	// adds at least one pixel, so a cell cannot take more than `cw` of them.
	for (int line = f->lineWidth() + 1; line <= cw; ++line) {
		f->setLineWidth(line);
		if (f->frameWidth() >= cw) return;
	}
}

// A SECTION SIZE THE APPLICATION CHOSE IN PIXELS, ROUNDED UP TO WHOLE CELLS.
// The same accommodation as raise_frame_line() above and found by the lens it
// handed over: a widget on GridGuard's exemption list, positioned by a
// measurement the application can override.
//
// QHeaderView is exempt -- its geometry is not snapped -- and
// `setDefaultSectionSize()` is the application's to call. The style's own
// PM_HeaderDefaultSectionSize is already a whole number of cells, so a header
// nobody has touched is untouched here; what this catches is an explicit
// pixel width that is not a multiple of one.
//
// Measured on a three-column QTableWidget: at `setDefaultSectionSize(35)`,
// three and a half cells, ALL THREE columns came out off the grid and the
// table's separators broke up -- cells elided to "r..." with a rule after
// some columns and not others, where the default's are clean. A size of 7 px
// is already caught, by the minimum-section clamp; a fractional one is not,
// because it is above the minimum and nothing rounded it.
//
// ROUNDED UP, not to the nearest, for the reason Qtty::cells() rounds up: a
// column given less than it asked for clips its content, and a column given
// more leaves a margin. The same direction the rest of this library takes.
//
// Only the DEFAULT size. A header whose sections were set one at a time with
// `resizeSection()`, or that is on ResizeToContents, is not covered -- those
// change after Polish and on every content change, which is a different
// mechanism and a bigger one. Said here so the gap is known rather than
// assumed closed.
static void snap_sections(QWidget *w) {
	auto *h = qobject_cast<QHeaderView *>(w);
	if (!h) return;
	const int unit = h->orientation() == Qt::Horizontal
	               ? GridMetrics::cw() : GridMetrics::ch();
	if (unit <= 0) return;
	const int size = h->defaultSectionSize();
	if (size <= 0 || size % unit == 0) return;
	h->setDefaultSectionSize(((size + unit - 1) / unit) * unit);
}

// A LAYOUT'S MARGINS AND SPACING IN WHOLE CELLS, where a program has set its
// own. The style's are; six pixels between rows and nine around them, which is
// what designer writes into every form, are not, and each edge is then rounded
// by itself: the layout is given a row less than it asked for, squeezes its
// widgets, and those under half a row are rounded to nothing. Scribus's New
// Document had no Size, no Default Unit and no Number of Pages.
//
// Less than a row is none, as the style's own vertical ones are: a row is a
// good deal more than six pixels. A column is not, and is rounded.
static void cells_of_layout(QLayout *l) {
	const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
	const auto across = [cw](int px) { return px < 0 ? px : qRound(double(px) / cw) * cw; };
	const auto down = [ch](int px) {
		return px < 0 ? px : px < ch ? 0 : qRound(double(px) / ch) * ch;
	};
	auto *const box = qobject_cast<QBoxLayout *>(l);
	auto *const grid = qobject_cast<QGridLayout *>(l);
	auto *const form = qobject_cast<QFormLayout *>(l);
	if (!box && !grid && !form) return;
	const QMargins had = l->contentsMargins();
	const QMargins want(across(had.left()), down(had.top()),
	                    across(had.right()), down(had.bottom()));
	if (had != want) {
		qCDebug(lc_grid, "a layout's margins %d,%d,%d,%d px are %d,%d,%d,%d on"
		        " whole cells", had.left(), had.top(), had.right(), had.bottom(),
		        want.left(), want.top(), want.right(), want.bottom());
		l->setContentsMargins(want);
	}
	if (box) {
		const bool flat = box->direction() == QBoxLayout::LeftToRight
		               || box->direction() == QBoxLayout::RightToLeft;
		const int gap = flat ? across(box->spacing()) : down(box->spacing());
		if (box->spacing() != gap) box->setSpacing(gap);
	} else {
		const int h = grid ? grid->horizontalSpacing() : form->horizontalSpacing();
		const int v = grid ? grid->verticalSpacing() : form->verticalSpacing();
		if (h != across(h))
			grid ? grid->setHorizontalSpacing(across(h))
			     : form->setHorizontalSpacing(across(h));
		if (v != down(v))
			grid ? grid->setVerticalSpacing(down(v))
			     : form->setVerticalSpacing(down(v));
	}
	for (int i = 0; i < l->count(); ++i)
		if (QLayout *inner = l->itemAt(i)->layout()) cells_of_layout(inner);
}

static void apply_cells(QWidget *w) {
	const QVariant v = w->property("qtty.cells");
	if (!v.isValid()) return;
	const QSize c = v.toSize();
	// A typo must not be HALF obeyed, which is what this is for and what the
	// check had to be rewritten twice to see. Qt clamps a negative minimum to
	// zero by itself, so refusing -1 alone buys nothing; what this refuses is
	// the rest of a size that carries one, so a widget cannot end up two
	// cells tall because its width was misspelt. Same direction priority_of()
	// takes for an out-of-range value.
	if (c.width() <= 0 || c.height() <= 0) return;
	// Width is a floor and height is exact, which is not an arbitrary
	// asymmetry -- it is the rule sizeFromContents() already states for every
	// control it sizes: "a single-line control is one cell tall by
	// construction. The width still snaps up, because a width is a count of
	// characters and rounding one down truncates text."
	//
	// Measured, and the case that forced it is the one design.md's own example
	// uses. A QLineEdit asked for 20x1 got 38x1 -- its vertical policy is
	// Fixed, so the height held on its own. A QLabel asked for the same got
	// 38x**11**: policy Preferred, so the layout stretched a one-row
	// annotation over eleven rows and floated the text in the middle of an
	// empty box. The minimum was honoured and the shape was not.
	w->setMinimumSize(c.width() * GridMetrics::cw(), c.height() * GridMetrics::ch());
	w->setMaximumHeight(c.height() * GridMetrics::ch());
}

// A FRAME'S CACHED INSETS, RE-ASKED AT THE MOMENT THEY BECOME WRONG. 8.749
// found the defect and 8.771 measured this remedy.
// `QFramePrivate::updateStyledFrameWidths()` turns `SE_ShapedFrameContents`
// into four cached widths, and Qt calls it from a style change, a parent
// change, `Polish` and the frame setters -- never from a resize. So a frame
// shown or resized under three rows falls past both of this style's branches
// onto the base style's `PM_DefaultFrameWidth`, ten pixels, and keeps it for
// life: the viewport sits ten pixels down a nineteen-pixel row, permanently
// and silently, however large the frame later becomes.
//
// THE OBVIOUS FIX WAS TRIED FIRST AND COSTS A MEASURED CASE. Answering the
// unlaid-out query with constant insets, the way the group box's arm does,
// shrinks the combo popup -- which SIZES itself from that same rectangle
// while unlaid-out: 76 px became 86 with a remainder of 10. The unlaid-out
// query has a sizing consumer as well as a caching one, and one rectangle
// cannot serve both. This leaves every style answer exactly as it was and
// re-asks the question instead.
//
// It cannot fire twice for one frame: recomputing makes the top inset a
// whole row, which the first test then rejects. Loop-free by construction
// rather than by a flag -- and measured rather than argued: a trace build
// sent 19 of these over the suite's entire run, and the suite asserts the
// once-per-frame property as a count, since the margins look right whether
// this fires once or on every resize for ever.
static void repolish_frame_insets(QWidget *w) {
	auto *f = qobject_cast<QFrame *>(w);
	if (!f) return;
	// A POPUP IS THE SIZING CONSUMER, AND THAT IS MEASURED. 8.749's second
	// option was to tell the caching consumer from the sizing one and
	// recorded that no way had been found; this is the way. A combo box's
	// popup container IS a QFrame, and it sizes itself from the frame rect
	// while unlaid-out, so re-asking the style mid-flight moved its items --
	// two checks went red, `an open drop-down draws the items below the
	// first` and the three-layer modal case.
	//
	// IT IS THE POPUP FAMILY AND NOT EVERY WINDOW, which the first version
	// of this line got wrong in the safe direction. An ordinary top-level
	// frame is the CACHING consumer like any child -- and it is reachable,
	// which is what decided it: in a terminal under three rows tall every
	// top-level is born under three rows, so growing the terminal would have
	// left every one of them holding a ten-pixel inset for life. 8.778.
	if (f->isWindow() && f->windowType() != Qt::Window) return;
	const int ch = GridMetrics::ch(), cw = GridMetrics::cw();
	if (ch <= 0 || cw <= 0) return;
	// THE FALL-THROUGH'S SIGNATURE, not merely "off the grid", and the
	// difference is what makes this fire once rather than on every resize.
	// `subElementRect()` corrects a frame only where the base style insets
	// by `PM_DefaultFrameWidth` on BOTH the top and the bottom -- so a shape
	// it does not touch keeps whatever the base style gave it, which for an
	// HLine is one pixel. A test of `inset % ch` would therefore re-ask for
	// such a frame on every resize for ever, since its answer never becomes
	// a whole row: a trace build showed exactly that, `QFrame h=95 top=1`,
	// twice.
	//
	// Matching the signature is narrower and self-limiting. The corrected
	// inset is one ROW, which is not `fw`, so the test fails the second time
	// round -- and the first clause also means this is inert under a style
	// that is not this one, `PM_DefaultFrameWidth` being a whole cell here
	// against Fusion's single pixel.
	const int fw = f->style()->pixelMetric(QStyle::PM_DefaultFrameWidth,
	                                       nullptr, f);
	if (fw != cw || cw % ch == 0) return;
	const QMargins m = f->contentsMargins();
	if (m.top() != fw || m.bottom() != fw) return;
	// Under three rows the fall-through IS the current answer, so re-asking
	// would cache the same number again.
	if (f->height() < 3 * ch) return;
	++s_repolished;
	QEvent ev(QEvent::StyleChange);
	QCoreApplication::sendEvent(f, &ev);
}

bool GridSnap::eventFilter(QObject *obj, QEvent *event) {
	if (s_snapping == obj) return false;         // our own setGeometry coming back
	// Polish catches a property set at construction, the property change
	// catches one set later, and between them there is no moment where an
	// application has asked and been ignored.
	if (event->type() == QEvent::Polish
	    || event->type() == QEvent::DynamicPropertyChange) {
		if (QWidget *pw = qobject_cast<QWidget *>(obj)) {
			apply_cells(pw);
			raise_frame_line(pw);
			if (pw->layout()) cells_of_layout(pw->layout());
		}
		return false;
	}
	// A layout given to a window already polished, or changed in it.
	if (event->type() == QEvent::LayoutRequest) {
		const auto *pw = qobject_cast<QWidget *>(obj);
		if (pw && pw->layout()) cells_of_layout(pw->layout());
		return false;
	}
	// SECTIONS ARE SNAPPED ON SHOW, NOT ON POLISH, and the difference is
	// measured rather than chosen. A view's header is constructed with the
	// view, so it is POLISHED before the application has had a chance to call
	// setDefaultSectionSize() -- the probe set 35 px between construction and
	// show(), and a Polish-time snap left all three columns off the grid.
	// Show fires after the application has finished configuring, which is
	// where this has to read the size.
	if (event->type() == QEvent::Show) {
		if (QWidget *pw = qobject_cast<QWidget *>(obj)) snap_sections(pw);
		return false;
	}
	if (event->type() != QEvent::Resize && event->type() != QEvent::Move)
		return false;
	QWidget *w = qobject_cast<QWidget *>(obj);
	// Before the exemptions below, and on a resize only: what follows
	// rewrites a GEOMETRY, which is not this one's business -- it only asks
	// the style again. The window case IS excluded, inside the helper and
	// for a measured reason.
	if (w && event->type() == QEvent::Resize) repolish_frame_insets(w);
	// A top-level is left alone for the reason GridGuard does not check its
	// position: there is no window manager, and Compositor::compose() places
	// and snaps every top-level itself (section 8.1). Snapping one here would
	// fight that, and the terminal decides a window's size in any case.
	if (!w || w->isWindow() || !w->parentWidget()
	    || (!of_a_main_window(w) && GridGuard::is_exempt(w)))
		return false;

	QRect want = snap(w->geometry());
	// WHAT IS IN AN MDI WINDOW HAS THE CELLS ITS BORDER LEAVES. One width is
	// the border's on all four sides, and half a row rounds to none.
	if (const auto *sub = qobject_cast<const QMdiSubWindow *>(w->parentWidget());
	    sub && sub->widget() == w) {
		const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
		const QRect g = w->geometry();
		want.setLeft(qCeil(double(g.left()) / cw) * cw);
		want.setWidth(qMax(0, qFloor(double(g.right() + 1) / cw) * cw - want.left()));
		want.setHeight(qMax(0, qFloor(double(g.bottom() + 1) / ch) * ch - want.top()));
	}
	// A SEPARATOR HAS THE ROW IT IS IN. Three pixels tall, it rounded to
	// nothing at sixteen positions of nineteen and to a whole row at the other
	// three, so the lines a form is divided by were mostly not there. Where
	// the row is another's as well the line is not drawn (ruled()), so it
	// costs nobody a row; and it takes no press meant for them.
	if (const auto *line = qobject_cast<const QFrame *>(w)) {
		const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
		const QPoint at = w->geometry().center();
		const bool across = line->frameShape() == QFrame::HLine;
		const bool down = line->frameShape() == QFrame::VLine;
		if (across && w->height() <= ch) {
			want.setTop(qFloor(double(at.y()) / ch) * ch);
			want.setHeight(ch);
		} else if (down && w->width() <= cw) {
			want.setLeft(qFloor(double(at.x()) / cw) * cw);
			want.setWidth(cw);
		}
		if (across || down) w->setAttribute(Qt::WA_TransparentForMouseEvents);
	}
	if (want == w->geometry()) return false;

	// That one widget and not all: what is in it is laid out by this call, and
	// has its own place to be put right.
	QObject *const outer = std::exchange(s_snapping, w);
	w->setGeometry(want);
	s_snapping = outer;
	++s_snapped;
	return false;                                // never consume
}

void GridSnap::install(QCoreApplication &app) {
	if (s_snap) return;
	s_snap = new GridSnap;
	s_snap->setParent(&app);
	app.installEventFilter(s_snap);
}

void GridSnap::remove() {
	if (!s_snap) return;
	if (QCoreApplication *app = qApp) app->removeEventFilter(s_snap);
	delete s_snap;
	s_snap = nullptr;
}

} // namespace Qtty
