// qtty/grid.h -- L3 grid metrics, style, and the alignment guard (section 5.3).
#pragma once
#include <QProxyStyle>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QIcon>
#include <QRect>
#include <QSize>

class QWidget;
class QCoreApplication;

namespace Qtty {

// One cell is cw() x ch() device pixels. Values are set once by Qtty::setup()
// from the measured application font (section 5.3 "font provisioning").
class GridMetrics {
public:
	static int cw();
	static int ch();
	// Called by Qtty::setup(). A non-positive cell is REFUSED and the
	// working one kept, because the whole library divides by these two
	// numbers -- including is_aligned() just below, where a zero is a
	// division by zero rather than a bad answer. See the definition.
	static void set(int cw, int ch);
	static QSize cells(int c, int r) { return {c * cw(), r * ch()}; }
	static bool is_aligned(const QRect &px) {
		return px.x() % cw() == 0 && px.y() % ch() == 0
		    && px.width() % cw() == 0 && px.height() % ch() == 0;
	}
};

// section 5.3 and risk R3: the grid is sound only if one cell is a whole
// number of pixels and every glyph advances by exactly that. Returns an empty
// string when `font` can carry the grid, and otherwise says what failed.
//
// Qtty::setup() treats a non-empty answer as a hard startup error rather than
// a warning, which is what the design asks for: a font whose advance is 9.6
// pixels does not produce a slightly blurry TUI, it produces one where the
// column a widget thinks it occupies and the column it draws into diverge
// further with every column. The check this replaced was Q_ASSERT_X on
// `advance('i') == advance('M')`, which tested monospace-ness rather than
// integrality and compiled out in release -- so R3's stated mitigation was
// not in place in any shipping build.
QString grid_font_problem(const QFont &font);

// The families on this machine that grid_font_problem() would accept at
// `pixels`, at most `limit` of them (0 for no cap). Empty means none would,
// which is a real answer and the one a minimal image gives. Asked by the
// startup refusal so that its advice names fonts rather than a search, and
// public because a font picker that offers only usable families is better
// than one that offers every family and refuses half.
QStringList grid_font_candidates(int pixels, int limit = 0);

// The font setup() will install: DejaVu Sans Mono at 16 pixels unless
// something says otherwise, with full hinting asked for either way -- that
// last is not a preference and is why this returns a QFont rather than a
// name and a size (see setup() for the measurement).
//
// TWO WAYS TO SAY OTHERWISE, and they are for different people.
// `Qtty::set_font()` is the application's, called before setup(). The
// environment is the USER'S, and that is the one that was missing: the
// family and size were hardcoded, so a machine whose fonts cannot carry the
// grid refused to start with a message naming a font nobody could change.
// Qt substitutes a missing family and often lands somewhere serviceable --
// measured, with DejaVu Sans Mono removed the whole suite ran on Noto Mono
// at the same 10x19 cell -- but where the substitute's metrics are not
// integral, grid_font_problem() refuses and there was no way round it.
//
//     QTTY_FONT="Liberation Mono"    the family
//     QTTY_FONT_SIZE=18              the pixel size
//
// The application's choice wins over the environment's, since a program
// that names a font has usually shipped assets measured against it.
QFont grid_font_request();

// The grid font, made from `base`, whose cell has the shape of `cell` -- the
// cell the terminal reported (Capabilities::cell_px). project.md 8.809.
//
// WHY: a program lays its widgets out in the grid's pixels, so a picture it
// scales "keeping the aspect" keeps the GRID's aspect, and a terminal whose
// cell is shaped otherwise shows it stretched. Measured: kitty's cell is
// 9x18 against this library's 10x19, 5 per cent; xterm's 6x13, 14.
//
// HOW: first a pixel size whose line height is the cell's height, closest
// advance first -- DejaVu Sans Mono has one for 9x18, 6x11, 7x13, 8x15,
// 10x19 and more -- and then letter spacing to make the advance the cell's
// width. With `keep_size` (the size was chosen by the application or the
// user) the size stays and the spacing alone makes the SHAPE right.
// Spacing is left out for a dual-width font, whose wide glyphs it would
// make one spacing short of two cells, and where it would exceed half the
// advance; the nearest unspaced font is returned then. A font whose
// spacing would fail grid_font_problem() is not returned either.
//
// An invalid or empty `cell` returns `base` unchanged.
QFont grid_font_for_cell(const QFont &base, QSize cell, bool keep_size = false);

// Whether the grid font's SIZE was chosen -- by set_font() or QTTY_FONT_SIZE
// -- rather than defaulted, which is what grid_font_for_cell()'s keep_size
// is for.
bool grid_font_size_chosen();

// A FONT FILE, registered with Qt so a family the machine has not installed
// can still carry the grid. Returns the family name Qt took from the file,
// or an empty string when the file could not be read -- so a caller can
// hand the answer straight to set_font(), and a caller that ignores it
// gets the same family through QTTY_FONT if it names one.
//
// It closes the half of design.md 5.3's bundled font that belongs to this
// library. The other half -- WHICH font to ship -- is a decision about
// somebody else's licence terms and is not qtty's to take, so the mechanism
// is here and the file is the application's or the distributor's.
//
// Why it is needed at all: grid_font_request() can only ask for a family,
// and a family Qt cannot resolve is substituted silently. Measured and
// recorded beside grid_font_substitution(): with DejaVu Sans Mono removed
// the suite ran on Noto Mono with nothing anywhere saying so. A file cannot
// be substituted -- either it registers or it does not, and this says
// which.
//
// BEFORE setup(), like set_font(), and for the same reason: setup()
// measures the cell from the font it resolves, and a font registered after
// that measurement is a font nothing is using.
//
//     QTTY_FONT_FILE=/usr/share/fonts/.../DejaVuSansMono.ttf
//
// is the user's and the distributor's spelling of the same thing, read by
// grid_font_request() when the application named no family. An application
// that calls set_font() wins over it, which is the order set_font() already
// has.
//
// THE VARIABLE IS WHAT MAKES A FILE THE DEFAULT FAMILY, and this function
// is not: registering a file asks Qt to know about it and hands the family
// back, which is a different act from saying "lay the grid on this". An
// application that wants both calls set_font() with what this returns.
//
// Registering the same path twice returns the first answer rather than
// loading it again -- Qt keeps every registration, so a second one is a
// second copy of the font in the database.
QString add_font_file(const QString &path);

// What `font` actually resolved to, when that is not what was asked for.
// Empty when the family Qt found is the family requested.
//
// The guard above is about METRICS, and a substitute satisfies it whenever its
// own metrics happen to be whole numbers. Measured: with DejaVu Sans Mono
// removed from the font list, qtty ran on Noto Mono -- same 10x19 cell, the
// whole suite green (828 checks on 2026-09-03, and the figure is dated
// because it is a record of that run and not a claim about this one),
// nothing anywhere saying a different font was in use. Every other
// ambient lever this library inherits is pinned (platform, platform theme,
// scaling) or asked for outright (hinting); the family cannot be pinned,
// because a font Qt does not resolve cannot be conjured. So it is announced
// instead, which is the weakest thing that is still honest -- and it says what
// it TESTED, which is that the name came back different. "Is not installed"
// was the first wording and named a cause this never asks about: under a
// platform with no font database an installed family resolves to '' too.
QString grid_font_substitution(const QFont &font);

// A font whose LEADING is not zero, which is a warning rather than a refusal.
//
// GridMetrics::ch comes from QFontMetrics::height(), and a text document lays
// its lines out at lineSpacing(), which is height() plus leading. When those
// differ every line of a QPlainTextEdit or a QTextEdit needs more than one
// row, and the content comes out double-spaced -- half as much text on the
// screen, silently, with nothing anywhere saying why.
//
// Reported from fuzznet, who met it in a framed editor under a label and
// measured it one setting at a time to find that neither the frame nor the
// read-only flag mattered and the FONT made all of it. Their words for what
// they wanted handed back: "which sounds like cell-height rounding
// somewhere". It is, and this is where.
//
// A warning and not a qFatal, unlike the checks in grid_font_problem(). Those
// refuse because a wrong advance makes every column wrong; leading costs rows
// and leaves the text readable, so refusing to start would turn a degraded
// screen into no screen at all on a machine whose only font carries it. What
// was actually missing is the sentence saying what happened.
QString grid_font_leading(const QFont &font);

// section 5.3, and the design calls this "the highest value-per-line component
// in the project": an event filter that checks every widget geometry against
// the grid as it is assigned, so a misalignment is reported where it happens
// rather than as a smeared frame several layers away.
//
// It reports rather than aborts. A misaligned widget is a quality defect, and
// a guard that takes the application down with it is one somebody switches
// off -- at which point it guards nothing.
class GridGuard : public QObject {
public:
	// Installs a single guard on `app`, owned by it. Calling twice is a no-op.
	static void install(QCoreApplication &app);
	static int violations();          // count since the last reset
	static void reset();
	// Everything reset() has thrown away, for the life of the process.
	//
	// reset() exists so a fixture can disown violations it caused on
	// purpose, and that is legitimate -- but it made the tally at the end of
	// a run meaningless, because whatever came before the LAST reset is
	// gone. Measured 2026-09-06: a suite emitting 136 off-grid warnings
	// reported zero violations and passed "every widget geometry landed on
	// the grid". The same deliberate violation passed or failed depending
	// only on which side of an unrelated later reset() it sat.
	//
	// So the discarded count is kept. A run asserts the total it forgives
	// against a pinned number, the way this project already pins its check
	// count: an off-grid widget appearing anywhere moves it, wherever the
	// resets fall.
	static int forgiven();
	// Whether a guard is actually watching, because violations() cannot
	// say. It returns a count, and zero means BOTH "every geometry landed
	// on the grid" and "nothing was looking" -- which is the vacuous pass
	// this project keeps meeting, in a number an application is invited to
	// assert on.
	//
	// The two are not hypothetical alternatives. install() is called from
	// setup() inside `#ifndef QT_NO_DEBUG`, so a RELEASE build has no
	// guard at all: measured on one, a window with a deliberately off-grid
	// child reported 0 violations, and the same binary with
	// install(app) called by hand reported 2.
	//
	// So a test that means "no widget is off the grid" asserts this first
	// and the count second, or installs the guard itself the way this
	// project's own test/main.cpp does.
	static bool installed();
	// Widgets whose class self-sizes and cannot be gridded from the style
	// (measured F5). Named rather than silently skipped, so the exemption is
	// reviewable and does not quietly grow.
	static bool is_exempt(const QWidget *w);

