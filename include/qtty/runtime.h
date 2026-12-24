// qtty/runtime.h -- L5/L6 runtime tier (sections 5.5, 5.6, 17.1):
// InputRouter, Compositor, FrameScheduler. Wired together by Qtty::exec();
// exposed for custom frame loops and tests.
#pragma once
#include <QObject>
#include <QPointer>
#include <QHash>
#include <QImage>
#include <QRegion>
#include <QVector>
#include <QKeySequence>          // shortcut_conflicts(), below
#include <QElapsedTimer>
#include <functional>
#include <QTimer>
#include <memory>
#include <utility>
#include "cell.h"
#include "backend.h"

class QWidget;
class QGraphicsEffect;
class QApplication;

namespace Qtty {

// ------------------------------------------------- terminal keyboard habits
//
// A terminal has no mouse, and the conventions a person expects there are
// not the desktop's. Two of them differ from Qt outright:
//
//   Enter activates the control that HAS focus. On a desktop a focused
//   button answers to Space and not to Enter -- except inside a dialog,
//   where autoDefault makes a focused button take Enter for itself, and
//   the designated default fires only when focus is on something that is
//   not a button.
//
//   That sentence used to end "the DEFAULT button instead, wherever
//   focus is", which is the fixture's condition dropped. 8.79 found five
//   copies of the claim across this tree and only one kept the
//   condition -- the comment beside the measurement itself.
//
//   Up and Down move between controls. On a desktop they move within one
//   -- a list, a spin box -- and do nothing between them, because Tab is
//   the way and a mouse is always there.
//
// OPT-IN, and off by default, because this library's premise is that an
// unmodified application renders faithfully: an application that binds
// Enter or Down itself must keep them, and a default that quietly took
// them would break exactly the applications that had thought hardest
// about their keys. Both fire only when the focused widget IGNORED the
// key, so a list still takes its own arrows and a text field still takes
// its own Enter.
//
// `doc/keyboard-first.md` is the guide this belongs to, and says what to
// do instead where an application would rather do it itself.
void set_keyboard_conventions(bool on);
bool keyboard_conventions();

// What the conventions bind, as key/meaning pairs, so an application can
// SHOW them.
//
// A terminal user cannot discover a binding by looking for a button, so
// `doc/keyboard-first.md` asks every application to put its keys on the
// screen -- and an application that wrote "F6 window" into its own status
// bar would be keeping a second copy of a fact this library owns, which
// goes stale the day the binding moves. This hands over the list instead.
//
// EMPTY when the conventions are off, rather than a list of what they
// would be. An application can then render it unconditionally and be
// right either way, which is the only version that cannot lie to a user.
QVector<QPair<QString, QString>> keyboard_conventions_help();

// ------------------------------------------- eight questions about a window
//
// Each takes the window (or any container in it) and answers something an
// application has no other way to find out, because the answer lives in this
// library's own tables or in what a frame actually drew. Seven of the eight
// are asserted EMPTY, which is the assertion that keeps working as a window
// grows: a list checked by name needs editing every time a control arrives,
// and an empty one goes red the day somebody adds a control that collides,
// reads backwards, hides its words, shows no focus mark or cannot be
// reached at all.
//
// They are diagnostics rather than frame-loop calls -- one of them renders
// the window twice per control and moves the focus while it looks -- so they
// belong in a test. Each answers empty for a null scope rather than
// refusing.

// Every widget Tab reaches inside `scope`, in the order it reaches them,
// using the router's own traversal rather than a second copy of it. For
// the test `doc/keyboard-first.md` asks every application to write: that
// each control it owns can be reached without a mouse.
QVector<QWidget *> keyboard_reachable(QWidget *scope);

// The Alt+letters more than one control in `scope` answers to, with the text
// of each claimant. Which one answers depends on where the focus is: a menu
// action beats a button or a buddy label wherever it sits, and between two of
// the same kind the one nearest the focus wins (8.175). Empty when every
// mnemonic is unique, which is what a test asserts.
//
// The first practice in `doc/keyboard-first.md` is "give every control a
// mnemonic", and the failure it creates scales with how well it is followed:
// two controls claiming one letter is silent. Nothing is drawn differently,
// nothing is logged, and the key does the other thing for ever. This is the
// only way an application can be told, and it reads the router's own
// enumeration rather than a second copy of it.
QVector<QPair<QChar, QStringList>> mnemonic_conflicts(QWidget *scope);

// The controls in `scope` that carry no mnemonic, and that nothing else
// reaches directly -- so a user gets to them only by walking there with
// `Tab` or with a menu's arrows.
//
// Practice 1 of `doc/keyboard-first.md` calls a mnemonic the single
// highest-value thing on that page, and until this existed the only report
// behind it found CONFLICTS: an application could ask whether two controls
// claimed one letter and could not ask whether a control had one at all.
//
// Each row is (what it is, what it says) -- the object name or class, and
// the text. Strings rather than pointers because a `QAction` is not a
// `QWidget` and belongs here for the reason `mnemonic_conflicts()` counts
// one, so a `QWidget *` vector could not carry half the population.
//
// THE POPULATION IS WHAT COULD CARRY A LETTER, visible and enabled: a
// `QAbstractButton` with text, a `QAction` that is not a separator, and a
// `QLabel` with a buddy -- that last one because a label is here to hold a
// letter and costs a whole row on twenty-four of them, so one without a
// letter is buying nothing. It is the same walk `mnemonic_conflicts()`
// reads, kept apart only by which half it keeps.
//
// A TAB IS NOT IN IT, and the reason is the one that makes a tab's letter a
// claim at all: it answers only with the conventions on, and a tab bar is a
// tab stop whose arrows reach every tab. So a tab without a letter has a
// route rather than no route, which is the line this report draws.
//
// NOR IS A FIELD WITHOUT A LABEL, which is the guide's own position rather
// than an omission: practice 1 says a buddy is worth a row when the
// mnemonic is and not otherwise, and a single input `Tab` reaches at once
// is better served by a placeholder. Naming every unlabelled field would be
// this library contradicting the page it is written for.
//
// TWO EXCLUSIONS, both because another key already reaches the control and
// both keyed on a public name. A dialog's default button answers `Enter`
// from anywhere in it; and `Escape` fires a `QDialogButtonBox`'s
// `RejectRole` button and a `QWizard`'s Cancel. Measured with them left in:
// Qt's own `QWizard` produced one finding and its `QMessageBox` two, none
// of them text an application wrote. What Qt cannot be asked is what a
// connection reaches -- the limit `pointer_only()` records -- so the
// exclusion names the button rather than reading the wiring.
//
// It is not a second opinion about `pointer_only()`. That one asks whether
// a key reaches the control at all and is right not to name these, `Tab`
// being a key. This asks whether one reaches it DIRECTLY, which on a form
// of six fields is the difference between one keystroke and five.
QVector<QPair<QString, QString>> mnemonic_missing(QWidget *scope);

// And the same question for chords: the key sequences more than one thing in
// `scope` answers, with the winner named first -- which is the NEAREST
// claimant to the focus rather than the first the walk finds, since that is
// how the router chooses (8.174). Actions and QShortcuts both,
// including the application-context ones in other windows, because those
// answer here by definition.
//
// Qt reports this on a desktop and cannot here. QShortcutMap is what detects
// an ambiguous binding, it gates on the window being active, and no window
// activates under qtty -- so the toolkit's own answer is gone and this
// replaces it.
//
// CONTEXT DECIDES, so the answer is not a list of repeated sequences. Two
// Qt::WidgetShortcut claims on different widgets are not a conflict, only
// one of them ever being in play; a chord is reported where some focus a
// user can reach makes two claims answer at once.
//
// "A focus a user can reach" is wider than the tab chain, and saying so is
// not pedantry: a `Qt::ClickFocus` field named by a `&Notes` label is no tab
// stop, `Alt+N` focuses it, and claims that answer only there were invisible
// to this until 8.184. Tab stops, a click, and the buddy of every mnemonic,
// whatever its focus policy.
QVector<QPair<QKeySequence, QStringList>> shortcut_conflicts(QWidget *scope);

// The chords `scope` answers, with a label each, ready for the line practice
// 8 of `doc/keyboard-first.md` asks every terminal application to draw: a
// status bar, a `?` page, a footer of hints. It is the APPLICATION's half of
// that list, `keyboard_conventions_help()` being this library's half, and the
// two concatenate.
//
// It is a view over the same enumeration `shortcut_conflicts()` reports on,
// which is the point rather than an implementation note: a help line and a
// conflict report that walked the tree separately could describe different
// programs, and the line is the one a user believes.
//
// What the enumeration already does, and an application walking its own
// actions would have to remember: a disabled action or shortcut is left out,
// because a key that does nothing is worse in a help line than an absent one;
// one whose OWNER WIDGET is hidden or disabled is left out for the same
// reason, since the page of a QStackedWidget you are not on cannot answer --
// and a CLOSED MENU is not that case, a menu action's shortcut firing here as
// it does on the desktop; an action reached through both a menu and a toolbar
// is one row; and another window's `Qt::ApplicationShortcut` claims are IN,
// because they answer here.
//
// Two things are deliberately absent. Mnemonics are not chords and are
// already drawn underlined on the control itself, so a list of them is a
// second copy of what the screen says. And the conventions are not repeated:
// ask for those separately, so an application that has taken some of them can
// drop those rows with `conventions_shadowed()` before it prints.
//
// The order is the order the application declared its actions in, which is
// usually its menu order -- not sorted, because a hints line that reshuffles
// is one a user cannot learn.
QVector<QPair<QString, QString>> shortcut_help(QWidget *scope);

// The chords in `scope` a terminal cannot deliver unambiguously, with a label
// each -- the bindings a user will press and not reach, on any terminal that
// does not speak the kitty keyboard protocol.
//
// TWO KINDS, and the second is the one worth the function. A shifted control
// chord is UNSENDABLE: a control byte is one of 32 values and carries no
// shift bit, so `Ctrl+Shift+C` arrives as `Ctrl+C` or not at all and the
// binding is silently unbound. The other six are SENDABLE and mean
// something else, the byte an ASCII keyboard produces for them being a key in
// its own right:
//
//     Ctrl+I      0x09  Tab          Ctrl+[  0x1b  Escape
//     Ctrl+M      0x0d  Return       Ctrl+H  0x08  Backspace
//     Ctrl+J      0x0a  Line feed    Ctrl+@  0x00  Ctrl+Space
//
// `Ctrl+Space` and `Ctrl+@` have one byte between them, 0x00, and it is read as
// the one people press: completion in an editor, a row marked in a list.
//
// Measured: a tab byte reaches this library as `Key_Tab` with no ctrl on it
// at all, so nothing downstream can tell it from a real `Tab`.
// `shortcut_conflicts()` cannot see it either -- to Qt those are two
// different key sequences, which they are right up until the wire, and that
// is the gap this fills.
//
// IT DOES NOT ASK THE TERMINAL, deliberately. The report is meant for a
// headless test, where there is no terminal to ask and the answer would be
// about the machine the test ran on rather than about the program. Assert it
// empty; where an application requires the protocol and says so, its own
// exception is a better record than a report that quietly agreed.
//
// A chord is named once however many owners claim it, and an action carrying
// two ambiguous sequences is named twice, which is the rule `shortcut_help()`
// uses and for the same reason: both answer, and a reader needs both.
QVector<QPair<QString, QString>> ambiguous_chords(QWidget *scope);

// Every report above that should be EMPTY, asked at once, as (question, what
// it found). Empty is a clean window, and each row names the question that
// produced it so a failure says which one without the caller enumerating any.
//
//     QVERIFY(Qtty::audit(&window).isEmpty());
//
// NOT a tenth question and not in the guide's table: it is the other nine
// run together. `keyboard_reachable()` is left out because it is the one
// asserted NON-empty -- a window with no controls would otherwise pass this
// by having nothing to report, which is the vacuous pass the whole set exists
// to avoid.
//
// IT EXISTS BECAUSE THE HAND-WRITTEN LIST DRIFTS, measured in this tree
// twice. The project's own example asserted eight reports while the guide
// said nine, the ninth having been added to the page and not to the block;
// and adding a tenth meant editing every place that enumerated them. An
// application's test is the same shape with nobody to notice, so the
// enumeration lives here -- in the file a new question is added to anyway.
//
// The guide's table still lists them one by one, and that is deliberate: a
// reader learns what is being asked from the table, and writes this in the
// test.
QVector<QPair<QString, QString>> audit(QWidget *scope);

// Which of those rows this window has taken back, and who took them.
//
// `keyboard_conventions_help()` has no scope to ask, so it promises what the
// library answers to -- and an application that binds `Ctrl+K` to Insert Link
// or `F6` to a panel of its own has removed that convention from its own
// window while still showing the row. Measured, with the conventions on: a
// `Ctrl+K` action fires and the line is left whole, and an `F6` action fires
// instead of the window moving. So the list is a true statement about the
// library and a false one about that window, which is the failure the help
// function exists to prevent, arriving from the side it cannot see.
//
// Keyed by the row as `keyboard_conventions_help()` spells it, so a status
// bar can strike out or drop exactly the row it would otherwise show. Empty
// when nothing is shadowed, which is what a test asserts.
//
// EVERY CHORD-SHAPED ROW, which now includes `Enter` and `Up/Down`. This
// used to exclude them, on the grounds that they answer only where the
// focused widget ignored the key, so a widget wanting them is not shadowing
// a convention but the case the conventions were written to yield to. That
// sentence is true and is about another mechanism: this report reads
// SHORTCUT CLAIMS rather than widgets accepting keys, and a claim is matched
// before the widget is offered anything -- so a `QShortcut` on `Return` takes
// `Enter` away from the focused button exactly as one on `Ctrl+K` takes the
// readline kill. The same reasoning would have excluded `Ctrl+A/E`, which
// answer only where a caret is and were always reported.
//
// `Alt+letter` is the one row with no chord to compare a claim against: the
// letter is whatever a tab, a mnemonic or a buddy label carries, so it is a
// family rather than a chord. `mnemonic_conflicts()` answers it per letter,
// in far more detail than a row could carry. A check asserts that partition
// -- every row this list shows has a chord behind it or is that family -- so
// a row added to one and not the other cannot pass unnoticed.
QVector<QPair<QString, QStringList>> conventions_shadowed(QWidget *scope);

// The buttons in `scope` that only a pointer can press: visible, enabled,
// and reached by no key at all -- not by Tab, not by a mnemonic, and not by
// any chord that would fire the action they carry.
//
// The population is `QAbstractButton` and `QSplitterHandle` -- Qt's own words
// for a control you click and one you drag, rather than a judgement about
// which widgets matter -- plus a `QHeaderView` that is showing a sort
// indicator, which is the one case where the thing a pointer acts on is a
// SECTION rather than a widget. Nothing sorts a column from the keyboard,
// in this library or in Qt: `QHeaderView` has four mouse handlers and no
// `keyPressEvent` (8.203). Resizing and reordering columns are pointer-only
// too and are deliberately not named -- they change how the data looks
// rather than which data is shown, and naming every header in every
// application makes a report nobody reads.
//
// AND A `QLabel` CARRYING AN ANCHOR, which is the fourth kind and the one
// that makes this list worth stating: there the thing a pointer acts on is
// not a widget at all. Qt gives every label `LinksAccessibleByMouse`, so
// the anchor rather than the flag is the predicate -- a label holding a
// link and lacking `LinksAccessibleByKeyboard` is named, and one that has
// it is a tab stop already and is not. Nothing on screen tells the two
// apart: both draw the link underlined and coloured (8.207).
//
// FOUR KINDS, and that is asserted rather than described. A check builds
// one pointer-only instance of each, requires the result to hold exactly
// those four, and counts the places the function appends against the kinds
// this paragraph names -- so a fifth kind added to the code without a
// sentence here reddens the suite instead of leaving an installed header
// that understates what an application will be handed. This paragraph said
// three for the five days after the fourth landed, and the guide's API
// reference said one for six -- while its practice 4, which is prose
// rather than reference, had them all along.
//
// The subtraction is the part an application cannot write for itself: a
// toolbar button holds an action whose mnemonic and shortcut reach it while
// the button itself is `Qt::NoFocus` and in nobody's tab chain, so a sweep
// over the focus chain alone reports it pointer-only and is wrong.
//
// THREE OF QT'S OWN CONTROLS ARE EXCLUDED, all for one reason: the question
// is whether the ACTION has a key, not whether the widget does, and naming
// these puts findings in every application that nobody can act on. A line
// edit's clear button (`Ctrl+U`, or `Ctrl+A` then `Delete`); a
// `QCalendarWidget`'s four navigation buttons (`PageUp` and `PageDown` step
// the month, the arrows the day); and a table's corner button (`Ctrl+A`
// selects exactly what clicking it selects, measured as nine cells of nine
// either way). Each is matched by something public -- Qt's own action name,
// an ancestor, a parent -- never by a private class name, since a rename
// would take the exclusion away silently.
//
// TWO LIMITS. A `QShortcut` wired straight to a button's `click()` is
// invisible -- Qt publishes no way to ask what a connection reaches -- so
// that button is named although a key does reach it; a mnemonic or a
// `QAction` says the same thing in a form this can see. And the scope itself
// is not examined, only what is inside it.
//
// Practice 4 of `doc/keyboard-first.md` is "never let an action be reachable
// only by pointer", and this is how an application asserts it. Empty is the
// answer to assert -- with the caveat that Qt breaks the practice on the
// application's behalf in two places (8.159), so a closable tab or a dock
// widget puts Qt's own buttons in the list until the application gives the
// same action a key. A `QToolBox` is the third such container and the one
// with a better remedy: its section headers are `Qt::NoFocus` and no key
// opens a shut section, and giving them `Qt::TabFocus` makes the widget
// work end to end rather than duplicating its action elsewhere.
QVector<QWidget *> pointer_only(QWidget *scope);

// Consecutive tab stops that go BACKWARDS against the reading order: each
// pair is a widget and the one Tab reaches after it, where the second sits
// above the first, or level with it and to its left.
//
// Practice 3 of `doc/keyboard-first.md` is "make the tab order the reading
// order", and it is the one piece of advice there with nothing to check it:
// Qt's order is construction order, which is usually right and silently
// stops being right when somebody inserts a widget into a layout. On a
// terminal that order is the only one a user experiences -- there is no
// glancing across to the field they wanted.
//
// GOING UP AND TO THE RIGHT IS NOT AN ANOMALY, because that is how a
// side-by-side layout is meant to be walked: down one column, then up to the
// top of the next. Qt's own `QFontDialog` does exactly that, and without the
// exception it was the only false report in the corpus this was measured
// against -- five of Qt's dialogs, a wizard, two panels, a tab widget and a
// form, all clean, with a form whose second row was inserted after the third
// reported correctly.
//
// Only pairs that share an immediate parent, since a walk leaving one
// container for the next says nothing about either one's order.
QVector<QPair<QWidget *, QWidget *>> tab_order_anomalies(QWidget *scope);

// The widgets whose words only a hover reveals: a tool tip, no status tip.
//
// Practice 7 of `doc/keyboard-first.md` is "do not depend on hover or
// tooltips": a tool tip pops only where a pointer rests, so whatever it says
// cannot be got at by any means a keyboard offers. A status
// tip can: with the conventions on it follows FOCUS, and a `QMainWindow`
// shows it with no code at all.
//
// NOT the icon-only buttons, whose tip this library already draws AS the
// label (8.8) -- those hide nothing. Measured, that exclusion is what keeps
// the answer usable: `QFileDialog`'s six navigation buttons are all tip-only
// and all of them are labels here, so without it every file dialog would
// report six findings nobody can act on.
//
// A tool tip that merely repeats a label is still named, because the library
// cannot tell a repeat from an elaboration and the remedy is one line
// either way. And where the widget cannot take focus at all, a status tip on
// IT will not show -- the words belong in its label, or on the control the
// user will be standing on.
QVector<QWidget *> hover_only(QWidget *scope);

// The controls that look the same focused and unfocused: rendered once with
// the focus on them and once without, and identical inside their own
// rectangle -- glyphs, attributes and colours, since focus here is usually
// spelled with an attribute rather than a glyph.
//
// Practice 10 of `doc/keyboard-first.md` is "in a custom widget, draw your
// own focus mark", and it is a trap rather than advice: `hasFocus()` is
// permanently false here, so a widget that asks Qt whether it has focus
// draws nothing, on the terminal only, with no error anywhere. The ten Qt
// controls this library's own suite sweeps all pass -- button, line edit,
// check box, radio, combo, spin box, slider, list, tab widget, scroll bar
// -- and the ones that fail are the ones somebody wrote.
//
// WIDGETS THAT EDIT TEXT ARE NOT NAMED. They show focus with the terminal's
// own cursor, which is placed on whatever sets `WA_InputMethodEnabled` --
// the same attribute practice 11 asks a custom text widget to set, and the
// same one this library already keys the quit keys on. A line edit draws no
// mark and needs none.
//
// IT MOVES THE FOCUS while it looks, and puts back the widget and the
// library's own record of it. An application whose focus handlers do work
// will see that work happen, which is why this belongs in a test rather than
// in a frame loop.
QVector<QWidget *> focus_invisible(QWidget *scope);

// The widgets a style sheet is drawing, whether the sheet is on the widget,
// on something above it, or on the application.
//
// Practice 12 of `doc/keyboard-first.md` is "do not put a style sheet on a
// control", and it is a trap: Qt's style-sheet machinery takes drawing over
// from the application style, and qtty's cell drawing IS the application
// style, so a sheet replaces it. A styled push button still takes `Enter`
// and still shows focus, and nothing on screen says it is a control.
//
// ASKS THE WIDGET'S STYLE, not its styleSheet(). A sheet set on a parent or
// on the application cascades, and a widget it reaches reports an empty
// `styleSheet()` of its own -- measured, a QLineEdit inside a group box
// with a sheet on the box. What changes in every case is `style()`, which
// becomes Qt's QStyleSheetStyle; that is the thing actually deciding the
// drawing, so it is the thing asked. By class name, because
// QStyleSheetStyle is private to Qt and is not a QProxyStyle in Qt 6 --
// there is no base to walk to.
//
// NO CLASS IS EXCLUDED, and that is a measurement rather than a shortcut.
// A list of "the controls a sheet harms" was attempted and the data refused
// it: under one `padding: 1px` rule a push button, a spin box, a progress
// bar and a group box all drew differently while a check box, a radio
// button, a line edit, a combo box, a slider, a label, a frame and a plain
// widget did not -- and the group box changed for the BETTER, gaining a
// frame. Which widgets a sheet costs depends on the sheet and the widget
// together, so no static list answers it.
//
// It over-reports by design and costs nothing to satisfy, because the
// remedy is the same for every row: set the sheet only where it belongs,
//
//     if (!Qtty::is_tui_active()) setStyleSheet(...);
//
// which empties the list in one edit rather than widget by widget.
QVector<QWidget *> sheet_styled(QWidget *scope);

// ---------------------------------------------------------------- InputRouter
// Owns everything Qt's platform layer would normally own (measured F3/F4):
// the shortcut table (synthetic keys never reach QShortcutMap), focus
// (no window ever activates), popup/modal routing, and popup attribute
// stamping via a global event filter.
class StandDown;                                     // src/runtime/stand_down.h
class InputRouter : public QObject, public ITerminalEventSink {
public:
	explicit InputRouter(QWidget *window);
	~InputRouter() override;

