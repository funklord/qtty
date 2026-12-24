// src/cell_geometry.h -- the Channel A coordinate rules, in one place.
//
// INTERNAL. Not shipped in include/qtty/, because nothing outside the library
// needs it and a header that leaves the tree is a promise about its contents.
//
// These three were file-static in grid_style.cpp and were copied into
// cell_item_delegate.cpp when that arrived, which is the parallel-copy hazard
// code-style.md names -- and the worst instance of it, because two of them
// encode measurements rather than preferences. cell_target() is finding F1:
// during a paintEvent the painter's DEVICE is the QWidget, so the cell target
// is found through the paint ENGINE, and getting it wrong fails silently by
// never entering Channel A at all. cells_of() is finding F2: neither
// transform() nor combinedTransform() carries the offset QWidget::render()
// applies, so the position comes from the widget.
//
// A second copy of a rule that was arrived at by measurement is the kind that
// drifts: somebody corrects one, the other keeps the old answer, and the
// symptom is Channel A quietly not firing in half the tree.
#pragma once
#include <QFont>
#include <QHeaderView>
#include <QPainter>
#include <QRect>
#include <QString>
#include <QStyleOption>
#include <QTableView>
#include <QWidget>
#include <QAbstractItemView>
#include <QAbstractScrollArea>
#include <QScrollBar>
#include <QGuiApplication>
#include <QPalette>
#include "qt_compat.h"
#include "qtty/cell.h"
#include "qtty/grid.h"
#include "qtty/paint.h"
#include "qtty/theme.h"

