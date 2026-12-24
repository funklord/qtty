// qtty/application.h -- L6 runtime entry points (section 5.6).
//
// Canonical usage (see example/chat/main.cpp):
//     decide frontend
//       -> Qtty::prepare_environment()   BEFORE QApplication
//       -> QApplication ctor
//       -> Qtty::setup(app)             BEFORE any widget (font + style)
//       -> construct shared widgets
//       -> Qtty::exec(app, win)  /  win.show(); app.exec()
#pragma once
#include <QWidget>
#include <functional>
#include "cell.h"
#include "backend.h"

class QApplication;
class QDialog;

namespace Qtty {

// Selects the offscreen platform and pins scaling. MUST precede QApplication.
void prepare_environment();

// Installs the cell-metric font and GridStyle. MUST precede widget
// construction: the shared UI derives its metrics from the application font.
//
// WHAT "MUST" MEANS HERE, measured rather than asserted, because the font
// enforcer (8.180) covers more of this than the rule implies. A window of
// ordinary widgets built BEFORE this call renders byte-for-byte the same as
// one built after: the enforcer puts the grid font back on every widget, and
// a layout measures at layout time, not at construction.
//
// What it cannot put back is a number somebody already wrote down. A widget
// that measures in its CONSTRUCTOR --
// `setFixedHeight(QFontMetrics(font()).height() * 2)` -- gets whatever font
// the application had at that moment. Measured: 17 px a row before this call
// against the grid's 19, so the widget fixes itself at 34 px where two rows
// are 38, and no later font change moves it. The rule is therefore real and
// its reason is narrow: call this first, and a constructor that measures is
// measuring the grid.
void setup(QApplication &app);

// The grid in the shape of the terminal's cell from the start, where the
// kernel knows it (TIOCGWINSZ on `terminal`). A run asks the terminal itself,
// and is told only after the program has built its windows: a widget that
// measured its font once, as a terminal view does, keeps the size it had then
// and leaves a row blank every few rows.
//
// Straight after setup(), and only where the program is going to run on that
// terminal: a snapshot keeps the font's own cell, whatever it is taken in.
// True where it changed the grid; false where there is nothing to go by, and
// then the run fits it as before.
bool fit_grid_to_terminal(int terminal = 1);

// QTTY_NO_TUI AND QTTY_NO_GUI ARE YOURS, NOT OURS, AND THE PREFIX IS WHY
// THIS PARAGRAPH EXISTS.
//
// The example builds three binaries from one source set by stripping code
// paths with `-DQTTY_NO_TUI` and `-DQTTY_NO_GUI`, and design.md section 16.4
// recommends the pattern. **This library neither defines nor reads either
// one.** They are ordinary conditionals in the application's own `main()`,
// around its own calls -- there is nothing here to switch off, because the
// terminal frontend IS these QWidgets and QtWidgets is linked either way.
//
// Said out loud because a consumer lost a build to it. netcfgd set
// `DEFINES+=QTTY_NO_GUI` and got a binary byte-for-byte identical to a plain
// one -- in its own words, "the variant existed in the compiler's arguments
// and nowhere else" -- and it had to add the conditionals itself. The macro
// carries the `QTTY_` prefix, which reads as a promise that something in
// here enforces it, and nothing does.
//
// So: if you want a one-frontend build, write the `#ifdef`s in your `main()`
// around `prepare_environment()`, `setup()` and `exec()`. A grep of your own
// sources for the macro is the check that it is doing anything at all.

// Write out any diagnostics that were held back while qtty owned the terminal,
// and stop holding them. setup() installs a message handler that buffers
// instead of writing when stderr is a terminal, because that terminal is the
// one the frame is on: a qWarning lands in the middle of the drawing, and
// nothing repaints over it because the cell plane never changed.
//
// It is called for you when the backend gives the terminal back. An
// application that takes the screen some other way can call it itself.
void flush_deferred_messages();

// The largest text, in bytes of UTF-8, that a copy will put on the terminal's
// clipboard. A copy is written whole or refused whole -- a truncated one the
// user believes went out is worse than none -- and a refusal cannot be seen
// from QClipboard, so an application that may copy something large asks this
// first and offers no Copy that cannot work. A bound qtty sets rather than
// one the terminal reports, so it answers the same before setup() and in a
// GUI build, where a copy goes to the desktop and this bound does not apply.
int clipboard_limit();

// Run `win` on `backend` until quit. The backend is L1's seam (section 5.1):
// a legacy adapter, termpaint, or NullBackend under test all drive the same
// runtime through it. This overload is what makes the seam real -- until it
// existed, exec() constructed an AnsiBackend on its own stack and no other
// backend could reach the runtime at all, which blocked Phase 1 and left the
// section 9 harness unable to use the backend it was specified in terms of.
int exec(QApplication &app, QWidget &win, ITerminalBackend &backend);

// Run `win` full-screen on the controlling terminal until quit. The
// convenience form of the above, on the built-in AnsiBackend.
int exec(QApplication &app, QWidget &win);

// Whether the event being handled was delivered by a loop that waits for the
// next one, exec()'s or a dialog's, and not by a program calling
// processEvents() in the middle of something. In the second case the program
// goes on only when the handler returns: a run started there, for a window that
// is shown meanwhile, never ends. For whoever starts one unasked, as qtty-run
// does; false before setup().
bool loop_is_waiting();

// Hand the terminal back for the duration of `body`, and take it again
// afterwards -- running an editor, a pager, or anything else that wants the
// screen. Returns false when there was no terminal to hand over, in which
// case `body` has still run: a program whose output is a pipe has nothing to
// suspend and its work should happen anyway.
//
// It exists because the pair it wraps could not be reached. backend.h has
// named this case from the start -- suspend() is documented as being for
// "SIGTSTP / shelling out" -- and both halves are pure virtuals on
// ITerminalBackend, which the public headers only ever CONSUME: exec() takes
// a backend and nothing hands one out, and the only concrete implementation
// an installed program gets is NullBackend, whose suspend() and resume() are
// empty. So the feature was implemented, carefully maintained, and callable
// by nobody.
//
// That is the same fault Qtty::capabilities() was added for, and this follows
// its answer rather than inventing one: a free function rather than a handle
// nobody is given.
//
// WHICH backend it acts on is where the two part company, and the difference
// is deliberate. This one asks who currently OWNS the terminal, because its
// return value is a claim that a screen was handed over and only ownership
// supports that claim -- a backend with no screen would make it a false one.
// capabilities() asks which backend is DRIVING the session first, and falls
// back to ownership; a terminal's cell size does not stop being true while a
// child has the screen. See 8.153: the two were one sentence in this comment
// for a while, and they are not one fact.
//
// Scoped rather than a suspend()/resume() pair, because the pair has a wrong
// way to use it and this does not -- the terminal comes back if `body`
// throws, and there is no way to forget the second call.
bool shell_out(const std::function<void()> &body);

// What the terminal qtty is driving turned out to be, as negotiated (section
// 5.7). Valid while a backend is driving -- under exec(), and equally in a
// frame loop an application runs itself, which has no exec() to ask and was
// answered "nothing known" until 8.153. A default-constructed Capabilities
// when neither is true, which reads as "nothing known" rather than as a
// claim.
//
// It exists because an application had no way to ask. Capabilities were
// reachable only through ITerminalBackend, and the convenience exec() builds
// its backend internally -- so every field on that struct was declared and
// unreachable from the seat an application sits in, which is section 7.4's
// own fault. The three fields the negotiation added made it three instances
// worse before this closed it.
//
// What an application does with the answer is real work rather than
// curiosity: Qtty::cells() needs cell_px to size an image without squashing
// it, and a lower graphics tier needs the background to composite against.
//
// ASK AGAIN RATHER THAN CACHING. Several fields move during a run -- the
// colour depth and graphics tier when a capability reply arrives after the
// negotiation, the ground pair at every handover, the cell size on a resize
// -- and `Capabilities` in backend.h lists which and what moves each. A
// value read once at startup is a measurement of the terminal the program
// started on.
Capabilities capabilities();

// How big the terminal is, in cells, while a backend is driving. An empty
// QSize when none is -- the same "nothing was measured" the empty
// Capabilities above means, and for the same reason: a stale answer is
// worse than none, because a caller cannot tell one from a current one.
//
// It exists because the number was measured, used to size the window, and
// then withheld. ITerminalBackend::size() returns cells and the convenience
// exec() builds its backend internally, so this was the one arrangement
// where the value an application most obviously wants -- how many columns
// have I got -- could not be reached from any installed header.
//
// NOT a field on Capabilities, deliberately. Capabilities is a snapshot of
// what was NEGOTIATED, and a terminal is resized by the user at any moment;
// a cached copy of the size would be the one field on that struct capable
// of being confidently wrong. This asks the live backend every time, so it
// cannot go stale and no backend has to remember to fill it in.
//
// AND NOT THE USABLE AREA, which is the distinction to hold on to. This is
// the terminal's extent. The window bar takes a row off the top when it is
// shown, and a window whose layout refuses to shrink can be LARGER than the
// terminal, so neither this nor win.height() / GridMetrics::ch() answers
// "how many rows may I draw in" -- for that, ask the widget you are laying
// out. What this answers is how big the screen is, which is the question
// behind "is this terminal narrow enough that the sidebar should go".
QSize terminal_cells();

// The same in the pixels of the grid, from 0,0: what a program reads as its
// screen's geometry to size a window or a preview by. QScreen's own answer is a
// screen far larger than the terminal (qtty/qscreen_geometry.h gives it this
// one). Known before a run too where fit_grid_to_terminal() was called; empty
// where there is no terminal.
QRect terminal_area();

// The grid's font, by its size in points, for a program that draws text of its
// own and asks for the system's fixed font (qtty/qfontdatabase_systemfont.h
// makes QFontDatabase answer with it); `otherwise` where setup() has not run.
QFont fixed_font(const QFont &otherwise);

// Whether the terminal window or tab qtty is drawing into has the keyboard
// focus, the way QWidget::isActiveWindow() answers for a desktop window.
// True until something says otherwise.
//
// THE TERMINAL HAS ALWAYS REPORTED IT AND NOTHING LEARNED IT. Focus
// reporting (DEC 1004) is in the startup string unconditionally, both
// directions decode in the backend, and the sink they reached discarded the
// argument -- so `ESC[O` and `ESC[I` did the same thing, which was to ask
// for a frame identical to the one already on the screen.
//
// WHY IT IS A RECORD OF OUR OWN RATHER THAN QT'S ACTIVATION. On a desktop
// Qt carries this in the window's activation, and two things follow from a
// deactivation -- measured under xcb on a real display, one window
// activated away from another:
//
//     QApplication::focusWidget()   the edit    ->  null
//     QWidget::hasFocus()           1           ->  0
//     State_HasFocus, State_Active  1           ->  0
//     palette colour group          Active      ->  Inactive
//     QLineEdit::hasSelectedText()  1           ->  1        (kept)
//
// Neither reaches this library. No qtty window ever activates -- every top
// level carries Qt::WA_DontShowOnScreen -- so the first three are already
// nailed to the unfocused answer and cannot move, and
// QWidgetPrivate::colorGroup() has every visible widget permanently in the
// Inactive group. Nor is the group worth driving: measured under the theme
// prepare_environment() pins, ALL 21 palette roles are byte-identical
// between Active and Inactive, so Qt's own mechanism for saying "inactive"
// changes no colour here at all. And sending QEvent::WindowDeactivate by
// hand moves none of the five -- also measured -- so it would be an event
// with nothing behind it.
//
// So the state is qtty's to keep, and this is where an application asks for
// it. GridStyle consults it for the same reason it consults
// Qtty::focusWidget() rather than QWidget::hasFocus().
//
// WHAT CHANGES WHEN IT IS FALSE is the focus MARK and nothing else, which
// is what the measurement above licenses: the control that owns the focus
// stops being drawn as owning it, exactly as a desktop widget loses its
// focus rectangle, and a selection stays exactly as it was, exactly as
// QLineEdit::hasSelectedText() does. Qtty::focusWidget() is unchanged and
// still answers who the keys go to -- that is Qt's per-window record, which
// a deactivation does not clear either.
//
// TRUE IS THE ABSTENTION, and the asymmetry is color_scheme()'s. A terminal
// with no focus reporting says nothing, for ever; taking silence for "not
// focused" would unmark the focused control in every such session, which is
// a real loss of information for no report. Taking it for "focused" costs
// nothing anybody can see.
bool terminal_focused();

// The style to give QWidget::setStyle() for `wanted`, so that this library's
// goes on drawing what `wanted` leaves alone: a QProxyStyle gets it as its base,
// and any other style, which has no base to give, is nullptr. As it was before
// setup(). qtty/qwidget_setstyle.h asks it for a whole program.
//
// Without it the library finds such a widget at its polish. Under a style sheet
// that costs a restyling of everything the sheet reaches, for each widget.
QStyle *widget_style(QStyle *wanted);

// What QApplication::activeWindow() and widgetAt() ask, and what
// QGuiApplication::mouseButtons() and keyboardModifiers() do. Qt answers those
// from its platform's events, of which a terminal run has none: null, null and
// nothing held. qtty/qapplication_state.h makes Qt's own calls give these.
//
// The active window is the dialog that has the input, or the window shown, and
// null while the terminal has not the focus.
QWidget *active_window();
// Who has the keys at this moment, a setFocus() just made included, or null
// while the terminal has not the focus. focusWidget() in qtty/grid.h is who was
// last told, which is what is drawn.
QWidget *keyboard_focus();
// The innermost widget at a point of the screen, or null.
QWidget *widget_at(const QPoint &global);
Qt::MouseButtons held_buttons();
// Those of the last key or click. A terminal does not say when Ctrl is let go,
// so they are held for a moment and no longer: a slot run from the event sees
// them, and so does one a queued connection calls just after it.
Qt::KeyboardModifiers held_modifiers();

// Report that the terminal gained or lost the focus. exec() wires this to
// the backend's own decoder and an application needs it only when it drives
// a backend through its own frame loop, which backend.h supports and which
// has no exec() to do the wiring -- the same seat capabilities() and
// set_quit_keys() were opened for.
//
// Process-wide, like set_keyboard_conventions() and set_focus_widget(), and
// reset to focused at both ends of exec() so that a run cannot inherit the
// last state of the one before it.
void set_terminal_focused(bool focused);

// Ring the terminal's bell, which is what a terminal has instead of a beep
// and instead of a taskbar entry that flashes. Nothing happens when no
// backend is driving -- the same "nothing was measured" the empty
// Capabilities above means, and for the same reason: there is no terminal to
// ring, and ringing the process's controlling one behind the library's back
// would be a write to a screen qtty does not own.
//
// It is worth more than a noise. Most terminal emulators map BEL to the
// window-urgency hint -- the thing that marks a background tab -- so one
// signal covers what QApplication::beep() means and what
// QApplication::alert() means, which on a desktop are two different
// mechanisms.
//
// AN APPLICATION HAS TO CALL THIS, or include qtty/qapplication_beep.h in one
// of its sources and change no call, as for Qtty::exec_drag() and
// Qtty::SystemTrayIcon and with the same cause: Qt asks the platform, and the
// platform is a stub. BOTH of the ordinary spellings end there:
//
//   QApplication::beep()      is static and non-virtual, and its whole body
//                             is QPlatformIntegration::beep(), whose base
//                             implementation is an empty function the
//                             offscreen plugin does not override. Measured
//                             in Qt 6.12.0's sources: there is no seat
//                             between the call and the empty body.
//   QApplication::alert(w)    is static too, and reaches QWindow::alert(),
//                             which is not virtual either and returns at
//                             once when the window has no platform window.
//                             qtty sets Qt::WA_DontShowOnScreen on every top
//                             level, so QWidgetPrivate::show_sys() returns
//                             before anything is created and there never is
//                             one. Even given one, QPlatformWindow's
//                             setAlertState() is empty and isAlertState()
//                             answers false, and the offscreen plugin
//                             overrides neither.
//
// So neither starts working because this exists. This is not
// QDesktopServices::openUrl(), where Qt publishes a handler in front of the
// platform and qtty registers one, with nothing in the application changed.
void bell();

// Whether the terminal is dark, light, or has not said. The same two
// records again, asked in the same order and for the same reason: which
// backend is driving this program.
//
// IT EXISTS BECAUSE QT'S OWN ANSWER IS PERMANENTLY UNKNOWN HERE.
// qApp->styleHints()->colorScheme() is the spelling an application already
// knows, and under qtty it never returns anything else: prepare_environment()
// pins QT_QPA_PLATFORMTHEME empty on purpose -- a desktop theme reaching
// into a terminal program supplied proportional fonts and 20 of the 71 key
// bindings -- and Qt's generic theme reports no scheme at all. Measured, and
// the pin is not going away, so the answer had to come from the terminal.
//
// The terminal was ALREADY ASKED. OSC 11 has been in the startup query since
// the graphics negotiation needed something to composite alpha against, and
// OSC 10 is beside it now for this. An application keeping the default
// CellTheme never needed either -- it renders in the terminal's own colours,
// whatever they are. The one that breaks is the application that picks its
// own dark or light palette, and it picks wrong on half of all terminals
// with nothing to tell it.
//
// HOW IT DECIDES, which is the workspace rule in harmonization.md and not
// this library's invention: compare the luminance of the background against
// the luminance of ITS OWN FOREGROUND, and a background darker than its
// foreground means dark. Not against a midpoint -- the pair the terminal
// reports is a pair somebody has to read, so a legible scheme keeps the two
// well apart, and that floor is what makes the comparison safe. A colour
// weighed against a constant has no floor between its operands, so a
// mid-grey terminal is decided by the constant rather than by the terminal.
// Qtty::Color::luminance() does the arithmetic, which is the one this
// library already uses for its own contrast rule.
//
// UNKNOWN IS AN ANSWER AND IS THE IMPORTANT ONE. No backend, a terminal that
// answered neither query, a terminal that answered only one, or two colours
// of equal luminance: all Unknown, and a caller that gets it keeps its own
// default. The two errors are not symmetric -- a wrong LIGHT leaves an
// application looking plain, a wrong DARK puts pale text on a pale ground
// and it cannot be read -- so there is no coin to toss here.
// Qt 6.5 added Qt::ColorScheme, and section 8.1 called this the one Qt 5
// arrival "that is not a spelling" -- the enum does not exist there, and it
// is in THIS header, so what would change is the API qtty offers.
//
// IT HAS A SPELLING THAT COMMITS TO NOTHING. On Qt 6.5 and later the name
// below is a typedef to Qt's own enum, so every caller already writing
// `Qt::ColorScheme s = Qtty::color_scheme();` compiles exactly as before and
// the public API is unchanged; Qt 5 gets an enum of the same three names.
// The alias lives in this PUBLIC header rather than in src/qt_compat.h with
// the other six, because a public declaration cannot name a private type.
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
using ColorScheme = Qt::ColorScheme;
#else
enum class ColorScheme { Unknown, Light, Dark };
#endif

ColorScheme color_scheme();

// The font qtty lays its grid on, chosen before setup() installs it.
// DejaVu Sans Mono at 16 pixels otherwise.
//
// A terminal cell is one glyph, so the font decides the cell: the grid is
// sound only when one cell is a whole number of pixels and every glyph
// advances by exactly that, which setup() checks and refuses. Until this
// existed the family and the size were hardcoded, so an application that
// wanted another mono font could not have one, and a user whose machine
// could not carry the default had a fatal message naming a font they had no
// way to change. `QTTY_FONT` and `QTTY_FONT_SIZE` are the user's end of the
// same lever, and this beats them -- a program that names a font has
// usually measured something against it.
//
// The hinting is qtty's either way and is not offered here: it decides
// whether the metrics are integral at all rather than how the text looks,
// and setup() records the measurement.
void set_font(const QString &family, int pixel_size);

// The keys that quit, for an application that uses exec() and therefore
// never sees the router. Ctrl-C and Ctrl-D by default; an empty list means
// no quit key at all, and the application is then responsible for offering
// a way out of its own.
//
// It exists because there was NO way to change them. exec() builds the
// router on its own stack and hands it to nobody, so
// InputRouter::set_quit_keys() -- which has always existed -- was reachable
// only by reimplementing the whole of exec(). project.md 0e carried that as
// the last of the adoption decisions, and its shape is taken from the
// sibling that was closed the same way: capabilities() and shell_out() are
// free functions that reach what exec() owns.
//
// PROCESS-WIDE AND BEFORE THE RUN, which is the difference from those two.
// An application decides its quit keys while building its window, long
// before any router exists, so this sets the default every router starts
// from rather than poking a live one -- and it also reaches the routers
// already running, so a call from inside a slot takes effect at once.
// InputRouter::set_quit_keys() still overrides it for one router.
//
// A SPEC IS A WHOLE CHORD, and all three of KeyEvent's modifiers are
// compared. `{Qt::Key_C, {}, true, false, false}` is Ctrl+C and is not
// Ctrl+Shift+C; there is no spelling for "shift unspecified", because the
// type has a bool per modifier and no third state, and every other reader
// of a KeyEvent -- the shortcut matcher's QKeySequence, the modifiers a
// delivered QKeyEvent carries -- reads it the same way. Shift was the one
// modifier this loop did not compare until 8.254, which is how an
// application naming F10 also quit on Shift+F10, the context-menu key.
//
// A letter is matched on its TEXT rather than its key code, which is how a
// terminal sends one, so `{0, "q"}` is the quit key q and `{0, "Q"}` is the
// shifted one. Those differ by the text and the shift bit need not be set
// for them to.
//
// THE HAZARD THAT MADE THIS DELICATE IS GONE. While a vanished terminal was
// reported by synthesising Ctrl-D, an application able to redefine the quit
// keys could also stop being told its terminal had closed; 8.148 gave that
// its own seam, on_terminal_lost(), which nothing routes and no quit key
// can take away.
void set_quit_keys(const QVector<KeyEvent> &keys);

// The dialog Escape brings up when nothing has a use for the key: no menu or
// dialog is open, and neither a shortcut nor the focused widget nor anything
// it is in took it. A Qt program has no way out of its own that a terminal
// shows, its window's close box not being there, and Ctrl+C is copy where a
// caret is. It has two buttons, Exit and Cancel, Exit focused: Enter leaves,
// the arrows go between them, and Escape again, or Cancel, goes back.
//
// Made when first asked for, and used as Qt's own such objects are
// (QMdiSubWindow::systemMenu()): change the one returned, whose object name is
// "qtty_exit_dialog"; or set another, which qtty then owns and which exits by
// being accepted; or remove it, by setting nullptr or by deleting it, and
// Escape does nothing. exit_dialog() is null once it is removed.
//
// What leaves is the window's own close(), so a program that asks about
// unsaved changes still asks. An Escape listed in set_quit_keys() is a quit
// key, and is matched before any widget sees it.
QDialog *exit_dialog();
void set_exit_dialog(QDialog *dialog);

// That Escape closes the window straight away, asking nothing. Off by default.
//
// QTTY_ESCAPE is the user's choice, and wins over the program's: `quit` is
// this, `ask` is the dialog where the program has one, and `off` is neither.
void set_escape_exits_at_once(bool on);

// Whether controls light up under the pointer and tool tips pop, which needs
// the terminal to report the pointer's every move. On by default, and it
// stands down by itself, for a while, whenever the link or the program cannot
// keep up. QTTY_HOVER=off is the user's no and wins over this.
void set_hover(bool on);

// How long a burst of damage is coalesced before a frame goes out, in
// milliseconds, for an application that uses exec() and never sees a
// FrameScheduler.
//
// It exists for the reason set_quit_keys() above exists, and the shape is
// taken from it deliberately: FrameScheduler::set_frame_interval() has
// been there since design.md section 5.4 called the interval
// "configurable", and exec() builds the scheduler on its own stack and
// hands it to nobody -- so the only way to reach it was to reimplement
// exec(). A setting nothing can set is a setting the documentation
// promises and the library refuses.
//
// PROCESS-WIDE AND BEFORE THE RUN, like the quit keys: an application
// decides how often to paint while building its window, long before a
// scheduler exists, so this sets the default every scheduler starts from
// -- and it also reaches the schedulers already running, so a call from a
// slot takes effect at once. FrameScheduler::set_frame_interval() still
// overrides it for one scheduler.
//
// The default is measured rather than chosen: 16 ms locally and 50 ms
// where SSH_CONNECTION or SSH_TTY says the terminal is at the other end
// of a link, which are section 11's two numbers. QTTY_FRAME_MS is the
// user's lever in front of both, and an application calling this wins
// over the guess but not over a scheduler told directly.
//
// 0 is legal and means "as soon as the event loop comes back". A negative
// interval is REFUSED rather than clamped: a caller passing one has made
// a mistake, and a silent 0 would turn it into a program that renders as
// fast as its loop allows -- on a slow link, the failure the budget
// exists to prevent.
void set_frame_interval(int ms);

// Forget what the terminal is showing and draw the next frame whole.
//
// A screen can be corrupted by something this library did not do -- another
// process writing to the same tty, a sequence dropped over a slow link -- and
// nothing here can detect it. What is remembered about the screen then
// describes one that no longer exists, so every cell diffs to nothing and a
// frame goes out saying nothing at all. That is the handover fault of 8.237
// arriving without a handover to notice it.
//
// Free rather than a handle, for the reason capabilities() and shell_out()
// are: an application under exec() never sees the scheduler, which exec()
// builds over its window and never hands back.
//
// A no-op when nothing is driving a screen, which is the honest answer rather
// than an error -- a program may call this from a slot that also runs in its
// desktop build, where there is no terminal to repaint.
//
// It is NOT bound to a key. `Ctrl+L` is what a terminal user would press and
// giving it one is a convention change rather than a capability, so it is the
// copyright holder's; see 0b. Bind it yourself meanwhile, and the guide's
// practice 8 says to list what you bound.
void redraw();

// What a scheduler built now would use, which is what the two levers above
// and the environment come to. It answers before any scheduler exists,
// which is what makes it usable from the place an application would ask.
int frame_interval();

// True while a terminal session is being driven -- by exec(), or by an
// application's own frame loop THAT HAS A BACKEND, which is the seat 8.153
// found answering false beside a backend holding the alternate screen.
// Overlay uses this to pick its rendering path (section 5.7); apps can
// branch on it for target-specific polish.
//
// THE QUALIFICATION IS NEW AND THE SENTENCE WAS WRONG WITHOUT IT. There are
// two kinds of own loop: one that constructs a backend and presents through
// it, and one that only composes -- `render_once(win, buf)` into a buffer
// the program writes out itself. This answers true for the first and FALSE
// for the second, because it is `s_tuiActive || g_backend != nullptr` and a
// composing loop sets neither.
//
// The consequence is Overlay's, and it is silent. Measured 2026-10-23 with
// no backend: the overlay is registered -- `visible_overlays()` is 1 -- and
// `render_once()` produces no placement and `Compositor::compose()` no inked
// cell, because overlays are composited in the frame path that reads
// `backend_->capabilities()` to pick a tier. Meanwhile `Overlay::publish()`
// sees this false and builds its GUI twin, a desktop window nobody can see
// under the platform `prepare_environment()` forces.
//
// What SHOULD happen is a decision rather than a fix, and it is recorded in
// project.md section 0b: a composing loop could be given a way to say it is
// driving a terminal, or `render_once()` could composite overlays itself --
// it already takes a placements out-parameter and overlays are section 5.7
// as placements are. Both are public-header changes for a case an
// application reaches only deliberately, so the sentence above is corrected
// and the remedy is left where decisions of that size are taken.
bool is_tui_active();

// Render one frame of `win` into `buf` (and collect section 5.7 placements when
// `placements` is non-null). Used by tests, tools, and custom frame loops.
//
// THE BUFFER IS THE SCREEN, AND THAT IS THE ONE WAY TO GET A WRONG ANSWER
// HERE. A widget wider or taller than `buf` is clipped by it, silently, and
// a clipped label looks exactly like a rendering defect in this library.
// Measured, a 42-character label in a window 44 cells wide:
//
//     buffer 44 cells -> 42 of 42 characters
//     buffer 40 cells -> 40 of 42
//     buffer 20 cells -> 20 of 42
//
// So size the buffer from the window, or the terminal -- `terminal_cells()`
// -- and not by hand.
//
// AND THERE IS NO SETUP PROTOCOL, WHICH IS WORTH SAYING BECAUSE A CONSUMER
// INFERRED ONE. fuzznet's `gui/test/qtty_render_test.cpp` read four steps out
// of this project's own `test/suite_render.cpp` -- the widget must carry
// `WA_DontShowOnScreen`, be resized in cell units through
// `GridMetrics::cells`, be shown, and have its events pumped -- and then
// explained a wrong result by having got them wrong: "the first version of
// this probe did none of it and reported a truncated label that was entirely
// the probe's doing". Its note calls the protocol ours and says getting it
// wrong "looks like a defect in US".
//
// Measured 2026-11-02 over a composite of three `QFormLayout` rows and a
// `QListWidget`, omitting each step in turn: **56 inked cells in all five
// arms**. None of the four is required. The suite does them because a test
// wants a window that cannot reach a screen and a geometry it chose, not
// because this function needs them.
//
// What DOES matter is `setup(app)` before the first widget is constructed,
// for the reason its own comment gives.
void render_once(QWidget &win, CellBuffer &buf,
                QVector<CellImage> *placements = nullptr);

} // namespace Qtty