	// ITerminalEventSink
	void on_key(const KeyEvent &) override;
	void on_mouse(const MouseEvent &) override;
	void on_paste(const QString &) override;
	void on_resize(QSize cells) override;
	// Named, because the name is the fix: it records the state that
	// Qtty::terminal_focused() answers with and the focus mark is drawn
	// from, and an unnamed parameter is how it came to be discarded.
	void on_focus_change(bool focused) override;
	// The terminal has gone, so there is nothing left to draw on and nothing
	// to type into. Quits unconditionally: it is NOT a quit key, and none of
	// the things that can take a quit key away -- set_quit_keys(), a text
	// field holding Ctrl+C, the readline binding holding Ctrl+D -- may take
	// this, because what it reports is not a chord anybody pressed.
	void on_terminal_lost() override;

	// Keys that quit the application (default: Ctrl-C, Ctrl-D).
	void set_quit_keys(const QVector<KeyEvent> &);

	// Visible popup stack in z-order, maintained by the stamping filter.
	QVector<QWidget *> popups() const;
	// The subset of those that can own keys: not a tooltip, not a window
	// the application declared transparent for input. The compositor draws
	// popups(); input asks this one (8.195).
	QVector<QWidget *> input_popups() const;
	// The drawn layer, if any, that defers its keys to the widget being
	// edited -- a QCompleter's list. Navigation goes to it, text to the
	// editor; see the implementation for why neither alone works.
	QWidget *deferring_layer() const;

