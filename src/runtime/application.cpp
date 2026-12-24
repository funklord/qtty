// src/runtime/application.cpp -- L6 entry points (section 5.6), wired to the real
// section 5 architecture: AnsiBackend -> InputRouter -> Compositor -> FrameScheduler.
#include "qtty/application.h"
#include <typeinfo>
#include <QAbstractEventDispatcher>
#include <QLoggingCategory>
#include "qtty/audio.h"
#include "qtty/notify.h"
#include "../render/root_paint.h"
#include "terminal_owner.h"
#include "effects.h"
#include "window_fit.h"
#include "late_font.h"
#include "early_dialog.h"
#include "input_state.h"
#include <QPointer>
#include <QThread>
#include "title_keeper.h"
#include "url_opener.h"
#include "qtty/grid.h"
#include "qtty/paint.h"
#include "qtty/runtime.h"
#include "qtty/theme.h"
#include "../backend/ansi/ansi_backend.h"
#include "../backend/ansi/held_terminal.h"
#include "../backend/ansi/held_output.h"
#include "../cell_geometry.h"
#include "platform_probe.h"
#include <QPluginLoader>
#include <QtWidgets>
#include "../qt_compat.h"
#include <cstdlib>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

// What setup() and the frame loop find wrong with the application they were handed.
namespace {
Q_LOGGING_CATEGORY(lc_application, "qtty.application", QtInfoMsg)
}