	bool eventFilter(QObject *, QEvent *) override;
};

// section 7.8's CompactionPass, and design.md section 7's promise that Tier 1
// is free -- "style metrics differ, so the same layout compacts
// automatically". It is not free for a layout with slack in it, which is most
// of them: GridStyle can make the metrics cell multiples but nothing makes a
// layout hand the remainder to a child rather than leaving it as a gap.
//
// GridSnap is GridGuard's other half. The guard measures and reports; this
// corrects, using the same exemptions, the same event, and the same
// install-once shape.
//
// What Qtty::setup() does with them, which this said the opposite of until
// 2026-09-05: it installs GridSnap unconditionally, and GridGuard in a debug
// build only -- the guard is an assertion and is compiled out of release, as
// section 9 asks. So a program calling setup() has both in a debug build and
// the correction alone in a release one.
//
// They keep the explicit install() because setup() is not the only way in.
// A library that must behave normally in a GUI build (section 10.1) never
// calls setup() and gets neither, which is the inertness rule doing its job;
// and a program that wants the report without the correction, or the
// correction in a release build, installs the one it wants itself.
//
// **Round each edge to the nearest cell, and nothing else.** The policy is not
// a preference. Rounding is monotonic, so if one widget's right edge is at or
// before another's left edge, the rounded edges keep that order -- two
// disjoint siblings stay disjoint and become adjacent at worst. Flooring the
// origin and ceiling the size does NOT have that property and was measured
// overlapping a neighbour across any gap narrower than a cell (section 7.8).
//
// A consequence worth knowing rather than discovering: a widget narrower than
// half a cell rounds to zero width and disappears. Growing it to one cell
// instead is exactly the case that overlaps, so the alternative to vanishing
// is a widget drawn on top of its neighbour, and a cell grid cannot represent
// either widget honestly.
//
// Rounding is also idempotent, which is what makes this terminate: snapping an
// already-snapped rectangle is a no-op, so the geometry this sets raises one
// more resize that changes nothing and stops.
class GridSnap : public QObject {
public:
	static void install(QCoreApplication &app);
	// Uninstalls and destroys the filter. It exists because a correcting
	// filter installed on the application is not something a test can leave
	// behind: every later case would run with its geometry quietly rewritten,
	// including the ones checking that it is inert when absent.
	static void remove();
	static bool installed();
	// Round each edge to the nearest cell. Public because the property that
	// makes it safe is worth asserting directly rather than only through a
	// widget.
	static QRect snap(const QRect &px);
	static int snapped();             // geometries corrected since the last reset
	// Frames whose cached insets were re-asked for, since the last reset.
	// Public for the same reason snap() is: what makes the mechanism safe is
	// that it fires ONCE per frame, and a count is the only way to assert
	// that from outside.
	static int frames_repolished();
	static void reset();