	// The widget key events target right now (popup > modal > window focus).
	// Nothing outside the active modal is ever returned: section 8.3 requires
	// input outside activeModalWidget() to be dropped before dispatch, and
	// there is no window manager to enforce it.
	QWidget *key_target() const;

	// True for a layer the popup stack owns -- Qt::Popup or Qt::ToolTip. The
	// Compositor asks the same question, so it is answered in one place: a
	// window the router tracks must not also be drawn by the top-level walk.
	static bool is_popup_layer(const QWidget *);

	bool eventFilter(QObject *, QEvent *) override;   // popup stamping + tracking

	// Set by FrameScheduler: called after each handled input batch.
	std::function<void()> frame_requested;

	// Set by exec() to the backend's set_key_releases(): asks the terminal
	// to report key releases, or to stop, and answers whether it will.
	// Called when the key target starts or stops wanting them -- a widget,
	// or something above it, with the dynamic property "qtty.key_releases"
	// set true. Unset, every key is a press with a release made up after
	// it, which is what a terminal without the kitty protocol gets anyway.
	std::function<bool(bool)> key_releases;
	// Ask, or stop asking, as the key target now wants. Called by itself on
	// every focus change and key; exec() calls it once after setting
	// key_releases, the window's first focus having been given before the
	// router existed.
	void sync_key_releases();