namespace Qtty {

// ---- diagnostics do not go on the screen the frame is on -------------------
// Nothing installed a message handler, and qtty emits qWarning of its own --
// the grid guard once per off-grid widget, the section 6 contrast check once
// per offending cell, the font substitution named below, and the SIGWINCH
// pipe. Listed rather than counted: a count here was right and its list was
// wrong for a day, and the list is the half a reader can act on. Qt adds its own: a resize below the layout minimum produced over a
// hundred "This plugin does not support propagateSizeHints()" lines in a
// single run. All of it goes to stderr, and stderr is the terminal the frame
// is being drawn on.
//
// Measured: with the backend running and stderr on a pseudo-terminal, a
// qWarning put its text on that terminal -- in the middle of the frame, where
// nothing will repaint over it, because the cell plane never changed and the
// next diff has nothing to say about a region qtty did not write.
//
// The rule is the one that needs no coupling to the backend's state: hold
// them while stderr IS a terminal, pass them straight through when it is not.
// A redirected stderr corrupts nothing, and that is also the case every test
// run and every `2>log` invocation takes, so this changes nothing for either.
//
// Bounded, because a resize storm is exactly when this fires: after the cap
// the messages are counted rather than kept, and the count is reported when
// they are flushed. An unbounded buffer would turn a screenful of noise into
// a memory leak that only shows up on a bad day.
namespace {

constexpr int kMaxDeferred = 256;
// Distinct messages, each with how many times it arrived. A repeated message
// is the normal case rather than the exception here: the section 6 contrast
// check runs on EVERY frame and warns for up to eight cells each time, so a
// static screen with one bad colour pair emits the same sentence sixty times
// a second. Storing them flat filled the buffer in under a second and turned
// everything after it into "and N further messages" -- including the ones
// worth reading, the SIGWINCH pipe failing or a widget off the grid.
//
// So the bound is on DISTINCT messages, and a repeat costs a counter. That is
// also the more useful report: "(x420)" beside a contrast warning says the
// colour pair is wrong on every frame, which the flat list said only by
// filling up.
struct Held { QString text; int count = 1; };
QVector<Held> g_deferred;
int g_dropped = 0;
// How many times the offscreen platform's size-hint notice was suppressed.
// Reported by flush_deferred_messages(), so the count survives the silence.
int g_offscreen_noise = 0;
QtMessageHandler g_previous = nullptr;
// The backend that has the screen. Set by the backend itself, in resume() and
// suspend() -- see terminal_owner.h for why those two and not exec(). A fatal
// message has to be printed where somebody can read it, and the alternate
// screen is not that place: see below.
ITerminalBackend *g_backend = nullptr;         // the top of the stack below
QVector<ITerminalBackend *> g_owners;
// And the backend exec() was handed, declared here because the handler below
// needs it and defined with capabilities(), where what it is for is written
// out. The two are different questions -- who HAS the screen, and which
// backend is driving this session -- and each answers where the other cannot.
ITerminalBackend *g_session = nullptr;

void deferring_handler(QtMsgType type, const QMessageLogContext &ctx,
                       const QString &text) {
	// A fatal message is the process's LAST words. qFatal() aborts as soon as
	// this returns, so there is no later flush to hold it for, and holding it
	// is the same as deleting it. Measured on a pseudo-terminal, before this:
	//
	//     stderr a pipe        the font refusal printed, exit 134
	//     stderr a terminal    NOTHING printed, exit 134
	//     with a frame up      2746 bytes of screen, no sentence in them
	//
	// which is to say the one diagnostic that explains why a program will not
	// start was invisible to everybody who runs it in a terminal -- and a TUI
	// is run in a terminal. That is section 7.9's own failure with its
	// explanation removed: `grid_font_problem()` refuses correctly and says so
	// to nobody.
	//
	// The screen goes back FIRST where a backend has it, because a message
	// printed onto the alternate screen dies with the alternate screen: the
	// SIGABRT that follows runs qtty_fatal_handler(), which leaves it. That is
	// what the 2746-byte measurement is -- the frame, and then the switch
	// back, taking the sentence with it. suspend() is the call a Ctrl+Z takes
	// and it flushes on its way out, so the held messages go too.
	//
	// g_previous is Qt's own handler and is measured non-null: Qt 6 installs
	// qDefaultMessageHandler explicitly rather than leaving the pointer empty,
	// so qInstallMessageHandler() returns something to fall back to. The guard
	// matches the one below rather than asserting that.
	if (type == QtFatalMsg) {
		// Whoever can put the screen back: the backend that HAS it, and
		// failing that the one exec() was handed. Only qtty's own
		// AnsiBackend can register ownership -- take_terminal() is internal
		// and does not ship -- so a backend an application wrote reached
		// this line as a null pointer, and the message it exists to rescue
		// was printed onto the alternate screen after all. That is the
		// measured 2746-byte failure above, available again by the one
		// route the fix did not cover.
		//
		// Suspending a backend with no screen costs nothing: suspend() is
		// the interface's own "give it back" call, NullBackend's is empty,
		// and the alternative is a program's last words going missing.
		if (ITerminalBackend *owner = g_backend ? g_backend : g_session)
			owner->suspend();
		flush_deferred_messages();
		if (g_previous) g_previous(type, ctx, text);
		return;
	}
	// The offscreen platform's own noise, which qtty CAUSES BY DESIGN and
	// which no caller can act on. It says the plugin does not propagate size
	// hints; qtty chose that plugin precisely because there is no window
	// manager to propagate them to, and section 7's policy resizes layouts
	// below their minimum as a matter of routine -- which is what emits it.
	//
	// Counted and explained once rather than repeated. On a TERMINAL the
	// branch below already coalesces duplicates, so a hundred of these became
	// one held line; with stderr REDIRECTED every one passed through, and
	// that is the case every measurement takes. It has cost this project two
	// wrong check counts -- 744 and 745 from one binary, the warning landing
	// mid-line and cutting a PASS in half -- and the remedy so far has been
	// `2>/dev/null` repeated in count-check, in the sabotage harness and in
	// section 0c. Fixing it here retires all three.
	//
	// Not silently: the first one is printed with a note that the rest are
	// counted, and the total is reported when messages are flushed. A
	// diagnostic that vanishes without trace is the opposite defect.
	if (text == QLatin1String("This plugin does not support "
	                          "propagateSizeHints()")) {
		if (g_offscreen_noise++ == 0 && g_previous)
			g_previous(type, ctx,
			           QStringLiteral("qtty: the offscreen platform does not "
			                          "propagate size hints, which it says "
			                          "whenever a layout is asked to shrink "
			                          "below its minimum. Further identical "
			                          "lines are counted, not printed."));
		return;
	}
	if (!isatty(2) && !output_held()) {     // nothing to protect
		if (g_previous) g_previous(type, ctx, text);
		return;
	}
	for (Held &h : g_deferred)
		if (h.text == text) { ++h.count; return; }
	if (g_deferred.size() < kMaxDeferred) g_deferred.append(Held{text, 1});
	else ++g_dropped;
}

} // namespace

// terminal_owner.h: the backend says when it has the screen and when it does
// not. Defined here because the handler that asks is here.
void take_terminal(ITerminalBackend *owner) {
	if (owner && !g_owners.contains(owner)) g_owners.append(owner);
	g_backend = g_owners.isEmpty() ? nullptr : g_owners.last();
}

void release_terminal(ITerminalBackend *owner) {
	g_owners.removeAll(owner);
	g_backend = g_owners.isEmpty() ? nullptr : g_owners.last();
}

// The backend's own bound, so the refusal and the answer cannot disagree.
int clipboard_limit() { return AnsiBackend::clipboard_limit(); }

void flush_deferred_messages() {
	const QVector<Held> held = g_deferred;
	const int dropped = g_dropped;
	g_deferred.clear();
	g_dropped = 0;
	for (const Held &h : held) {
		if (h.count > 1)
			fprintf(stderr, "%s (x%d)\n", qPrintable(h.text), h.count);
		else
			fprintf(stderr, "%s\n", qPrintable(h.text));
	}
	if (dropped)
		fprintf(stderr, "qtty: and %d further distinct message(s) while the"
		                " terminal was in use\n", dropped);
	// The suppressed platform notice, reported as a number so that silencing
	// it does not also lose it. Reset with the rest, so a later flush counts
	// only what happened since this one.
	if (g_offscreen_noise > 1)
		fprintf(stderr, "qtty: the offscreen size-hint notice was emitted"
		                " %d time(s)\n", g_offscreen_noise);
	g_offscreen_noise = 0;
	fflush(stderr);
}


void prepare_environment() {
	// Offscreen is FORCED and not merely preferred, and the difference
	// matters: a desktop session commonly exports QT_QPA_PLATFORM as xcb or
	// wayland, and honouring that would make a terminal program open a
	// window. So an ambient setting must not reach this.
	//
	// But forcing it unconditionally, which is what stood here, means the
	// library can never be exercised under any other platform -- and a single
	// platform is a single configuration. Several faults in this tree lived in
	// offscreen's particulars rather than in the code: QApplication::
	// activePopupWidget() is permanently null there, no window ever activates,
	// and a caret paints only under a selection. Nothing announced any of
	// those; they were found one at a time.
	//
	// The override is therefore a qtty-specific variable, which no desktop
	// sets by accident and no user has already exported for another reason.
	const QByteArray want = qgetenv("QTTY_QPA_PLATFORM");
	QByteArray platform = want.isEmpty() ? QByteArray("offscreen") : want;

	// And the offscreen platform is given a SCREEN nothing can exceed.
	//
	// Its default is 800x600 on Qt 5 and 800x800 on Qt 6, which at a 10x19
	// cell is 80 columns by 31 or 42 rows -- and Qt clamps a menu, a
	// completer popup and a modal dialog's centring into
	// screen()->availableGeometry(), and column-wraps a menu taller than
	// it. A maximised terminal on an ordinary display is around 200x55, so
	// the clamp is not an edge case, it is where most users are. Measured:
	// a menu asked for column 150 was placed at column 66, and the
	// compositor anchors a popup at its own geometry, so it was DRAWN
	// detached from the item that opened it. Nothing in this library saw
	// the move; Qt had already made it.
	//
	// ON QT 5 THIS DOES NOT WORK AND THE LIMITATION IS REAL. The offscreen
	// plugin there has no `configfile` option: it takes the argument, says
	// nothing, and keeps 800x600 -- measured 2026-10-20 against both
	// plugins, and `configfile=` is absent from the Qt 5 binary's strings.
	// So on Qt 5 a terminal past 80 columns or 31 rows gets its menus
	// clamped and its tall menus wrapped into columns by Qt before this
	// library sees them. There is no supported route to the screen on that
	// plugin: `vnc` and `linuxfb` take a `size=` option and are not usable
	// here (one opens a listening socket, the other wants a framebuffer),
	// and resizing the screen through QWindowSystemInterface needs the
	// private QPA headers. project.md 8.466 has the measurement and names
	// that cost; it is the copyright holder's decision, not one to take in
	// passing.
	//
	// A screen nothing can exceed puts every placement decision back here,
	// which is where the flipping and pagination already live and the
	// regime they were measured in.
	//
	// Attached whenever the platform IS offscreen, which is the condition
	// that matters -- not whether this library chose it. QTTY_QPA_PLATFORM
	// is the escape hatch for running under xcb, where an offscreen option
	// would be nonsense; but the suite sets that same variable to
	// "offscreen", and a fix the suite cannot reach is one nothing holds.
	// A value carrying options of its own is left exactly as given.
	//
	// The plugin qFATALS on a configfile it cannot read, so the file is
	// written first and the option appended only if that worked -- a
	// temporary file this process cannot create must degrade to the small
	// screen, not take the program down. It is a function-local static so
	// it lives as long as the process: the plugin reads it inside the
	// QApplication constructor, which has not run yet.
	if (platform == "offscreen") {
		static QTemporaryFile *config = [] () -> QTemporaryFile * {
			auto *f = new QTemporaryFile(
			    QDir::tempPath() + QStringLiteral("/qtty-screen-XXXXXX.json"));
			if (!f->open()) { delete f; return nullptr; }
			f->write("{\"screens\":[{\"name\":\"qtty\",\"x\":0,\"y\":0,"
			         "\"width\":10000,\"height\":10000,"
			         "\"logicalDpi\":96,\"logicalBaseDpi\":96,\"dpr\":1}]}");
			if (!f->flush()) { delete f; return nullptr; }
			// AND IT HAS TO GO AWAY AT EXIT, which the static alone does not
			// arrange: a QTemporaryFile removes its file when it is
			// DESTROYED, and an object deliberately leaked to outlive the
			// QApplication has no destructor. Measured 2026-10-08 --
			// **16,739 of these in /tmp, 66 MB, the oldest 2026-09-12**: one
			// per process that ever reached this line, which is every suite
			// run, every tool run, every probe and every application.
			//
			// std::atexit rather than qAddPostRoutine, and the ORDER is the
			// reason. This runs BEFORE the QApplication exists -- the plugin
			// reads the file inside its constructor -- so the object has to
			// outlive it, and atexit is the hook that fires after everything
			// Qt owns is already gone. Deleting it there is file I/O and
			// nothing else, which needs no event loop.
			//
			// A static inside the initialiser rather than a capture, because
			// a captureless lambda can name a variable of static storage
			// duration and `config` is still being initialised here.
			//
			// WHAT IT STILL LEAVES is one file per abnormal exit, which is
			// the honest limit: the suite's own watchdog leaves by _exit and
			// qtty_fatal_handler by raise(), and neither runs atexit. That
			// takes the count from one per RUN to one per crash.
			static QTemporaryFile *to_reap = f;
			std::atexit([] { delete to_reap; to_reap = nullptr; });
			return f;
		}();
		if (config)
			platform += ":configfile=" + QFile::encodeName(config->fileName());
	}
	// R2b's second mitigation, which nothing did until 2026-11-18: say so
	// when the platform about to be forced is not installed. Only when qtty
	// is the one choosing it -- a caller who set QTTY_QPA_PLATFORM to xcb is
	// answering for their own platform -- and only as a line on stderr, for
	// the reason platform_probe.h gives: a static Qt ships no plugin files,
	// so a file test must not be allowed to refuse a working build. Qt's own
	// abort still follows; what this adds is that the platform was qtty's
	// choice. project.md 8.783.
	if (platform.startsWith("offscreen")
	    && offscreen_plugin_absent(qtty_plugins_path(),
	                               !QPluginLoader::staticPlugins().isEmpty()))
		fprintf(stderr, "qtty: this Qt has no offscreen platform plugin in"
		                " %s/platforms, and qtty needs it -- the terminal"
		                " build forces QT_QPA_PLATFORM=offscreen, so Qt is"
		                " about to refuse a platform qtty chose rather than"
		                " one you asked for\n",
		        qtty_plugins_path().toLocal8Bit().constData());
	qputenv("QT_QPA_PLATFORM", platform);

	// The platform THEME is pinned for the same reason and by the same rule,
	// and this is the fix rather than the three that preceded it. A theme
	// loads under the offscreen platform perfectly happily -- measured -- so
	// a desktop was reaching into a terminal program by a route nobody had
	// looked at. With QT_QPA_PLATFORMTHEME=gtk3, which distributions set
	// globally, it supplied per-class fonts (QPushButton, QLabel and QMenu
	// came back Noto Sans 13, NOT fixed pitch, advancing 12 against a
	// 10-pixel cell), 14 of the 22 palette roles, three style hints, and 20
	// of the 71 standard key bindings.
	//
	// The last of those is why pinning beats patching: fonts and hints can be
	// forced back one at a time, and key bindings cannot -- Qt exposes no way
	// to choose the keyboard scheme, so Ctrl+K, Ctrl+U, Ctrl+E and Ctrl+D
	// appear or do not appear according to the desktop. A terminal program
	// whose keys depend on the machine's desktop is wrong in a way no
	// per-symptom fix reaches.
	//
	// Empty selects Qt's generic theme, which is what these fixtures have
	// always been recorded against, so pinning makes real use match what is
	// tested rather than diverging from it.
	const QByteArray theme = qgetenv("QTTY_QPA_PLATFORMTHEME");
	qputenv("QT_QPA_PLATFORMTHEME", theme);

	// QT QUICK DRAWN BY ITS SOFTWARE RENDERER, which needs no OpenGL, so that a
	// QQuickWidget has a picture to give wherever the program runs (cell_paint's
	// grab_gl()). Unless whoever runs it chose a renderer.
	if (qEnvironmentVariableIsEmpty("QT_QUICK_BACKEND"))
		qputenv("QT_QUICK_BACKEND", "software");

	// Scaling is the third ambient lever, and disabling high-DPI scaling was
	// not enough on its own: QT_SCALE_FACTOR and QT_SCREEN_SCALE_FACTORS
	// override it, and a HiDPI desktop commonly sets one. With either at 2 the
	// line height came out 18.6406 px and setup() refused to start at all --
	// grid_font_problem() doing its job, but the cause was the environment
	// rather than the font, so the program simply would not run there.
	//
	// A cell grid has no device pixel ratio to honour. The terminal decides
	// how big a cell is on screen; qtty needs the metrics to be whole numbers
	// and nothing else. So these are pinned neutral with the other two, and
	// the guard stays for the case it was written for -- a font that genuinely
	// cannot carry the grid.
	qputenv("QT_ENABLE_HIGHDPI_SCALING", "0");
	qputenv("QT_SCALE_FACTOR", "1");
	qputenv("QT_SCREEN_SCALE_FACTORS", "");
}

namespace {

// A platform theme sets fonts PER WIDGET CLASS, and those beat the
// application-wide font that setup() installs. Measured under xcb with the
// gtk3 theme: QApplication::font() was DejaVu Sans Mono 16 as asked, while
// QPushButton, QLabel and QMenu were handed Noto Sans 13, not fixed pitch,
// advancing 12 for 'M' and 3 for 'i' against a 10-pixel cell.
//
// That is exactly the failure grid_font_problem() exists to prevent, and the
// check could not see it: it is handed the font setup() built, which is the
// one font the theme does NOT override. A guard reading the wrong object
// reports success as loudly as a real pass.
//
// Forcing the family and size on every widget as it is polished needs no list
// of class names, which is the point -- a list is a thing Qt adds to. Weight,
// italic and underline are kept, because those are a widget's own and a
// terminal can carry all three.
class FontEnforcer : public QObject {
public:
	QFont base;
	bool eventFilter(QObject *o, QEvent *e) override {
		// Polish AND FontChange, because the theme's class font does not
		// arrive at polish time. Traced under gtk3: at Polish the button
		// still reported DejaVu Sans Mono, and a FontChange landed afterwards
		// leaving it Sans -- so a filter watching only Polish saw the right
		// font every time and corrected nothing. Reacting to the change is
		// what actually catches it.
		//
		// Setting the font here raises another FontChange. The test below is
		// an equality, so the second pass matches and returns -- UNLESS A
		// STYLE SHEET SETS THE FONT, which Qt applies again from inside
		// setFont(), so that it never matches: each put the other's font
		// back until the stack ran out, and any program with a `font-size`
		// in a sheet died as its window was shown. So a widget being seen to
		// is not seen to again, and the sheet's answer stands.
		if (e->type() != QEvent::Polish && e->type() != QEvent::FontChange)
			return false;
		QWidget *w = qobject_cast<QWidget *>(o);
		if (!w) return false;
		if (busy_.contains(w)) return false;
		const QFont had = w->font();
		if (had.family() == base.family() && had.pixelSize() == base.pixelSize()
		    && had.letterSpacing() == base.letterSpacing())
			return false;                        // already ours: idempotent
		QFont want = base;
		want.setLetterSpacing(QFont::AbsoluteSpacing, base.letterSpacing());
		want.setBold(had.bold());
		want.setItalic(had.italic());
		want.setUnderline(had.underline());
		busy_.append(w);
		w->setFont(want);
		busy_.removeOne(w);
		warn_if_kept(w);
		return false;                            // never consume
	}
private:
	// A FONT THAT STANDS IS SAID, the holder's word of 2026-12-11: there is
	// no right answer to a sheet that asks for twelve pixels on a terminal,
	// where one size is all there is, so whoever wrote it is told. Once for
	// each font, since a sheet on a container reaches everything in it.
	void warn_if_kept(const QWidget *w) {
		const QFont kept = w->font();
		if (kept.family() == base.family() && kept.pixelSize() == base.pixelSize()
		    && kept.letterSpacing() == base.letterSpacing())
			return;
		const QString size = kept.pixelSize() > 0
		    ? QStringLiteral("%1px").arg(kept.pixelSize())
		    : QStringLiteral("%1pt").arg(kept.pointSizeF());
		const QString font = kept.family() + QLatin1Char(' ') + size;
		if (said_.contains(font)) return;
		said_.append(font);
		const QString name = w->objectName().isEmpty()
		    ? QString() : QStringLiteral(" '%1'").arg(w->objectName());
		qCWarning(lc_application, "qtty: a style sheet gives %s%s the font %s, and a terminal"
		         " has one size of character. Text is laid out for the sheet's"
		         " font, so words can be cut off or wrap in the wrong place;"
		         " set it only where Qtty::is_tui_active() is false.",
		         w->metaObject()->className(), qPrintable(name),
		         qPrintable(font));
	}
	QVector<const QWidget *> busy_;
	QStringList said_;
};

// The one in play, so a font chosen after setup() can tell it. See
// apply_font_now() below; setup() sets this where it builds the enforcer.
static QPointer<FontEnforcer> s_fonts;

// WHETHER setup() HAS RUN, which is the question "is this call late?"
// actually asks. 8.414 used is_tui_active() for it, and 8.512 showed why
// that is a different question: a program driving its own frame loop through
// render_once() has no backend, so the flag is false while setup() has very
// much run -- and a font chosen then would have been stored and ignored in
// silence, which is the defect 8.414 set out to end.
//
// Not reset anywhere. setup() running is a one-way door for the process: it
// measures the grid every widget is then sized against, and nothing undoes
// that.
static bool s_setup_done = false;

} // namespace

// Keeps GridStyle on top of whatever style the application installs. See the
// installEventFilter call in setup() for why this exists rather than a note
// in the documentation.
namespace {
class StyleKeeper : public QObject {
public:
	explicit StyleKeeper(QObject *parent) : QObject(parent) {}
	bool eventFilter(QObject *o, QEvent *e) override {
		// StyleChange is what Qt says to the widgets there are. Before the
		// first one there is nobody to say it to, and that is where a
		// program sets its style: between setup() and its window. GridStyle
		// was gone for good there -- menus, trees, tool bars all in Fusion's
		// pixels on a grid of cells (8.827, qtview through qtkit). So it is
		// looked at as each widget is made as well, which is before the
		// widget asks the style for anything, and at its polish, for one
		// made before a setStyle() that reached nobody.
		const bool told = e->type() == QEvent::StyleChange;
		if ((!told && e->type() != QEvent::Create && e->type() != QEvent::Polish)
		    || rewrapping_)
			return QObject::eventFilter(o, e);
		if (told || e->type() == QEvent::Polish) keep_widget(o, told);
		if (e->type() == QEvent::Polish) heights_of_theirs(o);
		QStyle *now = QApplication::style();
		// dynamic_cast rather than qobject_cast: GridStyle carries no
		// Q_OBJECT, and this tree already detects PixelSurface the same way
		// and for the same reason -- a Q_OBJECT here would put moc in the
		// path of a class an application subclasses.
		if (!now || dynamic_cast<GridStyle *>(now))
			return QObject::eventFilter(o, e);
		// A STYLE SHEET IS NOT A STYLE THE APPLICATION CHOSE, and
		// re-wrapping one is fatal rather than merely wrong.
		// QApplication::setStyleSheet() wraps the CURRENT app style in a
		// QStyleSheetStyle and installs that -- so GridStyle is still
		// underneath, still answers everything the sheet does not match,
		// and comes back when the sheet is cleared. There is nothing to
		// repair.
		//
		// Re-wrapping it crashed. The new QStyleSheetStyle owns the style
		// it replaced, and this filter runs from inside Qt's own
		// setStyle(): the re-entrant setStyle() below deleted the sheet
		// style while the outer call was still using it, and Qt walked a
		// dangling metaObject. Measured, reproduced in forty lines of
		// plain Qt with no qtty in them, and with the segfault in
		// QMetaObject::cast() under QApplication::setStyle().
		//
		// The other path is safe and stays as it was: a plain
		// setStyle(new QWindowsStyle) re-entered the same way survives,
		// because nothing holds the style Qt is about to delete. That
		// asymmetry is why this is a test for one class rather than a
		// deferral of the whole rewrap.
		//
		// By CLASS NAME, since QStyleSheetStyle is private to Qt and is
		// not a QProxyStyle in Qt 6 -- measured, the chain ends at it and
		// baseStyle() is not reachable, so there is nothing to walk.
		//
		// Except that it may be a sheet over a style that is NOT this one,
		// set the same way before any widget was there. Asked through the
		// sheet, which hands a hint it does not know to what it covers; and
		// repaired only where nobody is inside setStyle(), by taking the
		// sheet off, putting GridStyle under it and laying it on again.
		QString sheet;
		if (qstrcmp(now->metaObject()->className(), "QStyleSheetStyle") == 0) {
			if (told || now->styleHint(kGridStyleHint) == kGridStyleAnswer)
				return QObject::eventFilter(o, e);
			sheet = qApp->styleSheet();
			rewrapping_ = true;
			qApp->setStyleSheet(QString());
			now = QApplication::style();
		}
		// Wrap what the application chose. setStyle() adopts the argument
		// and deletes the previous style, so the base has to be one Qt is
		// not about to delete: take a fresh instance of the same key rather
		// than the live pointer, which setStyle() would destroy underneath
		// the proxy that had just been given it.
		rewrapping_ = true;
		const QString name = Qtty::style_name(now);
		QStyle *const base = QStyleFactory::create(name);
		// The one it set is not deleted, though it no longer draws: the
		// program may hold it, and Qt would have kept it for as long as it
		// was the style. smplayer does, to put another base under it later,
		// and died there. Until it sets another.
		// The same one set twice is a program applying its settings again: on a
		// desktop Qt returns at once, and here it was deleted in its hands.
		if (kept_ && kept_ != now) kept_->deleteLater();
		kept_ = now;
		now->setParent(this);
		QApplication::setStyle(new GridStyle(
		    base ? base : QStyleFactory::create(QStringLiteral("Fusion"))));
		if (!sheet.isEmpty()) qApp->setStyleSheet(sheet);
		rewrapping_ = false;
		qCDebug(lc_application, "the application's style %s is wrapped in"
		        " qtty's again%s", qPrintable(name),
		        sheet.isEmpty() ? "" : ", under its style sheet");
		return QObject::eventFilter(o, e);
	}
private:
	// A STYLE GIVEN TO ONE WIDGET. `bar->setStyle(new QProxyStyle)` is how a
	// program changes one thing about one widget -- qterminal's tabs draw
	// the current one bold -- and a proxy with no base takes the desktop's,
	// so that widget alone was Fusion's pixels: a tab two rows high and
	// white. The proxy keeps what it changes and has this style under it, as
	// it has the desktop's there. A style that is no proxy has nothing under
	// it to replace, and the widget goes back to the application's.
	//
	// Behind a style sheet the widget's style cannot be reached, so any sheet
	// over it is taken off for that long: its own, its parents' and the
	// application's. Not from inside setStyle(), as above; the polish is
	// still to come. A view's headings share its sheet and so its style, and
	// Clementine's were white blocks between their names.
	void keep_widget(QObject *o, bool told) {
		auto *const w = qobject_cast<QWidget *>(o);
		if (!w || !w->testAttribute(Qt::WA_SetStyle)
		    || w->style()->styleHint(kGridStyleHint) == kGridStyleAnswer)
			return;
		if (qstrcmp(w->style()->metaObject()->className(), "QStyleSheetStyle") != 0) {
			put_under(w);
			return;
		}
		if (told) return;
		QVector<QPair<QWidget *, QString>> sheets;
		rewrapping_ = true;
		const QString all = qApp->styleSheet();
		if (!all.isEmpty()) qApp->setStyleSheet(QString());
		for (QWidget *over = w; over; over = over->parentWidget()) {
			if (over->styleSheet().isEmpty()) continue;
			sheets.append(qMakePair(over, over->styleSheet()));
			over->setStyleSheet(QString());
		}
		if (qstrcmp(w->style()->metaObject()->className(), "QStyleSheetStyle") != 0)
			put_under(w);
		rewrapping_ = true;
		for (int i = int(sheets.size()) - 1; i >= 0; --i)
			sheets[i].first->setStyleSheet(sheets[i].second);
		if (!all.isEmpty()) qApp->setStyleSheet(all);
		rewrapping_ = false;
	}
	// WHAT THE PROGRAM'S OWN STYLE SAYS OF A WIDGET'S HEIGHT. Its drawing is
	// this library's, but a style also arranges the widgets it is shown, and
	// a program may leave that to it: Qt Creator's bars are held to one row by
	// their style's polish() and by nothing else, and the one over its editor
	// stood twenty rows high. Only a class the program wrote, since a plain
	// proxy has nothing to say. The pixels are a line and the air round it, so
	// they come out as the whole rows that fit in them, and never none.
	void heights_of_theirs(QObject *o) {
		auto *const w = qobject_cast<QWidget *>(o);
		const QStyle *const theirs = kept_.data();
		// By typeid: a class without Q_OBJECT has its parent's metaObject.
		if (!w || !qobject_cast<const QProxyStyle *>(theirs)
		    || w->testAttribute(Qt::WA_SetStyle)
		    || typeid(*theirs) == typeid(QProxyStyle))
			return;
		const int least = w->minimumHeight(), most = w->maximumHeight();
		kept_->polish(w);
		const auto rows = [](int px) {
			const int ch = GridMetrics::ch();
			return px <= 0 || px >= QWIDGETSIZE_MAX ? px : qMax(1, px / ch) * ch;
		};
		if (w->minimumHeight() == least && w->maximumHeight() == most) return;
		if (w->minimumHeight() != least)
			w->setMinimumHeight(rows(w->minimumHeight()));
		if (w->maximumHeight() != most)
			w->setMaximumHeight(rows(w->maximumHeight()));
		qCDebug(lc_application, "the program's style holds a %s to %d..%d"
		        " pixels in height", w->metaObject()->className(),
		        w->minimumHeight(), w->maximumHeight());
	}
	void put_under(QWidget *w) {
		QStyle *const own = w->style();
		const QString name = Qtty::style_name(own);
		rewrapping_ = true;
		if (Qtty::widget_style(own)) w->updateGeometry();
		else w->setStyle(nullptr);
		rewrapping_ = false;
		qCDebug(lc_application, "the style %s of a %s has qtty's under it",
		        qPrintable(name), w->metaObject()->className());
	}
	bool rewrapping_ = false;
	QPointer<QStyle> kept_;
};
} // namespace

QStyle *widget_style(QStyle *wanted) {
	if (!wanted || !s_setup_done
	    || wanted->styleHint(QStyle::StyleHint(kGridStyleHint)) == kGridStyleAnswer)
		return wanted;
	auto *const proxy = qobject_cast<QProxyStyle *>(wanted);
	if (!proxy) return nullptr;
	QStyle *const base = QStyleFactory::create(Qtty::style_name(wanted));
	proxy->setBaseStyle(new GridStyle(
	    base ? base : QStyleFactory::create(QStringLiteral("Fusion"))));
	return proxy;
}

// ---- a link the application offers, and a terminal with no browser --------
//
// QDesktopServices::openUrl() is what an ordinary Qt program calls from a
// Help -> Website action, from an About box, from QLabel::linkActivated and
// from QTextBrowser::anchorClicked. Measured with a standalone program under
// the offscreen platform prepare_environment() pins, before any of this was
// written:
//
//     openUrl("https://...")              false, and a qWarning
//     openUrl("mailto:...")               false, and a qWarning
//     with a setUrlHandler registered     TRUE, and the handler got the QUrl
//     a scheme with no handler            still false
//
// The warning is Qt's own -- "This plugin does not support
// QPlatformServices::openUrl() for '<url>'" -- and qtty makes it QUIETER
// than bare offscreen would. The deferring handler at the top of this file
// holds it while stderr is the terminal and flushes it at exit, which is
// right for every other diagnostic and is exactly wrong for this one: the
// user presses Enter on a link, no frame changes, nothing happens, and the
// only explanation arrives at the shell prompt after the program has gone.
//
// That the registry intercepts at all is the whole reason this is fixed
// here rather than application by application: an unmodified program keeps
// the standard spelling and starts working. Compare the tray and the drag,
// where an adopter has to write something.
//
// WHY setup() AND NOT exec(). The documented call order is
// prepare_environment() -> QApplication -> setup() -> build the widgets ->
// exec(), so a handler installed here is in place BEFORE any application
// code that might install one of its own -- and Qt keeps one handler per
// scheme, the last registration winning. An application that wants
// something else therefore gets it by writing ordinary Qt, with no qtty API
// to learn and nothing to switch off. Installing from exec() would reverse
// that and silently override the application.
//
// WHY http AND https ONLY. Those two have an answer that is right on every
// terminal, because a link is text and text is what a terminal carries.
// mailto: and file: have no such answer -- a mail composer is a different
// program, and a file: URL on a remote host names a file the user is not
// looking at -- so they fall through to Qt's false, which an application
// can see and act on. A guess made on its behalf is worse than a refusal it
// can read.
//
// WHY NOT LAUNCH A BROWSER. shell_out() plus xdg-open is the obvious answer
// and it is wrong in both of the situations a terminal program is actually
// in: over ssh it opens a browser on the WRONG MACHINE, and on a headless
// host it opens one nobody can see. qtty cannot tell either state from the
// inside -- DISPLAY says whether this machine has a display, not whether
// the terminal is on it -- so the choice is not between a good mechanism
// and a safe one. It is between a mechanism that is right everywhere and
// one that is right where its author happened to be sitting.
//
// WHY THE CLIPBOARD. It is the only mechanism available here with that
// property. AnsiBackend::watch_clipboard() forwards a QClipboard change as
// OSC 52, and the terminal EMULATOR executes it -- on the user's own
// machine, at the far end of the ssh connection -- so the link lands where
// the user's browser is rather than where the process is. That path is
// already measured through tmux and over ssh.
//
// WHY A DIALOG, AND WHY IT IS NOT INTRUSIVE. On a desktop this same call
// opens an ENTIRE BROWSER WINDOW over whatever the user was doing. A box
// naming the link is less than the platform contract rather than more --
// and since the defect being fixed is an activation that changes nothing on
// screen, silence is the one answer that cannot be right.
namespace {

// The object QDesktopServices hands the link to. A named class with a slot
// rather than a lambda, because the registration has only one shape:
// setUrlHandler() takes a receiver and a method NAME and invokes it through
// the meta-object, so the receiver has to be moc'd. That is what the .moc
// at the bottom of this file is for -- the arrangement tray.cpp already
// uses, and the reason this file has one at all.
class UrlOpener : public QObject {
	Q_OBJECT
public:
	using QObject::QObject;
public slots:
	void open_url(const QUrl &url);
};

// How wide the box's text may be, in characters.
//
// Measured rather than chosen: the first version of this dialog handed
// QMessageBox one 104-character line and came out 1115 pixels -- 111 cells,
// wider than the 80-column terminal it would have been drawn on, with the
// difference clipped. GridGuard printed the geometry; nothing else would
// have said a word, because the box is correct on a desktop and correct on
// a wide terminal.
//
// The terminal's own width when a backend is driving, which is the case
// that matters, and 80 otherwise -- the width a terminal has when nobody
// has said. Ten cells come off for what is not text: the icon, the frame
// and the margins, which measured about seven and a half above.
int message_columns() {
	const QSize cells = terminal_cells();
	return qMax(16, (cells.width() > 0 ? cells.width() : 80) - 10);
}

// Fold `text` to `cols` columns, breaking at a space where it can and
// through a word where it cannot.
//
// The second half is the reason this is here rather than QLabel's own word
// wrap: a URL is ONE WORD, so a wrapping label leaves it whole and makes
// the box as wide as the link. Breaking it looks worse than eliding and is
// the better answer here, because the clipboard already holds the URL
// exactly -- what is on the screen is for reading, and all of it is
// readable folded. An elision would be the only copy of the link the user
// can see, with the middle missing.
QString fold_to_columns(const QString &text, int cols) {
	const int width = qMax(8, cols);
	QStringList out;
	// Paragraphs first, so the blank line the message asks for survives.
	const QStringList paragraphs = text.split(QLatin1Char('\n'));
	for (const QString &para : paragraphs) {
		const QStringList words =
		    para.split(QLatin1Char(' '), Qt::SkipEmptyParts);
		if (words.isEmpty()) { out.append(QString()); continue; }
		// IN CELLS, which this counted in code units -- and the comment on
		// message_columns() above says "in characters", which is a cell
		// only while the text is ASCII. QUrl::toString() answers
		// PrettyDecoded, so a path with CJK in it arrives here as CJK
		// rather than as percent-encoding, and a character of it is two
		// cells.
		//
		// Measured 2026-10-22 on a link with a 150-character CJK path: the
		// fold left a line of 140 CELLS in a box 50 cells wide, so ninety
		// cells of the URL were cut off -- and the box exists to be READ,
		// the clipboard already holding the link exactly.
		//
		// elide_to_cells with ElideNone is the break-through-a-word cut in
		// cells: that mode truncates with no marker, which is what this
		// wants, and it cuts at a cluster boundary -- so the mid() below
		// resumes on one too, where mid(width) split a surrogate pair.
		QString line;
		for (QString word : words) {
			while (text_cells(word) > width) {
				if (!line.isEmpty()) { out.append(line); line.clear(); }
				const QString head =
				    elide_to_cells(word, width, Qt::ElideNone);
				if (head.isEmpty()) break;         // no progress to be made
				out.append(head);
				word = word.mid(head.size());
			}
			// The line-filling half is correct and is NOT defended by a
			// sabotage, which is measured rather than assumed: breaking a
			// word on code units reddens the check that watches this, and
			// filling a LINE on them does not, because the only caller's
			// wide text is a URL and a URL is one word. The sentence
			// appended after it is this library's own English. The entry
			// written for it was withdrawn rather than left passing, and
			// the expression stays in cells because the function is
			// general and its name says what unit it folds to.
			if (line.isEmpty()) line = word;
			else if (text_cells(line) + 1 + text_cells(word) <= width)
				line += QLatin1Char(' ') + word;
			else { out.append(line); line = word; }
		}
		if (!line.isEmpty()) out.append(line);
	}
	return out.join(QLatin1Char('\n'));
}

void UrlOpener::open_url(const QUrl &url) {
	// ENCODED: what goes on the clipboard has to be what the user pastes into
	// a browser or a message. toString() decodes for reading, and a link to
	// "my%20report.pdf" came out in two words, of which a chat linked the
	// first. The box is for reading, so there the letters are letters, and
	// only a space stays encoded, a link being one word.
	const QString link = QString::fromLatin1(url.toEncoded());
	const QString text = url.toString(QUrl::EncodeSpaces);
	if (QClipboard *board = QGuiApplication::clipboard())
		board->setText(link);
	// QUEUED, and this is the load-bearing half of the design rather than a
	// tidy-up. openUrl() returns immediately on every desktop platform and
	// an application is entitled to code written against that: it may
	// activate a link from inside a slot that is part-way through
	// something, or from a nested loop of its own. Running a modal's nested
	// event loop inside this function would change what openUrl() promises
	// its caller and can re-enter whatever called it. So the handler copies,
	// posts, and returns at once; the box goes up on the next turn of
	// whichever loop is running.
	//
	// Captured by VALUE. The QUrl belongs to the caller and the box is built
	// on a later turn, by which time a reference would name whatever has
	// since replaced it on the caller's stack.
	QTimer::singleShot(0, qApp, [text] {
		// Parented to the modal that is up, where there is one, so a link
		// inside an About box does not put its answer behind the box the
		// user clicked it in. Read when the timer fires rather than when
		// the link was activated: the dialog may have closed in between,
		// and the right parent is then nobody -- which the compositor
		// already handles by centring an unparented dialog in the terminal.
		const QString body = fold_to_columns(
		    text + QStringLiteral("\n\nCopied to the clipboard. A terminal"
		                          " has no browser of its own, so paste it"
		                          " wherever you want it opened."),
		    message_columns());
		auto *box = new QMessageBox(
		    QMessageBox::Information, QStringLiteral("Link"), body,
		    QMessageBox::Ok, QApplication::activeModalWidget());
		box->setAttribute(Qt::WA_DeleteOnClose);
		// show() with the modality set rather than exec(), for the reason
		// the queue exists: exec() would run a nested event loop here and
		// block whatever code the timer interrupted. Enter and Escape both
		// dismiss it without a line of key handling -- QMessageBox makes a
		// lone Ok button both the default and the escape button -- and the
		// suite asserts that rather than this comment asserting it.
		box->setWindowModality(Qt::ApplicationModal);
		box->show();
	});
}

} // namespace

void install_url_handlers() {
	// One object for the life of the application, and parented to it.
	// QDesktopServices keeps the receiver as a plain pointer and drops the
	// registration when it is destroyed, so a handler whose receiver has
	// gone is a scheme that silently stopped working -- the reason this is
	// neither a local nor a leak.
	static QPointer<UrlOpener> opener;
	if (!opener) opener = new UrlOpener(qApp);
	QDesktopServices::setUrlHandler(QStringLiteral("http"), opener, "open_url");
	QDesktopServices::setUrlHandler(QStringLiteral("https"), opener, "open_url");
}

bool shell_out(const std::function<void()> &body) {
	// The backend that currently has the screen, which is the same thing the
	// fatal path asks for a few lines above. A STACK rather than a pointer
	// because one backend may be constructed inside another's lifetime, and
	// the top is the one drawing -- terminal_owner.h says why at length.
	ITerminalBackend *owner = g_backend;
	if (owner) owner->suspend();
	// Restored by a destructor rather than by a line after the call. `body`
	// is the caller's code and may throw; a terminal left on the alternate
	// screen in raw mode with the cursor hidden is the damage this library
	// takes most trouble to prevent, and it would be reintroduced here by
	// the one path nobody tests.
	struct Retake {
		ITerminalBackend *b;
		~Retake() { if (b) b->resume(); }
	} retake{owner};
	// Run whatever happened above: a program whose output is a pipe has no
	// terminal to hand over and its work should still be done. That is what
	// the false return is for -- it reports what was handed over, not
	// whether the body ran.
	body();
	return owner != nullptr;
}

void setup(QApplication &app) {
	// Held from here on, and released by the backend when it gives the
	// terminal back. Installed in setup() rather than in the backend because
	// a warning emitted before the first frame is on the same screen.
	g_previous = qInstallMessageHandler(deferring_handler);
	// And said at exit, because a program that never takes a screen never
	// calls suspend() and would otherwise drop them. Measured: a program that
	// calls setup(), warns about a substituted font and returns from main
	// printed nothing at all -- the warning was held for a terminal it never
	// took, and the deferral has no other end.
	//
	// atexit rather than qAddPostRoutine, because the flush has to happen for
	// a plain exit(3) too and not only for QCoreApplication teardown.
	// g_deferred is constructed before this runs, so it is destroyed after --
	// the handler cannot be reading a dead vector. _exit(2) still skips it,
	// which is the abrupt path and is what the control check asserts.
	std::atexit(flush_deferred_messages);
	// Bundled-font provisioning (section 5.3) is later Phase-2 work; DejaVu Sans
	// Mono is the interim source of integral metrics, asserted as designed --
	// and now the default rather than the only answer. grid_font_request()
	// reads the application's set_font() and the user's QTTY_FONT, in that
	// order, and says why in grid.h.
	QFont f = grid_font_request();

	// Hinting is the fourth ambient lever, and it was the one nothing pinned.
	// The first three -- platform, platform theme, scaling -- are environment
	// variables and are pinned in prepare_environment(); this one arrives from
	// the user's fontconfig, which no variable overrides, so it has to be
	// asked for on the font itself.
	//
	// It decides whether the metrics are whole numbers at all. Measured on
	// this machine, same font file, same Qt, DejaVu Sans Mono at pixel size
	// 16, varying only the hinting preference:
	//
	//     PreferFullHinting                  advance 10.0000  height 19.0000
	//     Default/NoHinting/VerticalHinting  advance  9.6250  height 18.6406
	//
	// The second row is what a STOCK Debian gives, because
	// /etc/fonts/conf.d/10-hinting-slight.conf makes hintslight the packaged
	// default -- and against those metrics grid_font_problem() refuses and
	// qFatal() aborts. So every qtty program failed to start for any user who
	// had not, somewhere in their own fontconfig, turned full hinting on.
	// Found by running the suite from a second account on the machine that
	// has always passed it: the tree's 10x19 cell was that account's
	// fontconfig, not a property of the font.
	//
	// Asking for full hinting here is therefore not a rendering preference.
	// It is the same argument as the theme pin one function up -- a terminal
	// program must not inherit the desktop's configuration -- with a sharper
	// edge, because this lever does not change how qtty looks, it decides
	// whether qtty runs. It also costs nothing to what is already recorded:
	// 10x19 is exactly what design.md section 16 measured and what both
	// snapshot fixtures were taken against, so the pin makes the fixtures
	// independent of whose account renders them rather than moving them.
	//
	// The guard below stays, and now guards the case it was written for: a
	// font that cannot carry the grid even when asked properly.
	// Asked for in grid_font_request() now, so that a font named by an
	// application or by the environment is hinted the same way the default
	// is -- the lever decides whether metrics are integral, and a font
	// chosen elsewhere needs it at least as much. Repeated here costs
	// nothing and keeps this function readable on its own.
	f.setHintingPreference(QFont::PreferFullHinting);

	// A hard startup error, not a rendering glitch (section 5.3, risk R3). The
	// check this replaced was a Q_ASSERT_X comparing the advance of 'i' with
	// that of 'M': it tested monospace-ness rather than integral metrics, and
	// being an assert it compiled out in release, so no shipping build carried
	// R3's mitigation at all. qFatal is deliberate -- every column the grid
	// computes from here is wrong, and failing at the point of cause is worth
	// more than a screen that degrades a little further with each column.
	// Said BEFORE the refusal below, and that order is the point: a font the
	// grid rejects is often not the font that was asked for, and a message
	// naming the requested family sends the reader to fix something that is
	// not wrong. Both sentences arrive now that a fatal message flushes what
	// was held.
	if (const QString subst = grid_font_substitution(f); !subst.isEmpty())
		qCWarning(lc_application, "qtty: %s", qPrintable(subst));
	// Said before the refusal below for the same reason the substitution is:
	// a font that is about to be refused should not also be reported for its
	// leading, and a font that is merely odd should say so while it still can.
	if (const QString lead = grid_font_leading(f); !lead.isEmpty())
		qCWarning(lc_application, "qtty: %s", qPrintable(lead));
	// AND THE LEVERS, because this is the fatal a deployment actually
	// meets and it was mute about recovery. The comment on apply_font_now()
	// says the substitution and leading warnings "are startup advice about
	// a font the program is stuck with" -- so startup is where advice
	// belongs, and the sentence that ends the process carried none of it.
	//
	// The history is the argument: stock Debian's slight hinting gave
	// advance 9.625 and height 18.6406, so every qtty program failed to
	// start for any user who had not turned full hinting on somewhere in
	// their own fontconfig. That cause is pinned now, a few lines above.
	// What is left is a font that genuinely cannot carry the grid, and the
	// two things that change it are an environment variable and a call.
	//
	// prepare_environment() is deliberately NOT named: the hinting pin is
	// in setup() itself, so it applies whether or not the application
	// called it, and sending a reader there would be sending them to
	// something that is not wrong.
	if (const QString problem = grid_font_problem(f); !problem.isEmpty()) {
		// AND WHICH FONTS, because the two levers above still left the
		// reader to guess a family. Asked at the size in use, since
		// integrality is a property of the pair. Six is a sentence rather
		// than a catalogue, and an empty answer is the real one a minimal
		// image gives -- worth saying plainly, because "no family here
		// works" sends somebody to install one instead of trying names.
		const QStringList ok = grid_font_candidates(f.pixelSize(), 6);
		// THE EMPTY BRANCH NEEDS A LEVER OF ITS OWN, and it is the one
		// that fires where this matters: a minimal image with no usable
		// family installed cannot act on "set QTTY_FONT to a fixed-pitch
		// font", there being none to name. QTTY_FONT_FILE is the answer
		// grid_font_request() already implements -- a file supplies a
		// family the machine has not installed -- and saying so turns the
		// one hopeless-looking case into the one with a definite remedy.
		const QString advice = ok.isEmpty()
		    ? QStringLiteral("no family on this machine passes that test,"
		                     " so set QTTY_FONT_FILE to a font file")
		    : QStringLiteral("these pass: %1")
		          .arg(ok.join(QStringLiteral(", ")));
		qFatal("qtty: the grid needs a font with integral metrics: %s"
		       " -- set QTTY_FONT to a fixed-pitch font, or call"
		       " Qtty::set_font(); %s",
		       qPrintable(problem), qPrintable(advice));
	}

	// The fifth ambient lever, and it is read from the user's desktop rather
	// than from anything qtty pins. Qt flashes a text caret every
	// cursorFlashTime -- 1000 ms on a stock desktop -- and on a terminal the
	// caret IS the terminal's own cursor, which the backend places with
	// ESC[?25h. So every repaint the blink causes is a frame nobody can see:
	// the widget is asked to paint, the compositor composes, the diff finds
	// the one caret cell changed, and the terminal is told to paint a block
	// under a cursor it is already drawing.
	//
	// Measured on the chat example, one keystroke and then nothing touched:
	//
	//     +   5.1 ms  234 bytes   the keystroke
	//     + 481.5 ms   33 bytes   the caret cell cleared
	//     + 953.1 ms   38 bytes   and painted again
	//     +1430.6 ms   33 bytes
	//
	// on for ever at half the flash interval, about 75 bytes a second, for a
	// program sitting untouched. Over ssh that is a link that can never go
	// idle after the user has typed one character.
	//
	// It starts on the KEYSTROKE and not on focus, which is why this was
	// missed: section 8.112 measured a focused QLineEdit over three idle
	// seconds, found zero frames, and concluded that the blink cannot start
	// because Qt only blinks for a widget in an ACTIVE window and no window
	// activates here. The first half of that is true and the conclusion is
	// not -- the probe never typed into the field, so it never reached the
	// state that starts the timer.
	//
	// Zero rather than a smaller number: Qt documents 0 as "do not flash",
	// and a caret that is drawn steadily is right here, since the terminal's
	// cursor is what the user actually sees.
	QApplication::setCursorFlashTime(0);

	const QFontMetrics fm(f);
	// A STRING's advance, which counts letter spacing where a QChar's does
	// not: the grid can carry spacing since 8.809.
	GridMetrics::set(fm.horizontalAdvance(QStringLiteral("M")), fm.height());
	app.setFont(f);
	auto *fonts = new FontEnforcer;
	fonts->base = f;
	fonts->setParent(&app);
	app.installEventFilter(fonts);
	// KEPT, so a font chosen later can reach it. The alternative was
	// findChildren<FontEnforcer *>(), which does not compile: the class
	// carries no Q_OBJECT -- deliberately, it being file-local to this
	// translation unit -- and findChildren static-asserts on that. A
	// QPointer rather than a raw one because the enforcer is parented to
	// the application and an application can be destroyed and rebuilt in
	// one process, which this library's own suite does hundreds of times.
	s_fonts = fonts;
	s_setup_done = true;
	// THE APPLICATION'S OWN STYLE BECOMES THE BASE, which is what design.md
	// section 12 promises -- "an app's custom style is not lost, it becomes
	// GridStyle's proxy base" -- and what a hardwired Fusion here did not do.
	// A program that chose a style before setup() lost it, and the document
	// and the code disagreed about that until the copyright holder settled it
	// in the document's favour.
	//
	// A FRESH instance of the same key rather than the live pointer, because
	// setStyle() adopts its argument and deletes the previous style: handing
	// the proxy the pointer Qt is about to destroy leaves a dangling base.
	// The re-wrapping filter below has taken that care since it was written,
	// and this is the same care at setup rather than a new idea.
	//
	// `name()` round-trips: it answers lowercase ("fusion", "windows") and
	// QStyleFactory::create() is case-insensitive -- measured on both keys
	// this machine has. A style the factory cannot rebuild, which is what a
	// stylesheet's private QStyleSheetStyle looks like from here, answers
	// null and falls back to Fusion, matching what the filter below does by
	// declining to wrap that case at all.
	QStyle *const chosen = app.style();
	QStyle *rebuilt = chosen ? QStyleFactory::create(Qtty::style_name(chosen))
	                         : nullptr;
	if (!rebuilt) rebuilt = QStyleFactory::create(QStringLiteral("Fusion"));
	app.setStyle(new GridStyle(rebuilt));
	// And put it back if the application installs one of its own.
	//
	// QApplication::setStyle() REPLACES, so a program that sets a style
	// after setup() -- to supply toolbar icons, say, which is an ordinary
	// thing for a Qt program to want -- deleted GridStyle and with it every
	// Channel A drawing in the program. Silently, everywhere at once, and
	// with nothing to attribute it to: a surveyed sibling does exactly this
	// today.
	//
	// GridStyle is a QProxyStyle, so the answer is to WRAP rather than to
	// refuse: the application's style becomes the base, GridStyle answers
	// what it knows about cells, and everything else falls through to the
	// style the application asked for. It keeps its icons and its hints and
	// the terminal keeps its drawing.
	//
	// Watched through QEvent::StyleChange, which Qt sends to every widget
	// when the application style changes -- there is no application-level
	// signal for it. The guard is not optional: setting the style inside the
	// handler sends another round of the same event.
	app.installEventFilter(new StyleKeeper(&app));
	// Lets an ICellPainted widget paint itself in cells instead of going
	// through Channel B (section 5.3, risk R5). Inert in a GUI build by
	// construction: with no cell device being rendered into, the filter stands
	// down and the widget paints normally.
	hold_terminal();
	install_early_dialogs(app);
	QObject::connect(&app, &QApplication::focusChanged, &app,
	                 [](QWidget *, QWidget *now) { note_focus_told(now); });
	install_cell_paint_filter(app);
	fill_empty_clipboard();
	set_theme(CellTheme::terminal_default());

	// A link the application offers is answered rather than dropped on the
	// floor. What that answer is, and why it is installed from HERE rather
	// than from exec(), is written out above UrlOpener -- in short, an
	// application registering a handler of its own afterwards wins, and
	// that ordering is the escape hatch.
	install_url_handlers();

	// The guard is installed in debug builds and compiled out of release, as
	// the design specifies. Tests install it explicitly whatever the build,
	// since section 9 asks for it to run as an assertion in every test.
#ifndef QT_NO_DEBUG
	GridGuard::install(app);
#endif

	// design.md section 7 promises Tier 1 is free -- "style metrics differ, so the
	// same layout compacts automatically" -- and it was not free for any
	// layout with slack in it, which is most of them. QBoxLayout hands
	// leftover space to its items in shares that are not cell multiples, and
	// what that costs is not untidiness: measured across the suite, content
	// under an off-grid coordinate lands a WHOLE CELL from where it belongs,
	// 35 times.
	//
	// The policy is rounding each edge to the nearest cell, and that it
	// cannot overlap two disjoint siblings is a proof rather than a sample:
	// rounding is monotonic, so a.right + 1 <= b.left survives it. The one
	// case where it does overlap is two widgets inside a single cell, which a
	// cell renderer cannot draw whatever their geometry says.
	//
	// Turning it on was held open as a decision until the effect on a real
	// tree was measured rather than argued. Measured: the whole suite passes
	// with it installed, both snapshot fixtures included, and the only two
	// checks that change are the two written to assert the UNSNAPPED state.
	// Nothing else in 662 moved.
	//
	// It goes here rather than being left to applications for the reason the
	// font enforcer above gives for itself: an invariant the grid depends on
	// is the library's to hold, not a paragraph for every application to
	// obey. setup() is already the call that makes a program a terminal
	// program -- it installs GridStyle and restyles everything -- so a GUI
	// build that never calls it is unaffected, which is section 10.1's
	// inertness rule doing its job rather than being bypassed.
	GridSnap::install(app);
}

static bool s_composed = false;                 // render_once() has been used

void render_once(QWidget &win, CellBuffer &buf, QVector<CellImage> *placements) {
	s_composed = true;
	const RootPrerender root(&win);            // a window that is a surface
	CellPaintDevice dev(buf);
	QPainter p(&dev);
	EffectsOff off;
	quiet_effects(&win, off);
	win.render(&p, QPoint(), QRegion(),
	           QWidget::RenderFlags(QWidget::DrawWindowBackground | QWidget::DrawChildren));
	p.end();
	restore_effects(off);
	// After the painter is closed, for the reason cell_geometry.h gives: a
	// widget's own background fill writes whole Cells, so the attribute has
	// to be laid on top of the frame rather than under it.
	apply_blink(win, buf, dev.origin);
	underline_current_item(win, buf, dev.origin);
	dev.settle_placements();
	buf.images = dev.placements;
	if (placements) *placements = dev.placements;
}

static bool s_tuiActive = false;
// True while a backend is driving, which is NOT the same question as whether
// exec() is on the stack. backend.h supports an application running its own
// frame loop -- qtty-replay --ansi is one, and an adopted TUI codebase is the
// case the interface exists for -- and until this fell back to the ownership
// record, such a program answered false while a real AnsiBackend had the
// alternate screen. Overlay reads this to decide whether the runtime is
// compositing (overlay.cpp), so the false answer built a GUI twin window for
// a session whose frames qtty was already drawing.
bool is_tui_active() { return s_tuiActive || g_backend != nullptr; }
bool run_is_driven() { return g_session != nullptr; }

// Qtty's own, so grid_style.cpp can ask whether a set_font() call is late.
// Defined here rather than beside the flag it reads: the flag lives in the
// anonymous namespace with FontEnforcer, where a definition would have
// internal linkage and the one call site would not link -- which is how the
// first attempt was caught.
bool setup_has_run() { return s_setup_done; }

// A font chosen AFTER setup(), applied rather than merely reported. 8.516,
// taking the half 8.414 left to section 0b on the holder's instruction.
//
// The same five steps setup() takes, in the same order, because they are one
// sequence and a second spelling of it is this tree's most expensive habit:
// ask grid_font_request() (which reads the statics set_font() just wrote),
// measure, GridMetrics::set(), the application font, the enforcer's base.
//
// REFUSED RATHER THAN FATAL, which is the one place this must NOT copy
// setup(). There, a font whose metrics are not integral ends the program --
// right at startup, since a grid that cannot be laid is not a program that
// should carry on. Here the call comes from a running application, very
// likely a font picker in a preferences dialog, and killing it over a bad
// choice in a combo box is not a trade anybody would take. So the grid keeps
// what it has, the sentence says which font and why, and false tells the
// caller to put its statics back -- a refused call leaves nothing of itself
// behind, including the family it was asked to remember.
//
// The substitution and leading warnings are deliberately NOT repeated. They
// are startup advice about a font the program is stuck with; this caller can
// simply choose another, and a preferences dialog that emits two lines per
// keystroke of a font name is worse than one that emits none.
// The cell the grid was last fitted to (fit_grid_to_cell()), cleared when a
// font is applied by hand so the next frame fits that one too.
static QSize s_fitted_cell;

static bool install_grid_font(const QFont &f);

bool apply_font_now() {
	if (!qApp) return false;
	s_fitted_cell = QSize();
	return install_grid_font(grid_font_request());
}

void report_window_fit(QWidget *w, QSize cells) {
	if (!w || !w->isVisible()) return;
	const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
	if (cw <= 0 || ch <= 0) return;
	const QSize need((w->width() + cw - 1) / cw, (w->height() + ch - 1) / ch);
	const char *const said = "_qtty_fit_reported";
	const QSize before = w->property(said).toSize();
	if (need.width() <= cells.width() && need.height() <= cells.height()) {
		if (before.isValid()) {
			qCDebug(lc_application, "window \"%s\" (%s) fits the %dx%d terminal again",
			        qPrintable(w->windowTitle()), w->metaObject()->className(),
			        cells.width(), cells.height());
			w->setProperty(said, QVariant());
		}
		return;
	}
	if (before == need) return;
	w->setProperty(said, need);
	const QSize min = w->minimumSizeHint().expandedTo(w->minimumSize());
	qCInfo(lc_application,
	       "window \"%s\" (%s) is laid out at %dx%d cells and the terminal is"
	       " %dx%d: its minimum (%dx%d px) is larger, so part of it is shown"
	       " and it scrolls",
	       qPrintable(w->windowTitle()), w->metaObject()->className(),
	       need.width(), need.height(), cells.width(), cells.height(),
	       min.width(), min.height());
}

// LINES A ROW APART, before a cell of the terminal's own height. Qt 5 gives
// DejaVu Sans Mono, and nearly every other, a leading of -1 or -2 at every
// size but the sixteen this library starts from, and text of several lines is
// measured and drawn with it: in kitty's cell of 8x17 two lines asked for 32
// pixels and six for 92, which are one row and five, and a wrapped label lost
// its last line (8.901). At its own size the spacing still gives the grid the
// cell's shape, which is what a picture needs of it.
static QFont lines_a_row_apart(const QFont &fitted, const QFont &base,
                               QSize cell) {
	const int leading = QFontMetrics(fitted).leading();
	if (leading >= 0 || QFontMetrics(base).leading() < 0) return fitted;
	const QFont kept = grid_font_for_cell(base, cell, true);
	qCDebug(lc_application, "%s sets its lines %d pixels closer than its height"
	        " at %d pixels, so the grid for a cell of %dx%d keeps it at %d",
	        qPrintable(fitted.family()), -leading, fitted.pixelSize(),
	        cell.width(), cell.height(), kept.pixelSize());
	return kept;
}

// The terminal's cell, as the grid's shape (8.809). Asked by the frame loop
// with what the backend reports; does nothing until the cell is known or
// when it has not changed, and nothing under QTTY_GRID=font.
bool fit_grid_to_cell(QSize cell) {
	if (!qApp || !setup_has_run()) return false;
	if (!cell.isValid() || cell == s_fitted_cell) return false;
	// Believed within the bounds terminal_pixels() keeps: the answer comes
	// from outside and sizes every widget.
	if (cell.width() < 3 || cell.width() > 128 || cell.height() < 6
	    || cell.height() > 256)
		return false;
	s_fitted_cell = cell;
	if (qgetenv("QTTY_GRID") == "font") return false;
	// ITS SHAPE, AND NOT ITS SIZE ON A DENSE SCREEN. A program's own pixels --
	// a box of 44 for a label, a margin of 50 -- hold half the characters on
	// a grid of 16x32, so labels lose their ends: bbq-predictor's `29 C` was
	// `9 C` under tmux, which says 16x32 when its client has said nothing. So
	// a cell twice the font's own is two of the grid's pixels to one, which is
	// what a desktop's device pixel ratio is, and a picture is still rendered
	// in the terminal's own pixels.
	const QFont base = grid_font_request();
	const int own = QFontMetrics(base).height();
	const int dense = own > 0 ? qMax(1, qRound(double(cell.height()) / own)) : 1;
	const QSize grid(qRound(double(cell.width()) / dense),
	                 qRound(double(cell.height()) / dense));
	if (dense > 1)
		qCDebug(lc_application, "the terminal's cell of %dx%d is %d times the"
		        " font's own height of %d, so the grid is fitted to %dx%d",
		        cell.width(), cell.height(), dense, own, grid.width(),
		        grid.height());
	const QFont f = lines_a_row_apart(
	    grid_font_for_cell(base, grid, grid_font_size_chosen()), base, grid);
	const QFontMetrics fm(f);
	if (fm.horizontalAdvance(QStringLiteral("M")) == GridMetrics::cw()
	    && fm.height() == GridMetrics::ch()
	    && f.letterSpacing() == qApp->font().letterSpacing())
		return false;
	return install_grid_font(f);
}

// What the kernel said of it before any run, for terminal_area().
static QSize s_cells_before;

bool fit_grid_to_terminal(int terminal) {
	winsize ws{};
	if (ioctl(terminal, TIOCGWINSZ, &ws) != 0) ws = winsize{};
	s_cells_before = QSize(ws.ws_col, ws.ws_row);    // empty where it has none
	if (!ws.ws_col || !ws.ws_row || !ws.ws_xpixel || !ws.ws_ypixel) {
		qCDebug(lc_application, "descriptor %d gives no size in pixels, so the"
		        " grid is fitted when the terminal answers", terminal);
		return false;
	}
	// Rounded down: what is left over is the terminal's margin.
	const QSize cell(ws.ws_xpixel / ws.ws_col, ws.ws_ypixel / ws.ws_row);
	qCDebug(lc_application, "the kernel gives the terminal's cell as %dx%d",
	        cell.width(), cell.height());
	return fit_grid_to_cell(cell);
}

// WHAT AN APPLICATION PLACED BY HAND STAYS WHERE IT WAS IN CELLS. Its
// constructor runs before the terminal has said how large its cell is, so a
// label moved to the pixel after the last one's width was placed on a grid of
// 10 and drawn on one of 16: the words of Qt's draggabletext example lay over
// one another, "QtAcadeis wheyou". A layout is laid out again by what follows
// a new grid; a widget nobody lays out has only the geometry it was given.
//
// Not the insides of Qt's own containers, which place their parts whenever
// they are resized, as they are about to be.
struct Placed { QPointer<QWidget> widget; QRect geometry; };

static QVector<Placed> placed_by_hand() {
	QVector<Placed> out;
	const auto widgets = QApplication::allWidgets();
	for (QWidget *w : widgets) {
		const QWidget *in = w->parentWidget();
		if (!in || w->isWindow() || in->layout() || w->geometry().isEmpty()
		    || w->windowType() == Qt::SubWindow)
			continue;
		if (qobject_cast<const QAbstractScrollArea *>(in)
		    || qobject_cast<const QMainWindow *>(in)
		    || qobject_cast<const QSplitter *>(in)
		    || qobject_cast<const QTabWidget *>(in)
		    || qobject_cast<const QTabBar *>(in)
		    || qobject_cast<const QAbstractSpinBox *>(in)
		    || qobject_cast<const QComboBox *>(in)
		    || qobject_cast<const QLineEdit *>(in)
		    || qobject_cast<const QAbstractButton *>(in)
		    || qobject_cast<const QMenuBar *>(in)
		    || qobject_cast<const QMenu *>(in)
		    || qobject_cast<const QWizard *>(in))
			continue;
		// A scroll area's own content is sized by the area.
		if (const auto *area =
		        qobject_cast<const QAbstractScrollArea *>(in->parentWidget()))
			if (area->viewport() == in) continue;
		out.append({w, w->geometry()});
	}
	return out;
}

static void keep_in_cells(const QVector<Placed> &placed, int was_cw, int was_ch) {
	const double across = GridMetrics::cw() / double(was_cw);
	const double down = GridMetrics::ch() / double(was_ch);
	for (const Placed &p : placed) {
		// One that has moved was moved by its application, which heard of the
		// new grid by the same events as everybody.
		if (!p.widget || p.widget->geometry() != p.geometry) continue;
		const QRect &g = p.geometry;
		const int left = qRound(g.x() * across), top = qRound(g.y() * down);
		// A label round a picture is as large as the picture, whose pixels
		// are the same on any grid.
		const auto *label = qobject_cast<const QLabel *>(p.widget.data());
		if (label && label_has_picture(label)) {
			p.widget->move(left, top);
			continue;
		}
		p.widget->setGeometry(left, top,
		                      qRound((g.x() + g.width()) * across) - left,
		                      qRound((g.y() + g.height()) * down) - top);
	}
}

static bool install_grid_font(const QFont &f) {
	if (const QString problem = grid_font_problem(f); !problem.isEmpty()) {
		qCWarning(lc_application, "qtty: the grid needs a font with integral metrics, so"
		         " \"%s\" was not taken: %s -- the grid is unchanged",
		         qPrintable(f.family()), qPrintable(problem));
		return false;
	}
	const QFontMetrics fm(f);
	// THE GUARD IS GridMetrics::set()'s OWN, and it is why this is checked
	// here as well: a cell of zero divides into everything the grid computes
	// (8.478), and a font that passes grid_font_problem() with a zero
	// advance is not a case anybody has met -- but the late path is the one
	// that must not take the program down, so it declines instead.
	const int cw = fm.horizontalAdvance(QStringLiteral("M")), ch = fm.height();
	if (cw <= 0 || ch <= 0) {
		qCWarning(lc_application, "qtty: \"%s\" measures %dx%d, which is not a cell -- the"
		         " grid is unchanged", qPrintable(f.family()), cw, ch);
		return false;
	}
	const int was_cw = GridMetrics::cw(), was_ch = GridMetrics::ch();
	const QVector<Placed> placed = placed_by_hand();
	GridMetrics::set(cw, ch);
	qApp->setFont(f);
	// The enforcer holds a COPY, so it has to be told. Left stale it would
	// put every widget back to the old family on the next FontChange -- and
	// setFont() above raises one, so the undo would be immediate.
	if (s_fonts) s_fonts->base = f;
	// AND EVERY WIDGET IS TOLD, because Qt 5 does not tell them. Measured
	// after the base was updated: on Qt 6 setFont() above raises a
	// FontChange on the existing widgets and the enforcer corrects each one
	// to the new base, and on Qt 5 it does not -- the application font read
	// back as 24 while a label in a shown window stayed at 16, which would
	// draw text at the old size into the new cells.
	//
	// A synthetic FontChange rather than a second copy of the enforcer's
	// rule: the rule is its event filter, and the alternative is spelling
	// "take the base, keep the widget's own bold and italic" twice. Its
	// idempotence guard is what makes this safe to send to everything -- the
	// filter compares family and size and returns when they already match,
	// which is the same argument that stops its own setFont() recursing.
	const auto widgets = QApplication::allWidgets();
	for (QWidget *w : widgets) {
		QEvent fc(QEvent::FontChange);
		QApplication::sendEvent(w, &fc);
	}
	// AND THAT THE STYLE'S METRICS MOVED, since every one GridStyle answers
	// is a number of cells. A QTreeView asks for its indent and a header for
	// its section once and keeps the answer until a StyleChange; a tree's
	// rows stayed 19 pixels on a grid of 17, so each eighth or ninth row
	// had an empty one before it and its arrow across both (8.827, seen in
	// qtview on kitty). A second pass, so that nobody lays itself out at
	// the new metrics in a font it is about to lose; and over pointers that
	// notice a widget deleted by the one before it.
	QVector<QPointer<QWidget>> alive;
	const auto all = QApplication::allWidgets();
	for (QWidget *w : all) alive.append(w);
	for (const QPointer<QWidget> &w : std::as_const(alive)) {
		if (!w) continue;
		QEvent sc(QEvent::StyleChange);
		QApplication::sendEvent(w.data(), &sc);
	}
	keep_in_cells(placed, was_cw, was_ch);
	// And the windows, which are the right size in CELLS and the wrong size
	// in pixels until somebody multiplies again. The terminal has not
	// changed, so the cell count is the one it already reported.
	//
	// ONLY WHERE A TERMINAL IS ANSWERING. terminal_cells() is the backend's
	// size and is an INVALID QSize when nothing is driving -- which
	// setup_has_run() does not exclude, that being 8.512's whole point: a
	// program composing its own frames through render_once() has run setup()
	// and has no backend. Measured before this guard: the relayout resized
	// every window to 0x0, and what saved it was the layout refusing to
	// shrink below its minimum, which is luck rather than a rule.
	//
	// Nothing is owed in that case anyway. Such a program sizes its own
	// frame and reads GridMetrics for itself; resizing its windows to a
	// terminal qtty is not driving would be answering for somebody else.
	const QSize cells = terminal_cells();
	if (cells.isEmpty()) return true;
	relayout_live_routers(cells);
	// Views lay their items out at the StyleChange above, in the width the
	// window had then: a list whose delegate asks for the view's width had a
	// scroll bar for the pixels the window has since lost, in cells as wide as
	// before. The chat example, in kitty.
	for (const QPointer<QWidget> &w : std::as_const(alive))
		if (auto *view = qobject_cast<QAbstractItemView *>(w.data()))
			if (view->isVisible()) view->doItemsLayout();
	// AND A FULL REPAINT, not merely a frame. Every cell on the screen was
	// drawn at the old metrics, and the diff compares cells rather than
	// pixels -- so a cell whose glyph has not changed is a cell the next
	// frame would leave alone, at a size the terminal no longer uses.
	// redraw() is the call that exists for exactly this (8.318), and the
	// row in section 0b that asked for a late font named the resize and not
	// this; it is the half re-laying does not cover.
	redraw();
	return true;
}

// Asked of the backend while a run is in progress, and nothing outside one.
//
// This was a COPY taken at the top of exec(), on the reasoning that a stale
// answer after exec() returns is worse than none. The second half of that is
// right and is why the pointer is cleared below; the first half made the
// answer stale DURING the run as well, which is the case the reasoning was
// not about. `cell_px` is re-read on every SIGWINCH -- read_winch() asks for
// the geometry unconditionally, because a font-size change moves the cell
// without moving the cell COUNT -- so a snapshot taken before the loop
// answered with the size the terminal had at startup for the rest of the
// session, while the transmit path two files away used the new one.
//
// A caller still cannot be handed a stale answer: outside a run the pointer
// is null and the answer is the empty Capabilities, which is what "nothing
// was measured" means everywhere else.
// And the same fall-back, for the same seat. This asked exec()'s pointer
// alone, so an application driving its own loop -- the one arrangement that
// has no exec() to ask -- got the empty Capabilities, which reads as "nothing
// was negotiated" while the backend beside it had negotiated everything. The
// two records answer different questions and both are needed: exec() knows
// which backend is DRIVING THIS SESSION and goes on knowing it while the
// screen is handed to a child, and the ownership stack knows who HAS THE
// SCREEN when no exec() was involved.
Capabilities capabilities() {
	const ITerminalBackend *b = g_session ? g_session : g_backend;
	return b ? b->capabilities() : Capabilities{};
}

// qtty/audio.h, through whichever backend is driving -- the one
// capabilities() asks -- and nothing where none is.
static ITerminalBackend *audio_backend() {
	return g_session ? g_session : g_backend;
}

bool audio_available() {
	const ITerminalBackend *b = audio_backend();
	return b && b->audio_available();
}

bool notifications_available() {
	const ITerminalBackend *b = audio_backend();
	return b && b->notifications_available();
}

bool notify(const Notification &n) {
	ITerminalBackend *b = audio_backend();
	return b && b->notify(n);
}

int audio_open(int rate, int channels) {
	ITerminalBackend *b = audio_backend();
	return b ? b->audio_open(rate, channels) : 0;
}

qint64 audio_write(int stream, const QByteArray &pcm) {
	ITerminalBackend *b = audio_backend();
	return b ? b->audio_write(stream, pcm) : 0;
}

void audio_close(int stream) {
	if (ITerminalBackend *b = audio_backend()) b->audio_close(stream);
}

void audio_sync_next_frame(int stream, qint64 sample) {
	if (ITerminalBackend *b = audio_backend())
		b->audio_sync_next_frame(stream, sample);
}

// The same two records, asked the same way and in the same order, because
// the question is the same one: which backend is driving this program. What
// differs is only that the answer is read live rather than out of a
// negotiated snapshot -- see application.h for why it is not a field on
// Capabilities.
QSize terminal_cells() {
	const ITerminalBackend *b = g_session ? g_session : g_backend;
	return b ? b->size() : QSize();
}

QFont fixed_font(const QFont &otherwise) {
	if (!qApp || !setup_has_run()) return otherwise;
	// In points, as a system's font is: a program keeps pointSize() and sets
	// another by it, and one of pixels answers -1.
	const QFont grid = qApp->font();
	QFont font(grid.family());
	font.setPointSizeF(QFontInfo(grid).pointSizeF());
	font.setHintingPreference(grid.hintingPreference());
	qCDebug(lc_application, "the system's fixed font, asked for, is %s at %g"
	        " points and not %s", qPrintable(font.family()), font.pointSizeF(),
	        qPrintable(otherwise.family()));
	return font;
}

QRect terminal_area() {
	const QSize run = terminal_cells(), cells = run.isEmpty() ? s_cells_before : run;
	return cells.isEmpty() ? QRect()
	                       : QRect(QPoint(0, 0), GridMetrics::cells(cells.width(),
	                                                                cells.height()));
}

// Whether the terminal has the keyboard focus. application.h carries the
// measurement behind it and why it is not Qt's window activation.
//
// NOT ASKED OF THE BACKEND, and that is the one place this departs from its
// three neighbours. capabilities(), terminal_cells() and color_scheme() all
// ask whoever is driving, because the terminal answered a query and the
// answer is the backend's to hold. Focus is not a query -- it ARRIVES, as
// ESC[I and ESC[O, at the event sink -- so the backend never holds it and
// asking one would be asking the wrong object. The record is the library's
// instead, and it is a plain bool rather than an Optional for the reason
// application.h gives: silence means focused, so there is no third state to
// carry.
//
// It is therefore also the one of the four that answers OUTSIDE a run. The
// other three abstain there because a stale measurement is worse than none;
// this one has nothing to go stale -- true is what it means to have been
// told nothing, and that is as true between runs as during one.
static bool s_terminal_focused = true;
bool terminal_focused() { return s_terminal_focused; }
void set_terminal_focused(bool focused) { s_terminal_focused = focused; }

// The same two records again, asked in the same order and for the same
// reason: which backend is driving this program. exec() knows which backend
// was handed the session and goes on knowing it while the screen is with a
// child; the ownership stack knows who HAS the screen when no exec() was
// involved, which is the seat an application running its own frame loop
// sits in.
//
// Nothing happens when neither answers, and that is the "nothing was
// measured" state the two above already have rather than a failure. There
// is no terminal qtty is entitled to ring: writing a BEL to the process's
// controlling terminal anyway would be a write to a screen the library was
// never given, which is the line write_clipboard() and resume() already
// draw on the other side of the seam.
void bell() {
	if (ITerminalBackend *b = g_session ? g_session : g_backend) b->bell();
}

// And the same two records once more, asked in the same order and for the
// same reason -- exec() knows which backend was handed the session and goes
// on knowing it while the screen is with a child; the ownership stack knows
// who HAS the screen when no exec() was involved, which is the seat an
// application running its own frame loop sits in.
//
// Qt's own answer is Unknown here and stays Unknown: prepare_environment()
// pins QT_QPA_PLATFORMTHEME empty, and Qt's generic theme reports no colour
// scheme. Measured. So the answer comes from the terminal, which was already
// asked -- OSC 11 for the background, and OSC 10 beside it for the
// foreground, added for this.
//
// The comparison is a background against ITS OWN FOREGROUND, which is
// harmonization.md's rule and not a choice made here. The reason the pair
// matters rather than one colour and a threshold: the terminal's two colours
// are a pair somebody reads text with, so a legible scheme keeps them well
// apart and the comparison cannot be close. A background weighed against a
// fixed midpoint has no such floor -- #636464 is a mid-grey a real desktop
// ships as a panel colour, and which side of a midpoint it falls on is a
// property of the midpoint. Its own foreground decides it correctly either
// way, and that is the whole difference.
//
// Color::luminance() is the library's own, the one has_minimum_contrast()
// uses for the section 6 contrast rule. A second luminance here would be a
// second thing to be wrong.
//
// Every abstention is Unknown and means the caller keeps its own default:
// no backend, neither colour, ONE colour -- a terminal that answers OSC 11
// and ignores OSC 10 has said nothing about which scheme it is -- and two
// colours of equal luminance, which is a terminal reporting an unreadable
// pair rather than a dark one. Abstaining rather than guessing is not
// caution for its own sake: a wrong LIGHT leaves an application plain, and a
// wrong DARK paints pale text onto a pale ground.
ColorScheme color_scheme() {
	const ITerminalBackend *b = g_session ? g_session : g_backend;
	if (!b) return ColorScheme::Unknown;
	const Capabilities c = b->capabilities();
	if (!c.background_known || !c.foreground_known) return ColorScheme::Unknown;
	const int bg = Color::rgb(c.background).luminance(false);
	const int fg = Color::rgb(c.foreground).luminance(true);
	if (bg == fg) return ColorScheme::Unknown;
	return bg < fg ? ColorScheme::Dark : ColorScheme::Light;
}

// A run of `win` on `backend` for as long as `loop` runs. exec()'s is the
// application's own loop; a dialog's that was opened before it is below.
static int drive(QWidget &win, ITerminalBackend &backend,
                 const std::function<int()> &loop) {
	s_tuiActive = true;
	g_session = &backend;
	// The focus record belongs to the RUN, like the two above it. A program
	// that calls exec() twice -- a shell-out wrapper, a test -- would
	// otherwise start its second run drawing no focus mark because its first
	// one ended with the terminal's focus elsewhere, and nothing would ever
	// correct it: the terminal reports a CHANGE, so a session that starts
	// focused is never told so.
	set_terminal_focused(true);
	const QSize fitted = s_fitted_cell;

	const QSize cells = backend.size();
	win.setAttribute(Qt::WA_DontShowOnScreen);

	// The primary window is the whole terminal, and it is at the origin. Both
	// halves matter and only the first was being set. Compositor::compose()
	// draws win_ at QPoint() whatever its geometry says, while
	// InputRouter::on_mouse() maps a click through win_->mapFromGlobal(): the
	// two agree at (0,0) and nowhere else, and they were agreeing by accident
	// because that is where the offscreen platform happens to put a window.
	// Stating it here costs one call and makes the accident an invariant --
	// which is the only kind of assumption a test can be written against,
	// since a probe at the origin cannot express an origin bug.
	win.move(0, 0);
	window_asked(&win, win.size());
	win.resize(cells.width() * GridMetrics::cw(), cells.height() * GridMetrics::ch());
	// Not again for one the program has shown: QDialog::show() sends a second
	// showEvent(), and lxqt-sudo counts its attempts there.
	if (!win.isVisible()) win.show();

	InputRouter router(&win);
	Compositor compositor(&win, &router);
	FrameScheduler scheduler(&backend, &compositor, &win);
	backend.set_event_sink(&router);
	router.frame_requested = [&scheduler] { scheduler.request_frame(); };
	router.key_releases = [&backend](bool on) {
		return backend.set_key_releases(on);
	};
	router.sync_key_releases();
	router.pointer_motion = [&backend](bool on) {
		return backend.set_pointer_motion(on);
	};
	router.lag_ms = [&backend, &scheduler] {
		return qMax(backend.behind_ms(), scheduler.take_frame_ms());
	};
	router.start_hover();

	// The window's title becomes the terminal's, now and whenever it
	// changes. An unmodified Qt application already calls
	// setWindowTitle() -- a QMainWindow does it for the document it has
	// open -- so this asks nothing new of one, which is the whole premise
	// of the library.
	TitleKeeper titles(win, backend);

	// THE PROGRAM'S FIRST EVENTS, with everything in place to draw and to
	// answer, since one of them may ask something and wait: Mixxx starts up in
	// its window's first resize, says there that it found no sound device, and
	// stood on a black screen for good. INSIDE THE LOOP, where a desktop has
	// them: a program that decides there to leave calls quit(), and Qt drops
	// that where no loop is running.
	const QPointer<QWidget> shown(&win);
	QTimer::singleShot(0, &router, [&] {
		QCoreApplication::processEvents();
		if (!shown) return;
		report_window_fit(&win, cells);
		if (!QApplication::activeModalWidget()) set_focus_widget(win.focusWidget());
		scheduler.render_now();                  // initial frame
	});
	const int rc = loop();
	backend.set_pointer_motion(false);
	s_tuiActive = false;
	g_session = nullptr;
	set_terminal_focused(true);
	// THE GRID GOES BACK with the terminal it was fitted to (8.809): a cell
	// from a run that has ended is a claim about a screen nobody owns, as
	// terminal_cells() already says of its size. To what it was before: a
	// question asked first must not take away the cell the kernel gave.
	if (s_fitted_cell.isValid()) apply_font_now();
	if (fitted.isValid()) fit_grid_to_cell(fitted);
	return rc;
}

int exec(QApplication &app, QWidget &win, ITerminalBackend &backend) {
	return drive(win, backend, [&app] {
		// From inside the application's loop, as qtty-run calls it: Qt refuses
		// a second exec(), and ends every loop there is at quit().
		if (QThread::currentThread()->loopLevel() < 1) return app.exec();
		qCDebug(lc_application, "the application's loop runs already, so the"
		        " window is run in one inside it");
		QEventLoop inner;
		return inner.exec();
	});
}

// ---- a dialog opened before exec() ----------------------------------------
//
// QMessageBox::critical() when the settings cannot be read, a login asked for
// before there is a window to show: an ordinary main() runs a dialog's own
// loop first, and that loop drew nothing. The program stood waiting for an
// answer to a question it had not shown, on a terminal it had not taken, and
// Ctrl+C was the only key that did anything. The same after exec() returns.
//
// So the dialog's loop is given a terminal of its own: a window with nothing
// in it, on which the dialog is a layer as it is on any other. From inside
// that loop, by a timer, so that everything here is gone from the stack by the
// time the dialog's exec() returns and the program goes on to its own exec().

static std::unique_ptr<ITerminalBackend> own_terminal() {
	// A program whose frames are composed for it, a test above all, has not
	// asked for the terminal it may have been started from.
	if (s_composed || !isatty(0) || !terminal_out_is_tty()) return nullptr;
	return std::make_unique<AnsiBackend>();
}

std::function<std::unique_ptr<ITerminalBackend>()> early_backend = own_terminal;

// A dispatcher says awake() as it begins and as it goes on, and aboutToBlock()
// only where it was told to wait, which processEvents() does not do.
static bool s_loop_waits = false;
bool loop_is_waiting() {
	return s_loop_waits && QThread::currentThread()->loopLevel() > 0;
}

static void watch_loops() {
	auto *const loop = QAbstractEventDispatcher::instance();
	if (!loop) return;
	QObject::connect(loop, &QAbstractEventDispatcher::aboutToBlock, qApp,
	                 [] { s_loop_waits = true; });
	QObject::connect(loop, &QAbstractEventDispatcher::awake, qApp,
	                 [] { s_loop_waits = false; });
}

namespace {
class EarlyDialogs : public QObject {
public:
	explicit EarlyDialogs(QObject *parent) : QObject(parent) {}
	bool eventFilter(QObject *o, QEvent *e) override {
		if (e->type() != QEvent::Show && e->type() != QEvent::Polish) return false;
		auto *const w = qobject_cast<QWidget *>(o);
		if (!w || !w->isWindow()) return false;
		if (e->type() == QEvent::Show) window_opened(w);
		if (is_tui_active() || !w->isModal()) return false;
		stamp_offscreen(w);                    // before it is mapped, as the router
		if (e->type() == QEvent::Polish) return false;
		const QPointer<QWidget> dialog = w;
		QTimer::singleShot(0, this, [this, dialog] { run(dialog); });
		return false;
	}
private:
	void run(const QPointer<QWidget> &dialog) {
		// Only where a loop is waiting for it. One shown with open() is
		// waiting for exec(), which will find it. And one shown by a program at
		// work is taken away by that program: KDiff3 shows how much it has read
		// of the files it was started with, and stood at none, being called by
		// nobody until the dialog had closed.
		if (!dialog || !dialog->isVisible() || is_tui_active()) return;
		if (!loop_is_waiting()) {
			if (dialog != told_) {
				qCDebug(lc_application, "a %s is open and no loop waits for it,"
				        " %d running: it is not drawn yet",
				        dialog->metaObject()->className(),
				        QThread::currentThread()->loopLevel());
				told_ = dialog;
			}
			QTimer::singleShot(20, this, [this, dialog] { run(dialog); });
			return;
		}
		const std::unique_ptr<ITerminalBackend> backend = early_backend();
		if (!backend) {
			qCDebug(lc_application, "a %s is open outside exec() and has no"
			        " terminal to be drawn on: frames composed by the program"
			        " %d, terminal in %d, terminal out %d",
			        dialog->metaObject()->className(), s_composed,
			        isatty(0), terminal_out_is_tty());
			return;
		}
		qCDebug(lc_application, "a %s is open and nothing is drawing: it"
		        " has the terminal until it closes",
		        dialog->metaObject()->className());
		QWidget ground;
		ground.setWindowTitle(dialog->windowTitle());
		ground.setAttribute(Qt::WA_QuitOnClose, false);   // it is not the program's
		QEventLoop loop;
		// Until no dialog is open: one may be opened by another.
		struct Closed : QObject {
			QEventLoop *loop = nullptr;
			const QWidget *ground = nullptr;
			bool eventFilter(QObject *o, QEvent *e) override {
				auto *const w = qobject_cast<QWidget *>(o);
				if (e->type() != QEvent::Hide || !w || w == ground || !w->isWindow())
					return false;
				// Asked afterwards: a message box is still the modal one
				// while it is told that it is hidden.
				const auto quit_when_none = [l = loop] {
					if (!QApplication::activeModalWidget()) l->quit();
				};
				QMetaObject::invokeMethod(loop, quit_when_none, Qt::QueuedConnection);
				return false;
			}
		} closed;
		closed.loop = &loop;
		closed.ground = &ground;
		qApp->installEventFilter(&closed);
		// What the window system would have given it, a window having been
		// activated there, and the router gives a layer it sees opened.
		if (!dialog->focusWidget())
			for (QWidget *f = dialog->nextInFocusChain(); f && f != dialog;
			     f = f->nextInFocusChain())
				if (f->isVisible() && f->isEnabled()
				    && (f->focusPolicy() & Qt::TabFocus)) {
					f->setFocus(Qt::ActiveWindowFocusReason);
					break;
				}
		drive(ground, *backend, [&loop, &dialog] {
			if (dialog) set_focus_widget(dialog->focusWidget());
			return dialog && dialog->isVisible() ? loop.exec() : 0;
		});
	}
	QPointer<QWidget> told_;               // of which the log has said that once
};
} // namespace

// An empty clipboard is an object with nothing in it on a desktop and a null
// pointer on the offscreen platform, and programs written on the one read it
// without asking: keditbookmarks and qlipper died as they started. Called from
// setup(), before anything listens, so that no terminal is told of it.
void fill_empty_clipboard() {
	if (QClipboard *const board = QGuiApplication::clipboard())
		if (!board->mimeData()) board->setMimeData(new QMimeData);
}

void install_early_dialogs(QApplication &app) {
	app.installEventFilter(new EarlyDialogs(&app));
	watch_loops();
}

int exec(QApplication &app, QWidget &win) {
	// The built-in backend, owned for the duration of the run. Everything else
	// happens in the overload above, so the two paths cannot drift.
	AnsiBackend backend;
	return exec(app, win, backend);
}

} // namespace Qtty

// UrlOpener's meta-object. QDesktopServices invokes a handler by method
// NAME, so the receiver has to be moc'd, and a class declared in a .cpp is
// moc'd by including the output here -- the arrangement tray.cpp uses.
#include "application.moc"