	bool eventFilter(QObject *, QEvent *) override;
};

// InputRouter-owned focus (section 5.5, measured F4): under the offscreen platform no
// window activates, so QApplication::focusWidget() is always null and
// State_HasFocus never set. GridStyle consults this instead.
//
// The two are spelled differently on purpose, and the rule that decides it is
// the member rename's own: an identifier is Qt's if it appears anywhere in
// Qt's headers. `focusWidget` does -- QApplication, QWidget and
// QGraphicsWidget all declare it -- so it keeps Qt's spelling, and an
// application replacing a `qApp->focusWidget()` call recognises it.
// `setFocusWidget` appears in NO Qt header; it was carried along by
// association with the getter, and it is qtty's own name like every other.
//
// The pairing was doing harm as well as being inconsistent.
// `setFocusWidget(scope->focusWidget())` reads as the setter and getter of
// one thing and is not: the argument is Qt's PER-WINDOW focus and the call is
// qtty's PROCESS-WIDE one. Four sites in the library read that way.
QWidget *focusWidget();

// The question `QWidget::hasFocus()` asks, answered from this library's focus
// rather than from Qt's -- which is permanently false here, no window ever
// activating.
//
// A custom widget drawing its own focus mark (practice 10 of
// `doc/keyboard-first.md`) wants this and not `focusWidget() == this`, for
// two reasons that both fail silently:
//
// THE FOCUS PROXY. `hasFocus()` walks the proxy chain before comparing and a
// pointer test does not, so a composite widget that delegates its focus to an
// inner editor -- `setFocusProxy()`, the ordinary way to build one -- is
// answered NO by the pointer test while Qt would say yes. It is not a rare
// arrangement: a QKeySequenceEdit, an editable QComboBox, a QSpinBox, a
// QDateTimeEdit and a QFontComboBox each hold an inner QLineEdit whose proxy
// is the outer widget, a QScrollArea proxies its viewport, and a QTabWidget
// is the proxy of its own bar.
//
// THE TERMINAL'S OWN FOCUS. Every control this library draws withholds its
// mark while the terminal is not focused -- a frame saying "type here" at a
// window receiving nothing typed is worse than one saying nothing -- and a
// pointer test does not know about that at all, so a custom widget would keep
// its mark alone on a screen where every standard one had dropped it.
//
// The style asks this same function, so a custom widget and a standard one
// cannot disagree about who is focused.
bool has_focus(const QWidget *w);
// The REASON is Qt's and is not decoration: QLineEdit selects its contents
// when focus arrives by Tab, Backtab or a shortcut, and leaves them alone
// otherwise. Qt delivers no focus event here at all, so the reason this
// carries is the only one a widget ever sees -- and with everything
// arriving as OtherFocusReason, tabbing into a field left its text
// unselected where a desktop would have selected it. Found by driving one
// event script through the GUI and TUI builds and comparing the model
// afterwards, which is design.md section 9's differential test.
void set_focus_widget(QWidget *, Qt::FocusReason reason = Qt::OtherFocusReason);

// design.md section 8.6: a substitution registry mapping an icon to a glyph.
//
// A terminal cannot draw a 16-pixel icon in one cell -- there is nothing to
// see at that size, which is why CellPaintEngine::drawPixmap() has always
// stamped a placeholder block there instead. The registry is what lets an
// application say what the icon MEANS: "document-save" is a floppy on a
// desktop and can be a disk glyph here, chosen by whoever knows the icon set
// rather than guessed by the library.
//
// Two ways in, and the widget wins. A `qtty.glyph` dynamic property on the
// widget is per-instance and answers the case a name cannot: two toolbars
// using the same standard icon for different things. The registry is keyed on
// QIcon::name(), which is set for themed icons and empty for one built from a
// pixmap -- so an unnamed icon simply finds nothing, which is the honest
// answer rather than a wrong glyph.
void set_icon_glyph(const QString &icon_name, const QString &glyph);
QString icon_glyph(const QString &icon_name);         // empty when unregistered
void clear_icon_glyphs();

// What to draw for this widget's icon, or empty if nothing is registered and
// no property is set. Checks the property first for the reason above.
//
// Split in two so the rules can be tested. QIcon::name() is empty unless an
// icon THEME resolved the icon, and there is no way to give an icon a name by
// hand -- so on a machine with no matching theme installed (this one, and any
// machine where qtty has pinned the platform theme off) the QIcon overload
// cannot be driven past its first line. The name overload carries every rule
// and is fully exercised; the other adds only the call to QIcon::name().
QString glyph_for(const QWidget *w, const QString &icon_name);
QString glyph_for(const QWidget *w, const QIcon &icon);

// ------------------------------------------------------- adaptation (7 T2)
// design.md section 7's Tier-2 hint, and the FIRST half of the policy it
// names for a terminal too small for a layout's minimum: drop the optional
// widgets, then scroll the root. The scrolling half is unconditional and is
// in the compositor; this half needs the application to say what it can
// afford to lose, because nothing else can know.
//
// Carried as the dynamic property "qtty.priority", which is what makes it a
// no-op in a GUI build the way design.md requires: nothing reads the property
// there, and the application does not have to link qtty or branch on target to
// set it. It can equally be set from a .ui file.
//
// design.md spells this setPriority(). It is set_priority() here, for the rule
// section 10 records and the reason the focusWidget rename records: a name
// qtty INTRODUCES is snake_case, and only a Qt name or a reimplemented Qt
// virtual keeps Qt's spelling. Recorded in section 8 as a divergence rather
// than resolved silently.
enum class Priority { Required, Optional };
void set_priority(QWidget *w, Priority p);
Priority priority_of(const QWidget *w);

// sections 5.3/5.4: cell-multiple metrics for layouts and widgets; Channel A
// (semantic) drawing when the paint target is a CellPaintDevice.
class GridStyle : public QProxyStyle {
public:
	GridStyle();
	// Over a base of the caller's choosing, so an application that installs
	// a style of its own keeps it AND keeps cell drawing. Ownership is
	// QProxyStyle's: the base is adopted.
	explicit GridStyle(QStyle *base);
	int pixelMetric(PixelMetric, const QStyleOption *, const QWidget *) const override;
	QSize sizeFromContents(ContentsType, const QStyleOption *, const QSize &,
	                       const QWidget *) const override;
	void drawPrimitive(PrimitiveElement, const QStyleOption *, QPainter *,
	                   const QWidget *) const override;
	void drawControl(ControlElement, const QStyleOption *, QPainter *,
	                 const QWidget *) const override;
	void drawComplexControl(ComplexControl, const QStyleOptionComplex *, QPainter *,
	                        const QWidget *) const override;
	// section 5.3 lists this among the overrides that grid the widgets Qt
	// builds for itself. A combo box's internal QLineEdit is placed by it,
	// and without it the edit sits at the proxy style's pixel offsets inside
	// a cell-sized combo -- measured at 377x15+2+2 in a one-cell combo,
	// which GridGuard reports and which no application can correct, because
	// it never constructed that widget.
	// Snapping one Qt-placed rectangle: the close button a closable QTabBar
	// builds sits at a pixel offset inside the tab, so it lands off the grid
	// however it is sized. See the implementation for why this is answered
	// rather than exempted.
	QRect subElementRect(SubElement, const QStyleOption *,
	                     const QWidget *) const override;
	QRect subControlRect(ComplexControl, const QStyleOptionComplex *, SubControl,
	                     const QWidget *) const override;
	// A QProxyStyle passes style hints straight through, and some of them come
	// from the PLATFORM THEME rather than from the base style -- so a terminal
	// program's layout would depend on the desktop it happened to be launched
	// from. Swept: of 121 hints and 96 pixel metrics, exactly one differs
	// between the offscreen platform and xcb, and it is one a cell renderer
	// must refuse. See the implementation.
	int styleHint(StyleHint, const QStyleOption *, const QWidget *,
	              QStyleHintReturn *) const override;
	// Every standard icon goes out on this style's own QIconEngine, for two
	// reasons that happen to share a hook. Qt's standard icons do not render
	// above their largest available pixmap -- SP_MessageBoxWarning offers
	// 32x32 and nothing else on Qt 5, so PM_MessageBoxIconSize's two rows
	// came back as 1.68 and the dialog was 2.68 rows tall. And a QIcon is
	// rasterised before a style draws it, so identity is lost unless
	// something mints it where QIcon asks exactly once: inside the engine.
	// src/standard_icons.h carries the second half and names what it is for.
	QIcon standardIcon(StandardPixmap, const QStyleOption *,
	                   const QWidget *) const override;
	// Qt's size grip is REMOVED here rather than only sized away. Giving it
	// no cells takes away the drag that could shrink a window off the
	// terminal and the pen that painted its corner black, and leaves one
	// cell of a status bar behind; the implementation says where that cell
	// goes and why only the widget's absence gets it back.
	//
	// `using` because overriding one polish() would otherwise hide the
	// QApplication and QPalette overloads from every caller.
	using QProxyStyle::polish;
	void polish(QWidget *) override;

private:
	// The answer before it is made safe to read. subElementRect() and
	// subControlRect() above are wrappers that clamp a negative side and
	// clip to the option's own rect, for the reason valid_rect() gives in
	// the implementation: a clamp at each `return` misses the branches that
	// return early. Two of eighteen invalid rectangles survived the first
	// attempt at it, and 8.576 is the second time the per-site shape lost a
	// branch -- an arm added later escaped its item by a cell.
	//
	// So a new branch in either helper may return whatever its own
	// arithmetic gives and does not clamp: that is the wrapper's one job,
	// and a clamp repeated at the site is how the convention came back.
	QRect sub_element_rect(SubElement, const QStyleOption *,
	                       const QWidget *) const;
	QRect sub_control_rect(ComplexControl, const QStyleOptionComplex *,
	                       SubControl, const QWidget *) const;
};

} // namespace Qtty