	// Set by exec() to the backend's set_pointer_motion() and to what tells
	// how far behind things are: the terminal, or the last frame's own time.
	// start_hover() then asks for the pointer's moves, unless QTTY_HOVER or
	// Qtty::set_hover() says not to.
	std::function<bool(bool)> pointer_motion;
	std::function<int()> lag_ms;
	void start_hover();

	// Where the Compositor has scrolled the ROOT layer, in cells. Set by
	// compose(); a click carries a screen position and the root may not be
	// drawn at the screen's origin, so the two have to agree about the offset
	// or every press lands on the wrong widget.
	void set_root_scroll(QPoint cells);

	// Which window keys and clicks go to, when the application has more than
	// one. Set by the Compositor this router was handed to, from
	// Qtty::set_current_window() and next_window()/previous_window().
	//
	// AN APPLICATION CALLS THOSE, NOT THIS. Moving input without moving what
	// is drawn is precisely the defect this exists to fix -- keys arriving in
	// a window the user cannot see -- and calling this directly reintroduces
	// it from the other side.
	void set_input_window(QWidget *);

	// How many keys have arrived, which is how the compositor knows that
	// somebody is using the window's focus rather than only looking at it.
	quint64 keys_seen() const { return keys_seen_; }

private:
	quint64 keys_seen_ = 0;
	// Real key releases (key_releases above). `releases_on_` is what the
	// backend last answered; `held_` maps each key pressed while it was on
	// to the widget its press went to, which is where its release goes --
	// and where a made-up one goes when the focus leaves, the terminal
	// loses focus, or the flags come off, since the real one will not come.
	bool releases_asked_ = false, releases_on_ = false;
	// With the key code its press was delivered with, which its release must
	// carry too: the terminal names the key and the widget the character.
	QHash<int, QPair<QPointer<QWidget>, int>> held_;
	void release_held();
	void publish_key_releases();
	bool match_shortcut(const KeyEvent &);
	// The chords typed so far of a shortcut that has more than one, as
	// "Ctrl+K, Ctrl+C" has. Empty at any other time.
	QVector<int> begun_;
	bool readline_edit(const KeyEvent &);
	// Alt-<letter> against the `&` markers in action text (section 17.2). A
	// separate matcher because a mnemonic is not a shortcut: it carries no
	// Qt::Key at all -- a terminal sends ESC then the letter -- and it opens
	// a menu where a shortcut triggers an action.
	bool match_mnemonic(const KeyEvent &);
	void deliver_key(QWidget *target, const KeyEvent &);
	// Whether the last key deliver_key() sent was taken by anything.
	bool key_taken_ = false;
	// An Escape nothing had a use for: exit_dialog() in application.h.
	void unused_escape();
	void leave_program();
	// The widget tree input is allowed to reach: the active modal if there is
	// one, else the window (section 8.3).
	QWidget *input_scope() const;