namespace Qtty {

// Which palette role explains a colour, or NoRole.
//
// This is the kernel of the rule cell_paint.cpp settled and wrote down: the
// application palette is consulted for one thing only -- which ROLE produced
// this colour -- and what that role looks like on a terminal is theme()'s to
// say. A colour no role explains is one the application chose itself, and it
// passes through as true colour.
//
// It lives here because three places need the same answer and two of them had
// no answer at all. CellPaintEngine had it, so a QLabel given a red palette
// came out red; CellItemDelegate and GridStyle's own CE_ItemViewItem wrote
// Color() unconditionally, so the same red on a model's Qt::ForegroundRole
// came out as nothing. Measured, in one program: three answers to one
// question, and only one of them was the rule.
//
// The colour GROUP matters as well as the role, and this asked only the
// palette's current one -- Active, for the application palette. Qt paints a
// disabled widget in the Disabled group's colour, which therefore matched no
// role and fell through as a colour the application chose. Measured on a form
// of thirteen widgets, every one of them disabled in turn: GridStyle said
// "disabled" with Attr::Dim and left the colour alone, while everything
// drawn through QPainter -- a QLabel's text, a field's contents, a check
// box's own label, an item view's rows -- came out as a hard 24-bit #bebebe.
// One state, two answers.
//
// The Channel B answer is the worse of the two on a terminal. #bebebe is
// Fusion's grey for a light desktop: on a light terminal it is nearly
// invisible, on a dark one it is BRIGHTER than ordinary text, so "disabled"
// read as "emphasised". It also spends a true-colour sequence on a terminal
// that may have sixteen colours, which is the thing section 6's rule exists
// to avoid -- and it did so for a colour that has a perfectly good role.
//
// Active is searched first, so a palette whose two groups share a colour
// reads as enabled. That is the safe direction: a missing Dim understates,
// a spurious one greys out a control the user can actually use.
//
// INACTIVE IS SEARCHED TOO, and was not. Qt paints every widget here from the
// palette's Inactive group, permanently: QWidgetPrivate::colorGroup() answers
// Active only for a widget that is hidden or in an active window, and no
// window activates under this platform (F4). Measured with a probe -- a shown
// QLineEdit's palette().currentColorGroup() is Inactive, and
// QStyleOption::initFrom() sets no State_Active.
//
// Nothing was losing anything on this machine, and nothing would have noticed
// either: Active and Inactive are IDENTICAL for every role these lookups ask
// about, so the omission was invisible by construction.
//
// That sentence used to say "all eleven", counted when the ink list held
// four. 8.248 took it to nine and the sentence did not move -- a count
// about the tree's own shape, rotting on a commit that touched the thing
// counted. It carries no number now: 8.251 measured all 21 paintable
// roles byte-identical between the two groups, which is wider than these
// lists and stays true however they grow. Under a theme that greys its inactive colours, every
// Channel B colour would have matched no role and gone out as a hard 24-bit
// sequence -- the #bebebe incident above, by a third route, and on a terminal
// that may have sixteen colours.
//
// Before Disabled rather than after, and that is a choice. A theme whose
// Inactive and Disabled colours coincide makes the colour genuinely ambiguous:
// colour is the only signal Channel B carries, so no order is right for both
// cases. Enabled-first keeps this file's own stated preference -- a missing
// Dim understates, a spurious one greys out a control the user can use.
// Takes a QVector rather than an initializer_list so the three named lists
// below can be passed straight in, and so a test can ask with the very same
// list the lookup uses instead of a copy of it.
inline QPalette::ColorRole role_of(QRgb c,
                                   const QVector<QPalette::ColorRole> &roles,
                                   bool *disabled = nullptr) {
	const QPalette &pal = QGuiApplication::palette();
	if (disabled) *disabled = false;
	for (QPalette::ColorRole r : roles)
		if (pal.color(QPalette::Active, r).rgba() == c) return r;
	for (QPalette::ColorRole r : roles)
		if (pal.color(QPalette::Inactive, r).rgba() == c) return r;
	for (QPalette::ColorRole r : roles)
		if (pal.color(QPalette::Disabled, r).rgba() == c) {
			if (disabled) *disabled = true;
			return r;
		}
	return QPalette::NoRole;
}

// A text colour and the emphasis that belongs with it, by that rule. The
// emphasis is the half that had nowhere to go: the role's own colour is what
// the theme says text looks like, and "disabled" is Attr::Dim on top of it,
// which is exactly what GridStyle's with_state() has always written.
//
// THE LIST IS THE AUTHORED TABLE'S FOREGROUND HALF, and it was four of nine.
// ansi16_for_role() sorts every role it spells into foregrounds, backgrounds
// and bevel roles, and each of those three sections is a list: the surfaces
// are bg_for()'s and brush_cell()'s, the bevels are line_for()'s, and this
// is the foregrounds. The surface half named all six of its roles. This one
// named four, so BrightText, PlaceholderText, Link, LinkVisited and Accent
// each carried a hand-authored index, a paragraph saying why it was that
// index, and no route to a cell -- and a colour no role explains is carried
// out as the application's own 24 bits and nearest-matched at Ansi16, which
// is the outcome the table exists to prevent. Measured on a QLabel carrying
// <a href>: the cell held 0x0000ff with authored_ansi16() == -1. 8.248.
//
// THE EXISTING FOUR STAY AHEAD OF THE NEW FIVE, so that nothing which
// resolved before resolves differently now. That is not decoration: the
// order decides a collision, and there are two here.
//
// BrightText and HighlightedText are BOTH 0xffffffff under Fusion, so on
// this palette HighlightedText wins and BrightText is reachable only under
// a palette that separates them -- which is what its check installs, and
// both author 15, so nothing is lost meanwhile.
//
// TOOLTIPTEXT IS THE ONE FOREGROUND LEFT OUT, and by measurement rather
// than oversight. Fusion spells it 0xff000000, the same black as WindowText,
// Text and ButtonText, and role_of() keys on the colour -- so wherever it
// sat it would be shadowed by them or shadow them, and the second is the
// expensive direction: every body glyph in the program would take the
// tooltip's authored 0, black ink on a terminal whose ground is black.
// Tool tips pop since 8.857, and their text is dark on their ground all the
// same: settle_inks() sees to ink on any coloured one.
//
// ACCENT IS HERE AND IN NEITHER SURFACE LIST. The table authors 12 for it,
// an ink index chosen so an accented widget inside a selection stays
// visible, and 12 as a GROUND would be a bright blue surface nobody asked
// for. And measured here, QPalette::Accent and QPalette::Highlight are one
// colour under Fusion, so an Accent entry in a surface list could never win
// against the Highlight entry already ahead of it -- a line that cannot
// execute. In this list there is no Highlight to shadow it.
// THE THREE LISTS, named once each, because a test has to ask the same
// question the lookup asks and a hand-copied list is how the two drift.
//
// This is not hypothetical and it had already happened. The Inactive-group
// check in `suite_cells` re-typed the ink list to assert its own partition
// -- that the fixture's colour belongs to no Active or Disabled role, or
// the lookup would find it without reading Inactive and the check would
// prove nothing. When 8.248 added five authored roles to the ink list, the
// check's copy stayed at eleven, so the partition covered eleven of the
// sixteen roles the lookup actually asks about. A partition assertion over
// a short population is the one kind of check that fails silently: it goes
// on passing and stops covering.
//
// The comment a few paragraphs above counted the same list in prose and
// rotted the same way, on the same commit, in the same file.
inline QVector<QPalette::ColorRole> ink_roles() {
	return {QPalette::WindowText, QPalette::Text, QPalette::ButtonText,
	        QPalette::HighlightedText, QPalette::BrightText,
	        QPalette::PlaceholderText, QPalette::Link,
	        QPalette::LinkVisited,
#if QTTY_HAS_PALETTE_ACCENT
	        QPalette::Accent,
#endif
	       };
}

inline QVector<QPalette::ColorRole> furniture_roles() {
	return {QPalette::Dark, QPalette::Light, QPalette::Mid,
	        QPalette::Midlight, QPalette::Shadow, QPalette::Window,
	        QPalette::Button, QPalette::WindowText, QPalette::Text,
	        QPalette::ButtonText};
}

inline QVector<QPalette::ColorRole> ground_roles() {
	return {QPalette::Window, QPalette::Base, QPalette::Button,
	        QPalette::AlternateBase, QPalette::Highlight,
	        QPalette::ToolTipBase};
}

struct TextStyle { Color color; Attrs attrs; };
inline TextStyle text_style_for(QRgb c) {
	bool disabled = false;
	const QPalette::ColorRole r = role_of(c, ink_roles(), &disabled);
	// Opaque only HERE, after the question has been asked. The alpha is
	// part of the colour's identity to role_of() -- Fusion spells
	// PlaceholderText 0x80000000, and with the byte gone the query is
	// opaque black, which IS WindowText's colour, so the role could not
	// have matched even once it was listed and the wrong one matched every
	// time. It goes before the value reaches a Color, because a terminal
	// has no alpha channel and the byte only makes two cells of one
	// visible colour compare unequal -- the same normalisation, and the
	// same reason, as brush_cell()'s.
	const Color literal = Color::rgb(qRgb(qRed(c), qGreen(c), qBlue(c)));
	if (r == QPalette::NoRole) return TextStyle{ literal, Attrs() };
	return TextStyle{ theme().foreground(r),
		              disabled ? Attrs(Attr::Dim) : Attrs() };
}
inline Color fg_for(QRgb c) { return text_style_for(c).color; }

// TEXT NOBODY COLOURED, ON A GROUND SOMEBODY DID. The terminal's own text
// colour was chosen for the terminal's own ground, and over an application's
// light grey row or a style sheet's green it is light on light: rows 1 and 10
// of Qt's spreadsheet example and the frozen column of its frozencolumn could
// not be read. Black or white, whichever is further from the ground. The
// desktop draws its own text colour there, which is the black one under the
// palette the ground was chosen on.
//
// AND THE OTHER WAY ROUND: a colour an application chose, on the ground it took
// for granted. Dark blue keywords and dark red numbers are chosen for white
// paper, and the paper is the terminal's here, mostly black: openscad's editor
// and one side of kdiff3 were blue on black. Such an ink goes towards white, or
// black on a light terminal, until it can be read, and keeps its hue. Only
// where the terminal has said what its ground is, and never on a ground the
// application chose as well, which is its own business.
Color seen_on_terminal(const Color &ink);
inline Color text_on(const Color &ink, const Color &ground) {
	if (ink.kind() == Color::Rgb && ground.kind() == Color::Default)
		return seen_on_terminal(ink);
	if (ink.kind() != Color::Default || ground.kind() != Color::Rgb) return ink;
	const QRgb v = ground.value();
	const int light = (qRed(v) * 299 + qGreen(v) * 587 + qBlue(v) * 114) / 1000;
	const Color text = light >= 128 ? Color::rgb(qRgb(0, 0, 0))
	                                : Color::rgb(qRgb(255, 255, 255));
	// Of sixteen colours the ground has the one its role was given, which is
	// the terminal's black for a program's white paper: the ink is chosen for
	// that one as well, or from_palette()'s theme was black on black there.
	const int index = ground.authored_ansi16();
	if (index < 0) return text;
	const bool pale = (0b1110'1100'1100'1100 >> index) & 1;
	return text.with_ansi16(pale ? 0 : index == 8 ? 15 : 7);
}

// A STROKE colour, which needed a rule of its own and did not have one --
// Channel B drew every rule and every diagonal in the terminal's default
// colour, so an application's red graph line and Qt's grey frame shading
// came out identically.
//
// The list is the FRAME roles, and that is the whole of the design.
// Measured over one suite run: 1586 of 1597 pens reaching the stroke path
// resolve to a hard 24-bit colour and 1569 of those to a single grey,
// because Qt shades a sunken border with pal.dark() and pal.light(). Passing
// those through as true colour is the #bebebe incident by a new route -- a
// literal Fusion grey, spent as a 24-bit sequence, on a terminal that may
// have sixteen colours, for a line that carries no information at all.
//
// So a stroke whose colour is a role the frame furniture uses draws in the
// terminal's own colour, exactly as it does today; and a stroke whose colour
// no role explains is the application saying something, and is carried. The
// text roles are in the list for the same reason: a border drawn in the text
// colour is furniture too.
inline Color line_for(QRgb c) {
	const QPalette::ColorRole r = role_of(c, furniture_roles());
	return r == QPalette::NoRole ? Color::rgb(c) : Color();
}

// A background colour, by the same rule. A surface role the theme leaves at
// Color::Default means "the terminal's own background", which is nothing to
// write rather than something to write in black -- so it comes back Default
// and the caller leaves the cell alone.
inline Color bg_for(QRgb c) {
	const QPalette::ColorRole r = role_of(c, ground_roles());
	if (r == QPalette::NoRole) return Color::rgb(c);
	const Color themed = theme().background(r);
	return themed;
}

// A disabled control is dim, and until this existed it was not anything.
// Qt reports the state in every option it hands the style, and GridStyle
// tested for it at no site at all -- so a button nobody can press looked
// exactly like one they can, a greyed menu item read as available, and the
// only way to find out was to click and have nothing happen. The same fault
// as the tristate checkbox, at every control rather than one.
//
// Dim rather than a colour: a terminal's dim is one SGR that composes with
// whatever the theme already chose, while a grey would have to be picked
// against a background this style does not know.
//
// It lives here rather than in grid_style.cpp, where it was file-static,
// because CellItemDelegate needs the same answer and getting a different one
// is visible: measured before the move, a disabled item view drew its padding
// dim -- the style's fill -- and then the delegate wrote the label over it
// with no attributes, so one row carried both answers at once.
inline Attrs with_state(const QStyleOption *opt, Attrs base = Attrs()) {
	if (opt && !(opt->state & QStyle::State_Enabled)) base |= Attr::Dim;
	return base;
}

// Whether this item is the one the keys would act on: the view owns the
// router's focus and the index is its current one. DECLARED here and defined
// in grid_style.cpp, which is the compromise the two costs settle on -- the
// definition needs QAbstractItemView, and this header is included by most of
// the tree, so moving the body would buy symmetry with a compile-time bill in
// every translation unit. The declaration is the half that matters: it is what
// stops the style's fill and the delegate's label growing two answers, which
// is exactly how with_state() came to draw one disabled row two ways at once
// -- and that copy was in these same two files.
bool item_view_current(const QStyleOptionViewItem *vi, const QWidget *w);
// The same mark for an item QItemDelegate painted, laid on when the window
// `root` has been drawn at `origin`.
void underline_current_item(QWidget &root, CellBuffer &buf, const QPoint &origin);

// An item's text as the rows it is drawn in: one for each line it has, and
// where `wrap` is set a line wider than `cells` goes on in the next. No more
// than `most` rows, the last holding all that is left, elided; 0 is no limit,
// for asking how many there are. Both painters of an item and both measurers
// ask here.
QStringList text_rows(const QString &text, int cells, int most, bool wrap,
                      Qt::TextElideMode mode = Qt::ElideRight);

// Whether a table adds its grid line's pixel to the rows it measures.
bool row_pays_for_grid(const QWidget *view);

// The first of `need` rows among `rows`, where the alignment puts them.
inline int aligned_row(int rows, int need, Qt::Alignment at) {
	const int spare = qMax(0, rows - need);
	return at & Qt::AlignBottom ? spare : at & Qt::AlignVCenter ? spare / 2 : 0;
}

// Whether a decoration sits BESIDE the text or ABOVE it. Three places ask:
// sizeFromContents, which keeps an item's extra rows for the second case,
// and the two writers that draw an item. The sizing half asked first and
// the drawing did not ask at all, so a decoration took COLUMNS whichever
// way round it was -- which on a four-cell icon-mode item took every one
// of them and left the caption nowhere, drawn as nothing.
//
// Left and Right are beside; Top and Bottom are the icon-mode shape, where
// the icon is the item and the text its caption.
inline bool decoration_beside(QStyleOptionViewItem::Position at) {
	return at == QStyleOptionViewItem::Left
	    || at == QStyleOptionViewItem::Right;
}

// Where a slider's handle sits, in cells along its length. TWO places need
// it -- subControlRect, which is the hit target, and drawComplexControl,
// which is the picture -- and they carried a copy each. The recurring fault
// in this style is a mirror applied to one of two co-located derivations, so
// this is one function rather than two copies that agree today.
//
// `upsideDown` is the option's own: QSlider sets it to !invertedAppearance()
// for a VERTICAL slider, so a vertical one is inverted by default and its
// minimum is at the bottom.
//
// The layout direction is deliberately NOT consulted, and that was worth
// measuring rather than assuming. QSlider normalises a mirrored horizontal
// slider into `upsideDown` and hands the style `direction` =
// Qt::LeftToRight, exactly so a style does not mirror a second time --
// measured, the option this drawing receives for a right-to-left slider at
// value 20 of 100 is `upsideDown=1 dir=LTR`, and the handle lands in cell 16
// of 20 as it should. A style that XORed the direction in here would double
// mirror any caller that set both, and the scroll bar's own XOR is NOT a
// precedent: QScrollBar leaves direction alone and needs it.
//
// To the NEAREST cell and from the end the control counts from, as
// QStyle::sliderPositionFromValue() has it, which undoes what a click did.
// Cut down and then mirrored, the handle of every vertical slider's lower
// half stood a cell below the one pressed. In 64 bits: a position in a film
// or a large file times the length is past 32.
inline int slider_cell(const QStyleOptionSlider *sl, int len) {
	const qint64 span = qint64(sl->maximum) - sl->minimum;
	const qint64 off = sl->upsideDown
	    ? qint64(sl->maximum) - sl->sliderPosition
	    : qint64(sl->sliderPosition) - sl->minimum;
	const qint64 pos = span > 0
	    ? (2 * off * (len - 1) + span) / (2 * span)
	    : sl->upsideDown ? len - 1 : 0;
	return int(qBound(qint64(0), pos, qint64(len - 1)));
}

// An element's position, measured from the LEADING edge rather than the left
// one. Left-to-right the leading edge is the left, right-to-left it is the
// right -- so an element `off` in and `w` wide sits at `left + off` one way
// and at `right + 1 - off - w` the other.
//
// Units are the caller's: cells in a drawing path, pixels in a rectangle
// answer, which passes multiples of the cell width. One formula either way,
// because the mirror is the thing four sites did not have. An item's row is
// laid out as indent, check box, decoration, text, from the leading edge, and
// it is derived in SE_ItemViewItemCheckIndicator, in SE_ItemViewItemText, in
// CE_ItemViewItem and in CellItemDelegate -- so writing the mirror out four
// times is four chances to get three of them. Measured twice in one day in
// this tree: a spin box's arrows kept the full height after its edit field
// was inset, and a combo's arrow did the same.
//
// Measured against plain Qt before being written, which is how two earlier
// claims in this family were found not to be gaps at all. Fusion's own
// SE_ItemViewItemText and SE_ItemViewItemCheckIndicator on a 180px item:
//
//     LTR  text  20..179   check    3..16
//     RTL  text   0..159   check  163..176
//
// an exact mirror, `rtl_left == W - 1 - ltr_right`. This style answered
// `text 50..179  check 10..39` in BOTH directions.
inline int leading_edge(int left, int right, int off, int w,
                        Qt::LayoutDirection dir) {
	return dir == Qt::RightToLeft ? right + 1 - off - w : left + off;
}

// Is GridStyle somewhere under this style? A style sheet's style cannot be
// looked into, being Qt's own, but hands a hint it does not know to the one it
// covers; this one nobody else answers so.
constexpr QStyle::StyleHint kGridStyleHint =
    QStyle::StyleHint(uint(QStyle::SH_CustomBase) + 0x7174);
constexpr int kGridStyleAnswer = 0x71747479;                  // "qtty"

// Where in its box an item's picture goes, in whole cells. The box is the size
// the view asked for, and an icon gives what it has: a wide photo's thumbnail
// is 128x24 of the 128x128 asked for. Drawn over the whole box it was pulled
// square (8.830, qtview's thumbnails); Qt draws it at its size, centred. The
// two writers of an item share this for the reason the separator below gives.
inline QRect decoration_rect(const QRect &box, const QPixmap &pixmap,
                             const QSize &asked) {
	const QSizeF has = QSizeF(pixmap.size()) / pixmap.devicePixelRatio();
	if (has.isEmpty() || asked.isEmpty()) return box;
	const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
	const int cols = box.width() / cw, rows = box.height() / ch;
	const int w = qBound(1, qRound(cols * has.width() / asked.width()), qMax(1, cols));
	const int h = qBound(1, qRound(rows * has.height() / asked.height()), qMax(1, rows));
	return QRect(box.left() + (cols - w) / 2 * cw, box.top() + (rows - h) / 2 * ch,
	             w * cw, h * ch);
}

// THE PICTURE AS IT CAN BE SEEN ON THE GROUND IT GOES ON. An icon is drawn for a
// light button or a light list, and a black arrow on nothing is nothing on a black
// terminal: it gets the button's colour behind it where it needs it. `under` is
// the cell it begins in, after its ground is drawn; none is the terminal's own.
QPixmap icon_on_ground(const QPixmap &pm, const QPalette &palette,
                       const Cell *under = nullptr);
inline QPixmap icon_on_ground(const QPixmap &pm, const QPalette &palette,
                              const CellBuffer &buf, int x, int y) {
	const bool there = x >= 0 && y >= 0 && x < buf.cols() && y < buf.rows();
	return icon_on_ground(pm, palette, there ? &buf.at(x, y) : nullptr);
}

// A TABLE'S COLUMN SEPARATOR, AND THE CELL IT COSTS. Shared because this
// tree has two writers of an item's layout -- GridStyle's CE_ItemViewItem
// and CellItemDelegate -- and the suite asserts they agree. The file that
// holds the second says why in as many words: "a second copy of a rule
// arrived at by measurement is the kind that drifts". So both call these.
//
// WHY A CELL AT ALL. QTableView::sizeHintForColumn() adds one PIXEL for its
// grid line when showGrid() is on, and on a cell grid that pixel becomes a
// whole cell: measured 2026-11-09, three ResizeToContents columns of "ab"
// came out 31 pixels each against a 10-pixel cell, and twelve
// one-character columns 21 each with positions drifting to 168 -- nine of
// twelve off the grid, one pixel at a time. GridStyle::polish() turns Qt's
// grid off and records that it did, the column is widened by a whole cell
// instead, and the separator is drawn into it. project.md 8.706.
//
// The property is on the VIEW. A header asks through its parent, the view
// being its parent widget.
//
// AND IT IS PER COLUMN, which is the whole of what the fourth attempt
// changed. The drift this exists to close comes from
// QTableView::sizeHintForColumn() adding a pixel for the grid line, so it
// reaches only columns whose width COMES from that hint -- ResizeToContents.
// A column the application sized itself has no drift to fix, and taking a
// cell from it would cost a label its space: project.md 8.709, which is a
// decision this tree had already taken and asserted in the check "a table's
// grid leaves its labels' own spaces alone". Narrowing to content-sized
// columns fixes the measured defect and leaves that decision intact, so the
// two are not in conflict and nothing has to be chosen between them.
inline int grid_sep_cells(const QWidget *view, int column) {
	// The property LAST: it is a search by name through every property of
	// the class, and this is asked for each cell of a table. Asked first, it
	// was a quarter of composing a window with a table in it (8.831), where
	// most columns are not sized to their contents and most views are not
	// tables.
	const auto *table = qobject_cast<const QTableView *>(view);
	if (!table || column < 0) return 0;
	if (table->horizontalHeader()->sectionResizeMode(column)
	    != QHeaderView::ResizeToContents)
		return 0;
	// Among the names this one table was given, which are few, and not by
	// property(), which first goes through all the class has. It is set to
	// nothing but true.
	static const QByteArray name = QByteArrayLiteral("_qtty_grid");
	return table->dynamicPropertyNames().contains(name) ? 1 : 0;
}

// The glyph, down the item's own rows at `at`, carrying `ink`.
//
// IT TAKES A COLOUR because set_glyph() leaves a cell's foreground alone,
// and the first version of this relied on that: the separator sat on
// whatever the fill had put there and the suite's contrast floor caught it
// as a pair of this library's own colours failing the minimum. The item's
// text colour contrasts with the item's background by construction, since
// the text is drawn in it.
inline void draw_grid_separator(CellBuffer &buf, int at, int top, int bottom,
                                Color ink) {
	for (int y = top; y <= bottom; ++y)
		if (buf.writable(at, y)) {
			buf.set_glyph(at, y, QStringLiteral("\u2502"));
			buf.at(at, y).fg = ink;
		}
}

// The emphasis a font carries, as cell attributes. A terminal has these four
// and no others, which is why this is a translation rather than a rendering:
// weight is bold or it is not, and a font's size, family and stretch have
// nowhere to go on a grid where every cell is the same size.
//
// Text drawn through QPainter already gets this -- CellPaintEngine reads the
// painter's font, which is why a bold QLabel comes out bold. Text written
// straight into the buffer does not, because nothing carries the font that
// far. That is the gap this closes for the one option that delivers a font as
// DATA rather than as a widget's own: QStyleOptionViewItem::font carries
// Qt::FontRole, and an item view is where a model says "this row differs".
inline Attrs attrs_for_font(const QFont &f) {
	Attrs a;
	if (f.bold())      a |= Attr::Bold;
	if (f.italic())    a |= Attr::Italic;
	if (f.underline()) a |= Attr::Underline;
	if (f.strikeOut()) a |= Attr::Strike;
	return a;
}

// What a label written STRAIGHT INTO THE BUFFER must carry: the state the
// option reports, and the emphasis of the font whoever owns the label was
// given.
//
// The font half exists because the two text paths do not agree on their own.
// Text drawn through QPainter arrives at CellPaintEngine, which reads the
// painter's font -- so a bold QLabel comes out bold, and a check box's label
// does too, because GridStyle does not override it and it falls through to
// the base style. Text this style writes itself takes nothing from a font
// unless it is asked to, so a bold QPushButton came out plain: the same
// program, the same font, two answers depending on which route the label
// happened to take.
//
// Take the font from the OPTION where the option carries one -- a menu item
// and a view item both do, and theirs is the one Qt resolved for that item
// rather than the widget's -- and from the widget otherwise. A null widget
// contributes nothing rather than a default-constructed font's answer.
inline Attrs label_attrs(const QStyleOption *opt, const QWidget *w,
                         Attrs base = Attrs()) {
	return with_state(opt, base) | (w ? attrs_for_font(w->font()) : Attrs());
}
// The union of the two, for an option that carries a font of its own. It is a
// union rather than a choice because both are reasons to emphasise and
// neither is the whole answer: measured, QMenuBar leaves
// QStyleOptionMenuItem::font at the application font, so an italic menu bar
// read as plain when the option's font was taken as authoritative -- while a
// default menu action is bold in the option and nowhere on the widget.
inline Attrs label_attrs(const QStyleOption *opt, const QWidget *w, const QFont &f,
                         Attrs base = Attrs()) {
	return label_attrs(opt, w, base) | attrs_for_font(f);
}

// The cell device being painted into, or null when this is an ordinary GUI
// paint. Measured F1: p->device() is the QWidget during a paintEvent, so the
// question has to be asked of the engine.
inline CellPaintDevice *cell_target(QPainter *p) {
	if (auto *e = dynamic_cast<CellPaintEngine *>(p->paintEngine())) return e->device();
	return nullptr;
}

// The arithmetic half of cells_of(), separated from it because two callers
// need the answer without a QPainter to ask about. The cell paint filter has a
// widget and a paint event and no painter at all, and it had its own copy of
// these four lines -- twice, once for ICellPainted and once for a pixel
// surface -- which is the third and fourth copy of a rule this header exists
// to keep to one. They agreed when they were written; nothing was going to
// tell anybody when they stopped.
//
// A widget at least one cell wide and tall whatever its pixels say: a widget
// four pixels across still has to be able to draw something, and the
// alternative to rounding it up is handing it nothing to draw in. That is not
// the half-cell coverage rule fill_rectf() and line() apply, and it is not
// meant to be -- those decide whether a MARK stands for a cell, this decides
// where a WIDGET is.
inline QRect cells_of_rect(const QRect &r, const QWidget *m, const QPoint &origin) {
	const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
	QPoint tl = m ? m->mapTo(m->window(), r.topLeft()) : r.topLeft();
	tl += origin;
	// ACROSS, BOTH EDGES are rounded and the width is what lies between, so
	// two rectangles that touch in pixels touch in cells. A table whose
	// columns stretch has sections off the grid, 77 pixels from x 77, and
	// rounding the width gave the second column 8 cells from cell 8: its
	// text ran over the third column's indent and "192.0.2.7" and "200"
	// read as one value. The two are the same for whatever is on the grid.
	//
	// AND DOWN, since a frame and the viewport inside it are two rectangles
	// that share an edge too. Rounding the height put the bottom of a frame 246
	// pixels tall at y 357 on the row its viewport's last pixels are in, and
	// the viewport's ground went over it: the tree of Qt's gallery example
	// stood in a box with no bottom.
	const int left = qRound(tl.x() / double(cw));
	const int top = qRound(tl.y() / double(ch));
	return QRect(left, top,
	             qMax(1, qRound((tl.x() + r.width()) / double(cw)) - left),
	             qMax(1, qRound((tl.y() + r.height()) / double(ch)) - top));
}

// A widget-space rectangle in buffer cells. Measured F2: the redirection
// offset QWidget::render() applies is carried by neither transform() nor
// combinedTransform(), so the origin comes from the widget being painted --
// p->device() when there is one, the style's widget otherwise -- plus the
// compositor's origin.
inline QRect widget_cells(const QRect &r, QPainter *p, CellPaintDevice *dev,
                          const QWidget *w) {
	const QWidget *paint_widget = dynamic_cast<QWidget *>(p->device());
	return cells_of_rect(r, paint_widget ? paint_widget : w, dev->origin);
}

// And what a STYLE is asked to draw, which is where the painter has been moved
// to: transform() is the caller's own translate() and nothing else. A widget
// that draws its cells one by one moves the painter to each and draws at 0,0,
// so all of qps's column headings were written over one another at its left
// edge, and the last one drawn was the one to be read.
inline QRect cells_of(const QRect &r, QPainter *p, CellPaintDevice *dev,
                      const QWidget *w) {
	return widget_cells(p->transform().mapRect(r), p, dev, w);
}

// text_cells() and elide_to_cells() lived here and are PUBLIC now, in
// qtty/cell.h, with their bodies beside cluster_width() and to_clusters() in
// core/cell_buffer.cpp. An application fitting text to a terminal needs the
// same two numbers this library does, and until they were exported it could
// not have them: `make install` copies include/qtty only, so the shipped
// example added the clusters up itself from the two calls that were public.
//
// Moved rather than copied, which is this file's whole subject. Two
// implementations of elide_to_cells once disagreed on 9 of 143 cases and the
// loser had been wrong for months -- recorded with the bodies -- so a
// private copy left behind for the library's own callers would have rebuilt
// the hazard the export was meant to retire.

// A mnemonic marker is Qt's, not the label's: "&Save" is drawn "Save" with the
// S underlined, and "&&" is a literal ampersand. Every style that draws text
// itself has to do this, because Qt does it inside drawItemText() via
// Qt::TextShowMnemonic and a style that writes the string straight out never
// gets there.
//
// Measured: CE_PushButtonLabel wrote QStyleOptionButton::text unchanged, so a
// QPushButton("&Save") rendered "<&Save>". The check box and the group box
// were right precisely because GridStyle does NOT override their labels and
// they fall through to the base style. InputRouter owns the matching half of
// this concept -- mnemonic_of() finds the marked letter so Alt-s can reach the
// button -- which is the sharper reason the ampersand had to go: the library
// asks applications to write "&Save" and was then drawing the ampersand.
//
// The underline is not drawn. A terminal has one underline attribute and
// design.md spends it on other things; the mnemonic is discoverable by the
// Alt key rather than by the glyph. That is a limitation, not an oversight.
// The index, in the STRIPPED text, of the character an '&' marked -- or -1
// when there is none.
//
// Beside strip_mnemonic() because the two have to agree about "&&": a
// literal ampersand is not a marker, and counting one as such underlines
// the wrong letter. Any change to either belongs in both.
//
// Counts CHARACTERS, which is the same as cells only while the label is
// narrow -- a wide cluster before the marker would shift it. Menu titles
// are the caller and they are short ASCII words; a label where that stops
// being true wants the buffer's own advance rather than this.
inline int mnemonic_index(const QString &s) {
	int out = 0;
	for (int i = 0; i < s.size(); ++i) {
		if (s.at(i) != QLatin1Char('&')) { ++out; continue; }
		if (i + 1 < s.size() && s.at(i + 1) == QLatin1Char('&')) {
			++out;                               // "&&" is one literal
			++i;
			continue;
		}
		if (i + 1 < s.size()) return out;        // the next one is marked
		++out;                                   // a trailing '&' is literal
	}
	return -1;
}

inline QString strip_mnemonic(const QString &s) {
	QString out;
	out.reserve(s.size());
	for (int i = 0; i < s.size(); ++i) {
		if (s.at(i) != QLatin1Char('&')) { out += s.at(i); continue; }
		if (i + 1 < s.size() && s.at(i + 1) == QLatin1Char('&')) {
			out += QLatin1Char('&');             // "&&" is one literal ampersand
			++i;
			continue;
		}
		// A lone trailing '&' is kept: it marks nothing, and dropping it would
		// silently edit a label that meant to end in one.
		if (i + 1 >= s.size()) out += QLatin1Char('&');
	}
	return out;
}

inline const QWidget *painted_widget(QPainter *p, const QWidget *w) {
	const QWidget *from_device = dynamic_cast<QWidget *>(p->device());
	return from_device ? from_device : w;
}

inline QRect visible_rect(const QWidget *w) {
	QRect r = w->rect();
	QPoint off;                        // w's origin, in the ancestor's frame
	for (const QWidget *a = w; a && !a->isWindow(); a = a->parentWidget()) {
		const QWidget *p = a->parentWidget();
		if (!p) break;
		off += a->pos();
		r &= p->rect().translated(-off);
	}
	return r;
}

class CellClip {
public:
	CellClip(CellPaintDevice *dev, const QRect &cells)
	    : b_(dev->buffer()), had_(b_.has_clip()), saved_(b_.clip()) {
		b_.set_clip(cells);
	}
	// Restores whether there WAS a clip as well as what it was, so a nested
	// draw -- a style calling into another primitive -- leaves the outer one
	// exactly as it found it.
	~CellClip() { if (had_) b_.set_clip(saved_); else b_.clear_clip(); }
	CellClip(const CellClip &) = delete;
	CellClip &operator=(const CellClip &) = delete;
private:
	CellBuffer &b_;
	bool had_;
	QRect saved_;
};


// ----------------------------------------------------------------- blink
// design.md section 5.2's seventh cell attribute, applied from the widget
// that asked for it.
//
// THE PROPERTY, and why there is one at all. Bold, italic, underline and
// strike are read off the QFont, because a QFont carries them; SGR 5 has no
// QFont property, no QTextCharFormat field and no palette role, so there is
// nothing to read. Reverse is the precedent for an attribute with no font
// source and it is synthesised from state -- selection, focus -- which blink
// is not: nothing about a widget's state means "alert". Only the application
// knows, so the application says so, and it says so with a dynamic property
// for the reason set_priority() gives in grid.h: it is a no-op in a GUI
// build, it needs no branch on target, and it can be set from a .ui file by
// an application that does not link qtty at all.
//
// WHY A PASS OVER GEOMETRY rather than a hook in the paint engine. There is
// no per-widget hook to use. Both frame paths render a whole window in one
// QWidget::render(DrawChildren) call through one QPainter, and
// CellPaintEngine sees text items and rectangles -- it is never told which
// widget it is drawing for. Worse, there are TWO text paths into the buffer:
// QPainter text arriving at CellPaintEngine::drawTextItem(), and GridStyle
// writing straight into the buffer with buffer().text(), which never touches
// the engine. Marking cells once, afterwards, by the geometry the widget
// occupies covers both in one place; the alternative was the same rule
// written twice and left to drift.
//
// It also has to be AFTER the paint rather than before. A widget fills its
// own background early, and a fill writes whole Cells -- a mark laid down
// first would be erased by the very widget that asked for it.
//
// CHILDREN ARE INCLUDED, which is a decision and not an oversight. A
// widget's rectangle contains its children's, and separating them would mean
// subtracting child geometry so that a marked container blinked only its own
// frame and title. That reading is defensible and it is not the useful one:
// an application marks a panel because the panel is the alert. A label that
// must not blink goes outside the marked widget, which is where a reader
// would look for it anyway.
//
// ONLY CELLS CARRYING A GLYPH. A blank cell has nothing to blink, and
// marking the widget's whole rectangle would put the attribute on every
// space in it -- invisible on a terminal, and a wall of 'b' in the snapshot
// plane that would bury the text the attribute is actually on. Same
// direction the contrast counter in theme.cpp takes for the same reason.
// Continuation cells of a wide cluster are marked with their lead, so a
// double-width glyph cannot end up blinking down one half.
inline void apply_blink(QWidget &root, CellBuffer &buf, const QPoint &origin) {
	QList<QWidget *> all = root.findChildren<QWidget *>();
	all.prepend(&root);
	for (QWidget *w : all) {
		if (w != &root && !w->isVisibleTo(&root)) continue;
		// isValid() is not consulted separately: an absent property and one
		// explicitly set to false must be the same widget, which is what
		// toBool() on an invalid QVariant already gives. A property set to
		// false is an application turning blink OFF, and the two states it
		// could mean -- never asked, asked and declined -- have the same
		// answer.
		if (!w->property("qtty.blink").toBool()) continue;
		const QRect cells = cells_of_rect(w->rect(), w, origin);
		for (int y = cells.top(); y <= cells.bottom(); ++y) {
			if (y < 0 || y >= buf.rows()) continue;
			for (int x = cells.left(); x <= cells.right(); ++x) {
				if (x < 0 || x >= buf.cols()) continue;
				Cell &c = buf.at(x, y);
				if (c.ch == QStringLiteral(" ")) continue;
				c.attrs |= Attr::Blink;
			}
		}
	}
}

// A WHEEL NOTCH AND AN ARROW BUTTON MOVE A WHOLE NUMBER OF CELLS. Qt's
// default single step for a scroll bar is 20 pixels against a cell of 19, so
// a notch moved 60 pixels -- three rows and three pixels -- and the content
// never sat on the row grid again.
//
// Measured 2026-10-22 on a six-row QScrollArea over twenty one-row labels,
// wheeling once per frame. The picture stays legible, the paint path
// rounding each row to its nearest cell, and the error accumulates until it
// crosses a row:
//
//     notch   value   top row shown
//     0         0     0
//     1        60     3
//     2       120     6
//     3       180     9
//     4       240     13     <- four rows for one notch
//
// So the stutter is the visible half and the off-grid geometry is the
// quiet one: every child of the viewport sat three pixels above its cell,
// which is what GridGuard exists to report and what GridSnap cannot
// correct, the offset belonging to the scroll rather than to any widget.
//
// IN PIXELS ONLY. A QAbstractItemView defaults to ScrollPerItem, where a
// bar's value is an ITEM INDEX -- the router's keyboard path records what
// assuming otherwise cost there, one arrow key scrolling nineteen rows --
// so an axis scrolling by item is left alone, its step of one item already
// being a whole number of rows.
//
// The MODE IS READ WHENEVER THIS IS CALLED rather than once, because an
// application may change it at any time: GridStyle::polish() calls it so
// the bar is right from the start, and the router calls it again on a wheel
// event, which is where a mode changed later shows up first.
inline void snap_scroll_steps(QAbstractScrollArea *area) {
	if (!area) return;
	const auto *view = qobject_cast<const QAbstractItemView *>(area);
	const bool v_items = view && view->verticalScrollMode()
	                             == QAbstractItemView::ScrollPerItem;
	const bool h_items = view && view->horizontalScrollMode()
	                             == QAbstractItemView::ScrollPerItem;
	if (QScrollBar *v = area->verticalScrollBar())
		if (!v_items) v->setSingleStep(GridMetrics::ch());
	if (QScrollBar *h = area->horizontalScrollBar())
		if (!h_items) h->setSingleStep(GridMetrics::cw());
}

} // namespace Qtty
