#include "ansi_backend.h"
#include "key_codes.h"
#include "held_terminal.h"
#include "held_output.h"
#include "shared_pixels.h"
#include <algorithm>
#include <cstdlib>
#include "../../runtime/terminal_owner.h"
#include "../../control_chars.h"
#include "../../graphics/sixel_rows.h"
#include "qtty/graphics.h"
#include "qtty/notify.h"
#include "../../render/content_hash.h"
#include "qtty/grid.h"
#include "qtty/theme.h"
#include <QSocketNotifier>
#include <QLoggingCategory>
#include <QThread>
#include <QTimer>
#include <QClipboard>
#include <QMimeData>
#include <QGuiApplication>
#include <QImage>
#include <QCoreApplication>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <csignal>
#include "qtty/application.h"
#include <fcntl.h>
#include <poll.h>
#include <QStyle>
#include "../../standard_icons.h"
#include <cstdio>
#include <cstring>
#include <cerrno>
#include <netinet/in.h>
#include <sys/socket.h>
#include <utility>                               // std::as_const

// What the kitty tier decides about pictures: debug for the decisions,
// the trace category for the per-frame ones, off unless asked for by name
// (QT_LOGGING_RULES="trace.qtty.graphics.kitty.debug=true").
// In an anonymous namespace, each of them: Q_LOGGING_CATEGORY defines a
// function, which would otherwise reach the linker under an unprefixed name.
namespace {
Q_LOGGING_CATEGORY(lc_kitty, "qtty.graphics.kitty", QtInfoMsg)
Q_LOGGING_CATEGORY(lc_kitty_trace, "trace.qtty.graphics.kitty", QtInfoMsg)
Q_LOGGING_CATEGORY(lc_sixel_trace, "trace.qtty.graphics.sixel", QtInfoMsg)
// Sound to the terminal: the socket, the streams, what was refused.
Q_LOGGING_CATEGORY(lc_audio, "qtty.audio", QtInfoMsg)
Q_LOGGING_CATEGORY(lc_audio_trace, "trace.qtty.audio", QtInfoMsg)
// What the terminal refused, or this backend could not set up; and, per
// frame, how a frame was written.
Q_LOGGING_CATEGORY(lc_terminal, "qtty.terminal", QtInfoMsg)
// Notifications on the terminal's desktop: what went out and how, what was
// not sent and why, what came back.
Q_LOGGING_CATEGORY(lc_notify, "qtty.notify", QtInfoMsg)
Q_LOGGING_CATEGORY(lc_terminal_trace, "trace.qtty.terminal", QtInfoMsg)
}