	// A QPointer, because THIS ROUTER OUTLIVES ITS WINDOW AND POSTS WORK
	// FROM INSIDE THAT WINDOW'S OWN DESTRUCTOR.
	//
	// Deleting a visible widget sends QEvent::Hide -- measured, to the
	// QWidgetWindow, the widget and each visible child -- so the focus
	// repair in eventFilter() fires while the window is being destroyed
	// and posts a queued call to this router. The call is delivered on
	// the next pass of the event loop, by which time the window's memory
	// is gone, and `input_scope()` handed the lambda the freed pointer:
	// heap-use-after-free at input_router.cpp:406, on the 40 bytes of a
	// QWidget, caught by the sanitized suite.
	//
	// QCoreApplication::removePostedEvents() does not reach it, and the
	// reason is worth stating rather than rediscovering: it is keyed on
	// the RECEIVER, and the receiver is this router, which is perfectly
	// alive. What died is a widget the receiver points at, and Qt has no
	// way to know that. The lambda's own captures were QPointers already;
	// the one pointer it did not have to capture, because it came in
	// through `this`, is the one that dangled.
	//
	// The quieter half is the reason every other widget this class
	// remembers is a QPointer too, and is the argument grid_style.cpp
	// makes about its own focus record: Qt reuses heap addresses, so a
	// new window landing where the old one was compares EQUAL to `win_`
	// in the ownership tests scattered through input_router.cpp -- the
	// `p == win_` walks that decide which router answers a Hide or a
	// Show -- and a dead router would start answering for somebody
	// else's window. A crash is the loud version of that; the silent
	// version is worse, and the regression fixture caught it happening
	// on the first run.
	//
	// So a router whose window is gone has no input scope, and everything
	// that needs one does nothing. See input_scope() and the guards at
	// the top of on_key(), on_mouse(), on_paste() and on_resize().
	QPointer<QWidget> win_;
	// The window the compositor is drawing, once it has said so. Null until
	// then, which means win_: a router with no compositor -- a test's, over
	// its own window -- keeps the window it was built with.
	QPointer<QWidget> cur_;
	QVector<QPointer<QWidget>> popups_;
	// Who had the focus before F10 put the menu bar into keyboard mode.
	// Qt remembers this itself and restores it when the bar leaves that
	// mode -- from QApplication::focusWidget(), which is permanently null
	// here, so it remembers nothing and the bar keeps the focus after the
	// menu closes. See the F10 branch in on_key().
	QPointer<QWidget> before_menu_bar_;
	QVector<KeyEvent> quit_keys_;
	// The widget a press grabbed, held until the release (section 5.5). A
	// QPointer because a press can destroy its own target -- a button that
	// closes a dialog -- and the release then arrives for a widget that is
	// gone.
	//
	// A HANDOVER ALSO ENDS IT, because the release is not coming: kLeave
	// turns mouse reporting off, so a button held while the terminal is
	// somebody else's has its release delivered to the shell. Cleared
	// through the internal fan-out in src/runtime/handover.h rather than by
	// anything public -- a friend declaration and a private method add no
	// API, which is what section 0b's row on this deferred for.
	QPointer<QWidget> grab_;
	void forget_mouse_state();
	friend void forget_mouse_state();
	void give_focus(QWidget *target, const QPoint &pos, Qt::FocusPolicy how);
	friend class Compositor;                    // input_scope(), for the focus
	// The widget the pointer is over, so that Enter and Leave can be sent
	// when it changes. The platform layer normally does this -- the same
	// reason the right-press context menu is synthesised here -- and without
	// it QWidget::underMouse() is permanently false and no application's
	// enterEvent() or leaveEvent() ever runs.
	QPointer<QWidget> hovered_;
	QPoint root_scroll_;
	void update_hover(QWidget *now, const QPoint &screen);
	// The highlight and the tool tip of the pointer resting somewhere, which
	// end with a key, a press, the terminal losing focus, and standing down.
	void rest_on(QWidget *target, const QPoint &pos, const QPoint &screen);
	void end_rest();
	bool motion_on_ = false;
	std::unique_ptr<StandDown> hover_cost_;
	QTimer tip_wait_, hover_again_;
	QElapsedTimer hover_clock_;
	QPointer<QWidget> tip_for_;
	QPoint tip_pos_, tip_screen_, rest_cell_ = QPoint(-1, -1);
	// The last press, for recognising a double click. The platform layer
	// does this too, from QApplication::doubleClickInterval(); with no
	// platform, QWidget::mouseDoubleClickEvent() never ran anywhere.
	QElapsedTimer since_press_;
	QPoint last_press_cell_ = QPoint(-1, -1);
	int last_press_button_ = 0;
};

// ----------------------------------------------------------------- Compositor
// Walks QApplication::topLevelWidgets() in z-order into one CellBuffer
// (section 5.4 step 3), then stacks activeModalWidget() and the popups on top
// as section 8.1 asks -- explicitly, rather than trusting window flags. Layers
// are kept inside the terminal rectangle: an anchored one (menu, drop-down,
// tooltip) flips to the other side of its anchor, everything else slides.
// Placements and the cursor position (section 5.5) are collected as it goes.
class Compositor {
public:
	Compositor(QWidget *window, InputRouter *router);
	// Takes the window tab strip down with it. The strip is a property of a
	// composed FRAME, and its record is a file static that InputRouter reads
	// on every press -- so without this it outlived the compositor that drew
	// it and a later press in row 0, in a test or a second phase of a
	// program, was read as a tab selection for windows nobody is showing.
	~Compositor();
	void compose(CellBuffer &out);                        // fills out + out.images
	// design.md section 7's small-terminal policy, first half, on the ROOT.
	// Public so the behaviour can be exercised without a terminal; compose()
	// calls it, and calls it again for whichever layer owns input.
	void apply_priority(int cols, int rows);
	std::optional<QPoint> cursor_cell() const;             // after compose()
	// And what shape the caret there should be, decided by the same pass
	// and for the same widget. Hidden exactly when cursor_cell() is empty,
	// so the two are one answer read two ways and cannot disagree.
	CursorShape cursor_shape() const;                      // after compose()

private:
	// What section 7's policy remembers about ONE layer. It belongs to the
	// layer that owns input rather than to the root: a modal owns input while
	// it is up (section 8.3), and two layers cannot share either half of this
	// without one of them scrolling to the other's focus or showing widgets
	// the other hid.
	struct Layer {
		// Where the layer is scrolled to, in cells. A layout refuses to
		// shrink below its minimum, so on a terminal smaller than that the
		// layer keeps its size and the frame simply stops -- measured on a
		// nine-cell dialog in a six-row terminal, which showed six fields and
		// neither the last two nor the button that closes it. design.md
		// section 7 names the policy: drop the optional widgets, then scroll.
		// This is the second half, which needs no annotation from the
		// application.
		QPoint scroll;
		// Whether the focus is followed yet, and the keys that had arrived
		// when this layer was first composed. See focus_is_in_use().
		bool following = false;
		std::optional<quint64> keys_at_first;
		// The widgets THIS pass hid, so that growing the terminal back shows
		// exactly those and no others. A widget the application hid for its
		// own reasons must stay hidden, and it is not in here.
		QVector<QPointer<QWidget>> dropped;
		// What that was decided on: see apply_priority().
		struct Asked {
			QSize term, least;
			const QWidget *focus = nullptr;
			QVector<QSize> without;         // the hidden ones' own needs
			bool operator==(const Asked &o) const {
				return term == o.term && least == o.least && focus == o.focus
				       && without == o.without;
			}
		};
		std::optional<Asked> asked;
	};

	void apply_priority(QWidget *layer, Layer &state, int cols, int rows);
	// Section 7's second half for one layer: move `state.scroll` so that the
	// layer's focused widget is inside a cols x rows terminal.
	void follow_focus(QWidget *layer, Layer &state, int cols, int rows);
	bool focus_is_in_use(QWidget *layer, Layer &state) const;

	// Where a popup asked to be, and where compose() last put it. A popup is
	// MOVED to the position it is drawn at rather than drawn at an offset --
	// InputRouter::on_mouse() hit-tests it against its own geometry() -- so
	// its geometry stops being the position it was opened at, and an offset
	// applied to that geometry a second time would compound rather than
	// replace. `anchor` is the answer to "where does this belong"; `placed` is
	// how a popup that moved ITSELF is told apart from one compose() moved.
	struct PopupPlace { QPoint anchor, placed; };

	Layer root_;
	// Which window root_ describes. The drawn window can change under a
	// window switch, and a layer's scroll and dropped-widget list are that
	// layer's own -- see the same pair for modals and popups below.
	QPointer<QWidget> root_layer_;
	// The modal that owns input, and the state the policy keeps for it. Reset
	// when the layer changes, because what one layer hid must not outlive the
	// reason for hiding it.
	QPointer<QWidget> input_layer_;
	Layer input_;
	// The same pair for the popup stack, whose top owns input above any modal
	// (section 5.5's routing order).
	//
	// A menu taller than the terminal is section 7's hardest case and is NOT
	// a trap, which this said it was. Qt will not paginate one -- the
	// offscreen QScreen is 800x800, so it never decides the menu is too tall
	// -- and section 7's scrolling carries it instead. Measured on a
	// forty-item menu forty-two cells tall in a twenty-four row terminal:
	//
	//     before any key   item-00 .. item-22
	//     after 35 Down    item-11 .. item-34
	//     after 40 Down    item-16 .. item-39
	//
	// so the selection stays on screen, the last item is reachable, and
	// Escape closes it.
	//
	// What this used to say was that such a menu "cannot be Tabbed away
	// from". That is TRUE -- Qt menus ignore Tab, and the measurement above
	// confirms the menu is still open after one -- and it is the wrong
	// sentence, because Tab is not how anybody leaves a menu and the two
	// facts that decide whether a user is stuck were both absent. A true
	// statement that characterises the situation wrongly reads as a
	// limitation nobody should try to fix.
	QPointer<QWidget> popup_layer_;
	Layer popup_;
	// The effects that are off while this draws the program (effects.h).
	QVector<QPointer<QGraphicsEffect>> effects_off_;
	QHash<QWidget *, PopupPlace> popup_place_;
	// The same for the modals, and whether the place is this compositor's
	// own. A dialog Qt positioned against its fictional 800x800 screen is
	// centred in the terminal instead; one the application moved is left
	// where it was asked to be, as far as the terminal has room for that, and
	// an entry is made anew the moment its dialog's geometry stops matching
	// what was written here.
	struct ModalPlace { QPoint anchor, placed; bool ours; };
	QHash<QWidget *, ModalPlace> modal_place_;
	// A QPointer, for the reason InputRouter::win_ is one: EXEC() BUILDS THE
	// THREE OF THEM OVER THE SAME BORROWED WINDOW, and the router was the only
	// one of the three that survived losing it (8.237, 8.246).
	//
	// The loud half. compose() reaches this pointer on every frame an
	// UpdateRequest asks for -- collect_window_tabs(win_), which asks
	// is_compositable() and so w->isVisible(), and the `w == win_` test in the
	// composite walk. The null test collect_window_tabs() already carried
	// reads as a guard and is not one: a FREED pointer is not a null pointer,
	// it passes `if (root && ...)` and is then dereferenced.
	//
	// The quiet half, which is worse and is the reason a null test bolted onto
	// compose() would not have done. Qt reuses heap addresses. A modal built
	// where the old window stood compares EQUAL to a raw win_, so the composite
	// walk's `w == win_ || !is_compositable(w)` skips it -- and a modal that is
	// skipped there is never appended to `modals`, so nothing draws it and
	// nothing frames it. It is up, it owns input, and the terminal does not
	// show it. Measured on the first run of the fixture in suite_runtime.cpp:
	// glibc handed the 40 bytes straight back, and the dialog vanished from a
	// frame it had every right to be in. The popup pass reaches the same
	// pointer a second way -- `pop->parentWidget()->window() == win_` decides
	// whether the root's scroll offset applies -- so a reused address also puts
	// somebody else's menu at the wrong offset.
	//
	// So a compositor whose window is gone draws no root layer: compose()
	// returns having produced nothing once `base` is null, and the identity
	// tests go false rather than matching whoever moved in.
	QPointer<QWidget> win_;
	InputRouter *router_;
	std::optional<QPoint> cursor_;
	CursorShape cursor_shape_ = CursorShape::Hidden;
	// Which caret a focused widget asks for. Static and private: it reads
	// the widget and nothing else, and the way to ask it anything from
	// outside is compose() then cursor_shape(), which is what an application
	// gets. A suite calling this directly would be testing the helper
	// through the same function the caller uses and could not see a wrong
	// caller at all -- the one defect worth guarding here being that nobody
	// consults it.
	static CursorShape shape_for(QWidget *fw);
};

// ------------------------------------------------------------- FrameScheduler
// Coalesces frame production (section 5.4): renders through the Compositor at most
// once per interval, diffs, presents. Frames are requested by the router
// after input and by a global UpdateRequest watcher; a coarse idle tick
// catches timer-driven model updates, within a tenth of a second while the
// program's widgets get events and within a second once they get none.
class FrameScheduler : public QObject {
public:
	FrameScheduler(ITerminalBackend *backend, Compositor *compositor, QWidget *window);
	// What the PIXEL path has to repaint, which is not the cell diff.
	// Anything composited OVER the cells -- an overlay, a placement -- that
	// MOVES changes pixels under cells that did not change, so the region is
	// the diff united with those rectangles from before and after. Passing
	// the cell diff straight through looks correct, compiles, and leaves a
	// ghost wherever one of them moved.
	//
	// `was` and `now` are both kinds together. Overlays needed new state
	// (`prev_overlays_`); placements did not, because `prev_` is the previous
	// CellBuffer and carries its own images.
	//
	// Static and public so it can be tested without a frame loop: the union
	// is the part that can be wrong, and the wiring is one call.
	static QRegion pixel_damage(const QRegion &cells,
	                            const QVector<QRect> &was,
	                            const QVector<QRect> &now);