namespace Qtty {

// Colour-depth negotiation (sections 5.1 and 6). Same shape as
// detect_graphics_mode() in src/graphics/graphics.cpp, deliberately: an explicit
// environment override wins, then what the terminal says about itself, and the
// floor is the sixteen colours Capabilities already defaults to.
//
// Before this the backend hardcoded Xterm256 and emitted 38;5; whatever the
// terminal could do -- so a true-colour terminal was quantised for nothing and
// a 16-colour one was sent codes it does not understand.
static Capabilities::ColorDepth detect_color_depth() {
	const QByteArray force = qgetenv("QTTY_COLOR").toLower();
	if (!force.isEmpty()) {
		if (force == "mono" || force == "1")          return Capabilities::Mono;
		if (force == "16" || force == "ansi16")       return Capabilities::Ansi16;
		if (force == "256" || force == "xterm256")    return Capabilities::Xterm256;
		if (force == "truecolor" || force == "24bit") return Capabilities::TrueColor;
	}
	// COLORTERM is the de-facto announcement, and these two spellings are the
	// ones terminals actually export.
	const QByteArray colorterm = qgetenv("COLORTERM").toLower();
	if (colorterm == "truecolor" || colorterm == "24bit")
		return Capabilities::TrueColor;

	const QByteArray term = qgetenv("TERM").toLower();
	if (term.isEmpty() || term == "dumb")
		return Capabilities::Mono;                    // nothing claimed at all
	// terminfo spells a direct-colour entry "-direct" (xterm-direct,
	// tmux-direct), which is how the 24-bit terminals that do not export
	// COLORTERM say so.
	if (term.contains("direct"))   return Capabilities::TrueColor;
	if (term.contains("256color")) return Capabilities::Xterm256;
	return Capabilities::Ansi16;                     // the documented floor
}

// What the terminal is, given what it answered and what the environment
// claims. The order is the whole design.
//
// 1. An explicit override wins outright: it is the contract with a
//    cooperating terminal (doc/beerssh.md) and the testing hook.
// 2. A terminal that ANSWERED is believed completely, and that includes
//    believing its silences: with the fence present, no kitty reply is a real
//    "no". This is the only step allowed to turn a capability off.
// 3. A terminal that answered nothing has told us nothing, so fall back to
//    reading $TERM as qtty always did. Not to the floor: an unanswering
//    terminal is usually one behind a multiplexer, not one without pixels.
//
// The asymmetry in step 3 is the point. A guess that says yes to kitty costs
// a screenful of escape sequences; a guess that says no costs half-blocks.
// Only step 2 has measured its answer, so only step 2 may say no.
Capabilities::GraphicsMode negotiate_graphics(const TermCaps &caps) {
	const QByteArray force = qgetenv("QTTY_GRAPHICS").toLower();
	if (!force.isEmpty()) return detect_graphics_mode();

	// Inside tmux the pixel tiers are refused, however capable the terminal
	// underneath turns out to be, and the reason is placement rather than
	// capability. Passthrough carries the IMAGE to the outer terminal, but
	// the cursor it lands at is the outer terminal's, not the one tmux is
	// drawing with -- so the picture arrives in the wrong place. Kitty's
	// Unicode-placeholder mode is the fix, because it makes a placement a run
	// of ordinary text cells that tmux moves like any other text; until that
	// exists, half-blocks are the honest answer, being text already.
	//
	// This is what qtty did before by accident -- $TERM reads as screen
	// inside tmux, so it fell to half-blocks without knowing why. The
	// difference is that the query still goes out, wrapped, so the colour
	// depth and the background are learned from the real terminal.
	// Inside tmux a DIRECT placement lands at the outer terminal's cursor
	// rather than where tmux is drawing, so it arrives in the wrong place.
	// Unicode placeholders fix that by making a placement ordinary text --
	// but only where the id can survive the trip, which is what
	// use_placeholders() decides. Where it cannot, half-blocks are still the
	// honest answer, being text already.
	if (inside_tmux())
		return use_placeholders(caps, negotiate_color(caps))
		           ? Capabilities::Kitty : Capabilities::Halfblocks;

	if (caps.kitty || caps.answered) {
		if (caps.kitty) {
			// The protocol is proven; which VARIANT is not, and cannot be
			// asked. $TERM chooses between two modes that both work, so a
			// wrong guess here costs appearance rather than correctness.
			const QByteArray term = qgetenv("TERM").toLower();
			const QByteArray prog = qgetenv("TERM_PROGRAM").toLower();
			if (prog.contains("wezterm")) return Capabilities::Kitty;
			if (term.contains("kitty") || term.contains("ghostty")
			    || !qgetenv("KITTY_WINDOW_ID").isEmpty())
				return Capabilities::KittyAlpha;
			return Capabilities::Kitty;      // proven protocol, unproven alpha
		}
		if (caps.sixel) return Capabilities::Sixel;
		return Capabilities::Halfblocks;     // answered, and has neither
	}
	return detect_graphics_mode();           // learned nothing; read $TERM
}

// Colour, under the same rule with one addition: a weak signal may say YES
// here because the cost of being wrong is a colour approximated rather than a
// screen full of bytes the terminal cannot read. $COLORTERM survives an ssh
// into a machine whose terminal is not the one that set it, which is exactly
// why XTGETTCAP is asked first and $COLORTERM is only ever consulted upward.
Capabilities::ColorDepth negotiate_color(const TermCaps &caps) {
	const QByteArray force = qgetenv("QTTY_COLOR").toLower();
	if (!force.isEmpty()) return detect_color_depth();
	if (caps.truecolor) return Capabilities::TrueColor;
	return detect_color_depth();
}

bool use_placeholders(const TermCaps &caps, Capabilities::ColorDepth depth) {
	// Needed only where something in between would move a direct placement
	// without knowing it had. Outside tmux a real placement is cheaper and
	// exact, so placeholders would be a downgrade.
	if (!inside_tmux()) return false;
	// The terminal must actually speak the protocol. Assuming it does is the
	// mistake this whole negotiation exists to stop.
	if (!caps.kitty) return false;
	// And the id must survive: it travels in the FOREGROUND COLOUR, so at 256
	// colours it would be quantised to a palette index and the terminal would
	// look up the wrong image, or none. True colour carries all 24 bits.
	return depth == Capabilities::TrueColor;
}

// Whether this process WANTS the kitty keyboard protocol's flags on the
// terminal's stack. Wanted rather than pushed, because the wire state comes
// and goes -- leave_terminal() pops and enter_terminal() pushes again across
// a stop and a continue -- while the intent does not.
//
// File scope rather than a backend member because those two are free
// functions reached from a signal handler, where there is no object to ask;
// the same reason g_restore is where it is, and a plain bool for the same
// reason. Declared here because the constructor is its first writer, and
// the handlers that read it are further down.
static bool g_kbd_wanted = false;

// And whether a widget has asked for key releases (set_key_releases()), so
// that the flags which carry them go back on after a stop and a continue as
// the base flags do. sig_atomic_t because enter_terminal() reads it from
// the SIGCONT handler.
//
// FLAGS 2, 8 AND 16 TOGETHER, because flag 2 alone is not enough for the
// keys a game uses. It reports releases only for keys that are already
// escape sequences, so X, Z and Space -- which type text -- would still
// have none; flag 8 sends those as CSI u too, and flag 16 puts their typed
// text in the sequence, without which a shifted letter could not be told
// from an unshifted one. Set on qtty's own entry of the terminal's stack
// with CSI = <flags> ; 1 u, so the pop on the way out takes it with it.
static volatile sig_atomic_t g_kbd_releases = 0;

// Every move of the pointer, asked for on top of 1002. The two are one setting
// in xterm, so that turning 1003 off turns the mouse off: 1002 goes on again.
static volatile sig_atomic_t g_motion_wanted = 0;
static const char kMotionOn[] = "\033[?1003h";
static const char kMotionOff[] = "\033[?1003l\033[?1002h";
static const char kKbdReleasesOn[] = "\033[=31;1u";
static const char kKbdReleasesOff[] = "\033[=5;1u";

// xterm's modifyOtherKeys at level 2, where the terminal answered for it and
// not for the kitty protocol (project.md 8.805): every key with a modifier
// that a byte cannot say arrives as CSI 27 ; <modifiers> ; <code> ~, so
// Ctrl+I is not Tab and Ctrl+Shift+C is not Ctrl+C. The same intent-flag
// shape as g_kbd_wanted, for the same handlers; CSI > 4 m puts the
// terminal's own value back.
static bool g_mok_wanted = false;
static const char kMokOn[] = "\033[>4;2m";
static const char kMokOff[] = "\033[>4m";

static int handovers_so_far();

// The terminal, and the stream the frames go out on. Process-wide, as the
// restore path in the signal handlers is, and read there.
static int g_held = -1;
static int g_out = STDOUT_FILENO;
static FILE *g_out_stream = nullptr;                // null for stdout

void hold_terminal() {
	if (g_held >= 0 || !isatty(STDOUT_FILENO)) return;
	g_held = fcntl(STDOUT_FILENO, F_DUPFD_CLOEXEC, 10);
	if (g_held < 0)
		qCWarning(lc_terminal, "no descriptor could be kept for the terminal"
		          " (%s): should the program redirect its output, the screen"
		          " goes with it", strerror(errno));
}

void let_terminal_go() {
	if (g_out_stream) fclose(g_out_stream);         // and the descriptor
	else if (g_held >= 0) ::close(g_held);
	g_out_stream = nullptr;
	g_held = -1;
	g_out = STDOUT_FILENO;
}

// The one held wherever standard output is it still, since it may be taken
// away later. Another terminal put there is somebody's choice and is used.
int terminal_out() {
	if (g_held < 0) return STDOUT_FILENO;
	struct stat held, now;
	if (isatty(STDOUT_FILENO) && fstat(g_held, &held) == 0
	    && fstat(STDOUT_FILENO, &now) == 0 && held.st_rdev != now.st_rdev)
		return STDOUT_FILENO;
	return isatty(g_held) ? g_held : STDOUT_FILENO;
}

bool terminal_out_is_tty() { return isatty(terminal_out()); }

static FILE *out_stream() { return g_out_stream && g_out == g_held ? g_out_stream : stdout; }

static void choose_out() {
	g_out = terminal_out();
	if (g_out != g_held || g_out_stream) return;
	g_out_stream = fdopen(g_held, "w");
	if (!g_out_stream) g_out = STDOUT_FILENO;
	else if (!isatty(STDOUT_FILENO) && !output_held())
		qCInfo(lc_terminal, "standard output is no longer the terminal this"
		       " program was started on; the screen is drawn there all the same");
}

// What was typed to a backend that has ended, or began to arrive there, is the
// next one's in this process: a dialog's, and then the window's.
static QByteArray s_left_over;

AnsiBackend::AnsiBackend() {
	choose_out();
	clock_.start();
	// Handovers before this backend existed are not its own: it drew on no
	// screen then. Starting from zero, the first nudge after a Ctrl+Z
	// earlier in the process read as a handover of this one, which forgot
	// every upload and the cells it had just written.
	seen_handovers_ = handovers_so_far();
	plain_dots_ = qgetenv("TERM") == "linux";
	winsize ws{};
	// Both dimensions, which this asked about one of. A terminal that reports
	// zero ROWS with a good column count is the same nonsense as one that
	// reports zero columns -- `stty rows 0` produces it, and so does a pty
	// whose size was set only partly -- and it arrives at the same place: a
	// frame with no cells, whose rasterisation is a null QImage that QPainter
	// refuses to open and warns about once per call, onto the terminal.
	if (ioctl(g_out, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0 && ws.ws_row > 0)
		cells_ = QSize(ws.ws_col, ws.ws_row);
	else
		cells_ = QSize(80, 24);                     // piped/CI fallback
	// The terminal's stack of keyboard flags has an entry of this backend's
	// already where an earlier one learned that it keeps one: resume() pushes
	// it. A second was never popped, and the next program had the flags.
	const bool pushed = g_kbd_wanted;
	resume();

	// Ask the terminal what it is, now that resume() has put it in raw mode
	// -- a cooked line discipline would hold every reply until a newline that
	// is never coming -- and before the notifier owns stdin, since two readers
	// of the same descriptor is how a reply gets torn in half.
	//
	// Only when both ends are a terminal. Down a pipe there is nobody to
	// answer, and the query would be written into whatever is reading and the
	// caller's own input eaten waiting for a reply that cannot arrive.
	//
	// The window is overridable, and it was not. `qtty-negotiate` reads
	// QTTY_PROBE_MS and, when the fence goes unanswered, PRINTS advice to
	// raise it -- advice nobody could follow for the library, because this
	// call ignored the variable and the tool was the only reader. A knob
	// named in a diagnostic that the diagnosed code does not read is worse
	// than no knob: it sends the next person to change something that
	// cannot affect the result. The bounds are the tool's, so the two agree
	// about what the variable means.
	//
	// 100 ms is kept as the default. It is not a latency budget -- a settled
	// terminal answers the fence at 5 ms, measured -- it is a readiness one,
	// and raising it costs every startup where nothing is going to answer.
	if (raw_ok_ && tty_out_) {
		int wait_ms = 100;
		if (const char *env = ::getenv("QTTY_PROBE_MS")) {
			const int v = ::atoi(env);
			if (v > 0 && v <= 60000) wait_ms = v;
		}
		caps_asked_ = clock_.elapsed();
		pending_ = std::exchange(s_left_over, QByteArray());
		caps_ = collect_caps(0, g_out, wait_ms, nullptr, &pending_);
		learn_usual();
		// Inside a multiplexer, ask again when the first attempt was met
		// with silence. Measured in kitty: three probes in one process
		// inside tmux answer 0, 1, 1 -- the first gets nothing at all and
		// the next gets everything, immediately. It is READINESS rather
		// than latency, which is why a 1000 ms window changed nothing and
		// a second 100 ms one changes everything, and it is the same shape
		// this project already recorded for kitty under Xvfb.
		//
		// The consequence was not cosmetic. The backend probes once, at
		// construction, so inside tmux it always took the failing attempt:
		// caps.kitty stayed false, use_placeholders() therefore returned
		// false, and the unicode-placeholder mode -- which exists ONLY for
		// the multiplexer case -- could never engage anywhere. A whole
		// subsystem was unreachable in the one place it is for.
		//
		// Bounded and targeted: only inside tmux, only when nothing at all
		// answered, and only once. Outside tmux nothing changes, and where
		// no terminal is ever going to answer the cost is one more window.
		if (!caps_.answered && inside_tmux()) {
			QByteArray more;
			const TermCaps again =
			    collect_caps(0, g_out, wait_ms, &more);
			pending_ = strip_escapes(pending_ + more);
			// Only when it learned something. `collect_caps()` builds a
			// fresh TermCaps, so assigning it unconditionally throws away
			// whatever the first attempt DID gather -- and the first
			// attempt is not necessarily empty just because the fence went
			// unanswered. A terminal that answers CSI 16t promptly and
			// DA1 slowly gives exactly that shape, and the cell size it
			// reported would have been discarded by the retry meant to
			// improve on it. Found by reading the diff rather than by a
			// failing test, which is the instrument the rest of this
			// change did not use.
			if (again.answered) caps_ = again;
		}
		if (caps_.answered) caps_asked_ = -1;
	}
	qCDebug(lc_terminal, "runs of one character %s",
	        caps_.rep ? "go out as REP, the terminal having answered"
	                    " XTGETTCAP rep"
	                  : "are written out in full: XTGETTCAP rep was not"
	                    " answered");

	// THE KEYBOARD FLAGS, and here rather than in resume() for the first
	// time round: the constructor calls resume() above to get raw mode
	// before it can ask the terminal anything, so the entry sequence has
	// already gone out and this is the first moment the answer exists.
	// Every later resume() pushes on its own, and a stop and a continue go
	// through leave_terminal() and enter_terminal().
	if (tty_out_ && raw_ok_ && caps_.kbd_protocol) {
		g_kbd_wanted = true;
		if (!pushed) {
			write_out("\033[>5u");
			if (g_kbd_releases) write_out(kKbdReleasesOn);
		}
	} else if (tty_out_ && raw_ok_ && caps_.modify_other_keys) {
		g_mok_wanted = true;
		write_out(kMokOn);
	}

	mode_ = negotiate_graphics(caps_);
	depth_ = negotiate_color(caps_);

	publish_palette();

	// And the GROUND, from the same place and for the same reason: a Default
	// colour's luminance was a conventional dark theme asserted, and on a
	// light terminal both halves of that invert. An invalid QColor is how
	// this says the terminal did not answer, so a terminal that says nothing
	// leaves the old behaviour exactly as it was.
	publish_ground();
	notifier_ = new QSocketNotifier(0, QSocketNotifier::Read, this);
	connect(notifier_, &QSocketNotifier::activated, this, [this] { read_input(); });
	watch_clipboard();
}

AnsiBackend::~AnsiBackend() {
	suspend();
	s_left_over = typed_ahead_;
	if (audio_fd_ >= 0) ::close(audio_fd_);
	// What was sent last may not have been read yet: the terminal still has
	// the sequence naming it to come to, and removes it then. One that has
	// been silent past the wait will not; one that has gone, terminal_gone()
	// and the end of input have seen to.
	if (clock_.elapsed() - awaiting_since_ >= kAnswerWaitMs)
		drop_all_shared();
}

QColor AnsiBackend::reported_fg() const {
	return caps_.fg_known ? QColor(caps_.fg[0], caps_.fg[1], caps_.fg[2])
	                      : QColor();
}

QColor AnsiBackend::reported_bg() const {
	return caps_.bg_known ? QColor(caps_.bg[0], caps_.bg[1], caps_.bg[2])
	                      : QColor();
}

void AnsiBackend::publish_ground() {
	set_terminal_ground(reported_fg(), reported_bg());
}

// The terminal's own low sixteen, where it answered for all of them. A
// partial answer is refused rather than mixed with the built-in table: half a
// user's scheme and half xterm's is a palette no terminal has, and matching
// against it would be worse than matching against either.
//
// Zero is how an unanswered entry reads, which is safe rather than lucky:
// qRgb() sets the alpha byte, so no colour a terminal can report is zero.
//
// Refusing leaves the previous answer standing, which is the right failure
// for a RE-ask -- a terminal that answered fully at startup and partially
// after a handover has told us nothing new, and the built-in table is a
// worse answer than the scheme it already gave.
// What the negotiation makes of caps_ now. Both answers are derived rather
// than stored facts, so re-deriving them is the whole of it -- and a terminal
// that told us nothing new gets the same two values and no frame.
//
// Forgetting the uploads is not thoroughness either: a changed GRAPHICS tier
// means the terminal is holding pictures sent under the old one, and the ids
// in wire_id_ name placements the new tier will not place.
bool AnsiBackend::renegotiate() {
	const Capabilities::GraphicsMode was_mode = mode_;
	const Capabilities::ColorDepth was_depth = depth_;
	mode_ = negotiate_graphics(caps_);
	depth_ = negotiate_color(caps_);
	if (mode_ == was_mode && depth_ == was_depth) return false;
	forget_uploads();
	last_pixel_size_ = QSize();
	return true;
}

void AnsiBackend::publish_palette() {
	if (caps_.palette16.size() != 16) return;
	for (QRgb c : caps_.palette16) if (c == 0) return;
	set_terminal_palette(caps_.palette16);
}

Capabilities AnsiBackend::capabilities() const {
	Capabilities c;
	c.color = depth_;                               // negotiated (section 6)
	c.graphics = mode_;                             // negotiated (sections 5.7, 17.3)
	c.unicode_placements = use_placeholders(caps_, depth_);
	c.cell_px = caps_.cell_px;                      // invalid until it answers
	c.background_known = caps_.bg_known;
	if (caps_.bg_known) c.background = reported_bg();
	// Reported independently of the background, because the two replies are
	// independent: a terminal that answers OSC 11 and ignores OSC 10 exists,
	// and the pair is what Qtty::color_scheme() needs before it will answer
	// anything but Unknown.
	c.foreground_known = caps_.fg_known;
	if (caps_.fg_known) c.foreground = reported_fg();

	// These four were fields nobody set and nobody read. They are answers
	// about this backend now, and each is answerable because resume() asks
	// the terminal for the mode and decode_one() understands the replies.
	//
	// mouse and bracketed_paste are reported for a tty because the modes are
	// requested unconditionally and a terminal that does not implement one
	// ignores the request -- there is no reply to wait for, and the DCS
	// handshake doc/beerssh.md proposes is what would turn these from "asked
	// for" into "confirmed".
	// Raw mode is a fact about the local tty and says nothing about what the
	// terminal understands, so it is now only the ASSUMPTION -- what to
	// believe when the terminal did not answer. A definite "not recognised"
	// from DECRQM overrides it; silence leaves it alone.
	//
	// And gated on tty_out_, which is the half this got wrong. resume()
	// writes the enabling sequence only when stdout is a terminal, so with
	// stdout redirected -- `app > out.txt`, typed at a shell -- the modes are
	// never requested and nothing can report a press or bracket a paste.
	// Keying them to raw mode alone claimed both anyway, for the same reason
	// sync_frames() below is written with tty_out_ in front of it: this
	// function and the one that writes the sequence must not be able to
	// disagree.
	c.mouse = tty_out_ && mode_usable(caps_, 1006, raw_ok_);
	c.bracketed_paste = tty_out_ && mode_usable(caps_, 2004, raw_ok_);
	c.unicode_wide = true;                           // L2 measures width itself

	// Section 11 wants synchronised output to eliminate tearing, and
	// present() brackets its frames with it -- `\033[?2026h` at the head
	// and `?2026l` in kLeave. So this field is claimed, and it still means
	// "qtty uses synchronised output" rather than "the terminal has it":
	// it is true because present() emits the brackets, and only when the
	// terminal confirmed the mode.
	//
	// This comment said the opposite until 2026-11-11 -- "DEC 2026 is NOT
	// claimed ... nothing emits the brackets yet" -- directly above the
	// sentence saying it is true because present() brackets its frames,
	// the second having been written to replace the first and the first
	// left in place with the replacement's opening lost. Recorded rather
	// than quietly corrected because the stale half answered "is this
	// implemented?" with the wrong word, which is the one question a
	// reader comes to this line with.
	//
	// CONFIRMED ONLY, with the assumption false, which is the opposite
	// default to mouse and paste above and deliberately so. Those two are
	// about input qtty would otherwise mishandle, so silence leaves the
	// working assumption alone. This is about an optimisation worth nothing
	// on a terminal that lacks it, and DECRQM is the discovery mechanism the
	// synchronised-output specification itself names -- so a terminal that
	// says nothing has declined to be asked, and gets unbracketed frames.
	c.synchronised_output = sync_frames();
	// True when qtty owns the terminal, which is the honest meaning: no
	// terminal reports whether it will DISPLAY a title, and there is no
	// query for it -- OSC 2 is write-only. So this says "qtty will emit
	// one", not "you will see it", and the comment is here because the
	// field's name invites the other reading.
	c.title = tty_out_;
	// Reported only where qtty actually pushed the flags, which is the same
	// condition enter_terminal() uses. A terminal that answered the query
	// while qtty was not driving it has said something true about itself and
	// nothing about what an application will receive.
	c.keyboard_protocol = tty_out_ && raw_ok_ && caps_.kbd_protocol;
	return c;
}

static QByteArray moveTo(QPoint cell) {
	return "\033[" + QByteArray::number(cell.y() + 1) + ';'
	     + QByteArray::number(cell.x() + 1) + 'H';
}

QSize AnsiBackend::size() const { return cells_; }

// ---- terminal resize -------------------------------------------------------
//
// A signal handler may call almost nothing, so it writes one byte to a pipe
// and returns; a QSocketNotifier on the read end turns that into an ordinary
// event in the Qt loop, where the real work is legal. This is the standard
// self-pipe, and it is the reason a resize can be handled at all: before it,
// ITerminalEventSink::on_resize existed, InputRouter implemented it, and
// nothing ever called it -- dragging a terminal's edge did nothing whatever.
static int s_winch_pipe[2] = {-1, -1};
// Handovers, COUNTED rather than flagged, and bumped by the SIGCONT handler.
// sig_atomic_t and volatile because a handler writes it.
//
// A counter because the pipe this accompanies is process-wide while the
// notifier draining it is per-backend: every live backend's read_winch() runs
// on every nudge, which is what makes each of them re-measure its own size. A
// consume-once flag is therefore read by whichever instance's notifier fires
// first and cleared for all the others -- measured exactly that way, with a
// leftover backend that owned no terminal and had no title swallowing the
// handover while the one holding the screen saw nothing. Each backend
// compares against its own last-seen count instead, so each sees every
// handover exactly once, which is how the resize beside it already behaves.
static volatile sig_atomic_t s_handovers = 0;

static int handovers_so_far() { return s_handovers; }

extern "C" void qtty_winch_handler(int) {
	if (s_winch_pipe[1] >= 0) {
		const char b = 1;
		const ssize_t ignored = ::write(s_winch_pipe[1], &b, 1);
		(void)ignored;                 // nothing useful to do in a handler
	}
}

// Ask again for the pixel geometry. The answer does NOT come back here -- it
// arrives on stdin like everything else the terminal says, and the decoder
// routes it into caps_. That is the shape of the whole capability channel:
// graphics is tied to input because the terminal has only one way to talk
// back, and a resize is the event that makes the old answer wrong.
// Whether frames are bracketed. One place, because present() and
// capabilities() must not be able to disagree: a field claiming synchronised
// output while the frames go out bare is exactly the shape of defect this
// negotiation exists to stop, and it would be invisible from inside.
bool AnsiBackend::sync_frames() const {
	return tty_out_ && mode_usable(caps_, 2026, false);
}

void AnsiBackend::query_geometry() {
	if (!tty_out_) return;
	const QByteArray q = size_query();
	const ssize_t n = ::write(g_out, q.constData(), size_t(q.size()));
	(void)n;                           // a terminal that will not answer is fine
}

// And ask again for the COLOURS -- the ground pair from OSC 11 and OSC 10,
// and the low sixteen of the palette from OSC 4. The same queries the startup
// batch carries, taken from the same two functions so the two callers cannot
// disagree about what was asked, and the answers come back the way the
// geometry's does: on stdin, through the string-sequence branch of
// decode_one(), which hands them to scan_caps().
//
// It is asked at each handover rather than once, because a terminal's
// background is not a constant and every reader of it treats the stored
// answer as current. A desktop theme toggle, a profile switch, or the editor
// a shell-out ran leaving the scheme changed, all end with every translucent
// edge composited against a ground that is gone -- and with section 6's
// contrast check measuring a terminal that no longer exists.
//
// Both halves of the ground, always, because they abstain together:
// TerminalGround says so in as many words, a real background under a guessed
// foreground being the one combination that can come out unreadable. Asking
// for one would let the pair drift apart across a handover, which is worse
// than the stale pair it replaces.
//
// The PALETTE moves for the same reasons the ground does and costs more to
// ask: sixteen replies rather than two. It is asked anyway, because the two
// tiers have to agree about an index below sixteen -- the text tier sends the
// index and lets the terminal paint its own colour, while anything that
// rasterises has to reach the same colour itself through xterm256_rgb(), so a
// stale scheme is two tiers disagreeing about one frame rather than a colour
// slightly off. A handover is also the one moment where the cost is
// invisible: the screen is being redrawn whole anyway.
//
// Split for tmux exactly as the startup query is: the ground pair bare, which
// tmux answers with the ground it draws the pane on, and the palette wrapped.
// The two asks must reach the same responder, or the ground would appear to
// move at the first handover on every multiplexed session. Where passthrough
// is off the wrapped half is eaten, nothing answers it, and the stored
// palette stands.
void AnsiBackend::query_colors() {
	if (!tty_out_) return;
	const QByteArray palette = palette_query();
	write_out(ground_query() + (inside_tmux() ? tmux_wrap(palette) : palette));
}

void AnsiBackend::read_winch() {
	char drain[64];
	while (::read(s_winch_pipe[0], drain, sizeof drain) > 0) { }
	// Drained first, then refused. This is where the whole defect lives: the
	// handler stays installed across a suspend (see the note beside
	// g_prev_tstp), so a resize while suspended reached query_geometry() and
	// put \033[14t\033[16t into a terminal an editor had just been handed,
	// whose reply then arrives at the editor as keystrokes. Measured at 10
	// bytes. It also closes the window a restored handler could not: a byte
	// written by a resize that arrived just BEFORE suspend() is already in
	// the pipe.
	if (!active_) return;

	// A SIGCONT rather than a resize: the terminal has just been handed back
	// and the title stack was popped when it was handed over, so the terminal
	// is showing whatever was there before qtty ran.
	//
	// This is here rather than only in resume() because Ctrl+Z and a shell-out
	// are two routes to one handover, and only one of them is a call.
	// qtty_cont_handler() never touches resume() -- it uses enter_terminal(),
	// the part a signal handler may run -- so a fix living in resume() alone
	// left the case anybody actually meets completely unchanged. Measured
	// exactly that way: the suite went green while the chat example, stopped
	// and resumed through a real bash, still showed the shell's title.
	if (seen_handovers_ != s_handovers) {
		seen_handovers_ = s_handovers;
		++handovers_;             // the screen this backend drew on is gone
		// A question open when it stopped was answered to the shell, and
		// frames were held for the answer for up to two seconds after.
		if (there_asked_) there_doubt_ = true;
		there_asked_ = false;
		// kEnter hid the cursor by a raw write(), so the cursor record is
		// wrong until query_colors() below writes: write_out() drops it.
		// A signal's handler of the program's gave the output back, to print.
		if (active_ && tty_out_ && g_out_stream && g_out == g_held)
			hold_output(g_held);
		// An empty one is a backend that never put a title on a terminal --
		// set_title() refuses when stdout is not one -- so there is nothing
		// of its to put back.
		if (!last_title_.isEmpty()) write_out(last_title_);
		// AND THE TERMINAL'S COPY OF EVERY PICTURE, which went with the
		// screen. Measured against kitty, which answers for itself when a
		// placement carries q=0: a transmission replies OK, and the same id
		// placed after ESC[?1049l ESC[?1049h replies ENOENT. The control is
		// the same sequence without the two switches, which replies OK -- so
		// it is the handover and not a quirk of placing an image that had no
		// placement yet.
		//
		// wire_id_ is what makes upload-once work, and it is right on every
		// frame except this one: the key is found, nothing is minted, and the
		// frame places an id the terminal no longer holds. Nothing else
		// clears it -- the compositor resets prev_, prev_overlays_ and
		// live_overlay_ids_ on a handover, and none of those is this map --
		// so one Ctrl+Z left every kitty picture off the screen for the rest
		// of the run, which is exactly what the title did before the line
		// above it. The placeholder tier too, and worse: the cells are text
		// and arrive perfectly, referencing a virtual placement that is gone.
		//
		// AND THE HALF-READ KEY, for the same reason pointed at the input
		// side. pending_ holds whatever bytes have arrived of a sequence
		// that is not complete, and its remainder is never coming: the
		// shell had the terminal in between. Left alone, the first key
		// typed afterwards supplies the missing final -- measured, a
		// stranded ESC [ and then "C" delivered Key_Right and no letter,
		// so the user comes back, types, and the cursor moves instead.
		//
		// See forget_partial_input(), which carries both halves and the
		// reason neither is flushed.
		forget_partial_input();
		// It costs one re-upload per picture, on a frame that is already a
		// whole screen because prev_ was reset.
		//
		// THIS COVERS ONE OF THE TWO ROUTES, and the first version of this
		// comment claimed both. s_handovers is bumped in
		// qtty_cont_handler() and nowhere else, so this block fires for
		// Ctrl+Z and never for a shell-out: suspend() and resume() move no
		// counter. resume() therefore carries its own call, exactly as it
		// carries its own copy of the title restore -- and the check that
		// drove a handover through suspend()/resume() is what disproved the
		// claim, having been written to confirm it.
		forget_uploads();
		// AND THE GROUND, which is the fourth thing this route owes and was
		// missing for exactly the reason the paragraph above sets out. The
		// re-ask went into resume() first, which covers a shell-out and
		// reaches nothing here: s_handovers moves only in
		// qtty_cont_handler(), and a plain suspend/resume moves no counter,
		// so this block does not fire for one and resume() does not fire for
		// the other. A theme changed while the job was STOPPED -- which is
		// where somebody goes to change it, their shell being in front of
		// them -- would otherwise never be asked about again.
		query_colors();
	}

	winsize ws{};
	// ws_row as well as ws_col, for the reason the constructor now gives:
	// this refused a zero column count and accepted a zero row count, and the
	// two are one condition arriving at one place.
	if (ioctl(g_out, TIOCGWINSZ, &ws) != 0 || ws.ws_col <= 0 || ws.ws_row <= 0) return;

	// Before the early return below, not after it. The comment on that return
	// names the exact case this is for: SIGWINCH also fires when only the
	// PIXEL size changed -- a font size change, or a window resize that does
	// not cross a cell boundary -- and then the cell count is the one thing
	// that has not moved while every pixel measurement qtty holds has.
	query_geometry();

	const QSize now(ws.ws_col, ws.ws_row);
	if (now == cells_) return;
	cells_ = now;
	if (sink_) sink_->on_resize(cells_);
}

// ---- restoring the terminal when nothing gets to run ----------------------
// suspend() undoes everything resume() did, and it runs from the destructor.
// A destructor is not reached by a signal, and it is not reached by exit()
// either. Measured: before this, SIGINT, SIGTERM, SIGHUP, SIGQUIT, SIGSEGV and
// SIGABRT were all at their default disposition with the backend running --
// so a kill from another window, a crash, or a hangup left the terminal in
// raw mode, on the alternate screen, with mouse reporting on and the cursor
// hidden.
//
// suspend()'s own comment says what that costs: "a terminal left in mouse
// mode writes an escape burst into the user's shell on every click, for the
// rest of that shell's life." The happy path was defended and nothing else
// was.
//
// Everything here is async-signal-safe. write(2) and tcsetattr are on POSIX's
// list; printf and fflush, which suspend() uses, are not -- a handler that
// called them could deadlock on stdio's own lock, which is exactly the kind
// of failure that only happens on the day something has already gone wrong.
namespace {

// The two sequences, named once. Each is written from two places -- resume()
// and suspend() for the ordinary path, and enter_terminal()/leave_terminal()
// below for the signal handlers, which cannot call into Qt. Naming them once
// is the point: a second copy of a rule arrived at by measurement is the kind
// that drifts.
//
// This comment said "three places for the enter and three for the leave"
// until 2026-09-03, when they were counted. Two each.
// `22;2t` pushes the terminal's title on entry and `23;2t` pops it on the
// way out, which is XTWINOPS and is what makes setting a title polite: the
// shell prompt the user had before qtty ran comes back when it exits,
// including on the signal path below, which writes these same two strings.
// A terminal that does not implement the pair ignores both, and then a
// title we set simply outlives us -- the same as any other TUI that sets
// one without pushing.
//
// `0 q` closing kLeave is DECSCUSR's reset, and it is in this string for
// exactly the reason `23;2t` is. set_cursor() now names a caret shape
// (see below), and a shape is terminal state the way a title is: it
// outlives the process that set it. A program that exits leaving the
// user's cursor a block has changed something that was not its to change,
// and the user has no way to know what did it -- the caret is simply
// wrong in every shell command after, until they reset it by hand or
// start a new terminal.
//
// Here rather than in suspend() alone because there are two routes out
// and only one of them is a call: the fatal handler and SIGTSTP reach
// leave_terminal(), which writes this same string, and a reset living in
// suspend() would cover the clean exit and miss every crash and every
// Ctrl+Z. That is the shape read_winch()'s comment records paying for
// with the title -- "the suite went green while the chat example, stopped
// and resumed through a real bash, still showed the shell's title".
//
// 0 rather than 1 or 2: DECSCUSR's parameter 0 means "the terminal's
// configured default", which is the user's own setting, while 1 and 2
// would both be this library choosing a caret for them on the way out.
// A terminal that does not implement DECSCUSR consumes it -- measured,
// see set_cursor() -- and was never going to have a shape of ours to
// put back anyway.
//
// BDSM, ECMA-48 mode 8, set to EXPLICIT on the way in (`8l`) and back to
// implicit, the default, on the way out (`8h`). qtty sends every row in
// VISUAL order -- Qt's text layout has already run the Unicode
// bidirectional algorithm, and drawTextItem() places a right-to-left run
// reversed -- so a terminal that reorders on its own (VTE does, by default)
// would reverse it a second time. The terminal-bidi recommendation that VTE
// implements says exactly this: a full-screen program that does its own
// ordering asks for explicit mode. A terminal with no bidi support consumes
// both, which is every other terminal qtty has been measured on.
const char kEnter[] = "\033[?1049h\033[?25l\033[?1006h\033[?1002h"
                      "\033[?2004h\033[?1004h\033[22;2t\033[8l";
// SYNCHRONISED OUTPUT IS CLOSED FIRST, and it is here because nothing else
// closed it. `?2026h` is written at the head of a frame and `?2026l` at the
// tail of the SAME byte array, so an early return cannot leave the bracket
// open -- there is none between them. What can is stopping between the two
// halves reaching the terminal: stdio's flush of a large frame is not one
// write(2), and leave_terminal() runs from a signal handler. The frame's
// own comment names the symptom -- "a terminal that stops repainting, which
// is the worst failure this file has available and would be nobody's first
// hypothesis".
//
// THE ASYMMETRY IS THE ARGUMENT rather than the odds. Two modes are set
// outside this constant: the kitty keyboard push, which the handler below
// pops by hand because `g_kbd_wanted` says it was pushed, and this one,
// which nothing undid. A mode qtty can set and does not clear is the shape
// every sequence in this string exists to prevent.
//
// FIRST, because a terminal buffering output shows nothing until the
// bracket closes -- so closing it last would make the rest of this restore
// invisible on exactly the terminals that implement it. Unconditional, like
// the three reporting modes beside it: a terminal without the mode consumes
// the reset, which is the argument `0 q` and the title pop already make.
const char kLeave[] = "\033[?2026l\033[8h\033[23;2t\033[?1004l\033[?2004l"
                      "\033[?1003l\033[?1002l\033[?1006l\033[0m\033[?1049l"
                      "\033[?25h\033[0 q";

struct Restore {
	struct termios saved {};      // as the terminal was before qtty
	struct termios raw_mode {};   // as qtty wants it, to put back on SIGCONT
	volatile sig_atomic_t armed = 0;
	int raw = 0, tty = 0;
};
Restore g_restore;

// The signals that end a process without unwinding. SIGWINCH and SIGPIPE are
// not here: they have handlers of their own and do not terminate.
const int g_fatal[] = { SIGINT, SIGTERM, SIGHUP, SIGQUIT,
                        SIGSEGV, SIGABRT, SIGBUS, SIGFPE, SIGILL };
struct sigaction g_prev[sizeof(g_fatal) / sizeof(g_fatal[0])];
struct sigaction g_prev_tstp, g_prev_cont, g_prev_winch;
bool g_winch_saved = false;
// SIGWINCH is in this group now, and getting it here took two tries.
//
// suspend() says the handlers go with the terminal -- "a program that suspends
// to shell out has a terminal it did not take over" -- and SIGWINCH was
// installed once, with nullptr for the old action, so the host application's
// own handler was taken permanently. Restoring it on suspend() is the obvious
// fix and it reddened an existing check, because the flag it was guarded by
// answers "did anybody install" and the question is "is anybody still using
// it": PROCESS-WIDE state released on a PER-INSTANCE event, so a second
// backend going out of scope took the handler from the first, which was still
// active and still owned the terminal.
//
// A count answers the real question. resume() takes a reference and installs
// on the first, suspend() drops one and restores on the last -- both guarded
// by `active_`, so a repeated resume or suspend on one backend moves nothing.
// The fatal handlers and the job-control pair were under the same flag and
// had the same latent fault; they share the count, so the fix is one
// mechanism rather than three.
//
// What made it look like a design decision the first time is that "an
// ownership model" is a bigger phrase than the thing needed. No policy
// changes here: the documented behaviour is already "the handlers go with the
// terminal", and the count is what makes that sentence true when more than
// one backend exists.
// How many backends are active. The handlers are installed on the first and
// restored on the last.
//
// Kept with the pid that counted them, because fork() copies the number and
// not the terminal. A child that takes a backend of its own is the FIRST one
// in its process however many its parent holds, and without this it inherits
// a non-zero count, installs nothing and arms nothing -- so a crash in the
// child leaves the child's terminal broken. Found by the suite, which forks
// onto a pty to watch a process die; the fix for the nested case had made
// every forked child look nested.
int g_owners = 0;
pid_t g_owner_pid = 0;

// Give the terminal back. Does NOT disarm: SIGTSTP hands it back and SIGCONT
// takes it again, any number of times, and only the fatal path is once.
// NOT IN A FORKED CHILD, which has the handlers and not the terminal: killing
// a worker process put its parent's screen away and its keyboard in line mode.
bool terminal_is_ours() { return g_restore.armed && g_owner_pid == ::getpid(); }

template <size_t N>
void write_from_signal(const char (&bytes)[N]) {
	const bool gone = !write_whole(g_out, bytes, N - 1, 1000);
	(void)gone;                          // nothing useful to do in a handler
}

void leave_terminal() {
	if (!terminal_is_ours()) return;
	if (g_restore.tty) {
		// The keyboard protocol comes off FIRST, before the alternate
		// screen goes, for the reason every restore sequence is ordered:
		// undo in the reverse order of doing, so nothing is left set on a
		// terminal this process no longer owns.
		if (g_kbd_wanted) write_from_signal("\033[<u");
		if (g_mok_wanted) write_from_signal(kMokOff);
		write_from_signal(kLeave);
	}
	if (g_restore.raw) tcsetattr(0, TCSANOW, &g_restore.saved);
}

// And take it back, after a stop. The mirror of the above, in the mirror
// order: the terminal's modes before the screen, because the screen is what
// the user sees change.
void enter_terminal() {
	if (!terminal_is_ours()) return;
	if (g_restore.raw) tcsetattr(0, TCSANOW, &g_restore.raw_mode);
	if (g_restore.tty) {
		write_from_signal(kEnter);
		if (g_motion_wanted) write_from_signal(kMotionOn);
		// And the keyboard flags again, because a pop happened on the way
		// out and a stop-and-continue goes through both. Without this a
		// Ctrl+Z and an fg would silently take Ctrl+Shift+letter away for
		// the rest of the run.
		if (g_kbd_wanted) {
			write_from_signal("\033[>5u");
			if (g_kbd_releases) write_from_signal(kKbdReleasesOn);
		}
		if (g_mok_wanted) write_from_signal(kMokOn);
	}
}

// Sent by somebody, as against raised by a fault: a program may have an answer
// to it and go on.
bool can_be_survived(int sig) {
	return sig == SIGINT || sig == SIGTERM || sig == SIGHUP || sig == SIGQUIT;
}

extern "C" void qtty_cont_handler(int);
extern "C" void qtty_fatal_handler(int, siginfo_t *, void *);

// Not this library's, which a forked child inherits from its parent.
bool has_own_handler(const struct sigaction &was) {
	if (was.sa_flags & SA_SIGINFO) return was.sa_sigaction != qtty_fatal_handler;
	return was.sa_handler != SIG_DFL && was.sa_handler != SIG_IGN;
}

// A PROGRAM'S OWN HANDLER IS CALLED, and was not. main() installing one for
// SIGTERM or SIGHUP, to save and to leave through the event loop, is what Qt's
// own documentation shows; this took its place for the length of exec() and
// ended the program with the default instead. The terminal is given back
// first, since the handler may print or never return, and is taken again where
// it does return and the signal is one a program may live through.
extern "C" void qtty_fatal_handler(int sig, siginfo_t *info, void *context) {
	leave_terminal();
	release_output_from_signal();
	for (size_t i = 0; i < sizeof(g_fatal) / sizeof(g_fatal[0]); ++i) {
		if (g_fatal[i] != sig || !has_own_handler(g_prev[i])) continue;
		if (g_prev[i].sa_flags & SA_SIGINFO)
			g_prev[i].sa_sigaction(sig, info, context);
		else
			g_prev[i].sa_handler(sig);
		if (can_be_survived(sig)) {
			qtty_cont_handler(SIGCONT);
			return;
		}
	}
	unshare_from_signal();
	g_restore.armed = 0;                 // once, however many signals arrive
	// Back to the default and re-raise, so the exit status, the core dump and
	// whatever the shell reports are what they would have been. Restoring the
	// terminal is the only thing this adds; it does not swallow the failure.
	signal(sig, SIG_DFL);
	raise(sig);
}

// And a program that leaves by exit() with its screen up, which runs no
// destructor of a backend on the stack either: the shell got a raw terminal on
// the alternate screen, reporting its mouse.
void leave_at_exit() {
	if (g_owner_pid != ::getpid()) return;       // a fork: the parent's terminal
	leave_terminal();
	g_restore.armed = 0;
	release_output();
}

// Ctrl+Z is a key now that ISIG is cleared, but `kill -TSTP` still arrives --
// and backend.h has named this case from the start: suspend() is documented
// as being for "SIGTSTP / shelling out". Nothing implemented it, so a stopped
// program left its shell looking at the alternate screen, in raw mode, with
// the cursor hidden and mouse reporting on. The user's next keystroke went
// nowhere visible.
extern "C" void qtty_stop_handler(int sig) {
	leave_terminal();
	// Stop for real, with the default action, then put the handler back so
	// the next Ctrl+Z or kill behaves the same. Execution resumes here when
	// SIGCONT arrives.
	//
	// The signal is UNBLOCKED around the raise, and that is the whole of the
	// difference between this and a livelock. A handler runs with its own
	// signal blocked, so raise() only makes it PENDING: it is delivered when
	// the handler returns -- by which time the line below has put this handler
	// back, so it arrives here again, and again. Measured on a pseudo-terminal
	// before the fix: the child never returned from raise(), and wrote the
	// leave sequence four hundred times until the test killed it.
	//
	// Unblocked, the raise stops the process HERE. Execution resumes on the
	// continue, after which the mask and the handler are restored -- in that
	// order, so nothing arrives between them.
	//
	// The loop was blamed on an orphaned process group before it was measured,
	// on the theory that the stop was being discarded. It was not: with this
	// fix the same child stops and its parent sees it stop. The livelock was
	// the whole cause, and the environment was innocent -- which is worth the
	// line, because the wrong explanation was the more comfortable one.
	struct sigaction dfl {}, prev_action {};
	dfl.sa_handler = SIG_DFL;
	sigemptyset(&dfl.sa_mask);
	sigaction(sig, &dfl, &prev_action);
	sigset_t just_this, prev_mask;
	sigemptyset(&just_this);
	sigaddset(&just_this, sig);
	sigprocmask(SIG_UNBLOCK, &just_this, &prev_mask);
	raise(sig);
	sigprocmask(SIG_SETMASK, &prev_mask, nullptr);
	sigaction(sig, &prev_action, nullptr);
}

// And take the terminal back when the job is resumed. The repaint is not done
// here -- a handler cannot compose a frame -- it is asked for through the
// SIGWINCH pipe, which already exists and already means "look at the terminal
// again". That is not a trick: a terminal genuinely may have been resized
// while the program was stopped, so re-measuring is the correct thing to do
// as well as the convenient one.
extern "C" void qtty_cont_handler(int) {
	if (!terminal_is_ours()) return;
	enter_terminal();
	// Which KIND of nudge this is, because the two are not the same event.
	// enter_terminal() is the async-signal-safe half of resume() and can put
	// back only what a handler may write; the title cannot be restored from
	// here, since the bytes live in a QByteArray member. read_winch() is
	// already the GUI-thread end of this pipe, so it is told to finish the
	// job. Set BEFORE the nudge, or the pipe could be drained first.
	s_handovers = s_handovers + 1;
	qtty_winch_handler(SIGWINCH);
}

} // namespace

void AnsiBackend::resume() {
	if (active_) return;
	// Terminal control goes to a terminal and nowhere else. Emitting it
	// unconditionally means a run whose output is redirected writes the
	// alternate-screen switch, the mode sets and the mode resets into the
	// file -- and a test that constructs a backend takes the developer's
	// screen with it. Found exactly that way: the suite's first PASS line
	// came out appended to a mode-setting sequence.
	//
	// Input setup is asked about separately, because the two ends are
	// independent: output can be a pipe while input is still a keyboard.
	tty_out_ = isatty(g_out);
	// The user's modes are those of the FIRST time: one lent out to a program
	// that was killed comes back as that left it, and went on being left so.
	termios now{};
	if (isatty(0) && tcgetattr(0, &now) == 0) {
		if (!raw_ok_) saved_ = now;
		termios t = saved_;
		// ISIG and IXON go too, and leaving them on was not a small thing.
		// With ISIG set the terminal DRIVER turns Ctrl+C into SIGINT before
		// any byte reaches read_input(), so InputRouter's quit keys -- which
		// default to Ctrl+C, and which set_quit_keys() exists to change --
		// could never see that chord from a real keyboard, and neither could
		// the rule that makes Ctrl+C copy inside a text field. Two mechanisms
		// for one key, and the one that ran was not the one the code reasons
		// about.
		//
		// IXON is the same shape with a worse symptom: Ctrl+S is flow
		// control, so a user who types it sees the application stop
		// responding with no way to know why, and Ctrl+Q is spent unfreezing
		// it rather than reaching the application.
		//
		// A full-screen program owns its keyboard; that is what taking the
		// alternate screen means. The cost is that Ctrl+C no longer kills a
		// program whose event loop has stopped -- a kill from another window
		// still does, and so does the quit key once the loop is running.
		//
		// The translation flags are deliberately left alone. ICRNL and the
		// rest decide what byte Enter arrives as, and the decoder was written
		// against what they do now; changing them is a separate measurement.
		t.c_lflag &= ~(ICANON | ECHO | ISIG);
		t.c_iflag &= ~IXON;
		t.c_cc[VMIN] = 1; t.c_cc[VTIME] = 0;
		tcsetattr(0, TCSANOW, &t);
		g_restore.raw_mode = t;
		raw_ok_ = true;
	}
	// Alternate screen and hidden cursor, then the three reporting modes the
	// runtime already has sinks for and never received anything on. Each is
	// switched off again in suspend(): a terminal left in mouse-reporting mode
	// after the program exits pastes escape sequences into the user's shell
	// every time they click, and that outlives the process.
	//
	//   1006  SGR mouse reporting -- coordinates as decimal parameters rather
	//         than as bytes, so columns past 223 are expressible at all.
	//   1002  report presses, releases and drags. Bare motion, 1003, is a
	//         packet per cell moved, and is set_pointer_motion()'s.
	//   2004  bracketed paste, so a paste arrives as text rather than as a
	//         burst of keystrokes that autorepeat handling cannot tell from
	//         typing.
	//   1004  focus in/out, which is how a TUI knows the user has switched
	//         terminal window or tab. Qtty::terminal_focused() is where it
	//         ends up, and the focus mark is what it decides.
	if (tty_out_) write_out(kEnter);
	if (tty_out_ && g_motion_wanted) write_out(kMotionOn);
	// AND THE KITTY KEYBOARD PROTOCOL, pushed rather than set: CSI > <flags> u
	// puts qtty's flags on the terminal's own stack and CSI < u pops them on
	// the way out, so a program qtty shells out to -- an editor, a pager --
	// gets the terminal back as it found it. Setting the flags outright
	// would leave whatever this process chose in place for whoever came
	// next.
	//
	// FLAG 1, "disambiguate escape codes", which is the conservative member
	// of the set, and 4, which has such a key say what Shift makes of it:
	// where `/` is Shift and 7, Ctrl+/ came as Ctrl+Shift+7. Flag 1 sends the keys a legacy encoding cannot express
	// -- Ctrl+Shift+letter, and a lone Escape that no longer has to be told
	// from the start of a sequence by a timer -- and leaves ordinary typing
	// as ordinary bytes. The louder flags report every key press and release
	// and would turn text entry into a stream of events this decoder does
	// not want.
	//
	// Only where the terminal answered the query. A push to a terminal that
	// does not implement the protocol is an unknown CSI and would be
	// ignored, so this is caution rather than necessity -- but the pop on
	// the way out is not: popping a stack that was never pushed is the one
	// half that could do harm.
	if (tty_out_ && g_kbd_wanted) {
		write_out("\033[>5u");
		if (g_kbd_releases) write_out(kKbdReleasesOn);
	}
	if (tty_out_ && g_mok_wanted) write_out(kMokOn);

	// SIGPIPE would kill the process outright when the far end of the output
	// goes away, and for a terminal program that is an ordinary event: the
	// window is closed, or the output is a pipe whose reader has finished.
	// Found by writing the capability query to a socket whose peer had
	// closed -- the whole suite died with signal 13 and no message at all,
	// which is what this failure always looks like.
	//
	// Ignored rather than handled, which is only safe while every write goes
	// through write_out() and its result is read -- every one but suspend()'s
	// handover, which says beside itself why it is the exception. It was
	// not: this comment
	// used to claim the checking was already there, and no write in the file
	// did any -- four bound the return and discarded it in the next
	// statement, ferror() was read nowhere, and the frame path read nothing.
	// So the signal that used to stop a program whose reader had gone was
	// traded for a program that does not stop: measured with the chat
	// example, stdin a pty and stdout a pipe whose reader closes, it was
	// still running and still accumulating CPU four seconds later, drawing
	// frames into a descriptor nothing was reading. Taken at the same point
	// as SIGWINCH, which is where qtty takes over the terminal anyway.
	//
	// AND NOT PUT BACK, alone among the signals this file touches -- the
	// teardown restores the fatal set, SIGTSTP, SIGCONT and SIGWINCH from
	// their saved dispositions and leaves this one ignored. That reads as an
	// omission and is not, and the reason is in the teardown's own tail:
	// `flush_deferred_messages()` runs AFTER the restore block and writes to
	// stderr with fprintf -- those are the messages qtty held back BECAUSE
	// the terminal was busy -- so putting SIG_DFL back before it would
	// reintroduce death by SIGPIPE in front of the one write whose whole
	// purpose is to be seen. 8.514 read the order rather than supposing it.
	//
	// The cost of leaving it is that a program carrying on after its session
	// has SIGPIPE ignored for the rest of its life, so a write to a closed
	// pipe returns EPIPE where it would once have killed the process -- a
	// behaviour an unchecked write loop can spin on. That is the same trade
	// the paragraphs above take for the session, extended past it because
	// the alternative is losing the diagnostics.
	signal(SIGPIPE, SIG_IGN);

	if (s_winch_pipe[0] < 0 && ::pipe(s_winch_pipe) == 0) {
		// Both ends non-blocking, and the RESULT READ. read_winch() drains
		// this pipe with `while (read(...) > 0)` on the GUI thread, so a
		// descriptor that stayed blocking does not degrade the resize
		// handling -- it freezes the application on the first SIGWINCH, a
		// long way from here and with nothing pointing back.
		//
		// The result was discarded before, which is worse than an unchecked
		// guard: there was not even a condition to fail. Carrying on without
		// the flag keeps exactly the hazard the line exists to remove. If it
		// cannot be set, the pipe is closed and no notifier is installed --
		// resizes are missed, which is a visible degradation rather than a
		// hang.
		const int rf = fcntl(s_winch_pipe[0], F_SETFL, O_NONBLOCK);
		const int wf = fcntl(s_winch_pipe[1], F_SETFL, O_NONBLOCK);
		if (rf < 0 || wf < 0) {
			qCWarning(lc_terminal, "qtty: the SIGWINCH pipe cannot be made non-blocking, so "
			         "terminal resizes will not be noticed; draining it on the "
			         "GUI thread would hang the application instead");
			::close(s_winch_pipe[0]);
			::close(s_winch_pipe[1]);
			s_winch_pipe[0] = s_winch_pipe[1] = -1;
			// Not a return: the notifier below is already conditional on a
			// valid descriptor, and returning here would skip `active_ = true`
			// and leave the backend in a state suspend() declines to undo.
			// Fixing one inert failure path by writing another would be a
			// poor way to take the lesson.
		}
	}
	if (s_winch_pipe[0] >= 0 && !winch_notifier_) {
		winch_notifier_ = new QSocketNotifier(s_winch_pipe[0],
		                                     QSocketNotifier::Read, this);
		QObject::connect(winch_notifier_, &QSocketNotifier::activated,
		                 this, [this] { read_winch(); });
	}
	if (g_owner_pid != ::getpid()) {   // a fork: the parent's count is not ours
		g_owners = 0;
		g_winch_saved = false;
		g_owner_pid = ::getpid();
	}
	if (g_owners++ == 0) {
		// Armed only once the state it would restore is known, and only by
		// the FIRST backend, which is the one holding the terminal as the
		// user left it. A nested resume would re-arm with what the outer
		// backend left behind -- raw mode, alternate screen -- so a crash
		// would "restore" the terminal to the state it needed rescuing
		// from. Same fault as the handler release below and found beside
		// it: the arm and the disarm were both per-instance where the
		// thing they guard is process-wide.
		g_restore.saved = saved_;
		g_restore.raw = raw_ok_ ? 1 : 0;
		g_restore.tty = tty_out_ ? 1 : 0;
		g_restore.armed = 1;
		// After setup()'s own, so before it: what was held back is said on
		// the terminal given back.
		static const int at_exit = std::atexit(leave_at_exit);
		Q_UNUSED(at_exit);

		// SIGWINCH with the rest, now that there is something that knows
		// when the last one leaves. The pipe it writes to is process-wide
		// and made once; the HANDLER belongs to the span in which a backend
		// owns the terminal.
		if (s_winch_pipe[0] >= 0) {
			struct sigaction wa{};
			wa.sa_handler = qtty_winch_handler;
			sigemptyset(&wa.sa_mask);
			wa.sa_flags = SA_RESTART;   // do not break the read() in read_input()
			sigaction(SIGWINCH, &wa, &g_prev_winch);
			g_winch_saved = true;
		}

		struct sigaction sa {};
		sa.sa_sigaction = qtty_fatal_handler;
		sigemptyset(&sa.sa_mask);
		for (size_t i = 0; i < sizeof(g_fatal) / sizeof(g_fatal[0]); ++i) {
			sigaction(g_fatal[i], nullptr, &g_prev[i]);
			const bool lives = can_be_survived(g_fatal[i]);
			const bool own = has_own_handler(g_prev[i]);
			// One the program ignores stays ignored: nohup, for one.
			if (lives && !own && g_prev[i].sa_handler == SIG_IGN) {
				qCDebug(lc_terminal, "signal %d is ignored by the program and"
				        " stays so", g_fatal[i]);
				continue;
			}
			// Belt as well as braces on re-entry, where there is no return.
			sa.sa_flags = SA_SIGINFO | (lives && own
			    ? g_prev[i].sa_flags & SA_RESTART : int(SA_RESETHAND));
			sigaction(g_fatal[i], &sa, nullptr);
			if (own)
				qCDebug(lc_terminal, "signal %d has a handler of the program's"
				        " own, which is called once the terminal is given back",
				        g_fatal[i]);
		}
		// Job control, which does not end the process and so is not in that
		// list: hand the terminal back on a stop and take it again on a
		// continue. SA_RESTART on both, so a read() in read_input() is not
		// broken by being suspended and resumed.
		struct sigaction job {};
		sigemptyset(&job.sa_mask);
		job.sa_flags = SA_RESTART;
		job.sa_handler = qtty_stop_handler;
		sigaction(SIGTSTP, &job, &g_prev_tstp);
		job.sa_handler = qtty_cont_handler;
		sigaction(SIGCONT, &job, &g_prev_cont);
	}
	active_ = true;
	// From here the screen is this backend's, which the fatal-message path
	// needs to know: it gives the terminal back before printing, and until
	// this line only exec() knew, so an application driving its own frame
	// loop printed onto a frame about to be torn down (terminal_owner.h).
	take_terminal(this);
	// Where the frames have a descriptor of their own, setup() having run.
	if (tty_out_ && g_out_stream && g_out == g_held) hold_output(g_held);

	// A resume may be coming back to a terminal that changed size while this
	// backend did not have it, and until this line nothing re-measured. The
	// size was read once in the constructor and after that only by a
	// SIGWINCH -- so resume() came back believing whatever was true when it
	// left.
	//
	// The SIGTSTP path was already right and is the model: qtty_cont_handler()
	// nudges the SIGWINCH pipe for exactly this reason, saying that a
	// terminal genuinely may have been resized while the program was stopped.
	// What that covers is a STOPPED job, not the other thing backend.h names
	// suspend() for -- "SIGTSTP / shelling out".
	//
	// And the way a shell-out loses a resize is NOT the one it is natural to
	// assume. The obvious story is that the child takes the terminal's
	// foreground process group, so the resize signals the child; that happens
	// only under a shell with job control, and an application running
	// QProcess or system() keeps the foreground itself and IS signalled.
	//
	// It is lost anyway, and read_winch() says why on its own first line: it
	// DRAINS the self-pipe and then refuses, because the backend is
	// suspended. So an application that keeps its event loop turning while
	// the child runs -- QProcess with a nested QEventLoop, which is the
	// ordinary way to wait for one without freezing -- has the byte consumed
	// and the resize discarded, with nothing left to replay it.
	//
	// Measured from the seat an application sits in, against the installed
	// headers, with this line disabled: a terminal resized to 12 rows while
	// the child held it was drawn 14 rows deep on return. With it, 12.
	//
	// read_winch() rather than a second copy of the ioctl: it is already the
	// one place that re-measures, re-asks for the pixel geometry a font
	// change moves without moving the cell count, and tells the sink only
	// when the cell count actually differs. Synchronously, so that an
	// application which calls resume() and then present() draws at the right
	// size without first turning the event loop.
	//
	// Not on the FIRST resume, which is the constructor's: caps_query()
	// already carries the 14t and 16t the geometry query would repeat, and
	// the size has just been read by the ioctl above this call.
	if (!first_resume_) read_winch();

	// And the title, for the same reason and from the other direction. This
	// backend's own kLeave popped the title stack on the way out, so the
	// terminal is showing whatever was there before qtty ran -- and the
	// kEnter above has just pushed THAT, not the program's.
	//
	// It has to be restored here rather than by whoever set it.
	// TitleKeeper::publish() suppresses a title the terminal is already
	// showing, and after a handover its `last_` is right about what the
	// application wants and wrong about what the terminal has: the dedupe
	// that saves an escape sequence per change would guarantee the title was
	// never sent again. Measured through bash: "qtty chat" on startup, the
	// shell's title from the first Ctrl-Z onward, for the rest of the run.
	//
	// The backend restoring what the backend's own handover removed also
	// keeps the keeper honest -- it goes on describing changes the
	// application makes, which is the only thing it can see.
	if (!first_resume_) ++handovers_;
	if (notifier_ && !input_ended_) notifier_->setEnabled(true);
	if (!first_resume_ && !last_title_.isEmpty()) write_out(last_title_);
	// And the terminal's copy of every picture, for the same reason and by
	// the same argument as the title above: kitty drops a transmitted image
	// when the alternate screen goes, measured with a q=0 placement that
	// answers OK before the switch and ENOENT after. read_winch() does this
	// for the Ctrl+Z route; a shell-out reaches neither that block nor any
	// counter, so the call belongs here as well -- two routes, two copies,
	// which is what the title already needed.
	if (!first_resume_) forget_uploads();
	// And everything half-decoded, by the same argument as the two above: a
	// shell-out reaches this and no counter, so read_winch()'s copy covers
	// Ctrl+Z and nothing else.
	if (!first_resume_) forget_partial_input();
	// What was typed whole before suspend() had its answer is another matter,
	// and is delivered from the event loop: a key may do anything, and the
	// caller has not drawn yet.
	if (!first_resume_ && !typed_ahead_.isEmpty() && notifier_)
		QTimer::singleShot(0, notifier_, [this] { deliver_typed_ahead(); });
	// And the COLOURS, which query_colors() argues for at length. It goes
	// AFTER forget_partial_input() rather than before, and the reason is
	// not that the order matters today: nothing between the two turns the
	// event loop, so no reply can arrive in between and either order works.
	// It is that the discard exists to throw away everything half-decoded,
	// and a query whose answer it could reach would lose that answer
	// silently -- so the two lines are kept in the order that cannot go
	// wrong when somebody adds something between them.
	//
	// Not on the first resume, for the reason read_winch() is not: the
	// constructor's caps_query() carries both OSC queries already, and
	// asking again would spend a round trip to learn what collect_caps()
	// has just been told.
	if (!first_resume_) query_colors();
	first_resume_ = false;
}

void AnsiBackend::suspend() {
	if (!active_) return;
	drain_caps_answer();
	drain_there_answer();
	// The reporting modes go off before the alternate screen does, and they
	// matter more than the screen restore: a terminal left in mouse mode
	// writes an escape burst into the user's shell on every click, for the
	// rest of that shell's life. Reset in the reverse order they were set.
	// The one write that does NOT go through write_out(), and the exception
	// is the point rather than an oversight: this is the backend giving the
	// terminal up, so a failure here has nobody to report to. It also runs
	// from ~AnsiBackend(), where the sink is on its way out and delivering a
	// quit into it would be worse than losing the news that a terminal
	// nobody is going to draw on again has gone.
	if (tty_out_) {
		// The keyboard flags come off first, for the reason the modes below
		// do: undo in the reverse order of doing. This is a second pop site
		// rather than a call to leave_terminal(), because that one is the
		// SIGNAL path and this is the ordinary one -- and a pop that only
		// happened on the signal path would leave the flags set for every
		// program after an ordinary exit, which is the whole reason they
		// are pushed rather than set.
		QByteArray leave;
		if (g_kbd_wanted) leave += "\033[<u";
		if (g_mok_wanted) leave += kMokOff;
		leave += kLeave;
		fflush(out_stream());
		if (!write_whole(fileno(out_stream()), leave.constData(),
		                 size_t(leave.size()), 5000))
			qCDebug(lc_terminal, "the terminal did not take the end of the"
			        " screen: %s", strerror(errno));
	}
	if (raw_ok_) tcsetattr(0, TCSANOW, &saved_);
	// The handlers go with it: a program that suspends to shell out has a
	// terminal it did not take over, and a crash in the shell is not this
	// library's to tidy after.
	if (g_owners > 0 && --g_owners == 0) {
		// Disarmed with the handlers rather than before them. An inner
		// backend going out of scope used to disarm the emergency restore
		// while the outer one was still drawing, so a kill after that left
		// the terminal raw and on the alternate screen with nothing to put
		// it back -- exactly the damage this mechanism exists to prevent,
		// removed by the object that was not using it.
		g_restore.armed = 0;
		for (size_t i = 0; i < sizeof(g_fatal) / sizeof(g_fatal[0]); ++i)
			sigaction(g_fatal[i], &g_prev[i], nullptr);
		sigaction(SIGTSTP, &g_prev_tstp, nullptr);
		sigaction(SIGCONT, &g_prev_cont, nullptr);
		if (g_winch_saved) {
			sigaction(SIGWINCH, &g_prev_winch, nullptr);
			g_winch_saved = false;
		}
		release_output();
	}

	active_ = false;
	// Its keys are the other program's too, where shell_out()'s body waits in
	// an event loop: this took every other one of them from the editor.
	if (notifier_) notifier_->setEnabled(false);
	qCDebug(lc_terminal, "the terminal is lent out: nothing is drawn on it or"
	        " read from it until it is taken back");
	release_terminal(this);          // and the outer one, if any, has it again
	// The terminal is the user's again, so anything held back can be said.
	flush_deferred_messages();
}

// ---- output ----------------------------------------------------------------
// The last SGR state written, so that a run of identical cells costs nothing.
// It caches the cell's colours rather than the quantised ones: equal inputs
// quantise equally, and the authored ANSI-16 index is part of Color's identity
// (color.h), so two colours that would emit different bytes never compare
// equal here.
struct Sgr { Color fg, bg; Attrs attrs; bool primed = false; };

// The state ESC[0m leaves the terminal in, as a value the cache can hold.
//
// sgr_sequence() opens with ESC[0m and appends to it, so a cell carrying the
// defaults emits exactly those four bytes -- which is what makes a reset
// something that can be RECORDED rather than only performed. Writing the
// reset and then marking the cache unknown spends the next default cell's
// four bytes saying what the terminal has just been told: measured over a
// fresh 80x24 program, 252 of 3609 bytes were an SGR identical to the one
// before it, seven per cent of a full redraw.
static const Sgr kAfterReset{Color(), Color(), Attrs(), true};

// Put the terminal at the defaults, and say so only if it is not there yet.
//
// Every caller of this wants the same guarantee -- from here on the terminal
// is at its defaults -- and that guarantee is equally true when nothing had
// to be written to obtain it. The unconditional form spent four bytes at the
// end of every run whose last cell already carried the defaults, which for a
// screen of ordinary text is most of them.
static void reset_sgr(QByteArray &out, Sgr &cur) {
	if (!(cur.primed && cur.fg == kAfterReset.fg && cur.bg == kAfterReset.bg
	      && cur.attrs == kAfterReset.attrs))
		out += "\033[0m";
	cur = kAfterReset;
}

static void emit_sgr(QByteArray &out, const Cell &c, Sgr &cur,
                    Capabilities::ColorDepth depth) {
	if (cur.primed && c.fg == cur.fg && c.bg == cur.bg && c.attrs == cur.attrs) return;
	QByteArray seq = sgr_sequence(c.fg, c.bg, c.attrs, depth);  // section 6:
	// sgr_sequence() opens with ESC[0m deliberately -- "known state, then
	// build up" -- and that reset says nothing when the terminal is already
	// at the defaults, which after a run of ordinary text it is. Dropped only
	// in that case, so the sequence still establishes the state it names
	// whenever the state is anything else.
	//
	// This is the rest of the seven per cent: measured over a fresh 80x24
	// program, 252 of 3609 bytes were an SGR identical to the one before it,
	// and the row terminators were only part of it -- the other part was
	// every styled run that followed an unstyled one paying four bytes to
	// reset what was already reset.
	if (cur.primed && cur.fg == kAfterReset.fg && cur.bg == kAfterReset.bg
	    && cur.attrs == kAfterReset.attrs && seq.startsWith("\033[0m"))
		seq = seq.mid(4);
	out += seq;                                        // theme.cpp owns
	cur = {c.fg, c.bg, c.attrs, true};                 // the three depths
}

// Put bytes on the terminal, and read the result.
//
// To the descriptor and not through stdio, whose error says neither that the
// terminal was only behind nor how much of the frame it took: a frame cut off
// by a signal, or by a terminal some other program had made non-blocking, was
// read as the terminal having gone, and the program quit.
void AnsiBackend::write_out(const QByteArray &bytes) {
	// Anything put on the terminal can move its cursor -- a run of cells
	// certainly does -- so the record of where the cursor is stops being true
	// here. set_cursor() compares BEFORE it writes and re-establishes the
	// record AFTER, which is what makes this correct by construction rather
	// than by a list of the calls that matter: a write site added later is
	// simply not on such a list, and nothing would say so.
	last_cursor_.clear();
	fflush(out_stream());                  // what the program left there
	if (!write_whole(fileno(out_stream()), bytes.constData(),
	                 size_t(bytes.size()), -1)) {
		qCDebug(lc_terminal, "%d byte(s) could not be written: %s",
		        int(bytes.size()), strerror(errno));
		terminal_gone();
	}
}

// The far end has gone: the window was closed, or the output is a pipe whose
// reader has finished. read_input() already decided what that means on the
// way in -- EOF delivers Ctrl-D -- so the way out says the same thing rather
// than inventing a second answer for one direction of the same event.
//
// Once, and the flag is why. The error indicator is sticky, so every later
// write would report the same gone terminal again; a quit delivered on every
// frame is one an application cannot tell from a user leaning on the key.
//
// Cleared with it because the indicator has been CONSUMED: it is a signal
// that has now been reported, and a consumed signal left latched is one that
// any later reader of ferror(stdout) sees as a live condition. The first
// version of this comment justified the clearerr by saying the deferred
// diagnostics go out on this stream and could not while it was in error --
// which is false, flush_deferred_messages() writes to stderr. That is the
// fault this whole function exists to fix, committed into the fix for it
// within the hour: a justification asserting something about elsewhere in
// the code, in the present tense, that nothing had checked.
//
// The flag latches on TELLING rather than on noticing, which is not the same
// thing: the constructor writes to the terminal before an application has set
// a sink, so latching on the write would spend the one report on nobody and
// leave a real one with nothing left to fire. With no sink the error
// indicator stays set and the next write asks again.
void AnsiBackend::terminal_gone() {
	drop_all_shared();                     // nobody is left to read them
	if (gone_ || !sink_) return;
	gone_ = true;
	clearerr(out_stream());
	sink_->on_terminal_lost();
}

ImageEncodeKey AnsiBackend::image_key(quint64 key, const QRect &source,
                                      const QSize &extent,
                                      const QSize &drawn) const {
	ImageEncodeKey k;
	k.key = key;
	k.source = source;
	k.extent = extent;
	k.drawn = drawn;
	k.cell_px = caps_.cell_px;
	k.font_px = QSize(GridMetrics::cw(), GridMetrics::ch());
	k.mode = int(mode_);
	return k;
}

quint32 AnsiBackend::wire_id_for(const ImageEncodeKey &ek, bool *minted) {
	const auto it = wire_id_.constFind(ek);
	if (it != wire_id_.constEnd()) {
		if (minted) *minted = false;
		return *it;
	}
	// Never 31 to 35, the ids caps_query() asks under: a picture's answer
	// is then never one of the query's, however late it comes.
	if (next_wire_id_ >= kFirstQueryId && next_wire_id_ <= kLastQueryId)
		next_wire_id_ = kLastQueryId + 1;
	const quint32 id = free_wire_ids_.isEmpty() ? next_wire_id_++
	                                            : free_wire_ids_.takeLast();
	wire_id_.insert(ek, id);
	if (minted) *minted = true;
	return id;
}

// Everything that had begun to arrive and cannot finish. A sequence waits
// for its final and a paste waits for CSI 201~, and after a handover neither
// is coming -- the shell had the terminal in between. Left alone, the next
// byte typed completes the sequence as a key the user did not press, and an
// open paste accumulates everything typed afterwards instead of delivering
// it: measured, a stranded ESC [ and then "C" gave Key_Right, and a 200~
// with no close swallowed every key after it.
//
// Nothing is flushed on the way out, because no key is spelled by an
// incomplete CSI and no paste by an unterminated one. The lone-escape timer
// needs no attention either: flush_lone_escape() re-reads pending_ before it
// delivers, which is what that re-check is for.
void AnsiBackend::forget_partial_input() {
	pending_.clear();
	paste_.clear();
	in_paste_ = false;
	paste_refused_ = false;
}

void AnsiBackend::forget_uploads() {
	sent_overlays_.clear();
	for (const quint32 id : std::as_const(wire_id_)) free_wire_ids_.append(id);
	wire_id_.clear();
	upload_order_.clear();
	kitty_slots_.clear();
}

// A braille cell for the Linux console, whose fonts hold 512 glyphs and no
// braille: a mark at the height most of the dots are. A curve drawn in these
// is coarse and still where it should be, where the console's own answer for
// a glyph it lacks is a row of boxes.
static char plain_dot(char16_t braille) {
	const int dots = braille & 0xff;
	const bool top = dots & 0x1b, bottom = dots & 0xe4;
	if (top && bottom) return (dots & 0x09) && (dots & 0xc0) ? ':' : '-';
	return top ? '\'' : bottom ? '.' : ' ';
}

// And for the round and square marks its fonts lack: the bullet, the full
// block and the ring of code page 437 are in every one of them.
static const char *plain_mark(char16_t u) {
	switch (u) {
	case 0x25e6: return "o";                            // a small ring
	case 0x25aa: case 0x25ab: return "*";               // small squares
	case 0x25cf: return "\xe2\x80\xa2";                 // a large dot: a bullet
	default:     return nullptr;
	}
}

// A MESSAGE BOX'S SEVERITY ICON WHERE NOTHING CAN SHOW A PICTURE (project.md
// 8.856). Two rows of half blocks are four pixels by four, and a warning and
// an error were the same smudge. The character each is known by, in brackets,
// on the row the message begins on, in the colour the icon has. ASCII, so that
// it is there in every font; and False for any other picture, which stays one.
static bool severity_mark(CellBuffer &frame, const CellImage &ci) {
	const char *mark = nullptr;
	int ink = 7;
	switch (standard_icon_of(ci.key)) {
	case QStyle::SP_MessageBoxWarning:     mark = "[!]"; ink = 11; break;
	case QStyle::SP_MessageBoxCritical:    mark = "[x]"; ink = 9;  break;
	case QStyle::SP_MessageBoxInformation: mark = "[i]"; ink = 12; break;
	case QStyle::SP_MessageBoxQuestion:    mark = "[?]"; ink = 12; break;
	default: return false;
	}
	const QRect &r = ci.cell_rect;
	if (r.width() < 3) return false;
	const int x0 = r.left() + (r.width() - 3) / 2;
	for (int i = 0; i < 3; ++i) {
		const QPoint at(x0 + i, r.top());
		if (at.x() < 0 || at.y() < 0 || at.x() >= frame.cols()
		    || at.y() >= frame.rows() || (ci.has_clip && !ci.clip.contains(at)))
			continue;
		frame.set_glyph(at.x(), at.y(), QString(QLatin1Char(mark[i])));
		Cell &c = frame.at(at.x(), at.y());
		c.fg = Color::indexed(ink);
		c.attrs |= Attr::Bold;
	}
	return true;
}

// A rectangle of `img`, in the pixels of the picture for_terminal() made of
// it. kitty's placement selects its source out of the STORED picture, so
// the two have to be converted by one ratio or the crop selects the wrong
// part.
static QRect source_in(const QRect &source, const QSize &img, const QSize &stored) {
	if (img == stored || img.isEmpty()) return source;
	return QRect(source.x() * stored.width() / img.width(),
	             source.y() * stored.height() / img.height(),
	             qMax(1, source.width() * stored.width() / img.width()),
	             qMax(1, source.height() * stored.height() / img.height()));
}

// What a part of an image was drawn at, the whole having been drawn at
// `drawn`.
static QSize drawn_part(const QRect &source, const QSize &img, const QSize &drawn) {
	if (img.isEmpty() || source.size() == img) return drawn;
	return QSize(qMax(1, source.width() * drawn.width() / img.width()),
	             qMax(1, source.height() * drawn.height() / img.height()));
}

void AnsiBackend::present(const CellBuffer &frame, const QRegion &damage) {
	if (lent()) return;
	// Damage-limited where the caller says what changed, whole-frame where it
	// does not. An EMPTY region means "everything", which is what every
	// existing caller means by it: the compositor passes one when only an
	// image moved, and the suite writes present(f, QRegion()) throughout.
	CellBuffer composed = frame;
	// Sixel and iTerm2 have no placement handles, so moving an image means
	// re-emitting it -- on a slow link that is the whole frame budget spent
	// on a picture about to move again. While placements are moving they
	// degrade to the half-block mosaic, which is cells and diffs like any
	// other text, and the real pixels come back once scrolling settles
	// (design.md section 5.7).
	//
	// Kitty is excluded deliberately: there a placement has a handle and
	// moving it is one short escape with no re-upload, so degrading would
	// trade a cheap correct picture for a coarse one and buy nothing.
	// Placeholders first: they replace the placement mechanism entirely, so
	// none of the tier logic below applies. The image is transmitted once and
	// the placement becomes ordinary text cells, which the loop that emits
	// text handles with no knowledge that they are an image at all -- which
	// is the entire point of the mode.
	const bool placeholders = use_placeholders(caps_, depth_);
	QByteArray uploads;
	// What the two kitty tiers referenced this frame, in the order they
	// referenced it, so retire_uploads() can free what they did not.
	QVector<ImageEncodeKey> live_uploads;
	if (placeholders) {
		for (const CellImage &ci : frame.images) {
			const QImage img = ci.pixmap.toImage();
			// The EXTENT is in the key because it is on the wire: the
			// transmission below states `c=<cols>,r=<rows>`, so the same
			// pixmap stretched over a different rectangle is a different
			// picture as far as the terminal is concerned. Guarding on the
			// pixmap alone left a resized sticker referencing a virtual
			// placement still sized to the rectangle it no longer spans.
			const ImageEncodeKey ek =
			    image_key(ci.identity(), QRect(QPoint(0, 0), img.size()),
			              ci.cell_rect.size());
			bool minted = false;
			const quint32 id = wire_id_for(ek, &minted);
			if (minted)
				uploads += encode_kitty_virtual(id, img,
				                                ci.cell_rect.width(),
				                                ci.cell_rect.height());
			live_uploads.append(ek);
			compose_kitty_placeholders(composed, id, ci.cell_rect,
			                           ci.has_clip, ci.clip);
		}
		// Wrapped so tmux forwards the transmission to the terminal
		// underneath. The placeholder CELLS are deliberately NOT wrapped:
		// they are text, and tmux is meant to see them and move them.
		if (!uploads.isEmpty() && inside_tmux()) uploads = tmux_wrap(uploads);
	}

	const bool handles = mode_ == Capabilities::Kitty
	                  || mode_ == Capabilities::KittyAlpha;
	const bool settled = handles
	                  || settle_.update(frame.images, clock_.elapsed());
	const bool pixel_placements = mode_ >= Capabilities::Sixel && settled
	                           && !placeholders;
	// Not when placeholders are carrying the images: a mosaic composed over
	// the placeholder cells would overwrite the very text that displays them.
	if (!pixel_placements && !placeholders) {         // fallback tier: colour
		// The terminal's own background where it answered for it, rather
		// than the dark grey this guessed for its whole life. A light
		// terminal haloed every translucent edge, and the value was
		// always askable -- OSC 11 is in the startup query.
		//
		// Through TerminalGround rather than the ternary that stood here.
		// This site had the only correct spelling of the rule in the tree
		// and the other two had none, which is what a rule written at a
		// call site does: the next site copies it or, as both of the others
		// did, never learns there was one. Asked of capabilities() rather
		// than of caps_ directly, so this reads the same record an
		// application does. section 8.250.
		const TerminalGround ground = TerminalGround::from(capabilities());
		for (const CellImage &ci : frame.images) {   // half-blocks (section 17.3)
			// A picture that is only waiting to settle comes back as itself.
			if (mode_ < Capabilities::Sixel && severity_mark(composed, ci))
				continue;
			compose_halfblocks(composed, ci.pixmap.toImage(), ci.cell_rect,
			                   ground, ci.has_clip, ci.clip);
		}
	}

	// The rows no sixel may reach (sixel_rows.h), in half blocks: composed here,
	// before the text goes out, and left out of the picture below.
	const int cell_h = caps_.cell_px.isValid() && caps_.cell_px.height() > 0
	    ? caps_.cell_px.height() : GridMetrics::ch();
	const QSize sixel_grid(composed.cols(), sixel_rows(composed.rows(), cell_h));
	if (pixel_placements && mode_ == Capabilities::Sixel) {
		const QRect low(0, sixel_grid.height(), composed.cols(),
		                composed.rows() - sixel_grid.height());
		const TerminalGround under = TerminalGround::from(capabilities());
		for (const CellImage &ci : frame.images) {
			const QRect part = low & ci.cell_rect
			                 & (ci.has_clip ? ci.clip : ci.cell_rect);
			if (part.isEmpty()) continue;
			qCDebug(lc_sixel_trace, "picture at cells %d,%d %dx%d reaches the"
			        " terminal's last row, where a sixel scrolls it: %d row(s)"
			        " of it in half blocks", ci.cell_rect.x(), ci.cell_rect.y(),
			        ci.cell_rect.width(), ci.cell_rect.height(), part.height());
			compose_halfblocks(composed, ci.pixmap.toImage(), ci.cell_rect,
			                   under, true, part);
		}
	}

	// The transmission goes out ahead of the frame: the virtual placement has
	// to exist before the cells that reference it are printed.
	//
	// Inside the synchronised bracket when the terminal has it: the frame is
	// a cursor home followed by every cell, and a terminal painting halfway
	// through that shows a torn one. Begun before the uploads so an image and
	// the text referencing it land together.
	QByteArray out;
	// Asked ONCE and held, because the two halves of a bracket must not be
	// able to disagree. They cannot today -- caps_ is written in exactly one
	// place, the constructor -- but backend.h says of the cell size that the
	// terminal "may answer LATER: the reply arrives on stdin like everything
	// else", and the day caps_ learns to take a late reply, a bracket opened
	// under one answer and closed under another leaves 2026 SET. The symptom
	// of that is a terminal that stops repainting, which is the worst failure
	// this file has available and would be nobody's first hypothesis.
	const bool sync = sync_frames();
	if (sync) out += "\033[?2026h";
	out += uploads;
	Sgr cur;
	const auto emit_run = [&](int y, int from, int to) {
		for (int x = from; x < to; ++x) {
			const Cell &c = composed.at(x, y);
			if (c.width == 0) continue;              // continuation of wide cell
			emit_sgr(out, c, cur, depth_);
			// THE ONE WIRE EXIT FOR A GLYPH, and the only guard that can
			// cover CellBuffer::at(): it hands out a mutable reference, so
			// its writes are not a set anybody can enumerate, and the entry
			// guards cannot see them. An application composing cells itself
			// is a shape application.h supports, and a filename or a remote
			// string written straight into a cell carried an ESC to the
			// terminal -- measured as `1b` emitted between a cursor home and
			// the rest of the row. 8.578.
			// has_control() FIRST, because safe_glyph() returns by value
			// and that is a refcount pair per cell for every glyph that
			// needs no correction -- which is nearly all of them. 8.583.
			// PRINTABLE ASCII WITHOUT BUILDING A QByteArray, which is
			// nearly every cell of nearly every frame. toUtf8() allocates
			// one per cell -- 12000 allocations for a 200x60 frame -- and
			// a single code unit in 0x20..0x7e is its own UTF-8 byte, so
			// there is nothing to convert. Measured on 12000 cells, best
			// of 40 over three runs: 1.216, 1.281 and 1.221 ms for the
			// toUtf8() loop against 0.214, 0.225 and 0.213 for this one.
			//
			// The range is the test, and it does double duty: a code unit
			// at or above 0x20 and below 0x7f cannot be a control --
			// is_control() answers true only below 0x20, at 0x7f, in
			// 0x80..0x9f, or for the line and paragraph separators -- so
			// this arm skips the has_control() scan as well, and the
			// guard below is reached only by what might need it. 8.587.
			const char16_t u =
			    c.ch.size() == 1 ? c.ch.at(0).unicode() : 0;
			if (u >= 0x20 && u < 0x7f)
				out += char(u);
			else if (has_control(c.ch))
				out += safe_glyph(c.ch).toUtf8();
			else if (plain_dots_ && u >= 0x2800 && u <= 0x28ff)
				out += plain_dot(u);
			else if (const char *plain = plain_dots_ ? plain_mark(u) : nullptr)
				out += plain;
			else
				out += c.ch.toUtf8();
			// REP (CSI n b, ECMA-48) for a run of cells identical to this
			// one -- the same character, colours and attributes -- where the
			// terminal said it has it (TermCaps::rep): a rule of box
			// drawing, a bar, a filled row. One character only, since REP
			// repeats the last one printed and a cluster's last one is its
			// combining mark; and only where it is shorter than the run.
			if (!caps_.rep || c.width != 1) continue;
			int k = x + 1;
			while (k < to && composed.at(k, y) == c) ++k;
			const int reps = k - x - 1;
			if (reps < 2) continue;
			const int glyph = int(c.ch.toUtf8().size());
			const QByteArray rep = "\033[" + QByteArray::number(reps) + 'b';
			if (qint64(reps) * glyph <= rep.size()
			    || c.ch.toUcs4().size() != 1 || has_control(c.ch))
				continue;
			out += rep;
			x = k - 1;
		}
	};
	// Where a row's last cells are plain blanks -- a space, narrow, no
	// attribute, the terminal's own background -- they go out as one EL
	// (ESC [ K) after a reset rather than as spaces: an erase to the end of
	// the line paints the background the reset restores, which is what
	// those cells are. EL is VT100, so every terminal qtty runs on has it;
	// not for fewer than four cells, the sequence being three bytes.
	const auto blank_from = [&](int y, int from, int to) {
		if (to != composed.cols()) return to;
		int x = to;
		while (x > from) {
			const Cell &c = composed.at(x - 1, y);
			if (c.width != 1 || c.ch != QLatin1String(" ")
			    || c.attrs != Attrs() || c.bg != kAfterReset.bg)
				break;
			--x;
		}
		return to - x >= 4 ? x : to;
	};
	const auto emit_row = [&](int y, int from, int to) {
		const int tail = blank_from(y, from, to);
		emit_run(y, from, tail);
		if (tail < to) {
			reset_sgr(out, cur);
			out += "\033[K";
		}
	};
	// Against what the terminal already shows, where that is known: then
	// the cells that differ from it are the whole of what has to go out,
	// and the damage region -- which marks every cell under a picture that
	// changed, though on kitty those are the same blanks each time -- is
	// not needed. An empty `write` is then a frame with no text to send,
	// not "everything" as an empty damage region is.
	const bool positional_pixels = pixel_placements && !handles;
	const bool trust_shown = shown_ && !positional_pixels
	                      && shown_handovers_ == handovers_
	                      && shown_->cols() == composed.cols()
	                      && shown_->rows() == composed.rows();
	const QRegion write = trust_shown ? composed.diff(*shown_) : damage;
	if (!trust_shown)
		qCDebug(lc_terminal_trace,
		        "frame of %dx%d written by its damage, not against the screen:"
		        " %s", composed.cols(), composed.rows(),
		        !shown_ ? "nothing known of the screen (first frame, redraw, or"
		                  " after pixels)"
		        : positional_pixels ? "a sixel or iTerm2 frame"
		        : shown_handovers_ != handovers_ ? "the terminal was handed over"
		        : "its size changed");
	if (!trust_shown && damage.isEmpty()) {
		out += "\033[H";
		for (int y = 0; y < composed.rows(); ++y) {
			emit_row(y, 0, composed.cols());
			if (y < composed.rows() - 1) {
				reset_sgr(out, cur);
				out += "\r\n";
			}
		}
	} else {
		// One addressed run per damaged row, each ending with an explicit
		// ESC[0m -- which is what makes it safe to carry the cache across the
		// cursor jump to the next row.
		//
		// It used to be reset BEFORE each run as well, guarding against
		// carrying an SGR state over a jump and colouring a cell by whatever
		// happened to precede it somewhere else on the screen. That hazard is
		// real and this is not the shape of it: the state being carried is
		// not "whatever the last run left", it is the one the reset on the
		// line above guarantees. Only the FIRST run of a frame starts from an
		// unknown state, and `cur` is unprimed there because present() made
		// it so.
		//
		// Row by row, and runs on one row closer than kGap cells apart are
		// written as one: a cursor address costs six to nine bytes, so
		// rewriting a short gap of unchanged cells is cheaper than jumping it.
		const int kGap = 4;
		struct Run { int y, from, to; };
		QVector<Run> runs;
		for (const QRect &r : write) {
			const int y0 = qMax(0, r.top());
			const int y1 = qMin(composed.rows() - 1, r.bottom());
			const int to = qMin(composed.cols(), r.right() + 1);
			for (int y = y0; y <= y1; ++y) {
				// Back up to the start of a wide cluster the rect cuts in
				// half. Its continuation cell carries no glyph, so a run
				// beginning there would write nothing and leave the stale
				// character on screen -- the one way a smaller write can be
				// WRONG rather than merely partial.
				int from = qMax(0, r.left());
				while (from > 0 && composed.at(from, y).width == 0) --from;
				if (from >= to) continue;
				runs.append({y, from, to});
			}
		}
		std::sort(runs.begin(), runs.end(), [](const Run &a, const Run &b) {
			return a.y != b.y ? a.y < b.y : a.from < b.from;
		});
		QVector<Run> merged;
		for (const Run &r : runs) {
			if (!merged.isEmpty() && merged.last().y == r.y
			    && r.from <= merged.last().to + kGap) {
				merged.last().to = qMax(merged.last().to, r.to);
				continue;
			}
			merged.append(r);
		}
		for (const Run &r : merged) {
			out += "\033[" + QByteArray::number(r.y + 1) + ";"
			     + QByteArray::number(r.from + 1) + "H";
			emit_row(r.y, r.from, r.to);
			reset_sgr(out, cur);
		}
	}
	// And after the last row, which had no terminator to carry one. Measured
	// on a frame whose last CELL was coloured: the bytes ended
	// "...[91m[44m[1mzzzz" and the terminal kept bright red on blue, bold,
	// for whatever was written next. Every other row was already left in a
	// defined state and only the last was not, which makes this an
	// inconsistency rather than a decision.
	//
	// Four bytes a frame for the guarantee that a frame ends where it
	// started. The next frame does re-emit from its first cell -- `cur` is
	// fresh per present() -- so the cost of NOT doing it falls on anything
	// written BETWEEN frames: a deferred diagnostic, an application's own
	// stray output, an image sequence emitted after the cell loop.
	reset_sgr(out, cur);
	// section 6 contrast rule, applied after mapping -- the only point at which
	// the emitted pairing is known. Reporting only, and never fatal; theme.cpp
	// says why. The cost is one memoised lookup per glyph-bearing cell.
	//
	// Deliberately on `frame` and not on `composed`: a half-block mosaic cell's
	// foreground and background are two adjacent pixels of an image, and a
	// legibility rule has nothing to say about those. Checking the composed
	// frame would report every image as hundreds of violations and drown the
	// theme faults this exists to find.
	//
	// GUARDED BY THE CONDITION ITS OUTPUT ALREADY CARRIES, which it was not.
	// The only effect of this call is the per-cell qWarning() in theme.cpp,
	// and that sits inside `#ifndef QT_NO_DEBUG` -- which qmake's release
	// config defines, so it is compiled out of the library AND the suite,
	// both Qt arms, every build this project makes. The return value is
	// discarded here. So the walk ran over every glyph-bearing cell of every
	// frame, quantising two colours and comparing luminance, to produce a
	// number nobody read and a warning that did not exist.
	//
	// Measured on a 200x60 frame of ordinary text, best of 30 over three
	// runs: 0.340, 0.353 and 0.396 ms -- more than the whole glyph
	// sanitising guard costs after 8.583, and about 2 per cent of a 16 ms
	// frame budget, for nothing at all.
	//
	// WHETHER A RELEASE BUILD SHOULD REPORT contrast violations is a
	// different question and is not settled here: GridGuard warns an
	// application about geometry in release, and theme.cpp's own comment
	// reads as though this reports too, so the debug-only gate may be the
	// anomaly rather than the intent. That is a change to what every shipped
	// application prints, which makes it the holder's -- section 0b. Until
	// then the cost matches the effect, and removing this one line is what
	// restores release reporting if the answer is yes.
#ifndef QT_NO_DEBUG
	contrast_violations(frame, depth_);
#endif
	if (pixel_placements) {                           // real pixels (section 5.7)
		// Every tier crops to the viewport first (section 16.3). A sticker
		// scrolled half out of view has a cell_rect running past the grid, and
		// placing it whole drew outside the terminal -- or, scrolled off the
		// top, at a negative row.
		const QSize grid(composed.cols(), composed.rows());
		// What this frame asked for, so that what it did not ask for can be
		// dropped at the bottom of the block.
		QSet<ImageEncodeKey> live_images;
		if (mode_ == Capabilities::Kitty || mode_ == Capabilities::KittyAlpha) {
			// Only when there is something to clear or something to put in
			// its place. This was unconditional, and the condition it sits
			// in -- pixel_placements -- never consults frame.images: it is
			// `mode_ >= Sixel && settled && !placeholders`, all properties of
			// the TERMINAL. So every frame of a text-only program on a kitty
			// terminal opened with eighteen bytes telling it to drop
			// placements that program had never made.
			//
			// The previous frame is why this is a flag rather than a test on
			// this frame alone: a picture that goes AWAY leaves nothing in
			// the cells to diff against, so the frame that stops carrying it
			// is exactly the frame that has to say so. Dropping the delete
			// whenever frame.images is empty would leave the last picture on
			// the screen for the rest of the run.
			if (!frame.images.isEmpty() || kitty_placed_) {
				out += kitty_delete_all();
				for (SentOverlay &o : sent_overlays_) o.placed = false;
			}
			kitty_placed_ = !frame.images.isEmpty();
			// The identities this frame shows, so a slot is taken over only
			// from a picture that has gone, never from one shown twice.
			QSet<ImageEncodeKey> showing;
			if (caps_.kitty_frames)
				for (const CellImage &ci : frame.images)
					showing.insert(image_key(ci.identity(),
					                         QRect(QPoint(0, 0), ci.pixmap.size()),
					                         QSize(), ci.drawn_px()));
			QVector<KittySlot> placed;
			// Paced by the answers: while kMaxAwaiting pictures are
			// unanswered, new ones are held back this frame -- once the
			// terminal has answered one, so a terminal that answers the
			// query and never a picture is never held up waiting for it.
			const bool pace = pacing();
			if (pace) expire_awaiting();
			const bool hold = pace && answered_any_
			               && awaiting_count_ >= kMaxAwaiting;
			pictures_owed_ = false;
			for (const CellImage &ci : frame.images) {
				const QImage img = ci.pixmap.toImage();
				const CroppedPlacement cp =
				    crop_placement(ci.cell_rect, img.size(), grid,
				                   ci.has_clip, ci.clip);
				if (cp.cells.isEmpty()) continue;     // wholly off screen
				out += moveTo(cp.cells.topLeft());
				// No extent: what goes up here is the whole image, placed
				// afterwards by a separate command, so the cell rectangle is
				// not on the wire in the transmission and putting it in the
				// key would re-upload a picture that had only moved. The
				// terminal's cell IS in it -- for_terminal() scales by it --
				// which is what makes a stale entry unreachable after a
				// font-size change rather than deleted by somebody
				// remembering to.
				const ImageEncodeKey ek =
				    image_key(ci.identity(), QRect(QPoint(0, 0), img.size()),
				              QSize(), ci.drawn_px());
				// The upload is always the WHOLE image, and the crop is
				// applied at placement time through kitty's source rectangle.
				// Uploading the cropped pixels instead would file them under
				// the full image's cache key, and the next unclipped sighting
				// would show the crop.
				const bool whole = cp.source == QRect(QPoint(0, 0), img.size());
				// In the terminal's pixels, both of them. What is stored is
				// what the source rectangle indexes, so they convert together
				// or the crop selects the wrong part.
				const QRect src = whole ? QRect()
				    : source_in(cp.source, img.size(),
				                kitty_size(img.size(), ci.drawn_px()));
				// The cells it is drawn over, on the wire only where the
				// terminal would not land on them by itself: kitty and
				// BeerSSH draw a picture at its own pixel size, and one whose
				// pixels are not a whole number of the terminal's cells --
				// a 100x76 sticker on a 7x14 cell -- runs into the row below
				// the ones qtty laid it out in, over the widget there, clip
				// or no clip. Where the cell is unknown the picture stays at
				// its own size, as it always has -- unless it goes up smaller
				// than it is to be shown, where the extent is what enlarges
				// it and has to be said whatever is known.
				const QSize shown_px = whole
				    ? kitty_size(img.size(), ci.drawn_px())
				    : src.size();
				const bool enlarged =
				    kitty_size(img.size(), ci.drawn_px())
				    != size_for_terminal(img.size(), ci.drawn_px());
				const QSize span = enlarged ? cp.cells.size() :
				    caps_.cell_px.isValid()
				    && shown_px != QSize(cp.cells.width() * caps_.cell_px.width(),
				                         cp.cells.height() * caps_.cell_px.height())
				    ? cp.cells.size() : QSize();
				if (span.isValid())
					qCDebug(lc_kitty_trace,
					        "picture of %dx%d px stretched over %dx%d cells"
					        " of %dx%d px (0x0: the terminal has not said)",
					        shown_px.width(), shown_px.height(),
					        span.width(), span.height(),
					        qMax(0, caps_.cell_px.width()),
					        qMax(0, caps_.cell_px.height()));
				// Held: a picture the terminal does not hold yet waits for
				// an answer. The one the last frame showed at these cells
				// stays, placed again; a picture with no predecessor there
				// is simply not shown yet.
				if (hold && !wire_id_.contains(ek)) {
					for (KittySlot &s : kitty_slots_) {
						if (s.id == 0 || s.cells != ci.cell_rect
						    || wire_id_.value(s.key) != s.id)
							continue;
						live_uploads.append(s.key);
						out += kitty_place(s.id, ci.z, src, span);
						placed.append(s);
						s.id = 0;
						break;
					}
					pictures_owed_ = true;
					qCDebug(lc_kitty_trace,
					        "picture at cells %d,%d %dx%d held back: %d sent"
					        " and unanswered",
					        ci.cell_rect.x(), ci.cell_rect.y(),
					        ci.cell_rect.width(), ci.cell_rect.height(),
					        awaiting_count_);
					continue;
				}
				// A frame edit in place of an upload, where the terminal
				// takes them and this picture replaces one that has gone
				// from the same cells at the same stored size: a video
				// frame, an emulator's screen, a plot redrawn. The id moves
				// to the new identity, and what goes out is the rectangle
				// in which the two differ -- nothing at all when they do
				// not. BeerSSH measured the raster example sending its
				// whole 900x558 picture, 12.5 KB compressed, for every
				// frame that moved.
				QImage sent;
				QByteArray edit_bytes;
				bool edited = false;
				if (caps_.kitty_frames && !wire_id_.contains(ek)) {
					sent = for_kitty(img, ci.drawn_px())
					           .convertToFormat(QImage::Format_RGBA8888);
					for (KittySlot &s : kitty_slots_) {
						if (s.id == 0 || s.cells != ci.cell_rect
						    || showing.contains(s.key)
						    || s.stored.size() != sent.size()
						    || wire_id_.value(s.key) != s.id)
							continue;
						wire_id_.remove(s.key);
						wire_id_.insert(ek, s.id);
						const int at = upload_order_.indexOf(s.key);
						if (at >= 0) upload_order_[at] = ek;
						const QRect changed = changed_rect(s.stored, sent);
						if (!changed.isEmpty()) {
							const QImage part = sent.copy(changed);
							edit_bytes = encode_kitty_frame_edit(
							    s.id, part, changed.topLeft(),
							    caps_.kitty_zlib, pace,
							    share_picture(s.id, part, pace));
						}
						qCDebug(lc_kitty_trace,
						        "picture %u edited in place: %d,%d %dx%d of"
						        " %dx%d changed", s.id, changed.x(),
						        changed.y(), changed.width(),
						        changed.height(), sent.width(),
						        sent.height());
						s.id = 0;              // taken; not twice
						edited = true;
						break;
					}
				}
				bool minted = false;
				const quint32 id = wire_id_for(ek, &minted);
				live_uploads.append(ek);
				if (caps_.kitty_frames) {
					// The same picture as last time is kept as it was made
					// then: scaling a page of thumbnails at every frame cost
					// more than drawing it.
					if (sent.isNull())
						for (const KittySlot &s : std::as_const(kitty_slots_))
							if (s.key == ek && !s.stored.isNull()) {
								sent = s.stored;
								break;
							}
					if (sent.isNull())
						sent = for_kitty(img, ci.drawn_px())
						           .convertToFormat(QImage::Format_RGBA8888);
					placed.append({ci.cell_rect, ek, id, sent});
				} else if (pace) {
					// Kept without pixels: a held frame needs only the id.
					placed.append({ci.cell_rect, ek, id, QImage()});
				}
				// The placement's own z reaches the terminal, so kitty
				// stacks these rather than this tier depending on the order
				// the bytes happen to go out in. graphics.cpp emits `,z=`
				// only when z is non-zero, so an ordinary placement is the
				// same ~30 bytes it was before this.
				//
				// encode_kitty_image() takes the z as well, and that is not
				// belt and braces. It sends `a=T`, which is transmit AND
				// display -- so on the first sighting of an image that is
				// wholly on screen it is the only command emitted, and no
				// kitty_place() follows it to carry the z. Passing z to the
				// two place calls alone would have left the commonest case
				// of all, a fresh unclipped picture, stacked at 0 while
				// every re-place of it afterwards carried the right value:
				// a placement that changes depth the second time it is
				// drawn, which is worse than one that never had a z.
				//
				// A clipped picture is stored without being shown, a=t:
				// neither command names a placement, so the cropped one
				// after it does not replace what a=T shows but joins it,
				// and kitty drew the whole picture over its neighbours
				// until the next frame deleted both (8.822).
				if (edited) {
					out += edit_bytes;
					if (pace && !edit_bytes.isEmpty()) note_awaiting(id);
					out += kitty_place(id, ci.z, src, span);
				} else if (minted) {
					if (sent.isNull())
						sent = for_kitty(img, ci.drawn_px())
						           .convertToFormat(QImage::Format_RGBA8888);
					out += encode_kitty_image(
					    id, sent,
					    ci.z, caps_.kitty_zlib, pace, whole ? span : QSize(),
					    whole, share_picture(id, sent, pace));
					if (pace) note_awaiting(id);
					if (!whole) out += kitty_place(id, ci.z, src, span);
				} else {
					out += kitty_place(id, ci.z, src, span);
				}
			}
			kitty_slots_ = std::move(placed);
		} else if (mode_ == Capabilities::Sixel) {
			for (const CellImage &ci : frame.images) {
				const QImage img = ci.pixmap.toImage();
				const CroppedPlacement cp =
				    crop_placement(ci.cell_rect, img.size(), sixel_grid,
				                   ci.has_clip, ci.clip);
				if (cp.cells.isEmpty()) continue;
				out += moveTo(cp.cells.topLeft());
				// No source-rectangle mechanism here, so the image itself is
				// cropped -- which is why the crop is IN the key. This was
				// safe to ignore while nothing cached, and the comment that
				// stood here said exactly that; it is the stored copy the key
				// exists to keep unpoisoned now that something does.
				const ImageEncodeKey ek =
				    image_key(ci.identity(), cp.source, cp.cells.size(),
				              ci.drawn_px());
				auto sx = image_bytes_.find(ek);
				if (sx == image_bytes_.end()) {
					QImage six = for_terminal(
					    img.copy(cp.source),
					    drawn_part(cp.source, img.size(), ci.drawn_px()));
					// Exactly the cells it was laid out in, where the
					// terminal's cell is known: sixel draws a picture at its
					// own pixel size and has no extent to stretch it by, so
					// one that is not whole cells -- a 100x76 sticker on a
					// 7x14 cell -- runs over the row below (8.819).
					const QSize fit(cp.cells.width() * caps_.cell_px.width(),
					                cp.cells.height() * caps_.cell_px.height());
					if (caps_.cell_px.isValid() && !fit.isEmpty()
					    && six.size() != fit) {
						qCDebug(lc_sixel_trace,
						        "sixel picture of %dx%d px scaled to its %dx%d"
						        " cells, %dx%d px", six.width(), six.height(),
						        cp.cells.width(), cp.cells.height(),
						        fit.width(), fit.height());
						six = six.scaled(fit, Qt::IgnoreAspectRatio,
						                 Qt::SmoothTransformation);
					}
					sx = image_bytes_.insert(ek, encode_sixel(six));
				}
				live_images.insert(ek);
				out += *sx;
			}
		} else if (mode_ == Capabilities::ITerm2) {
			for (const CellImage &ci : frame.images) {
				const QImage img = ci.pixmap.toImage();
				const CroppedPlacement cp =
				    crop_placement(ci.cell_rect, img.size(), grid,
				                   ci.has_clip, ci.clip);
				if (cp.cells.isEmpty()) continue;
				out += moveTo(cp.cells.topLeft());
				// Cropped image and cropped cell size together: OSC 1337 sizes
				// the image in cells, so cropping one without the other would
				// squeeze the whole picture into the visible rows instead of
				// hiding the part that is off screen.
				//
				// Both are in the cache key for that reason: the cell extent
				// is on this tier's wire, where sixel states only pixels.
				const ImageEncodeKey ek =
				    image_key(ci.identity(), cp.source, cp.cells.size(),
				              ci.drawn_px());
				auto it2 = image_bytes_.find(ek);
				if (it2 == image_bytes_.end())
					it2 = image_bytes_.insert(
					    ek, encode_iterm2(img.copy(cp.source),
					                      cp.cells.width(),
					                      cp.cells.height()));
				live_images.insert(ek);
				out += *it2;
			}
		}
		// Bounded by the screen rather than by the run. An entry is the
		// whole encoded picture -- tens of kilobytes for a photograph --
		// so one per picture the program has EVER shown is a slow leak,
		// and what this frame did not draw goes. A picture that comes back
		// pays one encode, which is what it paid on every frame before
		// this cache existed.
		//
		// Inside the pixel branch deliberately. A frame that degraded to
		// the half-block mosaic while a placement was scrolling drew no
		// pixels and asked for no bytes, so pruning there would throw the
		// screen away for the length of a scroll and re-encode all of it
		// on the frame that settles -- which is the frame the settle
		// policy exists to make cheap.
		for (auto it = image_bytes_.begin(); it != image_bytes_.end(); ) {
			if (live_images.contains(it.key())) ++it;
			else it = image_bytes_.erase(it);
		}
	}
	if (placeholders || (pixel_placements && handles))
		retire_uploads(live_uploads, out);
	// Closed after the images, not after the text: on a tier that paints
	// pixels the picture is part of the frame, and ending the bracket before
	// it would leave exactly the tear this exists to prevent -- the text
	// updated and the image arriving separately.
	if (sync && audio_at_stream_) {
		out += "\033_media;a=at,s=" + QByteArray::number(audio_at_stream_)
		     + ",t=" + QByteArray::number(audio_at_sample_) + "\033\\";
		audio_at_stream_ = 0;
	}
	if (sync) out += "\033[?2026l";
	ask_if_there(out);
	write_out(out);
	// Remembered only where nothing but the cells can change them. A sixel
	// or iTerm2 picture is painted INTO the cells, so after one the next
	// frame cannot tell from the cells which of them still hold pixels. Nor
	// can it where only part of the screen was written, not knowing the rest:
	// the row under a frame sent as one sixel (sixel_rows.h).
	const bool in_part = mode_ == Capabilities::Sixel && !trust_shown
	    && !damage.isEmpty()
	    && damage != QRegion(0, 0, frame.cols(), frame.rows());
	if (positional_pixels || in_part) {
		shown_.reset();
	} else {
		shown_ = std::move(composed);
		shown_handovers_ = handovers_;
	}
}

// What the settle policy still owes the screen, for a scheduler that would
// otherwise have no way to know. The frame that brings the real pixels back
// changes no cell, so a frame diff calls it empty and drops it -- and the
// mosaic stays on the screen for as long as nothing else repaints.
//
// THE GUARDS ARE present()'s, in the same order and spelled the same way,
// because two opinions about which tier pays for movement is how one of them
// goes stale. Kitty has handles and never degrades; placeholders replace the
// placement mechanism entirely, so the settle has nothing to say about
// either -- and answering for them would ask for a frame nobody needs, every
// hundred milliseconds, for the life of the program.
int AnsiBackend::deferred_ms() const {
	const bool handles = mode_ == Capabilities::Kitty
	                  || mode_ == Capabilities::KittyAlpha;
	if (handles) return pictures_owed_ ? 1 : 0;
	if (mode_ < Capabilities::Sixel) return 0;
	if (use_placeholders(caps_, depth_)) return 0;
	return settle_.pending_ms(clock_.elapsed());
}

// ---- notifications (project.md 8.823) --------------------------------------

// OSC 99 where the terminal answered for it. The other two have no query, so
// they are sent only to a terminal that names itself as one that shows them:
// a program told "sent" by a terminal that drops it has told nobody. Not
// inside tmux, whose panes' $TERM_PROGRAM is tmux's and which drops both.
AnsiBackend::NotifyBy AnsiBackend::notify_by() const {
	if (!tty_out_) return NotifyBy::Nothing;
	if (caps_.notify) return NotifyBy::Osc99;
	if (inside_tmux()) return NotifyBy::Nothing;
	const QByteArray program = qgetenv("TERM_PROGRAM"), term = qgetenv("TERM");
	if (program == "iTerm.app") return NotifyBy::Osc9;
	if (program == "WezTerm" || program == "ghostty" || term == "xterm-ghostty"
	    || term == "foot" || term.startsWith("foot-"))
		return NotifyBy::Osc777;
	return NotifyBy::Nothing;
}

bool AnsiBackend::notifications_available() const {
	return notify_by() != NotifyBy::Nothing;
}

// At most `most` bytes of UTF-8, cut between characters.
static QByteArray utf8_at_most(const QString &text, int most) {
	QByteArray out = text.toUtf8();
	if (out.size() <= most) return out;
	int end = most;
	while (end > 0 && (uchar(out[end]) & 0xc0) == 0x80) --end;
	out.truncate(end);
	return out;
}

bool AnsiBackend::notify(const Notification &n) {
	constexpr int kMost = 2048;                // what one OSC 99 payload carries
	const NotifyBy by = notify_by();
	QByteArray title = utf8_at_most(one_line(n.title), kMost);
	// In base64 a body keeps its lines; the older two have one line for it.
	QByteArray body = utf8_at_most(by == NotifyBy::Osc99 ? plain_lines(n.body)
	                                                     : one_line(n.body), kMost);
	if (by == NotifyBy::Nothing || !active_ || (title.isEmpty() && body.isEmpty())) {
		qCInfo(lc_notify, "a notification of %d byte(s) was not sent: %s",
		       int(title.size() + body.size()),
		       by == NotifyBy::Nothing ? "the terminal is not known to show any"
		       : !active_ ? "the terminal is with another program"
		                  : "it has no text");
		return false;
	}
	if (title.isEmpty()) title.swap(body);

	QByteArray out;
	if (by == NotifyBy::Osc99) {
		// The process in the id, or two programs in one terminal replace
		// each other's.
		const QByteArray name = n.replaces.toUtf8();
		const QByteArray id = "qtty-"
		    + QByteArray::number(QCoreApplication::applicationPid()) + "-"
		    + (name.isEmpty()
		           ? QByteArray::number(++notify_serial_)
		           : "n" + QByteArray::number(
		                 quint64(content_hash(reinterpret_cast<const uchar *>(
		                     name.constData()), size_t(name.size()))), 16));
		for (int i = notify_clicks_.size() - 1; i >= 0; --i)
			if (notify_clicks_[i].first == id) notify_clicks_.remove(i);
		const bool report = n.clicked && caps_.notify_report;
		if (report) {
			notify_clicks_.append({id, n.clicked});
			if (notify_clicks_.size() > kMaxClicks) notify_clicks_.removeFirst();
		}
		// In base64, so the text may hold anything; a=focus alone is the
		// protocol's default.
		out = "\033]99;i=" + id + ":e=1:d=" + (body.isEmpty() ? "1" : "0")
		    + (report ? ":a=focus,report" : "");
		const QString program = QCoreApplication::applicationName();
		if (!program.isEmpty())
			out += ":f=" + utf8_at_most(program, 256).toBase64();
		if (n.timeout_ms >= 0) out += ":w=" + QByteArray::number(n.timeout_ms);
		out += ";" + title.toBase64() + "\033\\";
		if (!body.isEmpty())
			out += "\033]99;i=" + id + ":e=1:d=1:p=body;" + body.toBase64()
			     + "\033\\";
		if (inside_tmux()) out = tmux_wrap(out);
	} else if (by == NotifyBy::Osc777) {
		// Fields end at a semicolon and nothing escapes one.
		title.replace(';', ',');
		out = "\033]777;notify;" + title + ";" + body + "\033\\";
	} else {
		// One text. OSC 9;4 is a progress bar, so no semicolon here either.
		if (!body.isEmpty()) title += ": " + body;
		title.replace(';', ',');
		out = "\033]9;" + title + "\033\\";
	}
	qCDebug(lc_notify, "a notification went to the terminal by %s: %d byte(s)"
	        " of title, %d of body",
	        by == NotifyBy::Osc99 ? "OSC 99"
	        : by == NotifyBy::Osc777 ? "OSC 777" : "OSC 9",
	        int(title.size()), int(body.size()));
	write_out(out);
	return true;
}

// ESC ] 99 ; i=<id> ; ST, the terminal saying a notification was activated.
// The query's own answer carries p=? and is the capability parser's.
bool AnsiBackend::take_notification_report(const QByteArray &osc) {
	if (!osc.startsWith("\033]99;")) return false;
	const int semi = osc.indexOf(';', 5);
	if (semi < 0) return true;
	QByteArray id, part;
	for (const QByteArray &item : osc.mid(5, semi - 5).split(':')) {
		if (item.startsWith("i=")) id = item.mid(2);
		if (item.startsWith("p=")) part = item.mid(2);
	}
	if (part == "?") return false;
	for (int i = 0; i < notify_clicks_.size(); ++i) {
		if (notify_clicks_[i].first != id) continue;
		const std::function<void()> clicked = notify_clicks_[i].second;
		notify_clicks_.remove(i);
		if (!part.isEmpty()) return true;      // closed, not activated
		qCDebug(lc_notify, "the notification %s was activated", id.constData());
		// From the event loop: the program may open a dialog, and this is
		// the middle of decoding its input.
		QMetaObject::invokeMethod(this, clicked, Qt::QueuedConnection);
		return true;
	}
	qCDebug(lc_notify, "a report on the notification %s, which nobody waits on",
	        id.left(80).constData());
	return true;
}

// ---- sound (project.md 8.816) ----------------------------------------------

bool AnsiBackend::audio_available() const {
	// Not through tmux: an APC needs wrapping to get past it, and the
	// answer -- which is what says anything plays -- did not come through.
	return tty_out_ && caps_.media_pcm == "s16le" && !inside_tmux();
}

int AnsiBackend::audio_open(int rate, int channels) {
	if (!audio_available()) return 0;
	if (rate < caps_.media_rate_lo || rate > caps_.media_rate_hi
	    || channels < caps_.media_ch_lo || channels > caps_.media_ch_hi) {
		qCInfo(lc_audio,
		       "a stream at %d Hz with %d channel(s) was refused: the terminal"
		       " takes %d to %d Hz and %d to %d channel(s)",
		       rate, channels, caps_.media_rate_lo, caps_.media_rate_hi,
		       caps_.media_ch_lo, caps_.media_ch_hi);
		return 0;
	}
	int stream = 0;
	for (int s = 1; s <= 255 && !stream; ++s)
		if (!audio_.contains(s)) stream = s;
	if (!stream) {
		qCWarning(lc_audio, "a stream was refused: all 255 are open");
		return 0;
	}
	AudioStream st;
	st.rate = rate;
	st.channels = channels;
	audio_.insert(stream, st);
	const QByteArray params = "rate=" + QByteArray::number(rate) + ",ch="
	                        + QByteArray::number(channels) + ",fmt=s16le";
	if (audio_connect()) {
		audio_send(1, stream, 0, params);
	} else {
		write_out("\033_media;a=open,s=" + QByteArray::number(stream) + ","
		          + params + "\033\\");
	}
	qCDebug(lc_audio, "stream %d opened at %d Hz, %d channel(s), %s", stream,
	        rate, channels,
	        audio_fd_ >= 0 ? "over the terminal's forwarded socket"
	                       : "in the terminal stream");
	return stream;
}

qint64 AnsiBackend::audio_write(int stream, const QByteArray &pcm) {
	const auto it = audio_.find(stream);
	if (it == audio_.end() || !audio_available()) return 0;
	// The media socket is no part of the terminal, and plays on.
	if (audio_fd_ < 0 && lent()) {
		qCDebug(lc_audio_trace, "stream %d: nothing taken of %lld byte(s), the"
		        " terminal being with another program", stream,
		        (long long)pcm.size());
		return 0;
	}
	AudioStream &st = *it;
	const int frame = 2 * st.channels;
	const qint64 now = clock_.elapsed();
	// Where the ear is: the anchor plus the time since, never past what was
	// sent -- a stream that ran dry starts again from where it stopped, so
	// its clock is put back to now.
	qint64 heard = st.anchor_ms < 0 ? st.sent
	    : st.anchor_frames + (now - st.anchor_ms) * st.rate / 1000;
	if (heard >= st.sent) {
		st.anchor_ms = now;
		st.anchor_frames = st.sent;
		heard = st.sent;
	}
	const qint64 room = heard + qint64(st.rate) * kAudioAheadMs / 1000 - st.sent;
	qint64 frames = qMin<qint64>(pcm.size() / frame, qMax<qint64>(0, room));
	if (audio_fd_ >= 0) {
		audio_flush();
		// The kernel has not taken the last write: nothing more until it
		// has, so what is queued here stays bounded by one write.
		if (!audio_pending_.isEmpty()) frames = 0;
	}
	if (frames <= 0) {
		qCDebug(lc_audio_trace,
		        "stream %d: nothing taken of %lld byte(s), %lld frame(s)"
		        " ahead of the ear", stream, (long long)pcm.size(),
		        (long long)(st.sent - heard));
		return 0;
	}
	const QByteArray take = pcm.left(int(frames * frame));
	if (audio_fd_ >= 0) {
		// A frame each 64 KB, far under the 1 MB the socket allows.
		const int piece = 65536 / frame * frame;
		for (int off = 0; off < take.size(); off += piece)
			audio_send(2, stream, st.sent + off / frame, take.mid(off, piece));
	} else {
		// At most 4096 bytes of base64 a piece, which is 3072 of PCM --
		// cut on a frame.
		const int piece = 3072 / frame * frame;
		QByteArray out;
		for (int off = 0; off < take.size(); off += piece)
			out += "\033_media;a=pcm,s=" + QByteArray::number(stream) + ";"
			     + take.mid(off, piece).toBase64() + "\033\\";
		write_out(out);
	}
	st.sent += frames;
	qCDebug(lc_audio_trace, "stream %d: %lld frame(s) sent, %lld ahead",
	        stream, (long long)frames, (long long)(st.sent - heard));
	return take.size();
}

void AnsiBackend::audio_close(int stream) {
	if (!audio_.remove(stream)) return;
	if (audio_fd_ >= 0) audio_send(3, stream, 0, QByteArray());
	else write_out("\033_media;a=close,s=" + QByteArray::number(stream) + "\033\\");
	if (audio_at_stream_ == stream) audio_at_stream_ = 0;
	qCDebug(lc_audio, "stream %d closed", stream);
}

void AnsiBackend::audio_sync_next_frame(int stream, qint64 sample) {
	// Inside a bracket or not at all: a=at holds the frame up to the ?2026l
	// that ends it, and without synchronised output there is no such end.
	if (!audio_.contains(stream) || !sync_frames() || sample < 0) return;
	audio_at_stream_ = stream;
	audio_at_sample_ = sample;
}

bool AnsiBackend::audio_connect() {
	if (audio_fd_ >= 0) return true;
	if (audio_socket_failed_ || caps_.media_port == 0) return false;
	const int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
	sockaddr_in addr{};
	addr.sin_family = AF_INET;
	addr.sin_port = htons(caps_.media_port);
	addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	// Blocking, and once: the port is the SSH server's own listener on
	// this machine, so it accepts at once or refuses at once.
	if (fd < 0 || ::connect(fd, reinterpret_cast<sockaddr *>(&addr),
	                        sizeof addr) != 0) {
		const int err = errno;
		if (fd >= 0) ::close(fd);
		audio_socket_failed_ = true;
		qCInfo(lc_audio,
		       "could not connect to the terminal's media socket at"
		       " 127.0.0.1:%u (%s); sending sound in the terminal stream",
		       unsigned(caps_.media_port), strerror(err));
		return false;
	}
	::fcntl(fd, F_SETFL, ::fcntl(fd, F_GETFL) | O_NONBLOCK);
	audio_fd_ = fd;
	audio_send(0, 0, 0, caps_.media_token);
	qCDebug(lc_audio, "connected to the terminal's media socket at 127.0.0.1:%u",
	        unsigned(caps_.media_port));
	return audio_fd_ >= 0;
}

// The socket's frame: u8 type, u8 stream, u16 0, u32 length, u32 sample
// position, little-endian, then the payload.
void AnsiBackend::audio_send(int type, int stream, qint64 sample,
                             const QByteArray &payload) {
	char head[12] = {};
	head[0] = char(type);
	head[1] = char(stream);
	const quint32 len = quint32(payload.size()), pos = quint32(sample);
	for (int i = 0; i < 4; ++i) {
		head[4 + i] = char((len >> (8 * i)) & 0xff);
		head[8 + i] = char((pos >> (8 * i)) & 0xff);
	}
	audio_pending_.append(head, sizeof head);
	audio_pending_.append(payload);
	audio_flush();
}

void AnsiBackend::audio_flush() {
	while (audio_fd_ >= 0 && !audio_pending_.isEmpty()) {
		const ssize_t n = ::send(audio_fd_, audio_pending_.constData(),
		                         size_t(audio_pending_.size()),
		                         MSG_DONTWAIT | MSG_NOSIGNAL);
		if (n > 0) {
			audio_pending_.remove(0, int(n));
			continue;
		}
		if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return;
		if (n < 0 && errno == EINTR) continue;
		qCWarning(lc_audio,
		          "the terminal's media socket failed (%s); sending sound in"
		          " the terminal stream from now on",
		          n < 0 ? strerror(errno) : "closed");
		audio_fall_back();
		return;
	}
}

// The socket is gone: every open stream is opened again in the terminal
// stream, so what follows is heard. What was queued on the socket is lost.
void AnsiBackend::audio_fall_back() {
	if (audio_fd_ >= 0) ::close(audio_fd_);
	audio_fd_ = -1;
	audio_socket_failed_ = true;
	audio_pending_.clear();
	for (auto it = audio_.constBegin(); it != audio_.constEnd(); ++it)
		write_out("\033_media;a=open,s=" + QByteArray::number(it.key())
		          + ",rate=" + QByteArray::number(it->rate) + ",ch="
		          + QByteArray::number(it->channels) + ",fmt=s16le\033\\");
}

bool AnsiBackend::pacing() const {
	// Only where the terminal is known to answer -- it said OK to the
	// graphics query -- and directly: through tmux a picture's answer has
	// another program in the way.
	return caps_.kitty && !pace_off_ && !inside_tmux();
}

void AnsiBackend::note_awaiting(quint32 id) {
	if (awaiting_count_ == 0) awaiting_since_ = clock_.elapsed();
	++awaiting_[id];
	++awaiting_count_;
}

QByteArray AnsiBackend::share_picture(quint32 id, const QImage &rgba, bool pace) {
	if (!pace || !caps_.kitty_shared || rgba.sizeInBytes() < kShareFrom
	    || shared_.size() >= kMostShared - 1)     // one for another's query
		return QByteArray();
	const QByteArray name = share_bytes(rgba.constBits(), size_t(rgba.sizeInBytes()));
	if (name.isEmpty()) {
		// No room once is likely no room again, and the pixels can go in
		// the stream.
		caps_.kitty_shared = false;
		return name;
	}
	shared_.append({id, name});
	qCDebug(lc_kitty_trace, "picture %u shared as %s: %dx%d px", id,
	        name.constData(), rgba.width(), rgba.height());
	return name;
}

bool AnsiBackend::drop_shared(quint32 id) {
	for (int i = 0; i < shared_.size(); ++i) {
		if (shared_[i].first != id) continue;
		unshare_bytes(shared_[i].second);
		shared_.remove(i);
		return true;
	}
	return false;
}

void AnsiBackend::drop_all_shared() {
	for (const auto &s : std::as_const(shared_)) unshare_bytes(s.second);
	shared_.clear();
}

void AnsiBackend::expire_awaiting() {
	if (awaiting_count_ == 0
	    || clock_.elapsed() - awaiting_since_ < kAnswerWaitMs)
		return;
	if (!answered_any_) {
		qCInfo(lc_kitty,
		       "no answer to %d picture(s) in %d ms although the terminal"
		       " answered the graphics query; sending pictures without"
		       " waiting for answers from now on",
		       awaiting_count_, kAnswerWaitMs);
		pace_off_ = true;
	} else {
		qCDebug(lc_kitty,
		        "%d picture(s) unanswered for %d ms, taken as lost; sending"
		        " again", awaiting_count_, kAnswerWaitMs);
	}
	awaiting_.clear();
	awaiting_count_ = 0;
	drop_all_shared();
}

bool AnsiBackend::take_picture_answer(const QByteArray &apc) {
	if (!apc.startsWith("\033_G")) return false;
	const int semi = apc.indexOf(';');
	if (semi < 0) return false;
	quint32 id = 0;
	bool have_id = false;
	for (const QByteArray &item : apc.mid(3, semi - 3).split(','))
		if (item.startsWith("i="))
			id = item.mid(2).toUInt(&have_id);
	// The query's own ids go to the capability parser; every other id is a
	// picture's, answered or not.
	if (!have_id || (id >= kFirstQueryId && id <= kLastQueryId)) return false;
	if (awaiting_.contains(id)) {
		if (--awaiting_[id] == 0) awaiting_.remove(id);
		--awaiting_count_;
		awaiting_since_ = clock_.elapsed();
	} else {
		qCDebug(lc_kitty_trace,
		        "an answer for picture %u, which was not being waited on"
		        " (taken as lost, or sent before a handover)", id);
	}
	answered_any_ = true;
	const bool was_shared = drop_shared(id);
	int end = apc.indexOf('\033', semi);
	if (end < 0) end = apc.size();
	const QByteArray status = apc.mid(semi + 1, end - semi - 1);
	if (status != "OK") {
		// A session picked up by a terminal elsewhere reads nothing here.
		if (was_shared) {
			qCInfo(lc_kitty, "a picture in shared memory was refused; sending"
			       " pictures in the terminal stream from now on");
			caps_.kitty_shared = false;
		}
		// The terminal does not hold what this backend thinks it does, so
		// every picture goes out whole again on the next frame.
		qCWarning(lc_kitty,
		          "the terminal answered picture %u with \"%s\"; forgetting"
		          " every upload so the next frame sends them whole",
		          id, status.left(120).constData());
		forget_uploads();
		pictures_owed_ = true;
	}
	return true;
}

// Free the terminal's copy of a picture nothing is showing any more.
//
// kitty_delete_all() uses d=a, which drops PLACEMENTS and leaves the image
// data behind -- correct, and the reason an unchanged picture is re-placed
// rather than re-uploaded. But nothing ever freed the data, so a surface
// that animates uploaded one image per distinct frame and the terminal kept
// every one of them, in another process, for the life of the session. Our
// own key set grew with it.
//
// It went unseen because it was unreachable: until the frame loop compared
// placements by content, a picture that changed under unchanged cells was
// never presented at all, so the upload path ran once per surface and the
// leak had nothing to leak.
//
// A cap rather than freeing everything unreferenced this frame. A spinner
// alternating between a handful of pictures would otherwise delete and
// re-encode each of them on every frame, paying a full PNG for one it is
// about to want again -- and animation is exactly the case that reaches
// here at all.
void AnsiBackend::retire_uploads(const QVector<ImageEncodeKey> &live,
                                 QByteArray &out) {
	static const int upload_cap = 16;
	const QSet<ImageEncodeKey> live_set(live.constBegin(), live.constEnd());
	for (const ImageEncodeKey &ek : live) {
		upload_order_.removeAll(ek);             // most recent last
		upload_order_.append(ek);
	}
	for (int i = 0; upload_order_.size() > upload_cap && i < upload_order_.size(); ) {
		const ImageEncodeKey ek = upload_order_.at(i);
		if (live_set.contains(ek)) { ++i; continue; }
		// The id the terminal knows this picture by, taken from the same map
		// the upload minted it in. Deriving it here a second time is how the
		// delete came to name a picture nobody had uploaded: the two sites
		// computed `quint32(key & 0xFFFFFF) + 1` independently, and once the
		// derivation was wrong they were wrong together -- freeing image
		// data a LIVE placement was still drawing from.
		const auto found = wire_id_.constFind(ek);
		if (found != wire_id_.constEnd()) {
			// d=I, not d=i: uppercase frees the image data, which is the
			// whole point. The lowercase form deletes placements and leaves
			// exactly what this exists to release.
			out += "\033_Ga=d,d=I,q=2,i="
			     + QByteArray::number(*found) + ";\033\\";
			free_wire_ids_.append(*found);
			wire_id_.erase(found);
		}
		upload_order_.removeAt(i);
	}
}

// qtty's pixel units into the terminal's. GridMetrics measures the font qtty
// laid the widgets out in; the terminal answers CSI 16t with its own, and on
// kitty here those are 10x19 and 9x18. An image sized in the first lands on
// more cells than qtty thinks in the second, so every placement overlaps its
// neighbour -- measured on a screen capture, which is the only thing that
// could see it.
//
// Scaled at the point of transmission rather than by rasterising differently:
// the frame loop lays out in GridMetrics and every other consumer of that
// image expects those units. Only what goes on the wire has to speak the
// terminal's.
//
// A named method rather than a lambda inside present_pixels, because that is
// how the fix came to reach one of the two functions that transmit an image
// and not the other. present_overlay() went on sending at qtty's size for as
// long as the lambda was out of its reach: measured in one frame on screen,
// the base scaled to 36 px and the overlay over it did not, at 40. The ratio
// is written out rather than a cell count because an overlay is not
// necessarily a whole number of cells; for the crops that are, it is the
// same arithmetic.
// BY THE SIZE IT WAS DRAWN AT, not by its own. The two were taken for one,
// so a picture could only ever be in the grid's pixels: a plot an
// application had rendered at the terminal's resolution, which is what
// Capabilities::cell_px is there for, was scaled by the ratio a second time
// and covered nine tenths of its cells on a 9x18 terminal. Reported by
// bbq-predictor 2026-12-10. Now the first is scaled as before and the second
// goes out as it came.
QSize AnsiBackend::size_for_terminal(const QSize &img, const QSize &drawn) const {
	const QSize px = drawn.isValid() ? drawn : img;
	const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
	if (cw <= 0 || ch <= 0 || !caps_.cell_px.isValid()
	    || caps_.cell_px.width() <= 0 || caps_.cell_px.height() <= 0)
		return px;
	const QSize to(qMax(1, px.width()  * caps_.cell_px.width()  / cw),
	               qMax(1, px.height() * caps_.cell_px.height() / ch));
	// Rendered for this terminal already, give or take the caller's
	// rounding: resampling a whole picture for one pixel would blur what
	// was made to be exact. Not for a picture in the grid's own pixels,
	// where that pixel is one over the neighbouring cell.
	if (px != img && qAbs(to.width() - img.width()) <= 1
	    && qAbs(to.height() - img.height()) <= 1)
		return img;
	return to;
}

QImage AnsiBackend::for_terminal(const QImage &img, const QSize &drawn) const {
	if (img.isNull()) return img;
	const QSize to = size_for_terminal(img.size(), drawn);
	if (to == img.size()) return img;
	return img.scaled(to, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
}

// NEVER ENLARGED BEFORE IT IS SENT. A picture with fewer pixels than it is
// shown in -- a RasterWidget's under set_max_picture_pixels(), a small pixmap
// drawn large -- goes up as it is, and c= and r= have the terminal stretch it
// over its cells. Scaled here first, the cap made every frame dearer instead
// of cheaper: hull measured 693 KB/s of blurred edits under it against 195
// KB/s without (8.822). Each axis by itself, so one drawn narrower and taller
// is still brought down across.
//
// A picture in the grid's own pixels, which says nothing of being drawn at
// another size, is brought to the terminal's cell as before.
QSize AnsiBackend::kitty_size(const QSize &img, const QSize &drawn) const {
	const QSize to = size_for_terminal(img, drawn);
	return drawn.isValid() && drawn != img ? to.boundedTo(img) : to;
}

QImage AnsiBackend::for_kitty(const QImage &img, const QSize &drawn) const {
	if (img.isNull()) return img;
	const QSize to = kitty_size(img.size(), drawn);
	if (to == img.size()) return img;
	return img.scaled(to, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
}

void AnsiBackend::present_pixels(const QImage &frame, const QRegion &damage) {
	if (lent()) return;
	// The screen becomes one picture, so nothing is known about its cells
	// any more: the next present() writes all of them.
	shown_.reset();
	const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
	// A SUPERSET of the damage is always safe -- repainting more than
	// changed is slow, repainting less is wrong -- so the bounding rectangle
	// is taken rather than each rectangle in turn. An empty region means the
	// whole screen, as it does for present().
	// The TERMINAL's cell, not this build's font. GridMetrics measures the
	// font qtty laid the widgets out in; the terminal answers CSI 16t with
	// its own, and on kitty here those are 10x19 and 9x18. An image sized in
	// the first lands on more cells than qtty thinks in the second, so every
	// tile overlaps its neighbour -- measured on a screen capture, which is
	// the only thing that could see it.
	//
	// Scaled at the point of transmission rather than by rasterising
	// differently: the frame loop lays out in GridMetrics and every other
	// consumer of that image expects those units. Only what goes on the wire
	// has to speak the terminal's.
	const QRect all(0, 0, frame.width() / cw, frame.height() / ch);
	QRect cells = damage.isEmpty() ? all : damage.boundingRect().intersected(all);
	if (cells.isEmpty()) return;

	// Only the positional tiers crop. Sixel and iTerm2 paint at the cursor
	// and leave no handle, so a partial update is an address and a smaller
	// encode. Kitty deletes every placement and re-places the screen as one
	// image: skipping the delete would accumulate a placement per frame, and
	// a lifecycle for SCREEN images is a different piece of work -- section 7.4
	// scopes it. So kitty keeps the whole frame, and says so here rather
	// than looking like an oversight.
	const bool positional = mode_ == Capabilities::Sixel
	                     || mode_ == Capabilities::ITerm2;
	const QImage cropped = (positional && cells != all)
	    ? frame.copy(QRect(cells.x() * cw, cells.y() * ch,
	                       cells.width() * cw, cells.height() * ch))
	    : frame;
	// The size in CELLS, kept beside the converted pixels rather than
	// recovered from them. iTerm2 states an image's size in cells, and
	// dividing the CONVERTED width by this build's cell answers a different
	// question: on a terminal whose cell is 9 where the font is 10, a
	// four-cell crop came back as three. The placement path forty lines
	// above already passes cell counts and says why; this is the same rule,
	// and it was the one site that derived them instead.
	const QRect part_cells = (positional && cells != all) ? cells : all;
	const QImage part = for_terminal(cropped);

	QByteArray out;
	if (positional && cells != all)
		out = "\033[" + QByteArray::number(cells.y() + 1) + ";"
		    + QByteArray::number(cells.x() + 1) + "H";
	else
		out = "\033[H";
	switch (mode_) {
	case Capabilities::Kitty:
	case Capabilities::KittyAlpha: {
		// A fixed grid of tiles, each with its own image and placement id,
		// each replaced when the damage touches it. Replacing a placement
		// VACATES its old rectangle -- measured, two placements sharing ids
		// leave 0 pixels of the first -- so an id may only be reused where
		// the rectangle repeats, and a fixed grid is what makes it repeat.
		// The placement count is then bounded by the tile count rather than
		// by frames, and nothing is ever deleted.
		//
		// Four cells, measured rather than chosen: kitty answers a DA1 after
		// 50, 200, 750 and 3000 placements in 0.001, 0.074, 0.079 and 0.217
		// seconds, so the count is not the binding constraint at this scale
		// and the tile can be small enough that a one-cell edit is cheap. At
		// 200x60 that is 750 tiles and about 14 KB for a single changed
		// cell, against 284 KB for the screen.
		const int tile = 4;
		if (frame.size() != last_pixel_size_) {
			// The only case a tile cannot repair: the grid itself moved, so
			// every placement is at a position that no longer means
			// anything.
			out += kitty_delete_all();
			last_pixel_size_ = frame.size();
			cells = all;
		}
		const int across = (all.width() + tile - 1) / tile;
		for (const QRect &t : dirty_tiles(QRegion(cells), all.size(), tile)) {
			const quint32 idx = quint32(t.y() / tile * across + t.x() / tile);
			out += "\033[" + QByteArray::number(t.y() + 1) + ";"
			     + QByteArray::number(t.x() + 1) + "H";
			out += encode_kitty_tile(
			    0xFFF0000u + idx, 1 + idx,
			    for_terminal(frame.copy(QRect(t.x() * cw, t.y() * ch,
			                                  t.width() * cw,
			                                  t.height() * ch))),
			    caps_.kitty_zlib);
		}
		break;
	}
	case Capabilities::Sixel:
		out += encode_sixel(part);
		break;
	case Capabilities::ITerm2:
		out += encode_iterm2(part, part_cells.width(), part_cells.height());
		break;
	default:
		return;                                      // no pixel path
	}
	ask_if_there(out);
	write_out(out);
}

void AnsiBackend::present_overlay(int id, const QImage &rgba, QPoint cell, int z) {
	if (mode_ != Capabilities::KittyAlpha || lent()) return;
	const quint32 wire = 0xFFFFE00u + quint32(id);
	const int at_z = z > 0 ? z : 1;
	// Sent once and placed after that, as a picture in the cells is. A
	// placement is gone where a frame with pictures began by deleting every
	// one there was, or where this overlay moved.
	SentOverlay &had = sent_overlays_[id];
	if (had.picture != 0 && had.picture == rgba.cacheKey()) {
		if (had.placed && had.cell == cell && had.z == at_z) return;
		QByteArray out;
		if (had.placed) out += "\033_Ga=d,d=i,q=2,i=" + QByteArray::number(wire) + ";\033\\";
		out += moveTo(cell) + kitty_place(wire, at_z);
		had.cell = cell;
		had.z = at_z;
		had.placed = true;
		write_out(out);
		return;
	}
	had = {rgba.cacheKey(), cell, at_z, true};
	QByteArray out = moveTo(cell);
	out += encode_kitty_image(wire, for_terminal(rgba), at_z, caps_.kitty_zlib);
	write_out(out);
}

void AnsiBackend::clear_overlay(int id) {
	if (mode_ != Capabilities::KittyAlpha || lent()) return;
	sent_overlays_.remove(id);
	QByteArray out = "\033_Ga=d,d=i,q=2,i="
	               + QByteArray::number(0xFFFFE00u + quint32(id)) + ";\033\\";
	write_out(out);
}

void AnsiBackend::bell() {
	// Gated exactly as write_clipboard() is, and for the two reasons written
	// out there rather than a new pair.
	//
	// On tty_out_, because a BEL is terminal control and belongs to a
	// terminal: present() writes a frame to a pipe because
	// `qtty-replay --ansi > corpus` asks for exactly that, while resume()
	// writes the alternate-screen and reporting modes only to a terminal. A
	// bell is the second kind -- nothing downstream of a pipe rings, and the
	// byte would sit in somebody's captured corpus as a control character
	// their parser has to step over.
	//
	// And on active_, because while suspended the terminal belongs to
	// whatever the application shelled out to. A BEL arriving then rings for
	// the EDITOR the user is in, or is read by it as a keystroke -- the same
	// misdelivery read_winch() refuses to send a geometry query into.
	if (!tty_out_ || !active_) return;

	// One byte, and deliberately nothing else. There is no OSC and no
	// parameter: BEL is C0 0x07 and every terminal that has a bell rings on
	// it, which is why this needs no capability and no negotiation. What the
	// terminal DOES with it is the user's own configuration -- a sound, a
	// visual flash, the urgency hint that marks a background tab -- and none
	// of those is qtty's to choose.
	write_out(QByteArray(1, '\a'));
}

void AnsiBackend::set_title(const QString &title) {
	if (!tty_out_) return;                 // nothing is reading the escapes

	// An OSC string ends at a control character, so one INSIDE the title
	// truncates it -- and an ESC in there can start a sequence of its own,
	// which is a terminal executing text an application merely displayed.
	// A window title is application data and may hold anything; a filename
	// with a newline in it is enough. Stripped rather than escaped, because
	// there is no escaping inside an OSC string to do it with.
	//
	// THE LIBRARY'S OWN RULE rather than a second spelling of it. This read
	// `c >= 0x20 && c != 0x7f` -- C0 and DEL -- while is_control() has
	// covered those plus C1 (0x80..0x9f) and the line and paragraph
	// separators since the cell path needed them. Measured on the wire
	// before this: U+009C, U+009B and U+2028 all reached the terminal inside
	// the OSC string, with the text around them intact. 8.510.
	//
	// And it costs more here than in a cell. U+009C IS ST and U+009B is CSI,
	// so on a terminal that decodes C1 from UTF-8 the sequence ends early
	// and whatever follows is executed -- which is the escape injection the
	// paragraph above is about, reached by the one class it did not name. A
	// cell's glyph goes out as text; a title goes out as part of a sequence.
	//
	// AND THE APPLICATION IS SHARED NOW, not just the predicate. 8.510 gave
	// the two paths one is_control() and left them two loops over it, and
	// the cell one turned out to read a single character where this one
	// reads them all -- so the narrower spelling survived unifying the
	// predicate, in the half nobody re-read. 8.578.
	//
	// A line break in one is a space, as a desktop's title bar shows it.
	QString safe = one_line(title);

	// Bounded, because this goes out on every title change and a terminal
	// has to keep it. The cut is at a character rather than a byte so a
	// multi-byte cluster is never split down the middle.
	constexpr int kMax = 256;
	if (safe.size() > kMax) safe.truncate(kMax);

	// ST rather than BEL to close it: both are accepted everywhere that
	// implements OSC at all, and BEL is a character a terminal may also
	// ring.
	// Kept, because the terminal's copy of this does not survive a handover:
	// kLeave pops the title stack on the way out. Stored sanitised-and-
	// truncated rather than raw, so what goes back is byte-for-byte what went
	// out and the rules above are not applied twice.
	last_title_ = "\033]2;" + safe.toUtf8() + "\033\\";
	if (!lent()) write_out(last_title_);         // or by resume()
}

// The caret the terminal draws, as DECSCUSR: `CSI Ps SP q`, where Ps is
// 1/2 for a block, 3/4 for an underline and 5/6 for a bar -- odd blinking,
// even steady.
//
// STEADY, at every shape, and the reason is what this project can check
// rather than a preference about how a caret should look. qtty repaints the
// screen itself and the suite asserts on the bytes that leave the backend;
// a blink is the one part of a caret no check here can observe, because it
// is a timer inside the terminal running on its own clock. Nothing in this
// tree can say what phase it was in, so nothing can assert on it and nothing
// can reproduce a screenshot of it. A deterministic caret is what the
// snapshot fixtures CAN pin.
//
// It is also the honest reading of what was asked for: the application said
// "a block", not "a block that blinks". Qt's own cursorFlashTime governs a
// caret Qt draws into a widget, and this is the terminal's hardware one,
// which the terminal's user configures for themselves.
//
// CursorShape::Hidden has no sequence and is not reachable here: the caller
// below branches on it first, because hiding a cursor and giving it a shape
// are different requests and a hide must not also announce a shape -- the
// shape would then be set on a caret nobody can see, and be sitting there
// when something else shows it.
static QByteArray decscusr(CursorShape shape) {
	switch (shape) {
	case CursorShape::Block:     return QByteArrayLiteral("\033[2 q");
	case CursorShape::Underline: return QByteArrayLiteral("\033[4 q");
	case CursorShape::Bar:       return QByteArrayLiteral("\033[6 q");
	case CursorShape::Hidden:    break;
	}
	return QByteArray();
}

// SENT BLIND, with no capability query, and the argument is the one
// write_clipboard() makes for OSC 52 -- but it is not the SAME argument, and
// the difference is worth writing down because the structural half does not
// carry over.
//
// write_clipboard() relies on OSC being a STRING sequence in ECMA-48: a
// conformant parser reads to the terminator and discards what it does not
// recognise, so the payload cannot reach the screen. DECSCUSR is a CONTROL
// sequence with an INTERMEDIATE byte -- CSI, parameter bytes, SP at 0x20,
// final `q` -- and the rule that protects it is a different clause: a parser
// implementing the SYNTAX consumes parameters and intermediates up to a final
// byte in 0x40..0x7e whether or not it implements the FUNCTION. The failure
// that clause admits and the OSC one does not is a parser that dispatches on
// the final byte while ignoring intermediates, which would read `ESC[6 q` as
// DECLL, or one that ends the sequence at the SP and PRINTS the `q` -- a
// stray letter on the user's screen on every frame.
//
// So it was measured rather than asserted. The probe homes the cursor,
// writes the sequence, and asks DSR-CPR where the cursor ended up: consumed
// leaves column 1, printed leaves column 2. Its control writes a literal `X`
// and must report column 2, so a terminal whose CPR does not work cannot be
// read as a terminal that consumed the sequence -- the two are identical from
// outside without it. Measured 2026-09-18:
//
//   xterm 398            control X -> col 2   all four shapes -> col 1
//   GNU screen 4.09.01   control X -> col 2   all four shapes -> col 1
//   tmux 3.5a            control X -> col 2   all four shapes -> col 1
//   kitty 0.41.1         control X -> col 2   all four shapes -> col 1
//
// GNU screen is the load-bearing row and is the same witness write_clipboard()
// cites: that version implements no DECSCUSR at all and swallowed OSC 52
// whole, so it is a terminal known NOT to have the feature, consuming the
// request for it silently. The other three implement DECSCUSR, so they show
// the probe works and say nothing about the unrecognised case.
//
// What that measurement cannot reach is a terminal not on this machine, and
// the asymmetry is what makes sending it anyway right: a wrong yes costs a
// caret drawn in the terminal's default shape, which is what happens today.
// A wrong no costs the feature everywhere it would have worked.
void AnsiBackend::set_cursor(std::optional<QPoint> cell, CursorShape shape) {
	if (lent()) return;
	// Skipped when the terminal is already like this, and the reason is a
	// measurement rather than tidiness: render_now() calls this after EVERY
	// frame, so a program sitting untouched went on placing the cursor where
	// it already was. Measured on the chat example with nothing typed and
	// nothing changing -- 130 bytes a second, for ever, thirteen identical
	// ESC[23;2H ESC[?25h a second, which over ssh is a packet every 77 ms for
	// a program doing nothing.
	//
	// Safe only because write_out() clears the record: the frame this follows
	// writes cells, which moves the cursor, so the placement after a frame
	// that drew anything is never the one skipped.
	//
	// THE SHAPE IS PART OF WHAT IS COMPARED, and it is because `want` holds
	// the whole write rather than because anything here tests the shape: the
	// DECSCUSR goes into the same byte string as the move, so a caret that
	// changes shape in place produces different bytes and is not skipped,
	// while the idle program the measurement above describes still writes
	// nothing. Recording the bytes rather than the request is what makes the
	// two true at once -- a record that held the cell alone would have
	// swallowed every shape change, and one that held the request would have
	// had to be extended by hand every time the write gained a part.
	const QByteArray want = cell && shape != CursorShape::Hidden
	    ? moveTo(*cell) + decscusr(shape) + "\033[?25h"
	    : QByteArray("\033[?25l");
	if (want == last_cursor_) return;
	write_out(want);
	last_cursor_ = want;
}

// ---- input decoding --------------------------------------------------------
void AnsiBackend::read_input() {
	// Bytes have arrived, so whatever the pending-Escape window was waiting to
	// decide is decided by them and not by the clock. Stopped before the read
	// rather than after it, since the read is where this thread blocks.
	if (escape_timer_) escape_timer_->stop();
	char buf[256];
	ssize_t n = ::read(0, buf, sizeof buf);
	read_at_ = clock_.elapsed();
	// Not the end: somebody else read it first, or a signal came.
	if (n < 0 && (errno == EAGAIN || errno == EINTR)) {
		arm_escape_timer();
		return;
	}
	if (n <= 0) {                                     // EOF: say so, once
		// Once, and the notifier is why. A pipe or a pty at EOF stays
		// READABLE for ever, so this fires again on every turn of the event
		// loop: measured at twenty reports for twenty processEvents() while
		// the seam was being built. The router quits on the first, so the
		// loop usually ends before it matters -- but ITerminalEventSink's
		// default does nothing, by design, and a sink that takes it would
		// spin at full tilt until somebody killed the program.
		//
		// There is nothing further to read from a descriptor at EOF, so the
		// honest thing is to stop listening to it. That also makes the
		// report match write_out()'s, which latches on gone_ for the same
		// reason: a terminal goes away once.
		input_ended_ = true;
		if (notifier_) notifier_->setEnabled(false);
		drop_all_shared();
		if (sink_) sink_->on_terminal_lost();
		return;
	}
	pending_.append(buf, n);
	decode_pending();
	// More of the same waiting is read first, and only the last one counts.
	int waiting = 0;
	if (n < ssize_t(sizeof buf) || ::ioctl(0, FIONREAD, &waiting) != 0
	    || waiting == 0)
		deliver_move();
	// And re-armed only if what is left is an ESC on its own.
	arm_escape_timer();
}

// ONE CAP FOR BOTH PARSERS, because both can be handed a sequence that never
// ends and the remedy is the same. It was a local in parse_string_sequence()
// and absent from parse_csi() -- so a stream of CSI parameters with no final
// byte grew pending_ without limit: measured, 512 KiB of `1;` cost 5 MiB of
// RSS and every key behind it was lost. The string parser's own comment is the
// argument for it, and the argument was already written.
//
// A real sequence is never remotely this long. The number is the string
// parser's, kept rather than re-chosen so the two cannot drift.
// The inbound counterpart, and the asymmetry it closes is the finding. A
// clipboard WRITE -- the direction qtty chooses -- was bounded; a bracketed
// PASTE, the direction the far end chooses, was not: `paste_` is cleared at
// CSI 200~, delivered at CSI 201~, and appended to in between with no bound,
// so a stream that starts a paste and never ends it grows that buffer for as
// long as it keeps writing. The bounded direction was the safe one.
//
// Four million bytes, which is generous for the thing it bounds rather than
// matched to a terminal's appetite the way kClipboardMaxBytes is: a paste is
// a user action, and refusing a real one costs the user their paste. Four
// million bytes of text is about a hundred thousand lines of forty
// characters -- far past anything pasted into a terminal UI deliberately --
// and it costs about 8 MB as the QString `on_paste` delivers.
//
// NOT a truncation, for the reason kClipboardMaxBytes already gives in the
// other direction: a paste that silently loses its tail is worse than one
// that is refused, because the application acts on it and finds out later.
const int kPasteMaxBytes = 4000000;

// How many bytes the UTF-8 character at `at` occupies: its length when the
// lead and every continuation are present and well-formed, 0 when the lead is
// not a lead or a continuation is not one, and -1 when the sequence is
// well-formed so far and incomplete.
//
// ONE copy, because there were two and that is how this fault survived being
// fixed. The plain path and the Alt path -- ESC then a lead byte, which is Alt
// held with a non-ASCII key -- each computed the length from the lead and took
// the bytes after it on trust. The plain one was corrected on 2026-10-08 and
// the Alt one was not, because nothing connected them: measured, ESC then 0xC3
// then ESC [ A still produced three keys where one was sent. Section 8.36 is
// the same shape, recorded before this one existed.
//
// Framing rather than validation: Qt will say what a malformed sequence means,
// and the fault is consuming bytes that are not part of the character.
static int utf8_span(const QByteArray &buf, int at) {
	if (at >= buf.size()) return -1;
	const unsigned char lead = static_cast<unsigned char>(buf[at]);
	int len = 0;
	if (lead < 0x80)                return 1;
	else if ((lead & 0xE0) == 0xC0) len = 2;
	else if ((lead & 0xF0) == 0xE0) len = 3;
	else if ((lead & 0xF8) == 0xF0) len = 4;
	else                            return 0;
	for (int k = 1; k < len; ++k) {
		if (at + k >= buf.size()) return -1;
		if ((static_cast<unsigned char>(buf[at + k]) & 0xC0) != 0x80) return 0;
	}
	return len;
}

static constexpr int kSequenceCap = 4096;

// A CSI is ESC [ , an optional private prefix, semicolon-separated decimal
// parameters, then a final byte in 0x40..0x7e. Returns the number of bytes the
// sequence occupies, -1 when the buffer does not hold all of it yet, or 0 to
// ask the caller to drop the opener because the cap has been passed.
//
// The decoder this replaced read a fixed three bytes and switched on the
// third, which works for the arrow keys and for nothing else: an SGR mouse
// report is `ESC [ < 0 ; 34 ; 12 M`, and a bracketed paste opens with
// `ESC [ 2 0 0 ~`. Both were read as an unknown key and thrown away, three
// bytes at a time, which then desynchronised the rest of the buffer.
int AnsiBackend::parse_csi(QByteArray &prefix, QVector<int> &params,
                          QByteArray &inter, char &final) const {
	int i = 2;                                    // past ESC [
	prefix.clear();
	params.clear();
	csi_fields_.clear();
	while (i < pending_.size() && strchr("<>?!", pending_[i]))
		prefix.append(pending_[i++]);
	int value = -1;
	// SUB-PARAMETERS, which ECMA-48 separates with ':' and which this parser
	// did not know about. They are not exotic: the kitty keyboard protocol
	// puts an alternate key in one (CSI 97:65;2u) and an event type in
	// another (CSI 97;1:3u), and a terminal may send either.
	//
	// The cost of not knowing was total rather than cosmetic, and it is the
	// same failure the intermediate bytes below were added for. A ':' is
	// 0x3a, which is neither a digit nor an intermediate, so it became the
	// FINAL -- and 0x3a is under 0x40, so this returned "still arriving"
	// for ever. Every key behind that sequence was stuck behind it.
	//
	// The first value of each parameter is kept and the rest are skipped,
	// which is what every reader here wants: the primary value is the key
	// or the mode, and the sub-parameters refine it.
	//
	// csi_fields_ keeps the rest for the one reader that wants them, the
	// kitty key decode in dispatch_csi(). `sub` is the value being read
	// there, -1 while it has no digit, and saturates as `value` does.
	bool in_sub = false;
	int sub = -1;
	QVector<int> field;
	const auto end_sub = [&] {
		field.append(sub < 0 ? 0 : sub);
		sub = -1;
	};
	while (i < pending_.size()) {
		const char c = pending_[i];
		if (c >= '0' && c <= '9') {
			const int s0 = sub < 0 ? 0 : sub;
			sub = s0 > (kCsiParamCap - (c - '0')) / 10
			          ? kCsiParamCap : s0 * 10 + (c - '0');
			// SATURATING, because signed overflow is undefined behaviour and
			// the digits are the terminal's to choose. kCsiParamCap says why
			// the bound is where it is; what matters here is that the test
			// comes BEFORE the multiply rather than after it, since after is
			// where the overflow already happened.
			if (!in_sub) {
				const int v = value < 0 ? 0 : value;
				value = v > (kCsiParamCap - (c - '0')) / 10
				            ? kCsiParamCap
				            : v * 10 + (c - '0');
			}
			++i;
		} else if (c == ':') {
			in_sub = true;
			end_sub();
			++i;
		} else if (c == ';') {
			params.append(value < 0 ? 0 : value);
			value = -1;
			in_sub = false;
			end_sub();
			csi_fields_.append(field);
			field.clear();
			++i;
		} else {
			break;
		}
	}
	if (value >= 0 || in_sub) {
		params.append(value < 0 ? 0 : value);
		end_sub();
		csi_fields_.append(field);
	}

	// Intermediate bytes, 0x20 to 0x2F, which ECMA-48 puts between the
	// parameters and the final. Without this the parser waited for a final it
	// would never see: a DECRPM reply is ESC [ ? 1006 ; 1 $ y, and "$" is an
	// intermediate. Measured -- one such reply wedged the decoder, and every
	// key after it was stuck behind the sequence that never ended. A terminal
	// may send one unsolicited, so this was reachable before anything here
	// asked a mode question.
	inter.clear();
	while (i < pending_.size() && pending_[i] >= 0x20 && pending_[i] <= 0x2f)
		inter.append(pending_[i++]);

	// Still arriving -- unless it has gone on too long to be a sequence at
	// all, in which case the whole buffered run is DISCARDED rather than
	// re-read.
	//
	// Dropping only the opener was tried first, which is what the string
	// parser does, and it is wrong here for the reason the malformed branch
	// below already gives: the remainder is then read as ordinary input, so
	// four kilobytes of `1;` becomes four kilobytes of keystrokes nobody
	// typed. Measured while it was being written -- 512 KiB of endless
	// parameters took RSS from 17 MiB to 54 MiB, worse than the unbounded
	// version it replaced, because removing one byte at a time from a large
	// buffer re-parses the rest on every pass.
	//
	// Consuming the lot is cheap, delivers nothing, and is honest about what
	// the bytes are: a stream that has sent 4096 bytes of unterminated CSI is
	// already broken, and anything legitimate behind them is indistinguishable
	// from more of the same.
	if (i >= pending_.size()) {
		if (pending_.size() <= kSequenceCap) return -1;
		final = 0;
		return pending_.size();
	}

	// A SEQUENCE THAT CANNOT BE TERMINATED IS ABANDONED, NOT WAITED ON, and
	// this is the third time that distinction has been paid for in this one
	// function. The two comments above are the first two: a ':' became the
	// final and 0x3a is under 0x40, so the parser said "still arriving" for
	// ever; a '$' intermediate did the same. Each was fixed by teaching the
	// parser one more byte class to ACCEPT, which closes the instance and
	// leaves the shape -- any byte that is neither a parameter, nor an
	// intermediate, nor a valid final still stops the sequence dead, and
	// every key behind it with it.
	//
	// Measured: `ESC [ - 5 A` wedges the decoder permanently. The '-' is an
	// intermediate at 0x2d, so it is consumed; the '5' after it is 0x35,
	// which is not an intermediate and is under 0x40, so it is read as a
	// final that is not one and this returned -1 for ever. ESC[ 5A, ESC[=5A,
	// ESC[/5A and ESC[.5A go the same way. A terminal, or anything with the
	// tty open, can send those -- so one malformed sequence off the wire
	// disabled every keystroke for the life of the program.
	//
	// `final = 0` says malformed to the caller, which consumes the bytes and
	// dispatches nothing: 0 cannot be a real final, every one being
	// 0x40..0x7e.
	//
	// AND IT SWALLOWS THE REST OF THE SEQUENCE, which the first version of
	// this did not -- it stopped at the offending byte and left the remainder
	// to be read as input. Measured: `ESC [ - 5 A` then delivered a
	// keystroke `A`, and `ESC [ = 5 A` delivered `5` and `A`. Fabricating
	// keys the user did not type is worse than the wedge it replaced, because
	// a wedge is visible and a phantom keypress acts.
	//
	// So scan on for a byte that could have been the final and drop through
	// it, which is what a terminal's own parser does: an unexpected byte
	// aborts the sequence and the parser stays in it until a final arrives.
	// An ESC cuts that short, since it is far more likely to open the next
	// sequence than to belong to this one, and is left for the next pass.
	//
	// Returning -1 while neither has arrived keeps the old behaviour for as
	// long as the input really is incomplete -- which is correct, and is
	// bounded by the next ESC or 0x40..0x7e byte rather than by nothing at
	// all. i is at least 2 in every branch that returns, so the caller
	// always makes progress and cannot spin.
	if (pending_[i] < 0x40 || uchar(pending_[i]) > 0x7e) {
		final = 0;
		for (int j = i; j < pending_.size(); ++j) {
			if (uchar(pending_[j]) == 0x1b) return j;   // the next sequence
			if (pending_[j] >= 0x40 && uchar(pending_[j]) <= 0x7e)
				return j + 1;                          // a plausible final
		}
		if (pending_.size() <= kSequenceCap) return -1;  // still arriving
		return pending_.size();                          // and discarded
	}
	final = pending_[i];
	return i + 1;
}

// OSC, DCS, APC, PM and SOS share one shape: ESC <opener> ... terminator,
// where the terminator is ST (ESC backslash) or, for OSC, a bare BEL.
//
// Before this the decoder had no branch for any of them, so every byte of a
// reply arrived as a keystroke: measured, one OSC 11 background reply became
// 23 fake keys, an XTGETTCAP reply 14 and a kitty reply 10. That is why qtty
// could not ask the terminal anything -- the answer would have been typed
// into the application -- and it is the same defect either way round, because
// a terminal may send these unsolicited.
//
// Bounded. A stream that opens a string sequence and never closes it must not
// grow pending_ without limit, so past the cap the opener is dropped and the
// bytes after it are read as ordinary input.
int AnsiBackend::parse_string_sequence() const {
	for (int i = 2; i < pending_.size(); ++i) {
		const unsigned char c = pending_[i];
		if (c == 0x07 && pending_[1] == ']') return i + 1;         // OSC, BEL
		if (c == 0x1b && i + 1 < pending_.size() && pending_[i + 1] == '\\')
			return i + 2;                                          // ST
		if (c == 0x1b) return i;      // a new escape: the old one was abandoned
	}
	return pending_.size() > kSequenceCap ? 0 : -1;  // 0 asks the caller to drop
}

// A parameter list back to its wire form, so a reply parsed here can be
// handed to the one parser that knows what the fields mean.
static QByteArray params_to_bytes(const QVector<int> &params) {
	QByteArray out;
	for (int i = 0; i < params.size(); ++i) {
		if (i) out += ';';
		out += QByteArray::number(params[i]);
	}
	return out;
}

// XTERM'S MODIFIER PARAMETER, READ IN ONE PLACE. It is 1 + a bitmask, which
// gives the arithmetic a floor nobody had written down: a 0 -- what every
// other parameter in this parser reads as "the default" -- underflows to -1,
// whose low bits are all set, so a value meaning no modifiers delivered all
// three. Measured before this existed: CSI 1;0A arrived as Up with Ctrl, Alt
// and Shift held.
//
// OR rather than assignment, because one caller has already decided a
// modifier before it gets here -- CSI Z is Shift+Tab, and the parameter adds
// to that rather than replacing it. Where the event is fresh the flags are
// false and the OR is identity, so one spelling serves every caller and the
// three sites that each kept their own copy of these lines are one.
static void apply_key_modifiers(KeyEvent &k, int value) {
	const int mods = value > 0 ? value - 1 : 0;
	k.shift = k.shift || (mods & 1);
	k.alt   = k.alt   || (mods & 2);
	k.ctrl  = k.ctrl  || (mods & 4);
}

// Only on qtty's own entry of the terminal's keyboard stack, so only while
// that entry exists: g_kbd_wanted says it was pushed, and active_ that this
// backend has the terminal rather than a shell it suspended to. The wish is
// kept while suspended and applied by the next push.
bool AnsiBackend::set_key_releases(bool on) {
	if (!g_kbd_wanted) {
		g_kbd_releases = 0;
		return false;
	}
	if (bool(g_kbd_releases) != on) {
		g_kbd_releases = on;
		if (tty_out_ && active_) write_out(on ? kKbdReleasesOn : kKbdReleasesOff);
	}
	return on;
}

bool AnsiBackend::set_pointer_motion(bool on) {
	if (!tty_out_) return false;
	if (bool(g_motion_wanted) != on) {
		g_motion_wanted = on;
		if (active_) write_out(on ? kMotionOn : kMotionOff);
	}
	return on;
}

int AnsiBackend::behind_ms() const {
	// One that has never answered may be one that never will, and is not
	// waited for: the screen would stand still for every question.
	if (!there_asked_ || !there_answers_ || usual_ms_ < 0) return 0;
	// The program may be what is slow, with the answer here and unread: with
	// input waiting, what is known is that it had not come at the last read.
	// Not "none", since a pointer that keeps moving always has input waiting,
	// and is what this is most for.
	struct pollfd in = {0, POLLIN, 0};
	const qint64 as_of = ::poll(&in, 1, 0) > 0 ? read_at_ : clock_.elapsed();
	const qint64 over = as_of - there_since_ - usual_ms_;
	if (over < kBehindMs || over > kLostMs) return 0;
	return int(over);
}

void AnsiBackend::ask_if_there(QByteArray &out) {
	if (!tty_out_ || !caps_.answered || there_unanswered_ >= 3) return;
	const qint64 now = clock_.elapsed();
	if (there_asked_) {
		if (now - there_since_ < kLostMs + qMax(0, usual_ms_)) return;
		there_doubt_ = true;
		if (++there_unanswered_ == 3)
			qCInfo(lc_terminal, "the terminal answers no status request, so"
			       " how far behind it is cannot be told");
	} else {
		// IN DOUBT, NOTHING IS ASKED until the answer given up can no longer
		// come: it is alone when it does, and one that was lost, to a shell
		// or to the link, does not leave what is usual unlearned for good.
		if (now - there_since_ < (there_doubt_ ? kLostMs + qMax(0, usual_ms_)
		                                       : kAskEveryMs)) return;
		there_doubt_ = false;
	}
	there_asked_ = true;
	there_since_ = now;
	out += "\033[5n";
}

// What an answer usually takes, from the query at startup: a few bytes sent
// before any frame. Learned from the first frame it was how long that frame
// took to arrive, and on a link of 4 kB a second the program then sat in a
// write for 3.7 s before it was more behind than "usual".
void AnsiBackend::learn_usual() {
	if (usual_ms_ < 0 && caps_.answered && caps_asked_ >= 0)
		usual_ms_ = int(clock_.elapsed() - caps_asked_);
}

void AnsiBackend::take_there_answer() {
	// More answers than questions: whichever was late, all are in.
	if (!there_asked_) { there_doubt_ = false; return; }
	there_asked_ = false;
	there_unanswered_ = 0;
	there_answers_ = true;
	// THIS MAY ANSWER THE QUESTION BEFORE, the one given up: nothing in it
	// says which. Taken for this one's it came at once, so a link of 800 ms
	// was learned as one of none, and every answer after it, on time, as
	// that much too late. What is usual is not learned until it is known.
	if (there_doubt_) return;
	const int took = int(clock_.elapsed() - there_since_);
	if (usual_ms_ < 0 || took < usual_ms_) usual_ms_ = took;
	else usual_ms_ += (took - usual_ms_) / 32;
}

// Handing the terminal over with a question unanswered would type the answer
// at whatever reads it next, a shell's prompt.
void AnsiBackend::drain_there_answer() {
	if (!there_asked_) return;
	there_asked_ = false;
	there_doubt_ = true;                       // until it is here, below
	QElapsedTimer waited;
	waited.start();
	const int limit = qBound(50, usual_ms_ + 100, 300);
	// A byte at a time, so that what is typed after it is left for whoever
	// has the terminal next. What was typed before it is this program's, and
	// is kept for resume(): it was thrown away with the answer.
	const QByteArray answer("\033[0n");
	typed_ahead_ += pending_;
	while (!typed_ahead_.endsWith(answer)) {
		struct pollfd in = {0, POLLIN, 0};
		const int left = limit - int(waited.elapsed());
		if (left <= 0 || ::poll(&in, 1, left) <= 0) return;
		char byte = 0;
		if (::read(0, &byte, 1) <= 0) return;
		typed_ahead_.append(byte);
	}
	typed_ahead_.chop(answer.size());
	there_doubt_ = false;
	if (!typed_ahead_.isEmpty())
		qCDebug(lc_terminal, "%d byte(s) were typed before the terminal was"
		        " lent out, and are kept until it is back",
		        int(typed_ahead_.size()));
}

// The same for the query at startup, which a terminal at the end of a slow
// link, or a busy one, answers after the program has gone on. A dialog that
// closed meanwhile gave the terminal back with half the answer read, and the
// window opened after it was typed the other half: KDiff3 took kitty's palette
// for shortcuts. Its last part is DA1, asked last.
void AnsiBackend::drain_caps_answer() {
	if (caps_asked_ < 0 || caps_.answered) return;
	const qint64 since = clock_.elapsed() - std::exchange(caps_asked_, -1);
	if (since > kLostMs || !tty_out_ || !raw_ok_) return;
	// One that has said nothing at all may be one that never does.
	const int limit = pending_.isEmpty() && read_at_ == 0 ? 100 : 1000;
	QElapsedTimer waited;
	waited.start();
	QByteArray in = std::exchange(pending_, QByteArray());
	bool all = false;
	while (!all) {
		struct pollfd ready = {0, POLLIN, 0};
		const int left = limit - int(waited.elapsed());
		if (left <= 0 || ::poll(&ready, 1, left) <= 0) break;
		char byte = 0;                         // see drain_there_answer()
		if (::read(0, &byte, 1) <= 0) break;
		in.append(byte);
		all = byte == 'c' && caps_complete(in);
	}
	typed_ahead_ += strip_escapes(in);
	qCDebug(lc_terminal, "the terminal is given back %lld ms after it was asked"
	        " what it can do: %s, %d byte(s) read, %d of them kept as typed",
	        static_cast<long long>(since),
	        all ? "the answer was waited for" : "no whole answer came",
	        int(in.size()), int(typed_ahead_.size()));
}

// Before anything read since, and with nothing left half-decoded: the rest of
// a key cut off by the handover went to the other program.
void AnsiBackend::deliver_typed_ahead() {
	if (!active_) return;                      // lent out again: by resume()
	const QByteArray since = pending_;
	pending_ = typed_ahead_;
	typed_ahead_.clear();
	decode_pending();
	deliver_move();
	forget_partial_input();
	pending_ = since;
	decode_pending();
	arm_escape_timer();
}

// WHAT CAME WITH A KEY THAT OPENS A DIALOG IS THE DIALOG'S. Its exec() runs
// inside the call that delivers the key, so the bytes after it, read at the
// same time, waited here for another key: a name typed ahead over a slow link,
// or sent by a script. The timer finds a loop deeper than this one and goes on
// from there.
void AnsiBackend::decode_pending() {
	const int outside = decoding_at_;
	decoding_at_ = QThread::currentThread()->loopLevel();
	while (!pending_.isEmpty()) {
		if (pending_.size() > 1) {
			if (!held_up_timer_) {
				held_up_timer_ = new QTimer(this);
				held_up_timer_->setSingleShot(true);
				connect(held_up_timer_, &QTimer::timeout, this, [this] {
					if (decoding_at_ < 0 || pending_.isEmpty() || !active_) return;
					// processEvents() from inside a key is not a loop of its
					// own, and the next key waits for this one to be done.
					if (QThread::currentThread()->loopLevel() <= decoding_at_) {
						held_up_timer_->start(10);
						return;
					}
					qCDebug(lc_terminal, "%d byte(s) read with the key that opened"
					        " another loop go to that one", int(pending_.size()));
					decode_pending();
					deliver_move();
					arm_escape_timer();
					held_up_timer_->stop();        // a part of a key is left
				});
			}
			held_up_timer_->start(10);
		}
		if (!decode_one()) break;
	}
	decoding_at_ = outside;
	if (outside < 0 && held_up_timer_) held_up_timer_->stop();
}

void AnsiBackend::deliver_move() {
	if (!moved_to_) return;
	const MouseEvent m = *moved_to_;
	moved_to_.reset();
	if (sink_) sink_->on_mouse(m);
}

int AnsiBackend::csi_field(int n, int sub, int fallback) const {
	if (n >= csi_fields_.size() || sub >= csi_fields_[n].size()) return fallback;
	return csi_fields_[n][sub];
}

bool AnsiBackend::dispatch_csi(const QByteArray &prefix,
                              const QVector<int> &params,
                              const QByteArray &inter, char final) {
	const auto param = [&](int n, int fallback) {
		return n < params.size() ? params[n] : fallback;
	};
	// THE EVENT TYPE, the modifier parameter's sub-parameter in the kitty
	// protocol: 1 press, 2 repeat, 3 release, and absent means press. It
	// arrives only while set_key_releases() has flag 2 pushed, and it is
	// read for every key the protocol can carry -- the CSI u form, the
	// CSI <n>~ rows and the lettered ones -- because a held arrow is the
	// commonest key a game reads. Before this a release was delivered as a
	// second press, its sub-parameter dropped by the parser.
	const int event_type = csi_field(1, 1, 1);
	if (final == 'c' && prefix == "?") {          // the startup query's, late
		caps_asked_ = -1;
		return true;
	}
	if (final == 'n' && prefix.isEmpty() && param(0, -1) == 0) {
		take_there_answer();
		return true;
	}
	if (!(prefix == "<" && final == 'M' && (param(0, 0) & 35) == 35
	      && !(param(0, 0) & (64 | 128))))
		deliver_move();
	const auto send_key = [&](KeyEvent k) {
		k.release = event_type == 3;
		k.auto_repeat = event_type == 2;
		// A key with no character has one place whatever the layout: the
		// cursor block, the function and editing keys.
		if (!k.native_scan_code) k.native_scan_code = x11_keycode_of_qt_key(k.qt_key);
		sink_->on_key(k);
	};

	// SGR 1006 mouse: ESC [ < button ; col ; row M (press) or m (release).
	// Coordinates are 1-based. The button word carries the button in its low
	// two bits, motion at 32 and the wheel at 64.
	if (prefix == "<" && (final == 'M' || final == 'm')) {
		const int b = param(0, 0);
		MouseEvent m;
		// A 1-BASED COORDINATE WITH A FLOOR UNDER IT. The far end chooses
		// these, and 0 is one below the lowest value the encoding has, so
		// the conversion underflows: measured, a report naming column 0
		// reached InputRouter::on_mouse() as cell -1, which delivered a
		// QMouseEvent to the top level at local x = -7 -- outside the
		// widget that received it -- and moved QCursor::pos() there, which
		// is where a context menu anchors itself.
		//
		// CLAMPED rather than dropped, which is the opposite of what a
		// malformed RESIZE report gets a few lines below, and the two were
		// separated by measurement rather than by argument. A mouse report
		// carries a button transition as well as a position, and the router
		// sends a release to whatever the press grabbed wherever it lands --
		// so a malformed release still ends its drag correctly, while
		// dropping it would leave the widget holding a press nothing
		// answers. Measured: a QPushButton sent a press and then a release
		// at cell (-1,-1) comes back up, and with that release dropped it
		// stays down. A position can be moved to the nearest cell the
		// terminal could have meant; a button transition cannot be invented
		// afterwards.
		m.cell = QPoint(qMax(0, param(1, 1) - 1), qMax(0, param(2, 1) - 1));
		m.motion = (b & 32) != 0;
		// Bits 4, 8 and 16, which were parsed by nothing. A shift-click and a
		// control-click arrived as plain clicks, so an item view could not be
		// extend-selected or toggle-selected from a terminal at all.
		m.shift = (b & 4) != 0;
		m.alt   = (b & 8) != 0;
		m.ctrl  = (b & 16) != 0;
		if (b & 64) {
			// Wheel. It reports as a press with no matching release, so it is
			// neither a press nor a release here -- delivering it as a press
			// would leave a button stuck down for the rest of the session.
			// Bit 1 picks the axis: 64/65 are the vertical wheel and 66/67
			// the horizontal one. Reading bit 0 alone made a sideways scroll
			// a vertical one, and in the wrong direction half the time.
			if (b & 2) m.wheel_x = (b & 1) ? -1 : 1;
			else       m.wheel   = (b & 1) ? -1 : 1;
		} else {
			// 1 left, 2 middle, 3 right, 4..7 the extended buttons, 0 none.
			//
			// Bit 128 is what marks buttons 8..11, and masking it off was not
			// a fallback but an impersonation: a back-button click arrived as
			// 128 & 3 == 0, so it WAS a left press, forward WAS a middle
			// press, and button 10 WAS a right press -- which fires a context
			// menu. The router's "anything unrecognised is left" never saw
			// them, because the collapse happened here, one layer earlier.
			//
			// Low bits 3 is the protocol's "no button", which arrives on a
			// bare motion report. It is 0 rather than a button number, so the
			// router can say Qt::NoButton instead of guessing one.
			if (b & 128)          m.button = 4 + (b & 3);
			else if ((b & 3) == 3) m.button = 0;
			else                   m.button = (b & 3) + 1;
			m.press = (final == 'M') && !m.motion;
			m.release = (final == 'm');
		}
		if (m.motion && !m.button) moved_to_ = m;
		else                       sink_->on_mouse(m);
		return true;
	}

	// Window operations, ESC [ <what> ; height ; width t. 4 is the text area
	// in pixels and 6 is one cell; 8 is a resize the terminal is reporting
	// rather than one SIGWINCH announced, which some multiplexers send and
	// which arrives HERE rather than as a signal -- the same channel as the
	// keys, which is the whole reason this function has to know about it.
	if (final == 't') {
		const int what = param(0, 0);
		if (what == 8) {
			const int rows = param(1, 0), cols = param(2, 0);
			// In 64 bits, because two saturated parameters multiply to 4e12
			// and they arrive as `int`. kMaxTerminalCells says why the bound
			// is the product rather than each extent.
			if (rows > 0 && cols > 0
			    && qint64(rows) * qint64(cols) <= kMaxTerminalCells) {
				cells_ = QSize(cols, rows);
				sink_->on_resize(cells_);
			}
			return true;
		}
		// Rebuilt rather than passed through, because scan_caps() parses
		// bytes and this arrived as parsed parameters. One parser, one set of
		// rules about which field is height.
		if (what == 4 || what == 6) {
			const QSize was = caps_.cell_px;
			scan_caps(QStringLiteral("\033[%1;%2;%3t").arg(what)
			              .arg(param(1, 0)).arg(param(2, 0)).toLatin1(), caps_);
			// Everything already uploaded was scaled by the OLD cell, so
			// this is what keeps the picture honest, and it hands the ids
			// back besides -- stopping the map holding uploads nothing can
			// ever hit again.
			//
			// AND IT IS THE ONLY THING THAT DOES, which this comment used to
			// deny: it said the cache carrying cell_px in its key meant a
			// stale entry was "already unreachable" and that this flush was
			// "no longer what keeps the picture honest". Traced 2026-11-09
			// after a sabotage of that key failed to redden the check that
			// names it. `cell_px` is written in exactly one place,
			// scan_winop() parsing a `CSI ... t`, and a CSI is dispatched to
			// this branch before it can reach the general caps parse in
			// decode_one() -- which has no flush of its own and takes only
			// string sequences. So every route that moves the cell arrives
			// here. The key is belt and braces, worth keeping and not worth
			// a check: project.md 8.702 retires the entry rather than
			// contorting a fixture to reach a case no input produces.
			// read_winch() asks for the geometry on every SIGWINCH
			// precisely because a font-size change moves this without moving
			// the cell COUNT, so this is the arrival it was asking for.
			if (caps_.cell_px.isValid() && caps_.cell_px != was) {
				forget_uploads();
				last_pixel_size_ = QSize();
				// And a frame, by the argument the ground's arrival
				// carries below. read_winch() asks for this geometry on
				// every SIGWINCH precisely because a font-size change in
				// the terminal moves the cell WITHOUT moving the cell
				// count -- and in that case it returns before telling the
				// sink anything, so nothing asks for a frame and every
				// picture stays at the old scale until something else
				// repaints. Forgetting the uploads is what makes the next
				// frame right; this is what makes there be one.
				redraw();
			}
			return true;
		}
		return true;
	}
	// A DECRPM reply, ESC [ ? <mode> ; <value> $ y. Rebuilt and handed to the
	// one parser, as the window operations are: the rules about what value 0
	// means live there and should not be restated here.
	//
	// It reaches this function at all only because parse_csi() learned about
	// intermediate bytes. Before that the "$" was not a final and the whole
	// sequence never terminated, taking every key behind it with it.
	if (final == 'y' && inter == QByteArrayLiteral("$")) {
		scan_caps(QByteArrayLiteral("\033[?") + params_to_bytes(params)
		              + QByteArrayLiteral("$y"), caps_);
		return true;
	}
	// The kitty keyboard protocol, both directions, told apart by the '?'
	// the terminal puts on its REPLY. CSI ? <flags> u is an answer about the
	// terminal; CSI <code> ; <modifiers> u is a key.
	if (final == 'u' && prefix == QByteArrayLiteral("?")) {
		scan_caps(QByteArrayLiteral("\033[?") + params_to_bytes(params)
		              + QByteArrayLiteral("u"), caps_);
		// AND PUSH THE FLAGS, if this is the reply that first said the
		// terminal has the protocol. Two places pushed them and neither
		// could act on a late answer: the constructor reads
		// caps_.kbd_protocol, which was false when it ran, and resume()
		// reads `g_kbd_wanted`, which only the constructor sets -- so a
		// reply arriving after collect_caps() returned was recorded and
		// acted on NOWHERE, not even at the next handover.
		//
		// What that costs is every Ctrl+Shift+letter chord for the life of
		// the program, which is the one thing this protocol exists for: a
		// control byte carries no shift bit, so without the flags pushed
		// those chords cannot be expressed at all. Meanwhile
		// capabilities().keyboard_protocol answered TRUE throughout, being
		// recomputed from caps_ on every call -- the library reporting a
		// protocol it had never switched on.
		//
		// `g_kbd_wanted` is what leave_terminal() and enter_terminal() pop
		// and re-push by hand, so setting it here is what makes a Ctrl+Z
		// and an fg keep the flags afterwards.
		if (tty_out_ && raw_ok_ && caps_.kbd_protocol && !g_kbd_wanted) {
			// The protocol supersedes the step below it, which a late
			// reply may find already set.
			if (g_mok_wanted) {
				write_out(kMokOff);
				g_mok_wanted = false;
			}
			g_kbd_wanted = true;
			write_out("\033[>5u");
			if (g_kbd_releases) write_out(kKbdReleasesOn);
		}
		return true;
	}
	// XTQMODKEYS's reply, CSI > 4 ; n m, and late for the same reason the
	// kitty reply can be: switch the step on where nothing better is.
	if (final == 'm' && prefix == QByteArrayLiteral(">")) {
		scan_caps(QByteArrayLiteral("\033[>") + params_to_bytes(params)
		              + QByteArrayLiteral("m"), caps_);
		if (tty_out_ && raw_ok_ && caps_.modify_other_keys && !g_kbd_wanted
		    && !caps_.kbd_protocol && !g_mok_wanted) {
			g_mok_wanted = true;
			write_out(kMokOn);
		}
		return true;
	}
	if (final == 'u' && prefix.isEmpty() && !params.isEmpty()) {
		// The modifier parameter is the same 1 + bitmask every other key
		// here uses, so it is read by the same helper. Super, hyper, meta,
		// caps lock and num lock occupy the higher bits and are dropped:
		// KeyEvent has three modifiers and there is nowhere honest to put a
		// fourth.
		KeyEvent k;
		apply_key_modifiers(k, param(1, 1));
		const int code = params[0];
		// WHERE THE KEY IS: flag 4's base-layout key, the code's third
		// sub-field (`code:shifted:base`), or the code itself where none was
		// sent -- which is the US layout's own key on a US keyboard.
		{
			const int base = csi_field(0, 2, 0);
			k.native_scan_code = x11_keycode_of_character(uint(base ? base : code));
		}
		// THE PROTOCOL'S OWN KEYS, from 57344: the keypad, the modifiers,
		// the media keys, F13 up. Flag 8 sends them, which qtty asks for only
		// with releases; they were dropped, so a widget reading held keys
		// never saw a keypad digit or a Shift go down.
		if (code >= 0xe000 && code < 0xf900) {
			const KittyKey fk = kitty_functional_key(code);
			if (!fk.qt_key) return true;                       // consumed
			k.qt_key = fk.qt_key;
			k.native_scan_code = fk.x11;
			if (fk.text && !k.ctrl && !k.alt) k.text = QString(QChar(fk.text));
			send_key(k);
			return true;
		}
		// The keys that have a legacy encoding AND an ambiguity worth
		// removing. Escape is the whole point of the disambiguating flag:
		// without the protocol a lone ESC and the start of a sequence are
		// the same byte, which is why every terminal program waits on a
		// timer to tell them apart.
		switch (code) {
		case 27:  k.qt_key = Qt::Key_Escape; break;
		case 13:  k.qt_key = Qt::Key_Return; break;
		case 9:   k.qt_key = Qt::Key_Tab; break;
		case 127: k.qt_key = Qt::Key_Backspace; break;
		default: {
			// Control codes, DEL's C1 neighbours, surrogates and the
			// protocol's private-use block (57344 up: the keypad, media
			// keys, and the modifier keys themselves, which flag 8 reports
			// on their own) have nothing to deliver.
			if (code < 0x20 || (code >= 0x7f && code < 0xa0)
			    || (code >= 0xd800 && code < 0xe000)
			    || (code >= 0xe000 && code < 0xf900) || code > 0x10ffff)
				return true;                               // consumed
			// Qt's key code for a printable is the character uppercased --
			// the ASCII value for the ASCII range -- so no table is needed
			// and none can go stale. A release needs it: it carries no
			// text, so the key code is all that ties it to its press.
			k.qt_key = code == ' ' ? int(Qt::Key_Space)
			                       : int(QChar::toUpper(uint(code)));
			// xterm's modifyOtherKeys has no second field and sends the
			// shifted character as the key.
			if (k.shift) {
				const int with = csi_field(0, 1, g_kbd_wanted ? 0 : code);
				if (with > 0x20 && with <= 0x10ffff)
					k.shifted_key = int(QChar::toUpper(uint(with)));
			}
			// THE TYPED TEXT, flag 16's third parameter, codepoints joined
			// by ':'. It is pushed only with releases on, and is what makes
			// a printable in this form safe to deliver: the key code is the
			// UNSHIFTED key, so without it Shift+A could only become "a".
			// Shift is then cleared, because the legacy road delivers a
			// shifted letter as its text with no shift bit and a quit key
			// spelled as text compares the bit (InputRouter::on_key()).
			for (int j = 0; j < 8 && 2 < csi_fields_.size()
			                && j < csi_fields_[2].size(); ++j) {
				const uint c = uint(csi_fields_[2][j]);
				if (c < 0x20 || (c >= 0x7f && c < 0xa0) || c > 0x10ffff
				    || (c >= 0xd800 && c < 0xe000))
					continue;
				const char32_t u = char32_t(c);
				k.text += QString::fromUcs4(&u, 1);
			}
			if (!k.text.isEmpty() && !k.ctrl && !k.alt) k.shift = false;
			// A PRESS WITH NO TEXT IS A PRINTABLE ONLY AS PART OF A CHORD,
			// and that is a limit rather than an oversight: with the
			// disambiguating flag alone a plain or shift-only printable
			// still arrives as its own bytes, so nothing is lost by
			// declining the CSI u form -- and what is gained is the chord a
			// control byte cannot express. A release or a repeat has no
			// text by definition and is delivered for its key code.
			if (event_type == 1 && k.text.isEmpty() && !k.ctrl && !k.alt)
				return true;                               // plain text path
			break;
		}
		}
		send_key(k);
		return true;
	}
	// Device attributes. The reply to our own fence, and unsolicited from
	// some terminals at startup; either way it is not a key.
	if (final == 'c') {
		scan_caps(QByteArrayLiteral("\033[") + prefix + params_to_bytes(params)
		              + QByteArrayLiteral("c"), caps_);
		learn_usual();
		// DA1 names sixel, and some terminals send it unasked at startup --
		// which is to say after the constructor has already negotiated. The
		// string branch carries the argument.
		if (renegotiate()) redraw();
		return true;
	}

	// A named key and the modifier parameter it came with, for the eighteen
	// CSI <n>~ rows: twelve function keys and the six navigation keys that
	// used to be written out with their three modifier flags as false. It
	// takes the parameter as the terminal sent it and leaves the arithmetic
	// to apply_key_modifiers(), so there is one place that knows the
	// encoding rather than one per row.
	const auto emit_key = [&](int key, int value) {
		KeyEvent k;
		k.qt_key = key;
		apply_key_modifiers(k, value);
		send_key(k);
	};

	if (final == '~') {
		// modifyOtherKeys: CSI 27 ; <modifiers> ; <code> ~ is the key
		// <code> with those modifiers, which is what CSI <code> ; <modifiers>
		// u says in the kitty protocol -- so it is read by that branch, its
		// fields rewritten to that shape. A chord with no Ctrl or Alt in it
		// is its character, typed: Shift+Space is a space.
		if (param(0, 0) == 27 && params.size() >= 3) {
			const int mods = param(1, 1), code = param(2, 0);
			if (code <= 0) return true;
			if (((mods - 1) & 6) == 0 && code >= 0x20 && code != 0x7f
			    && code <= 0x10ffff && !(code >= 0xd800 && code < 0xe000)) {
				KeyEvent k;
				const char32_t u = char32_t(code);
				k.text = QString::fromUcs4(&u, 1);
				k.native_scan_code = 0;
				send_key(k);
				return true;
			}
			csi_fields_ = {{code}, {mods}};
			return dispatch_csi(QByteArray(), QVector<int>{code, mods},
			                    QByteArray(), 'u');
		}
		switch (param(0, 0)) {
		case 200:
			in_paste_ = true;
			paste_.clear();
			paste_refused_ = false;
			return true;
		case 201:
			// A CLOSE WITH NO OPEN DELIVERS NOTHING, and this branch used to
			// deliver an empty paste for one: it never consulted in_paste_,
			// although that flag exists to say whether a paste is running.
			// An application sees on_paste("") and does whatever it does
			// with a paste of nothing -- a cleared selection, an undo entry
			// for an edit that did not happen.
			//
			// It matters more since the handover fix, which is how it was
			// found. The input a terminal sends after giving the screen back
			// is exactly the close of the paste that was interrupted, and
			// 8.413 drops what had accumulated -- so that close now arrives
			// at a decoder holding nothing, which is this case rather than a
			// hypothetical one. Measured there: one paste event carrying the
			// empty string.
			if (!in_paste_) return true;
			in_paste_ = false;
			// Refused pastes deliver nothing, and say so. A qWarning for
			// the reason the clipboard refusal gives: setup() holds
			// diagnostics back while qtty owns the terminal and flushes
			// them when it gives it back, so this reaches the user instead
			// of landing in the middle of a frame.
			if (paste_refused_) {
				qCWarning(lc_terminal, "qtty: a paste over the %d byte limit was refused"
				         " -- nothing was delivered", kPasteMaxBytes);
				paste_refused_ = false;
				paste_.clear();
				return true;
			}
			sink_->on_paste(QString::fromUtf8(paste_));
			paste_.clear();
			return true;
		case 1: case 7:  emit_key(Qt::Key_Home, param(1, 1)); return true;
		case 2:          emit_key(Qt::Key_Insert, param(1, 1)); return true;
		case 3:          emit_key(Qt::Key_Delete, param(1, 1)); return true;
		case 4: case 8:  emit_key(Qt::Key_End, param(1, 1)); return true;
		case 5:          emit_key(Qt::Key_PageUp, param(1, 1)); return true;
		case 6:          emit_key(Qt::Key_PageDown, param(1, 1)); return true;
		// The function keys, in the numbering every terminal since the VT220
		// has used. The gaps are real and are not typos: 16, 22 and 25 were
		// never assigned. F1 to F4 usually arrive as SS3 instead -- see the
		// ESC O branch -- but xterm sends this form under some settings and
		// the linux console sends 11 to 14 always.
		case 11: emit_key(Qt::Key_F1,  param(1, 1)); return true;
		case 12: emit_key(Qt::Key_F2,  param(1, 1)); return true;
		case 13: emit_key(Qt::Key_F3,  param(1, 1)); return true;
		case 14: emit_key(Qt::Key_F4,  param(1, 1)); return true;
		case 15: emit_key(Qt::Key_F5,  param(1, 1)); return true;
		case 17: emit_key(Qt::Key_F6,  param(1, 1)); return true;
		case 18: emit_key(Qt::Key_F7,  param(1, 1)); return true;
		case 19: emit_key(Qt::Key_F8,  param(1, 1)); return true;
		case 20: emit_key(Qt::Key_F9,  param(1, 1)); return true;
		case 21: emit_key(Qt::Key_F10, param(1, 1)); return true;
		case 23: emit_key(Qt::Key_F11, param(1, 1)); return true;
		case 24: emit_key(Qt::Key_F12, param(1, 1)); return true;
		// HELP AND MENU, the two rows after F12 in the same DEC numbering
		// -- xterm's ctlseqs(1) gives Help as CSI 28~ and Menu as CSI 29~,
		// in the table that also gives Find as CSI 1~ and Next as CSI 6~,
		// every one of which is already decoded above.
		//
		// Menu is the one that was costing something. InputRouter opens a
		// context menu for Qt::Key_Menu, the suite asserts that it does,
		// and qtty-replay can send the key -- so the keyboard route to a
		// context menu was wired at every layer except the one bytes
		// arrive at, which in a library whose own document is called
		// keyboard-first is the layer that matters.
		//
		// Help comes with it rather than after it. It is the neighbouring
		// row of the same table from the same source, and adding one of a
		// pair while leaving the other is how a table ends up with the gap
		// this change exists to close. Nothing in qtty consumes
		// Qt::Key_Help, and that is not this decoder's business: its job
		// is to deliver the key the terminal sent to whatever the
		// application does with it.
		case 28: emit_key(Qt::Key_Help, param(1, 1)); return true;
		case 29: emit_key(Qt::Key_Menu, param(1, 1)); return true;
		default:         return true;             // consumed, unmapped
		}
	}

	// Focus reporting (1004): the user has switched terminal window or tab,
	// or come back to this one.
	//
	// THIS COMMENT USED TO SAY "a TUI dims its selection when the terminal
	// loses focus, the way a desktop window does", and half of that was
	// wrong -- which mattered, because it was the only statement of what
	// the sequence was for and the sink below discarded it for as long as
	// nobody checked. Measured under xcb on a real display, deactivating a
	// window leaves QLineEdit::hasSelectedText() at 1 and clears
	// State_HasFocus: a desktop window keeps its selection and loses its
	// FOCUS indication. 8.251 carries the numbers and the fix.
	if (final == 'I') { sink_->on_focus_change(true);  return true; }
	if (final == 'O') { sink_->on_focus_change(false); return true; }

	// A KEY NEVER CARRIES A PREFIX, and the table below has to say so now
	// that it answers to P, Q, R and S. Those three letters are finals
	// other things reply with -- XTSMGRAPHICS answers CSI ? <n> ; <n> ; <n> S
	// -- and a reply reaching a switch that reads only the final byte is a
	// keypress nobody made. Nothing here asks for one today, which is why
	// this is a guard rather than a fix: the four rows are what make an
	// unsolicited reply reachable, so the guard belongs to the same change.
	if (!prefix.isEmpty()) return true;           // consumed, not a key

	KeyEvent k;
	switch (final) {
	case 'A': k.qt_key = Qt::Key_Up; break;
	case 'B': k.qt_key = Qt::Key_Down; break;
	case 'C': k.qt_key = Qt::Key_Right; break;
	case 'D': k.qt_key = Qt::Key_Left; break;
	case 'H': k.qt_key = Qt::Key_Home; break;
	case 'F': k.qt_key = Qt::Key_End; break;
	case 'Z': k.qt_key = Qt::Key_Tab; k.shift = true; break;
	// F1 TO F4 WITH A MODIFIER, which is the only form they take: plain F1
	// is SS3 P and Shift+F1 is CSI 1;2P, so the four keys live in the SS3
	// table for their unmodified form and here for every other. Missing
	// from this copy, the whole modified set was consumed and delivered
	// nothing -- terminfo's kf13 through kf48 for xterm, foot, alacritty
	// and tmux, which is one convention rather than four witnesses.
	case 'P': k.qt_key = Qt::Key_F1; break;
	case 'Q': k.qt_key = Qt::Key_F2; break;
	case 'R': k.qt_key = Qt::Key_F3; break;
	case 'S': k.qt_key = Qt::Key_F4; break;
	default:  return true;                        // consumed, unmapped
	}
	// xterm reports modifiers as a second parameter, 1 + a bitmask.
	apply_key_modifiers(k, param(1, 1));
	send_key(k);
	return true;
}

static constexpr int kUnclaimedMax = 64 * 1024;

// OSC, DCS, APC, PM and SOS, after an ESC. strchr() finds the NUL that ends its
// string as well, which is Ctrl+Space.
static bool opens_string(char c) { return c != 0 && strchr("]P_^X", c); }

// A byte of the C0 set or DEL, which a terminal sends for the keys that had one.
static KeyEvent control_key(unsigned char c) {
	KeyEvent k;
	if (c == '\r' || c == '\n')       k.qt_key = Qt::Key_Return;
	else if (c == 0x7f || c == 0x08)  k.qt_key = Qt::Key_Backspace;
	else if (c == '\t')               k.qt_key = Qt::Key_Tab;
	else {
		// ^A to ^Z and the four after it; NUL is ^@ and Ctrl+Space alike, of
		// which people type the second.
		k.qt_key = c ? Qt::Key_A + (c - 1) : int(Qt::Key_Space);
		k.ctrl = true;
	}
	return k;
}

bool AnsiBackend::decode_one() {
	// Kept until there is somebody to take it. The window's first show runs
	// between the two, and a slow one was long enough for a terminal's late
	// answer to begin here: its first part was dropped and the rest typed
	// into the field with the focus, as was all but the end of what a person
	// typed meanwhile.
	if (!sink_) {
		if (pending_.size() > kUnclaimedMax) {
			qCWarning(lc_terminal, "%d bytes of input with no window to take them,"
			          " dropped", int(pending_.size()));
			pending_.clear();
		}
		return false;
	}
	const unsigned char c = pending_[0];

	// Inside a bracketed paste every byte is content until the closing CSI,
	// including bytes that would otherwise be keys. That is the whole point of
	// the mode: a newline in pasted text is text, not Return.
	if (in_paste_) {
		// WAIT FOR THE BYTE AFTER AN ESC, which the branch below used to
		// require rather than wait for -- so an ESC arriving alone fell
		// through to the plain-byte path, was appended to the paste as
		// text, and the `[201~` behind it arrived as plain bytes too. The
		// paste then never ended and every key after it was swallowed into
		// a paste nobody would receive: measured, a marker split at its ESC
		// delivered no paste at all and took the two checks after it down
		// with it, because the decoder was still in paste mode.
		//
		// The non-paste escape path has always waited -- `if
		// (pending_.size() < 2) return false;` -- and a read boundary
		// between ESC and `[` is as ordinary as the one the UTF-8 path
		// below is commented for. A terminal splits input at any byte.
		if (c == 0x1b && pending_.size() < 2) return false;
		if (c == 0x1b && pending_[1] == '[') {
			QByteArray prefix, inter; QVector<int> params; char final = 0;
			const int n = parse_csi(prefix, params, inter, final);
			if (n < 0) return false;              // wait for the rest
			// A zero would append nothing and remove nothing, which is the
			// one way this loop could spin, so it drops the opener.
			//
			// NOT the over-the-cap case, which this comment used to call it
			// and which cost an hour of reading the wrong branch: that is
			// the STRING parser's convention. parse_csi() says over the cap
			// by returning the whole buffered length with `final` at 0, so
			// it arrives at the `pending_.remove(0, n)` below like any other
			// consumed run. Nothing in parse_csi() returns 0 at all -- every
			// path returns -1, a length of at least three, or the buffer --
			// so this is a guard against a value it does not produce.
			if (n == 0) { pending_.remove(0, 1); return true; }
			if (final == '~' && !params.isEmpty() && params[0] == 201) {
				pending_.remove(0, n);
				return dispatch_csi(prefix, params, inter, final);
			}
			paste_.append(pending_.left(n));      // an escape inside the paste
			pending_.remove(0, n);
			return true;
		}
		// Bounded, and the refusal HOLDS paste mode. Leaving it here would
		// hand the rest of the paste to the key decoder, so a refused paste
		// would arrive as thousands of keystrokes -- worse than losing it.
		// The bytes are consumed and dropped until the end marker.
		if (paste_refused_ || paste_.size() >= kPasteMaxBytes) {
			if (!paste_refused_) {
				paste_refused_ = true;
				paste_.clear();          // give the memory back now
				paste_.squeeze();
			}
			// DISCARDED IN BULK, not a byte at a time. Every byte here is
			// going nowhere, and `pending_.remove(0, 1)` shifts the rest of
			// the buffer to drop one of them -- so refusing a paste cost
			// more per byte than accepting it, which is the wrong way round
			// for the case that exists to stop a hostile stream.
			//
			// Everything up to the next ESC can go at once: the only thing
			// the refused path still has to find is the CSI 201~ that ends
			// the paste, and that begins with one. An ESC inside the
			// discarded body is handled by the branch above, which parses
			// it and appends it to `paste_` -- appends that this flag makes
			// into nothing.
			const int esc = pending_.indexOf('\033');
			pending_.remove(0, esc < 0 ? pending_.size() : qMax(1, esc));
			return true;
		}
		paste_.append(char(c));
		pending_.remove(0, 1);
		return true;
	}

	// THE POINTER'S MOVE BEFORE THE KEY AFTER IT, whatever the key's spelling:
	// only a CSI saw to it, so over a slow link, or in a busy program, Enter
	// typed at the menu item the pointer had just reached took the one it had
	// left. One thing a turn, since the move's handler reads input too and
	// may have taken what is pending here.
	const auto a_key = [this] {
		return pending_.at(0) != 0x1b
		    || (pending_.size() > 1 && pending_[1] != '['
		        && !opens_string(pending_[1]));
	};
	if (moved_to_ && a_key()) {
		deliver_move();
		return true;
	}

	if (c == 0x1b) {                              // ESC sequences
		if (pending_.size() < 2) return false;
		if (pending_[1] == '[') {
			QByteArray prefix, inter; QVector<int> params; char final = 0;
			const int n = parse_csi(prefix, params, inter, final);
			if (n < 0) return false;              // still arriving
			// UNREACHABLE, and said so rather than removed: parse_csi
			// never returns 0. Its returns are -1, j (at least 2, as its
			// own comment states), i + 1, j + 1, and pending_.size() for
			// over the cap -- where parse_string_sequence returns 0
			// instead, documented there as "0 asks the caller to drop".
			// So the two parsers use different conventions for the same
			// condition and this arm carries the OTHER one's. "See above"
			// implies a parity that is not there.
			//
			// Kept because it is the correct handling if parse_csi ever
			// adopts that convention, and because branch coverage names it
			// every time: the note is cheaper than the next chase.
			if (n == 0) { pending_.remove(0, 1); return true; }  // see above
			pending_.remove(0, n);
			// Malformed, per parse_csi: consumed and dropped rather than
			// dispatched. Reported as progress, because progress is what it
			// is -- the alternative is the wedge this replaced.
			if (final == 0) return true;
			return dispatch_csi(prefix, params, inter, final);
		}
		// A string sequence -- OSC, DCS, APC, PM, SOS. Consumed and offered
		// to the capability parser, never turned into keys. The terminal's
		// answers to caps_query() come back here, and so does anything it
		// reports unasked.
		if (opens_string(pending_[1])) {
			const int n = parse_string_sequence();
			if (n < 0) return false;              // still arriving
			if (n == 0) { pending_.remove(0, 1); return true; }   // over the cap
			// What the ground was, so that a reply which moves it can be
			// told from the many that do not. Compared as the PAIR
			// capabilities() publishes rather than on caps_.bg_known and six
			// bytes: the comparison then asks the same question an
			// application would, and a terminal that re-answers with the
			// colour it already gave -- which is every handover on a
			// terminal whose theme did not change -- is correctly no news.
			const QColor was_fg = reported_fg(), was_bg = reported_bg();
			// And the palette, which is a second answer arriving down the
			// same wire and had no effect at all: scan_osc4() writes into
			// caps_.palette16 and set_terminal_palette() had one caller, the
			// constructor. So an OSC 4 reply mid-run was parsed and
			// published nowhere -- the ground's half-applied shape, one
			// store along, and total rather than partial.
			const QVector<QRgb> was_palette = caps_.palette16;
			// A picture's answer, which is not a capability: an `i=32;OK`
			// for the 32nd picture read as the zlib answer would switch
			// compression on for a terminal that refused it.
			if (take_picture_answer(pending_.left(n))) {
				pending_.remove(0, n);
				return true;
			}
			if (take_notification_report(pending_.left(n))) {
				pending_.remove(0, n);
				return true;
			}
			scan_caps(pending_.left(n), caps_);
			pending_.remove(0, n);
			bool colors_moved = false;
			if (caps_.palette16 != was_palette) {
				publish_palette();
				colors_moved = true;
			}
			if (reported_fg() != was_fg || reported_bg() != was_bg) {
				colors_moved = true;
				// The global store, which is the half nothing updated.
				// capabilities() recomputes from caps_ on every call, so an
				// application saw the new ground immediately while
				// Color::luminance() went on answering from the pair the
				// constructor published -- one fact with two readers, one of
				// which moved. The symptom is section 6's contrast check
				// measuring a terminal that is no longer there, which it
				// reports as violations in the application's colours.
				publish_ground();
				// And every upload, for the reason a changed cell size
				// forgets them: the software-composite tier rasterises
				// against the ground before uploading, and ImageEncodeKey
				// does not carry it -- so a picture composited against the
				// old background is a cache hit for ever.
				forget_uploads();
				last_pixel_size_ = QSize();
			}
			// AND A FRAME, because a publication nobody draws is a fix
			// sitting in a variable. Every reader above resolves at
			// frame time -- a Default cell's colour, a translucent
			// pixel's composite, the kept pixel buffer's fill -- so the
			// screen goes on showing the old ground until something
			// unrelated repaints, and a theme toggled while an idle
			// program is on screen has nothing unrelated coming.
			//
			// redraw() is the call that exists for this (8.318), and
			// 8.516 set the precedent from the other direction: a late
			// font change ends the same way, cw and ch being the other
			// thing every cell resolves through. It resets prev_ so the
			// next frame is whole, which is required rather than
			// thorough -- the CELLS have not changed, so a diff against
			// the previous frame is empty and present() would write
			// nothing at all.
			//
			// Guarded on the colours having MOVED, so a terminal that
			// re-answers a handover with the scheme it already gave --
			// which is every handover on a terminal nobody retuned --
			// costs nothing.
			// AND THE NEGOTIATED ANSWERS, which are derived from the same
			// caps_ this reply just changed. A tcap reply names truecolor
			// and a kitty APC reply names the graphics tier, and both were
			// recorded and ignored: the two were computed once in the
			// constructor. The symptom of each is a terminal drawn WORSE
			// than it can be -- 256-colour SGR on a truecolour terminal,
			// or the mosaic on one that holds pictures.
			if (colors_moved || renegotiate()) redraw();
			return true;
		}
		// SS3: ESC O <final>. F1 to F4 arrive this way from xterm and from
		// most of what imitates it, and the cursor keys do too when the
		// terminal is in APPLICATION mode -- which a full-screen program can
		// put it in without qtty asking.
		//
		// It had to go in front of the Alt branch below, and that is the
		// whole of why these keys were worse than missing: ESC O P fell
		// through to "Alt held with the character O", so pressing F1
		// delivered Alt-O to the application. An unmapped key is silence; a
		// MIS-mapped one fires somebody's menu.
		if (pending_[1] == 'O') {
			if (pending_.size() < 3) return false;      // still arriving
			KeyEvent k;
			switch (pending_[2]) {
			case 'P': k.qt_key = Qt::Key_F1; break;
			case 'Q': k.qt_key = Qt::Key_F2; break;
			case 'R': k.qt_key = Qt::Key_F3; break;
			case 'S': k.qt_key = Qt::Key_F4; break;
			case 'A': k.qt_key = Qt::Key_Up; break;
			case 'B': k.qt_key = Qt::Key_Down; break;
			case 'C': k.qt_key = Qt::Key_Right; break;
			case 'D': k.qt_key = Qt::Key_Left; break;
			case 'H': k.qt_key = Qt::Key_Home; break;
			case 'F': k.qt_key = Qt::Key_End; break;
			// THE NUMERIC KEYPAD, which arrives here too and was being
			// dropped. In application keypad mode every key on it is an
			// SS3, and the default below consumed them without producing
			// anything -- so the whole keypad, Enter included, was
			// silently dead. Not a hypothetical state: qtty's entry
			// sequence does not reset the mode, so a program the
			// application shells out to can set it (vi does) and leave it
			// set by dying, and the keypad is then dead for the rest of
			// the session with nothing to say why.
			//
			// Decoded rather than reset, which is the choice worth
			// recording. Writing DECKPNM into the entry string would make
			// the mode go away and would also be this library insisting
			// on one of the two states a terminal may legitimately be in,
			// clobbering a user who set the other deliberately. Handling
			// both costs a dozen lines and cannot take anything away.
			//
			// Enter gets a key and the rest get TEXT, which is this
			// decoder's own rule a few lines below: a named key carries
			// qt_key, a character carries text. So a keypad 5 reaches a
			// field as the character 5, indistinguishable from the one on
			// the main keyboard, which is what somebody typing a number
			// into a form means by it.
			case 'M': k.qt_key = Qt::Key_Enter; break;
			case 'p': case 'q': case 'r': case 's': case 't':
			case 'u': case 'v': case 'w': case 'x': case 'y':
				k.text = QString(QChar('0' + (pending_[2] - 'p')));
				break;
			case 'j': k.text = QStringLiteral("*"); break;
			case 'k': k.text = QStringLiteral("+"); break;
			case 'l': k.text = QStringLiteral(","); break;
			case 'm': k.text = QStringLiteral("-"); break;
			case 'n': k.text = QStringLiteral("."); break;
			case 'o': k.text = QStringLiteral("/"); break;
			case 'X': k.text = QStringLiteral("="); break;
			default:  pending_.remove(0, 3); return true;   // consumed
			}
			pending_.remove(0, 3);
			sink_->on_key(k);
			return true;
		}
		// UNREACHABLE, measured and said so. The top of this same block
		// already returned for a buffer under two bytes, and every removal
		// between there and here is followed by a return -- so nothing
		// arrives with fewer. Instrumented across the whole suite: zero
		// reaches in 2439 checks.
		//
		// Kept for the reason 8.556 and 8.568 keep theirs: it is the right
		// guard if the block above it ever grows a path that falls through,
		// and branch coverage names it every time otherwise.
		if (pending_.size() < 2) return false;
		// Escape pressed twice, which is the commonest way of being sure a
		// dialog closes. It fell through to the Alt branch below and arrived
		// as "Alt held with an escape character", which no widget handles --
		// so pressing Escape twice delivered nothing, twice.
		//
		// One byte consumed, not two: the second ESC is left pending and is
		// either the start of a sequence still arriving or another Escape
		// when its own window closes. The cost is Alt-Escape, which this
		// decoder can no longer express -- an ambiguous chord almost nothing
		// binds, traded for the key every dialog in both surveyed
		// applications uses.
		if (static_cast<unsigned char>(pending_[1]) == 0x1b) {
			pending_.remove(0, 1);
			sink_->on_key({Qt::Key_Escape, QString(), false, false, false});
			return true;
		}
		// Alt-<char>, and the character may be multi-byte for the same reason
		// the plain path below handles: ESC then a UTF-8 lead byte is Alt held
		// with a non-ASCII key. Decoded as a sequence rather than as one byte,
		// which is what made the plain path wrong.
		// Through utf8_span(), which is the one copy of this: a malformed
		// lead after the ESC used to be taken on trust, so Alt with a
		// garbled byte ate whatever followed -- measured, ESC 0xC3 ESC [ A
		// gave three keys where one was sent.
		//
		// A lead that is not one leaves the ESC as an Escape and the byte to
		// the plain path, which drops it. That is the ESC-ESC rule above
		// applied to a second unusable second byte: the user did send an
		// escape, and nothing here can say what the rest was meant to be.
		const int span = utf8_span(pending_, 1);
		if (span < 0) return false;                       // still arriving
		if (span == 0) {
			pending_.remove(0, 1);
			sink_->on_key({Qt::Key_Escape, QString(), false, false, false});
			return true;
		}
		const int len = span;
		const unsigned char second = pending_[1];
		const bool control = second < 0x20 || second == 0x7f;
		KeyEvent k = control ? control_key(second) : KeyEvent();
		k.alt = true;
		if (!control) k.text = QString::fromUtf8(pending_.mid(1, len));
		pending_.remove(0, 1 + len);
		sink_->on_key(k);
		return true;
	}

	// A byte with the high bit set opens a UTF-8 sequence, and the whole
	// sequence is one character. It used to become QString(QChar(c)), which is
	// Latin-1 for one byte: typing an e-acute sent 0xC3 0xA9 and produced two
	// key events carrying two wrong characters, and a CJK character produced
	// three. Every non-ASCII keystroke was corrupted, in a library whose cell
	// model is built on grapheme clusters -- the input path could not deliver
	// even one.
	//
	// Incomplete sequences wait, exactly as a half-arrived CSI does: a
	// terminal splits input at any byte, and a read() boundary in the middle
	// of a character is ordinary rather than exceptional.
	if (c >= 0x80) {
		// Through utf8_span() as the Alt path above does, so the framing
		// rule has one implementation rather than two that drift.
		const int len = utf8_span(pending_, 0);
		if (len < 0) return false;                    // still arriving
		if (len == 0) {
			// A continuation byte with no lead, an invalid lead, or a lead
			// whose continuations are not continuations. Dropped rather than
			// delivered: it is not a character, and passing it on as Latin-1
			// is what this replaced. Only the lead goes -- consuming what
			// follows is what ate an escape sequence behind it.
			pending_.remove(0, 1);
			return true;
		}
		const QByteArray seq = pending_.left(len);
		pending_.remove(0, len);
		KeyEvent utf8;
		utf8.qt_key = 0;
		utf8.text = QString::fromUtf8(seq);
		sink_->on_key(utf8);
		return true;
	}

	pending_.remove(0, 1);
	KeyEvent k;
	if (c < 0x20 || c == 0x7f) k = control_key(c);
	// Space carries its key as well as its text, and every other printable its
	// text alone: the router gives those the key a desktop would name, where
	// what a letter may do to a shortcut is arbitrated (desktop_key()).
	else if (c == ' ') { k.qt_key = Qt::Key_Space; k.text = QStringLiteral(" "); }
	else { k.qt_key = 0; k.text = QString(QChar(c)); }
	sink_->on_key(k);
	return true;
}

// ---- the clipboard going OUT ----------------------------------------------
//
// qtty decoded bracketed paste from the day the decoder was written, so text
// came IN and nothing ever went the other way: no OSC 52 anywhere in the tree,
// and a QClipboard write landing in Qt's in-process store and stopping there.
// Two surveyed applications copy to the clipboard -- twelve call sites in one,
// three in the other -- and neither could.
//
// The sequence is ESC ] 52 ; Pc ; <base64> ST, from xterm's ctlseqs under
// "Manipulate Selection Data". Pc names the selections; Pd is the data, and
// xterm's own text says that data which is neither base64 nor `?` CLEARS the
// selection -- which is why an empty copy is emitted rather than suppressed,
// an empty payload being the spelling for "there is nothing selected now".
//
// ST rather than BEL. Both are legal OSC terminators and both were measured to
// round-trip through tmux 3.5a into xterm 398, so the tie is broken by what
// this file already does: caps_query() writes ST for OSC 11 and OSC 4.
//
// NOT wrapped for tmux, unlike the graphics queries. tmux implements OSC 52
// itself -- `set-clipboard`, keyed off the Ms terminfo extension -- so wrapping
// would go past the thing that already handles it and would need
// allow-passthrough besides. Measured end to end: an unwrapped OSC 52 written
// inside tmux 3.5a arrives in an outer xterm 398 byte for byte.
namespace {

// The largest copy qtty will attempt, in bytes of UTF-8.
//
// This is a bound on what qtty puts on the wire, NOT a promise that a copy
// under it arrives -- no terminal reports what it stored and there is nothing
// to ask, so every OSC 52 is fire-and-forget. What the number is, precisely,
// is the largest payload confirmed intact end to end in this workspace, which
// is a TESTED bound rather than a discovered cap: raising it means extending
// the sweep, not re-reading this comment.
//
// Measured 2026-09-06, in each case decoded back and compared:
//
//   xterm 398 (Xvfb), written and read back with OSC 52 ; c ; ?
//                                        exact at 200,000 bytes
//   tmux 3.5a, set-clipboard on, stored   exact at 500,000 bytes
//   tmux 3.5a forwarded into xterm 398    exact at 200,000 bytes
//
// So nothing measured to work is refused. The reason a bound exists at all is
// the other end of the same sweep: kitty 0.41.1 caps at `clipboard_max_size`,
// 512 MiB by default, and past it TRUNCATES -- clipboard.py logs "truncating"
// to kitty's own log, where the application will never see it. A copy that
// silently loses its tail is worse than one that is refused, because the user
// pastes it somewhere and finds out later.
//
// The 74,994-byte bound widely copied from older clipboard tooling -- the
// largest raw size whose base64 fits 100,000 -- was tested for deliberately
// and reproduced no cap in any of the three above, so it was not adopted.
const int kClipboardMaxBytes = 200000;


// How long an unaccompanied ESC waits. See escape_flush_ms().
const int kEscapeFlushMs = 50;

} // namespace

int AnsiBackend::clipboard_limit() { return kClipboardMaxBytes; }
int AnsiBackend::paste_limit() { return kPasteMaxBytes; }

bool AnsiBackend::write_clipboard(const QString &text, Selection sel) {
	// Gated on the terminal, and this is the line the tree already draws
	// rather than a new one: present() writes a frame to a pipe because
	// `qtty-replay --ansi > corpus` asks for exactly that, while resume()
	// writes the alternate-screen and reporting modes only to a terminal,
	// because setting a mode on something we do not own and cannot reset is
	// not ours to do. A clipboard write is the second kind twice over -- what
	// it changes is not even the stream, it is the user's system clipboard.
	//
	// And on active_, for the reason read_winch() already refuses to write a
	// geometry query while suspended: the terminal then belongs to whatever
	// the application shelled out to, and a burst of base64 arrives at that
	// editor as keystrokes.
	if (!tty_out_ || !active_) return false;

	const QByteArray utf8 = text.toUtf8();
	if (utf8.size() > kClipboardMaxBytes) {
		// Refused, and said so. A qWarning rather than silence because the
		// caller usually cannot tell: setup() holds diagnostics back while
		// qtty owns the terminal and flushes them when it gives it back, so
		// this arrives where the user can read it instead of landing in the
		// middle of a frame.
		qCWarning(lc_terminal, "qtty: clipboard copy of %lld bytes refused, over the %d byte"
		         " limit -- nothing was written",
		         static_cast<long long>(utf8.size()), kClipboardMaxBytes);
		return false;
	}

	QByteArray out = "\033]52;";
	// One selection per call. Pc accepts several and setting both would make
	// a copy silently replace PRIMARY too, so the next middle click pastes
	// something the user never selected.
	out += (sel == Selection::Primary) ? 'p' : 'c';
	out += ';';
	out += utf8.toBase64();
	out += "\033\\";
	write_out(out);
	// "False when nothing was written" is what the declaration promises, and
	// a copy that went into a broken descriptor is the clearest case of it.
	return !gone_;
}

// NOT gated on a capability, and the honest reason is that there is nothing to
// ask. OSC 52 has no query: xterm gates it on the `allowWindowOps` resource and
// is OFF by default, and while xterm 398 will answer XTQALLOWED (OSC 60) with
// the list of allowed features, that is one terminal's sequence and nothing
// else implements it. The nearest thing to a real signal is the `Ms` terminfo
// extension, which is what tmux itself keys `set-clipboard` off; asking for it
// would be one more name in caps_query()'s XTGETTCAP, and that lives in
// term_caps.cpp rather than here.
//
// So the decision falls to term_caps.h's asymmetry rule -- an unverifiable
// signal may only say YES -- and to what the two wrong answers cost. Measured
// 2026-09-06: GNU screen 4.09.01 does not implement OSC 52 at all, and driven
// on a pty of its own it SWALLOWED the whole sequence. Zero bytes of the
// payload reached its output. An OSC is a string sequence in ECMA-48, so a
// conformant parser consumes one it does not recognise, which is the same
// reasoning caps_query() already relies on to send a kitty APC blind.
//
// A wrong yes therefore costs nothing visible. A wrong no costs the whole
// feature, silently, on every terminal that would have worked.
//
// What follows from that is the OTHER half, and it is not qtty's to decide:
// whether a terminal lets an application reach the system clipboard is a
// security question its own configuration answers. xterm answers no by
// default. qtty asks; the terminal is entitled to refuse.
void AnsiBackend::watch_clipboard() {
	// A QGuiApplication is needed for there to be a clipboard at all, and the
	// backend is reachable without one -- `qtty-replay --ansi` drives it to
	// produce a byte stream and has no GUI.
	if (!qobject_cast<QGuiApplication *>(QCoreApplication::instance())) return;
	QClipboard *board = QGuiApplication::clipboard();
	if (!board) return;
	connect(board, &QClipboard::changed, this, [this](QClipboard::Mode mode) {
		// Clipboard only. PRIMARY cannot arrive here: measured under the
		// offscreen platform prepare_environment() pins, QClipboard
		// answers supportsSelection() false and refuses
		// setText(.., QClipboard::Selection) outright with "Data set on
		// unsupported clipboard mode" -- so the Selection half of Qt's API
		// is unreachable and write_clipboard() is the only way to it.
		if (mode != QClipboard::Clipboard) return;
		// ONLY when there is a text half to carry, and this is a data-loss
		// fix rather than a tidy-up. text() answers empty for a clipboard
		// holding an image or HTML alone, an OSC 52 with an empty payload
		// CLEARS the terminal's selection, and this watcher fires on every
		// change -- so a "Copy chart" button in an ordinary application
		// wiped whatever the user had on their clipboard, silently, with
		// nothing in the program having asked for a copy of text at all.
		// Measured on the wire: the sequence went out with a zero-length
		// payload, framed exactly like a real copy.
		//
		// The discrimination is Qt's own and is exact, measured under the
		// offscreen platform prepare_environment() pins:
		//
		//   setText("hello")     hasText 1   text/plain
		//   setText("")          hasText 1   text/plain      <- a deliberate
		//   setImage(...)        hasText 0   x-qt-image         empty copy
		//   setHtml(...)         hasText 0   text/html
		//   clear()              mimeData is null
		//
		// So hasText() separates "the application says the text is now
		// empty", which is a copy qtty can carry faithfully and does, from
		// "there is no text here", which it cannot represent and must not
		// guess at. A null mimeData() -- clear() -- is the second kind: the
		// application emptied ITS clipboard, and the terminal's is the
		// user's rather than the application's. Leaving what the user had
		// is the error that costs nothing; destroying it cannot be undone.
		//
		// write_clipboard() itself is unchanged and still writes an empty
		// payload when a caller passes one, because a caller that names the
		// selection and the text has said what it wants.
		const QMimeData *const held = QGuiApplication::clipboard()->mimeData();
		if (!held || !held->hasText()) return;
		// And not an echo of a paste this backend just delivered. The router
		// mirrors an arriving paste into QClipboard so that Ctrl+V inside the
		// application agrees with what the user pasted, and that write is a
		// clipboard change like any other -- so without this the text goes
		// straight back out as OSC 52.
		//
		// It is the middle-click case that makes this a data-loss fix rather
		// than a tidy-up: a middle click pastes the PRIMARY selection, the
		// clipboard holds something else, and echoing the paste replaces what
		// the user had with something they never copied. Same shape as the
		// image copy above, by a different route.
		//
		// The marker travels with the data, so a later copy of the same text
		// by the application carries none and goes out normally. See
		// backend.h, which names the format for an adopter's own backend.
		if (held->hasFormat(QLatin1String(terminal_paste_format()))) return;
		write_clipboard(QGuiApplication::clipboard()->text(),
		                Selection::Clipboard);
	});
}

// ---- a bare Escape ---------------------------------------------------------
//
// ESC prefixes every escape sequence, so a lone one is distinguishable only by
// a clock: decode_one() answered "still arriving" for a single ESC and waited
// for ever, and when a byte did turn up later it was read as Alt-<char>. Both
// surveyed applications close every dialog with Escape, and Qt::Key_Escape
// appeared nowhere in src/ or include/.
//
// 50 ms, and the number is a trade rather than a measurement of one thing.
// What was measured, 2026-09-06:
//
//   xterm 398 under Xvfb, metaSendsEscape on
//     Alt-a          ONE read() of two bytes, \033 a
//     Escape         ONE read() of one byte, \033
//
// so on a local terminal the two never need the clock at all -- the window
// exists for a link that splits them, and every millisecond of it is a
// millisecond Escape is late. The defaults other programs ship, measured on
// this machine rather than recalled: tmux 3.5a `escape-time` 10, ncurses
// ESCDELAY 1000, vim `ttimeoutlen` -1 falling back to `timeoutlen` 1000.
//
// 50 ms sits where it does for two reasons. It is design.md's own over-ssh
// frame budget (section 11: "16 ms local, 50 ms over ssh"), so an Escape
// resolves inside one frame of the slowest case this library designs for and
// cannot be perceived as lag. And it is five times tmux's 10 ms, which tmux
// can afford because it sits on the local pty of the terminal it is in, while
// qtty is routinely on the far end of an ssh link that can put a TCP boundary
// between the ESC and the letter after it.
//
// Overridable, in the shape and with the bounds QTTY_PROBE_MS already uses,
// because the one person who needs a different number is on a link nobody here
// can measure.
int escape_flush_ms() {
	if (const char *env = ::getenv("QTTY_ESCAPE_MS")) {
		const int v = ::atoi(env);
		if (v > 0 && v <= 60000) return v;
	}
	return kEscapeFlushMs;
}

void AnsiBackend::arm_escape_timer() {
	// Exactly one ESC and nothing behind it. A longer prefix -- ESC [ waiting
	// for its final, a half-arrived UTF-8 character -- is a sequence genuinely
	// in flight and keeps waiting as it always did; only the case where there
	// is nothing to distinguish is decided by the clock.
	//
	// And ESC with what opens a string, which is Alt+] or Alt+Shift+P as well.
	// Taken for a string it ate all that was typed until the next ESC. Its
	// window is longer: an answer of the terminal's cut there is typed.
	if (!sink_ || !cut_at_escape()) return;
	if (!escape_timer_) {
		escape_timer_ = new QTimer(this);
		escape_timer_->setSingleShot(true);
		connect(escape_timer_, &QTimer::timeout, this,
		        [this] { flush_lone_escape(); });
	}
	escape_timer_->start(escape_flush_ms() * (pending_.size() > 1 ? 4 : 1));
}

bool AnsiBackend::cut_at_escape() const {
	return !in_paste_ && !pending_.isEmpty() && pending_[0] == '\033'
	       && (pending_.size() == 1
	           || (pending_.size() == 2 && opens_string(pending_[1])));
}

void AnsiBackend::flush_lone_escape() {
	// Re-checked rather than assumed. A timer fires from the event loop, and
	// between arming and firing a read may have completed the sequence -- in
	// which case there is nothing here to deliver and the bytes have already
	// gone out as the key they spell.
	if (!sink_ || !cut_at_escape()) return;
	if (pending_.size() == 2) {
		KeyEvent k;
		k.alt = true;
		k.text = QString(QLatin1Char(pending_[1]));
		qCDebug(lc_terminal, "ESC %c with nothing after it is Alt and that key",
		        pending_.at(1));
		pending_.clear();
		sink_->on_key(k);
		return;
	}
	pending_.clear();
	// No text, following what decode_one() already does for Return, Tab and
	// Backspace: a named key carries its key and nothing else, and the plain
	// byte path there declines to put a control character in `text` anyway.
	sink_->on_key({Qt::Key_Escape, QString(), false, false, false});
}

} // namespace Qtty