	void request_frame();                                   // coalesced
	// How long the last frame took to compose and send, told once.
	int take_frame_ms() { return std::exchange(last_frame_ms_, 0); }
	void render_now();                                      // immediate (initial frame)
	// Forget what the terminal is showing and draw the next frame whole.
	// `Qtty::redraw()` is the spelling an application reaches; this is the
	// member it calls, and it is public for a frame loop that holds its own
	// scheduler.
	void redraw();
	bool eventFilter(QObject *, QEvent *) override;        // UpdateRequest watcher

	// How long a burst of damage is coalesced before a frame goes out, in
	// milliseconds. design.md section 5.4 has described this as
	// "configurable" since it was written, and section 11 goes further --
	// "16 ms local, 50 ms over ssh; FrameScheduler coalesces to whichever
	// applies" -- while the number was a bare literal in one expression with
	// nothing able to reach it.
	//
	// 0 is legal and means "as soon as the event loop comes back", which is
	// what an application driving its own loop may want; the coalescing is
	// then only what the loop itself merges. Negative is refused rather than
	// clamped, because a caller passing one has made a mistake and a silent
	// 0 would hide it.
	void set_frame_interval(int ms);
	int frame_interval() const { return frame_ms_; }

	// Deregisters from the process-wide list Qtty::set_frame_interval()
	// walks. Declared because the list holds raw pointers and a scheduler
	// that outlived its entry would be written through -- the same
	// bookkeeping InputRouter does for the quit keys.
	~FrameScheduler() override;

private:
	ITerminalBackend *backend_;
	Compositor *comp_;
	// A QPointer, and of the three objects exec() builds over the caller's
	// window this is the one that needs no application action at all to reach
	// the fault (8.237, 8.246).
	//
	// The constructor starts `idle_` at 100 ms and NOTHING EVER STOPS IT. So
	// once the window is destroyed the next tick reads freed memory on its
	// own: no key has to arrive, no frame has to be asked for, nobody has to
	// close anything. The router needed a queued call delivered after the
	// destructor and the compositor needed an UpdateRequest; this one needs a
	// tenth of a second to pass. It is the worst of the three for exactly that
	// reason, and it is the least visible, because a timer firing into a dead
	// window looks like nothing at all until a sanitizer is watching.
	//
	// The window is the CALLER's -- exec(QApplication &, QWidget &) borrows it
	// -- so Qt::WA_DeleteOnClose on it, or an application that owns a second
	// window, destroys it while this scheduler is still running and still
	// filtering the application's events.
	//
	// A scheduler with no window asks for no frame: the tick returns rather
	// than guessing that an absent window is visible. See the lambda in the
	// constructor, which is the one place this is read.
	QPointer<QWidget> win_;
	// Declared after win_ so the initialiser list runs in declaration order;
	// -Wreorder is right that the two disagreeing is a trap waiting for
	// whoever adds a member that reads another.
	int frame_ms_;
	QTimer coalesce_;
	QTimer idle_;
	// The idle tick backs off while it finds nothing: 100 ms, doubled by
	// each tick whose frame was the one before it, to a second, and back to
	// 100 by the first event any widget gets. At a steady 100 ms a program
	// nobody had touched composed ten frames a second for as long as it was
	// left open: 8% of a core for a form, 21% for a still picture (8.826).
	static constexpr int kIdleSoonMs = 100, kIdleLateMs = 1000;
	void idle_soon();
	bool ticked_ = false;          // the frame being asked for is a tick's
	bool rendering_ = false;       // events seen now are the frame's own
	QElapsedTimer since_last_;
	int last_frame_ms_ = 0;
	static constexpr int kHeldMs = 20;
	bool holding_ = false;         // for a terminal that is behind
	std::unique_ptr<CellBuffer> prev_;
	// Where the overlays were last frame, in cells. Kept because nothing
	// else remembers it and pixel_damage() cannot be computed without it.
	QVector<QRect> prev_overlays_;
	// And which they were: the picture, where, and how high. An overlay that
	// is none of them different is on the screen already (8.826).
	struct ShownOverlay {
		qint64 picture = 0;
		QRect cells;
		int z = 0;
		bool operator==(const ShownOverlay &o) const {
			return picture == o.picture && cells == o.cells && z == o.z;
		}
	};
	QVector<ShownOverlay> shown_overlays_;
	// How many overlay ids the terminal is currently holding. Overlay ids
	// are indices into the z-sorted visible list, so when that list shrinks
	// the tail has to be deleted explicitly -- nothing about a smaller list
	// removes the placements the terminal already has.
	int live_overlay_ids_ = 0;
	// Handovers already acted on. Compared rather than cleared, so that this
	// scheduler reading the news cannot hide it from anything else that also
	// keeps a copy of the screen.
	int seen_handovers_ = 0;
	// The composited picture, kept between frames so only the damaged cells
	// have to be rasterised into it. Rasterising 200x60 measures 18.4 ms
	// against section 11's 16 ms budget, so on the software-composite path
	// the render is the cost and damage-limiting the TRANSMISSION saved none
	// of it. Discarded when the grid resizes or the terminal's background
	// moves, which are the two things that make every pixel in it wrong at
	// once -- the second being invisible until the backend learned to re-ask
	// the ground at a handover, and then permanent, because the fill is the
	// only thing that ever writes an undamaged cell.
	QImage pixels_;
	// The background `pixels_` was filled with, so that a ground which moves
	// is news. Kept beside the image rather than read back from it: a pixel
	// sampled out of the buffer has whatever was composited over it, and the
	// cell at 0,0 is the one an overlay is most likely to cover.
	//
	// Zero is a safe "never filled", not a colour: `qRgb()` sets the alpha
	// byte, so every ground this is ever compared against has 0xff in its
	// top octet and none of them can collide with it.
	QRgb pixels_ground_ = 0;
};

} // namespace Qtty
