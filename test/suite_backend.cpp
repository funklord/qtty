// suite_backend -- the AnsiBackend escape decoder (section 5.1).
//
// The decoder had no test at all, which is how it kept a three-byte fixed-width
// CSI reader long after the runtime grew sinks for mouse, paste, resize and
// focus. Those sinks were implemented and never called: a terminal resize did
// nothing, and mouse input could not arrive from a real terminal at any point.
//
// Driving it needs no tty. The backend decodes from a buffer, so a recording
// sink plus a way to push bytes in exercises the real code path -- which is
// also the corpus shape doc/beerssh.md section 4 proposes sharing.
#include <termios.h>
#include <QProcess>
#include <qtty/qtty.h>
#include "src/backend/ansi/held_output.h"
#include "logged.h"
#include "src/qt_compat.h"
#include "src/backend/ansi/ansi_backend.h"
#include "src/backend/ansi/held_terminal.h"
#include "src/backend/ansi/term_caps.h"
#include "src/backend/ansi/scroll_settle.h"
#include "src/render/content_hash.h"
#include "src/graphics/sixel_rows.h"
#include <QtWidgets>
#include <QClipboard>
#include <cstdio>
#include <QEventLoop>
#include "page_table.h"
#include <functional>
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <poll.h>
#include <mutex>
#include <sys/ioctl.h>
#include <pty.h>
#include <fcntl.h>
#include <sys/prctl.h>
#include <csignal>
#include <sys/wait.h>
#include <sys/resource.h>
#include <atomic>
#include <chrono>
#include <thread>

using namespace Qtty;

// What Qt was told to say, kept rather than counted. A named function
// because qInstallMessageHandler takes a plain function pointer, so the
// text has to live in a file static either way -- the same reason
// suite_graphics keeps a counter that way.
//
// It exists because a diagnostic is the whole of what some failures give a
// user, and asserting that a call REFUSED leaves the sentence explaining
// why unwatched: a message that has stopped describing its own case fails
// silently, where a check that stopped firing would be noticed.
static QString g_said;
static void keep_message(QtMsgType, const QMessageLogContext &,
                         const QString &m) {
	g_said = m;
}

static int fails = 0;
// The failure carries the condition that was false, not only the sentence.
// A message that cannot separate the hypotheses it will generate guarantees
// the guessing: twice in one day an assertion here had to be diagnosed by
// adding a temporary print, which is the proof that what it printed was not
// enough. Named by the beerssh session, which paid two container runs and
// three wrong theories for the same lesson.
#define CHECK(c, m) do { if (c) printf("PASS: %s\n", m); \
                         else { printf("FAIL: %s\n      condition: %s\n", \
                                       m, #c); ++fails; } } while (0)

namespace {

struct Recorder : ITerminalEventSink {
	QVector<KeyEvent> keys;
	QVector<MouseEvent> mice;
	QStringList pastes;
	QVector<QSize> resizes;
	QVector<bool> focus;
	void on_key(const KeyEvent &k) override { keys.append(k); }
	void on_mouse(const MouseEvent &m) override { mice.append(m); }
	void on_paste(const QString &s) override { pastes.append(s); }
	void on_resize(QSize c) override { resizes.append(c); }
	void on_focus_change(bool f) override { focus.append(f); }
	int lost = 0;                        // the terminal went away
	void on_terminal_lost() override { ++lost; }
	void clear() { keys.clear(); mice.clear(); pastes.clear();
		           resizes.clear(); focus.clear(); lost = 0; }
};

// The backend reads from fd 0, so bytes are fed through a pipe made to be
// stdin. That drives read_input() and the decoder exactly as a terminal would,
// rather than reaching past them into a helper written for the test.
struct Feeder {
	int saved_stdin = -1, write_fd = -1;
	Feeder() {
		int fds[2];
		if (::pipe(fds) != 0) return;
		saved_stdin = ::dup(0);
		::dup2(fds[0], 0);
		::close(fds[0]);
		write_fd = fds[1];
	}
	~Feeder() {
		if (write_fd >= 0) ::close(write_fd);
		if (saved_stdin >= 0) { ::dup2(saved_stdin, 0); ::close(saved_stdin); }
	}
	void send(const QByteArray &bytes) const {
		const ssize_t n = ::write(write_fd, bytes.constData(), bytes.size());
		(void)n;
	}
};

// A real pseudo-terminal on fd 0 and 1, because the raw-mode path is gated on
// isatty() and the Feeder's pipe is not one -- so everything termios does was
// untestable, which is why nobody had noticed what it left switched on.
//
// posix_openpt and friends rather than openpty(), which lives in libutil and
// would put a link dependency in the test build for one fixture.
//
// STDIN ONLY. The first version put the pty on fd 1 as well, and stdout is
// where this suite prints: four of its own checks wrote their PASS lines into
// the pseudo-terminal and were never seen, while the count dropped by eleven
// and the run still said "OK". A fixture that swallows the output of the
// checks inside it is worse than no fixture -- it fails silently and looks
// like a pass. Only isatty(0) gates the raw-mode path being tested here.
struct Tty {
	int master = -1, slave = -1, saved_in = -1;
	Tty() {
		master = posix_openpt(O_RDWR | O_NOCTTY);
		if (master < 0) return;
		if (grantpt(master) != 0 || unlockpt(master) != 0) return;
		const char *name = ptsname(master);
		if (!name) return;
		slave = ::open(name, O_RDWR | O_NOCTTY);
		if (slave < 0) return;
		saved_in = ::dup(0);
		::dup2(slave, 0);
	}
	bool ok() const { return slave >= 0; }
	~Tty() {
		if (saved_in >= 0) { ::dup2(saved_in, 0); ::close(saved_in); }
		if (slave >= 0) ::close(slave);
		if (master >= 0) ::close(master);
	}
};

// Runs `body` in a forked child whose fd 2 -- and fd 0 and 1 too when `screen`
// is set -- is a pseudo-terminal, and returns everything the child wrote to it.
// The child is not expected to come back: `body` aborts, and the _exit after
// it covers the case where it does not.
//
// A forked child is the only seat from which a fatal message can be watched.
// qFatal() aborts the process that prints it, so nothing inside this binary
// can assert what it said -- and the deferring handler holds messages only
// while isatty(2), so a pipe would exercise the one branch that was never
// broken.
//
// Bounded three ways, because a child that hangs would hang the suite: no core
// file, or every run of these checks leaves one behind; the parent waits a
// bounded time before SIGKILL, scaled for valgrind below; and the read stops
// at the first short read of a non-blocking master.
// `late` is written to the terminal AFTER the child is running, roughly
// `late_ms` milliseconds in, which is the one thing `preload` cannot express.
// A preload is already in the pty when the child starts, so collect_caps()
// reads it in the same breath as the fence and scans both -- and a reply that
// arrives after the negotiation has returned is a case this suite could not
// stage at all. 8.527 recorded that as the reason a defect went unfixed.
//
// The parent is awake for it: the wait loop below polls waitpid() every
// millisecond, so the write costs a comparison per iteration and happens
// whether or not the child is ready. A child that exits before it never sees
// it, which is the caller's problem to avoid by staying alive.
QByteArray fatal_child(bool screen, const std::function<void()> &body,
                       const QByteArray &preload = QByteArray(),
                       bool *stopped = nullptr, int *wait_status = nullptr,
                       const QByteArray &late = QByteArray(), int late_ms = 0,
                       const int *ready = nullptr) {
	const int master = posix_openpt(O_RDWR | O_NOCTTY);
	if (master < 0) return QByteArray();
	int slave = -1;
	if (grantpt(master) == 0 && unlockpt(master) == 0)
		if (const char *name = ptsname(master))
			slave = ::open(name, O_RDWR | O_NOCTTY);
	if (slave < 0) { ::close(master); return QByteArray(); }
	// A size, so that a child which draws a frame draws a SMALL one. A fresh
	// pseudo-terminal is 0x0, which FrameScheduler refuses -- and an inherited
	// size would make how much the child writes depend on the window the suite
	// happens to be running in. The parent does not read until the child has
	// died, so a frame larger than the terminal's buffer would deadlock until
	// the kill below.
	const struct winsize ws { 5, 20, 0, 0 };
	ioctl(master, TIOCSWINSZ, &ws);

	// Written BEFORE the fork, so it is already sitting in the terminal when
	// the child starts -- which is what "typed before the program drew" means.
	if (!preload.isEmpty()) {
		const ssize_t w = ::write(master, preload.constData(), preload.size());
		(void)w;
	}

	fflush(stdout);
	fflush(stderr);
	const pid_t parent = ::getpid();
	const pid_t pid = ::fork();
	if (pid < 0) { ::close(slave); ::close(master); return QByteArray(); }
	if (pid == 0) {
		// The patience below is the PARENT's bound, and a bound the parent
		// enforces is gone the moment the parent is KILLED rather than
		// exiting -- which is what a background run stopped from outside
		// does. Measured 2026-09-04: two children of killed runs were found
		// orphaned to init, state R, four hours old with an hour and
		// fifty-five minutes of CPU each, stdio on ptys whose master had
		// closed. Ask the kernel, which is the only party still present.
		//
		// The getppid() re-check closes the window between fork and prctl: a
		// parent that died in it has already sent the signal nobody was
		// listening for.
		prctl(PR_SET_PDEATHSIG, SIGKILL);
		if (::getppid() != parent) ::_exit(0);
		const struct rlimit no_core { 0, 0 };
		setrlimit(RLIMIT_CORE, &no_core);
		::close(master);
		::dup2(slave, 2);
		if (screen) { ::dup2(slave, 0); ::dup2(slave, 1); }
		body();
		::_exit(0);
	}
	::close(slave);
	// A second is enough for a child that only has to die, and thin for one
	// that has to construct a Qt application and take a terminal under an
	// instrument running everything twenty times slower. The bound stays a
	// bound; the number is scaled.
	//
	// It was raised while chasing the job-control check's failure under
	// valgrind, and it was NOT the cause -- a minute changed nothing, because
	// valgrind does not hand the default stop action through at all. Kept
	// anyway, on its own merits: the other children pass here only because
	// they die quickly.
	//
	// A second was thin without one too, on a machine at four times its
	// processors: a check of a late reply failed for a child that had not
	// finished starting. A child that ends costs only what it takes.
	const int patience = qEnvironmentVariableIsEmpty("QTTY_UNDER_VALGRIND")
	                   ? 10000 : 60000;
	int status = 0;
	for (int i = 0; i < patience; ++i) {
		// Not before the child is up, where it says that it is.
		if (!late.isEmpty() && ready && i == late_ms) {
			struct pollfd up { ready[0], POLLIN, 0 };
			(void)::poll(&up, 1, patience);
		}
		if (!late.isEmpty() && i == late_ms) {
			const ssize_t w = ::write(master, late.constData(), late.size());
			(void)w;
		}
		// WUNTRACED, because a child may STOP rather than exit -- a test of
		// job control raises SIGTSTP on purpose. Without it such a child sits
		// stopped until the kill below, and the run reads as a hang.
		const pid_t got = ::waitpid(pid, &status, WNOHANG | WUNTRACED);
		if (got == pid && WIFSTOPPED(status)) {
			if (stopped) *stopped = true;
			::kill(pid, SIGCONT);
			continue;
		}
		if (got == pid) break;
		if (i == patience - 1) {
			::kill(pid, SIGKILL); ::waitpid(pid, &status, 0); break;
		}
		usleep(1000);
	}
	fcntl(master, F_SETFL, O_NONBLOCK);
	QByteArray out;
	char buf[4096];
	for (;;) {
		const ssize_t n = ::read(master, buf, sizeof(buf));
		if (n <= 0) break;
		out.append(buf, int(n));
	}
	::close(master);
	// HOW THE CHILD LEFT, for whoever reads an empty capture. A child that
	// was killed on the patience above, one that died on a signal and one
	// that exited cleanly having written nothing are three different faults,
	// and the bytes alone cannot tell them apart -- measured on Qt 5 under
	// xcb, where three checks in one family went red together because the
	// child said nothing at all.
	if (wait_status) *wait_status = status;
	return out;
}

// A wait status in a form an info line can print.
QByteArray how_it_left(int status) {
	char buf[64];
	if (WIFEXITED(status))
		snprintf(buf, sizeof(buf), "exited %d", WEXITSTATUS(status));
	else if (WIFSIGNALED(status))
		snprintf(buf, sizeof(buf), "killed by signal %d", WTERMSIG(status));
	else if (WIFSTOPPED(status))
		snprintf(buf, sizeof(buf), "stopped by signal %d", WSTOPSIG(status));
	else
		snprintf(buf, sizeof(buf), "status %d", status);
	return QByteArray(buf);
}

} // namespace

// A FRAME PARSED BACK OUT OF THE WIRE. The input chain is checked
// byte-to-widget and the output chain is not checked at all as a chain: the
// budget fixture weighs the bytes and greps for one address and one glyph.
// This is the mirror -- present() a frame, read what went out, and rebuild
// the cells from it.
//
// Narrow glyphs only, deliberately. Advancing over a wide cluster needs this
// side to know how wide a cluster is, and a second implementation of that is
// a second place for it to be wrong; the round trip would then be testing the
// stand-in. Wide clusters have their own checks on the emitting side.
//
// Colour is NOT compared by the caller and this does not record it. A pen of
// rgb(200,30,30) leaves as SGR 91 when the terminal cannot be asked for more,
// so the wire carries what the capabilities allow rather than what the cell
// holds -- a real property, and a different question from whether the frame
// survives the trip. Glyphs and attributes do have to survive exactly.
//
// Parses INTO a buffer rather than returning a fresh one, because the damage
// path cannot be checked any other way: a frame presented with its damage
// region carries only the cells that changed, so reading that stream alone
// gives a mostly-empty buffer and proves nothing. Applied on top of the
// previous frame it has to reproduce the edited one exactly, which is what
// says the addressing is right -- the question the budget fixture spot-checks
// with a grep for one row number and one glyph.
static void parse_into(Qtty::CellBuffer &out, const QByteArray &raw) {
	using namespace Qtty;
	const int cols = out.cols(), rows = out.rows();
	int row = 0, col = 0;
	Attrs attrs;
	QString last;                                 // the last character printed
	int i = 0;
	const int n = raw.size();
	const auto num = [](const QByteArray &b) { return b.isEmpty() ? 0 : b.toInt(); };
	while (i < n) {
		const unsigned char u = static_cast<unsigned char>(raw[i]);
		if (u == 0x0d) { col = 0; ++i; continue; }
		if (u == 0x0a) { ++row; ++i; continue; }
		if (u == 0x1b) {
			if (i + 1 < n && raw[i + 1] == '[') {
				int j = i + 2;
				while (j < n && (static_cast<unsigned char>(raw[j]) < 0x40
				                 || static_cast<unsigned char>(raw[j]) > 0x7e))
					++j;
				if (j >= n) break;
				const char final_byte = raw[j];
				const QByteArray body = raw.mid(i + 2, j - i - 2);
				i = j + 1;
				if (final_byte == 'H') {
					const QList<QByteArray> ps = body.split(';');
					row = ps.size() > 0 ? qMax(0, num(ps[0]) - 1) : 0;
					col = ps.size() > 1 ? qMax(0, num(ps[1]) - 1) : 0;
				} else if (final_byte == 'K' && body.isEmpty()) {
					// EL: blanks from the cursor to the end of the row,
					// the cursor where it was.
					if (row >= 0 && row < rows && col < cols)
						out.fill(QRect(col, row, cols - col, 1), Cell());
				} else if (final_byte == 'b' && !last.isEmpty()) {
					// REP: the last character printed, again, n times.
					for (int k = qMax(1, num(body)); k > 0; --k, ++col) {
						if (row < 0 || row >= rows || col < 0 || col >= cols)
							continue;
						Cell c = out.at(col, row);
						c.ch = last;
						c.attrs = attrs;
						out.fill(QRect(col, row, 1, 1), c);
					}
				} else if (final_byte == 'm') {
					const QList<QByteArray> ps = body.split(';');
					for (int k = 0; k < ps.size(); ++k) {
						const int v = num(ps[k]);
						switch (v) {
						case 0: attrs = Attrs(); break;
						case 1: attrs |= Attr::Bold; break;
						case 2: attrs |= Attr::Dim; break;
						case 3: attrs |= Attr::Italic; break;
						case 4: attrs |= Attr::Underline; break;
						case 5: attrs |= Attr::Blink; break;
						case 7: attrs |= Attr::Reverse; break;
						case 9: attrs |= Attr::Strike; break;
						case 22: attrs &= ~(Attrs(Attr::Bold)
						                    | Attr::Dim); break;
						case 23: attrs &= ~Attrs(Attr::Italic); break;
						case 24: attrs &= ~Attrs(Attr::Underline); break;
						case 25: attrs &= ~Attrs(Attr::Blink); break;
						case 27: attrs &= ~Attrs(Attr::Reverse); break;
						case 29: attrs &= ~Attrs(Attr::Strike); break;
						// 38 and 48 carry their own parameters, which this
						// skips rather than mis-reading as attributes.
						case 38: case 48:
							if (k + 1 < ps.size() && num(ps[k + 1]) == 5) k += 2;
							else if (k + 1 < ps.size() && num(ps[k + 1]) == 2) k += 4;
							break;
						default: break;              // a colour, or unknown
						}
					}
				}
				continue;
			}
			i += 2;                                   // a two-byte escape
			continue;
		}
		// TEXT. Decoded as UTF-8 and written one code point per cell, which
		// is the narrow-only restriction above stated as code.
		int len = 1;
		if ((u & 0xE0) == 0xC0) len = 2;
		else if ((u & 0xF0) == 0xE0) len = 3;
		else if ((u & 0xF8) == 0xF0) len = 4;
		const QString g = QString::fromUtf8(raw.mid(i, len));
		i += len;
		last = g;
		if (row >= 0 && row < rows && col >= 0 && col < cols) {
			Cell c = out.at(col, row);
			c.ch = g;
			c.attrs = attrs;
			out.fill(QRect(col, row, 1, 1), c);
		}
		++col;
	}
}

static Qtty::CellBuffer parse_frame(const QByteArray &raw, int cols, int rows) {
	Qtty::CellBuffer out(cols, rows);
	parse_into(out, raw);
	return out;
}

int suite_backend() {
	fails = 0;
	Feeder feeder;
	if (feeder.write_fd < 0) {
		printf("FAIL: could not build the input pipe\n");
		return 1;
	}

	// ---- what a backend leaves behind in the signal dispositions ----------
	//
	// The teardown restores the fatal set, SIGTSTP, SIGCONT and SIGWINCH
	// from their saved dispositions and leaves SIGPIPE ignored. That reads
	// as an omission and is not: flush_deferred_messages() runs AFTER the
	// restore block and writes the held-back messages to stderr with
	// fprintf, so putting SIG_DFL back in front of it would kill the process
	// over the one write whose purpose is to be seen. 8.514.
	//
	// FIRST IN THE SUITE AND SELF-CONTAINED, which is the half this got
	// wrong the first time. The before-capture and the checks were written
	// two thousand lines apart, with many backend lifetimes between them --
	// so SIGTSTP read DFL at both ends and passed vacuously, and a later
	// constructor had re-ignored SIGPIPE, which is why the sabotage that
	// restores it passed against broken code. Measured by hand to find
	// that: the breakage works, the placement did not.
	//
	// THREE POINTS, not two. Before says the premise -- nothing has taken
	// the terminal yet -- during says the handlers really were installed,
	// and after says which of them came back. Any two of the three can
	// agree by accident; all three cannot.
	//
	// No pty needed: the handlers are installed whichever way stdout goes,
	// and with stdout not a terminal the backend writes no escape bytes, so
	// this cannot corrupt the report.
	{
		const auto disposition = [](int sig) {
			struct sigaction cur {};
			sigaction(sig, nullptr, &cur);
			return cur.sa_handler;
		};
		// A FORCED BASELINE, which is the pattern this file already uses for
		// the fatal-signal dispositions and for suspend()/resume() seven
		// thousand lines below. Two faults made it necessary here, and 8.563
		// records that the second was mine.
		//
		// The dispositions are INHERITED: a shell starting a command without
		// job control -- a subshell, a background job, a command
		// substitution, a make recipe -- hands it SIGTSTP already SIG_IGN.
		// Measured at 0x1 against SIG_DFL of nil, with the backend's own save
		// showing prev=0x1, so the library was right and the test was reading
		// the environment. Under that start the old trio failed, failed, and
		// PASSED VACUOUSLY in the middle -- `!= SIG_DFL` was already true.
		//
		// AND COMPARING THE AMBIENT BASELINE INSTEAD IS WEAKER, not stronger,
		// which is what the suspend()/resume() block measured before this one
		// was written: the defect contaminates the baseline. With the restore
		// deleted, an earlier backend leaves qtty's handler installed and
		// before, during and after all read the same pointer -- all three
		// printed 0x55922d8b84db there. A relational check holds while the
		// thing it defends is broken.
		//
		// So force what the block starts from, put the outer value back
		// afterwards, and the absolute assertions mean what they say again.
		// SIGPIPE is left as the backend leaves it -- ignored, deliberately --
		// because the check below asserts exactly that and because restoring a
		// default here would arm the signal that kills a program writing to a
		// closed pipe.
		struct sigaction outer_tstp {};
		sigaction(SIGTSTP, nullptr, &outer_tstp);
		struct sigaction dfl {};
		dfl.sa_handler = SIG_DFL;
		sigemptyset(&dfl.sa_mask);
		sigaction(SIGTSTP, &dfl, nullptr);
		sigaction(SIGPIPE, &dfl, nullptr);

		const bool tstp_default_before = disposition(SIGTSTP) == SIG_DFL;
		const bool pipe_default_before = disposition(SIGPIPE) == SIG_DFL;
		bool tstp_taken = false, pipe_ignored = false;
		{
			AnsiBackend probe;
			tstp_taken = disposition(SIGTSTP) != SIG_DFL;
			pipe_ignored = disposition(SIGPIPE) == SIG_IGN;
		}
		const bool tstp_back = disposition(SIGTSTP) == SIG_DFL;
		const bool pipe_still_ignored = disposition(SIGPIPE) == SIG_IGN;
		sigaction(SIGTSTP, &outer_tstp, nullptr);

		CHECK(tstp_default_before && pipe_default_before,
		      "the dispositions this block starts from are its own, forced"
		      " rather than read, so what follows is a backend's doing and not"
		      " an earlier fixture's or the shell's");
		CHECK(tstp_taken && pipe_ignored,
		      "a live backend takes the job-control signal and ignores"
		      " SIGPIPE, which is the state the teardown has to answer for");
		CHECK(tstp_back,
		      "a backend going out of scope puts the job-control signal back"
		      " as it found it");
		CHECK(pipe_still_ignored,
		      "while SIGPIPE stays ignored, deliberately: the teardown's own"
		      " last act writes the deferred messages to stderr, and"
		      " restoring the default would kill the process in front of"
		      " them");
	}
	AnsiBackend backend;
	Recorder rec;
	backend.set_event_sink(&rec);

	// One helper, so each case says only what it sends and what it expects.
	const auto feed = [&](const QByteArray &bytes) {
		rec.clear();
		feeder.send(bytes);
		QCoreApplication::processEvents();
	};

	// -- keys, including the modifier parameter the old decoder could not see
	feed("\033[A");
	CHECK(rec.keys.size() == 1 && rec.keys[0].qt_key == Qt::Key_Up,
	      "CSI A decodes as Up");
	feed("\033[1;5C");
	CHECK(rec.keys.size() == 1 && rec.keys[0].qt_key == Qt::Key_Right
	      && rec.keys[0].ctrl, "CSI 1;5C decodes as Ctrl-Right");
	feed("\033[3~");
	CHECK(rec.keys.size() == 1 && rec.keys[0].qt_key == Qt::Key_Delete,
	      "CSI 3~ decodes as Delete");

	// The FUNCTION KEYS, which this decoder did not have at all. Two forms,
	// and both are ordinary rather than exotic: xterm and most of what
	// imitates it send F1 to F4 as SS3, ESC O P through S, and F5 upward as
	// CSI <n> ~ in the numbering every terminal since the VT220 has used.
	//
	// SS3 is the one that mattered, and it was worse than missing. ESC O P
	// fell through to the Alt branch, so pressing F1 delivered ALT-O to the
	// application -- an unmapped key is silence, a mis-mapped one fires
	// somebody's menu. That is what the second assertion below pins.
	feed("\033OP");
	CHECK(rec.keys.size() == 1 && rec.keys[0].qt_key == Qt::Key_F1,
	      "SS3 P decodes as F1");
	CHECK(rec.keys.size() == 1 && !rec.keys[0].alt
	      && rec.keys[0].text.isEmpty(),
	      "and not as Alt held with the letter O");
	// AND SS3 ARRIVING SPLIT, which nothing had fed. The branch that waits
	// for the third byte -- `if (pending_.size() < 3) return false;` -- sat
	// at 0 per cent, so every SS3 in this file arrives whole. A terminal
	// writes ESC O and its final in one write, but a reader does not get one
	// read per write: a buffer boundary splits it, and F1 to F4 are ordinary
	// keys to lose.
	//
	// Measured before writing this: breaking that guard to accept two bytes
	// leaves the whole suite green, exit 0 and no FAIL, so nothing else
	// covers it. QByteArray is NUL-terminated, so the out-of-range read
	// returns the terminator rather than crashing -- the sequence decodes
	// with a final of 0, is consumed, and the real final byte arrives alone
	// as a letter. A swallowed function key and a stray P.
	feed("\033O");
	CHECK(rec.keys.isEmpty(),
	      "an SS3 with its final byte still in flight produces no key,"
	      " rather than decoding against the string's own terminator");
	feed("P");
	CHECK(rec.keys.size() == 1 && rec.keys[0].qt_key == Qt::Key_F1,
	      "and the final arriving in a later read completes it, so F1 is"
	      " delivered once rather than swallowed and followed by a letter");
	feed("\033OS");
	CHECK(rec.keys.size() == 1 && rec.keys[0].qt_key == Qt::Key_F4,
	      "SS3 S decodes as F4");
	feed("\033[15~");
	CHECK(rec.keys.size() == 1 && rec.keys[0].qt_key == Qt::Key_F5,
	      "CSI 15~ decodes as F5");
	feed("\033[24~");
	CHECK(rec.keys.size() == 1 && rec.keys[0].qt_key == Qt::Key_F12,
	      "CSI 24~ decodes as F12");
	// The gaps at 16, 22 and 25 are real: those numbers were never
	// assigned, and a decoder that mapped them would be inventing keys.
	feed("\033[16~");
	CHECK(rec.keys.isEmpty(), "and 16~ is consumed without inventing a key");

	// Ctrl+F4 ON THE WIRE, which 8.494 bound a convention to and nothing
	// joined to the bytes. F1 to F4 take their unmodified form from SS3 and
	// every modified form from CSI 1;<mod><final>, so Ctrl+F4 is CSI 1;5S --
	// the same bitmask, 1 + 4, that CSI 1;5C uses for Ctrl+Right above.
	//
	// It matters because a key a terminal cannot send is a key that does
	// nothing, and this library's own rule is to bind none of those. The
	// modified set was missing from this decoder once and the whole of it
	// was consumed and delivered nothing, which is the state a new binding
	// would have landed in.
	feed("\033[1;5S");
	CHECK(rec.keys.size() == 1 && rec.keys[0].qt_key == Qt::Key_F4
	      && rec.keys[0].ctrl && !rec.keys[0].shift && !rec.keys[0].alt,
	      "CSI 1;5S decodes as Ctrl+F4, which is the chord the conventions"
	      " close a tab with and the form every terminal that encodes"
	      " function-key modifiers sends it in");
	// AND PLAIN F4 IS NOT IT, which is what a terminal that encodes no
	// modifier on a function key sends when Ctrl is held: the chord is
	// absent there rather than mistaken for something else, and Ctrl+W
	// still answers outside a text field. The pair is why 8.494 kept both
	// keys rather than replacing one.
	feed("\033OS");
	CHECK(rec.keys.size() == 1 && rec.keys[0].qt_key == Qt::Key_F4
	      && !rec.keys[0].ctrl,
	      "and a terminal that sends F4 with no modifier sends F4, so the"
	      " chord is absent there rather than misread");

	// AN OVERLONG UTF-8 FORM MUST NOT BECOME THE CHARACTER IT ENCODES, and
	// this is the one row of a fourteen-sequence sweep that earned a check.
	// C0 AF is a two-byte encoding of '/', which the standard forbids
	// because a shorter one exists -- and a decoder that accepts it smuggles
	// a path separator past anything that filtered for one. The arithmetic a
	// hand-rolled decoder would do, `(0xC0 & 0x1F) << 6 | (0xAF & 0x3F)`, is
	// exactly 0x2F.
	//
	// utf8_span() frames by the lead byte and checks the continuations; it
	// does NOT reject an overlong form, and nothing here claims it does.
	// What upholds this is QString::fromUtf8, which answers U+FFFD -- so the
	// check pins the COMBINATION, and the wrong implementation it guards
	// against is somebody replacing that call with arithmetic of their own,
	// which is what its sabotage does.
	// A MULTI-BYTE CHARACTER ARRIVING SPLIT. The family was already partly
	// covered -- an Alt-a split across two reads, and a reply split the same
	// way -- but both of those split an ASCII byte or an escape sequence.
	// The CHARACTER itself had never been cut in half. The
	// decoder frames with utf8_span() and waits while the span is negative
	// -- an incomplete character -- and that wait sat unexercised. It is the
	// likeliest split of all: a paste, a buffer boundary or a slow pipe cuts
	// between the two bytes of an ordinary accented letter.
	//
	// THE GUARD CANNOT BE DEFENDED BY A SABOTAGE ENTRY, which is why there
	// is none. Measured: with the wait removed, the suite HANGS and the
	// watchdog stops it at exit 2 rather than any check going red -- an
	// incomplete character is never consumed and decode_one() spins. A
	// check cannot do better than the watchdog there, because a check in a
	// spinning process never reports either. So this pins the behaviour and
	// the watchdog covers the regression.
	feed("\xc3");
	CHECK(rec.keys.isEmpty(),
	      "half of a two-byte character produces no key while the other half"
	      " might still be arriving");
	feed("\xa9");
	CHECK(rec.keys.size() == 1
	      && rec.keys[0].text == QString::fromUtf8("\xc3\xa9"),
	      "and the second byte completes it, so a character split across two"
	      " reads arrives once and whole");

	feed("\xc0\xaf");
	const QString overlong = rec.keys.isEmpty() ? QString() : rec.keys[0].text;
	printf("info: C0 AF arrived as %d key(s) carrying %d character(s)\n",
	       int(rec.keys.size()), int(overlong.size()));
	CHECK(!overlong.contains(QLatin1Char('/')),
	      "an overlong UTF-8 form does not arrive as the character it "
	      "encodes, so a filtered-for separator cannot be smuggled through "
	      "the decoder");

	// A HALF-RECEIVED KEY MUST NOT SURVIVE A HANDOVER, which is the
	// staleness the title and the uploads already answer, asked of the INPUT
	// side. pending_ holds whatever bytes have arrived of a sequence that is
	// not complete -- the reason the lone-escape timer exists at all -- and
	// nothing cleared it when the terminal was handed over. A partial CSI
	// waits for its final, the shell runs, and the first key typed
	// afterwards supplies it: "A" after a stranded ESC [ arrives as Up, and
	// the letter is gone.
	//
	// Dropped rather than flushed, because no key is spelled by an
	// incomplete CSI. The lone-escape flush delivers Escape for a bare ESC
	// because that IS the key; two bytes whose remainder will never come are
	// not a key held back, they are a key that did not finish arriving.
	//
	// HERE, where `backend` is the only live one. The first version of this
	// sat beside the title's handover checks, 4000 lines later, and measured
	// nothing: the pty fixture owns fd 0 there and several backends watch
	// it, so feed() reached a pipe nobody reads and a different recorder
	// than the one being asserted on. Its control -- one plain letter, no
	// partial sequence, no handover -- delivered zero keys too, which is
	// what said the fixture was dead rather than the code broken. The
	// control is kept for the same reason.
	//
	// TWO ROUTES, two checks, as the title and the uploads needed: a
	// shell-out reaches resume() and no counter, a Ctrl+Z reaches
	// qtty_cont_handler() and read_winch()'s block, and a clear in one place
	// covers one of them. Both are safe to drive here because stdout is not
	// a terminal this early, so neither writes a byte anywhere.
	feed("B");
	const bool feeder_alive = rec.keys.size() == 1
	                       && rec.keys[0].text == QStringLiteral("B");
	feed("\033[");                              // a CSI with no final
	const int mid_shell = rec.keys.size();
	backend.suspend();
	backend.resume();
	feed("A");
	const bool after_shell = rec.keys.size() == 1
	                      && rec.keys[0].text == QStringLiteral("A");
	feed("\033[");                              // and again, for the signal
	::raise(SIGCONT);
	for (int i = 0; i < 50; ++i) QCoreApplication::processEvents();
	feed("C");
	const bool after_stop = rec.keys.size() == 1
	                     && rec.keys[0].text == QStringLiteral("C");
	printf("info: the control letter arrived %d; a half-read CSI delivered"
	       " %d key(s); the letter after it arrived %d through a shell-out"
	       " and %d through a SIGCONT, the last frame holding %d key(s)"
	       " with key=%d text='%s'\n", int(feeder_alive), mid_shell,
	       int(after_shell), int(after_stop), int(rec.keys.size()),
	       rec.keys.isEmpty() ? 0 : rec.keys[0].qt_key,
	       rec.keys.isEmpty() ? "" : qPrintable(rec.keys[0].text));
	CHECK(feeder_alive && mid_shell == 0 && after_shell,
	      "a sequence left half-read when the terminal was handed over does "
	      "not swallow the first key typed after it comes back");
	CHECK(after_stop,
	      "and a SIGCONT drops it too, which is the route a Ctrl+Z takes and "
	      "reaches other code");

	// AND A PASTE LEFT OPEN, which is the same staleness one step worse.
	// in_paste_ is set by CSI 200~ and cleared by CSI 201~, and the closing
	// bracket cannot arrive after a handover any more than a CSI's final
	// can. Left set, every byte typed afterwards is accumulated as pasted
	// text instead of delivered as a key -- not one wrong key but no keys at
	// all, until a 201~ that is never coming.
	feed("\033[200~abc");                       // a paste with no close
	const int mid_paste = rec.keys.size() + rec.pastes.size();
	backend.suspend();
	backend.resume();
	feed("x");
	const bool paste_shell = rec.keys.size() == 1
	                      && rec.keys[0].text == QStringLiteral("x");
	feed("\033[200~abc");
	::raise(SIGCONT);
	for (int i = 0; i < 50; ++i) QCoreApplication::processEvents();
	feed("y");
	const bool paste_stop = rec.keys.size() == 1
	                     && rec.keys[0].text == QStringLiteral("y");
	printf("info: an unclosed paste delivered %d event(s), and the key after"
	       " it arrived %d through a shell-out and %d through a SIGCONT\n",
	       mid_paste, int(paste_shell), int(paste_stop));
	CHECK(mid_paste == 0 && paste_shell,
	      "a paste left open when the terminal was handed over does not "
	      "swallow what is typed after it comes back");
	CHECK(paste_stop, "and a SIGCONT closes it too");

	// AND THE BYTES THAT HAD ARRIVED, which is a different line of the drop
	// and would otherwise have none: clearing in_paste_ alone stops the next
	// key being swallowed and leaves what had accumulated in the buffer.
	//
	// THE STRAY CLOSE IS THE FIXTURE, and the first version of this check
	// used the wrong one -- a whole new paste, which cannot show the fault
	// because the CSI 200~ branch clears the buffer itself before
	// accumulating. The sabotage said so: the check passed against code with
	// the clear removed, which is the one thing that target exists to find.
	//
	// What reaches the abandoned bytes is a CSI 201~ with no 200~ before it,
	// because that branch delivers paste_ WITHOUT consulting in_paste_. A
	// terminal can send one: the close of the paste that was interrupted,
	// arriving after the shell gave the terminal back.
	feed("\033[200~stale");                     // abandoned mid-paste
	backend.suspend();
	backend.resume();
	feed("\033[201~");                          // the interrupted close
	const QString ghost = rec.pastes.isEmpty() ? QString() : rec.pastes[0];
	printf("info: a stray close after an abandoned paste delivered %d"
	       " paste(s): '%s'\n", int(rec.pastes.size()), qPrintable(ghost));
	CHECK(!ghost.contains(QStringLiteral("stale")),
	      "and a close arriving after the terminal came back does not "
	      "deliver what the abandoned paste had already collected");
	// AND DELIVERS NOTHING AT ALL, which is the half the assertion above
	// cannot reach. It was written when the close still produced an empty
	// paste, so it asked only that the text be absent -- and "" satisfies
	// that while still handing an application a paste of nothing to act on.
	// The 201 branch consults in_paste_ now, so a close with no open is
	// consumed rather than reported.
	CHECK(rec.pastes.isEmpty(),
	      "and reports no paste at all, a close with no open being nothing "
	      "that happened rather than a paste of nothing");

	// THE KITTY KEYBOARD PROTOCOL, which is the only way a terminal can say
	// Ctrl+Shift+C at all. A control byte is one of 32 values and carries no
	// shift bit, so the legacy encoding folds every Ctrl+Shift+letter onto
	// the plain control chord -- an application binding one was binding a
	// chord nothing could send.
	feed("\033[99;6u");
	CHECK(rec.keys.size() == 1 && rec.keys[0].qt_key == Qt::Key_C
	      && rec.keys[0].ctrl && rec.keys[0].shift && !rec.keys[0].alt,
	      "CSI 99;6u decodes as Ctrl+Shift+C, which no control byte can "
	      "express");
	// AND THE THREE LEGACY KEYS THE PROTOCOL ALSO CARRIES, which coverage
	// found: of the four codes that switch names -- 27, 13, 9 and 127 --
	// only Escape's was ever fed, and the other three are rows where a
	// typo lives unseen. A kitty-protocol terminal sends every key this
	// way once the disambiguating flag is on, so Return arriving as
	// something else is not an edge case there, it is Return.
	{
		const struct { int code; int key; const char *what; } legacy_u[] = {
			{  27, Qt::Key_Escape,    "Escape"    },
			{  13, Qt::Key_Return,    "Return"    },
			{   9, Qt::Key_Tab,       "Tab"       },
			{ 127, Qt::Key_Backspace, "Backspace" },
		};
		QStringList wrong;
		for (const auto &e : legacy_u) {
			// With a modifier, because the mask is the same code path and
			// the plain form of three of these also arrives as a byte --
			// so a check on the bare form could pass on the legacy road
			// while this branch was broken.
			feed("\033[" + QByteArray::number(e.code) + ";5u");
			if (rec.keys.size() != 1 || rec.keys[0].qt_key != e.key
			    || !rec.keys[0].ctrl)
				wrong << QStringLiteral("%1 (CSI %2;5u) gave %3")
				             .arg(QLatin1String(e.what)).arg(e.code)
				             .arg(rec.keys.size() == 1
				                  ? QStringLiteral("key 0x%1 ctrl=%2")
				                        .arg(rec.keys[0].qt_key, 0, 16)
				                        .arg(int(rec.keys[0].ctrl))
				                  : QStringLiteral("%1 key(s)")
				                        .arg(rec.keys.size()));
		}
		if (!wrong.isEmpty())
			printf("info: kitty legacy rows: %s\n",
			       qPrintable(wrong.join(QStringLiteral("; "))));
		CHECK(wrong.isEmpty() && sizeof(legacy_u) / sizeof(legacy_u[0]) == 4,
		      "and all four codes the protocol names -- Escape, Return, Tab "
		      "and Backspace -- decode as those keys with their modifier");
	}

	// THE SAME CHORD BY BOTH ROADS MUST BE THE SAME EVENT, or a quit key, a
	// shortcut and a mnemonic all behave differently depending on which
	// terminal the user has. The legacy control byte is the reference.
	feed("\003");
	const KeyEvent legacy = rec.keys.value(0);
	feed("\033[99;5u");
	CHECK(rec.keys.size() == 1 && rec.keys[0].qt_key == legacy.qt_key
	      && rec.keys[0].text == legacy.text
	      && rec.keys[0].ctrl == legacy.ctrl
	      && rec.keys[0].alt == legacy.alt
	      && rec.keys[0].shift == legacy.shift,
	      "and plain Ctrl+C is byte-identical whichever encoding carried "
	      "it");
	// THE CHORDS THAT COLLIDE, which are a worse case than the shifted ones
	// beside them and are not the same case. Ctrl+Shift+C is UNSENDABLE on a
	// legacy terminal: nothing arrives and the binding is silently unbound.
	// Ctrl+I is SENDABLE and means something else -- byte 0x09 is Tab -- so
	// the binding is not merely dead, the key does a different thing, and
	// the user watching the focus move has no way to guess why.
	//
	// Six of them, and most are chords an application would plausibly
	// choose: Ctrl+I for italic, Ctrl+M for a mark, Ctrl+H for help.
	feed("\t");
	CHECK(rec.keys.size() == 1 && rec.keys[0].qt_key == Qt::Key_Tab
	      && !rec.keys[0].ctrl,
	      "Ctrl+I on a legacy terminal is byte 0x09, which is Tab, and "
	      "arrives with no ctrl on it at all");
	feed("\033[105;5u");
	CHECK(rec.keys.size() == 1 && rec.keys[0].qt_key == Qt::Key_I
	      && rec.keys[0].ctrl,
	      "while the protocol says Ctrl+I, so the same keypress is two "
	      "different events depending on the terminal");

	feed("\r");
	CHECK(rec.keys.size() == 1 && rec.keys[0].qt_key == Qt::Key_Return
	      && !rec.keys[0].ctrl,
	      "and Ctrl+M is Return by the same arithmetic");
	feed("\033[109;5u");
	CHECK(rec.keys.size() == 1 && rec.keys[0].qt_key == Qt::Key_M
	      && rec.keys[0].ctrl,
	      "which the protocol also tells apart");

	feed("\010");
	const KeyEvent bs = rec.keys.value(0);
	feed("\033[104;5u");
	CHECK(rec.keys.size() == 1 && rec.keys[0].qt_key == Qt::Key_H
	      && rec.keys[0].ctrl && bs.qt_key != Qt::Key_H,
	      "and Ctrl+H, whose legacy byte is a Backspace rather than an H");

	// AND CTRL+SPACE, whose byte is Ctrl+@'s too. It is read as the one that
	// applications bind and people press.
	feed(QByteArray(1, '\0'));
	CHECK(rec.keys.size() == 1 && rec.keys[0].qt_key == Qt::Key_Space
	      && rec.keys[0].ctrl,
	      "and byte 0x00 is Ctrl+Space and not Ctrl+@, which almost nothing"
	      " binds");
	feed("\033[32;5u");
	CHECK(rec.keys.size() == 1 && rec.keys[0].qt_key == Qt::Key_Space
	      && rec.keys[0].ctrl,
	      "while the protocol says Ctrl+Space, which is the difference "
	      "the report exists to name");

	// A CSI THAT CANNOT BE TERMINATED IS ABANDONED, and this is the third time
	// that has been paid for. The parser accepts a prefix, then digits, ':'
	// and ';', then intermediates 0x20..0x2f, then a final 0x40..0x7e -- and
	// said "still arriving" for anything else, for ever. Two comments in
	// parse_csi() record the first two instances: a ':' became the final and
	// 0x3a is under 0x40; a '$' intermediate did the same. Each was closed by
	// teaching the parser one more byte class to ACCEPT, which fixes the
	// instance and leaves the shape.
	//
	// Measured: `ESC [ - 5 A` wedged the decoder permanently. The '-' is an
	// intermediate, so it is consumed; the '5' after it is not, and is under
	// 0x40, so it was read as a final that is not one. Every keystroke after
	// it was stuck behind a sequence that could never end -- and anything with
	// the tty open can send those bytes.
	//
	// EACH CASE IS FOLLOWED BY A KEY THAT WORKS, because a malformed sequence
	// producing nothing and a decoder that has stopped reading are the same
	// output. That liveness probe is the whole check; without it the first
	// version of this sweep could not tell the two apart and read sixteen
	// silent cases as sixteen passes.
	//
	// And it must produce NO KEY of its own. The first fix stopped at the
	// offending byte and left the rest to be read as input, so `ESC [ - 5 A`
	// delivered a keystroke `A` and `ESC [ = 5 A` delivered `5` and `A`.
	// Fabricating keys nobody typed is worse than the wedge, because a wedge
	// is visible and a phantom keypress acts.
	{
		static const char *const malformed[] = {
			"\033[-5A", "\033[ 5A", "\033[=5A", "\033[/5A", "\033[.5A",
			"\033[1;-5A",
		};
		int wedged = 0, phantom = 0;
		QByteArray first_bad;
		for (const char *seq : malformed) {
			feed(QByteArray(seq));
			const int spoke = rec.keys.size() + rec.mice.size();
			feed("\033[A");
			const bool alive = rec.keys.size() == 1
			                   && rec.keys[0].qt_key == Qt::Key_Up;
			if (!alive) {
				++wedged;
				if (first_bad.isEmpty()) first_bad = QByteArray(seq);
			}
			if (spoke != 0) {
				++phantom;
				if (first_bad.isEmpty()) first_bad = QByteArray(seq);
			}
		}
		CHECK(wedged == 0,
		      wedged == 0
		        ? "a CSI that cannot be terminated is abandoned, so a key "
		          "after it still arrives -- where one such sequence used to "
		          "stop every keystroke for the life of the program"
		        : QByteArray("a CSI that cannot be terminated is abandoned -- "
		                     + first_bad + " wedged it").constData());
		CHECK(phantom == 0,
		      phantom == 0
		        ? "and it delivers nothing of its own, rather than leaving its "
		          "tail to be read as keys nobody typed"
		        : QByteArray("and it delivers nothing of its own -- "
		                     + first_bad + " spoke").constData());
		// The control, and it is the half that says the sweep above is not
		// passing by accident: the same shapes with a LEGAL final are keys.
		feed("\033[-A");
		const bool inter_ok = rec.keys.size() == 1
		                      && rec.keys[0].qt_key == Qt::Key_Up;
		feed("\033[5A");
		CHECK(inter_ok && rec.keys.size() == 1
		          && rec.keys[0].qt_key == Qt::Key_Up,
		      "while an intermediate or a parameter before a LEGAL final is "
		      "still the key it spells, so the abandonment above is aimed at "
		      "sequences that cannot end and not at unusual ones");
	}

	// AND A CSI THAT NEVER ENDS IS BOUNDED, which is the other half of the
	// same shape and the half parse_string_sequence() had already answered.
	// Its comment says it outright -- "a stream that opens a string sequence
	// and never closes it must not grow pending_ without limit" -- and the CSI
	// path had no such cap, so parameters with no final byte grew the buffer
	// with the stream. Measured, 512 KiB of `1;`:
	//
	//     without a cap   RSS +3112 KiB, no key delivered, the decoder stuck
	//     with one        RSS  +256 KiB, and it recovers
	//
	// The cap is now one constant shared by both parsers rather than a local
	// in one of them, so they cannot drift.
	//
	// DRAINED RATHER THAN FED, and that is not a detail. read_input() takes
	// 256 bytes per notification and this suite's feed() turns the event loop
	// once, which is right for the short sequences everything else here sends
	// and wrong for thousands of bytes: the first version of this check left
	// about five kilobytes sitting in the PIPE, so its own key was never read
	// and the two chord checks further down decoded semicolons instead of what
	// they sent. A fixture that outlives itself is worse than no fixture.
	{
		const auto turn = [&] {
			for (int t = 0; t < 64; ++t)
				QCoreApplication::processEvents(QEventLoop::AllEvents, 2);
		};
		rec.clear();
		feeder.send("\033[");
		for (int i = 0; i < 12; ++i) feeder.send(QByteArray(512, ';'));
		turn();
		// A PLAIN LETTER, and not ESC [ A, which is the difference between a
		// check and a decoration. The sabotage that removes the cap caught
		// the first version passing against it: an ESC reaches the abandon
		// branch above and rescues the sequence whatever the cap does, so the
		// control was being answered by the other half of this commit.
		//
		// A letter cannot do that. Past the cap the run is already discarded,
		// so `z` is ordinary text and arrives as a key. Without the cap the
		// run is still open and `z` is 0x7a -- a legal final -- so it
		// TERMINATES that ancient sequence instead and no key is delivered.
		// One byte, two outcomes, and only one mechanism can produce each.
		rec.clear();
		feeder.send("z");
		turn();
		bool recovered = false;
		for (const KeyEvent &k : rec.keys)
			if (k.text == QStringLiteral("z")) recovered = true;
		CHECK(recovered,
		      "a CSI whose parameters never end is dropped once it passes the "
		      "cap, so a letter after it is read as a letter -- where an "
		      "uncapped one held every byte and swallowed it as a final");
		// Leave nothing for the checks after this one, which is what the
		// first version of this failed to do.
		rec.clear();
		turn();
	}

	// THE FAMILY DERIVED RATHER THAN LISTED, which is the check that would
	// have caught the missing Ctrl+Space the day ambiguous_chords() was
	// written. That report carries its members by hand, and a hand list is
	// a population somebody has to remember to grow: this one was short by
	// one for its whole life and nothing noticed, because every check
	// asserted the members it already had.
	//
	// So walk the range where ASCII DETERMINES the byte -- Space, and
	// @ A..Z [ backslash ] ^ _ , which is 0x40..0x5f -- feed each chord's
	// byte to the real decoder, and call a chord ambiguous when what comes
	// back is not that chord. Then bind every one of them in a window and
	// require the report to name exactly the set the decoder produced.
	// Neither side is allowed to be the other's author.
	//
	// Outside that range a terminal chooses by convention rather than by
	// arithmetic -- Ctrl+/ is 0x2f, and 0x2f & 0x1f is 0x0f which is
	// Ctrl+O, not the 0x1f those terminals actually send -- so the walk
	// stops where the rule does, and the report is right not to claim them.
	{
		QStringList derived;
		const auto chord_of = [](int ch) {
			return QKeySequence(Qtty::combined_key(Qt::ControlModifier,
			                                       Qt::Key(ch)))
			    .toString(QKeySequence::NativeText);
		};
		for (int ch = 0x20; ch <= 0x5f; ++ch) {
			if (ch != 0x20 && ch < 0x40) continue;
			if ((ch & 0x1f) == 0x1b) continue;        // ESC, below
			feed(QByteArray(1, char(ch & 0x1f)));
			const bool same = rec.keys.size() == 1
			                  && rec.keys[0].qt_key == ch
			                  && rec.keys[0].ctrl;
			if (!same) derived << chord_of(ch);
		}
		// ESC LAST AND ON ITS OWN, because a lone ESC stays buffered
		// waiting for the rest of a sequence -- so the next byte fed
		// completes it and the case after this one would be measuring an
		// Alt chord. The first draft of this walk did exactly that and
		// reported Ctrl+backslash as an empty event; the finding was the
		// instrument's. CSI 27u afterwards is a complete Escape, which
		// both drains the pending byte and leaves the decoder clean.
		feed("\033");
		const bool esc_quiet = rec.keys.isEmpty();
		if (esc_quiet) derived << chord_of(Qt::Key_BracketLeft);
		feed("[27u");

		QWidget win;
		win.setAttribute(Qt::WA_DontShowOnScreen);
		win.resize(GridMetrics::cells(40, 10));
		for (int ch = 0x20; ch <= 0x5f; ++ch) {
			if (ch != 0x20 && ch < 0x40) continue;
			auto *a = new QAction(chord_of(ch), &win);
			a->setShortcut(QKeySequence(
			    Qtty::combined_key(Qt::ControlModifier, Qt::Key(ch))));
			win.addAction(a);
		}
		win.show();
		QCoreApplication::processEvents();
		QStringList named;
		for (const auto &row : Qtty::ambiguous_chords(&win))
			named << row.first;
		named.sort();
		derived.sort();
		printf("info: the decoder makes %d chord(s) ambiguous, the report "
		       "names %d\n", int(derived.size()), int(named.size()));
		CHECK(esc_quiet && derived.size() == 6 && named == derived,
		      "the chords the decoder actually confuses are exactly the "
		      "chords the report names, derived from the bytes rather "
		      "than from the list the report carries");

		// AND THE PAGE'S OWN TABLE, against the same derived set. The guide
		// carries these six as a table -- the chord, its byte and what
		// arrives without the protocol -- and nothing held it, so the size
		// above was a hand-pinned 6 in a check whose whole argument is that
		// a hand list is a population somebody has to remember to grow.
		//
		// The page is that population now. Neither side authors the other:
		// the rows come out of the markdown and the set comes out of the
		// decoder's arithmetic, and a chord added to either alone reddens
		// this. Which is what the count was standing in for and could not
		// do -- a 6 is satisfied by any six chords.
		QStringList promised;
		for (const QString &cell :
		     page_table_rows(QStringLiteral("## The terminal's own keys"),
		                     QStringLiteral("| Your binding |")))
			promised << QString(cell).remove(QLatin1Char('`'));
		promised.sort();
		printf("info: the guide's table promises %d ambiguous chord(s); the "
		       "decoder makes %d\n", int(promised.size()),
		       int(derived.size()));
		CHECK(promised == derived,
		      "and the chords the guide's table promises are exactly those, "
		      "read out of the page rather than repeated here, so neither "
		      "the table nor the decoder can grow alone");
		win.hide();
		QCoreApplication::processEvents();
	}

	// A SPACE CARRIES ITS KEY AS WELL AS ITS TEXT, and it is the only
	// printable that does. QAbstractButton activates on Qt::Key_Space and
	// QCheckBox toggles on it, both reading the KEY -- so a space arriving
	// as text alone did nothing, and the first row but one of the guide's
	// "what already works" table was false on a terminal.
	//
	// The control is the line under it: every other printable still carries
	// text and no key, so this is a rule about Space rather than a decoder
	// that has started guessing key codes for characters.
	feed(" ");
	CHECK(rec.keys.size() == 1 && rec.keys[0].qt_key == Qt::Key_Space
	      && rec.keys[0].text == QStringLiteral(" "),
	      "a space byte carries Qt::Key_Space as well as its text, which is "
	      "what a button and a check box read");
	feed("a");
	CHECK(rec.keys.size() == 1 && rec.keys[0].qt_key == 0
	      && rec.keys[0].text == QStringLiteral("a"),
	      "while an ordinary printable still carries text and no key at "
	      "all, so the rule is about Space and not about guessing codes");

	// Escape is what the disambiguating flag is FOR: without it a lone ESC
	// and the first byte of a sequence are the same byte, which is why a
	// terminal program has to tell them apart on a timer.
	feed("\033[27u");
	CHECK(rec.keys.size() == 1 && rec.keys[0].qt_key == Qt::Key_Escape
	      && !rec.keys[0].ctrl,
	      "CSI 27u is an Escape that needed no timer to recognise");
	// A plain printable is declined rather than guessed at. The protocol
	// reports the UNSHIFTED codepoint and puts the shifted text in a
	// sub-parameter, so emitting text here would deliver "a" for Shift+A.
	// With the disambiguating flag alone such a key still arrives as its
	// own bytes, so nothing is lost.
	feed("\033[97u");
	CHECK(rec.keys.isEmpty(),
	      "an unmodified printable in CSI u form is consumed rather than "
	      "guessed at, its shifted text being in a sub-parameter");
	feed("\033[97;2u");
	CHECK(rec.keys.isEmpty(), "and so is a shift-only one");
	// The terminal's own ANSWER shares the final and must not become a key.
	// It is told apart by the '?' the reply carries, which is the same rule
	// the DECRPM branch above it uses.
	feed("\033[?1u");
	CHECK(rec.keys.isEmpty(),
	      "the protocol's reply is read as an answer rather than typed at "
	      "the application");

	// SUB-PARAMETERS, which this parser did not know about and which wedged
	// it: ':' is neither a digit nor an intermediate byte, so it became the
	// final -- and 0x3a is under 0x40, so the parser said "still arriving"
	// for ever and every key behind the sequence was stuck behind it. The
	// kitty protocol puts an alternate key in one and an event type in
	// another, so this is reachable from the moment the protocol is on.
	feed("\033[99:67;6u");
	CHECK(rec.keys.size() == 1 && rec.keys[0].qt_key == Qt::Key_C
	      && rec.keys[0].ctrl && rec.keys[0].shift,
	      "a sub-parameter is skipped rather than swallowing the parser");
	feed("\033[55:47;6u");
	CHECK(rec.keys.size() == 1 && rec.keys[0].qt_key == Qt::Key_7
	      && rec.keys[0].shifted_key == Qt::Key_Slash,
	      "and says what Shift makes of the key, a slash of a Swedish 7");
	feed("\033[99:67;6u");
	// AND THE KEY AFTER IT ARRIVES, which is the half that says the wedge
	// is gone rather than that one sequence was read.
	feed("\033[99:67;6u\033[A");
	CHECK(rec.keys.size() == 2 && rec.keys[1].qt_key == Qt::Key_Up,
	      "and the key behind it is not lost, which is what a wedged "
	      "parser cost");

	// EVENT TYPES AND TYPED TEXT, the kitty flags 2, 8 and 16 that qtty
	// pushes while a widget wants real key releases. The event type is the
	// modifier parameter's sub-parameter and was dropped by the parser, so
	// a release used to arrive as a second press.
	feed("\033[1;1:3A");
	CHECK(rec.keys.size() == 1 && rec.keys[0].qt_key == Qt::Key_Up
	      && rec.keys[0].release && !rec.keys[0].auto_repeat,
	      "CSI 1;1:3A is the Up key's RELEASE, not another press");
	feed("\033[1;1:2A");
	CHECK(rec.keys.size() == 1 && !rec.keys[0].release
	      && rec.keys[0].auto_repeat,
	      "and CSI 1;1:2A is its autorepeat");
	feed("\033[A");
	CHECK(rec.keys.size() == 1 && !rec.keys[0].release
	      && !rec.keys[0].auto_repeat,
	      "while a plain arrow is still a press");
	feed("\033[120;;120u");
	CHECK(rec.keys.size() == 1 && rec.keys[0].qt_key == Qt::Key_X
	      && rec.keys[0].text == QStringLiteral("x") && !rec.keys[0].shift,
	      "a printable carrying its text (flag 16) is delivered, with the "
	      "key code its release will carry");
	feed("\033[97;2;65u");
	CHECK(rec.keys.size() == 1 && rec.keys[0].qt_key == Qt::Key_A
	      && rec.keys[0].text == QStringLiteral("A") && !rec.keys[0].shift,
	      "a shifted one is its shifted text, with no shift bit, as the "
	      "legacy road delivers it");
	feed("\033[120;1:3u");
	CHECK(rec.keys.size() == 1 && rec.keys[0].qt_key == Qt::Key_X
	      && rec.keys[0].release && rec.keys[0].text.isEmpty(),
	      "and a printable's release has its key code and no text");
	feed("\033[32;;32u");
	CHECK(rec.keys.size() == 1 && rec.keys[0].qt_key == Qt::Key_Space
	      && rec.keys[0].text == QStringLiteral(" "),
	      "Space keeps Qt::Key_Space in this form too");
	// modifyOtherKeys 2's form, CSI 27 ; <modifiers> ; <code> ~ (8.805).
	feed("\033[27;5;105~");
	CHECK(rec.keys.size() == 1 && rec.keys[0].qt_key == Qt::Key_I
	      && rec.keys[0].ctrl && !rec.keys[0].shift,
	      "modifyOtherKeys' CSI 27;5;105~ is Ctrl+I, not Tab");
	feed("\033[27;6;67~");
	CHECK(rec.keys.size() == 1 && rec.keys[0].qt_key == Qt::Key_C
	      && rec.keys[0].ctrl && rec.keys[0].shift,
	      "and CSI 27;6;67~ is Ctrl+Shift+C, which a control byte cannot say");
	feed("\033[27;2;32~");
	CHECK(rec.keys.size() == 1 && rec.keys[0].text == QStringLiteral(" "),
	      "and a chord of Shift alone is its character, typed");
	feed("\033[57441u\033[13;1:3u");
	CHECK(rec.keys.size() == 2 && rec.keys[0].qt_key == Qt::Key_Shift
	      && rec.keys[0].native_scan_code == 50
	      && rec.keys[1].qt_key == Qt::Key_Return && rec.keys[1].release,
	      "a modifier key reported alone (flag 8) is Qt's Shift, at the left"
	      " Shift's place, and a Return release behind it decodes");

	// WHERE THE KEY IS (flag 4), as the X key code a desktop gives in
	// nativeScanCode(): an AZERTY 'a' sits where QWERTY has Q, which is
	// what a game reading WASD by place needs to know.
	feed("\033[97::113;1;97u");
	CHECK(rec.keys.size() == 1 && rec.keys[0].qt_key == Qt::Key_A
	      && rec.keys[0].text == QStringLiteral("a")
	      && rec.keys[0].native_scan_code == 24,
	      "a key's base-layout code (flag 4) is its place: AZERTY's a is"
	      " QWERTY's Q, X key code 24");
	feed("\033[120;;120u");
	CHECK(rec.keys.size() == 1 && rec.keys[0].native_scan_code == 53,
	      "with no base-layout code the key's own code names the place");
	feed("\033[A");
	CHECK(rec.keys.size() == 1 && rec.keys[0].native_scan_code == 111,
	      "and a key with no character has its one place, Up being 111");
	feed("\033[57404;;53u");
	CHECK(rec.keys.size() == 1 && rec.keys[0].qt_key == Qt::Key_5
	      && rec.keys[0].text == QStringLiteral("5")
	      && rec.keys[0].native_scan_code == 84,
	      "the keypad's 5 in the protocol's own code is a 5, at the"
	      " keypad's place");
	feed("\033[57448;5:3u");
	CHECK(rec.keys.size() == 1 && rec.keys[0].qt_key == Qt::Key_Control
	      && rec.keys[0].release && rec.keys[0].native_scan_code == 105,
	      "and the right Control's release is a Control release at its"
	      " own place");

	// THE NUMERIC KEYPAD, which arrives as SS3 too and was being dropped.
	// In application keypad mode every key on it is an SS3, and the
	// decoder's default consumed them silently -- so the whole keypad,
	// Enter included, produced nothing. The state is reachable: qtty's
	// entry sequence does not reset the mode, so a program the application
	// shells out to can set it and leave it set by dying.
	feed("\033OM");
	CHECK(rec.keys.size() == 1 && rec.keys[0].qt_key == Qt::Key_Enter,
	      "SS3 M decodes as the keypad's Enter");
	// As TEXT, and as the same text the main keyboard sends, because a
	// keypad 5 is a 5: a field cannot tell the two apart and a person
	// typing a number into a form does not mean it to.
	feed("\033Ou");
	CHECK(rec.keys.size() == 1 && rec.keys[0].qt_key == 0
	      && rec.keys[0].text == QStringLiteral("5"),
	      "and SS3 u is the keypad's 5, arriving as the character it is");
	feed("\033Op");
	CHECK(rec.keys.size() == 1 && rec.keys[0].text == QStringLiteral("0"),
	      "and SS3 p is its 0, the row running p to y for 0 to 9");
	feed("\033Oy");
	CHECK(rec.keys.size() == 1 && rec.keys[0].text == QStringLiteral("9"),
	      "and SS3 y is its 9, the far end of that row");
	feed("\033Ok");
	CHECK(rec.keys.size() == 1 && rec.keys[0].text == QStringLiteral("+"),
	      "and the operators come with it, SS3 k being plus");
	// The control that keeps the addition honest: an SS3 final this
	// decoder does not know is still consumed without inventing a key,
	// which is what the F-key block above asserts for CSI and what a
	// careless switch would have broken while adding cases to it.
	feed("\033Oz");
	CHECK(rec.keys.isEmpty(),
	      "while an SS3 nobody has assigned is still consumed silently");
	// The modifier parameter reaches a function key too, by the same 1 + bits
	// mask the cursor keys use.
	feed("\033[15;5~");
	CHECK(rec.keys.size() == 1 && rec.keys[0].qt_key == Qt::Key_F5
	      && rec.keys[0].ctrl, "CSI 15;5~ decodes as Ctrl-F5");
	// Application cursor mode, which a full-screen program can turn on
	// without qtty asking: the arrows arrive as SS3 too.
	feed("\033OA");
	CHECK(rec.keys.size() == 1 && rec.keys[0].qt_key == Qt::Key_Up,
	      "SS3 A decodes as Up, for a terminal in application mode");

	// THE WHOLE SS3 TABLE, because three of its ten rows were checked and
	// seven were not. Coverage is what said so -- the three above are the
	// three that any reader would have written, and a typo in one of the
	// other seven ships: Left arriving as Right is not a key that does
	// nothing, it is a key that does the wrong thing.
	//
	// Asserted as a POPULATION rather than one row at a time, so a row
	// added to the decoder and not to this list is a row nobody checked,
	// and the count below is what says so.
	{
		const struct { char final; int key; const char *what; } ss3[] = {
			{ 'P', Qt::Key_F1,    "F1"    },
			{ 'Q', Qt::Key_F2,    "F2"    },
			{ 'R', Qt::Key_F3,    "F3"    },
			{ 'S', Qt::Key_F4,    "F4"    },
			{ 'A', Qt::Key_Up,    "Up"    },
			{ 'B', Qt::Key_Down,  "Down"  },
			{ 'C', Qt::Key_Right, "Right" },
			{ 'D', Qt::Key_Left,  "Left"  },
			{ 'H', Qt::Key_Home,  "Home"  },
			{ 'F', Qt::Key_End,   "End"   },
		};
		QStringList wrong;
		for (const auto &e : ss3) {
			feed(QByteArray("\033O") + e.final);
			if (rec.keys.size() != 1 || rec.keys[0].qt_key != e.key)
				// What ARRIVED, not just that something did: a row that
				// decodes to the wrong key and a row that decodes to
				// nothing are different faults, and the first version of
				// this message could not tell them apart.
				wrong << QStringLiteral("%1 (ESC O %2) gave %3")
				             .arg(QLatin1String(e.what))
				             .arg(QLatin1Char(e.final))
				             .arg(rec.keys.size() == 1
				                  ? QStringLiteral("key 0x%1")
				                        .arg(rec.keys[0].qt_key, 0, 16)
				                  : QStringLiteral("%1 key(s)")
				                        .arg(rec.keys.size()));
		}
		if (!wrong.isEmpty())
			printf("info: SS3 rows that did not decode: %s\n",
			       qPrintable(wrong.join(QStringLiteral("; "))));
		CHECK(wrong.isEmpty() && sizeof(ss3) / sizeof(ss3[0]) == 10,
		      "every one of the ten SS3 finals decodes as the key it names");

		// The default arm, which is the one that matters most and had never
		// run. An SS3 final this decoder does not know must be CONSUMED:
		// left in the buffer it falls through to the Alt branch, and ESC O Z
		// is then delivered as Alt held with the letter O -- the exact
		// mis-mapping the F1 comment above was written about, reintroduced
		// by any terminal that sends a final nobody here listed.
		feed("\033OZ");
		CHECK(rec.keys.isEmpty(),
		      "and an SS3 final the decoder does not know is swallowed "
		      "rather than delivered as Alt held with the letter O");
	}

	// THE WHOLE KEYPAD, for the reason the SS3 table above was written and
	// in the one place that reason had not been applied. Coverage named it:
	// of the keypad's eighteen rows the suite fed two -- `k` for plus and
	// `y` for nine -- so the digit block was entered once and SIX operator
	// rows had never run. Those are the rows a typo survives in, and a
	// keypad comma arriving as a minus is not a key that does nothing.
	//
	// Checked against xterm's own ctlseqs(1) table rather than from memory,
	// which is where the order j=* k=+ l=, m=- n=. o=/ X== comes from, and
	// `p` through `y` are 0 through 9 in that order.
	//
	// A named key carries qt_key and a character carries text, which is
	// this decoder's own rule: keypad Enter is Qt::Key_Enter -- NOT
	// Qt::Key_Return, which is why qtty-replay needed a second name for it
	// -- and keypad 5 reaches a field as the character 5, indistinguishable
	// from the one on the main keyboard.
	{
		const struct { char final; int key; const char *text; } pad[] = {
			{ 'M', Qt::Key_Enter, nullptr },
			{ 'p', 0, "0" }, { 'q', 0, "1" }, { 'r', 0, "2" },
			{ 's', 0, "3" }, { 't', 0, "4" }, { 'u', 0, "5" },
			{ 'v', 0, "6" }, { 'w', 0, "7" }, { 'x', 0, "8" },
			{ 'y', 0, "9" },
			{ 'j', 0, "*" }, { 'k', 0, "+" }, { 'l', 0, "," },
			{ 'm', 0, "-" }, { 'n', 0, "." }, { 'o', 0, "/" },
			{ 'X', 0, "=" },
		};
		QStringList wrong;
		for (const auto &e : pad) {
			feed(QByteArray("\033O") + e.final);
			const bool one = rec.keys.size() == 1;
			const bool ok = one
			    && (e.text ? rec.keys[0].text == QLatin1String(e.text)
			                     && rec.keys[0].qt_key == 0
			               : rec.keys[0].qt_key == e.key
			                     && rec.keys[0].text.isEmpty());
			if (!ok)
				wrong << QStringLiteral("ESC O %1 gave %2")
				             .arg(QLatin1Char(e.final))
				             .arg(one ? QStringLiteral("key 0x%1 text '%2'")
				                            .arg(rec.keys[0].qt_key, 0, 16)
				                            .arg(rec.keys[0].text)
				                      : QStringLiteral("%1 key(s)")
				                            .arg(rec.keys.size()));
		}
		if (!wrong.isEmpty())
			printf("info: keypad rows that did not decode: %s\n",
			       qPrintable(wrong.join(QStringLiteral("; "))));
		CHECK(wrong.isEmpty() && sizeof(pad) / sizeof(pad[0]) == 18,
		      "and all eighteen keypad finals decode as the digit, operator "
		      "or key xterm's own table names, Enter among them");
	}
	// MODIFIED F1 TO F4, which arrive as CSI rather than as SS3 -- and the
	// CSI table had no row for them, so Shift+F1 was consumed and produced
	// nothing at all while plain F1 worked.
	//
	// 8.394's lens found it: one rule written twice. A, B, C, D, H and F
	// appear in both tables, the SS3 one additionally carries P, Q, R and S,
	// and only the CSI one applies the modifier parameter -- so the four
	// rows present in one copy and missing from the other are exactly the
	// four keys whose modified form nobody could receive.
	//
	// What terminfo says. ONE convention rather than five witnesses --
	// xterm's, which the other three imitate deliberately:
	//
	//   xterm, xterm-256color, foot, alacritty, tmux-256color
	//       kf1=\EOP  kf13=\E[1;2P  kf25=\E[1;5P  kf37=\E[1;6P
	//
	// So Shift, Ctrl and Ctrl+Shift all take the CSI form. CSI 1;2R is
	// Shift+F3 here and not a cursor-position report: nothing in this
	// library ever writes DSR-CPR, so no reply is ever outstanding.
	{
		const struct { char final; int key; const char *what; } mf[] = {
			{ 'P', Qt::Key_F1, "F1" }, { 'Q', Qt::Key_F2, "F2" },
			{ 'R', Qt::Key_F3, "F3" }, { 'S', Qt::Key_F4, "F4" },
		};
		QStringList wrong;
		for (const auto &e : mf) {
			// The relationship rather than either value: the modified form
			// must name the key the unmodified one does and carry the
			// modifiers the parameter asked for. A table that named the
			// keys alone would pass against an SS3 copy that had drifted.
			feed(QByteArray("\033O") + e.final);
			const int plain = rec.keys.size() == 1 ? rec.keys[0].qt_key : 0;
			feed(QByteArray("\033[1;6") + e.final);
			const bool one = rec.keys.size() == 1;
			if (!one || rec.keys[0].qt_key != plain || plain != e.key
			    || !rec.keys[0].ctrl || !rec.keys[0].shift
			    || rec.keys[0].alt)
				wrong << QStringLiteral("%1: SS3 gave 0x%2, CSI 1;6%3 gave %4")
				             .arg(QLatin1String(e.what)).arg(plain, 0, 16)
				             .arg(QLatin1Char(e.final))
				             .arg(one ? QStringLiteral("0x%1 c=%2 s=%3 a=%4")
				                            .arg(rec.keys[0].qt_key, 0, 16)
				                            .arg(int(rec.keys[0].ctrl))
				                            .arg(int(rec.keys[0].shift))
				                            .arg(int(rec.keys[0].alt))
				                      : QStringLiteral("%1 key(s)")
				                            .arg(rec.keys.size()));
		}
		if (!wrong.isEmpty())
			printf("info: modified F-key rows: %s\n",
			       qPrintable(wrong.join(QStringLiteral("; "))));
		CHECK(wrong.isEmpty(),
		      "and Ctrl+Shift+F1 to F4, which arrive as CSI 1;6P to 1;6S, "
		      "decode as the keys the SS3 finals do with the modifiers the "
		      "parameter names");

		// The other half of the same change, and the one the four rows made
		// necessary: S and R are finals a terminal REPLIES with, so a switch
		// reading the final byte alone turns an answer into a keypress. An
		// XTSMGRAPHICS reply is the shape to fear -- it carries a ? prefix,
		// three parameters and the final S -- and nothing in this library
		// asks for one, so without a fixture this guard would be a claim.
		feed("\033[?2;0;1000S");
		const bool no_phantom = rec.keys.isEmpty();
		// The control, which is what says the feed reached the decoder at
		// all: the same final WITHOUT a prefix is still F4.
		feed("\033[1;6S");
		CHECK(no_phantom && rec.keys.size() == 1
		      && rec.keys[0].qt_key == Qt::Key_F4,
		      "while a reply that merely ends in the same final -- an "
		      "XTSMGRAPHICS answer, CSI ? 2;0;1000 S -- is no key at all, "
		      "and the prefixless form is still F4");
	}

	// AND THE CSI <n> ~ TABLE, for the same reason and with a sharper
	// consequence. Two of its twelve function-key rows were checked, 15 and
	// 24 -- and the decoder's own comment says the LINUX CONSOLE sends F1 to
	// F4 as 11~ to 14~ always. Those four rows are the ones a headless
	// server hits first, and not one of them had ever been decoded here.
	{
		const struct { int n; int key; const char *what; } tilde[] = {
			{  1, Qt::Key_Home,     "Home"     },
			{  2, Qt::Key_Insert,   "Insert"   },
			{  3, Qt::Key_Delete,   "Delete"   },
			{  4, Qt::Key_End,      "End"      },
			{  5, Qt::Key_PageUp,   "PageUp"   },
			{  6, Qt::Key_PageDown, "PageDown" },
			// 7 and 8 are the other spelling of Home and End, which the
			// rxvt family sends. Aliases rather than extra keys, and a
			// decoder that dropped one would be silent on a whole terminal.
			{  7, Qt::Key_Home,     "Home (7)" },
			{  8, Qt::Key_End,      "End (8)"  },
			{ 11, Qt::Key_F1,  "F1"  }, { 12, Qt::Key_F2,  "F2"  },
			{ 13, Qt::Key_F3,  "F3"  }, { 14, Qt::Key_F4,  "F4"  },
			{ 15, Qt::Key_F5,  "F5"  }, { 17, Qt::Key_F6,  "F6"  },
			{ 18, Qt::Key_F7,  "F7"  }, { 19, Qt::Key_F8,  "F8"  },
			{ 20, Qt::Key_F9,  "F9"  }, { 21, Qt::Key_F10, "F10" },
			{ 23, Qt::Key_F11, "F11" }, { 24, Qt::Key_F12, "F12" },
			// 28 and 29 are Help and Menu in the same DEC numbering, from
			// xterm's own ctlseqs(1) table -- the one that gives Find as
			// CSI 1~ and Next as CSI 6~, which this list already carries.
			// Menu is the one that was costing something: the router opens
			// a context menu for Qt::Key_Menu, suite_router asserts it,
			// qtty-replay can send it, and no sequence produced it -- so
			// the keyboard route to a context menu existed at every layer
			// except the one bytes arrive at.
			{ 28, Qt::Key_Help, "Help" }, { 29, Qt::Key_Menu, "Menu" },
		};
		QStringList wrong;
		for (const auto &e : tilde) {
			feed("\033[" + QByteArray::number(e.n) + "~");
			if (rec.keys.size() != 1 || rec.keys[0].qt_key != e.key)
				wrong << QStringLiteral("%1 (CSI %2~) gave %3")
				             .arg(QLatin1String(e.what)).arg(e.n)
				             .arg(rec.keys.size() == 1
				                  ? QStringLiteral("key 0x%1")
				                        .arg(rec.keys[0].qt_key, 0, 16)
				                  : QStringLiteral("%1 key(s)")
				                        .arg(rec.keys.size()));
		}
		if (!wrong.isEmpty())
			printf("info: CSI ~ rows that did not decode: %s\n",
			       qPrintable(wrong.join(QStringLiteral("; "))));
		CHECK(wrong.isEmpty() && sizeof(tilde) / sizeof(tilde[0]) == 22,
		      "every one of the twenty-two CSI <n>~ numbers decodes as the "
		      "key it names, the linux console's F1 to F4 among them and "
		      "Menu, which the router has always answered");

		// The gaps, asserted as a set rather than singly: 16, 22 and 25 were
		// never assigned, and a decoder that mapped them would be inventing
		// keys. 16 alone is checked above; the other two had never been fed.
		QStringList invented;
		for (int n : { 16, 22, 25 }) {
			feed("\033[" + QByteArray::number(n) + "~");
			if (!rec.keys.isEmpty()) invented << QString::number(n);
		}
		CHECK(invented.isEmpty(),
		      "and the three numbers nobody ever assigned invent no key");
	}
	// THE MODIFIER PARAMETER ON THE NAVIGATION KEYS, which this decoder
	// parsed and threw away. Six of the CSI <n>~ rows -- Home, Insert,
	// Delete, End, PageUp and PageDown -- were delivered with the three
	// modifier flags written out as false, while the twelve function-key
	// rows beside them read the parameter through emit_function_key(). So
	// Shift+Delete, Ctrl+Home and Shift+PageDown arrived bare: not keys
	// that did nothing, keys that did the UNMODIFIED thing, which in a text
	// field is a deletion where a cut was asked for and a cursor move where
	// a selection was.
	//
	// Asserted against the unmodified form of the same row rather than
	// against a literal key, so a table that drifts fails here rather than
	// agreeing with itself.
	{
		const struct { int n; int key; const char *what; } nav[] = {
			{ 1, Qt::Key_Home,     "Home"     },
			{ 2, Qt::Key_Insert,   "Insert"   },
			{ 3, Qt::Key_Delete,   "Delete"   },
			{ 4, Qt::Key_End,      "End"      },
			{ 5, Qt::Key_PageUp,   "PageUp"   },
			{ 6, Qt::Key_PageDown, "PageDown" },
			{ 7, Qt::Key_Home,     "Home (7)" },
			{ 8, Qt::Key_End,      "End (8)"  },
		};
		QStringList bare;
		for (const auto &e : nav) {
			feed("\033[" + QByteArray::number(e.n) + "~");
			const int plain = rec.keys.size() == 1 ? rec.keys[0].qt_key : 0;
			feed("\033[" + QByteArray::number(e.n) + ";6~");
			const bool one = rec.keys.size() == 1;
			if (!one || rec.keys[0].qt_key != plain || plain != e.key
			    || !rec.keys[0].ctrl || !rec.keys[0].shift
			    || rec.keys[0].alt)
				bare << QStringLiteral("%1 (CSI %2;6~) gave %3")
				            .arg(QLatin1String(e.what)).arg(e.n)
				            .arg(one ? QStringLiteral("0x%1 c=%2 s=%3 a=%4")
				                           .arg(rec.keys[0].qt_key, 0, 16)
				                           .arg(int(rec.keys[0].ctrl))
				                           .arg(int(rec.keys[0].shift))
				                           .arg(int(rec.keys[0].alt))
				                     : QStringLiteral("%1 key(s)")
				                           .arg(rec.keys.size()));
		}
		if (!bare.isEmpty())
			printf("info: navigation rows that lost their modifiers: %s\n",
			       qPrintable(bare.join(QStringLiteral("; "))));
		CHECK(bare.isEmpty() && sizeof(nav) / sizeof(nav[0]) == 8,
		      "and all eight of them carry the modifier parameter, so "
		      "Shift+Delete is a cut and not a delete");
	}

	// A MODIFIER PARAMETER OF ZERO, which is one less than the lowest value
	// the encoding has. xterm's parameter is 1 + a bitmask, so 0 underflows
	// to -1 -- and -1 & 1, -1 & 2 and -1 & 4 are each non-zero, which is
	// every modifier held at once from a value that means none.
	//
	// Not hypothetical: the sabotage entry that removes the prefix guard
	// delivers an XTSMGRAPHICS reply whose second parameter is 0 as F4 with
	// Ctrl, Alt and Shift. A 0 is the default in every other parameter this
	// parser reads, and the default here is no modifiers.
	{
		feed("\033[1;0A");
		const bool none = rec.keys.size() == 1
		    && rec.keys[0].qt_key == Qt::Key_Up && !rec.keys[0].ctrl
		    && !rec.keys[0].alt && !rec.keys[0].shift;
		if (!none)
			printf("info: CSI 1;0A gave %d key(s)%s\n", int(rec.keys.size()),
			       rec.keys.size() == 1
			           ? qPrintable(QStringLiteral(", 0x%1 c=%2 s=%3 a=%4")
			                            .arg(rec.keys[0].qt_key, 0, 16)
			                            .arg(int(rec.keys[0].ctrl))
			                            .arg(int(rec.keys[0].shift))
			                            .arg(int(rec.keys[0].alt)))
			           : "");
		// The control, without which a decoder that had stopped reading the
		// parameter at all would satisfy the line above.
		feed("\033[1;6A");
		CHECK(none && rec.keys.size() == 1 && rec.keys[0].ctrl
		      && rec.keys[0].shift,
		      "while a modifier parameter of 0 is no modifiers rather than "
		      "all three, which is what 1 + a bitmask underflows to");
	}

	// AN OSC THAT IS NEVER TERMINATED, and then a real key. Branch coverage
	// found this one: `if (c == 0x1b) return i;` in parse_string_sequence --
	// the line that abandons a string sequence when a NEW escape arrives
	// inside it -- had never run. Every OSC this suite fed was closed
	// properly, by BEL or by ST.
	//
	// Without it the scanner keeps looking for a terminator that is not
	// coming, and the bytes after the truncated sequence are swallowed into
	// it: not one byte, but up to the 4096-byte cap. A terminal killed
	// mid-write, or a multiplexer that drops bytes, would therefore eat the
	// user's next keystrokes -- and the symptom is a keyboard that has gone
	// dead for no reason a user can see.
	{
		// A background-colour reply, cut off where a terminator should be.
		feed("\033]11;rgb:00/00/00");
		CHECK(rec.keys.isEmpty(),
		      "an unterminated OSC produces no keys while it might still "
		      "be arriving");
		// The new escape is what says the old one is over. This is one
		// feed rather than two, because `feed` clears the recorder and the
		// point is what happens to bytes that arrive AFTER the truncated
		// sequence in the same stream.
		feed("\033]11;rgb:00/00/00\033[A");
		CHECK(rec.keys.size() == 1 && rec.keys[0].qt_key == Qt::Key_Up,
		      "and an escape arriving inside it abandons it, so the key "
		      "that follows is delivered rather than swallowed");
	}

	// A BEL-TERMINATED OSC REPLY, which nothing had ever fed. The comment
	// above says every OSC this suite feeds is "closed properly, by BEL or
	// by ST" -- and the BEL half of that was not true: `\a` appears nowhere
	// in this file, and the only 0x07 it discusses is the one bell() WRITES.
	//
	// parse_string_sequence() has an arm for it --
	// `if (c == 0x07 && pending_[1] == ']') return i + 1;` -- and branch
	// coverage put that line's second condition at `taken 0%`.
	//
	// It is not an exotic input. caps_query() asks OSC 11 for the background
	// and OSC 4 for the palette, and xterm among others terminates an OSC
	// REPLY with BEL rather than ST. So this is what a common terminal
	// answers with, and the ground and palette machinery rests on it.
	//
	// THE ST FORM IS THE CONTROL, and the colours differ on purpose: the
	// second reply cannot pass on the first one's residue, and if both arms
	// failed the fault would be this fixture rather than the BEL.
	{
		feed("\033]11;rgb:1111/2222/3333\033\\");
		const Capabilities st_form = backend.capabilities();
		feed("\033]11;rgb:2e2e/3434/4e4e\a");
		const Capabilities bel_form = backend.capabilities();
		CHECK(st_form.background_known
		      && st_form.background == QColor(0x11, 0x22, 0x33),
		      "an ST-terminated background reply is read, which is the"
		      " control for the BEL form below");
		CHECK(bel_form.background_known
		      && bel_form.background == QColor(0x2e, 0x34, 0x4e),
		      "and a BEL-terminated one is read too, which is how xterm"
		      " closes an OSC reply");
		CHECK(rec.keys.isEmpty() && rec.pastes.isEmpty(),
		      "and neither is typed into the application as input");
	}

	// A TRUNCATED CSI, THEN A NEW ONE -- the CSI counterpart of the
	// unterminated-OSC block above, and the last of 8.552's pair. parse_csi
	// scans forward when the byte where a final should be is not one
	// (0x40..0x7e), and `if (uchar(pending_[j]) == 0x1b) return j;` is what
	// abandons the sequence because a NEW escape has arrived. Branch
	// coverage had it never taken.
	//
	// Without it the scan keeps looking for a plausible final and finds the
	// `[` of the sequence that follows -- 0x5b is in range -- so it consumes
	// the next sequence's introducer and delivers its final byte as a bare
	// keystroke: Up arrives as the letter A. A multiplexer that drops bytes,
	// or a terminal killed mid-write, turns the user's arrow key into a
	// letter in their document.
	//
	// Two feeds, because that is the real arrival pattern: the truncated
	// sequence is already pending when the next one turns up in a later
	// read. One feed would test the same bytes in an order the wire does
	// not produce.
	{
		feed("\033[1;2");
		CHECK(rec.keys.isEmpty(),
		      "a CSI whose final byte has not arrived produces no key while"
		      " it might still be coming");
		feed("\033[A");
		CHECK(rec.keys.size() == 1 && rec.keys[0].qt_key == Qt::Key_Up,
		      "and a new escape abandons it, so the sequence that follows"
		      " decodes as itself rather than losing its introducer");
	}

	// A BEL INSIDE A DCS, WHICH MUST NOT TERMINATE IT. The arm above reads
	// `c == 0x07 && pending_[1] == ']'`, and the second half is the whole of
	// it: BEL closes an OSC and nothing else. Branch coverage put that
	// operand at `taken 0%` even after the BEL-terminated OSC check was
	// added -- feeding an OSC exercises it TRUE, and nothing had ever fed a
	// BEL inside a sequence where it must be ignored.
	//
	// Two arcs on one line, and the first check could not reach the second.
	// That is the per-branch rule turned on this file's own work: a line is
	// not covered because a check made it run.
	//
	// The BEL goes BEFORE the payload on purpose. After it, a broken guard
	// would terminate the DCS with the hex already read and `truecolor`
	// would come out true either way -- the check would pass against the
	// fault. Before it, a broken guard ends the sequence early and
	// `524742=38` is delivered as nine keystrokes, so the key count says it.
	{
		feed("\033P1+r\a524742=38\033\\\033[A");
		CHECK(rec.keys.size() == 1 && rec.keys[0].qt_key == Qt::Key_Up,
		      "a BEL inside a DCS does not close it, so the sequence is"
		      " consumed whole and the arrow key after it is the only key"
		      " delivered");
	}

	// AN ST SPLIT ACROSS TWO READS. parse_string_sequence tests
	// `c == 0x1b && i + 1 < pending_.size() && pending_[i + 1] == '\\'`,
	// and the middle operand was at `taken 0%`: an ESC had never been the
	// LAST byte of a pending sequence. When it is, that test fails and the
	// line below it -- `if (c == 0x1b) return i;` -- abandons the sequence,
	// throwing the reply away.
	//
	// One byte cannot decide it. A trailing ESC is either the first half of
	// an ST closing this sequence or the start of a new one abandoning it,
	// and which depends on the byte that has not arrived. Deciding early
	// picks the wrong one half the time; waiting is right for both.
	//
	// A terminal writes a reply in one write(), but a reader does not get
	// one read per write: a buffer boundary, several replies at once, or a
	// multiplexer in between all split it. collect_caps() reads in a loop
	// until the DA1 fence for exactly that reason.
	{
		feed("\033]11;rgb:4444/5555/6666\033");
		feed("\\");
		const Capabilities split = backend.capabilities();
		CHECK(split.background_known
		      && split.background == QColor(0x44, 0x55, 0x66),
		      "a reply whose ST is split across two reads is still read,"
		      " rather than abandoned at the trailing escape");
	}

	// THE FOREGROUND HALF OF THE GROUND REPUBLISH, which had never fired.
	// The arrival path tests `reported_fg() != was_fg || reported_bg() !=
	// was_bg` and republishes the PAIR; branch coverage put the fg operand
	// at `taken 0%` while the bg one ran 17 per cent of the time. So the
	// entry that records this says the ground is a pair, and only one half
	// of it had ever moved a published value.
	//
	// Every OSC 10 fixture in this file goes through caps_of(), which is
	// scan_caps() -- a different reader that publishes nothing. That is why
	// the gap survived a dozen foreground checks.
	//
	// Asserted through Color::luminance(), which reads the GLOBAL store that
	// publish_ground() writes. capabilities() cannot see this: it recomputes
	// from caps_ on every call, so it answered correctly throughout and is
	// exactly the reader that hid the fault this branch was added for.
	{
		feed("\033]11;rgb:1010/1010/1010\033\\");
		feed("\033]10;rgb:2020/2020/2020\033\\");
		const Color dflt;
		const int fg_dark = dflt.luminance(true);
		const int bg_before = dflt.luminance(false);
		// The foreground alone moves, from near-black to near-white. The
		// background is not re-sent, so a republish keyed on the bg would
		// not fire and the fg would stay where it was.
		feed("\033]10;rgb:f0f0/f0f0/f0f0\033\\");
		const int fg_light = dflt.luminance(true);
		const int bg_after = dflt.luminance(false);
		CHECK(fg_light > fg_dark && bg_after == bg_before,
		      "a foreground reply alone republishes the ground, so the"
		      " luminance a Default reads follows it while the background"
		      " stays where the earlier reply put it");
	}

	// -- a bare Escape ---------------------------------------------------------
	//
	// ESC prefixes every escape sequence, so a lone one is only distinguishable
	// by knowing that nothing followed it -- which is a policy, not a table
	// entry. The decoder returned "still arriving" for a single ESC and waited
	// for ever, and if a byte turned up later it was read as Alt-<char>. Both
	// surveyed applications close their dialogs with Escape.
	//
	// Driving it needs the event loop turned, because the answer arrives on a
	// TIMER rather than on a byte. processEvents() alone returns immediately
	// and would assert on a timer that has not fired.
	const auto settle = [&](int ms) {
		QElapsedTimer t;
		t.start();
		while (t.elapsed() < ms) {
			QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
			usleep(1000);
		}
	};
	// Sends without clearing the recorder, so a sequence arriving in two
	// reads can be asserted on as one event.
	const auto send = [&](const QByteArray &bytes) {
		feeder.send(bytes);
		QCoreApplication::processEvents();
	};

	feed("\033");
	CHECK(rec.keys.isEmpty(), "a bare Escape is not delivered immediately");
	settle(escape_flush_ms() + 80);
	CHECK(rec.keys.size() == 1 && rec.keys[0].qt_key == Qt::Key_Escape
	      && !rec.keys[0].alt && rec.keys[0].text.isEmpty(),
	      "and becomes Key_Escape once the window closes with nothing behind it");

	// The control, and the thing the timeout is a trade against. Measured in
	// xterm 398 under Xvfb with metaSendsEscape on: Alt-a arrives as ONE
	// read() of two bytes, `\033a`, and a lone Escape as one read() of one
	// byte. So locally the two never need the timer at all -- it exists only
	// for a link that splits them.
	feed("\033a");
	CHECK(rec.keys.size() == 1 && rec.keys[0].alt
	      && rec.keys[0].text == QStringLiteral("a"),
	      "Alt-a delivered in one read is still Alt-a");
	settle(escape_flush_ms() + 80);
	CHECK(rec.keys.size() == 1,
	      "and no Escape is invented behind it");

	// The same two bytes SPLIT across two reads. This is the case the whole
	// policy is about: too short a window turns a slow link's Alt-a into
	// Escape followed by a stray letter.
	//
	// The gap is a FIXED 10 ms rather than a fraction of the window, and that
	// is the difference between a check and a tautology. Derived from the
	// constant it merely says "a byte inside the window counts", which is true
	// at any window size -- measured, with the window sabotaged to 1 ms this
	// check went on passing because the gap shrank with it. 10 ms is a real
	// requirement instead: it is the whole of tmux 3.5a's default escape-time,
	// so a window that cannot absorb it is shorter than what the most common
	// thing in the middle already thinks is enough.
	const int split_gap_ms = 10;
	feed("\033");
	settle(split_gap_ms);
	send("a");
	CHECK(rec.keys.size() == 1 && rec.keys[0].alt
	      && rec.keys[0].text == QStringLiteral("a"),
	      "Alt-a split across two reads inside the window is still Alt-a");

	// AND ALT PLUS A MULTI-BYTE CHARACTER, split inside the character. The
	// Alt path measures its span from offset 1 rather than 0, so it is a
	// second call site of the same framing with its own wait, and the
	// check above cannot reach it: `a` is one byte and completes the moment
	// it lands.
	feed("\033");
	settle(split_gap_ms);
	send("\xc3");
	CHECK(rec.keys.isEmpty(),
	      "Alt and half a character produces no key either, the Alt path"
	      " framing its character the same way the plain path does");
	send("\xa9");
	CHECK(rec.keys.size() == 1 && rec.keys[0].alt
	      && rec.keys[0].text == QString::fromUtf8("\xc3\xa9"),
	      "and the rest of the character completes it as Alt with that"
	      " character, not as two keys or none");

	// And a whole CSI split the same way, since a function key on a slow link
	// arrives in pieces exactly as Alt does.
	feed("\033");
	settle(split_gap_ms);
	send("[A");
	CHECK(rec.keys.size() == 1 && rec.keys[0].qt_key == Qt::Key_Up,
	      "and a CSI split after its ESC is still the key it spells");

	// Escape pressed twice. Before this the second ESC made the first one
	// look like Alt held with an escape character, which no widget handles --
	// so the commonest way of being sure a dialog closes delivered nothing
	// twice over.
	feed("\033\033");
	CHECK(rec.keys.size() == 1 && rec.keys[0].qt_key == Qt::Key_Escape
	      && !rec.keys[0].alt,
	      "ESC ESC delivers an Escape rather than Alt held with an escape");
	settle(escape_flush_ms() + 80);
	CHECK(rec.keys.size() == 2 && rec.keys[1].qt_key == Qt::Key_Escape,
	      "and the second one follows when its own window closes");

	// AND THE WINDOW IS OVERRIDABLE, which coverage found nobody had
	// exercised. escape_flush_ms() says in its own comment that it is
	// overridable "in the shape and with the bounds QTTY_PROBE_MS already
	// uses", and QTTY_PROBE_MS has a check -- so of two readers written to
	// one shape, one was tested and the override branch of the other had
	// never run. That is the same one-of-two-copies shape the framing and
	// the cursor-key table each cost a commit for, in the suite instead of
	// the source.
	//
	// Asserted against the fallback rather than against 50, so the check
	// says what the bounds DO -- take a value in range, refuse one outside
	// it -- and does not go stale if the default moves.
	{
		const QByteArray saved = qgetenv("QTTY_ESCAPE_MS");
		const int fallback = escape_flush_ms();
		qputenv("QTTY_ESCAPE_MS", "250");
		const int honoured = escape_flush_ms();
		qputenv("QTTY_ESCAPE_MS", "0");             // below the bound
		const int zero = escape_flush_ms();
		qputenv("QTTY_ESCAPE_MS", "60001");         // above it
		const int over = escape_flush_ms();
		qputenv("QTTY_ESCAPE_MS", "soon");          // not a number at all
		const int junk = escape_flush_ms();
		if (saved.isEmpty()) qunsetenv("QTTY_ESCAPE_MS");
		else                 qputenv("QTTY_ESCAPE_MS", saved);
		const int restored = escape_flush_ms();
		if (honoured != 250 || zero != fallback || over != fallback
		    || junk != fallback || restored != fallback)
			printf("info: QTTY_ESCAPE_MS gave %d for 250, %d for 0, %d for "
			       "60001, %d for junk, %d restored, against a fallback of "
			       "%d\n", honoured, zero, over, junk, restored, fallback);
		CHECK(honoured == 250 && zero == fallback && over == fallback
		      && junk == fallback && restored == fallback,
		      "QTTY_ESCAPE_MS is honoured inside its bounds and refused "
		      "outside them, which is what its twin QTTY_PROBE_MS already "
		      "asserts");
	}

	// -- SGR 1006 mouse. Unreachable before: the backend never enabled the
	//    mode and the decoder had no branch for it.
	feed("\033[<0;34;12M");
	CHECK(rec.mice.size() == 1 && rec.mice[0].press
	      && rec.mice[0].button == 1 && rec.mice[0].cell == QPoint(33, 11),
	      "SGR mouse press decodes with 0-based cell");
	// A PARAMETER LONGER THAN AN INT, which nothing fed this decoder
	// before. ECMA-48 bounds a CSI's parameter COUNT and not a parameter's
	// VALUE, so the digits arrive from the terminal unbounded while the
	// accumulator is an `int` -- and the sequence cap bounds the buffer's
	// LENGTH, which is a different quantity. Signed overflow is undefined
	// behaviour, and the wrapped value then reaches
	// `InputRouter::on_mouse()`, which multiplies a cell by the cell size.
	//
	// Measured before the cap: `CSI < 0 ; 99999999999 ; 1 M` decoded to
	// cell y = 1215752190, which is 99999999999 wrapped into 32 bits. That
	// is not a cell any terminal has, and 1215752190 * 19 overflows again
	// one layer up.
	//
	// The assertable property is that a parameter SATURATES rather than
	// wraps, which is checkable where "there is no undefined behaviour" is
	// not. Paired with a legitimate four-digit coordinate, because a
	// decoder that refused every large number would pass the first half:
	// 1000 columns is a plausible terminal and must arrive exactly.
	feed("\033[<0;99999999999;1M");
	const bool col_capped = rec.mice.size() == 1
	                     && rec.mice[0].cell.x() > 0
	                     && rec.mice[0].cell.x() <= kCsiParamCap;
	const int col_got = rec.mice.isEmpty() ? -1 : rec.mice[0].cell.x();
	feed("\033[<0;1;99999999999M");
	const bool row_capped = rec.mice.size() == 1
	                     && rec.mice[0].cell.y() > 0
	                     && rec.mice[0].cell.y() <= kCsiParamCap;
	const int row_got = rec.mice.isEmpty() ? -1 : rec.mice[0].cell.y();
	printf("info: an 11-digit coordinate decodes to %d (col) and %d (row),"
	       " cap %d\n", col_got, row_got, kCsiParamCap);
	CHECK(col_capped && row_capped,
	      "a CSI parameter too large for an int saturates rather than "
	      "wrapping, in either mouse axis");
	// THE OTHER END OF THE SAME PARAMETER, and the one with no cap to
	// reach: SGR coordinates are 1-based, so a 0 is one below the lowest
	// value the encoding has and the conversion to a 0-based cell
	// underflows. Measured before the floor: a report naming column 0
	// reached InputRouter::on_mouse() as cell -1, which delivered a
	// QMouseEvent to the top level at local x = -7 -- outside the widget
	// that received it -- and moved QCursor::pos() there with it.
	feed("\033[<0;0;0M");
	const bool floored = rec.mice.size() == 1
	                  && rec.mice[0].cell == QPoint(0, 0);
	// And it is still the press it was. What a malformed coordinate makes
	// doubtful is the position, not the button, which is the whole reason
	// this is clamped rather than dropped.
	const bool still_press = rec.mice.size() == 1 && rec.mice[0].press
	                      && rec.mice[0].button == 1;
	if (!floored)
		printf("info: CSI <0;0;0M gave %d event(s)%s\n", int(rec.mice.size()),
		       rec.mice.size() == 1
		           ? qPrintable(QStringLiteral(", cell (%1,%2)")
		                            .arg(rec.mice[0].cell.x())
		                            .arg(rec.mice[0].cell.y()))
		           : "");
	// The control, which has to be a cell that is NOT the corner: a
	// decoder that answered (0,0) to everything would satisfy the line
	// above and nothing else.
	feed("\033[<0;3;2M");
	CHECK(floored && still_press && rec.mice.size() == 1
	      && rec.mice[0].cell == QPoint(2, 1),
	      "a mouse coordinate of 0 lands on the nearest cell rather than "
	      "below the grid, and still arrives as the press it was");
	feed("\033[<0;1000;640M");
	CHECK(rec.mice.size() == 1 && rec.mice[0].cell == QPoint(999, 639),
	      "while a four-digit coordinate a real terminal could send arrives "
	      "exactly, so the cap is not a refusal of large numbers");

	feed("\033[<0;34;12m");
	CHECK(rec.mice.size() == 1 && rec.mice[0].release,
	      "SGR mouse release decodes");
	feed("\033[<64;5;5M");
	CHECK(rec.mice.size() == 1 && rec.mice[0].wheel == 1
	      && !rec.mice[0].press && !rec.mice[0].release,
	      "wheel is neither a press nor a release");
	// Bit 1 is the axis. 66 and 67 are wheel-left and wheel-right, and reading
	// bit 0 alone made them identical to 64 and 65 -- a sideways scroll came
	// out as a vertical one. Asserted as the axes being separate, which is
	// what was broken, rather than as the four values.
	feed("\033[<66;5;5M");
	const int hl = rec.mice.isEmpty() ? 0 : rec.mice[0].wheel_x;
	const int hlv = rec.mice.isEmpty() ? 9 : rec.mice[0].wheel;
	feed("\033[<67;5;5M");
	const int hr = rec.mice.isEmpty() ? 0 : rec.mice[0].wheel_x;
	feed("\033[<65;5;5M");
	const int vx = rec.mice.isEmpty() ? 9 : rec.mice[0].wheel_x;
	CHECK(hl != 0 && hr != 0 && hl != hr && hlv == 0 && vx == 0,
	      "the two wheel axes decode separately");
	feed("\033[<32;7;3M");
	CHECK(rec.mice.size() == 1 && rec.mice[0].motion, "drag decodes as motion");

	// The whole button word, not just its low two bits. Bit 128 marks buttons
	// 8..11 and masking it off was an impersonation rather than a fallback:
	// 128 became a LEFT press, 129 a middle one and 130 a RIGHT one, which
	// fires a context menu. Low bits 3 is the protocol's "no button" and is
	// now 0 rather than a fourth button number.
	//
	// Asserted as the relationship that was broken -- the extended buttons are
	// distinct from the plain ones and from each other -- rather than as four
	// literals, since the numbering is this decoder's own.
	feed("\033[<128;5;5M");
	const int back = rec.mice.isEmpty() ? -1 : rec.mice[0].button;
	feed("\033[<129;5;5M");
	const int fwd = rec.mice.isEmpty() ? -1 : rec.mice[0].button;
	feed("\033[<130;5;5M");
	const int ext = rec.mice.isEmpty() ? -1 : rec.mice[0].button;
	CHECK(back > 3 && fwd > 3 && ext > 3 && back != fwd && fwd != ext,
	      "an extended mouse button is not one of the first three");
	feed("\033[<35;5;5M");
	CHECK(rec.mice.size() == 1 && rec.mice[0].motion && rec.mice[0].button == 0,
	      "and a bare motion report carries no button at all");

	// Bits 4, 8 and 16 are shift, meta and control, and they were decoded by
	// nothing at all. Checked one at a time and then together, because a
	// decoder that returned all three for any modifier would satisfy a check
	// on the combination alone.
	feed("\033[<4;5;5M");
	const bool sh = !rec.mice.isEmpty() && rec.mice[0].shift
	             && !rec.mice[0].ctrl && !rec.mice[0].alt;
	feed("\033[<16;5;5M");
	const bool ct = !rec.mice.isEmpty() && rec.mice[0].ctrl
	             && !rec.mice[0].shift && !rec.mice[0].alt;
	feed("\033[<20;5;5M");
	const bool both = !rec.mice.isEmpty() && rec.mice[0].ctrl && rec.mice[0].shift
	               && rec.mice[0].button == 1;
	CHECK(sh && ct && both, "a click carries its keyboard modifiers");

	// -- bracketed paste. The point of the mode is that a newline inside the
	//    paste is text and not Return, so that is the case worth checking.
	feed("\033[200~hello\nworld\033[201~");
	CHECK(rec.pastes.size() == 1 && rec.pastes[0] == QStringLiteral("hello\nworld"),
	      "bracketed paste arrives whole, newline included");
	CHECK(rec.keys.isEmpty(), "no key events are fabricated from pasted text");

	// -- focus reporting
	feed("\033[I");
	CHECK(rec.focus.size() == 1 && rec.focus[0], "CSI I is focus in");
	feed("\033[O");
	CHECK(rec.focus.size() == 1 && !rec.focus[0], "CSI O is focus out");

	// -- a sequence split across reads must not be mis-decoded. The old
	//    decoder read a fixed three bytes and would have consumed half of
	//    this as an unknown key, desynchronising everything after it.
	rec.clear();
	feeder.send("\033[<0;10");
	QCoreApplication::processEvents();
	CHECK(rec.mice.isEmpty(), "a partial CSI produces nothing yet");
	feeder.send(";4M");
	QCoreApplication::processEvents();
	CHECK(rec.mice.size() == 1 && rec.mice[0].cell == QPoint(9, 3),
	      "the sequence completes on the next read");

	// -- UTF-8 input. The suite fed only ASCII before, which is exactly why
	//    a Latin-1 single-byte decode survived here: every character it was
	//    ever given was one byte, and one byte is where the two agree.
	feed(QString::fromUtf8("\u00e9").toUtf8());
	CHECK(rec.keys.size() == 1
	      && rec.keys[0].text == QString::fromUtf8("\u00e9"),
	      "a two-byte character is one key event, not two");
	feed(QString::fromUtf8("\u6f22").toUtf8());
	CHECK(rec.keys.size() == 1
	      && rec.keys[0].text == QString::fromUtf8("\u6f22"),
	      "a three-byte character is one key event, not three");
	feed(QString::fromUtf8("\U0001F389").toUtf8());
	CHECK(rec.keys.size() == 1
	      && rec.keys[0].text == QString::fromUtf8("\U0001F389"),
	      "a four-byte character is one key event carrying a surrogate pair");

	// Split across two reads, which a terminal does at any byte. The CSI
	// parser already had to handle this; so does a character.
	{
		const QByteArray utf8 = QString::fromUtf8("\u6f22").toUtf8();
		rec.clear();
		feeder.send(utf8.left(2));
		QCoreApplication::processEvents();
		CHECK(rec.keys.isEmpty(), "a partial UTF-8 sequence produces nothing yet");
		feeder.send(utf8.mid(2));
		QCoreApplication::processEvents();
		CHECK(rec.keys.size() == 1
		      && rec.keys[0].text == QString::fromUtf8("\u6f22"),
		      "the character completes on the next read");
	}

	// A stray continuation byte is not a character and must not be delivered
	// as one -- passing it on as Latin-1 is what the old decode did.
	feed(QByteArray(1, char(0xA9)));
	CHECK(rec.keys.isEmpty(), "a stray continuation byte is dropped, not delivered");

	// Alt with a non-ASCII key: the same sequence decode, one byte later.
	feed(QByteArray("\033") + QString::fromUtf8("\u00e9").toUtf8());
	CHECK(rec.keys.size() == 1 && rec.keys[0].alt
	      && rec.keys[0].text == QString::fromUtf8("\u00e9"),
	      "Alt with a two-byte character is one key event");
	feed(QByteArray("\033a"));
	CHECK(rec.keys.size() == 1 && rec.keys[0].alt
	      && rec.keys[0].text == QStringLiteral("a"),
	      "Alt with an ASCII character still works");

	// One byte and two were checked; THREE and FOUR were not, and branch
	// coverage said so -- `len = 3` and `len = 4` had never been assigned.
	// The lead byte decides how many continuation bytes belong to the key,
	// and a wrong length is not a wrong character but several: the extra
	// bytes stay in the buffer and decode as junk keys of their own.
	//
	// Asserted over the whole population, one to four bytes, because the
	// two that were checked are the two anybody would write.
	{
		const struct { const char *utf8; const char *what; } wide[] = {
			{ "a",  "one byte"    },
			{ "\u00e9", "two bytes"   },      // e-acute
			{ "\u3042", "three bytes" },      // HIRAGANA A
			{ "\U0001F389", "four bytes" },   // party popper
		};
		QStringList bad;
		for (const auto &w : wide) {
			const QString want = QString::fromUtf8(w.utf8);
			feed(QByteArray("\033") + want.toUtf8());
			if (rec.keys.size() != 1 || !rec.keys[0].alt
			    || rec.keys[0].text != want)
				bad << QStringLiteral("%1: %2 key(s)")
				           .arg(QLatin1String(w.what)).arg(rec.keys.size());
		}
		if (!bad.isEmpty())
			printf("info: Alt with a multi-byte character: %s\n",
			       qPrintable(bad.join(QStringLiteral("; "))));
		CHECK(bad.isEmpty(),
		      "Alt with a character of one, two, three or four bytes is one "
		      "key event carrying the whole character");

		// AND SPLIT ACROSS TWO READS, which is the case a terminal actually
		// produces: bytes arrive in whatever chunks the pty hands over, and
		// over ssh a three-byte character is routinely cut in half. The
		// decoder must wait rather than decode what it has.
		feed(QByteArray("\033\xe3\x81"));
		CHECK(rec.keys.isEmpty(),
		      "half of a multi-byte Alt character produces nothing yet");
		feeder.send(QByteArray("\x82"));
		QCoreApplication::processEvents();
		CHECK(rec.keys.size() == 1 && rec.keys[0].alt
		      && rec.keys[0].text == QString::fromUtf8("\u3042"),
		      "and the rest of it completes the same one key");
	}

	// -- plain text still works, and is what most input is
	feed("hi");
	CHECK(rec.keys.size() == 2 && rec.keys[0].text == QStringLiteral("h"),
	      "plain characters still decode");

	// ------------------------------------------ section 5.7: what the terminal says
	// The reply parser, driven directly. It is separate from the I/O for
	// exactly this reason: a terminal that answers the graphics query and not
	// the colour one, or answers out of order, or splits a reply across two
	// reads, is a line of test here and a flaky experiment against a live
	// terminal otherwise.
	{
		const auto caps_of = [](const QByteArray &b) {
			TermCaps c;
			scan_caps(b, c);
			return c;
		};

		// -- kitty. OK means yes; an error status proves the protocol is
		//    there but is still refused, because a terminal that cannot take
		//    one 1x1 direct pixel is not one to send an image to.
		CHECK(caps_of("\033_Gi=31;OK\033\\").kitty, "kitty OK is accepted");
		CHECK(!caps_of("\033_Gi=31;ENOTSUP:nope\033\\").kitty,
		      "a kitty error status is not");
		CHECK(!caps_of("\033[<0;1;1M").kitty, "and no APC at all is not");
		// The compressed query is a second id, and each answer is its own.
		CHECK(caps_of("\033_Gi=32;OK\033\\").kitty_zlib
		      && !caps_of("\033_Gi=32;OK\033\\").kitty,
		      "an OK to i=32 says the terminal inflates o=z, and not more");
		CHECK(caps_of("\033_Gi=31;OK\033\\").kitty
		      && !caps_of("\033_Gi=31;OK\033\\").kitty_zlib,
		      "and an OK to i=31 alone sends pictures uncompressed");
		CHECK(!caps_of("\033_Gi=310;OK\033\\").kitty,
		      "an id is a whole key: i=310 is not i=31");
		CHECK(caps_query().contains("i=32,") && caps_query().contains(",o=z;"),
		      "and the batched query asks the compressed question");
		// The control (8.810): a terminal that answers OK to a payload that
		// cannot inflate answers OK to anything, and its i=32 means nothing.
		CHECK(!caps_of("\033_Gi=32;OK\033\\\033_Gi=33;OK\033\\").kitty_zlib
		      && caps_of("\033_Gi=32;OK\033\\\033_Gi=33;EINVAL:no\033\\")
		             .kitty_zlib,
		      "an OK to the broken-zlib control voids the OK to i=32");
		CHECK(caps_query().contains("i=33,s=1,v=1,a=q,t=d,f=24,o=z;AAAA\033"),
		      "and the batched query asks the control with data that is not zlib");
		// Frame edits: kitty answers an edit of frame 1 `i=34,r=1;OK`.
		CHECK(caps_of("\033_Gi=34,r=1;OK\033\\").kitty_frames
		      && !caps_of("\033_Gi=34;OK\033\\").kitty_frames
		      && !caps_of("\033_Gi=34,r=1;OK\033\\\033_Gi=33;OK\033\\")
		              .kitty_frames,
		      "a frame edit is believed from its own answer, and not where"
		      " the broken-zlib control was answered OK");
		// The media APC (8.816): what it plays, and where.
		{
			const TermCaps m = caps_of("\033_media;a=q;v=1,pcm=s16le,"
			                           "rates=8000-192000,ch=1:2,socket=tcp:"
			                           "127.0.0.1:4242,token=ab12\033\\");
			CHECK(m.media_pcm == "s16le" && m.media_rate_lo == 8000
			      && m.media_rate_hi == 192000 && m.media_ch_lo == 1
			      && m.media_ch_hi == 2 && m.media_port == 4242
			      && m.media_token == "ab12",
			      "a media answer names its format, rates, channels and socket");
			CHECK(caps_of("\033_media;a=q;v=1\033\\").media_pcm.isEmpty(),
			      "and one that plays nothing says so with v=1 alone");
			CHECK(caps_of("\033_media;a=q;v=1,pcm=s16le,rates=8000-48000,"
			              "ch=1:2,socket=tcp:10.0.0.1:4242,token=ab\033\\")
			          .media_port == 0,
			      "and a socket that is not this machine's loopback is not taken");
			CHECK(caps_query().contains("\033_media;a=q\033\\")
			      && caps_query().indexOf("\033_media;a=q")
			             < caps_query().indexOf("\033[c"),
			      "and the batched query asks it before the fence");
		}
		CHECK(caps_of("\033]99;i=qtty-query:p=?;a=focus,report:p=title\033\\")
		              .notify_report
		          && caps_of("\033]99;i=qtty-query:p=?;a=focus:p=title\033\\").notify
		          && !caps_of("\033]99;i=qtty-query:p=?;a=focus:p=title\033\\")
		                  .notify_report
		          && !caps_of("\033]99;i=qtty-query:p=?;\033\\").notify
		          && caps_query().indexOf("\033]99;i=qtty-query:p=?;")
		                 < caps_query().indexOf("\033[c")
		          && caps_query().contains("\033]99;i=qtty-query:p=?;"),
		      "the notification query goes before the fence, its answer says"
		      " what is shown and reported, and its echo is no answer");
		CHECK(caps_query().contains("i=34,r=1,s=1,v=1,a=f,")
		      && caps_query().indexOf("a=d,d=I,i=34") > caps_query().indexOf("a=f,"),
		      "and the batched query edits a stored pixel, then frees it");
		CHECK(caps_of("\033[>4;0m").modify_other_keys
		          && !caps_of("\033[4;2m").modify_other_keys
		          && caps_query().indexOf("\033[?4m") >= 0
		          && caps_query().indexOf("\033[?4m") < caps_query().indexOf("\033[c"),
		      "XTQMODKEYS is asked before the fence, and CSI > 4 ; n m says"
		      " modifyOtherKeys where an SGR of the same digits does not");

		// -- device attributes, and the trap: searching for the text "4"
		//    matches the 4 inside 14, the DEC national-replacement-character
		//    attribute, and reports sixel on a terminal that has none.
		CHECK(caps_of("\033[?62;4;22c").sixel, "DA attribute 4 means sixel");
		// Captured from xterm 398 under `-ti vt340`, byte for byte, rather
		// than composed here. Every other DA1 fixture in this file opens
		// with 62 -- a VT220, which is what the specification's example
		// shows -- and no terminal installed on this machine says that:
		// xterm answers 63, a VT320. Nothing is wrong with the code, which
		// ignores the device class on purpose, and that is exactly why it
		// went unnoticed. A suite whose fixtures were all written from the
		// specification agrees with the specification, and a stand-in
		// reproduces the half of a tool its author has seen.
		CHECK(caps_of("\033[?63;1;2;4;6;9;15;16;22;28c").sixel,
		      "and a real xterm's own answer is read the same way");
		CHECK(!caps_of("\033[?62;14;22c").sixel,
		      "but the 4 inside 14 does not (parsed as a list, not searched)");
		CHECK(caps_of("\033[?62;14;22c").answered, "either way DA1 is the fence");
		CHECK(!caps_of("\033[?62;4;22").answered, "an unterminated DA1 is not");

		// -- window operations. Height first: xterm reports rows before
		//    columns throughout, and swapping them stretches every image by
		//    the cell aspect -- a wrong picture rather than a missing one.
		CHECK(caps_of("\033[6;19;10t").cell_px == QSize(10, 19),
		      "the cell report is height then width");
		CHECK(caps_of("\033[4;760;800t").text_px == QSize(800, 760),
		      "and so is the text-area report");
		CHECK(!caps_of("\033[6;0;10t").cell_px.isValid(),
		      "a zero dimension is refused rather than stored");
		// AND THE OTHER END OF THE SAME FIELD, which is the end with a
		// consumer. scan_uint() stops accumulating at a million, so an
		// eleven-digit reply stores 9999999 rather than wrapping -- and
		// for_terminal() multiplies that by an image's width BEFORE
		// dividing, which is a product nothing bounded. Measured against
		// this machine's own numbers:
		//
		//     image 214 px * cell 9999999 = 2139999786   fits
		//     image 215 px * cell 9999999 = 2149999785   past INT_MAX
		//     image 800 px * cell 9999999 = 7999999200
		//
		// and 800 px is an ordinary 80-column frame at a 10-pixel cell, so
		// the overflow is reachable by every picture rather than by a
		// large one. Signed overflow is undefined and whatever survives it
		// is handed to QImage::scaled() as a size.
		//
		// The control is in the same condition on purpose: a parser that
		// refused every cell report would satisfy the first half alone.
		CHECK(!caps_of("\033[6;9999999;9999999t").cell_px.isValid()
		      && caps_of("\033[6;19;10t").cell_px == QSize(10, 19),
		      "a cell no terminal could have is refused rather than stored, "
		      "while the one a terminal really reports still arrives");

		// -- XTGETTCAP, asked instead of trusting $COLORTERM.
		CHECK(caps_of("\033P1+r524742=38\033\\").truecolor, "RGB in a tcap reply");
		CHECK(caps_of("\033P1+r5463\033\\").truecolor, "Tc in a tcap reply");
		CHECK(!caps_of("\033P0+r524742\033\\").truecolor,
		      "but a 0 reply is the terminal saying it has neither");
		CHECK(!caps_of("\033P1+r4photo=1\033\\").truecolor,
		      "and an unrelated capability is not truecolor");
		// -- REP, asked alone (8.815): xterm answers 0 to a request naming
		//    several capabilities as soon as one is missing.
		CHECK(caps_of("\033P1+r726570=2570316325635c455b2570322537423125372d2564"
		              "62\033\\").rep,
		      "rep in a tcap reply");
		CHECK(!caps_of("\033P0+r726570\033\\").rep
		      && !caps_of("\033P1+r524742\033\\").rep,
		      "but not from a 0 reply, nor from a reply naming only RGB");
		{
			const TermCaps both = caps_of("\033P1+r524742\033\\"
			                              "\033P1+r726570=1b\033\\");
			const TermCaps after_no = caps_of("\033P0+r524742\033\\"
			                                  "\033P1+r726570=1b\033\\");
			CHECK(both.truecolor && both.rep && after_no.rep && !after_no.truecolor,
			      "every tcap reply is read, not the first one alone");
		}
		CHECK(caps_query().contains("\033P+q726570\033\\"),
		      "and rep is asked in a request of its own, so a terminal without"
		      " it keeps direct colour");

		// -- OSC 11, where each component is scaled by ITS OWN width. Reading
		//    two digits per field turns white into near-black on every
		//    terminal that answers in the short form.
		const TermCaps white = caps_of("\033]11;rgb:f/f/f\033\\");
		CHECK(white.bg_known && white.bg[0] == 255 && white.bg[1] == 255
		      && white.bg[2] == 255, "rgb:f/f/f is white, not near-black");
		const TermCaps dark = caps_of("\033]11;rgb:2e2e/3434/4e4e\033\\");
		CHECK(dark.bg_known && dark.bg[0] == 0x2e && dark.bg[1] == 0x34
		      && dark.bg[2] == 0x4e, "and a four-digit reply scales to itself");
		CHECK(!caps_of("\033]11;rgb:\033\\").bg_known,
		      "a truncated colour reply sets nothing");

		// -- OSC 10, the FOREGROUND, read by the same scanner with one
		//    digit changed. It is asked for because the background alone
		//    cannot say whether the terminal is dark: that is a comparison
		//    between a background and its own foreground, and a background
		//    weighed against a fixed midpoint has no floor between its
		//    operands to make the comparison safe.
		const TermCaps pale = caps_of("\033]10;rgb:d0d0/d0d0/d0d0\033\\");
		CHECK(pale.fg_known && pale.fg[0] == 0xd0 && pale.fg[1] == 0xd0
		      && pale.fg[2] == 0xd0, "an OSC 10 reply is read as the foreground");
		CHECK(!pale.bg_known,
		      "and lands in the foreground only -- the two replies are"
		      " separate facts and a terminal may answer either alone");
		CHECK(caps_of("\033]10;rgb:f/f/f\033\\").fg[0] == 255,
		      "and is scaled by its own digit width like the background");
		CHECK(!caps_of("\033]10;rgb:\033\\").fg_known,
		      "a truncated foreground reply sets nothing either");
		// AND A REPLY WHOSE SEPARATORS ARE NOT SLASHES, which is the only
		// input that reaches the separator guard. The two truncation checks
		// above cannot: both stop before a channel has digits, so the
		// digits guard fires and the separator guard is never asked.
		// Measured by disabling the separator guard and watching them both
		// pass -- the sabotage target refused the entry, which is how this
		// was found.
		//
		// With that guard gone the `++j` after it still runs, so the parser
		// steps over whatever stood where a slash should be and reads three
		// perfectly good channels out of `rgb:ff:ff:ff` -- a colour the
		// terminal never sent, from a reply no terminal would write.
		CHECK(!caps_of("\033]10;rgb:ff:ff:ff\033\\").fg_known,
		      "and a reply whose channel separators are not slashes sets"
		      " nothing, which is the one truncation the digits guard does"
		      " not already refuse");
		// EVERY PREFIX OF EVERY REPLY, which is where this parser's untaken
		// branches are. Coverage on term_caps.cpp reads 100 per cent of lines
		// and "taken at least once: 74.67% of 379" branches -- 65 arcs after
		// dropping the (throw) ones, and the top of that list is every
		// short-circuit clause of every bounds guard: `j + 5 >= b.size()`,
		// `j >= b.size() || b[j] != ';'` and their kind. The fixtures above
		// feed well-formed replies, so the bail-out clauses are never asked.
		//
		// A strict prefix may legitimately teach LESS than the whole reply. It
		// must never teach MORE, and that is the assertion -- rather than a
		// list of expected values per prefix, which would be this file
		// restating the parser.
		//
		// WHAT THIS DOES AND DOES NOT DEFEND, measured rather than assumed,
		// because the first version of this comment claimed the sanitizer arm
		// judged it and that is false.
		//
		// It catches OVER-LEARNING: a parser that accepted a partial OSC 4
		// index, or half a cell size, or a kitty status it had not finished
		// reading. That is a real property and it is what the assertion says.
		//
		// It does NOT defend the bounds clauses whose arcs sent me here, and
		// nothing can. Dropping `j >= b.size()` from a guard was tried three
		// ways: the ordinary suite passed, and so did the ASan build. A
		// QByteArray allocates one byte past its size for a NUL terminator,
		// so reading at size() is IN BOUNDS for the sanitizer and returns
		// `\0`, which fails every character comparison those guards protect --
		// the same outcome the guard produces. They are belt and braces, their
		// removal is unobservable, and term_caps.cpp's branch coverage will
		// not reach 100 per cent for that reason rather than for want of
		// fixtures. 8.595.
		{
			static const char *const replies[] = {
				"\033_Gi=31;OK\033\\",
				"\033]11;rgb:1c1c/1c1c/1c1c\033\\",
				"\033]10;rgb:d0d0/d0d0/d0d0\033\\",
				"\033]4;3;rgb:aaaa/bbbb/cccc\033\\",
				"\033[?62;4c", "\033[4;304;760t", "\033[6;19;10t",
				"\033P1+r524742=31\033\\", "\033[?2026;1$y", "\033[>5u",
			};
			int prefixes = 0, taught_more = 0;
			for (const char *r : replies) {
				const QByteArray full(r);
				const TermCaps whole = caps_of(full);
				for (int n = 0; n < full.size(); ++n) {
					++prefixes;
					const TermCaps part = caps_of(full.left(n));
					// FLAGS, and then VALUES, because the flags alone
					// miss the case this was written against.
					// project.md 8.733: letting a half-read colour reply
					// commit sets bg_known on a PREFIX -- but the whole
					// reply sets it too, so `part.bg_known &&
					// !whole.bg_known` is false and the sweep saw
					// nothing, while four narrower checks caught it at
					// once. A prefix that learns the same FACT with a
					// different ANSWER is teaching more than the whole as
					// surely as one that learns a fact the whole does
					// not.
					const auto colour_differs = [](bool pk, bool wk,
					                               const unsigned char *p,
					                               const unsigned char *w) {
						return pk && wk && (p[0] != w[0] || p[1] != w[1]
						                    || p[2] != w[2]);
					};
					if ((part.kitty && !whole.kitty)
					    || (part.sixel && !whole.sixel)
					    || (part.bg_known && !whole.bg_known)
					    || (part.fg_known && !whole.fg_known)
					    || (!part.palette16.isEmpty() && whole.palette16.isEmpty())
					    || (part.cell_px.isValid() && !whole.cell_px.isValid())
					    || colour_differs(part.bg_known, whole.bg_known,
					                      part.bg, whole.bg)
					    || colour_differs(part.fg_known, whole.fg_known,
					                      part.fg, whole.fg)
					    || (part.cell_px.isValid() && whole.cell_px.isValid()
					        && part.cell_px != whole.cell_px)
					    || (!part.palette16.isEmpty()
					        && !whole.palette16.isEmpty()
					        && part.palette16 != whole.palette16))
						++taught_more;
				}
			}
			printf("info: %d reply prefix(es) over %d replies, %d taught more"
			       " than the whole\n", prefixes,
			       int(sizeof(replies) / sizeof(replies[0])), taught_more);
			CHECK(prefixes >= 150 && taught_more == 0,
			      "no truncated capability reply teaches the parser something the"
			      " whole reply does not, swept over every prefix of every reply"
			      " this tree knows how to ask for");
		}

		const TermCaps both =
		    caps_of("\033]11;rgb:1c1c/1c1c/1c1c\033\\\033]10;rgb:d0d0/d0d0/d0d0\033\\");
		CHECK(both.bg_known && both.fg_known && both.bg[0] == 0x1c
		      && both.fg[0] == 0xd0,
		      "and both replies in one buffer are read into their own"
		      " fields, neither overwriting the other");

		// -- additive, which is what lets the collector rescan as bytes
		//    arrive. Replies routinely arrive split over ssh, and a scan that
		//    reset would report "no graphics" for an answer that was merely
		//    slow.
		TermCaps grown;
		scan_caps("\033_Gi=31;OK\033\\", grown);
		CHECK(grown.kitty && !grown.answered, "a partial buffer sets what it has");
		scan_caps("\033[?62;4;22c", grown);
		CHECK(grown.kitty && grown.sixel && grown.answered,
		      "and a later scan adds without clearing");

		// -- order does not matter, since every scanner searches the buffer.
		const TermCaps jumbled =
		    caps_of("\033[?62;4;22c\033]11;rgb:f/f/f\033\\\033_Gi=31;OK\033\\");
		CHECK(jumbled.kitty && jumbled.sixel && jumbled.bg_known,
		      "replies arriving in the wrong order are all read");

		// -- the fence, which is the whole reason the query ends with DA1.
		CHECK(!caps_complete("\033_Gi=31;OK\033\\"),
		      "kitty alone does not complete the reply");
		CHECK(caps_complete("\033[?62;4;22c"), "DA1 does");

		// -- OSC 4, the palette. Only the low sixteen are asked for, because
		//    16 to 255 are a formula every terminal shares and asking would
		//    be 240 round trips to learn what is already known.
		const TermCaps pal = caps_of("\033]4;0;rgb:0000/0000/0000\033\\"
		                             "\033]4;1;rgb:cdcd/0000/0000\033\\"
		                             "\033]4;15;rgb:ffff/ffff/ffff\033\\");
		CHECK(pal.palette16.size() == 16, "an OSC 4 reply sizes the palette");
		CHECK(pal.palette16[1] == qRgb(0xcd, 0, 0), "and lands each index");
		CHECK(pal.palette16[15] == qRgb(255, 255, 255),
		      "including the four-digit white, which two digits would darken");
		CHECK(caps_of("\033]4;99;rgb:ffff/ffff/ffff\033\\").palette16.isEmpty(),
		      "an index outside the sixteen asked for is ignored");

		// -- DECRQM, which is how a capability is asked about rather than
		//    assumed. The distinction that matters is between silence and a
		//    definite zero: qtty used to report mouse and bracketed paste
		//    from whether it got RAW MODE, which is a fact about the local
		//    tty and says nothing about what the terminal understands.
		const TermCaps modes = caps_of("\033[?1006;1$y\033[?2004;2$y"
		                               "\033[?2026;0$y");
		CHECK(dec_mode(modes, 1006) == 1, "DECRPM set is read");
		CHECK(dec_mode(modes, 2004) == 2, "DECRPM reset is read, and is not zero");
		// 4 is "permanently reset" -- the terminal saying it will never
		// honour the mode -- and every non-zero value used to read as
		// usable. For DEC 2026 that answer decides what goes on the wire, so
		// a refused mode got a set/reset pair around every frame. 3,
		// "permanently set", stays usable: that is the mode working.
		{
			TermCaps perm;
			scan_caps("\033[?2026;4$y", perm);
			TermCaps always;
			scan_caps("\033[?2026;3$y", always);
			CHECK(dec_mode(perm, 2026) == 4
			      && !mode_usable(perm, 2026, true),
			      "permanently reset is a definite no, like not recognised");
			CHECK(dec_mode(always, 2026) == 3
			      && mode_usable(always, 2026, false),
			      "while permanently set is the mode working");
		}
		CHECK(dec_mode(modes, 2026) == 0, "and not-recognised is read as zero");
		CHECK(dec_mode(modes, 1004) == -1,
		      "a mode the terminal said nothing about is unknown, not absent");

		// The asymmetry, which is this file's rule applied one layer down.
		// Only a definite zero may turn a capability off; silence leaves the
		// caller's own belief alone, because it learned nothing.
		CHECK(mode_usable(modes, 1006, false),
		      "a mode the terminal confirms is usable even if unassumed");
		CHECK(mode_usable(modes, 2004, false),
		      "reset still means recognised -- the mode exists, it is just off");
		CHECK(!mode_usable(modes, 2026, true),
		      "not-recognised overrides the assumption");
		CHECK(mode_usable(modes, 1004, true) && !mode_usable(modes, 1004, false),
		      "and silence leaves the assumption exactly as it was");

		// -- the query itself must carry the fence last, or the collector
		//    stops reading before the answers it is waiting for arrive.
		const QByteArray q = caps_query();
		CHECK(q.endsWith("\033[c"), "the batched query ends with DA1");
		CHECK(q.contains("\033_G") && q.contains("+q524742")
		      && q.contains("\033]11;?") && q.contains("\033[16t"),
		      "and asks for kitty, direct colour, the background and the cell");
		CHECK(q.contains("\033]10;?"),
		      "and for the foreground, without which the background cannot"
		      " say whether the terminal is dark");
		CHECK(q.contains("\033]4;0;?") && q.contains(";15;?"),
		      "and for the low sixteen of the palette, not all 256");
		CHECK(q.contains("\033[?u"),
		      "and whether the terminal speaks the keyboard protocol, "
		      "without which no Ctrl+Shift+letter can reach an application");
		{
			// The reply, and the control beside it. A DECRPM answer shares
			// the CSI ? prefix -- CSI ? 1006 ; 1 $ y -- so a scan that
			// looked for "?" and "u" separately would read one as the
			// other, and every terminal that answers DECRPM would be
			// reported as speaking a protocol it has never heard of.
			TermCaps spoken;
			scan_caps("\033[?1u", spoken);
			TermCaps silent;
			scan_caps("\033[?1006;1$y\033[?62;4c", silent);
			CHECK(spoken.kbd_protocol && !silent.kbd_protocol,
			      "a CSI ? <flags> u reply says the keyboard protocol is "
			      "there, and a DECRPM answer sharing its prefix does not");
		}
		CHECK(q.contains("\033[?1006$p") && q.contains("\033[?2004$p")
		      && q.contains("\033[?1004$p") && q.contains("\033[?2026$p"),
		      "and asks about the modes it had been assuming");
	}

	// -- and the same replies arriving on the LIVE input path, which is the
	//    half that matters: a terminal may answer at any moment, and a resize
	//    brings new pixel geometry down the same channel as the keys. Before
	//    this the decoder had no branch for OSC, DCS or APC at all, so each
	//    reply was typed into the application: measured, 23 fake keys for a
	//    background reply, 14 for XTGETTCAP and 10 for the kitty answer.
	feed("\033]11;rgb:2e2e/3434/4e4e\033\\");
	CHECK(rec.keys.isEmpty(), "an OSC reply is consumed, not typed");
	feed("\033P1+r524742=38\033\\");
	CHECK(rec.keys.isEmpty(), "nor is a DCS reply");
	feed("\033_Gi=31;OK\033\\");
	CHECK(rec.keys.isEmpty(), "nor a kitty APC reply");
	feed("\033]0;a title\007");
	CHECK(rec.keys.isEmpty(), "and an OSC closed by BEL is framed too");
	// A device-attributes reply arriving unasked, which some terminals send
	// at startup and a multiplexer can deliver late. It reaches the decoder
	// rather than the startup collector, and must be read as an answer rather
	// than typed. The tier is not renegotiated from it: a mode that changes
	// under a running frame is worse than one chosen once.
	feed("\033[?62;4;22c");
	CHECK(rec.keys.isEmpty(), "and an unsolicited DA1 reply is read, not typed");

	// Keys on either side of a reply still arrive: the sequence is consumed
	// exactly, not skipped past.
	feed("a\033]11;rgb:f/f/f\033\\b");
	CHECK(rec.keys.size() == 2 && rec.keys[0].text == QStringLiteral("a")
	      && rec.keys[1].text == QStringLiteral("b"),
	      "a reply between two keys consumes only itself");

	// Split across reads, which is what happens over ssh.
	rec.clear();
	feeder.send("\033]11;rgb:2e2e/");
	QCoreApplication::processEvents();
	feeder.send("3434/4e4e\033\\");
	QCoreApplication::processEvents();
	CHECK(rec.keys.isEmpty(), "a reply split across two reads is still not keys");

	// Every string-sequence opener the decoder claims to frame, each followed
	// by a key that must still arrive. The list in decode_one() is
	// "]P_^X" -- OSC, DCS, APC, PM, SOS -- and only the first three had a
	// test, so PM and SOS were framed by code nothing exercised.
	//
	// Prompted by the beerssh session pointing out that it now answers many
	// more queries than it did, and every reply is one this decoder has to
	// terminate. The failure mode is not a wrong answer: an unterminated
	// sequence swallows the session, as the DECRPM case did.
	{
		struct { const char *name; QByteArray bytes; } openers[] = {
			{"OSC ended by ST",  QByteArray("\033]11;rgb:f/f/f\033\\")},
			{"OSC ended by BEL", QByteArray("\033]0;title\007")},
			{"DCS",              QByteArray("\033P1+r524742=38\033\\")},
			{"DCS, DA3 shape",   QByteArray("\033P!|00000000\033\\")},
			{"APC",              QByteArray("\033_Gi=31;OK\033\\")},
			{"PM",               QByteArray("\033^private\033\\")},
			{"SOS",              QByteArray("\033Xstring\033\\")},
		};
		for (const auto &o : openers) {
			feed(o.bytes + QByteArray("\033[A"));
			const bool ok = rec.keys.size() == 1
			             && rec.keys[0].qt_key == Qt::Key_Up;
			printf("%s: a key after %s still arrives\n", ok ? "PASS" : "FAIL", o.name);
			if (!ok) ++fails;
		}
		// AND THE SAME SEVEN UNTERMINATED. The abandonment guard itself is
		// already checked and already has a sabotage entry -- see the OSC
		// pair further up this file, which feeds
		// `\033]11;rgb:00/00/00\033[A` and was written when that guard had
		// never run. What that pair cannot say is anything about the other
		// six openers: it proves the guard through the OSC road alone,
		// while the terminated table above asks all seven.
		//
		// So this is the unterminated half of that symmetry and nothing
		// more. It would catch an opener whose framing stopped going
		// through the shared string scanner -- a DCS or APC given its own
		// path, say -- and it would not have caught the fault the OSC pair
		// was written for.
		//
		// A terminal produces this by being interrupted: a reply cut off
		// by a resize, a multiplexer dropping a pane mid-answer.
		int swallowed = 0;
		QString first_swallowed;
		for (const auto &o : openers) {
			QByteArray cut = o.bytes;
			if (cut.endsWith(QByteArray("\033\\"))) cut.chop(2);
			else if (cut.endsWith(QByteArray("\007"))) cut.chop(1);
			feed(cut + QByteArray("\033[A"));
			if (rec.keys.size() == 1 && rec.keys[0].qt_key == Qt::Key_Up)
				continue;
			++swallowed;
			if (first_swallowed.isEmpty())
				first_swallowed = QStringLiteral("%1 swallowed the key after"
				                                 " it (%2 key(s) arrived)")
				                  .arg(QString::fromLatin1(o.name))
				                  .arg(rec.keys.size());
		}
		printf("info: seven unterminated openers, %d of which swallowed the"
		       " key after them\n", swallowed);
		if (swallowed)
			printf("      condition: %s\n", qPrintable(first_swallowed));
		CHECK(swallowed == 0,
		      "and a key after an UNTERMINATED string sequence still arrives,"
		      " the new escape abandoning the old sequence rather than the"
		      " old one swallowing the session");
	}

	// Bytes on stdin becoming text in a widget. The decoder is exhaustively
	// checked here and the router on its own side; NOTHING ran a byte through
	// both. (Both halves carried a count of the other's checks until
	// 2026-09-03. A number describing another file's present state cannot be
	// maintained from here, and one of them was thirty out.)
	// Every test on this side stops at a recording sink, and every test on
	// that side starts from a hand-built event -- both halves exhaustively
	// covered and the chain between them covered nowhere, which is the one
	// path a terminal library exists for.
	//
	// The mirror of what the beerssh session found on its side within the
	// hour: thirty-two router tests, a transport test, and nothing asserting
	// that pressing a key sends a byte.
	{
		QWidget win;
		win.setAttribute(Qt::WA_DontShowOnScreen);
		auto *edit = new QLineEdit(&win);
		edit->setGeometry(0, 0, GridMetrics::cw() * 20, GridMetrics::ch());
		win.resize(GridMetrics::cells(30, 4));
		win.show();
		QCoreApplication::processEvents();
		edit->setFocus();
		set_focus_widget(edit);
		QCoreApplication::processEvents();

		InputRouter router(&win);
		backend.set_event_sink(&router);

		const auto type = [&](const QByteArray &bytes) {
			feeder.send(bytes);
			for (int i = 0; i < 30; ++i) QCoreApplication::processEvents();
		};

		type("ab");
		CHECK(edit->text() == QStringLiteral("ab"),
		      "a byte on stdin becomes text in the focused widget");

		// The discriminators, chosen because a plain letter proves almost
		// nothing: a path that simply forwarded each byte's character would
		// pass the check above with the decoder cut out entirely.
		//
		// An arrow is three bytes that must move the cursor and insert
		// NOTHING. A forwarder inserts "[C".
		type("\033[D\033[D");
		type("X");
		CHECK(edit->text() == QStringLiteral("Xab"),
		      "and an arrow moves the cursor rather than inserting its bytes");

		// A multi-byte character must arrive as ONE character. A byte-at-a-
		// time path yields three, and its length is what says so -- the
		// glyph looks plausible either way.
		edit->clear();
		type(QString(QChar(0x6f22)).toUtf8());
		CHECK(edit->text().size() == 1 && edit->text().at(0) == QChar(0x6f22),
		      "and a three-byte character arrives as one, not three");

		// Home and End, in BOTH encodings, because a terminal picks one and
		// the application meets whichever it picked. Coverage named these:
		// the decoder maps Up, Right, Left and Delete and every test used
		// those four, so the cases below had never run -- in a library whose
		// whole subject is editing text in a terminal.
		//
		// Asserted by where the next character LANDS, which is the only
		// thing that distinguishes a key that moved the cursor from one
		// consumed and dropped. A test on the sink would pass for both.
		edit->setText(QStringLiteral("bc"));
		edit->end(false);
		type("\033[H");                   // CSI H
		type("a");
		CHECK(edit->text() == QStringLiteral("abc"), "CSI H is Home");
		type("\033[F");                   // CSI F
		type("d");
		CHECK(edit->text() == QStringLiteral("abcd"), "and CSI F is End");
		type("\033[1~");                  // the ~ encoding of the same two
		type("z");
		CHECK(edit->text() == QStringLiteral("zabcd"), "CSI 1~ is Home as well");
		type("\033[4~");
		type("y");
		CHECK(edit->text() == QStringLiteral("zabcdy"), "and CSI 4~ is End");

		// Down, PageDown and PageUp, on a list rather than a line edit --
		// the widget where they mean something, so the assertion is the row
		// that ended up current rather than a key that was seen.
		auto *list = new QListWidget(&win);
		for (int i = 0; i < 40; ++i)
			list->addItem(QStringLiteral("row %1").arg(i));
		list->setGeometry(0, GridMetrics::ch(),
		                  GridMetrics::cw() * 20, GridMetrics::ch() * 6);
		list->show();
		list->setCurrentRow(0);
		list->setFocus();
		set_focus_widget(list);
		QCoreApplication::processEvents();

		type("\033[B");
		CHECK(list->currentRow() == 1, "CSI B is Down");
		const int after_down = list->currentRow();
		type("\033[6~");
		const int after_pgdn = list->currentRow();
		CHECK(after_pgdn > after_down + 1, "CSI 6~ is PageDown, not one row");
		type("\033[5~");
		CHECK(list->currentRow() < after_pgdn, "and CSI 5~ is PageUp");

		// Insert has no standard effect in a Qt widget, so it is asserted
		// where it can be: arriving AT one, as Qt::Key_Insert. That is still
		// the delivery half -- the sink checks above prove the decode, and
		// this proves a widget was handed the result.
		struct Watcher : QWidget {
			using QWidget::QWidget;
			int last = 0;
			void keyPressEvent(QKeyEvent *e) override { last = e->key(); }
		};
		auto *watch = new Watcher(&win);
		watch->setFocusPolicy(Qt::StrongFocus);
		watch->setGeometry(0, GridMetrics::ch() * 8, GridMetrics::cw() * 4,
		                   GridMetrics::ch());
		watch->show();
		watch->setFocus();
		set_focus_widget(watch);
		QCoreApplication::processEvents();
		type("\033[2~");
		CHECK(watch->last == Qt::Key_Insert, "CSI 2~ reaches a widget as Insert");

		// AND THE MENU KEY, END TO END, which is the check that would have
		// caught 8.399 before it shipped. `doc/keyboard-first.md` promises
		// in a table that `Menu` and `Shift+F10` open the focused widget's
		// context menu; InputRouter has always done that for
		// Qt::Key_Menu, suite_router has always asserted it, qtty-replay
		// has always been able to send it -- and until the decoder gained
		// CSI 29~ no terminal could produce the key. Two halves green, the
		// whole broken, and nothing joined them.
		//
		// Shift+F10 is the control, and the better of the two available: it
		// reaches the same router branch down a different sequence, so a
		// decode that stops working fails one of the pair rather than both,
		// and a router branch that stops working fails both.
		struct Opener : QWidget {
			using QWidget::QWidget;
			int menus = 0;
			void contextMenuEvent(QContextMenuEvent *e) override {
				++menus;
				e->accept();
			}
		};
		auto *opener = new Opener(&win);
		opener->setFocusPolicy(Qt::StrongFocus);
		opener->setGeometry(0, GridMetrics::ch() * 10, GridMetrics::cw() * 4,
		                    GridMetrics::ch());
		opener->show();
		opener->setFocus();
		set_focus_widget(opener);
		QCoreApplication::processEvents();
		type("\033[29~");
		const int by_menu = opener->menus;
		type("\033[21;2~");                  // Shift+F10, the other road
		printf("info: the Menu key opened %d context menu(s), Shift+F10 "
		       "took it to %d\n", by_menu, opener->menus);
		CHECK(by_menu == 1 && opener->menus == 2,
		      "CSI 29~ opens the focused widget's context menu from the "
		      "wire, and CSI 21;2~ opens it by the other road the guide "
		      "promises");

		// AND A SPACE ACTIVATES WHAT HAS FOCUS, from the byte. The guide's
		// "what already works" table promises it of a button and a check
		// box, and the decode half is asserted a thousand lines above --
		// a space byte carries Qt::Key_Space as well as its text, which
		// 8.334 had to fix because it carried text alone and a button
		// reads the KEY. What nothing crossed is the middle: the router
		// could deliver that event as typing and the promise would be
		// false again with both halves still green.
		//
		// The control is the letter, which must NOT activate: the key is
		// what a button answers, and a router that handed every printable
		// to the focused widget as an activation would satisfy the line
		// above.
		auto *go = new QPushButton(QStringLiteral("Go"), &win);
		go->setGeometry(0, GridMetrics::ch() * 11, GridMetrics::cw() * 4,
		                GridMetrics::ch());
		auto *tick = new QCheckBox(QStringLiteral("on"), &win);
		tick->setGeometry(0, GridMetrics::ch() * 12, GridMetrics::cw() * 4,
		                  GridMetrics::ch());
		go->show();
		tick->show();
		int fired = 0;
		QObject::connect(go, &QPushButton::clicked, [&fired] { ++fired; });
		go->setFocus();
		set_focus_widget(go);
		QCoreApplication::processEvents();
		type(" ");
		const int by_space = fired;
		type("a");
		const int by_letter = fired - by_space;
		tick->setFocus();
		set_focus_widget(tick);
		QCoreApplication::processEvents();
		const bool was_checked = tick->isChecked();
		type(" ");
		printf("info: a space byte fired the button %d time(s), a letter %d, "
		       "and the check box went from %d to %d\n", by_space, by_letter,
		       int(was_checked), int(tick->isChecked()));
		CHECK(by_space == 1 && by_letter == 0
		      && tick->isChecked() != was_checked,
		      "a space byte activates the focused button and toggles the "
		      "focused check box, where an ordinary letter does neither");

		// AND A MNEMONIC, FROM THE BYTES, which is the guide's own row and
		// the one this suite had never crossed: `Alt` + letter reaches a
		// menu, a toolbar action, a button, or the field a label is the
		// buddy of, and it arrives as ESC then the letter. Three layers
		// have to agree -- the escape window decides it is a chord rather
		// than a lone Escape, the decoder frames the letter after the ESC,
		// and the router matches Alt against the action text -- and each
		// was checked on its own.
		//
		// It is worth the fixture TODAY in particular: 8.394 reworked the
		// framing of exactly that second layer, and every check it reddened
		// was about the KeyEvent rather than about a button that fires.
		//
		// The control is the guide's next row: a letter matching nothing
		// does nothing AND does not type itself into whatever has focus,
		// which is the half a decoder that dropped the ESC would break
		// while the mnemonic above still worked.
		auto *zap = new QPushButton(QStringLiteral("&Zap"), &win);
		zap->setGeometry(0, GridMetrics::ch() * 13, GridMetrics::cw() * 5,
		                 GridMetrics::ch());
		zap->show();
		int zapped = 0;
		QObject::connect(zap, &QPushButton::clicked, [&zapped] { ++zapped; });
		edit->setText(QStringLiteral("keep"));
		edit->setFocus();
		set_focus_widget(edit);
		QCoreApplication::processEvents();
		type("\033z");
		const int by_mnemonic = zapped;
		type("\033q");
		printf("info: ESC z fired the mnemonic %d time(s); ESC q fired %d "
		       "and left the field as '%s'\n", by_mnemonic, zapped - by_mnemonic,
		       qPrintable(edit->text()));
		CHECK(by_mnemonic == 1 && zapped == 1
		      && edit->text() == QStringLiteral("keep"),
		      "ESC then a letter reaches the button whose mnemonic it is, "
		      "and a letter that matches nothing neither fires anything nor "
		      "types itself into the focused field");

		// CSI Z is Shift+Tab, and shift is the whole of it: without it this
		// moves focus FORWARD and the assertion below passes for the wrong
		// reason, since with two widgets forward and backward are the same
		// place. Three, so they are not.
		auto *a1 = new QLineEdit(&win), *a2 = new QLineEdit(&win),
		     *a3 = new QLineEdit(&win);
		for (QLineEdit *e : {a1, a2, a3}) {
			e->setGeometry(0, GridMetrics::ch() * 9, GridMetrics::cw() * 4,
			               GridMetrics::ch());
			e->show();
		}
		QWidget::setTabOrder(a1, a2);
		QWidget::setTabOrder(a2, a3);
		a2->setFocus();
		set_focus_widget(a2);
		QCoreApplication::processEvents();
		type("\033[Z");
		// Which widget ended up focused, not merely that it was not a1: the
		// interesting failures are focus moving FORWARD (the shift lost) and
		// focus going nowhere (the key never arriving), and those are
		// different bugs that this condition reports identically. The first
		// draft of this assertion asked Qt for the focus and had to be
		// diagnosed with a temporary print.
		{
			QWidget *f = win.focusWidget();
			const char *where = f == a1 ? "a1" : f == a2 ? "a2"
			                  : f == a3 ? "a3" : f ? "elsewhere" : "nowhere";
			if (f == a1) {
				printf("PASS: CSI Z is a back-tab, and moves focus backwards\n");
			} else {
				printf("FAIL: CSI Z is a back-tab, and moves focus backwards\n"
				       "      focus is %s, having started at a2\n", where);
				++fails;
			}
		}

		// F2 OPENS A VIEW'S EDITOR, the last row of the guide's table with
		// no crossing, and another the guide attributes to Qt -- so the
		// only way it can be false is F2's bytes not arriving. Both
		// encodings are fed, because a terminal picks one: CSI 12~ is the
		// vt220 numbering the linux console always sends, and SS3 Q is what
		// xterm sends unmodified.
		//
		// Asserted on the EDITOR's existence rather than on a signal: an
		// editable view answers the edit key by creating a widget over the
		// cell, and nothing else in this fixture makes a QLineEdit appear
		// inside a table. The control is the first line -- there is no
		// editor before the key.
		{
			auto *grid = new QTableWidget(2, 2, &win);
			grid->setGeometry(0, GridMetrics::ch() * 17,
			                  GridMetrics::cw() * 12, GridMetrics::ch() * 3);
			for (int r = 0; r < 2; ++r)
				for (int c = 0; c < 2; ++c)
					grid->setItem(r, c, new QTableWidgetItem(
					                        QStringLiteral("r%1c%2").arg(r).arg(c)));
			grid->show();
			grid->setCurrentCell(0, 0);
			grid->setFocus();
			set_focus_widget(grid);
			QCoreApplication::processEvents();
			const bool none_before = grid->findChild<QLineEdit *>() == nullptr;
			type("\033[12~");                 // the vt220 encoding
			const bool by_tilde = grid->findChild<QLineEdit *>() != nullptr;
			type("\033");                     // Escape cancels it
			settle(escape_flush_ms() + 80);
			const bool gone = grid->findChild<QLineEdit *>() == nullptr;
			type("\033OQ");                   // and xterm's SS3
			const bool by_ss3 = grid->findChild<QLineEdit *>() != nullptr;
			type("\033");
			settle(escape_flush_ms() + 80);
			printf("info: no editor before F2 %d, after CSI 12~ %d, gone "
			       "after Escape %d, after SS3 Q %d\n", int(none_before),
			       int(by_tilde), int(gone), int(by_ss3));
			CHECK(none_before && by_tilde && gone && by_ss3,
			      "F2 opens an editable view's editor in either encoding, "
			      "and Escape closes it again");
		}

		// TYPE-AHEAD, which the guide lists as Qt's own and which therefore
		// needs no qtty code at all -- a letter typed into a focused list
		// jumps to the next item beginning with it. That makes it exactly
		// the row most worth crossing: nothing here implements it, so the
		// only way it can be false is the router not handing a plain letter
		// to the widget, and the suite's letter checks all end at a line
		// edit's text.
		//
		// Three distinct initials rather than this block's forty "row N"
		// items, which share one and could not tell a jump from a cycle.
		// The control is a letter no item starts with: the current row must
		// not move, so a list that simply advanced on every keystroke would
		// fail here.
		{
			auto *fruit = new QListWidget(&win);
			for (const char *n : { "apple", "banana", "cherry" })
				fruit->addItem(QString::fromLatin1(n));
			fruit->setGeometry(0, GridMetrics::ch() * 14,
			                   GridMetrics::cw() * 10, GridMetrics::ch() * 3);
			fruit->show();
			fruit->setCurrentRow(0);
			fruit->setFocus();
			set_focus_widget(fruit);
			QCoreApplication::processEvents();
			type("b");
			const int after_b = fruit->currentRow();
			type("z");
			const int after_z = fruit->currentRow();
			printf("info: typing 'b' into a list of three took it to row %d, "
			       "and 'z' left it at %d\n", after_b, after_z);
			CHECK(after_b == 1 && after_z == 1,
			      "a letter typed into a focused list jumps to the item "
			      "beginning with it, and one no item begins with moves "
			      "nothing");
		}

		// ENTER FIRES A DIALOG'S DEFAULT BUTTON, from the byte, and the
		// control is the other half of the same guide row: in an ordinary
		// window a focused button answers Space and NOT Enter, because Qt
		// gives autoDefault only to a dialog's buttons. A library that made
		// Enter activate buttons everywhere would satisfy the first half
		// and break the second, and an application would meet that as a
		// Return in a form firing something nobody aimed at.
		//
		// The focus is on the FIELD and not on the button, because "from
		// anywhere else in it" is what the row promises and a check with
		// the button focused would pass for the wrong reason.
		{
			QDialog dlg(&win);
			dlg.setModal(true);
			auto *dv = new QVBoxLayout(&dlg);
			auto *field = new QLineEdit(&dlg);
			auto *def = new QPushButton(QStringLiteral("Accept"), &dlg);
			def->setDefault(true);
			dv->addWidget(field);
			dv->addWidget(def);
			dlg.resize(GridMetrics::cells(14, 4));
			dlg.show();
			int accepted = 0;
			QObject::connect(def, &QPushButton::clicked,
			                 [&accepted] { ++accepted; });
			field->setFocus();
			set_focus_widget(field);
			QCoreApplication::processEvents();
			type("\r");
			const int in_dialog = accepted;
			dlg.hide();
			QCoreApplication::processEvents();
			int plain = 0;
			QObject::connect(go, &QPushButton::clicked, [&plain] { ++plain; });
			go->setFocus();
			set_focus_widget(go);
			QCoreApplication::processEvents();
			type("\r");
			printf("info: a Return byte fired a dialog's default button %d "
			       "time(s) from a field, and an ordinary window's focused "
			       "button %d\n", in_dialog, plain);
			CHECK(in_dialog == 1 && plain == 0,
			      "a Return byte fires a dialog's default button from "
			      "anywhere in the dialog, and does not activate a focused "
			      "button in an ordinary window");
		}

		// AND ESC REJECTS A MODAL, FROM THE WIRE. Of the guide's table this
		// is the one promise whose crossing depends on a CLOCK: a lone ESC
		// cannot be told from the start of a sequence by its bytes, so the
		// decoder holds it for escape_flush_ms() and only then calls it
		// Qt::Key_Escape. Every check of that window stops at the KeyEvent,
		// and the effect it is for is the user's only way out of a dialog.
		//
		// The control is the same byte with a final behind it: ESC [ A is an
		// arrow, the window never expires, and the dialog must still be up.
		// That is what the window exists for, and it is the half a decoder
		// calling every ESC an Escape would break while this check's first
		// half still passed.
		{
			QDialog dlg(&win);
			dlg.setModal(true);
			auto *dv = new QVBoxLayout(&dlg);
			dv->addWidget(new QPushButton(QStringLiteral("Ok"), &dlg));
			dlg.resize(GridMetrics::cells(12, 4));
			dlg.show();
			QCoreApplication::processEvents();
			const bool up = dlg.isVisible()
			             && QApplication::activeModalWidget() == &dlg;
			type("\033[A");                  // an arrow: not an Escape
			settle(escape_flush_ms() + 80);
			const bool survived = dlg.isVisible();
			type("\033");                    // and the lone one
			// Printed and NOT asserted, deliberately. That the dialog is
			// still up before the window expires is the timer working, and
			// asserting it would be asserting that this fixture reached the
			// next line inside escape_flush_ms() -- which is a race the
			// valgrind arm would lose at twenty times the wall clock.
			const bool held = dlg.isVisible();
			settle(escape_flush_ms() + 80);
			printf("info: the dialog was up %d, survived an arrow %d, was "
			       "still up inside the escape window %d, and is visible %d "
			       "after it\n", int(up), int(survived), int(held),
			       int(dlg.isVisible()));
			CHECK(up && survived && !dlg.isVisible(),
			      "a lone ESC from the wire rejects the modal once its "
			      "window expires, where an ESC that starts a sequence "
			      "leaves it up");
			dlg.hide();
			QCoreApplication::processEvents();
		}

		backend.set_event_sink(&rec);
	}

	// -- the resize report, which arrives on stdin rather than as a signal.
	//    Some multiplexers send it, and a terminal answers window operations
	//    the same way, so the decoder has to know a report from a key.
	feed("\033[8;24;80t");
	CHECK(rec.resizes.size() == 1 && rec.resizes[0] == QSize(80, 24),
	      "CSI 8 t is a resize report, columns from the second field");
	// AND THE SAME FAULT IN THE ALT PATH, which is the same rule
	// implemented twice. ESC then a UTF-8 lead is Alt held with a
	// non-ASCII key, and that branch computes the length from the lead
	// exactly as the plain path does -- and took the bytes after it on
	// trust exactly as the plain path did, so the fix for one did not
	// reach the other.
	//
	// ESC, 0xC3, then ESC [ A. The Up arrow must still arrive, and the
	// malformed Alt chord must not eat its escape.
	feed(QByteArray("\033\xC3") + "\033[A");
	printf("info: Alt + a bad lead then Up -> %lld key(s), first qt_key %d\n",
	       (long long)rec.keys.size(),
	       rec.keys.isEmpty() ? -1 : rec.keys[0].qt_key);
	// TWO keys, and that is the right answer rather than a concession: the
	// ESC is a keypress the user sent, so it arrives as Escape -- which is
	// the rule the ESC-ESC case above already follows -- and the arrow
	// behind the garbled byte arrives intact. What must NOT appear is '['
	// or 'A' as text, which is what consuming the escape produced.
	CHECK(rec.keys.size() == 2
	      && rec.keys[0].qt_key == Qt::Key_Escape
	      && rec.keys[1].qt_key == Qt::Key_Up,
	      "a malformed lead after ESC leaves the Escape and the sequence "
	      "behind it, so the Alt path frames a character as the plain one does");
	// The control: Alt with a WELL-FORMED multi-byte character still
	// arrives as that character with alt set.
	feed(QByteArray("\033\xC3\xA9"));
	CHECK(rec.keys.size() == 1 && rec.keys[0].alt
	      && rec.keys[0].text == QString::fromUtf8("\xC3\xA9"),
	      "while Alt with a well-formed multi-byte character still arrives "
	      "as that character");

	// AN END MARKER SPLIT AT ITS ESC. In paste mode the escape branch
	// requires two bytes before it will parse, and falls through to the
	// plain-byte path otherwise -- so an ESC that arrives alone is
	// appended to the paste as text and consumed. The `[201~` behind it
	// then arrives as plain bytes too, the paste never ends, and every
	// key after it is swallowed into a paste nobody will ever receive.
	//
	// The non-paste escape path handles this already: `if
	// (pending_.size() < 2) return false;`. A read boundary between ESC
	// and `[` is as ordinary as the one the UTF-8 path is commented for.
	{
		rec.clear();
		feeder.send("\033[200~");
		QCoreApplication::processEvents();
		feeder.send("ab");
		QCoreApplication::processEvents();
		feeder.send("\033");                 // the end marker, split here
		QCoreApplication::processEvents();
		feeder.send("[201~");
		int spins = 0;
		while (rec.pastes.isEmpty() && spins < 20000) {
			QCoreApplication::processEvents();
			++spins;
		}
		printf("info: an end marker split at its ESC -> %lld paste(s), %s\n",
		       (long long)rec.pastes.size(),
		       rec.pastes.isEmpty() ? "none"
		           : qPrintable(QStringLiteral("'%1'").arg(rec.pastes[0])));
		CHECK(rec.pastes.size() == 1
		      && rec.pastes[0] == QStringLiteral("ab"),
		      "a paste whose end marker is split at its ESC still ends, and "
		      "delivers only what was pasted");
		rec.clear();
	}

	// A BAD UTF-8 LEAD SWALLOWS WHAT FOLLOWS IT. The decoder reads a lead
	// byte, works out the length, and waits for that many bytes -- then
	// hands them all to QString::fromUtf8 without checking that the ones
	// after the lead are continuations. So a malformed lead consumes the
	// byte after it, and a bad lead immediately before an escape sequence
	// eats that sequence's ESC.
	//
	// 0xC3 says "two bytes"; what follows is ESC [ A, which is the Up
	// arrow. The Up must still arrive.
	feed(QByteArray("\xC3") + "\033[A");
	printf("info: a bad lead then Up -> %lld key(s), first qt_key %d\n",
	       (long long)rec.keys.size(),
	       rec.keys.isEmpty() ? -1 : rec.keys[0].qt_key);
	CHECK(rec.keys.size() == 1 && rec.keys[0].qt_key == Qt::Key_Up,
	      "a malformed UTF-8 lead consumes only itself, so the escape "
	      "sequence behind it still arrives");
	// And a WELL-FORMED multi-byte character still arrives whole, which is
	// the control: a decoder that dropped every lead would pass the above.
	feed(QByteArray("\xC3\xA9"));
	CHECK(rec.keys.size() == 1
	      && rec.keys[0].text == QString::fromUtf8("\xC3\xA9"),
	      "while a well-formed two-byte character still arrives as itself");

	// A PASTE WITH NO END, which is the third quantity the far end chooses.
	// `paste_` is cleared at CSI 200~, delivered at CSI 201~ and appended
	// to in between with no bound -- so a stream that starts a paste and
	// never ends it grows that buffer for as long as it keeps writing.
	// kPasteMaxBytes says why the bound is where it is.
	//
	// Refused rather than truncated, and paste mode is HELD until the real
	// end marker: leaving it early would decode the rest of the paste as
	// KEYSTROKES, which is worse than losing the paste.
	{
		rec.clear();
		// A WRITER THAT CANNOT OUTRUN THE READER. Feeder::send() is a
		// blocking write, and the pipe holds 64 KiB -- so pushing megabytes
		// through it with one processEvents() per chunk fills the pipe,
		// blocks inside write(), and nothing drains it because the drain is
		// on this thread. That deadlocked this check twice before it ran.
		//
		// Non-blocking for the bulk, handling EAGAIN by pumping the event
		// loop, and blocking restored afterwards so every other check keeps
		// the Feeder it was written against.
		const auto bulk = [&](const QByteArray &bytes) {
			const int fd = feeder.write_fd;
			const int flags = ::fcntl(fd, F_GETFL, 0);
			::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
			qint64 sent = 0;
			int stalls = 0;
			while (sent < bytes.size() && stalls < 200000) {
				const ssize_t n = ::write(fd, bytes.constData() + sent,
				                          size_t(bytes.size() - sent));
				if (n > 0) { sent += n; continue; }
				QCoreApplication::processEvents();
				++stalls;
			}
			::fcntl(fd, F_SETFL, flags);
			return sent;
		};
		const QByteArray body(AnsiBackend::paste_limit() + 8192, 'x');
		feeder.send("\033[200~");
		QCoreApplication::processEvents();
		const qint64 pushed = bulk(body);
		printf("info: pushed %lld of %lld paste byte(s)\n",
		       (long long)pushed, (long long)body.size());
		feeder.send("\033[201~");
		int spins = 0;
		while (rec.pastes.isEmpty() && spins < 20000) {
			QCoreApplication::processEvents();
			++spins;
		}
		printf("info: a paste past the %d byte limit delivered %lld paste(s)\n",
		       AnsiBackend::paste_limit(), (long long)rec.pastes.size());
		CHECK(rec.pastes.isEmpty(),
		      "a paste past its limit is refused rather than truncated, and "
		      "nothing is delivered");
		// AND THE KEYS DID NOT LEAK. The refusal holds paste mode, so the
		// 'x' bytes are swallowed rather than decoded as a key apiece --
		// which is the half that matters, because a paste decoded as input
		// is worse than a paste lost.
		CHECK(rec.keys.isEmpty(),
		      "and its bytes do not arrive as keystrokes, the refusal "
		      "holding paste mode to the end marker");
		rec.clear();
	}

	// An ordinary paste still arrives whole, which is the control: a
	// decoder that refused every paste would pass the two above.
	{
		rec.clear();
		feeder.send("\033[200~");
		feeder.send(QByteArray(64, 'y'));
		feeder.send("\033[201~");
		int spins = 0;
		while (rec.pastes.isEmpty() && spins < 20000) {
			QCoreApplication::processEvents();
			++spins;
		}
		CHECK(rec.pastes.size() == 1 && rec.pastes[0].size() == 64,
		      "while a paste inside the limit arrives whole");
		rec.clear();
	}

	// A GROUND THAT ARRIVES MID-RUN, which is the other half of the
	// handover re-ask asserted against the live pty further down. The reply
	// is an ordinary OSC string sequence, so it comes through the same
	// branch of decode_one() as any other and `scan_caps()` takes it --
	// that part worked before anything asked for it.
	//
	// WHAT IS ASSERTED IS THAT THE TWO READERS AGREE, not that either holds
	// a particular colour, because one of them moved on its own:
	// capabilities() recomputes from caps_ on every call, while
	// set_terminal_ground() -- the global store Color::Default's luminance
	// resolves through, and what section 6's contrast check runs on every
	// emitted cell -- was called once, in the constructor. So a check
	// written on the published background alone was green against the
	// defect.
	//
	// A LIGHT ground, and this backend's descriptor 0 is a pipe rather than
	// a terminal, so nothing was ever asked and nothing is known: the
	// unanswered default for a Default background is the dark constant, and
	// a dark reply would be a few luminance points from it.
	feed("\033]11;rgb:eeee/eeee/eeee\033\\");
	{
		const Capabilities ground_caps = backend.capabilities();
		const int ink = Color().luminance(false);
		printf("info: a mid-run OSC 11 reply -> published %s, Default"
		       " luminance %d\n",
		       ground_caps.background_known
		           ? qPrintable(ground_caps.background.name()) : "(unknown)",
		       ink);
		CHECK(ground_caps.background_known
		      && ground_caps.background == QColor(0xee, 0xee, 0xee)
		      && ink > 200,
		      "a ground arriving mid-run moves both the published background"
		      " and the ground every colour conversion reads");
		CHECK(rec.keys.isEmpty() && rec.pastes.isEmpty(),
		      "and the reply is not also typed into the application, which"
		      " is what the string-sequence branch exists for");
		// Put the global store back, because it outlives this backend and
		// every later check in this binary runs against it. Invalid is
		// where it stood: descriptor 0 is a pipe here, so the constructor
		// published a pair it had never been told.
		set_terminal_ground(QColor(), QColor());
	}

	// A PALETTE THAT ARRIVES MID-RUN, which is the ground's defect one store
	// along and total rather than partial. scan_osc4() writes into
	// caps_.palette16 on every reply, and set_terminal_palette() had exactly
	// ONE caller -- the constructor -- so an OSC 4 reply during a run was
	// parsed and published nowhere at all.
	//
	// It matters on the two tiers having to agree about one colour. The text
	// tier sends an index below sixteen and lets the terminal paint its own
	// scheme; anything that rasterises has to reach the same colour itself
	// through xterm256_rgb(). So a stale scheme is not a colour slightly off,
	// it is two tiers disagreeing within one frame.
	//
	// FED IN TWO HALVES, over a palette that is already set, which is what
	// makes the refusal mean something. A partial answer is refused rather
	// than mixed with the built-in table -- half a user's scheme and half
	// xterm's is a palette no terminal has -- and a check that fed all
	// sixteen at once, or that started from empty, could not tell that
	// refusal from "nothing has arrived yet".
	//
	// INDEX 0 IS BLACK, deliberately. An unanswered entry reads as a zero
	// QRgb, and black is qRgb(0, 0, 0) == 0xff000000 because qRgb sets the
	// alpha byte -- so the commonest colour in a real scheme is the one that
	// would break a completeness test written on the colour rather than on
	// the whole value.
	{
		const auto osc4 = [](int from, int to) {
			QByteArray b;
			for (int i = from; i <= to; ++i)
				b += "\033]4;" + QByteArray::number(i) + ";rgb:"
				   + QByteArray::number(i * 16, 16).rightJustified(2, '0')
				   + "/00/00\033\\";
			return b;
		};
		// PUMPED RATHER THAN FED, because thirteen replies are 286 bytes and
		// read_input() reads 256 at a time: one processEvents() leaves the
		// rest in the pipe, so the first version of this published nothing
		// and failed for a reason that had nothing to do with the code under
		// test. Bounded, and the bound is not the assertion -- the two checks
		// below are.
		const auto pump = [&](const QByteArray &bytes, int spins) {
			rec.clear();
			feeder.send(bytes);
			for (int i = 0; i < spins; ++i) QCoreApplication::processEvents();
		};
		QVector<QRgb> seed(16);
		for (int i = 0; i < 16; ++i) seed[i] = qRgb(0, 0, 255 - i);
		set_terminal_palette(seed);
		pump(osc4(0, 2), 200);
		// Non-vacuous, and the pair is what makes it so: only 3..15 are sent
		// below, so the publication cannot complete unless these three
		// arrived. A refusal that was really "nothing got through" would
		// leave the second check red.
		const bool refused = terminal_palette() == seed;
		pump(osc4(3, 15), 400);
		const QVector<QRgb> got = terminal_palette();
		bool published = got.size() == 16;
		for (int i = 0; i < got.size() && published; ++i)
			if (got[i] != qRgb(i * 16, 0, 0)) published = false;
		printf("info: three OSC 4 replies left the palette %s, and the"
		       " remaining thirteen left %d entry(ies)\n",
		       refused ? "as it was" : "changed", int(got.size()));
		CHECK(refused,
		      "a partial OSC 4 answer is refused rather than mixed with the"
		      " scheme already in hand");
		CHECK(published,
		      "while the sixteenth reply publishes the terminal's own scheme,"
		      " down the same path the ground's reply takes");
		// Cleared, because the palette is process-wide and outlives this
		// backend: every later check that quantises a colour would otherwise
		// match against a scheme invented here. Empty is where it stood,
		// descriptor 0 being a pipe so nothing was ever asked.
		set_terminal_palette(QVector<QRgb>());
	}

	// A LATE COLOUR CHANGE ASKS FOR A FRAME, which is the half the two
	// publications above were missing. Every reader of the ground resolves
	// at FRAME time -- a Default cell's colour, a translucent pixel's
	// composite, the compositor's kept pixel buffer -- so publishing without
	// drawing leaves the fix in a variable and the old ground on the screen
	// until something unrelated repaints. A theme toggled while an idle
	// program is up has nothing unrelated coming.
	//
	// OBSERVED THROUGH A COUNTING BACKEND RATHER THAN THE PTY, and that is
	// not convenience. Qtty::redraw() fans out over every live
	// FrameScheduler, which is the mechanism under test, so a scheduler over
	// a backend that counts present() calls sees exactly what the arrival
	// path asked for. Driving it through the live pty instead would need
	// input fed to descriptor 0, which hangs -- the fixture further down
	// records why -- and a scheduler over an AnsiBackend whose stdout is
	// this suite's own would write a frame into the middle of these PASS
	// lines.
	{
		struct Counter : ITerminalBackend {
			int frames = 0;
			QSize size() const override { return QSize(20, 5); }
			Capabilities capabilities() const override { return Capabilities(); }
			void present(const CellBuffer &, const QRegion &) override { ++frames; }
			void set_cursor(std::optional<QPoint>, CursorShape) override {}
			void set_event_sink(ITerminalEventSink *) override {}
			void suspend() override {}
			void resume() override {}
		};
		Counter counter;
		QWidget win;
		win.setAttribute(Qt::WA_DontShowOnScreen);
		win.resize(GridMetrics::cells(20, 5));
		QLabel label(QStringLiteral("ground"), &win);
		label.move(0, 0);
		win.show();
		QCoreApplication::processEvents();
		InputRouter ground_router(&win);
		Compositor ground_comp(&win, &ground_router);
		FrameScheduler ground_sched(&counter, &ground_comp, &win);
		// Settled first, so that anything counted below is the arrival's and
		// not a frame the scheduler already owed. The second render_now()
		// has an empty diff and no overlays, so it presents nothing -- which
		// the assertion depends on and the next line checks.
		ground_sched.render_now();
		ground_sched.render_now();
		const int settled = counter.frames;
		ground_sched.render_now();
		const bool quiet = counter.frames == settled;
		// A colour this backend has not already been told. The arrival check
		// above left it at #eeeeee, and a reply repeating what caps_ already
		// holds is correctly no news.
		feed("\033]11;rgb:3333/4444/5555\033\\");
		const int after = counter.frames;
		printf("info: a settled scheduler drew %d frame(s), and an OSC 11"
		       " reply naming a new ground drew %d more\n",
		       settled, after - settled);
		CHECK(quiet,
		      "a settled frame scheduler presents nothing, which is what"
		      " makes the next check mean something");
		CHECK(after > settled,
		      "while a ground arriving mid-run asks for a frame itself, a"
		      " publication nobody draws being a fix in a variable");
		// AND THE CELL SIZE, which is the same fault in the sibling branch
		// and predates the ground's. A font-size change in the terminal
		// moves the cell WITHOUT moving the cell count, which is why
		// read_winch() re-asks the geometry on every SIGWINCH -- and in that
		// case it returns before telling the sink anything, so the uploads
		// were forgotten and no frame was ever asked for. Every picture then
		// stayed at the old scale until something unrelated repainted.
		ground_sched.render_now();
		const int before_cell = counter.frames;
		feed("\033[6;24;12t");
		printf("info: a cell report naming a new size drew %d frame(s)\n",
		       counter.frames - before_cell);
		CHECK(counter.frames > before_cell,
		      "and so does a cell size, the uploads it forgets being what"
		      " makes the next frame right rather than what makes there be"
		      " one");
		set_terminal_ground(QColor(), QColor());
	}

	// A CAPABILITY THAT ARRIVES AFTER THE NEGOTIATION, which is the same
	// shape as the ground one above pointed at a DERIVED answer rather than
	// a stored one. `mode_` and `depth_` were computed once, in the
	// constructor, while scan_caps() goes on setting what they are computed
	// from: truecolor from an XTGETTCAP reply, kitty from its APC reply,
	// sixel from DA1.
	//
	// LATE IS THE DOCUMENTED CASE RATHER THAN AN EXOTIC ONE. collect_caps()
	// returns the moment the DA1 fence lands and its window is a READINESS
	// one -- which is why scan_caps() says of itself that it may be called
	// "again later for a reply that turns up during normal input", and why
	// the cell size already has a path for exactly that. The reply was
	// recorded and the negotiation never looked again.
	//
	// The symptom is a terminal drawn WORSE than it can be: 256-colour SGR
	// on a terminal that said RGB, or the mosaic on one that holds pictures.
	{
		// THE LEVER IS THE ENVIRONMENT OVERRIDE RATHER THAN A TERMINAL
		// REPLY, and that is measured rather than chosen. This suite runs
		// with TERM=xterm-kitty and a COLORTERM, so the negotiation already
		// answers the TOP tier and TrueColor with no reply at all --
		// measured, both were 4 and 3 before and after a kitty APC reply, so
		// a check written on one would have been green either way. A reply
		// cannot move what is already at the maximum, and a second
		// AnsiBackend constructed in a stripped environment cannot be fed:
		// two backends watching descriptor 0 hang, which the pty fixture
		// below records.
		//
		// What is under test is that the arrival path RE-DERIVES the two
		// negotiated answers at all -- they were computed once, in the
		// constructor -- and QTTY_GRAPHICS moves what negotiate_graphics()
		// returns, so it asks exactly that question with a lever this
		// process has.
		const QByteArray had_force = qgetenv("QTTY_GRAPHICS");
		const Capabilities before = backend.capabilities();
		qputenv("QTTY_GRAPHICS", "sixel");
		feed("\033_Gi=31;OK\033\\");
		const Capabilities after = backend.capabilities();
		printf("info: the graphics tier went from %d to %d across a late"
		       " reply, the colour depth %d to %d\n", int(before.graphics),
		       int(after.graphics), int(before.color), int(after.color));
		CHECK(before.graphics != after.graphics
		      && after.graphics == Capabilities::Sixel,
		      "a capability arriving after the negotiation is negotiated"
		      " again, rather than recorded and ignored");
		if (had_force.isEmpty()) qunsetenv("QTTY_GRAPHICS");
		else qputenv("QTTY_GRAPHICS", had_force);
		feed("\033_Gi=31;OK\033\\");       // and back, for what follows
		CHECK(rec.keys.isEmpty() && rec.pastes.isEmpty(),
		      "and the reply is not also typed into the application, which"
		      " is the fault the string-sequence branch exists for");
	}

	// AND A RESIZE REPORT NAMING A GRID NOTHING COULD HOLD. The same wire
	// that carries a legitimate report carries this one, and the guard was
	// `rows > 0 && cols > 0` alone -- so the size a multiplexer claims
	// became the size the compositor builds its buffers at. Measured here
	// rather than reasoned about, since what matters is whether the report
	// reaches the sink at all.
	feed("\033[8;2000000;2000000t");
	printf("info: a 2000000x2000000 resize report -> %lld resize(s)%s\n",
	       (long long)rec.resizes.size(),
	       rec.resizes.isEmpty() ? ""
	           : qPrintable(QStringLiteral(", %1x%2")
	                 .arg(rec.resizes[0].width()).arg(rec.resizes[0].height())));
	CHECK(rec.resizes.isEmpty(),
	      "a resize report naming a grid no terminal could have is dropped "
	      "rather than passed to the compositor");
	feed("\033[8;24;80t");
	CHECK(rec.resizes.size() == 1 && rec.resizes[0] == QSize(80, 24),
	      "while an ordinary report still arrives, so the bound is not a "
	      "refusal of resize reports");

	// AND THE OTHER END OF THE SAME GUARD, which nothing asserted -- see
	// project.md 8.723. The condition is `rows > 0 && cols > 0 && product
	// <= kMaxTerminalCells`, and the two checks above exercise only the
	// product. Measured by loosening the lower bound alone, to `rows >=
	// 0`: not one check in the suite went red, named or collateral.
	//
	// IT IS THE SAME NONSENSE AS THE ioctl DOOR'S and a different guard.
	// A terminal reporting zero rows arrives two ways -- TIOCGWINSZ, which
	// read_winch() refuses and a pty check covers, and this escape reply,
	// which nothing covered. One untrusted fact, two guards, and the
	// fixture was at the first; writing one of them is not writing the
	// other, which cost an entry aimed at the wrong door.
	//
	// What it would cost: a frame with no cells, whose rasterisation is a
	// null QImage that QPainter refuses to open and warns about once per
	// call. `stty rows 0` produces it.
	//
	// BOTH DIMENSIONS, because the guard names both and a break could
	// loosen either, and with a legitimate report after them as the
	// control -- a parser that dropped every report would satisfy the
	// refusals alone.
	feed("\033[8;0;100t");
	const int zero_rows = int(rec.resizes.size());
	feed("\033[8;30;0t");
	const int zero_cols = int(rec.resizes.size());
	feed("\033[8;30;100t");
	const bool good = rec.resizes.size() == 1
	                  && rec.resizes[0] == QSize(100, 30);
	printf("info: resize reports of 0 rows -> %d, 0 columns -> %d, and a"
	       " good one -> %s\n", zero_rows, zero_cols,
	       good ? "accepted" : "DROPPED");
	CHECK(zero_rows == 0 && zero_cols == 0 && good,
	      "a resize report naming zero rows or zero columns is dropped, "
	      "while a good one after them still arrives");

	feed("\033[6;19;10t");
	CHECK(rec.keys.isEmpty() && rec.resizes.isEmpty(),
	      "and the cell-size report is neither a key nor a resize");

	// An unterminated string sequence must not swallow the session. The
	// property asserted is that input AFTER it still arrives -- which is what
	// the byte cap buys, and what an unbounded wait would cost. Kept last
	// because it deliberately floods, and drained explicitly rather than
	// trusting one processEvents() to move five kilobytes.
	rec.clear();
	feeder.send(QByteArray("\033]11;") + QByteArray(5000, 'x'));
	for (int i = 0; i < 200; ++i) QCoreApplication::processEvents();
	rec.clear();
	feeder.send("\033[A");
	for (int i = 0; i < 200; ++i) QCoreApplication::processEvents();
	CHECK(rec.keys.size() == 1 && rec.keys[0].qt_key == Qt::Key_Up,
	      "input after an unterminated string sequence still arrives");

	// AND THE MALFORMED BRANCH'S OWN CAP, which is a different line in the
	// same parser and the one coverage named. The check above this feeds
	// PARAMETERS with no final, which reaches the cap that fires when the
	// buffer simply ends mid-sequence; this one feeds a byte that is
	// neither a parameter, nor an intermediate, nor a final -- 0x01 -- so
	// the parser takes the abandon road, finds no final and no following
	// escape, and reaches the second cap.
	//
	// THE FIRST VERSION OF THIS CHECK COULD NOT FAIL and the harness said
	// so twice. It fed digits, which never reach this branch at all, and it
	// asserted that the key AFTER the flood still arrives -- which is true
	// with the cap deleted, because the rule a few lines up abandons a
	// sequence the moment a NEW escape appears. What the cap alone decides
	// is whether the bytes it gave up on are delivered or held, so the
	// assertion is that the flood produced keys: with the cap they are the
	// control bytes they always were, without it they sit in a buffer until
	// something escapes.
	rec.clear();
	feeder.send(QByteArray("\033[1") + QByteArray(5000, '\001'));
	for (int i = 0; i < 200; ++i) QCoreApplication::processEvents();
	int flood_keys = rec.keys.size(), flood_other = 0;
	for (const KeyEvent &k : rec.keys)
		if (k.qt_key != Qt::Key_A || !k.ctrl) ++flood_other;
	rec.clear();
	feeder.send("\033[A");
	for (int i = 0; i < 200; ++i) QCoreApplication::processEvents();
	printf("info: a malformed CSI flood produced %d key(s), %d of them not "
	       "Ctrl+A\n", flood_keys, flood_other);
	CHECK(flood_keys > 0 && flood_other == 0 && rec.keys.size() == 1
	      && rec.keys[0].qt_key == Qt::Key_Up,
	      "a CSI the parser abandons is given up on rather than held, so "
	      "the control bytes behind it arrive as themselves and the next "
	      "real key still arrives");

	// -- the collector, driven over a socketpair. It takes descriptors rather
	//    than reaching for 0 and 1 precisely so this can exist: a real
	//    terminal would make every one of these a flaky experiment.
	{
		const auto ask = [](const QByteArray &answer, int timeout_ms, QByteArray *sent) {
			int fds[2];
			if (::socketpair(AF_UNIX, SOCK_STREAM, 0, fds) != 0) return TermCaps{};
			// The far end answers immediately; the collector polls until the
			// fence or the timeout, so a prompt answer exercises the early
			// return and an empty one exercises the timeout path.
			if (!answer.isEmpty()) {
				const ssize_t w = ::write(fds[1], answer.constData(), answer.size());
				(void)w;
			}
			const TermCaps c = collect_caps(fds[0], fds[0], timeout_ms);
			if (sent) {
				char buf[512];
				const ssize_t got = ::recv(fds[1], buf, sizeof(buf), MSG_DONTWAIT);
				if (got > 0) *sent = QByteArray(buf, int(got));
			}
			::close(fds[0]);
			::close(fds[1]);
			return c;
		};

		QByteArray asked;
		const TermCaps full = ask("\033_Gi=31;OK\033\\\033P1+r524742\033\\"
		                          "\033]11;rgb:f/f/f\033\\\033[6;19;10t"
		                          "\033[?62;4;22c", 500, &asked);
		CHECK(full.answered && full.kitty && full.sixel && full.truecolor
		      && full.bg_known && full.cell_px == QSize(10, 19),
		      "a terminal that answers everything is read completely");
		CHECK(asked.contains("\033[c"), "and it was asked before being read");

		// $TMUX IS INHERITED by a desktop terminal started from a pane,
		// where no tmux is in between. The terminal's own name says so, and
		// the query then goes out bare rather than in a wrapper nothing
		// there would open. tmux answers the same question for itself and
		// keeps the wrapper. In this order, so that the second leaves the
		// process knowing what it knew before.
		{
			const QByteArray had = qgetenv("TMUX");
			qputenv("TMUX", "/tmp/tmux-1000/default,1234,0");
			QByteArray bare, wrapped;
			const TermCaps direct =
			    ask("k\033P>|XTerm(398)\033\\\033[?62;4;22c", 500, &bare);
			const bool refuted = !inside_tmux();
			const TermCaps muxed =
			    ask("\033P>|tmux 3.5a\033\\\033]11;rgb:1c1c/1c1c/1c1c\007"
			        "\033[6;13;6t\033[?62;4;22c", 500, &wrapped);
			CHECK(refuted && direct.sixel && !bare.contains("\033Ptmux;")
			      && bare.startsWith("\033[>q") && bare.contains("\033[c"),
			      "a terminal that gives another name than tmux's is asked "
			      "directly, whatever $TMUX says");
			CHECK(inside_tmux() && muxed.answered
			      && wrapped.contains("\033Ptmux;"),
			      "and one that answers as tmux is asked through it");
			// But not for its ground, which tmux answers for the pane and
			// would never pass on with passthrough off (8.800).
			const int ground_at = wrapped.indexOf("\033]11;?\033\\");
			CHECK(ground_at >= 0 && ground_at < wrapped.indexOf("\033Ptmux;")
			      && !wrapped.contains("\033\033]11;") && muxed.bg_known
			      && muxed.bg[0] == 0x1c,
			      "and its ground is asked of tmux itself, outside the wrapper");
			const int cell_at = wrapped.indexOf("\033[16t");
			CHECK(cell_at >= 0 && cell_at < wrapped.indexOf("\033Ptmux;")
			      && !wrapped.contains("\033\033[16t")
			      && muxed.cell_px == QSize(6, 13),
			      "and so is its cell, which tmux answers for the pane");
			if (had.isEmpty()) qunsetenv("TMUX");
			else qputenv("TMUX", had);
		}

		// The fence is what ends the wait. Without it the collector must run
		// out its timeout rather than return early -- and must still keep
		// what did arrive, because a terminal that answered the graphics
		// query and nothing else is one we can draw on.
		const TermCaps partial = ask("\033_Gi=31;OK\033\\", 120, nullptr);
		CHECK(partial.kitty && !partial.answered,
		      "an answer without the fence still counts after the timeout");

		// Nothing at all: no capabilities, no hang.
		const TermCaps silent = ask(QByteArray(), 120, nullptr);
		CHECK(!silent.answered && !silent.kitty && !silent.sixel,
		      "a silent terminal yields nothing and returns");

		// A malformed background reply BEFORE a good one. scan_osc11
		// returns from the whole scan when a prefix it found does not
		// parse, where its sibling scan_osc4 goes on looking -- so one
		// truncated reply, or the literal text of one arriving as
		// type-ahead, hides every later reply in the same buffer.
		//
		// The pair is what says it: the good reply alone must be read, and
		// must still be read with the bad one in front of it. A check on
		// the second alone would pass against a scanner that read neither.
		{
			const QByteArray fence = "\033[?62;4;22c";
			const TermCaps clean = ask("\033]11;rgb:f/f/f\033\\" + fence,
			                           200, nullptr);
			// Truncated after the prefix: a colon and then the terminator,
			// which is what a reply cut off mid-flight looks like.
			const TermCaps after = ask("\033]11;rgb:\033\\"
			                           "\033]11;rgb:f/f/f\033\\" + fence,
			                           200, nullptr);
			printf("info: background known -- alone %d, after a truncated"
			       " reply %d\n", int(clean.bg_known), int(after.bg_known));
			CHECK(clean.bg_known && clean.bg[0] == 255,
			      "a background reply is read");
			CHECK(after.bg_known && after.bg[0] == 255,
			      "and is still read when a truncated one precedes it");
		}

		// The foreground on the wire, through the same fixture: the query
		// must GO OUT and the reply must come back parsed. Either half
		// alone is satisfiable by a scanner nobody asks or a question
		// nobody answers, and the pair is what says the round trip works.
		{
			QByteArray fg_asked;
			const TermCaps lit = ask("\033]10;rgb:d0d0/d0d0/d0d0\033\\"
			                         "\033]11;rgb:1c1c/1c1c/1c1c\033\\"
			                         "\033[?62;4;22c", 200, &fg_asked);
			CHECK(fg_asked.contains("\033]10;?"),
			      "the foreground query goes out on the wire with the rest");
			CHECK(lit.fg_known && lit.fg[0] == 0xd0 && lit.bg_known
			      && lit.bg[0] == 0x1c,
			      "and the terminal's answer to it comes back in the"
			      " capability, beside the background's");
		}

		// A terminal that DRIBBLES. Every check above writes one burst and
		// then goes quiet, which is the safe side of the hazard: the budget
		// was a counter decremented only where poll() returned nothing, so
		// a silent peer charges it correctly and a talkative one never
		// charges it at all.
		//
		// Three bytes every 20 ms is the shape of a held key repeating,
		// under the collector's 50 ms slice. Measured against the old code
		// through a socketpair, three bytes every 30 ms held a 100 ms probe
		// for 41.9 SECONDS -- bounded by the 4096-byte cap rather than by
		// the timeout, so raising the timeout does not help.
		//
		// The bound asserted is deliberately loose. section 11's own
		// benchmark refuses wall-clock assertions on a shared machine, and
		// this one is safe only because the gap is three orders of
		// magnitude: 100 ms against 41900. A second is generous for the
		// first and impossible for the second.
		{
			int fds[2];
			if (::socketpair(AF_UNIX, SOCK_STREAM, 0, fds) == 0) {
				std::atomic<bool> stop{false};
				// Terminates two ways, and needs both: the flag when the
				// collector returns, and the count if it never does.
				std::thread dribble([&] {
					for (int i = 0; i < 100 && !stop.load(); ++i) {
						const ssize_t w = ::write(fds[1], "\033[A", 3);
						(void)w;
						std::this_thread::sleep_for(
						    std::chrono::milliseconds(20));
					}
				});
				QElapsedTimer clock;
				clock.start();
				const TermCaps chatty = collect_caps(fds[0], fds[0], 100);
				const qint64 took = clock.elapsed();
				stop.store(true);
				dribble.join();
				::close(fds[0]);
				::close(fds[1]);
				printf("info: a 100 ms probe against a dribbling terminal"
				       " took %lld ms\n", static_cast<long long>(took));
				CHECK(took < 1000 && !chatty.answered,
				      "a probe honours its timeout while bytes keep"
				      " arriving");
			}
		}

		// A terminal that has gone away. This one found a real fault rather
		// than testing one: writing the query to a socket whose peer had
		// closed raised SIGPIPE and killed the whole suite with signal 13 and
		// no message -- which is what that failure always looks like, and
		// which would equally kill any qtty program whose output is a pipe
		// the reader has finished with. AnsiBackend ignores SIGPIPE now, so
		// the write fails and is reported instead of being fatal.
		int fds[2];
		if (::socketpair(AF_UNIX, SOCK_STREAM, 0, fds) == 0) {
			::close(fds[1]);
			const TermCaps dead = collect_caps(fds[0], fds[0], 120);
			CHECK(!dead.answered, "a terminal that has gone yields nothing");
			::close(fds[0]);
		}

		// And the other half of the same event, which the comment beside
		// signal(SIGPIPE, SIG_IGN) claims is covered and is not. Ignoring the
		// signal is justified there by "every write here already checks its
		// result"; no write in that file does. Four bind the return and
		// `(void)` it in the next statement, ferror() is never read, and the
		// frame path reads nothing at all -- so the signal that used to stop
		// a program whose reader had gone was traded for a program that does
		// not stop.
		//
		// Measured before this was written, with the chat example: stdin a
		// pty, stdout a pipe whose reader closes. Four seconds later it was
		// still running and still accumulating CPU, drawing frames into a
		// descriptor nothing was reading.
		//
		// The read path already decided what "the terminal has gone" means --
		// read_input() delivers Ctrl-D on EOF -- so the write path says the
		// same thing rather than inventing a second answer.
		{
			int out[2];
			if (::pipe(out) == 0) {
				::close(out[0]);                      // the reader goes away
				Recorder gone;
				AnsiBackend dead_out;
				dead_out.set_event_sink(&gone);
				CellBuffer frame(20, 3);
				frame.text(0, 0, QStringLiteral("into the void"));

				const int keep_out = ::dup(1);
				fflush(stdout);
				::dup2(out[1], 1);
				dead_out.present(frame, QRegion());
				fflush(stdout);
				::dup2(keep_out, 1);                  // report on the real one
				::close(keep_out);
				::close(out[1]);
				// Sticky, and it would follow every later printf in this
				// suite down the real descriptor if it were left set.
				clearerr(stdout);

				CHECK(gone.lost == 1 && gone.keys.isEmpty(),
				      "a frame written to a terminal that has gone tells the"
				      " sink on the seam, as EOF on the way in does, and"
				      " not as a keystroke anybody could have taken");
			}
		}
	}

	// -- negotiation. The rules, against capability sets built by hand:
	//    owning a terminal that answers each way is not a thing a suite can
	//    do, and that is exactly why the rules were env-sniffing before.
	{
		const QByteArray had_term = qgetenv("TERM");
		const QByteArray had_prog = qgetenv("TERM_PROGRAM");
		const QByteArray had_kwid = qgetenv("KITTY_WINDOW_ID");
		const QByteArray had_gfx = qgetenv("QTTY_GRAPHICS");
		const QByteArray had_ct = qgetenv("COLORTERM");
		// TMUX belongs in this list and was not in it.
		// negotiate_graphics() consults inside_tmux(), which reads $TMUX, so
		// running the suite INSIDE TMUX gave four failures here -- and the
		// person most likely to run a terminal library's suite inside tmux is
		// the person writing it. Measured: `TMUX=... make test` was red
		// before this, with four failures, and is green after.
		//
		// QTTY_COLOR was tried in the same list and REMOVED again, which is
		// worth the sentence: it is an explicit user override of colour
		// depth, several checks below negotiate against the depth it sets,
		// and neutralising it took `QTTY_COLOR=mono` from two failures to
		// SEVEN. The variable a fixture must neutralise is one the code
		// under test reads incidentally, not one the user set to change the
		// answer. That two remain is recorded in section 7 rather than
		// papered over here.
		//
		// The rule the list follows, so the next variable is not missed the
		// same way: neutralise every variable the function UNDER TEST reads,
		// not every variable this file happens to know about.
		const QByteArray outer_tmux = qgetenv("TMUX");
		qunsetenv("QTTY_GRAPHICS");
		qunsetenv("KITTY_WINDOW_ID");
		qunsetenv("TERM_PROGRAM");
		qunsetenv("COLORTERM");
		qunsetenv("TMUX");

		TermCaps none;                       // answered nothing at all
		TermCaps kitty;  kitty.answered = true;  kitty.kitty = true;
		TermCaps sixel;  sixel.answered = true;  sixel.sixel = true;
		TermCaps plain;  plain.answered = true;  // answered, and has neither

		qputenv("TERM", "xterm-kitty");
		CHECK(negotiate_graphics(kitty) == Capabilities::KittyAlpha,
		      "a terminal that answers the kitty query gets the kitty tier");

		// The discriminating case, and the reason any of this exists. $TERM
		// says kitty; the terminal answered the fence and did NOT answer the
		// graphics query, so kitty is a real no. Sniffing alone would emit
		// kitty escapes at a terminal that cannot read them.
		CHECK(negotiate_graphics(plain) == Capabilities::Halfblocks,
		      "but a measured no beats $TERM saying yes");

		// ...and the other direction is preserved rather than sacrificed: a
		// terminal that answered NOTHING has told us nothing, so the old
		// reading of $TERM still stands. Dropping to the floor here would
		// regress every terminal behind a multiplexer that eats the query.
		CHECK(negotiate_graphics(none) == Capabilities::KittyAlpha,
		      "a silent terminal still gets what $TERM claims");

		qputenv("TERM", "xterm-256color");
		CHECK(negotiate_graphics(sixel) == Capabilities::Sixel,
		      "device attribute 4 selects sixel whatever $TERM says");
		CHECK(negotiate_graphics(none) == Capabilities::Halfblocks,
		      "and an unremarkable $TERM with no answer is half-blocks");

		// Inside tmux a DIRECT placement would land at the outer terminal's
		// cursor rather than where tmux draws, so it arrives in the wrong
		// place. Unicode placeholders carry an image through correctly -- but
		// only where the id survives, and this capability set is not true
		// colour, so the id could not. Half-blocks are the fallback, being
		// text already. The placeholder case is checked below.
		const QByteArray had_tmux = qgetenv("TMUX");
		qputenv("TMUX", "/tmp/tmux-1000/default,1234,0");
		qputenv("TERM", "xterm-kitty");
		CHECK(inside_tmux(), "$TMUX is how tmux is known");
		// "whose depth cannot carry the id" is the premise, and the depth
		// came from the environment. With QTTY_COLOR=truecolor set it CAN
		// carry it, so there is no fallback and this went red for the
		// library being right -- the mirror of the check below, which went
		// red under QTTY_COLOR=mono for the same reason in the other
		// direction. Neither pinned the one thing its sentence names.
		const QByteArray outer_color = qgetenv("QTTY_COLOR");
		qputenv("QTTY_COLOR", "xterm256");
		CHECK(negotiate_graphics(kitty) == Capabilities::Halfblocks,
		      "and a kitty terminal whose depth cannot carry the id falls back");
		if (outer_color.isEmpty()) qunsetenv("QTTY_COLOR");
		else qputenv("QTTY_COLOR", outer_color);
		qunsetenv("TMUX");
		qputenv("TERM", "screen-256color");
		CHECK(inside_tmux(), "$TERM saying screen is enough on its own");
		qputenv("TERM", "xterm-kitty");
		CHECK(!inside_tmux(), "and an ordinary $TERM with no $TMUX is not tmux");
		if (!had_tmux.isEmpty()) qputenv("TMUX", had_tmux);

		// The query is wrapped so the terminal UNDERNEATH answers. Unwrapped,
		// tmux answers it itself -- it is a terminal too, and it knows
		// nothing about what it is sitting in -- and the fence rule would
		// then believe that answer.
		const QByteArray wrapped = tmux_wrap("\033[c");
		CHECK(wrapped.startsWith("\033Ptmux;") && wrapped.endsWith("\033\\"),
		      "passthrough is a DCS tmux string");
		CHECK(wrapped.contains("\033\033["),
		      "and every ESC inside it is doubled");
		CHECK(tmux_wrap("plain") == QByteArray("\033Ptmux;plain\033\\"),
		      "a payload with no ESC is carried as it is");

		// Placeholders: needed only where something in between would move a
		// direct placement without knowing it had, and safe only where the
		// image id survives the trip.
		TermCaps tcaps; tcaps.answered = true; tcaps.kitty = true;
		tcaps.truecolor = true;
		qputenv("TMUX", "/tmp/tmux-1000/default,1234,0");
		CHECK(use_placeholders(tcaps, Capabilities::TrueColor),
		      "inside tmux a true-colour kitty terminal uses placeholders");
		// The id travels in the FOREGROUND COLOUR, so at 256 colours it would
		// be quantised to a palette index and the terminal would look up the
		// wrong image, or none at all.
		CHECK(!use_placeholders(tcaps, Capabilities::Xterm256),
		      "but not at 256 colours, which would quantise the id away");
		TermCaps nokitty; nokitty.answered = true;
		CHECK(!use_placeholders(nokitty, Capabilities::TrueColor),
		      "and neither does one proven NOT to speak the protocol");
		// And with them available, tmux no longer forces half-blocks: that
		// refusal was only ever standing in for this.
		// The DEPTH is pinned for this one, because negotiate_graphics()
		// reads it from the environment while the three checks above pass it
		// explicitly. With QTTY_COLOR=mono in the environment the id cannot
		// travel in the foreground colour, the fallback is half-blocks, and
		// this check went red for the library behaving correctly -- measured,
		// it is the only failure `QTTY_COLOR=mono make test` produced.
		//
		// Set rather than unset. Unsetting it makes the depth follow $TERM,
		// which varies per machine; unsetting it across the whole block was
		// tried and took the same run from two failures to seven. What this
		// check means is "at a depth that can carry the id", and the
		// neighbours say so by passing TrueColor, so this says it the same
		// way.
		const QByteArray had_color = qgetenv("QTTY_COLOR");
		qputenv("QTTY_COLOR", "truecolor");
		CHECK(negotiate_graphics(tcaps) == Capabilities::Kitty,
		      "so tmux stops forcing half-blocks once placeholders can carry it");
		if (had_color.isEmpty()) qunsetenv("QTTY_COLOR");
		else qputenv("QTTY_COLOR", had_color);
		qunsetenv("TMUX");
		CHECK(!use_placeholders(tcaps, Capabilities::TrueColor),
		      "outside tmux a real placement is cheaper and exact");
		if (!had_tmux.isEmpty()) qputenv("TMUX", had_tmux);

		// The variant is chosen by $TERM because it cannot be asked, and both
		// answers draw -- so a wrong one costs appearance, not correctness.
		qputenv("TERM_PROGRAM", "WezTerm");
		CHECK(negotiate_graphics(kitty) == Capabilities::Kitty,
		      "wezterm gets the kitty tier without alpha over text");
		qunsetenv("TERM_PROGRAM");

		// An explicit override outranks the terminal itself: it is the
		// contract with a cooperating one, and the only way to test a tier
		// this machine's terminal does not have.
		qputenv("QTTY_GRAPHICS", "sixel");
		CHECK(negotiate_graphics(plain) == Capabilities::Sixel,
		      "QTTY_GRAPHICS wins over the measurement");
		qunsetenv("QTTY_GRAPHICS");

		// The colour override, which is the same contract as QTTY_GRAPHICS
		// and the only way to exercise a depth this terminal does not have.
		qputenv("QTTY_COLOR", "mono");
		CHECK(negotiate_color(TermCaps{}) == Capabilities::Mono, "QTTY_COLOR=mono");
		qputenv("QTTY_COLOR", "16");
		CHECK(negotiate_color(TermCaps{}) == Capabilities::Ansi16, "QTTY_COLOR=16");
		qputenv("QTTY_COLOR", "256");
		CHECK(negotiate_color(TermCaps{}) == Capabilities::Xterm256, "QTTY_COLOR=256");
		qputenv("QTTY_COLOR", "truecolor");
		TermCaps nope;
		CHECK(negotiate_color(nope) == Capabilities::TrueColor, "QTTY_COLOR=truecolor");

		// THE SECOND SPELLING OF EACH, which the four checks above do not
		// reach. Every depth this override accepts has two names, and
		// branch coverage said three of the four aliases had never matched
		// -- `24bit` had never even been EVALUATED, because `truecolor`
		// short-circuits before it.
		//
		// An alias is not decoration: it is what a person types, and the
		// only reason to carry `24bit` and `ansi16` at all is that somebody
		// will write them. A dead one fails silently by falling through to
		// detection, which on a capable terminal looks exactly like the
		// override having worked.
		{
			const struct { const char *set; Capabilities::ColorDepth depth;
			} spellings[] = {
				{ "mono",      Capabilities::Mono      },
				{ "1",         Capabilities::Mono      },
				{ "16",        Capabilities::Ansi16    },
				{ "ansi16",    Capabilities::Ansi16    },
				{ "256",       Capabilities::Xterm256  },
				{ "xterm256",  Capabilities::Xterm256  },
				{ "truecolor", Capabilities::TrueColor },
				{ "24bit",     Capabilities::TrueColor },
			};
			QStringList wrong;
			for (const auto &sp : spellings) {
				qputenv("QTTY_COLOR", sp.set);
				if (negotiate_color(TermCaps{}) != sp.depth)
					wrong << QLatin1String(sp.set);
			}
			if (!wrong.isEmpty())
				printf("info: QTTY_COLOR spellings that did not take: %s\n",
				       qPrintable(wrong.join(QStringLiteral(", "))));
			CHECK(wrong.isEmpty()
			      && sizeof(spellings) / sizeof(spellings[0]) == 8,
			      "both spellings of each of the four colour depths select "
			      "the depth they name");
		}
		qunsetenv("QTTY_COLOR");

		// $TERM read upward only, and downward only to refuse: an empty or
		// dumb TERM is the one weak signal allowed to turn colour OFF,
		// because being wrong that way costs colour rather than garbage.
		qputenv("TERM", "dumb");
		CHECK(negotiate_color(nope) == Capabilities::Mono, "TERM=dumb is monochrome");
		qputenv("TERM", "xterm-direct");
		CHECK(negotiate_color(nope) == Capabilities::TrueColor,
		      "a -direct terminfo entry is direct colour");
		qputenv("TERM", "vt220");
		CHECK(negotiate_color(nope) == Capabilities::Ansi16,
		      "and the documented floor is sixteen colours");
		qputenv("COLORTERM", "truecolor");
		CHECK(negotiate_color(nope) == Capabilities::TrueColor,
		      "COLORTERM may say yes even though it is inherited across ssh");
		qunsetenv("COLORTERM");

		// Colour: measured truecolor is a yes, and $COLORTERM stays a
		// yes-only signal because it survives an ssh to a machine whose
		// terminal is not the one that set it.
		TermCaps tc; tc.answered = true; tc.truecolor = true;
		qputenv("TERM", "xterm-256color");
		CHECK(negotiate_color(tc) == Capabilities::TrueColor,
		      "XTGETTCAP proves direct colour");
		CHECK(negotiate_color(plain) == Capabilities::Xterm256,
		      "and without it $TERM is still read");

		if (had_term.isEmpty()) qunsetenv("TERM"); else qputenv("TERM", had_term);
		if (!had_prog.isEmpty()) qputenv("TERM_PROGRAM", had_prog);
		if (!had_kwid.isEmpty()) qputenv("KITTY_WINDOW_ID", had_kwid);
		if (!had_gfx.isEmpty()) qputenv("QTTY_GRAPHICS", had_gfx);
		if (!had_ct.isEmpty()) qputenv("COLORTERM", had_ct);
		if (!outer_tmux.isEmpty()) qputenv("TMUX", outer_tmux);
	}

	// ---------------------------------------------------------- a real terminal
	// The startup query, raw mode and the SIGWINCH path all require stdin and
	// stdout to BE a terminal: collect_caps() is skipped on a pipe, ioctl
	// TIOCGWINSZ fails, and query_geometry() writes nothing. Testing them
	// against a socketpair proves the parser and leaves the wiring uncovered,
	// so the suite makes a pty and puts the backend on it.
	{
		int master = -1, slave = -1;
		if (::openpty(&master, &slave, nullptr, nullptr, nullptr) != 0) {
			printf("FAIL: could not open a pty\n");
			++fails;
		} else {
			// Non-blocking, or the drain loop below never returns: a pty
			// master read blocks once the buffer is empty, and "read until it
			// is empty" is only bounded if the descriptor says so.
			::fcntl(master, F_SETFL, O_NONBLOCK);
			// $TERM is set explicitly rather than inherited. This machine's
			// is "screen", which inside_tmux() correctly reads as a
			// multiplexer and which would make the tier half-blocks -- so
			// without this the test asserts the ambient environment rather
			// than the code, and passes or fails by where it was run.
			const QByteArray pty_term = qgetenv("TERM");
			const QByteArray pty_tmux = qgetenv("TMUX");
			qputenv("TERM", "xterm-kitty");
			qunsetenv("TMUX");

			winsize ws{};
			ws.ws_col = 80;
			ws.ws_row = 24;
			::ioctl(slave, TIOCSWINSZ, &ws);

			// Pre-loaded so it is already readable when the constructor asks.
			// A pty buffers, so this is the terminal having answered promptly
			// rather than a race being papered over.
			const QByteArray answer = "\033_Gi=31;OK\033\\"
			                          "\033[?2026;1$y"
			                          "\033P1+r524742=38\033\\"
			                          "\033]11;rgb:1c1c/1c1c/1c1c\033\\"
			                          "\033[6;19;10t"
			                          "\033[?62;4;22c";
			const ssize_t pre = ::write(master, answer.constData(), answer.size());
			(void)pre;

			// Flushed at every switch. stdout is block-buffered when it is
			// not a terminal, so anything still in the buffer would be
			// written down whichever descriptor 1 happens to be at flush
			// time -- which put half a PASS line into the pty the first time.
			const int keep_in = ::dup(0), keep_out = ::dup(1);
			fflush(stdout);
			::dup2(slave, 0);
			::dup2(slave, 1);
			{
				AnsiBackend live;
				Recorder live_rec;
				live.set_event_sink(&live_rec);
				const Capabilities c = live.capabilities();

				fflush(stdout);
				::dup2(keep_out, 1);          // report on the real stdout
				CHECK(c.graphics == Capabilities::KittyAlpha
				          || c.graphics == Capabilities::Kitty,
				      "on a real terminal the startup query picks the kitty tier");
				CHECK(c.cell_px == QSize(10, 19),
				      "and the cell size it reported is kept");
				CHECK(c.background_known && c.background == QColor(0x1c, 0x1c, 0x1c),
				      "and so is its background");
				CHECK(live.size() == QSize(80, 24),
				      "and the size came from the terminal, not the fallback");
				// The positive half of the pair below. Neither was asserted
				// anywhere, and an unasserted pair is how a flag keyed to
				// the wrong descriptor survives: "nothing claimed" satisfies
				// the negative on its own.
				CHECK(c.mouse && c.bracketed_paste,
				      "and with both ends a terminal the modes are claimed");

				// What a program in THIS seat can ask about its own session.
				// There is no exec() on the stack: the application drives its
				// own frame loop, which backend.h supports, which
				// qtty-replay --ansi is, and which is the arrangement an
				// adopted TUI codebase arrives in. Both free functions read
				// the pointer exec() sets, so until they fell back to the
				// ownership record this seat was told "nothing was
				// negotiated" and "no TUI is running" -- beside a backend
				// that had just negotiated a kitty tier and taken the
				// alternate screen. Overlay believes the second one and
				// builds a GUI twin window when it is false.
				//
				// Against the backend's own answer rather than against
				// literals: what is asserted is that the two agree, which
				// cannot go stale as the negotiation learns fields.
				CHECK(Qtty::capabilities().graphics == c.graphics
				          && Qtty::capabilities().cell_px == c.cell_px
				          && Qtty::capabilities().background == c.background,
				      "a program driving its own frame loop can ask qtty what"
				      " the terminal is, the free function answering for"
				      " whoever has the screen");
				CHECK(Qtty::is_tui_active(),
				      "and is told a TUI is running, which is what Overlay"
				      " reads to leave the compositing to the runtime");

				// AND A FONT CHOSEN TOO LATE IS APPLIED, which 8.414
				// recorded as the holder's half and 8.516 took on their
				// instruction. It used to say "no effect" and stop there:
				// setup() read set_font()'s two statics and nothing else
				// did, so a call afterwards stored a family nobody would
				// ask for again.
				//
				// HERE because this is where a TUI is demonstrably running,
				// which is what makes the relayout observable at all --
				// terminal_cells() is the backend's size and is invalid
				// without one.
				//
				// THE REFUSAL IS THE HALF THAT MATTERS MOST. setup() ends a
				// bad font with qFatal, and the late path must not: a font
				// picker in a preferences dialog cannot be allowed to kill
				// a running program. So the grid keeps what it has, the
				// sentence names the font, and the statics forget it -- or
				// the next legitimate call would pick the refused family
				// back out of them.
				//
				// Reset afterwards the way suite_render already does, since
				// these statics outlive the check and setup() reads them.
				{
					QtMessageHandler prev_h = qInstallMessageHandler(keep_message);
					g_said.clear();
					const int cw0 = GridMetrics::cw(), ch0 = GridMetrics::ch();

					Qtty::set_font(QStringLiteral("Some Mono"), 12);
					const QString refused = g_said;
					g_said.clear();
					const bool held = GridMetrics::cw() == cw0
					               && GridMetrics::ch() == ch0;
					const QFont after_refusal = Qtty::grid_font_request();

					Qtty::set_font(QStringLiteral("DejaVu Sans Mono"), 24);
					const QString taken = g_said;
					g_said.clear();
					const bool moved = GridMetrics::cw() != cw0
					                || GridMetrics::ch() != ch0;

					Qtty::set_font(QString(), 0);          // as it was
					const bool back = GridMetrics::cw() == cw0
					               && GridMetrics::ch() == ch0;
					g_said.clear();
					qInstallMessageHandler(prev_h);

					CHECK(held && (!kLogged || (refused.contains(QStringLiteral("Some Mono"))
					      && refused.contains(QStringLiteral("unchanged")))),
					      "a font the grid cannot be laid on is refused by a"
					      " late set_font() rather than ending the program,"
					      " and the grid keeps what it had");
					CHECK(after_refusal.family()
					      != QStringLiteral("Some Mono"),
					      "and the refused family does not linger in the"
					      " statics, where the next re-measure would pick it"
					      " up and refuse again");
					CHECK(moved && taken.isEmpty(),
					      "while a font it CAN be laid on moves the metrics,"
					      " and says nothing -- the call having worked");
					CHECK(back,
					      "and choosing nothing puts the measured default"
					      " back, which is what makes this check leave the"
					      " grid as it found it");
				}

				// The resize half, which is the reason this is tied to input
				// at all: a font change moves the pixel geometry without
				// moving the cell count, so the backend must ask again. The
				// query goes out on stdout; the answer would come back on
				// stdin like everything else.
				fflush(stdout);
				::dup2(slave, 1);
				char drain[4096];
				while (::read(master, drain, sizeof(drain)) > 0) { }
				ws.ws_col = 100;
				ws.ws_row = 30;
				::ioctl(slave, TIOCSWINSZ, &ws);
				::raise(SIGWINCH);
				for (int i = 0; i < 50; ++i) QCoreApplication::processEvents();
				// ACCUMULATED RATHER THAN ONE READ, which every other
				// byte-reading check in this fixture already does and this
				// one did not. A single read() returns what happens to be
				// available, not everything written: the backend puts the
				// handover's title, its colour queries and this geometry
				// query out in separate write(2) calls, so a reader that
				// takes one chunk can stop before the last of them -- and
				// anything written between the drain above and the read
				// pushes the query out of the first chunk entirely.
				//
				// Measured as a real failure under `make check` on a loaded
				// machine: 2378 checks of 2379 with nothing skipped, this
				// check red on `written.contains("\033[16t")` while its
				// sibling, which reads the sink rather than the wire, passed
				// -- so the query HAD gone out and the reader missed it.
				//
				// The comfortable explanation was the 50 spins being too few
				// for the signal to arrive, and it is disproved rather than
				// merely unconfirmed: instrumented over four full runs at
				// load 180, the resize was already reported before the first
				// spin and 101 bytes arrived carrying both queries.
				QByteArray written;
				char out[4096];
				ssize_t got;
				while ((got = ::read(master, out, sizeof(out))) > 0)
					written.append(out, int(got));

				fflush(stdout);
				::dup2(slave, 1);
				// The settle policy WIRED, not merely correct: a policy
				// nothing consults is the fault this suite keeps finding.
				// Driven at the sixel tier, since that is the one that pays
				// for movement -- kitty is excluded by design because a
				// placement there has a handle.
				{
					const QByteArray had_gfx = qgetenv("QTTY_GRAPHICS");
					qputenv("QTTY_GRAPHICS", "sixel");
					AnsiBackend sx;
					Recorder sx_rec;
					sx.set_event_sink(&sx_rec);
					CellBuffer f(20, 6);
					CellImage ci;
					ci.key = 77;
					ci.cell_rect = QRect(0, 0, 4, 2);
					QImage probe_img(8, 8, QImage::Format_ARGB32);
					probe_img.fill(QColor(255, 0, 0));
					ci.pixmap = QPixmap::fromImage(probe_img);
					f.images.append(ci);

					const auto emit_frame = [&](const QRect &at) {
						f.images[0].cell_rect = at;
						while (::read(master, drain, sizeof(drain)) > 0) { }
						sx.present(f, QRegion());
						QByteArray got;
						ssize_t n;
						while ((n = ::read(master, drain, sizeof(drain))) > 0)
							got.append(drain, int(n));
						return got;
					};
					const QByteArray still = emit_frame(QRect(0, 0, 4, 2));
					const int owed_still = sx.deferred_ms();
					const QByteArray moved = emit_frame(QRect(0, 2, 4, 2));
					const int owed_moved = sx.deferred_ms();
					fflush(stdout);
					::dup2(keep_out, 1);
					CHECK(still.contains("\033P0;1;0q"),
					      "a still placement is emitted as real sixel");
					// AND THE BACKEND SAYS IT IS OWED A FRAME, which is the
					// half the compositor reads and which no check reached.
					// Coverage named it: of the forty-two uncovered lines in
					// ansi_backend.cpp, these two were the only ones not
					// explained by the child-process blind spot, and the
					// only use of deferred_ms() anywhere in the suite was a
					// FAKE backend overriding it -- an interface asserted
					// through a stand-in while its real implementation went
					// unrun. The compositor turns this into `deferred`, which
					// is what gets a settled placement its real pixels back
					// rather than leaving it coarse until something else
					// repaints.
					printf("info: the sixel backend is owed %d ms after a"
					       " still frame and %d after a moved one\n",
					       owed_still, owed_moved);
					CHECK(owed_still == 0 && owed_moved > 0,
					      "and the backend asks for a later frame once a"
					      " placement has moved, having nothing owed while"
					      " it was still");
					// BOTH halves, and the second is the one this was
					// missing: "degrades to the mosaic" was asserted only as
					// the ABSENCE of sixel, which an empty frame satisfies --
					// and an empty frame is exactly what the fixture used to
					// produce. QImage(8, 8, ARGB32) does not initialise its
					// pixels, and on this machine they came out fully
					// transparent, so the mosaic composed nothing and the
					// check passed over a blank screen. With an opaque image
					// the frame carries what the policy promises: a red pair
					// of SGRs and four upper-half-block cells at the rows the
					// placement moved to. The block is matched by its UTF-8
					// bytes because this file is ASCII.
					CHECK(!moved.contains("\033P0;1;0q")
					      && moved.contains(QByteArray("\xe2\x96\x80")),
					      "and a moved one degrades to the mosaic instead");
					// DOWN TO THE LAST ROW, where a sixel scrolls the screen:
					// it ends a row above, and that row is half blocks.
					{
						fflush(stdout);
						::dup2(slave, 1);
						AnsiBackend low;
						Recorder low_rec;
						low.set_event_sink(&low_rec);
						const int ch = GridMetrics::ch();
						CellBuffer lf(20, 6);
						CellImage li;
						QImage tall(8, 3 * ch, QImage::Format_ARGB32);
						tall.fill(QColor(255, 0, 0));
						li.pixmap = QPixmap::fromImage(tall);
						li.key = 78;
						li.cell_rect = QRect(2, 3, 4, 3);
						lf.images = {li};
						while (::read(master, drain, sizeof(drain)) > 0) { }
						low.present(lf, QRegion());
						QByteArray got;
						ssize_t n;
						while ((n = ::read(master, drain, sizeof(drain))) > 0)
							got.append(drain, int(n));
						// Tiny cells, two of which one band can cross.
						const bool rule = sixel_rows(24, 13) == 23
						               && sixel_rows(24, 11) == 23
						               && sixel_rows(24, 10) == 22
						               && sixel_rows(1, 20) == 0;
						fflush(stdout);
						::dup2(keep_out, 1);
						const int raster = got.indexOf("\"1;1;");
						const QList<QByteArray> size =
						    got.mid(raster + 5, 12).split('#').first().split(';');
						CHECK(raster > 0 && size.size() == 2
						      && size.at(1).toInt() == 2 * ch
						      && got.contains(QByteArray("\xe2\x96\x80")),
						      "a sixel picture on the terminal's last row ends above"
						      " it, the row in half blocks");
						CHECK(rule, "and two rows above where cells are so small"
						      " that one would not hold the band after it");

						// That row alone, under a frame sent as one sixel: what
						// is above it is not text for having been in the call.
						// While a picture is settling, which is when the
						// screen's cells are remembered; again where the machine
						// took so long that it had settled.
						QImage blank(20 * GridMetrics::cw(), 6 * ch,
						             QImage::Format_ARGB32);
						blank.fill(Qt::black);
						QByteArray above, text;
						int owed = 0;
						for (int go = 0; go < 20 && !owed; ++go) {
							fflush(stdout);
							::dup2(slave, 1);
							lf.set_glyph(3, 1, QStringLiteral(" "));
							lf.set_glyph(4, 1, QStringLiteral(" "));
							lf.images = {li};
							lf.images[0].cell_rect = QRect(2, go % 2, 4, 3);
							low.present(lf, QRegion());
							lf.images[0].cell_rect = QRect(8, go % 2, 4, 3);
							low.present(lf, QRegion());
							low.present_pixels(blank, QRegion(0, 0, 1, 1));
							lf.images.clear();
							// Its own each time, what the time before wrote
							// coming late.
							lf.set_glyph(3, 1, QStringLiteral("~"));
							lf.set_glyph(4, 1, QString(QChar('a' + go)));
							low.present(lf, QRegion(0, 5, 20, 1));
							low.present(lf, QRegion(0, 0, 20, 5));
							owed = low.deferred_ms();
							// Waited for: a loaded machine hands a pty's
							// bytes over late.
							above.clear();
							pollfd ready{master, POLLIN, 0};
							while (::poll(&ready, 1, 200) > 0
							       && (n = ::read(master, drain,
							                      sizeof(drain))) > 0)
								above.append(drain, int(n));
							fflush(stdout);
							::dup2(keep_out, 1);
							text = QByteArray("~") + char('a' + go);
						}
						CHECK(owed > 0 && above.contains(text),
						      "and the text over a sixel frame is written once the"
						      " frame is gone, only its last row having been");
					}
					// iTerm2, the one tier whose emission nothing asserted.
					// suite_graphics round-trips the encoders and its parse
					// half is the strongest thing in that file; sixel and
					// kitty are each checked on the wire above, while OSC
					// 1337 appeared in no test at all. Third application of
					// the search key, third find.
					//
					// That sentence carried a count of suite_graphics'
					// checks until 2026-09-03, and the count was wrong by
					// thirty. A number describing ANOTHER file's present
					// state cannot be maintained from here and nothing was
					// checking it -- and it propagated, into a project.md
					// entry written to correct a different stale claim.
					fflush(stdout);
					::dup2(slave, 1);          // present() must write to the pty
					qputenv("QTTY_GRAPHICS", "iterm2");
					AnsiBackend it2;
					Recorder it2_rec;
					it2.set_event_sink(&it2_rec);
					f.images[0].cell_rect = QRect(0, 0, 4, 2);
					while (::read(master, drain, sizeof(drain)) > 0) { }
					it2.present(f, QRegion());
					QByteArray itout;
					{
						ssize_t n;
						while ((n = ::read(master, drain, sizeof(drain))) > 0)
							itout.append(drain, int(n));
					}
					fflush(stdout);
					::dup2(keep_out, 1);
					CHECK(itout.contains("\033]1337;File=inline=1"),
					      "the iTerm2 tier emits its image to the terminal");
					// Sized in CELLS, which is the half that makes cropping
					// work: OSC 1337 takes a cell count, so cropping the
					// pixels without it squeezes the whole picture into the
					// visible rows instead of hiding the rest.
					CHECK(itout.contains("width=4") && itout.contains("height=2"),
					      "sized in cells, matching the placement");
					fflush(stdout);
					::dup2(slave, 1);

					// The exclusion, which is a claim and therefore needs a
					// check: kitty placements have handles, so moving one is
					// a short escape with no re-upload and degrading it would
					// trade a cheap correct picture for a coarse one. Without
					// this, "excluded" is a comment.
					fflush(stdout);
					::dup2(slave, 1);          // present() must write to the pty
					qputenv("QTTY_GRAPHICS", "kitty");
					AnsiBackend kt;
					Recorder kt_rec;
					kt.set_event_sink(&kt_rec);
					const auto kitty_frame = [&](const QRect &at) {
						f.images[0].cell_rect = at;
						while (::read(master, drain, sizeof(drain)) > 0) { }
						kt.present(f, QRegion());
						QByteArray got;
						ssize_t n;
						while ((n = ::read(master, drain, sizeof(drain))) > 0)
							got.append(drain, int(n));
						return got;
					};
					kitty_frame(QRect(0, 0, 4, 2));
					const QByteArray kmoved = kitty_frame(QRect(0, 2, 4, 2));
					fflush(stdout);
					::dup2(keep_out, 1);
					CHECK(kmoved.contains("\033_G"),
					      "a moved kitty placement is NOT degraded, having a handle");

					// Frame edits (8.812): on a terminal that answered the
					// edit query, a picture replacing the one before it at
					// the same cells and size goes out as the rectangle that
					// changed, under the old id, and one whose pixels are the
					// same goes out as nothing but its placement. BeerSSH
					// measured the whole 900x558 picture of example/raster
					// sent for every frame that moved.
					{
						fflush(stdout);
						::dup2(slave, 1);
						const QByteArray fa = "\033_Gi=31;OK\033\\"
						                      "\033_Gi=34,r=1;OK\033\\"
						                      "\033[?62;4;22c";
						const ssize_t wf = ::write(master, fa.constData(), fa.size());
						(void)wf;
						AnsiBackend fe;
						Recorder fe_rec;
						fe.set_event_sink(&fe_rec);
						CellBuffer ef(20, 6);
						CellImage ei;
						ei.cell_rect = QRect(0, 0, 4, 2);
						QImage pic(8, 8, QImage::Format_ARGB32);
						pic.fill(QColor(0, 0, 255));
						const auto send = [&](const QImage &im) {
							ei.pixmap = QPixmap::fromImage(im);
							ei.key = quint64(ei.pixmap.cacheKey());
							ef.images = {ei};
							while (::read(master, drain, sizeof(drain)) > 0) { }
							fe.present(ef, QRegion());
							QByteArray got;
							ssize_t n;
							while ((n = ::read(master, drain, sizeof(drain))) > 0)
								got.append(drain, int(n));
							return got;
						};
						const QByteArray first = send(pic);
						QImage dot = pic;
						dot.setPixelColor(0, 0, QColor(255, 255, 0));
						const QByteArray second = send(dot);
						const QByteArray third = send(dot.copy());
						// Smaller than it is shown (8.822): a capped raster
						// widget's frame. This terminal never said its cell,
						// so the extent is the only thing that can enlarge it.
						ei.drawn = GridMetrics::cells(4, 2);
						QImage dot2 = dot;
						dot2.setPixelColor(1, 0, QColor(255, 0, 0));
						const QByteArray small_edit = send(dot2);
						ei.cell_rect = QRect(8, 0, 4, 2);
						dot2.setPixelColor(2, 0, QColor(255, 0, 0));
						const QByteArray small_first = send(dot2);
						// One of its two rows off the top: its lower half.
						ei.cell_rect = QRect(8, -1, 4, 2);
						const QByteArray small_crop = send(dot2);
						fflush(stdout);
						::dup2(keep_out, 1);
						CHECK(first.contains("a=T") && !first.contains("a=f"),
						      "a first picture is uploaded whole");
						CHECK(second.contains("a=f,r=1,X=1") && !second.contains("a=T")
						      && second.contains("a=p"),
						      "and the picture that replaces it at the same place goes"
						      " out as a frame edit, then placed");
						CHECK(!second.contains(",s=8,v=8"),
						      "and the edit is the rectangle that changed, not the"
						      " picture");
						CHECK(!third.contains("a=f") && !third.contains("a=T")
						      && third.contains("a=p"),
						      "and the same pixels under a new identity send only the"
						      " placement");
						CHECK(small_first.contains("a=T")
						      && small_first.contains(",s=8,v=8,c=4,r=2"),
						      "a picture smaller than it is drawn goes up at its own"
						      " size, for the terminal to stretch over its cells");
						CHECK(small_edit.contains("a=f,r=1,X=1")
						      && small_edit.contains(",x=1,y=0,s=1,v=1")
						      && small_edit.contains(",c=4,r=2")
						      && !small_edit.contains("a=T"),
						      "and is edited in its own pixels, by the one that"
						      " changed");
						CHECK(small_crop.contains("a=t,")
						      && small_crop.contains("a=p")
						      && small_crop.contains(",x=0,y=4,w=8,h=4,c=4,r=1")
						      && !small_crop.contains("a=T"),
						      "and one first seen partly off the screen is stored"
						      " without being shown, then placed as its crop in its"
						      " own pixels");
					}


					// AND THE HANDOVER, which upload-once cannot survive on
					// its own. kitty drops a transmitted image when the
					// alternate screen goes: measured with a placement
					// carrying q=0, which answers OK before ESC[?1049l
					// ESC[?1049h and ENOENT after, against a control with the
					// two switches removed that answers OK. So the first
					// frame back places an id the terminal no longer holds,
					// and wire_id_ -- right on every other frame -- makes
					// sure nothing ever transmits it again. One Ctrl+Z left
					// every kitty picture off the screen for the rest of the
					// run, as the title did before read_winch() restored it.
					//
					// A FRESH BACKEND, because the first frame has to be a
					// first upload. The first draft of this reused `kt`,
					// which had already transmitted two frames above, so its
					// opening frame correctly carried no transmission and the
					// check was measuring nothing of what it names.
					//
					// a=T is the transmission in both encoders -- the tile
					// and the virtual placement -- and a placement re-using
					// an upload carries no payload at all, so the presence of
					// that key is exactly the question.
					fflush(stdout);
					::dup2(slave, 1);
					AnsiBackend kh;
					Recorder kh_rec;
					kh.set_event_sink(&kh_rec);
					const auto kh_sent = [&] {
						f.images[0].cell_rect = QRect(0, 0, 4, 2);
						while (::read(master, drain, sizeof(drain)) > 0) { }
						kh.present(f, QRegion());
						QByteArray got;
						ssize_t n;
						while ((n = ::read(master, drain, sizeof(drain))) > 0)
							got.append(drain, int(n));
						return got.contains("a=T");
					};
					const bool first_up = kh_sent();
					const bool second_up = kh_sent();
					// The shell-out route: suspend() and resume() by name,
					// which is what backend.h says they are for.
					kh.suspend();
					kh.resume();
					const bool after_shell = kh_sent();
					// And the OTHER route, which is a second check for the
					// reason the title's is: Ctrl+Z never calls resume(), and
					// s_handovers moves only in the SIGCONT handler -- so a
					// fix living in one place covers one route and nothing
					// says which. Driving the handover through
					// suspend()/resume() is what caught that here, having
					// been written to confirm the opposite.
					::raise(SIGCONT);
					for (int i = 0; i < 50; ++i) QCoreApplication::processEvents();
					const bool after_stop = kh_sent();
					fflush(stdout);
					::dup2(keep_out, 1);
					printf("info: a kitty picture transmitted %d, %d on the"
					       " frame after, %d after a shell-out and %d after a"
					       " SIGCONT\n", int(first_up), int(second_up),
					       int(after_shell), int(after_stop));
					CHECK(first_up && !second_up && after_shell,
					      "a picture is transmitted once, not again while the "
					      "terminal still holds it, and again after a "
					      "shell-out it did not survive");
					CHECK(after_stop,
					      "and again after a SIGCONT, which is the route a "
					      "Ctrl+Z actually takes and reaches other code");

					// DEC 2026, and the pair that matters: the bracket must
					// open AND close, and the claim in capabilities() must
					// match what actually goes out. A field saying
					// "synchronised" over bare frames is exactly the defect
					// shape this negotiation exists to stop, and it would be
					// invisible from inside this process.
					fflush(stdout);
					::dup2(slave, 1);
					{
						const ssize_t w3 = ::write(master, answer.constData(),
						                           answer.size());
						(void)w3;
					}
					AnsiBackend sy;
					Recorder sy_rec;
					sy.set_event_sink(&sy_rec);
					const bool claims = sy.capabilities().synchronised_output;
					while (::read(master, drain, sizeof(drain)) > 0) { }
					CellBuffer sf(20, 4);
					sy.present(sf, QRegion());
					QByteArray syout;
					{
						ssize_t n;
						while ((n = ::read(master, drain, sizeof(drain))) > 0)
							syout.append(drain, int(n));
					}
					fflush(stdout);
					::dup2(keep_out, 1);
					// The pty answered 2026;1 in `answer`, so this terminal
					// has it. Both halves, and the claim, or none.
					CHECK(claims, "a terminal that confirms 2026 is reported as synchronised");
					CHECK(syout.contains("\033[?2026h") && syout.contains("\033[?2026l"),
					      "and its frames are bracketed at both ends");
					CHECK(syout.indexOf("\033[?2026h") < syout.indexOf("\033[?2026l"),
					      "in that order, which is the only order that syncs anything");

					// The other half, and the one that discriminates: a
					// terminal answering 0 must get BARE frames and must not
					// be reported as synchronised. Without this, bracketing
					// unconditionally would pass every check above.
					fflush(stdout);
					::dup2(slave, 1);
					{
						QByteArray no = answer;
						no.replace("\033[?2026;1$y", "\033[?2026;0$y");
						const ssize_t w4 = ::write(master, no.constData(), no.size());
						(void)w4;
					}
					AnsiBackend nosy;
					Recorder nosy_rec;
					nosy.set_event_sink(&nosy_rec);
					const bool nosy_claims = nosy.capabilities().synchronised_output;
					while (::read(master, drain, sizeof(drain)) > 0) { }
					nosy.present(sf, QRegion());
					QByteArray nosyout;
					{
						ssize_t n;
						while ((n = ::read(master, drain, sizeof(drain))) > 0)
							nosyout.append(drain, int(n));
					}
					fflush(stdout);
					::dup2(keep_out, 1);
					CHECK(!nosy_claims, "a terminal answering 0 is not reported as synchronised");
					// Paired with the frame itself arriving, because two
					// absences over an empty stream are two sentences: a
					// present() that wrote nothing would satisfy both.
					CHECK(!nosyout.contains("\033[?2026")
					      && nosyout.startsWith("\033[H"),
					      "and gets no bracket at all, rather than a claim over bare frames");

					// A frame writes only what differs from the last one it
					// wrote, even when handed an empty region, which means
					// "everything". The compositor marks every cell under a
					// changed picture as damage, and on kitty those are the
					// same blanks each time: BeerSSH measured 31 rows of
					// spaces per frame of example/raster.
					{
						CellBuffer d1(20, 4);
						for (int x = 0; x < 20; ++x) d1.at(x, 1).ch = QStringLiteral("a");
						CellBuffer d2 = d1;
						d2.at(7, 2).ch = QStringLiteral("Z");
						fflush(stdout);
						::dup2(slave, 1);
						nosy.present(d1, QRegion());
						while (::read(master, drain, sizeof(drain)) > 0) { }
						nosy.present(d2, QRegion());
						QByteArray dout;
						ssize_t n;
						while ((n = ::read(master, drain, sizeof(drain))) > 0)
							dout.append(drain, int(n));
						fflush(stdout);
						::dup2(keep_out, 1);
						// The address, then the glyph after whatever SGR
						// the backend opens a frame with.
						const int at = dout.indexOf("\033[3;8H");
						CHECK(at >= 0 && dout.indexOf('Z', at) > at
						      && !dout.contains("aaaa")
						      && !dout.contains("\033[H"),
						      "a frame writes the one cell that changed, not the screen");
						fflush(stdout);
						::dup2(slave, 1);
						nosy.present(d2, QRegion(0, 1, 20, 3));
						QByteArray same;
						while ((n = ::read(master, drain, sizeof(drain))) > 0)
							same.append(drain, int(n));
						fflush(stdout);
						::dup2(keep_out, 1);
						CHECK(!same.contains("aaaa") && !same.contains("Z"),
						      "and damage over cells that did not change writes none of them");
						// The blanks at a row's end go out as one EL (8.815).
						CellBuffer d3(20, 4);
						d3.at(0, 0).ch = QStringLiteral("a");
						d3.at(1, 0).ch = QStringLiteral("b");
						Cell red;
						red.bg = Color::rgb(qRgb(200, 0, 0));
						d3.fill(QRect(16, 1, 4, 1), red);
						for (int x = 0; x < 12; ++x)
							d3.at(x, 2).ch = QStringLiteral("-");
						nosy.forget_screen();
						fflush(stdout);
						::dup2(slave, 1);
						nosy.present(d3, QRegion());
						QByteArray eout;
						while ((n = ::read(master, drain, sizeof(drain))) > 0)
							eout.append(drain, int(n));
						fflush(stdout);
						::dup2(keep_out, 1);
						CHECK(eout.contains("ab\033[K") && !eout.contains("ab    "),
						      "a row's trailing blanks go out as one erase to the end of"
						      " the line");
						CHECK(eout.count("\033[K") == 3,
						      "and a row ending in coloured blanks writes them, since an"
						      " erase paints the terminal's own background");
						const CellBuffer back = parse_frame(eout, 20, 4);
						CHECK(back.at(5, 0).ch == QStringLiteral(" ")
						      && back.at(1, 0).ch == QStringLiteral("b"),
						      "and the screen the bytes make is the frame");
						CHECK(eout.contains("------------") && !eout.contains("-\033[11b"),
						      "and no REP goes to a terminal that did not answer rep");

						// REP where the terminal answered rep (8.815).
						fflush(stdout);
						::dup2(slave, 1);
						{
							QByteArray yes = answer;
							yes.replace("\033[?2026;1$y", "\033[?2026;0$y");
							yes.prepend("\033P1+r726570=1b\033\\");
							const ssize_t w5 = ::write(master, yes.constData(),
							                           yes.size());
							(void)w5;
						}
						AnsiBackend rp;
						Recorder rp_rec;
						rp.set_event_sink(&rp_rec);
						while (::read(master, drain, sizeof(drain)) > 0) { }
						CellBuffer r4(20, 4);
						for (int x = 0; x < 12; ++x)
							r4.at(x, 0).ch = QStringLiteral("-");
						for (int x = 0; x < 3; ++x)
							r4.at(x, 1).ch = QStringLiteral("=");
						for (int x = 0; x < 6; ++x)
							r4.at(x, 2).ch = QString::fromUtf8("e\xcc\x81");
						for (int x = 0; x < 8; ++x)
							r4.at(x + 4, 3).ch = QString::fromUtf8("\xe2\x94\x80");
						r4.at(12, 3).ch = QStringLiteral("x");
						rp.present(r4, QRegion());
						QByteArray rout;
						while ((n = ::read(master, drain, sizeof(drain))) > 0)
							rout.append(drain, int(n));
						fflush(stdout);
						::dup2(keep_out, 1);
						CHECK(rout.contains("-\033[11b"),
						      "a run of one character goes out as REP where the"
						      " terminal answered rep");
						CHECK(rout.contains(QByteArray("\xe2\x94\x80\033[7bx")),
						      "and a run of box drawing too, the next cell after it");
						CHECK(rout.contains("===") && !rout.contains("=\033[2b"),
						      "but not a run REP would not shorten");
						CHECK(rout.contains(QByteArray("e\xcc\x81" "e\xcc\x81")) && !rout.contains("\xcc\x81\033[5b"),
						      "nor a cluster, whose last character is its combining mark");
						const CellBuffer rb = parse_frame(rout, 20, 4);
						CHECK(rb.at(11, 0).ch == QStringLiteral("-")
						      && rb.at(12, 0).ch == QStringLiteral(" ")
						      && rb.at(11, 3).ch == QString::fromUtf8("\xe2\x94\x80")
						      && rb.at(12, 3).ch == QStringLiteral("x"),
						      "and the screen the bytes make is the frame");

						// A picture whose pixels are not a whole number of the
						// terminal's cells is stretched over the cells it was
						// laid out in, c= and r=; one that is goes out as it
						// was (8.819). The terminal's cell here is 10x19. One cell each:
						// nothing reads the pty while present() writes, so a picture
						// past its buffer would block the write and the suite.
						QSize grid_cell(GridMetrics::cw(), GridMetrics::ch());
						CellBuffer p4(20, 8);
						CellImage odd;
						QImage odd_px(grid_cell.width(),
						              grid_cell.height() - 5,
						              QImage::Format_RGBA8888);
						odd_px.fill(qRgba(200, 30, 30, 255));
						odd.pixmap = QPixmap::fromImage(odd_px);
						odd.key = 0x5ca1ab1e;
						odd.cell_rect = QRect(1, 1, 1, 1);
						CellImage even = odd;
						QImage even_px(grid_cell.width(),
						               grid_cell.height(),
						               QImage::Format_RGBA8888);
						even_px.fill(qRgba(30, 30, 200, 255));
						even.pixmap = QPixmap::fromImage(even_px);
						even.key = 0x5ca1ab1f;
						even.cell_rect = QRect(10, 1, 1, 1);
						p4.images = {odd, even};
						fflush(stdout);
						::dup2(slave, 1);
						rp.present(p4, QRegion());
						QByteArray pout;
						while ((n = ::read(master, drain, sizeof(drain))) > 0)
							pout.append(drain, int(n));
						fflush(stdout);
						::dup2(keep_out, 1);
						// Where the cell IS known: half the pixels it is shown in.
						CellImage half = even;
						half.pixmap = QPixmap::fromImage(
						    even_px.scaled(grid_cell / 2));
						half.drawn = grid_cell;
						half.key = 0x5ca1ab20;
						CellBuffer h4(20, 8);
						h4.images = {half};
						fflush(stdout);
						::dup2(slave, 1);
						rp.present(h4, QRegion());
						QByteArray hout;
						while ((n = ::read(master, drain, sizeof(drain))) > 0)
							hout.append(drain, int(n));
						fflush(stdout);
						::dup2(keep_out, 1);
						CHECK(hout.contains(
						          ",s=" + QByteArray::number(half.pixmap.width())
						          + ",v=" + QByteArray::number(half.pixmap.height())
						          + ",c=1,r=1"),
						      "and one smaller than it is shown is not enlarged"
						      " first where the terminal's cell is known either");
						CHECK(pout.count(",c=1,r=1") == 1,
						      "a picture whose pixels are not whole cells of the"
						      " terminal is stretched over the cells it was laid"
						      " out in, and one whose pixels are is sent as it was");

						// And on sixel, which has no extent: the picture itself
						// is scaled to its cells, 10x19 here.
						const QByteArray had_gfx = qgetenv("QTTY_GRAPHICS");
						qputenv("QTTY_GRAPHICS", "sixel");
						fflush(stdout);
						::dup2(slave, 1);
						{
							QByteArray yes = answer;
							yes.replace("\033[?2026;1$y", "\033[?2026;0$y");
							const ssize_t w6 = ::write(master, yes.constData(),
							                           yes.size());
							(void)w6;
						}
						AnsiBackend sx;
						Recorder sx_rec;
						sx.set_event_sink(&sx_rec);
						while (::read(master, drain, sizeof(drain)) > 0) { }
						CellBuffer s4(20, 8);
						s4.images = {odd};
						sx.present(s4, QRegion());
						QByteArray sout;
						while ((n = ::read(master, drain, sizeof(drain))) > 0)
							sout.append(drain, int(n));
						fflush(stdout);
						::dup2(keep_out, 1);
						if (had_gfx.isEmpty()) qunsetenv("QTTY_GRAPHICS");
						else qputenv("QTTY_GRAPHICS", had_gfx);
						CHECK(sx.capabilities().graphics == Capabilities::Sixel
						      && sout.contains("\"1;1;10;19"),
						      "and a sixel picture that is not whole cells is scaled"
						      " to the cells it was laid out in");
					}

					// The wide-cluster model reaching the WIRE. suite_cells
					// asserts 48 things about clusters and widths -- the
					// parse half is the most thoroughly tested code in this
					// tree -- and nothing asserted what present() does with
					// one. Its whole handling is a single line,
					// `if (c.width == 0) continue;`, and a passing parser is
					// exactly what stopped anyone looking at it.
					//
					// Found with the search key the beerssh session drew out
					// of this: find the well-tested parser, then ask what
					// consumes it and whether anything asserts the
					// consumption.
					fflush(stdout);
					::dup2(slave, 1);
					{
						// COLOURED, and that is the whole test. The first
						// version used default colours and could not fail:
						// a continuation cell's `ch` is EMPTY, so emitting it
						// appends no bytes, and with equal colours it emits no
						// SGR either -- the skip was a no-op and the sabotage
						// that removed it stayed green.
						//
						// What the skip actually protects is the colour run.
						// The continuation carries DEFAULT colours, so without
						// it a coloured wide glyph is followed by an SGR reset
						// and then the next cell's colour again, breaking the
						// run in the middle of a character.
						CellBuffer wide(6, 1);
						wide.put_cluster(0, 0, QStringLiteral("\u6f22"));  // wide
						wide.put_cluster(2, 0, QStringLiteral("x"));
						wide.at(0, 0).fg = Color::rgb(qRgb(200, 40, 40));
						wide.at(2, 0).fg = Color::rgb(qRgb(200, 40, 40));
						while (::read(master, drain, sizeof(drain)) > 0) { }
						live.present(wide, QRegion());
						QByteArray wout;
						ssize_t n;
						while ((n = ::read(master, drain, sizeof(drain))) > 0)
							wout.append(drain, int(n));
						const QByteArray glyph = QStringLiteral("\u6f22").toUtf8();
						fflush(stdout);
						::dup2(keep_out, 1);
						CHECK(wout.count(glyph) == 1,
						      "a wide cluster is written once, not once per cell");
						// The continuation must contribute NOTHING. If it
						// emitted its own blank the row would be a cell too
						// long and everything after it would shift, which is
						// the failure the skip exists to prevent.
						const int lead = wout.indexOf(glyph);
						CHECK(lead >= 0
						      && wout.mid(lead + glyph.size(), 1) == QByteArrayLiteral("x"),
						      "and the colour run is not broken across its continuation");
						fflush(stdout);
						::dup2(slave, 1);
					}

					// Placeholders end to end. This is the case the whole
					// tmux path exists for: a proven kitty terminal behind a
					// multiplexer, where a direct placement would land at the
					// outer terminal's cursor rather than where tmux draws.
					fflush(stdout);
					::dup2(slave, 1);
					const QByteArray had_tmux2 = qgetenv("TMUX");
					qputenv("TMUX", "/tmp/tmux-1000/default,1,0");
					qunsetenv("QTTY_GRAPHICS");
					// Re-armed: each backend runs its own startup query, and
					// the answer loaded at the top was consumed by the first
					// one. Without this it measures a silent terminal and
					// correctly concludes there is no kitty here.
					{
						const ssize_t w2 = ::write(master, answer.constData(),
						                           answer.size());
						(void)w2;
					}
					AnsiBackend ph;
					Recorder ph_rec;
					ph.set_event_sink(&ph_rec);
					const Capabilities pc = ph.capabilities();
					while (::read(master, drain, sizeof(drain)) > 0) { }
					f.images[0].cell_rect = QRect(0, 0, 2, 2);
					ph.present(f, QRegion());
					QByteArray pout;
					{
						ssize_t n;
						while ((n = ::read(master, drain, sizeof(drain))) > 0)
							pout.append(drain, int(n));
					}
					const char32_t place = 0x10EEEE;
					const QByteArray glyph = QString::fromUcs4(&place, 1).toUtf8();
					fflush(stdout);
					::dup2(keep_out, 1);
					CHECK(pc.unicode_placements,
					      "a kitty terminal inside tmux reports placeholder delivery");
					CHECK(pout.contains("\033Ptmux;"),
					      "the transmission is wrapped through tmux");
					CHECK(pout.contains(glyph),
					      "and the placement itself is printed as ordinary text");
					CHECK(!pout.contains("\033_Ga=p"),
					      "with no direct placement, which tmux would misplace");
					if (had_tmux2.isEmpty()) qunsetenv("TMUX");
					else qputenv("TMUX", had_tmux2);

					// What the upload-once cache does when the pictures
					// keep coming. kitty_delete_all() uses d=a, which drops
					// PLACEMENTS and leaves the image data -- so nothing ever
					// freed a picture, and a surface that animates uploads one
					// image per distinct frame into another process for the
					// life of the session.
					//
					// Unreachable until an hour ago: the frame loop compared
					// placements by COUNT, so a picture that changed under
					// unchanged cells was never presented, the upload path ran
					// once per surface, and the leak had nothing to leak.
					// Fixing the gate is what turned this on.
					fflush(stdout);
					::dup2(slave, 1);
					{
						const QByteArray had_gfx3 = qgetenv("QTTY_GRAPHICS");
						qputenv("QTTY_GRAPHICS", "kitty");
						{
							const ssize_t w3 = ::write(master, answer.constData(),
							                           answer.size());
							(void)w3;
						}
						AnsiBackend up;
						Recorder up_rec;
						up.set_event_sink(&up_rec);
						(void)up.capabilities();
						while (::read(master, drain, sizeof(drain)) > 0) { }

						CellBuffer uf(20, 6);
						CellImage uci;
						uci.cell_rect = QRect(0, 0, 2, 2);
						// Filled, like the one above: QImage(w, h, fmt)
						// leaves its pixels undefined, so an unfilled fixture
						// is a frame whose content changes with the heap.
						QImage upload_img(8, 8, QImage::Format_ARGB32);
						upload_img.fill(QColor(0, 0, 255));
						uci.pixmap = QPixmap::fromImage(upload_img);
						uf.images.append(uci);
						QByteArray uout;
						// Drained after every frame rather than at the end:
						// twenty frames of pixels and text will fill a pty
						// buffer, and a full one blocks the writer inside
						// present() with nobody reading.
						const auto show = [&](quint64 key) {
							uf.images[0].key = key;
							up.present(uf, QRegion());
							ssize_t n;
							while ((n = ::read(master, drain, sizeof(drain))) > 0)
								uout.append(drain, int(n));
						};

						for (quint64 k = 1; k <= 20; ++k) show(k);   // animating
						const int freed = uout.count("\033_Ga=d,d=I");
						const int sent = uout.count("a=T,f=32");

						// Then the case the cap exists for: four pictures
						// cycled, which is a spinner. Each is uploaded once
						// and none is ever freed, because freeing on every
						// unreferenced frame would re-encode a full image for
						// one it is about to want again.
						//
						// A SECOND backend, and the first draft's fault. Run
						// on the one above it started with sixteen live keys
						// from the animation, so the frees it counted were
						// those -- correct behaviour, arriving as a failure of
						// an assertion that had measured a shared cache.
						fflush(stdout);
						::dup2(slave, 1);
						{
							const ssize_t w4 = ::write(master, answer.constData(),
							                           answer.size());
							(void)w4;
						}
						AnsiBackend sp;
						Recorder sp_rec;
						sp.set_event_sink(&sp_rec);
						(void)sp.capabilities();
						while (::read(master, drain, sizeof(drain)) > 0) { }
						uout.clear();
						const auto spin = [&](quint64 key) {
							uf.images[0].key = key;
							sp.present(uf, QRegion());
							ssize_t n;
							while ((n = ::read(master, drain, sizeof(drain))) > 0)
								uout.append(drain, int(n));
						};
						for (int cycle = 0; cycle < 5; ++cycle)
							for (quint64 k = 101; k <= 104; ++k) spin(k);
						const int spin_sent = uout.count("a=T,f=32");
						const int spin_freed = uout.count("\033_Ga=d,d=I");

						fflush(stdout);
						::dup2(keep_out, 1);
						CHECK(sent == 20, "each distinct picture is uploaded once");
						// Exactly four: the cap is 16, so the seventeenth
						// upload is the first that can evict anything, and
						// frames 17 to 20 evict one apiece.
						CHECK(freed == 4,
						      "and the terminal is told to free the ones nothing shows");
						CHECK(spin_sent == 4,
						      "a cycle of pictures within the cap uploads each once");
						CHECK(spin_freed == 0, "and frees none of them");
						fflush(stdout);
						::dup2(slave, 1);
						if (had_gfx3.isEmpty()) qunsetenv("QTTY_GRAPHICS");
						else qputenv("QTTY_GRAPHICS", had_gfx3);
					}

					// The four methods that WRITE and had no wire test at
					// all: present_pixels, present_overlay, clear_overlay and
					// set_cursor were every uncovered line left in this file
					// once the keys were done. Each is a public entry point
					// whose whole job is to emit, and each was reached only by
					// callers no test drove -- the seam finding again, from
					// the emission end.
					fflush(stdout);
					::dup2(slave, 1);
					{
						const QByteArray had_gfx4 = qgetenv("QTTY_GRAPHICS");
						QByteArray eout;
						const auto pump = [&] {
							ssize_t n;
							while ((n = ::read(master, drain, sizeof(drain))) > 0)
								eout.append(drain, int(n));
						};
						const auto fresh = [&] {
							const ssize_t w5 = ::write(master, answer.constData(),
							                           answer.size());
							(void)w5;
						};
						const int icw = GridMetrics::cw(), ich = GridMetrics::ch();
						QImage art(icw * 2, ich * 2, QImage::Format_ARGB32);
						art.fill(QColor(10, 200, 30));

						// The cursor. Its POLICY -- which cell, and whether a
						// delegating widget gets one -- is asserted in the
						// widget suite; what it emits was asserted nowhere.
						// The exact sequence, because the interesting part is
						// the 1-based conversion: a check for "some CUP" would
						// pass with the row and column off by one, which is
						// the whole of what this function computes.
						fresh();
						{
							AnsiBackend cur;
							Recorder cur_rec;
							cur.set_event_sink(&cur_rec);
							(void)cur.capabilities();
							while (::read(master, drain, sizeof(drain)) > 0) { }
							eout.clear();
							cur.set_cursor(QPoint(3, 2), CursorShape::Bar);
							pump();
							const bool placed = eout.contains("\033[3;4H")
							                 && eout.contains("\033[?25h");
							eout.clear();
							cur.set_cursor(std::nullopt, CursorShape::Hidden);
							pump();
							const bool hidden = eout.contains("\033[?25l");
							fflush(stdout);
							::dup2(keep_out, 1);
							CHECK(placed,
							      "set_cursor puts the cursor at the cell, counting from one");
							CHECK(hidden, "and hides it when there is none");
							fflush(stdout);
							::dup2(slave, 1);
						}

						// present_pixels: one finished picture, which is what
						// the compositor hands over when an overlay forces a
						// software composite. Three tiers, and all three are
						// asserted together so that a switch answering the
						// same way whatever the mode fails rather than passes.
						QByteArray kout, sout2, iout;
						const auto pixels = [&](const char *mode, QByteArray &into) {
							qputenv("QTTY_GRAPHICS", mode);
							fresh();
							AnsiBackend px;
							Recorder px_rec;
							px.set_event_sink(&px_rec);
							(void)px.capabilities();
							while (::read(master, drain, sizeof(drain)) > 0) { }
							eout.clear();
							px.present_pixels(art, QRegion());
							pump();
							into = eout;
						};
						pixels("kitty", kout);
						pixels("sixel", sout2);
						pixels("iterm2", iout);

						// The overlay pair, on the tier that has one. The id
						// arithmetic is the assertion: overlays live in their
						// own id space above the placements, and a transmit
						// and a delete that disagreed about it would leave the
						// picture on screen for ever.
						qputenv("QTTY_GRAPHICS", "kitty-alpha");
						fresh();
						QByteArray ovon, ovoff;
						{
							AnsiBackend ov;
							Recorder ov_rec;
							ov.set_event_sink(&ov_rec);
							(void)ov.capabilities();
							while (::read(master, drain, sizeof(drain)) > 0) { }
							eout.clear();
							ov.present_overlay(7, art, QPoint(2, 1), 3);
							pump();
							ovon = eout;
							eout.clear();
							ov.clear_overlay(7);
							pump();
							ovoff = eout;
						}
						// The same overlay to a terminal whose cell is NOT
						// this build's font. Everything else in this block
						// answers CSI 16t with 10x19, which is exactly what
						// GridMetrics measures here -- so the fixture sits on
						// the one configuration where no scaling can happen,
						// and the path that scales was unreachable from it.
						//
						// present_pixels() converts what it sends into the
						// terminal's units and present_overlay() did not, one
						// function away in the same file. Measured on a screen
						// capture in kitty: in a single frame the base went out
						// at 36 px and the overlay over it at 40.
						//
						// The size is derived from the font rather than
						// written down, so the two cannot agree by accident on
						// a machine whose metrics differ from this one's.
						// A terminal cell DOUBLE the font's, so that a cell
						// count recovered by dividing converted pixels by the
						// font differs from the true one by a whole cell
						// rather than by a rounding. At icw + 3 the truncation
						// happened to give the right answer, which would have
						// been a check that could not fail.
						const auto answer_cell = [&](int w, int h) {
							const QByteArray reply =
							    "\033_Gi=31;OK\033\\"
							    "\033[?2026;1$y"
							    "\033P1+r524742=38\033\\"
							    "\033]11;rgb:1c1c/1c1c/1c1c\033\\"
							    "\033[6;" + QByteArray::number(h) + ";"
							    + QByteArray::number(w) + "t"
							    "\033[?62;4;22c";
							const ssize_t wn = ::write(master, reply.constData(),
							                          reply.size());
							(void)wn;
						};

						QByteArray ovscaled;
						const int tcw = icw + 3, tch = ich + 5;
						{
							const QByteArray reply =
							    "\033_Gi=31;OK\033\\"
							    "\033[?2026;1$y"
							    "\033P1+r524742=38\033\\"
							    "\033]11;rgb:1c1c/1c1c/1c1c\033\\"
							    "\033[6;" + QByteArray::number(tch) + ";"
							    + QByteArray::number(tcw) + "t"
							    "\033[?62;4;22c";
							const ssize_t w6 = ::write(master, reply.constData(),
							                           reply.size());
							(void)w6;
							AnsiBackend ov2;
							Recorder ov2_rec;
							ov2.set_event_sink(&ov2_rec);
							const bool moved = ov2.capabilities().cell_px
							                 == QSize(tcw, tch);
							(void)moved;
							while (::read(master, drain, sizeof(drain)) > 0) { }
							eout.clear();
							ov2.present_overlay(9, art, QPoint(2, 1), 3);
							pump();
							ovscaled = eout;
						}

						// The pixel path on iTerm2, whose size is stated in
						// CELLS. It derived them from the converted image and
						// this build's cell, which is a different question:
						// two cells came back as four.
						QByteArray iscaled;
						{
							qputenv("QTTY_GRAPHICS", "iterm2");
							answer_cell(icw * 2, ich * 2);
							AnsiBackend ip;
							Recorder ip_rec;
							ip.set_event_sink(&ip_rec);
							(void)ip.capabilities();
							while (::read(master, drain, sizeof(drain)) > 0) { }
							eout.clear();
							ip.present_pixels(art, QRegion());
							pump();
							iscaled = eout;
						}

						// And a PLACEMENT on kitty, which goes out through
						// present() rather than present_pixels() -- a third
						// function that transmits an image, and the third
						// found sending at the font's size. Measured on a
						// screen capture before the fix: 40 px wide where the
						// terminal's four cells are 36.
						//
						// One cell and a six-column frame, deliberately. The
						// pty holds a few kilobytes and nothing drains it
						// until pump() runs, so a full-sized upload plus a
						// frame of text fills it and the write blocks for
						// ever -- which is a hung suite rather than a failing
						// one, and took a bisect to find.
						QByteArray kplaced;
						{
							qputenv("QTTY_GRAPHICS", "kitty");
							answer_cell(icw * 2, ich * 2);
							AnsiBackend kp;
							Recorder kp_rec;
							kp.set_event_sink(&kp_rec);
							(void)kp.capabilities();
							while (::read(master, drain, sizeof(drain)) > 0) { }
							CellBuffer kframe(6, 3);
							CellImage kplace;
							QPixmap kpm =
							    QPixmap::fromImage(art.copy(0, 0, icw, ich));
							kplace.key = quint64(kpm.cacheKey());
							kplace.cell_rect = QRect(1, 1, 1, 1);
							kplace.pixmap = kpm;
							kframe.images.append(kplace);
							eout.clear();
							kp.present(kframe, QRegion());
							pump();
							kplaced = eout;
						}

						// The same placement on sixel, which crops the image
						// itself rather than selecting from a stored one. Its
						// raster attributes carry the size, so the conversion
						// is readable straight out of the header.
						QByteArray splaced, sready;
						{
							qputenv("QTTY_GRAPHICS", "sixel");
							answer_cell(icw * 2, ich * 2);
							AnsiBackend sp;
							Recorder sp_rec;
							sp.set_event_sink(&sp_rec);
							(void)sp.capabilities();
							while (::read(master, drain, sizeof(drain)) > 0) { }
							CellBuffer sframe(6, 3);
							CellImage splace;
							QPixmap spm =
							    QPixmap::fromImage(art.copy(0, 0, icw, ich));
							splace.key = quint64(spm.cacheKey());
							splace.cell_rect = QRect(1, 1, 1, 1);
							splace.pixmap = spm;
							sframe.images.append(splace);
							eout.clear();
							sp.present(sframe, QRegion());
							pump();
							splaced = eout;
							// The same cell again, from a picture the
							// application made at the TERMINAL's size and
							// drew into the cell: it stands for as many
							// grid pixels as the first and is already in
							// the terminal's, so it goes out as it came.
							CellBuffer tframe(6, 3);
							QPixmap tpm = QPixmap::fromImage(
							    art.copy(0, 0, icw, ich).scaled(icw * 2, ich * 2));
							splace.key = quint64(tpm.cacheKey());
							splace.pixmap = tpm;
							splace.drawn = QSize(icw, ich);
							tframe.images.append(splace);
							eout.clear();
							sp.present(tframe, QRegion());
							pump();
							sready = eout;
						}
						// And on kitty, whose cell is smaller than the grid's
						// here: a sixel is fitted to its cells afterwards,
						// which hides a wrong size, and a kitty picture is
						// never enlarged, which hides it on a larger cell.
						QByteArray kready;
						{
							qputenv("QTTY_GRAPHICS", "kitty");
							answer_cell(icw / 2, ich / 2);
							AnsiBackend kp;
							Recorder kp_rec;
							kp.set_event_sink(&kp_rec);
							(void)kp.capabilities();
							while (::read(master, drain, sizeof(drain)) > 0) { }
							CellBuffer kframe(6, 3);
							CellImage at;
							QPixmap kpm = QPixmap::fromImage(
							    art.copy(0, 0, icw, ich).scaled(icw / 2, ich / 2));
							at.key = quint64(kpm.cacheKey());
							at.cell_rect = QRect(1, 1, 1, 1);
							at.pixmap = kpm;
							at.drawn = QSize(icw, ich);
							kframe.images.append(at);
							eout.clear();
							kp.present(kframe, QRegion());
							pump();
							kready = eout;
						}

						// A CURVE'S DOTS ON THE LINUX CONSOLE, whose fonts
						// have no braille: a mark at the height most of them
						// are. Every other terminal is sent them as they are.
						QByteArray console, emulator;
						for (const bool linux_console : { true, false }) {
							const QByteArray had_term = qgetenv("TERM");
							qputenv("QTTY_GRAPHICS", "halfblocks");
							qputenv("TERM", linux_console ? "linux" : "xterm");
							answer_cell(icw, ich);
							AnsiBackend dotted;
							Recorder dotted_rec;
							dotted.set_event_sink(&dotted_rec);
							(void)dotted.capabilities();
							while (::read(master, drain, sizeof(drain)) > 0) { }
							CellBuffer curve(3, 1);
							curve.at(0, 0).ch = QString(QChar(0x2809));
							curve.at(1, 0).ch = QString(QChar(0x28C0));
							curve.at(2, 0).ch = QString(QChar(0x28FF));
							eout.clear();
							dotted.present(curve, QRegion());
							pump();
							(linux_console ? console : emulator) = eout;
							if (had_term.isEmpty()) qunsetenv("TERM");
							else qputenv("TERM", had_term);
						}

						// design.md section 5.7's z, at the tier that has a
						// wire field for it. kitty stacks placements itself,
						// so this tier does not composite -- it states the
						// depth and the terminal obeys, which makes the
						// question "do the bytes carry it" rather than "which
						// pixels won".
						//
						// TWO placements at DIFFERENT non-zero depths, and
						// that is the discriminating part. One placement at
						// z=7 is satisfied by any code that emits a constant,
						// by a z leaking from the overlay path -- which has
						// always had one -- or by the value being read from
						// the wrong placement; with 7 and 3 both required,
						// each placement's own field is the only thing that
						// produces both.
						//
						// Distinct pixmaps, because the key is the cacheKey
						// and two placements sharing one are one upload: the
						// second would be a re-place, and the two commands
						// this exercises -- a=T on first sight and a=p after
						// -- would then not both be covered. Each is small
						// and the frame is drained immediately after, for the
						// reason the block above records: the pty buffer is
						// finite and a blocked write inside present() is a
						// hung suite rather than a failing one.
						QByteArray zplaced;
						{
							qputenv("QTTY_GRAPHICS", "kitty");
							answer_cell(icw * 2, ich * 2);
							AnsiBackend kz;
							Recorder kz_rec;
							kz.set_event_sink(&kz_rec);
							(void)kz.capabilities();
							while (::read(master, drain, sizeof(drain)) > 0) { }
							CellBuffer zframe(6, 3);
							// 2x2 PIXELS, which is nothing like a cell and is
							// deliberate. z rides in the control data and not
							// in the payload, so the picture only has to
							// exist -- and the payload is what nearly hung
							// this suite. for_terminal() scales an image by
							// the ratio of the terminal's cell to the font's,
							// and answer_cell() above makes that ratio two,
							// so a cell-sized image is four times the pixels
							// and about four kilobytes of base64. Two of them
							// in one present() is eight, written into a pty
							// nobody is reading until pump() runs, and a pty
							// buffer is smaller than that: the write blocks
							// inside present() for ever, which is a HUNG
							// suite rather than a failing one. Measured --
							// this block was cell-sized first, passed once,
							// and timed out on the next run of the same code.
							QImage deep_img(2, 2, QImage::Format_ARGB32);
							deep_img.fill(QColor(10, 200, 10));
							QImage shallow_img(2, 2, QImage::Format_ARGB32);
							shallow_img.fill(QColor(200, 10, 200));
							CellImage deep, shallow;
							deep.pixmap = QPixmap::fromImage(deep_img);
							deep.key = quint64(deep.pixmap.cacheKey());
							deep.cell_rect = QRect(0, 0, 1, 1);
							deep.z = 7;
							shallow.pixmap = QPixmap::fromImage(shallow_img);
							shallow.key = quint64(shallow.pixmap.cacheKey());
							shallow.cell_rect = QRect(2, 1, 1, 1);
							shallow.z = 3;
							zframe.images.append(deep);
							zframe.images.append(shallow);
							eout.clear();
							kz.present(zframe, QRegion());
							pump();
							// A SECOND frame, identical, so the re-place
							// command is exercised as well as the upload.
							// The first sighting of an image goes out as
							// a=T, which is transmit AND display and is the
							// only command emitted for an unclipped
							// placement -- so a z passed to kitty_place()
							// alone would be missing from exactly the frame
							// that first shows a picture, and present on
							// every frame after it. A check reading one
							// frame cannot tell those apart.
							kz.present(zframe, QRegion());
							pump();
							zplaced = eout;
						}

						// The probe window is overridable now, and the check
						// is a LOWER bound on purpose. An upper bound is a
						// wall-clock assertion on a machine other people are
						// building on, which this suite declines elsewhere for
						// good reason; a lower bound cannot fail from load,
						// because load only makes it longer.
						//
						// Nothing is written to the pty here, so the probe
						// waits its whole window. With the variable ignored --
						// which it was until this commit, while the tool told
						// people to raise it -- the wait is the built-in 100 ms
						// and the elapsed time lands far below the bound.
						// And inside a multiplexer it asks TWICE when the
						// first attempt is met with silence, which is the
						// whole of why the placeholder mode was unreachable:
						// measured in kitty, three probes in one process
						// inside tmux answer 0, 1, 1. Timed rather than
						// observed, for want of a way to make the pty answer
						// the second query and not the first, and a lower
						// bound again -- two 300 ms windows cannot come back
						// under 500 unless only one of them happened.
						// And the retry must not throw away what the first
						// attempt learned. A cell-size reply with NO device
						// attributes after it leaves answered false, so the
						// retry fires -- and finds nothing, the pty being
						// empty. Assigning its result unconditionally would
						// discard the cell size that did arrive. A terminal
						// answering CSI 16t promptly and DA1 slowly is
						// exactly this shape.
						QSize kept;
						{
							const QByteArray had_term = qgetenv("TERM");
							qputenv("TERM", "tmux-256color");
							qputenv("QTTY_PROBE_MS", "120");
							const QByteArray partial =
							    "\033[6;" + QByteArray::number(ich + 5) + ";"
							    + QByteArray::number(icw + 3) + "t";
							const ssize_t wp = ::write(master, partial.constData(),
							                          partial.size());
							(void)wp;
							AnsiBackend keep;
							Recorder keep_rec;
							keep.set_event_sink(&keep_rec);
							kept = keep.capabilities().cell_px;
							qunsetenv("QTTY_PROBE_MS");
							if (had_term.isEmpty()) qunsetenv("TERM");
							else qputenv("TERM", had_term);
							while (::read(master, drain, sizeof(drain)) > 0) { }
						}

						qint64 twice_ms = 0;
						{
							const QByteArray had_term = qgetenv("TERM");
							qputenv("TERM", "tmux-256color");
							qputenv("QTTY_PROBE_MS", "300");
							QElapsedTimer t;
							t.start();
							AnsiBackend mux;
							Recorder mux_rec;
							mux.set_event_sink(&mux_rec);
							(void)mux.capabilities();
							twice_ms = t.elapsed();
							qunsetenv("QTTY_PROBE_MS");
							if (had_term.isEmpty()) qunsetenv("TERM");
							else qputenv("TERM", had_term);
							while (::read(master, drain, sizeof(drain)) > 0) { }
						}

						qint64 waited = 0;
						{
							qputenv("QTTY_PROBE_MS", "600");
							QElapsedTimer t;
							t.start();
							AnsiBackend slow;
							Recorder slow_rec;
							slow.set_event_sink(&slow_rec);
							(void)slow.capabilities();
							waited = t.elapsed();
							qunsetenv("QTTY_PROBE_MS");
							while (::read(master, drain, sizeof(drain)) > 0) { }
						}

						const QByteArray ovid =
						    "i=" + QByteArray::number(0xFFFFE00u + 7u);

						fflush(stdout);
						::dup2(keep_out, 1);
						CHECK(kout.contains("\033_Ga=T") && kout.contains("a=d,d=a"),
						      "present_pixels on kitty replaces the picture");
						CHECK(sout2.contains("\033P0;1;0q"),
						      "and on sixel it is a sixel");
						CHECK(iout.contains("\033]1337;File=inline=1"),
						      "and on iTerm2 it is an inline file");
						CHECK(!sout2.contains("\033_Ga=T")
						      && !iout.contains("\033_Ga=T"),
						      "each tier emits only its own, rather than one answer for all");
						CHECK(ovon.contains("\033_Ga=T") && ovon.contains(ovid),
						      "present_overlay transmits in the overlay id space");
						CHECK(ovoff.contains("a=d,d=i") && ovoff.contains(ovid),
						      "and clear_overlay deletes the same id");
						// The RELATIONSHIP, not either number: two cells go
						// out as two of the TERMINAL's, whatever this build's
						// font measures. Without the conversion it is two of
						// the font's, which on this machine is 20x38 against
						// a wanted 26x48.
						CHECK(ovscaled.contains("s=" + QByteArray::number(2 * tcw))
						      && ovscaled.contains("v=" + QByteArray::number(2 * tch)),
						      "present_overlay sends in the terminal's cell, not"
						      " the font's");
						CHECK(iscaled.contains("width=2") && iscaled.contains("height=2"),
						      "and iTerm2 is told the size in cells rather than"
						      " in converted pixels over the font");
						CHECK(kplaced.contains("s=" + QByteArray::number(icw * 2))
						      && kplaced.contains("v=" + QByteArray::number(ich * 2)),
						      "and a placement through present() converts as the"
						      " pixel path does");
						CHECK(splaced.contains("\"1;1;" + QByteArray::number(icw * 2)
						      + ";" + QByteArray::number(ich * 2)),
						      "and a sixel placement says the converted size in"
						      " its raster attributes");
						CHECK(sready.contains("\"1;1;" + QByteArray::number(icw * 2)
						      + ";" + QByteArray::number(ich * 2)),
						      "while one already at the terminal's resolution is"
						      " not scaled a second time");
						printf("info: a picture for a %dx%d cell went out as %s\n",
						       icw / 2, ich / 2,
						       kready.mid(kready.indexOf("\033_G") + 1, 60)
						           .toPercentEncoding(" ,=_").constData());
						CHECK(kready.contains("s=" + QByteArray::number(icw / 2) + ",v="
						                      + QByteArray::number(ich / 2) + ";"),
						      "nor on kitty, where the terminal's cell is the"
						      " smaller");
						CHECK(console.contains("'.:")
						      && !console.contains("\xe2\xa0\x89")
						      && emulator.contains("\xe2\xa0\x89\xe2\xa3\x80"
						                           "\xe2\xa3\xbf"),
						      "a curve's dots reach a terminal as they are, and"
						      " the Linux console as marks it has");
						CHECK(zplaced.contains(",z=7") && zplaced.contains(",z=3"),
						      "each kitty placement states its own z on the wire");
						// Counted, not merely found. graphics.cpp emits `,z=`
						// only for a non-zero z, so an unstacked placement is
						// the same ~30 bytes it always was -- and the
						// transmit-and-display command and the re-place that
						// follows it must BOTH carry the depth, which is two
						// occurrences of each value across the two frames.
						// `contains` alone is satisfied by one of the two,
						// which is the half-wired case this exists to catch.
						CHECK(zplaced.count(",z=7") == 2 && zplaced.count(",z=3") == 2,
						      "on the upload that displays it and on the re-place");
						// The companion, and the reason the emission stays
						// conditional: the placement captured above carries
						// no z, so it says nothing about depth at all rather
						// than saying zero. Without this a `,z=0` on every
						// placement in every frame would pass everything
						// above it.
						CHECK(!kplaced.contains(",z="),
						      "while a placement at the default depth says"
						      " nothing about z");
						printf("info: a 600 ms probe window waited %lld ms\n",
						       static_cast<long long>(waited));
						CHECK(waited >= 400,
						      "the backend honours QTTY_PROBE_MS, which only the"
						      " tool used to read");
						printf("info: silence inside tmux took %lld ms over two"
						       " 300 ms windows\n",
						       static_cast<long long>(twice_ms));
						CHECK(twice_ms >= 500,
						      "and asks a second time inside a multiplexer, where"
						      " the first attempt is met with silence");
						CHECK(kept == QSize(icw + 3, ich + 5),
						      "and the second attempt does not discard what the"
						      " first one learned");

						fflush(stdout);
						::dup2(slave, 1);
						if (had_gfx4.isEmpty()) qunsetenv("QTTY_GRAPHICS");
						else qputenv("QTTY_GRAPHICS", had_gfx4);
					}

					// The terminal's own low sixteen, adopted only when it
					// answered for ALL of them. Half a user's scheme and half
					// xterm's is a palette no terminal has, and matching
					// against it would be worse than matching against either
					// -- so the refusal is the half worth asserting, and the
					// half a test written to the feature's name would skip.
					fflush(stdout);
					::dup2(slave, 1);
					{
						const QVector<QRgb> had_pal = terminal_palette();
						const auto osc4 = [](int n, int v) {
							return QByteArray("\033]4;") + QByteArray::number(n)
							     + ";rgb:" + QByteArray::number(v, 16).rightJustified(2, '0')
							     + '/' + QByteArray::number(v, 16).rightJustified(2, '0')
							     + '/' + QByteArray::number(v, 16).rightJustified(2, '0')
							     + "\033\\";
						};
						// Fifteen of sixteen: one short is the whole test.
						set_terminal_palette({});
						QByteArray partial;
						for (int i = 0; i < 15; ++i) partial += osc4(i, 0x10 + i);
						{
							const ssize_t wp = ::write(master,
							    (partial + answer).constData(),
							    partial.size() + answer.size());
							(void)wp;
						}
						AnsiBackend few;
						Recorder few_rec;
						few.set_event_sink(&few_rec);
						(void)few.capabilities();
						while (::read(master, drain, sizeof(drain)) > 0) { }
						const bool refused = terminal_palette().isEmpty();

						QByteArray full;
						for (int i = 0; i < 16; ++i) full += osc4(i, 0x10 + i);
						{
							const ssize_t wf = ::write(master,
							    (full + answer).constData(),
							    full.size() + answer.size());
							(void)wf;
						}
						AnsiBackend all;
						Recorder all_rec;
						all.set_event_sink(&all_rec);
						(void)all.capabilities();
						while (::read(master, drain, sizeof(drain)) > 0) { }
						const QVector<QRgb> got = terminal_palette();

						fflush(stdout);
						::dup2(keep_out, 1);
						CHECK(refused, "fifteen colours out of sixteen is not a palette");
						CHECK(got.size() == 16 && got[0] == qRgb(0x10, 0x10, 0x10)
						      && got[15] == qRgb(0x1f, 0x1f, 0x1f),
						      "and sixteen of sixteen is adopted as the terminal's own");
						fflush(stdout);
						::dup2(slave, 1);
						set_terminal_palette(had_pal);   // global: put it back
					}

					// Half-blocks against the terminal's OWN background. The
					// fallback tier blends a translucent image over whatever
					// sits behind it, and it guessed a dark grey for its
					// whole life -- so on a light terminal every translucent
					// edge was haloed. OSC 11 is in the startup query and
					// this terminal answers 1c1c1c, so a fully transparent
					// image must come out as exactly that and not as the
					// old guess.
					fflush(stdout);
					::dup2(slave, 1);
					{
						const QByteArray had_gfx5 = qgetenv("QTTY_GRAPHICS");
						qputenv("QTTY_GRAPHICS", "halfblocks");
						{
							const ssize_t w8 = ::write(master, answer.constData(),
							                           answer.size());
							(void)w8;
						}
						AnsiBackend hb;
						Recorder hb_rec;
						hb.set_event_sink(&hb_rec);
						const Capabilities hc = hb.capabilities();
						while (::read(master, drain, sizeof(drain)) > 0) { }

						// HALF transparent, not fully: a fully transparent
						// image is not painted at all, which is correct and
						// which the first draft asserted a blend against --
						// the frame came back blank and said so.
						QImage clear(GridMetrics::cw() * 2, GridMetrics::ch() * 2,
						             QImage::Format_ARGB32);
						clear.fill(QColor(200, 0, 0, 128));
						CellBuffer hf(20, 4);
						CellImage hci;
						hci.key = 4242;
						hci.cell_rect = QRect(0, 0, 2, 1);
						hci.pixmap = QPixmap::fromImage(clear);
						hf.images.append(hci);
						hb.present(hf, QRegion());
						QByteArray hout;
						{
							ssize_t n;
							while ((n = ::read(master, drain, sizeof(drain))) > 0)
								hout.append(drain, int(n));
						}
						fflush(stdout);
						::dup2(keep_out, 1);
						CHECK(hc.background_known
						      && hc.background == QColor(0x1c, 0x1c, 0x1c),
						      "the terminal answered for its background");
						// Asserted on the SHAPE of the result rather than
						// on exact bytes: the terminal's background is a
						// neutral grey, so blending a pure red over it leaves
						// green and blue EQUAL. The grey this used to guess is
						// (16, 20, 24), which is not neutral -- no blend over
						// it can produce equal channels. That holds whichever
						// way the arithmetic rounds.
						const QRegularExpression sgr(
						    QStringLiteral("[34]8;2;(\\d+);(\\d+);(\\d+)"));
						auto m = sgr.match(QString::fromLatin1(hout));
						const int g = m.hasMatch() ? m.captured(2).toInt() : -1;
						const int b = m.hasMatch() ? m.captured(3).toInt() : -2;
						CHECK(m.hasMatch(),
						      "a half-transparent image paints cells in real colours");
						CHECK(g == b && g > 12,
						      "blended over the terminal's own neutral background");
						fflush(stdout);
						::dup2(slave, 1);
						if (had_gfx5.isEmpty()) qunsetenv("QTTY_GRAPHICS");
						else qputenv("QTTY_GRAPHICS", had_gfx5);
					}

					fflush(stdout);            // before switching BACK, too
					::dup2(slave, 1);
					if (had_gfx.isEmpty()) qunsetenv("QTTY_GRAPHICS");
					else qputenv("QTTY_GRAPHICS", had_gfx);
				}

				fflush(stdout);
				::dup2(keep_out, 1);
				CHECK(written.contains("\033[16t"),
				      "a resize re-asks for the pixel geometry");
				CHECK(live_rec.resizes.size() == 1
				          && live_rec.resizes[0] == QSize(100, 30),
				      "and reports the new cell size once");

				// Zero ROWS with a good column count. read_winch() refused a
				// zero column count and accepted this, which is the same
				// nonsense arriving at the same place -- a frame with no
				// cells, whose rasterisation is a null QImage that QPainter
				// refuses to open and warns about once per call, onto the
				// terminal. `stty rows 0` produces it, and so does a pty
				// sized partly.
				//
				// fd 1 must BE the pty, for the reason the block below gives
				// at length: read_winch() asks TIOCGWINSZ on descriptor 1,
				// and the line above put it back on the real stdout. Written
				// without this the check passed against the defect, because
				// the signal never reached the backend at all -- which is the
				// plumbing fault this file already warns about once.
				//
				// Asserted on BOTH halves: the size the backend reports must
				// not move, and the sink must not be told about a resize that
				// did not happen. A guard that returned after assigning would
				// pass the second and fail the first.
				{
					fflush(stdout);
					::dup2(slave, 1);
					ws.ws_col = 100;
					ws.ws_row = 0;
					::ioctl(slave, TIOCSWINSZ, &ws);
					::raise(SIGWINCH);
					for (int i = 0; i < 20; ++i) QCoreApplication::processEvents();
					const QSize after = live.size();
					const int reported = int(live_rec.resizes.size());
					// The other door into the same fault. A backend
					// CONSTRUCTED against a terminal already reporting zero
					// rows never sees a resize at all, so the guard above
					// cannot answer for it -- and the constructor asked about
					// columns only, exactly as read_winch() did. Its fallback
					// for a size it cannot use is 80x24, which is what a
					// piped run gets.
					const QSize born = AnsiBackend().size();
					ws.ws_row = 30;
					::ioctl(slave, TIOCSWINSZ, &ws);
					fflush(stdout);
					::dup2(keep_out, 1);
					CHECK(after == QSize(100, 30) && reported == 1,
					      "a terminal reporting zero rows is refused, as zero "
					      "columns already was");
					CHECK(born == QSize(80, 24),
					      "and a backend born against one falls back, as it "
					      "does for zero columns");
				}

				// Placed after the two cases above rather than beside the
				// resize they share a fixture with, and the reason is that
				// both of them assert on the NUMBER of resizes the sink was
				// told about. A suspend/resume that re-measures reports one,
				// so writing this earlier turned "reports the new cell size
				// once" red -- a true check failing because a later fixture
				// had been inserted in front of it.
				{
					// fd 1 must BE the pty: read_winch() asks TIOCGWINSZ on
					// descriptor 1, the same plumbing the two cases above
					// record at length.
					fflush(stdout);
					::dup2(slave, 1);
					ws.ws_col = 64;
					ws.ws_row = 18;
					live.suspend();
					::ioctl(slave, TIOCSWINSZ, &ws);
					// The resize arrives AND IS DRAINED while suspended,
					// which is how a shell-out really loses one. read_winch()
					// empties the self-pipe before it refuses, so an
					// application whose event loop keeps turning while the
					// child runs -- QProcess with a nested QEventLoop -- has
					// the byte consumed and nothing left to replay it.
					//
					// The first version of this fixture resized BEFORE the
					// suspend and never raised the signal at all, so it
					// proved the ioctl rather than the path. Measured from an
					// application with this fix disabled: 14 rows drawn into
					// a 12-row terminal.
					::raise(SIGWINCH);
					for (int i = 0; i < 20; ++i) QCoreApplication::processEvents();
					live.resume();
					const QSize came_back = live.size();
					fflush(stdout);
					::dup2(keep_out, 1);
					// SIGWINCH was the only thing that had ever refreshed
					// it: the constructor reads TIOCGWINSZ once and
					// read_winch() re-reads it, so resume() came back
					// believing whatever was true when it left.
					//
					// qtty_cont_handler() already covers a STOPPED job by
					// nudging the SIGWINCH pipe. It does not cover the other
					// thing backend.h names suspend() for -- "SIGTSTP /
					// shelling out" -- because a shell-out is an ordinary
					// call rather than a signal: the application calls
					// suspend(), runs an editor that takes the terminal's
					// foreground process group, and calls resume(). A resize
					// while the editor is up signals the EDITOR.
					//
					// No raise(SIGWINCH) here, deliberately, and it is the
					// whole fixture: this pty has no foreground process
					// group, so TIOCSWINSZ signals nobody. The resize cases
					// above raise the signal by hand precisely because
					// nothing else would.
					CHECK(came_back == QSize(64, 18),
					      "a resume re-reads the terminal size rather than"
					      " trusting the one it was suspended with");
				}

				// The title the terminal is left showing, which is the same
				// fault in the other thing qtty hands over. kEnter ends with
				// ESC[22;2t and kLeave begins with ESC[23;2t -- push and pop
				// -- so a suspend gives the title back with the terminal, and
				// the resume pushes whatever is there NOW, which is the
				// shell's.
				//
				// Nothing re-published it. TitleKeeper::publish() suppresses
				// a title the terminal is already showing, keyed on its own
				// `last_`, which still held the application's -- so the
				// dedupe that exists to save an escape sequence per change
				// guaranteed the title could never be sent again. Measured
				// through bash with real job control: "qtty chat" on startup,
				// the shell's title from the first Ctrl-Z onward, for the
				// rest of the program's life.
				//
				// Asserted on the BYTES rather than on set_title() having
				// been called: what is wrong here is what the terminal ends
				// up showing, and a keeper that called set_title() into a
				// dedupe would satisfy any check written on the call.
				{
					fflush(stdout);
					::dup2(slave, 1);
					live.set_title(QStringLiteral("a named window"));
					char eat[4096];
					while (::read(master, eat, sizeof(eat)) > 0) { }
					live.suspend();
					live.resume();
					QByteArray after;
					ssize_t n;
					while ((n = ::read(master, eat, sizeof(eat))) > 0)
						after.append(eat, int(n));
					fflush(stdout);
					::dup2(keep_out, 1);
					CHECK(after.contains("\033]2;a named window"),
					      "a resume puts the window title back, the terminal"
					      " having popped it on the way out");
				}

				// THE GROUND, which is the third thing a handover gives
				// back and the first that nothing ever asked for twice. It
				// was read once, by the constructor's caps_query(), and
				// every reader treats the stored answer as current: the
				// half-block tier composites translucent edges against it,
				// the software-composite tier fills its kept pixel buffer
				// with it, and section 6's contrast check runs
				// Color::luminance() on it for every emitted cell.
				//
				// A terminal's background is not a constant. A desktop theme
				// toggle, a profile switch, or the editor a shell-out ran
				// leaving the scheme changed, all end with qtty drawing
				// against a ground that is gone -- and with
				// Qtty::capabilities() handing an application a measurement
				// from before the handover as a current fact.
				//
				// Asserted on the BYTES, as the title above is, because what
				// is wrong is what the terminal is asked: a check written on
				// a flag would be satisfied by a backend that set one and
				// sent nothing.
				{
					fflush(stdout);
					::dup2(slave, 1);
					char eat[4096];
					while (::read(master, eat, sizeof(eat)) > 0) { }
					live.suspend();
					live.resume();
					QByteArray asked;
					ssize_t n;
					while ((n = ::read(master, eat, sizeof(eat))) > 0)
						asked.append(eat, int(n));
					fflush(stdout);
					::dup2(keep_out, 1);
					CHECK(asked.contains("\033]11;?")
					      && asked.contains("\033]10;?")
					      && asked.contains("\033]4;0;?"),
					      "a resume asks the terminal for its colours again,"
					      " a handover being where a theme change hides");

					// THE ANSWER IS ASSERTED ELSEWHERE, AND NOT BY
					// CHOICE. Feeding this pty would be the natural way to
					// finish the case here, and it hangs: `backend` is
					// alive for the whole of this function with its own
					// QSocketNotifier on descriptor 0, which the fixture
					// has pointed at this pty, so two handlers wake on one
					// byte and the one that loses the race calls read(0) on
					// an empty blocking descriptor and never returns.
					// Measured with a backtrace -- read_input() inside
					// processEvents(), 45 seconds into the suite's own
					// watchdog. The arrival half runs against the Feeder
					// instead, which is the fixture built for exactly this
					// and has one reader.
				}

				// C1 AND THE SEPARATORS, which the title's own sanitiser
				// let through. It strips `c < 0x20 || c == 0x7f` -- C0 and
				// DEL -- and the library's own is_control() in
				// core/cell_buffer.cpp covers those PLUS C1 (0x80..0x9f)
				// and Separator_Line and Separator_Paragraph, with a
				// comment arguing exactly this case: "a terminal is
				// entitled to read U+2028 as a line break, and one
				// arriving in the middle of a row would take the rest of
				// the frame's geometry with it -- the same argument as the
				// escape introducer, one character class along."
				//
				// It matters more here than in a cell. U+009C IS ST, the
				// String Terminator, and U+009B is CSI: a terminal that
				// decodes C1 from UTF-8 reads them as controls, so a title
				// carrying one ends the OSC string early and whatever
				// follows is executed rather than displayed. A window
				// title is application data -- a filename, a document name
				// from somewhere else -- so this is the escape-injection
				// case the sanitiser was written for, reached by the class
				// it did not name.
				//
				// Asserted on the bytes, and on the SAFE text surviving:
				// a sanitiser that dropped the whole title would satisfy
				// the first half and is the wrong fix.
				{
					fflush(stdout);
					::dup2(slave, 1);
					char eat[4096];
					while (::read(master, eat, sizeof(eat)) > 0) { }
					QString risky = QStringLiteral("safe");
					risky += QChar(0x009c);          // ST
					risky += QStringLiteral("mid");
					risky += QChar(0x009b);          // CSI
					risky += QChar(0x2028);          // Separator_Line
					risky += QStringLiteral("end");
					live.set_title(risky);
					QByteArray out;
					ssize_t n;
					while ((n = ::read(master, eat, sizeof(eat))) > 0)
						out.append(eat, int(n));
					fflush(stdout);
					::dup2(keep_out, 1);
					const bool has_c1 = out.contains("\xc2\x9c")
					                 || out.contains("\xc2\x9b");
					const bool has_sep = out.contains("\xe2\x80\xa8");
					CHECK(out.contains("\033]2;") && out.contains("safe")
					      && out.contains("end"),
					      "a title with a C1 control in it is still sent,"
					      " and the text around it survives");
					CHECK(out.contains("safemid end"),
					      "and a line separator in it leaves a space, not one"
					      " word");
					CHECK(!has_c1 && !has_sep,
					      "and no C1 control or line separator reaches the"
					      " wire inside it -- U+009C is ST, which would end"
					      " the OSC string and let what follows be executed");

					// AND THE BOUND, which nothing had reached: the cap is
					// 256 and no test had ever handed it a longer title, so
					// truncate() had never run. It goes out on every title
					// change and the terminal has to keep it.
					//
					// MULTI-BYTE deliberately. The comment at the cap says
					// the cut is at a character rather than a byte so a
					// cluster is never split, and only a title whose
					// characters are wider than one byte can tell those
					// apart: 300 U+00E9 cut at 256 CHARACTERS is 512 bytes,
					// where a byte cut would give 256 bytes and 128
					// characters. An ASCII fixture passes either way.
					fflush(stdout);
					::dup2(slave, 1);
					while (::read(master, eat, sizeof(eat)) > 0) { }
					live.set_title(QString(300, QChar(0x00e9)));
					QByteArray big;
					while ((n = ::read(master, eat, sizeof(eat))) > 0)
						big.append(eat, int(n));
					fflush(stdout);
					::dup2(keep_out, 1);
					const int at = big.indexOf("\033]2;");
					const int end = at < 0 ? -1
					    : big.indexOf("\033\\", at + 4);
					const QByteArray payload = (at < 0 || end < 0)
					    ? QByteArray()
					    : big.mid(at + 4, end - at - 4);
					// The character count is read back through UTF-8, which
					// is also what says no sequence was split: a cut inside
					// one would not decode to 256 whole characters.
					const QString back = QString::fromUtf8(payload);
					CHECK(payload.size() == 512 && back.size() == 256
					      && back == QString(256, QChar(0x00e9)),
					      "a title past the cap is cut at 256 CHARACTERS and"
					      " not at 256 bytes, so a multi-byte cluster is"
					      " never split down the middle");
				}

				// The OTHER route to the same handover, and the reason this
				// is a second check rather than a second assertion: Ctrl+Z
				// does not call resume(). qtty_cont_handler() runs
				// enter_terminal(), which is the part of resume() a signal
				// handler may run, and then nudges the SIGWINCH pipe. So a
				// title restore living only in resume() covers the shell-out
				// and leaves the case anybody actually meets untouched --
				// measured that way, with the suite green and the chat
				// example still showing the shell's title after a real
				// Ctrl+Z and fg.
				//
				// raise(SIGCONT) is safe on a process that is not stopped:
				// the default action is "continue", which is nothing, and the
				// handler still runs. The suite already drives the sibling
				// path with raise(SIGWINCH) for the same reason.
				{
					fflush(stdout);
					::dup2(slave, 1);
					live.set_title(QStringLiteral("back from a stop"));
					char eat[4096];
					while (::read(master, eat, sizeof(eat)) > 0) { }
					::raise(SIGCONT);
					for (int i = 0; i < 50; ++i) QCoreApplication::processEvents();
					QByteArray after;
					ssize_t n;
					while ((n = ::read(master, eat, sizeof(eat))) > 0)
						after.append(eat, int(n));
					fflush(stdout);
					::dup2(keep_out, 1);
					CHECK(after.contains("\033]2;back from a stop"),
					      "and a SIGCONT puts it back too, which is the route"
					      " a Ctrl+Z actually takes");
					// AND THE GROUND, on this route rather than resume()'s.
					// The two do not reach each other: s_handovers moves
					// only in qtty_cont_handler(), so the block that fires
					// here is skipped by a suspend/resume, and the call in
					// resume() is skipped by a Ctrl+Z. A theme changed while
					// the job was stopped is the case this covers, and it is
					// the likelier of the two -- the user is looking at their
					// shell when they change it.
					CHECK(after.contains("\033]11;?")
					      && after.contains("\033]4;0;?"),
					      "and asks the terminal for its colours again on that"
					      " route too, which resume() cannot reach");
				}

				// The cursor record across the same handover, for an
				// application driving its OWN frame loop -- which backend.h
				// supports and which has no FrameScheduler to ask
				// handovers() on its behalf. kEnter hides the cursor, so
				// without this the record says "shown at 4,5", the terminal
				// has it hidden, and the two never disagree loudly enough
				// for anything to notice: the caret is simply gone.
				//
				// With a scheduler the repaint covers it, because a reset
				// prev_ makes the next frame write cells and any write
				// clears the record. This is the case that has no repaint.
				{
					fflush(stdout);
					::dup2(slave, 1);
					char eat[4096];
					const auto take = [&] {
						QByteArray got;
						ssize_t n;
						while ((n = ::read(master, eat, sizeof(eat))) > 0)
							got.append(eat, int(n));
						return got;
					};
					// A backend that was never given a TITLE, which is the
					// fixture this needs and the first version got wrong.
					// `live` has one, and restoring it on the way back goes
					// through write_out(), which clears the cursor record as
					// a side effect -- so the check passed with the clear
					// sabotaged away, and the sabotage run said so. An
					// application that sets no title has nothing written on
					// its behalf, and then the clear is the only thing that
					// knows kEnter hid the cursor.
					AnsiBackend plain;
					plain.set_cursor(QPoint(4, 5), CursorShape::Bar);
					take();
					plain.set_cursor(QPoint(4, 5), CursorShape::Bar);
					const QByteArray repeated = take();
					::raise(SIGCONT);
					for (int i = 0; i < 50; ++i) QCoreApplication::processEvents();
					take();
					plain.set_cursor(QPoint(4, 5), CursorShape::Bar);
					const QByteArray after_stop = take();
					fflush(stdout);
					::dup2(keep_out, 1);
					CHECK(repeated.isEmpty(),
					      "asking for the cursor the terminal already has"
					      " writes nothing");
					CHECK(after_stop.contains("\033[?25h"),
					      "but asking again after a handover writes it, the"
					      " terminal having hidden it on the way back in");
				}

				// And the SCREEN, which is the same fault once more and the
				// one a user actually sees. ESC[?1049h switches to the
				// alternate screen and CLEARS it, so after a handover the
				// terminal is blank -- while FrameScheduler::prev_ still
				// holds the frame it last sent, so every cell diffs to
				// nothing and present() is never called at all.
				//
				// Measured with the chat example through a real bash: Ctrl+Z,
				// fg, and 24 rows of content became one. What still went out
				// was ESC[23;2H ESC[?25h over and over -- frames were being
				// produced the whole time, and each one decided it had
				// nothing to say.
				//
				// The control is the middle render, and it is what makes the
				// last assertion mean anything: an identical frame must write
				// NOTHING, or a check that the third one writes the label
				// would pass against a scheduler that had simply stopped
				// diffing.
				{
					fflush(stdout);
					::dup2(slave, 1);
					ws.ws_col = 40;
					ws.ws_row = 10;
					::ioctl(slave, TIOCSWINSZ, &ws);
					::raise(SIGWINCH);
					for (int i = 0; i < 30; ++i) QCoreApplication::processEvents();

					QWidget win;
					win.setAttribute(Qt::WA_DontShowOnScreen);
					win.resize(GridMetrics::cells(40, 10));
					QLabel label(QStringLiteral("still here"), &win);
					label.move(0, 0);
					win.show();
					QCoreApplication::processEvents();
					InputRouter router(&win);
					live.set_event_sink(&router);
					Compositor comp(&win, &router);
					FrameScheduler sched(&live, &comp, &win);

					char eat[4096];
					const auto take = [&] {
						QByteArray got;
						ssize_t n;
						while ((n = ::read(master, eat, sizeof(eat))) > 0)
							got.append(eat, int(n));
						return got;
					};
					take();
					sched.render_now();                 // the first frame
					const QByteArray drawn = take();
					sched.render_now();                 // nothing has changed
					const QByteArray quiet = take();

					::raise(SIGCONT);                   // the terminal is new
					// Where the turns are slow the frame is drawn in them.
					for (int i = 0; i < 50; ++i) QCoreApplication::processEvents();
					QByteArray again = take();
					sched.render_now();
					again += take();

					// A frame that DOES change must put the cursor back, and
					// this is the control the idle assertion needs rather
					// than a second opinion about it: present() writes cells,
					// which moves the terminal's cursor, so a dedupe that
					// suppressed the re-placement here would leave the caret
					// wherever the last glyph landed. The two pull in
					// opposite directions, and only the pair says the rule is
					// "skip a cursor nothing has disturbed".
					//
					// AND THE SAME THING ASKED FOR DELIBERATELY. A screen
					// can be corrupted by something this library did not do
					// and cannot see -- another process writing to the tty,
					// a sequence dropped over a slow link -- and prev_ then
					// describes a screen that no longer exists. That is this
					// block's own fault arriving with no handover to notice
					// it, so Qtty::redraw() asks for the reset that a
					// handover gets by accident.
					//
					// Taken here because the fixture above has already
					// established the control this needs: the frame before
					// it wrote nothing, so anything this writes is the
					// redraw and not the diff.
					sched.render_now();                 // quiet again
					const QByteArray settled = take();
					Qtty::redraw();
					const QByteArray forced = take();

					// AND THE TRAP THE GUIDE CALLS THE EASIEST TO FALL
					// INTO: a raw write(1, ...) that lands in the frame.
					// Nothing here can see it happen -- the bytes go
					// straight to the terminal, qtty is not asked -- so
					// what is remembered about the screen is now wrong
					// about the cells that stranger overwrote, and an
					// ordinary frame has nothing to say about them.
					//
					// Measured rather than argued, because the guide said
					// "nothing can help you" and that stopped being true
					// when redraw() landed. The control is the middle
					// step: the frame AFTER the intrusion must still be
					// quiet, or the last assertion would be showing that
					// qtty noticed the write, which it cannot.
					const char junk[] = "XXXXXXXXXXXX";
					::write(1, junk, sizeof(junk) - 1);
					::fsync(1);
					take();
					sched.render_now();
					const QByteArray oblivious = take();
					Qtty::redraw();
					const QByteArray recovered = take();

					// Last, so that the assertions before it are not reading
					// a fixture this one has moved on.
					label.setText(QStringLiteral("moved along"));
					label.adjustSize();
					QCoreApplication::processEvents();
					sched.render_now();
					const QByteArray moved = take();

					fflush(stdout);
					::dup2(keep_out, 1);
					CHECK(drawn.contains("still here"),
					      "a first frame puts the window on the terminal");
					CHECK(!quiet.contains("still here"),
					      "and an unchanged frame after it writes nothing,"
					      " which is what the diff is for");
					CHECK(!settled.contains("still here"),
					      "and is still quiet when nothing has changed after"
					      " the handover, which is the control the next"
					      " assertion needs");
					CHECK(forced.contains("still here"),
					      "while Qtty::redraw() writes the whole window"
					      " again with no handover to prompt it, which is"
					      " the only recourse a corrupted screen has");
					CHECK(!oblivious.contains("still here"),
					      "a raw write into the terminal is not noticed --"
					      " the frame after it is as quiet as any other,"
					      " which is why the guide calls it a trap");
					CHECK(recovered.contains("still here"),
					      "and redraw() puts the window back over it,"
					      " so the easiest trap on that page is one a"
					      " program can recover from after all");
					// Nothing AT ALL, which the cell diff alone does not
					// give: set_cursor() is called unconditionally after
					// every frame, so an idle program went on placing the
					// cursor where it already was. Measured on the chat
					// example sitting untouched: 130 bytes a second, for
					// ever, thirteen identical ESC[23;2H ESC[?25h a second
					// -- a packet every 77 ms over ssh for a program doing
					// nothing.
					CHECK(quiet.isEmpty(),
					      "and writes nothing at all, the cursor included,"
					      " when nothing has disturbed it");
					// Asserted on a RUN rather than on the whole string,
					// which the first version of this got wrong: a diffing
					// writer emits only the cells that changed, so "still
					// here" becoming "moved along" goes out as ESC[1;1H
					// "moved" ESC[1;7H "along" -- the space at column six
					// was already a space. The words are there and the
					// sentence is not, and a fixture asserting the sentence
					// reports a library fault that is its own.
					CHECK(moved.contains("moved") && moved.contains("along")
					          && moved.contains("\033[?25"),
					      "while a frame that writes cells places the cursor"
					      " again, the cells having moved it");
					// PRINTED WHETHER OR NOT IT HOLDS, because the one
					// time this check has gone red -- once in 28 runs,
					// 8.379 -- the log said which check failed and nothing
					// about why, and the two candidate causes are
					// distinguishable only by what the frame wrote. An
					// EMPTY frame means the diff found nothing to send, so
					// the handover never invalidated the baseline; a
					// non-empty one that lacks the text means it sent
					// something else. Those want opposite fixes, and the
					// next occurrence should not have to be reproduced to
					// tell them apart.
					printf("info: the frame after the handover wrote %d"
					       " byte(s)%s\n", int(again.size()),
					       again.contains("still here")
					           ? "" : " and NOT the window's own text");
					CHECK(again.contains("still here"),
					      "but a frame after the terminal was handed back"
					      " writes it again, the handover having cleared the"
					      " screen the diff was measured against");
				}

				// A kitty delete-all on a frame that has no pictures in it.
				//
				// pixel_placements is `mode_ >= Sixel && settled &&
				// !placeholders` and never consults frame.images, so on a
				// kitty terminal EVERY frame opened with
				// ESC_Ga=d,d=a,q=2;ESC\ -- eighteen bytes telling the
				// terminal to drop placements a text-only program never made.
				// Seen in a hex dump taken for something else: a frame of
				// this very fixture, which has no images at all, carried it.
				//
				// Both halves, because the fix is a condition rather than a
				// removal: a frame that DOES carry a picture must still clear
				// what was there, or a moved image leaves the old one behind.
				// That is the case the sequence was put here for.
				{
					fflush(stdout);
					::dup2(slave, 1);
					char eat[4096];
					const auto take = [&] {
						QByteArray got;
						ssize_t n;
						while ((n = ::read(master, eat, sizeof(eat))) > 0)
							got.append(eat, int(n));
						return got;
					};
					CellBuffer words(20, 4);
					words.text(0, 0, QStringLiteral("no pictures here"));
					take();
					live.present(words, QRegion());
					const QByteArray textonly = take();

					CellBuffer withpic(20, 4);
					withpic.text(0, 0, QStringLiteral("a picture"));
					CellImage pic;
					pic.key = 4242;
					pic.cell_rect = QRect(0, 2, 2, 1);
					QImage art(16, 16, QImage::Format_ARGB32);
					art.fill(QColor(0, 128, 255));
					pic.pixmap = QPixmap::fromImage(art);
					withpic.images.append(pic);
					live.present(withpic, QRegion());
					const QByteArray drew_pic = take();

					// And the frame that STOPS carrying it, which is the
					// branch the flag exists for. A picture going away leaves
					// nothing in the cells to diff against, so this frame is
					// the only one that can say so -- a rule keyed on "this
					// frame has no images" would leave the last picture on
					// the screen for the rest of the run.
					live.present(words, QRegion());
					const QByteArray gone_pic = take();

					fflush(stdout);
					::dup2(keep_out, 1);
					CHECK(!textonly.contains("a=d,d=a"),
					      "a frame with no pictures does not tell the terminal"
					      " to drop placements it never made");
					CHECK(drew_pic.contains("a=d,d=a"),
					      "while a frame that carries one still clears what"
					      " was there, which is what the sequence is for");
					CHECK(gone_pic.contains("a=d,d=a"),
					      "and the frame that stops carrying one clears it,"
					      " nothing else being able to");
				}

				// SGR sequences that repeat the one before them, which are
				// no-ops by definition: only an SGR changes SGR state, so two
				// identical ones with nothing but text and cursor moves
				// between them mean the second said nothing.
				//
				// Measured by accounting for every byte of a fresh 80x24
				// program: 3609 bytes, of which 731 were SGR and 252 repeated
				// the sequence before them -- seven per cent of a full
				// redraw, spent saying what the terminal had just been told.
				//
				// The cause is a row terminator followed by a reset of the
				// cache rather than by a record of what it just guaranteed:
				// `out += "\033[0m"` puts the terminal in a KNOWN state and
				// `cur = Sgr{}` then says it is unknown, so the next default
				// cell writes ESC[0m again.
				//
				// Asserted as a property rather than as a count, because a
				// count over one fixture pins that fixture. The scan is the
				// check: it would find the same fault anywhere in a frame,
				// including in paths this block does not exercise.
				{
					fflush(stdout);
					::dup2(slave, 1);
					char eat[4096];
					const auto take = [&] {
						QByteArray got;
						ssize_t n;
						while ((n = ::read(master, eat, sizeof(eat))) > 0)
							got.append(eat, int(n));
						return got;
					};
					// Coloured and attributed runs, so the frame genuinely
					// carries several SGR sequences. An all-default frame is
					// the wrong fixture for this and the liveness check above
					// said so: with the fix in place such a frame emits
					// almost no SGR at all, and a scan for repeats among two
					// sequences proves nothing. The hazard needs a frame that
					// changes state often.
					CellBuffer plain(24, 5);
					plain.text(0, 0, QStringLiteral("one"),
					           Color::indexed(1), Color(), Attrs());
					plain.text(6, 0, QStringLiteral("two"),
					           Color::indexed(4), Color(), Attrs(Attr::Bold));
					plain.text(0, 2, QStringLiteral("three"),
					           Color::rgb(qRgb(200, 40, 40)), Color(), Attrs());
					plain.text(8, 2, QStringLiteral("four"),
					           Color(), Color::indexed(2), Attrs());
					take();
					live.present(plain, QRegion());
					const QByteArray bytes = take();

					// Walk the escape sequences, remember the last SGR, and
					// count one that says it again.
					int repeats = 0, sgr_seen = 0;
					QByteArray last_sgr;
					for (int i = 0; i + 1 < bytes.size(); ++i) {
						if (bytes[i] != '\033' || bytes[i + 1] != '[') continue;
						int j = i + 2;
						while (j < bytes.size()
						       && ((bytes[j] >= '0' && bytes[j] <= '9')
						           || bytes[j] == ';' || bytes[j] == '?'))
							++j;
						if (j >= bytes.size()) break;
						const QByteArray seq = bytes.mid(i, j - i + 1);
						if (bytes[j] == 'm') {
							++sgr_seen;
							if (seq == last_sgr) ++repeats;
							last_sgr = seq;
						} else if (bytes[j] != 'H') {
							last_sgr.clear();   // anything else, stop assuming
						}
						i = j;
					}
					fflush(stdout);
					::dup2(keep_out, 1);
					CHECK(sgr_seen > 3,
					      "a frame of ordinary text carries several SGR"
					      " sequences, so the scan below has something to read");
					CHECK(repeats == 0,
					      "and none of them repeats the one before it, which"
					      " would be bytes spent saying nothing");
					// The control for the half of this that drops a leading
					// ESC[0m: a reset removed because the terminal was
					// already reset must not take the styling with it. These
					// two runs follow unstyled ones, so they are exactly the
					// sequences the shortening applies to.
					CHECK(bytes.contains("\033[38;5;4m")
					          && bytes.contains("\033[1m"),
					      "while a styled run following an unstyled one still"
					      " carries its colour and its attribute");

					// And the case that decides whether the shortening may
					// be unconditional: two ADJACENT runs, the first bold and
					// the second plain, with no default cells between them to
					// reset the state. The plain run's whole sequence IS the
					// reset, so dropping the leading ESC[0m without looking
					// at the state would emit nothing at all and leave the
					// second run bold.
					//
					// Written because the sabotage run asked for it: stripping
					// the reset unconditionally came back "the named check
					// PASSED against broken code", and it was right -- every
					// fixture here had unstyled cells between its runs, which
					// is the one arrangement where the two versions agree.
					fflush(stdout);
					::dup2(slave, 1);
					CellBuffer abut(12, 1);
					abut.text(0, 0, QStringLiteral("AAA"), Color(), Color(),
					          Attrs(Attr::Bold));
					abut.text(3, 0, QStringLiteral("BBB"));
					take();
					live.present(abut, QRegion());
					const QByteArray pair = take();
					fflush(stdout);
					::dup2(keep_out, 1);
					const int at_a = pair.indexOf("AAA");
					const int at_b = pair.indexOf("BBB");
					CHECK(at_a >= 0 && at_b > at_a
					          && pair.mid(at_a, at_b - at_a).contains("\033[0m"),
					      "a plain run immediately after a bold one clears the"
					      " bold, the reset being the whole of what it says");
				}

				// Shelling out: give the terminal to a child and take it
				// back. backend.h names this as suspend()'s purpose, both
				// halves are pure virtuals on ITerminalBackend, and the
				// public headers only ever CONSUME a backend -- exec() takes
				// one and nothing hands one out, the only concrete
				// implementation an installed program gets being NullBackend,
				// whose suspend() and resume() do nothing. Measured by
				// installing to a scratch prefix and reading what arrives:
				// eighteen headers, no route to the running backend.
				//
				// Asserted on the WIRE and in order, because "it called
				// suspend" is not the claim. The claim is that the terminal
				// is the child's while the body runs: the alternate screen
				// given back BEFORE it, and taken again AFTER.
				{
					fflush(stdout);
					::dup2(slave, 1);
					char eat[4096];
					const auto take = [&] {
						QByteArray got;
						ssize_t n;
						while ((n = ::read(master, eat, sizeof(eat))) > 0)
							got.append(eat, int(n));
						return got;
					};
					take();
					bool ran = false;
					QByteArray during;
					const bool had_terminal = Qtty::shell_out([&] {
						ran = true;
						during = take();      // what went out before the body
					});
					const QByteArray after = take();
					fflush(stdout);
					::dup2(keep_out, 1);
					CHECK(ran && had_terminal,
					      "shell_out runs the body and says there was a"
					      " terminal to hand over");
					CHECK(during.contains("\033[?1049l"),
					      "having given the alternate screen back before it,"
					      " so the child writes where the user can see it");
					CHECK(after.contains("\033[?1049h"),
					      "and taken it again afterwards");
				}

				// End to end, because the two halves being right separately
				// is not the same fact as the chain working. The backend
				// delivering to a sink is checked above; the router resizing
				// its window is checked in suite_router; nothing had ever run
				// SIGWINCH through a real InputRouter to a real window --
				// which is exactly the "correct function, unwired feature"
				// shape this suite keeps turning up.
				{
					// fd 1 must BE the pty for this: read_winch() asks
					// TIOCGWINSZ on descriptor 1, and the preceding case left
					// it pointing at the real stdout so it would have read the
					// wrong terminal's size and returned early. A test that
					// measured that would have reported a library fault that
					// was its own plumbing.
					fflush(stdout);
					::dup2(slave, 1);

					QWidget win;
					win.setAttribute(Qt::WA_DontShowOnScreen);
					win.resize(GridMetrics::cells(80, 24));
					win.show();
					QCoreApplication::processEvents();
					InputRouter router(&win);
					live.set_event_sink(&router);

					ws.ws_col = 60;
					ws.ws_row = 20;
					::ioctl(slave, TIOCSWINSZ, &ws);
					::raise(SIGWINCH);
					for (int i = 0; i < 50; ++i) QCoreApplication::processEvents();

					fflush(stdout);
					::dup2(keep_out, 1);
					CHECK(win.size() == QSize(60 * GridMetrics::cw(),
					                          20 * GridMetrics::ch()),
					      "a terminal resize reaches the window, signal to geometry");
					fflush(stdout);            // before switching BACK, again
					::dup2(slave, 1);
					live.set_event_sink(&live_rec);
				}
			}

			// A resize while SUSPENDED must write nothing. suspend() hands
			// the terminal back -- its own comment says "a program that
			// suspends to shell out has a terminal it did not take over" --
			// and read_winch() calls query_geometry(), which writes
			// \033[14t\033[16t. Measured before the fix: 10 bytes went into
			// the terminal an editor had just been given, and the terminal's
			// reply arrives at the editor as keystrokes.
			//
			// Paired with the active case, because "wrote nothing" is
			// satisfied by a backend that has stopped watching resizes
			// altogether.
			{
				fflush(stdout);
				::dup2(slave, 0);
				::dup2(slave, 1);
				QByteArray after;
				bool live_seen = false;
				// The suite's own long-lived backend, suspended for the
				// length of this block, and it is not housekeeping.
				//
				// That one is declared at the top of this function and is
				// ACTIVE for everything below it, so it answers every
				// SIGWINCH and writes its own \033[14t\033[16t. The check
				// below says "the terminal it handed back", and the terminal
				// had not been handed back by anybody: measured on a pty, the
				// suspended backend behaved perfectly -- read_winch() saw
				// active=0 and returned -- while the outer one wrote the ten
				// bytes the check then blamed on it.
				//
				// It failed only on a pty because query_geometry() returns
				// early when stdout is not a terminal, so under the ordinary
				// offscreen run the outer backend wrote nothing and the
				// premise was accidentally true. `make check` never runs the
				// suite on a pty, which is why this stood for an unknown
				// time.
				backend.suspend();
				{
					AnsiBackend b;
					Recorder rec;
					b.set_event_sink(&rec);
					b.resume();
					char d[4096];
					while (::read(master, d, sizeof(d)) > 0) { }

					// Active: the resize is seen.
					ws.ws_col = 66;
					ws.ws_row = 18;
					::ioctl(slave, TIOCSWINSZ, &ws);
					::raise(SIGWINCH);
					for (int i = 0; i < 60; ++i) QCoreApplication::processEvents();
					while (::read(master, d, sizeof(d)) > 0) { }
					live_seen = !rec.resizes.isEmpty();

					b.suspend();
					while (::read(master, d, sizeof(d)) > 0) { }
					ws.ws_col = 77;
					ws.ws_row = 21;
					::ioctl(slave, TIOCSWINSZ, &ws);
					::raise(SIGWINCH);
					for (int i = 0; i < 60; ++i) QCoreApplication::processEvents();
					ssize_t n;
					while ((n = ::read(master, d, sizeof(d))) > 0)
						after.append(d, int(n));
				}
				fflush(stdout);
				::dup2(keep_out, 1);
				backend.resume();
				CHECK(live_seen,
				      "a resize reaches the backend while it owns the terminal");
				if (after.isEmpty())
					printf("PASS: and a resize while suspended writes nothing"
					       " to the terminal it handed back\n");
				else {
					printf("FAIL: and a resize while suspended writes nothing"
					       " to the terminal it handed back\n"
					       "      condition: %d byte(s), %s\n",
					       // int(), because size() is qsizetype and a
					       // 64-bit value read through %d is undefined --
					       // in a FAIL path, so the one line that has to
					       // be right is the one nobody sees until it is
					       // needed.
					       int(after.size()),
					       after.toPercentEncoding().constData());
					++fails;
				}
				fflush(stdout);
				::dup2(slave, 1);
			}

			// Stdin a terminal, stdout NOT -- `app > out.txt` typed at a
			// shell, which is the one configuration where the two ends
			// disagree. resume() writes the mode-enabling sequence only when
			// stdout is a terminal, so here it is never written and nothing
			// can report a mouse press or bracket a paste. capabilities()
			// keyed both flags to raw mode, a fact about STDIN, and claimed
			// them anyway.
			//
			// sync_frames() had the answer beside it the whole time and says
			// why: present() and capabilities() must not be able to disagree,
			// because a field claiming a mode while the frames go out bare is
			// invisible from inside.
			{
				const int devnull = ::open("/dev/null", O_WRONLY);
				if (devnull < 0) {
					printf("FAIL: could not open /dev/null\n");
					++fails;
				} else {
					fflush(stdout);
					::dup2(devnull, 1);
					Capabilities half;
					{
						AnsiBackend out_is_a_file;
						half = out_is_a_file.capabilities();
					}
					fflush(stdout);
					::dup2(keep_out, 1);
					::close(devnull);
					CHECK(!half.mouse && !half.bracketed_paste,
					      "with stdout redirected neither mode is claimed, "
					      "because neither was requested");
				}
			}

			fflush(stdout);
			::dup2(keep_in, 0);
			::dup2(keep_out, 1);

			::close(keep_in);
			::close(keep_out);
			::close(master);
			::close(slave);
			if (pty_term.isEmpty()) qunsetenv("TERM"); else qputenv("TERM", pty_term);
			if (!pty_tmux.isEmpty()) qputenv("TMUX", pty_tmux);
		}
	}

	// THE REAL OVERLAY EMITTER, which had never run. Every present_overlay()
	// in this tree was an override on a test double, so the overlay path was
	// exercised against the INTERFACE and never against the one
	// implementation that puts bytes on a wire: measured, line 1903's
	// fallthrough at 0 per cent, every call returning at the mode test.
	//
	// Its own fixture rather than a block inside the one above, for the
	// reason that one records: two backends watching descriptor 0 hang, and
	// `live` is in scope for two thousand lines. Here nothing else is alive.
	//
	// Tty puts the pseudo-terminal on fd 0 only -- its comment says why, four
	// PASS lines having once gone into a pty -- so fd 1 is captured around
	// the calls alone and restored immediately, which is what the title
	// checks above do.
	{
		const QByteArray had_force = qgetenv("QTTY_GRAPHICS");
		const QByteArray had_term = qgetenv("TERM");
		const QByteArray had_tmux = qgetenv("TMUX");
		qputenv("QTTY_GRAPHICS", "kitty-alpha");
		qputenv("TERM", "xterm-kitty");
		qunsetenv("TMUX");
		Tty t;
		if (!t.ok()) {
			printf("SKIP: no pseudo-terminal for the overlay emitter\n");
		} else {
			int cap[2];
			const bool piped = ::pipe(cap) == 0;
			if (piped) ::fcntl(cap[0], F_SETFL, O_NONBLOCK);
			AnsiBackend ob;
			QImage rgba(4, 2, QImage::Format_ARGB32);
			rgba.fill(QColor(0, 0, 255, 128));
			QByteArray got, over_same, over_moved, over_new;
			if (piped) {
				const int keep1 = ::dup(1);
				fflush(stdout);
				::dup2(cap[1], 1);
				ob.present_overlay(7, rgba, QPoint(3, 4), 0);
				ob.present_overlay(8, rgba, QPoint(0, 0), 5);
				ob.clear_overlay(7);
				// Number 8 again: as it is, moved, and with a new picture.
				fflush(stdout);
				const auto sofar = [&] {
					char b[8192];
					ssize_t n;
					QByteArray out;
					while ((n = ::read(cap[0], b, sizeof(b))) > 0)
						out.append(b, int(n));
					return out;
				};
				got = sofar();
				ob.present_overlay(8, rgba, QPoint(0, 0), 5);
				over_same = sofar();
				ob.present_overlay(8, rgba, QPoint(1, 0), 5);
				over_moved = sofar();
				rgba.fill(QColor(0, 255, 0, 128));
				ob.present_overlay(8, rgba, QPoint(1, 0), 5);
				over_new = sofar();
				fflush(stdout);
				::dup2(keep1, 1);
				::close(keep1);
				::close(cap[1]);
				char buf[8192];
				ssize_t n;
				while ((n = ::read(cap[0], buf, sizeof(buf))) > 0)
					got.append(buf, int(n));
				::close(cap[0]);
			}
			// The ids are asserted as LITERALS. 0xFFFFE00 is a wire-visible
			// id space chosen to sit clear of ordinary placements, and
			// writing the expression here instead would make this agree with
			// whatever the code says -- so a moved offset would pass, which
			// is the one thing worth catching about a constant nobody reads.
			// 0xFFFFE00 + 7 is 268434951 and + 8 is 268434952.
			// The WHOLE control, not the id somewhere in the buffer: the
			// first draft tested contains("i=268434951") and
			// contains("a=T") separately, which clear_overlay's own id
			// satisfies -- so a moved transmit offset would have passed on
			// bytes emitted by a different call.
			const bool one = got.contains(
			    "a=T,f=32,q=2,C=1,i=268434951,s=4,v=2,z=1");
			// z=0 becomes z=1, which is this emitter's own rule and differs
			// from every other placement, where 0 means "say nothing about
			// stacking". A default that quiet is worth pinning.
			const bool zgiven = got.contains(
			    "a=T,f=32,q=2,C=1,i=268434952,s=4,v=2,z=5");
			// The cursor goes first: an overlay is placed at a cell, and
			// without the move it lands wherever the last write left it.
			const bool moved = got.contains("\033[5;4H");
			const bool cleared = got.contains("a=d,d=i,q=2,i=268434951");
			CHECK(over_same.isEmpty()
			      && !over_moved.contains("a=T")
			      && over_moved.indexOf("a=d,d=i,q=2,i=268434952") >= 0
			      && over_moved.indexOf("a=p,q=2,C=1,i=268434952,z=5")
			             > over_moved.indexOf("a=d,d=i,")
			      && over_moved.contains("\033[1;2H")
			      && over_new.contains("a=T,"),
			      "an overlay the terminal holds is not sent again: nothing"
			      " where it is as it was, a placement where it moved, and the"
			      " picture where it is another");
			CHECK(one && zgiven && moved && cleared,
			      "the real backend's overlay emitter transmits at its own id"
			      " offset, defaults z to 1 where every other placement reads"
			      " 0 as unstacked, moves the cursor to the cell first, and"
			      " deletes by id");
		}
		if (had_force.isEmpty()) qunsetenv("QTTY_GRAPHICS");
		else qputenv("QTTY_GRAPHICS", had_force);
		if (had_term.isEmpty()) qunsetenv("TERM"); else qputenv("TERM", had_term);
		if (!had_tmux.isEmpty()) qputenv("TMUX", had_tmux);
	}

	// -- section 5.7's scroll-settle policy. The clock is a parameter, so
	//    this exercises a hundred-millisecond debounce without sleeping for
	//    one: a test that sleeps is a test that is flaky on a loaded machine.
	{
		const auto placed = [](quint64 key, QRect at) {
			QVector<CellImage> v;
			CellImage ci;
			ci.key = key;
			ci.cell_rect = at;
			v.append(ci);
			return v;
		};
		ScrollSettle s(100);

		// Nothing has moved yet, so the pixels go out at once. Degrading the
		// FIRST frame would be exactly backwards: that is when the picture is
		// most wanted and nothing is costing anything yet.
		CHECK(s.update(placed(1, QRect(0, 0, 4, 2)), 0),
		      "the first frame draws real pixels");
		CHECK(s.update(placed(1, QRect(0, 0, 4, 2)), 10),
		      "and a frame where nothing moved still does");

		// A placement moves: degrade now, and keep degrading until the
		// debounce has elapsed with it standing still.
		CHECK(!s.update(placed(1, QRect(0, 1, 4, 2)), 20),
		      "a moved placement degrades to the mosaic");
		CHECK(!s.update(placed(1, QRect(0, 1, 4, 2)), 60),
		      "and stays degraded while the debounce runs");
		CHECK(!s.update(placed(1, QRect(0, 2, 4, 2)), 100),
		      "a move during the wait restarts it");
		CHECK(!s.update(placed(1, QRect(0, 2, 4, 2)), 150),
		      "so the clock runs from the LAST move, not the first");
		CHECK(s.update(placed(1, QRect(0, 2, 4, 2)), 200),
		      "and the pixels come back once it has settled");
		CHECK(s.update(placed(1, QRect(0, 2, 4, 2)), 210),
		      "and stay back rather than flickering");

		// A placement appearing is a picture arriving, not a scroll. Counting
		// it would degrade the first frame of every image -- the one case the
		// pixels are most wanted -- which is why only a MOVED placement
		// counts.
		ScrollSettle arrive(100);
		CHECK(arrive.update(placed(1, QRect(0, 0, 4, 2)), 0), "an image arrives");
		QVector<CellImage> two = placed(1, QRect(0, 0, 4, 2));
		CellImage second;
		second.key = 2;
		second.cell_rect = QRect(5, 0, 4, 2);
		two.append(second);
		CHECK(arrive.update(two, 10),
		      "and a second one appearing beside it is not a scroll");
		CHECK(arrive.update(placed(1, QRect(0, 0, 4, 2)), 20),
		      "nor is one going away");

		// ONE PIXMAP AT TWO RECTANGLES -- the same emoji twice, one bullet
		// icon per row, repeated avatars. This kept a single QRect per key,
		// so the two collapsed to whichever went in last; the next frame
		// compared the other copy against it, called that a move, and did so
		// again on every frame afterwards. settling_ was refreshed for ever
		// and the sixel and iTerm2 tiers stayed on the half-block mosaic for
		// the life of the program with nothing having moved at any point.
		//
		// The clock is a parameter here, so this is the witness that cannot
		// be flaky: the end-to-end version further down runs against the
		// real one, where a slow machine could let the debounce expire and
		// hand the unfixed code a pass.
		ScrollSettle twice(100);
		const auto pair = [](QRect a, QRect b) {
			QVector<CellImage> v;
			CellImage first, second;
			first.key = 1;
			first.cell_rect = a;
			second.key = 1;
			second.cell_rect = b;
			v.append(first);
			v.append(second);
			return v;
		};
		CHECK(twice.update(pair(QRect(0, 0, 4, 2), QRect(0, 4, 4, 2)), 0),
		      "one pixmap placed twice draws pixels on the first frame");
		CHECK(twice.update(pair(QRect(0, 0, 4, 2), QRect(0, 4, 4, 2)), 10)
		      && twice.update(pair(QRect(0, 0, 4, 2), QRect(0, 4, 4, 2)), 20)
		      && twice.update(pair(QRect(0, 4, 4, 2), QRect(0, 0, 4, 2)), 30),
		      "and goes on drawing them while neither copy moves, whichever"
		      " order the painter emits them in");
		// And the fix must not cost the policy its job: one of the two
		// really moving is still a scroll.
		CHECK(!twice.update(pair(QRect(0, 0, 4, 2), QRect(0, 5, 4, 2)), 40),
		      "while one of the two moving still degrades to the mosaic");

		// A COPY OF A PICTURE THAT IS ALREADY UP, which the rule above
		// states and this class did not keep. `arrive` asserts that a
		// second image appearing beside the first is not a scroll -- and
		// that is a second KEY. A second copy of the SAME key took the
		// other road: the rect set grew, the sets compared unequal, and a
		// list gaining one row of a repeated avatar degraded every copy of
		// it to the mosaic for the whole debounce.
		//
		// The two cases are one case to a viewer, and the comment on
		// update() says so in as many words: a placement that appeared or
		// vanished is a picture arriving or leaving, not a scroll. The
		// asymmetry was in the test for a move rather than in the rule.
		//
		// Both directions, because a copy leaving is the same question
		// mirrored and had the same answer wrong.
		ScrollSettle copies(100);
		const auto one = [](QRect a) {
			QVector<CellImage> v;
			CellImage c;
			c.key = 7;
			c.cell_rect = a;
			v.append(c);
			return v;
		};
		const auto both = [&pair](QRect a, QRect b) {
			QVector<CellImage> v = pair(a, b);
			for (CellImage &c : v) c.key = 7;
			return v;
		};
		CHECK(copies.update(one(QRect(0, 0, 4, 2)), 0),
		      "one copy of a picture draws pixels");
		const bool grew = copies.update(both(QRect(0, 0, 4, 2),
		                                     QRect(0, 4, 4, 2)), 10);
		const bool shrank = copies.update(one(QRect(0, 0, 4, 2)), 20);
		printf("info: a second copy of the same picture kept the pixels %d, "
		       "and losing it again %d\n", int(grew), int(shrank));
		CHECK(grew && shrank,
		      "and a second copy of it appearing is a picture arriving "
		      "rather than a scroll, as a second key already is -- as is "
		      "that copy going away again");

		// WHAT THE SETTLE STILL OWES THE SCREEN, which is what asks for the
		// frame that brings the pixels back. Every check above drives update()
		// by hand on the next frame, so not one of them can see that in a
		// running program there IS no next frame: the mosaic and the picture
		// occupy the same cells, a frame diff calls that empty, and the
		// scheduler drops it. debounce_ms() had no caller anywhere in the
		// tree -- the value was exposed for a wakeup nobody wrote.
		//
		// A RELATIONSHIP against update() rather than numbers: owed while
		// update() would refuse the pixels, and owed nothing from the frame
		// that draws them. The load-bearing conjunct is `due`, taken after the
		// debounce has expired with nothing having asked -- answering 0 there
		// reads as "nothing owed" and drops the one frame this exists to get,
		// so the picture never comes back at all.
		ScrollSettle owes(100);
		const bool owed_fresh = owes.pending_ms(0) == 0;
		owes.update(placed(1, QRect(0, 0, 4, 2)), 0);
		const bool owed_still = owes.pending_ms(10) == 0;
		owes.update(placed(1, QRect(0, 1, 4, 2)), 20);          // a move
		const int mid = owes.pending_ms(60);
		const int due = owes.pending_ms(120);
		const bool drew = owes.update(placed(1, QRect(0, 1, 4, 2)), 120);
		const int after = owes.pending_ms(130);
		printf("info: the settle owes a frame in %d ms mid-debounce, %d once it"
		       " is due, and %d after the frame that drew the pixels\n",
		       mid, due, after);
		CHECK(owed_fresh && owed_still && mid > 0 && mid <= owes.debounce_ms()
		      && due > 0 && drew && after == 0,
		      "the settle owes a frame from the move until the one that draws "
		      "the pixels, including after the debounce has expired with "
		      "nothing having asked for it");
	}

	// A DECRPM reply, ESC [ ? 1006 ; 1 $ y. The "$" is an intermediate byte,
	// not a final, so a parser that only accepts finals in 0x40..0x7e never
	// terminates the sequence. Probing whether the decoder survives one
	// BEFORE relying on the mode query that produces them.
	// queried_modes() must agree with the query it is derived from. This is
	// the defence for a fault that already happened: a per-probe report
	// carried its own list of modes, included 1002 -- which qtty SETS at
	// startup but never asks DECRQM about -- and therefore reported "silent"
	// for a question nobody sent. That was one edit from reaching a
	// terminal's author as their defect.
	{
		const QVector<int> modes = queried_modes();
		const QByteArray q = caps_query();
		// The count, independently: every DECRQM request ends "$p", so the
		// number of those is how many modes were asked about, arrived at
		// without walking the string the same way the function does. A
		// derivation that dropped entries would still return a plausible
		// list, and the report would be quietly narrower than the query.
		CHECK(!modes.isEmpty() && modes.size() == q.count("$p"),
		      "queried_modes() returns exactly as many modes as the query asks");
		bool all_present = true;
		for (int m : modes)
			all_present = all_present
			           && q.contains("\033[?" + QByteArray::number(m) + "$p");
		CHECK(all_present, "and every one of them is a mode the query names");
		// The specific fault, by name: a mode qtty sets but never queries
		// must not appear, or silence gets reported for it for ever.
		CHECK(!modes.contains(1002),
		      "and 1002, which is set but never asked about, is not among them");
	}

	// A paste carrying an ESCAPE, which is the case bracketed paste exists
	// for and which nothing had sent. Everything pasted between the brackets
	// is text, including bytes that look like a control sequence: a terminal
	// that decoded them would let anything a user pastes drive the
	// application, which is the whole reason the mode was invented.
	rec.clear();
	feeder.send("\033[200~a\033[Ab\033[201~");
	for (int i = 0; i < 50; ++i) QCoreApplication::processEvents();
	// Both halves. That the text arrived whole says the escape was kept; that
	// NO key arrived says it was not also acted on -- and the second is the
	// one that fails if the branch is missing, because then the paste is
	// three fragments and an Up key.
	CHECK(rec.pastes.size() == 1
	      && rec.pastes[0] == QStringLiteral("a\033[Ab"),
	      "an escape inside a paste is pasted, not obeyed");
	CHECK(rec.keys.isEmpty(), "and produces no keystroke of its own");

	rec.clear();
	feeder.send("\033[?1006;1$y");
	QCoreApplication::processEvents();
	feeder.send("\033[A");
	for (int i = 0; i < 50; ++i) QCoreApplication::processEvents();
	CHECK(rec.keys.size() == 1 && rec.keys[0].qt_key == Qt::Key_Up,
	      "a DECRPM reply does not stall the decoder");

	// The terminal going away. read() returns 0, and the backend turns that
	// into Ctrl+D rather than spinning on a descriptor that will never carry
	// anything again -- an EOF descriptor is permanently READABLE, so a
	// notifier over one fires for ever and a backend that merely returned
	// would burn a core doing nothing.
	{
		int eof_fds[2];
		if (::pipe(eof_fds) == 0) {
			const int keep0 = ::dup(0);
			::dup2(eof_fds[0], 0);
			::close(eof_fds[1]);              // nothing will ever be written
			rec.clear();
			for (int i = 0; i < 20; ++i) QCoreApplication::processEvents();
			// Restored before asserting, so that a failing CHECK's own
			// printf is not the thing that has to survive a broken stdin.
			::dup2(keep0, 0);
			::close(keep0);
			::close(eof_fds[0]);
			// ONCE, not once per turn of the loop. A descriptor at EOF
			// stays readable, so the notifier re-fired every time: measured
			// at twenty reports for twenty processEvents() before the EOF
			// path stopped listening. The router quits on the first, so the
			// loop usually ends before it shows -- but the sink method's
			// default does nothing, and a sink taking it would spin.
			CHECK(rec.lost == 1 && rec.keys.isEmpty(),
			      "a terminal that went away arrives once, on its own seam"
			      " rather than as a chord three other things also claim");
		} else {
			printf("FAIL: could not build the EOF pipe\n");
			++fails;
		}
	}

	// The gate that decides whether to WRITE at all, which is the half of
	// that lens this suite had not asked -- every check above asks what is
	// written. tty_out_ gates resume(), suspend() and the geometry query and
	// gates none of the frame output; nothing asserted either side of it.
	//
	// It matters most in suspend(). A terminal left in mouse-reporting mode
	// writes an escape burst into the user's shell on every click for the
	// rest of that shell's life, so the modes must go off -- and must never
	// have been set for a stream that is not a terminal, since then there is
	// nothing to reset and the bytes land in somebody's file.
	{
		int fds[2];
		int pm = -1, ps = -1;
		if (::pipe(fds) == 0 && ::openpty(&pm, &ps, nullptr, nullptr, nullptr) == 0) {
			const auto run_into = [&](int fd) {
				const int keep = ::dup(1);
				fflush(stdout);
				::dup2(fd, 1);
				{
					AnsiBackend b;
					Recorder r;
					b.set_event_sink(&r);
					b.resume();
					// A frame, between the two, because whether CONTENT is
					// gated on isatty(1) is a separate question from whether
					// CONTROL is -- and it is answered the other way. See
					// below.
					CellBuffer frame(4, 1);
					frame.text(0, 0, QStringLiteral("hi"));
					b.present(frame, QRegion(0, 0, 4, 1));
					// AND A TITLE, which is the one sequence here that
					// carries APPLICATION data rather than a mode. Its own
					// `if (!tty_out_) return;` was the half of this gate
					// nothing asked about: the checks below assert the
					// alternate screen and the mouse modes on both sides,
					// and a title written into a pipe is the same fault with
					// a filename in it.
					b.set_title(QStringLiteral("a named window"));
					b.suspend();
				}
				fflush(stdout);
				::dup2(keep, 1);
				::close(keep);
			};
			// The CONTROL, and the reason it is here rather than assumed:
			// "wrote nothing" is satisfied by a backend that writes nothing
			// ever, so the same two calls are made down a pty first.
			::fcntl(pm, F_SETFL, O_NONBLOCK);
			run_into(ps);
			QByteArray on_tty;
			{
				char b[4096];
				ssize_t n;
				while ((n = ::read(pm, b, sizeof(b))) > 0) on_tty.append(b, int(n));
			}
			run_into(fds[1]);
			::close(fds[1]);
			::fcntl(fds[0], F_SETFL, O_NONBLOCK);
			QByteArray on_pipe;
			{
				char b[4096];
				ssize_t n;
				while ((n = ::read(fds[0], b, sizeof(b))) > 0)
					on_pipe.append(b, int(n));
			}
			::close(fds[0]);
			::close(pm);
			::close(ps);
			CHECK(on_tty.contains("\033[?1049h") && on_tty.contains("\033[?1006h"),
			      "a terminal gets the alternate screen and the reporting modes");
			// EVERY MODE, NOT TWO OF THEM. This said "them all" and named
			// `?1006l` and `?1049l`, which is two of the seven the enter
			// sequence sets -- true by construction and silent about the
			// rest. Driven from the pairs now, so a mode that joins the
			// enter string and not the leave string fails here. 8.513.
			//
			// AND `?2026l`, WHICH WAS IN NEITHER. Synchronised output is
			// opened at the head of a frame and closed at its tail, in the
			// same byte array -- so no early return can leave it open, and
			// a signal arriving between the two halves reaching the
			// terminal can: stdio's flush of a large frame is not one
			// write(2), and leave_terminal() runs from a handler. The
			// frame's own comment calls the symptom "a terminal that stops
			// repainting, which is the worst failure this file has
			// available". The handler already pops the kitty keyboard mode
			// by hand because it is set outside the constant; this was the
			// other such mode and nothing undid it.
			struct Pair { const char *set; const char *unset; };
			const Pair modes[] = {
				{ "\033[?1049h", "\033[?1049l" },   // alternate screen
				{ "\033[?1006h", "\033[?1006l" },   // SGR mouse
				{ "\033[?1002h", "\033[?1002l" },   // mouse tracking
				{ "\033[?2004h", "\033[?2004l" },   // bracketed paste
				{ "\033[?1004h", "\033[?1004l" },   // focus reporting
				{ "\033[22;2t",  "\033[23;2t"  },   // the title stack
				{ "\033[?25l",   "\033[?25h"   },   // the cursor
				{ "\033[8l",     "\033[8h"     },   // BDSM: explicit, then implicit
			};
			QByteArray unpaired;
			for (const Pair &m : modes) {
				if (!on_tty.contains(m.set)) continue;   // not set, not owed
				if (on_tty.contains(m.unset)) continue;
				unpaired += QByteArray(m.set).replace("\033", "ESC") + " ";
			}
			CHECK(unpaired.isEmpty(),
			      unpaired.isEmpty()
			        ? "and every mode it set is switched off again, driven"
			          " from the pairs rather than from a sample of two"
			        : QByteArray("and every mode it set is switched off"
			                     " again -- left set: " + unpaired)
			              .constData());
			// Set as well as paired: the loop above skips a mode never set.
			CHECK(on_tty.contains("\033[8l") && !on_pipe.contains("\033[8l"),
			      "and a terminal is asked not to reorder bidirectional text,"
			      " qtty sending it in visual order already");
			CHECK(on_tty.contains("\033[?2026l"),
			      "including synchronised output, which a frame opens and"
			      " closes itself and which the restore string left to"
			      " whatever stopped the process mid-flush");
			CHECK(!on_pipe.contains("\033[?1049h") && !on_pipe.contains("\033[?1006h"),
			      "while a pipe is sent no mode it cannot be in");
			// Content is NOT gated, and that is a decision the tree already
			// took by building on it: `qtty-replay --ansi > corpus` drives
			// this backend with stdout redirected to a file, and the whole
			// point is the byte stream it captures -- doc/beerssh.md section
			// 4's parser corpus. Measured: 1683 bytes from a two-line script.
			// Gating present() would make that tool emit nothing.
			//
			// The line the tree draws is between a terminal's STATE and its
			// CONTENT. Setting modes on a stream that is not a terminal
			// changes something we do not own and cannot reset; writing the
			// frame is what was asked for, and `program | cat` wants it as
			// much as `program > recording` does.
			// The title, on both sides of the same gate.
			printf("info: the title sequence is %s on a terminal and %s in a"
			       " pipe\n",
			       on_tty.contains("\033]2;a named window") ? "present"
			                                                : "absent",
			       on_pipe.contains("a named window") ? "present" : "absent");
			CHECK(on_tty.contains("\033]2;a named window")
			      && !on_pipe.contains("a named window"),
			      "and a title is written to a terminal and not into a pipe,"
			      " an OSC with a filename in it being the one sequence here"
			      " that carries application data");
			CHECK(on_pipe.contains("hi") && !on_pipe.contains("\033[?1049h"),
			      "a pipe is written the frame and none of the modes");
		} else {
			printf("FAIL: could not build the tty/pipe pair\n");
			++fails;
		}
	}

	// -- type-ahead, which was being thrown away ------------------------------
	// A key pressed before a qtty program has drawn arrives in the same read
	// as the terminal's answers to the capability query, and collect_caps()
	// scanned that buffer for replies and dropped the rest. Measured on a
	// pseudo-terminal: a byte written before the child started never reached
	// the widget, while the same byte written 300 ms later did.
	//
	// Both directions, because a check that only looks for the byte would pass
	// against a decoder that invented one.
	{
		const QByteArray with = fatal_child(true, [] {
			Qtty::AnsiBackend backend;
			Recorder rec;
			backend.set_event_sink(&rec);       // this is what drains it
			QString got;
			for (const KeyEvent &k : rec.keys) got += k.text;
			fprintf(stderr, "\nTYPED[%s]\n", qPrintable(got));
			::_exit(0);
		}, QByteArrayLiteral("x"));
		CHECK(with.contains("TYPED[x]"),
		      "a key typed before the program drew is not thrown away");

		const QByteArray without = fatal_child(true, [] {
			Qtty::AnsiBackend backend;
			Recorder rec;
			backend.set_event_sink(&rec);
			QString got;
			for (const KeyEvent &k : rec.keys) got += k.text;
			fprintf(stderr, "\nTYPED[%s]\n", qPrintable(got));
			::_exit(0);
		});
		CHECK(without.contains("TYPED[]"),
		      "and nothing is invented when nothing was typed");

		// READ BEFORE THERE IS A WINDOW TO TAKE IT, half a reply at a time.
		// drive() shows the window and turns the loop before it sets the
		// sink. The pause is waited out by the loop reading, not by a sleep.
		int up[2] = {-1, -1};
		const bool told = ::pipe(up) == 0;
		const QByteArray early = fatal_child(true, [up] {
			Qtty::AnsiBackend backend;
			const ssize_t said = ::write(up[1], "u", 1);
			(void)said;
			QElapsedTimer since;
			since.start();
			const int long_enough =
			    qEnvironmentVariableIsEmpty("QTTY_UNDER_VALGRIND") ? 700 : 7000;
			while (since.elapsed() < long_enough) {
				QCoreApplication::processEvents();
				usleep(1000);
			}
			Recorder rec;
			backend.set_event_sink(&rec);
			QString got;
			for (const KeyEvent &k : rec.keys) got += k.text;
			fprintf(stderr, "\nTYPED[%s]\n", qPrintable(got));
			::_exit(0);
		}, QByteArray(), nullptr, nullptr, QByteArrayLiteral("hi"), 0,
		   told ? up : nullptr);
		for (int fd : up) if (fd >= 0) ::close(fd);
		CHECK(early.contains("TYPED[hi]"),
		      "nor a key read before there is a window to take it");

		// A REPLY THE WINDOW CLOSED ON IN THE MIDDLE is joined to its other
		// half when that comes, where the first half was dropped and the
		// second was typed into whatever had the focus. Cut at three places:
		// after the ESC alone, inside a CSI, and inside a DCS.
		int typed_wrong = 0;
		for (const auto &cut : { std::pair<const char *, const char *>
		         { "\033", "P1+r726570=2563\033\\" },
		         { "\033[?62;", "4c" },
		         { "\033P1+r72657", "0=2563\033\\" } }) {
			const QByteArray split = fatal_child(true, [] {
				Qtty::AnsiBackend backend;
				Recorder rec;
				backend.set_event_sink(&rec);
				QString got;
				for (int i = 0; i < 2000 && got != QLatin1String("q"); ++i) {
					QCoreApplication::processEvents();
					got.clear();
					for (const KeyEvent &k : rec.keys) got += k.text;
					usleep(1000);
				}
				fprintf(stderr, "\nTYPED[%s]\n", qPrintable(got));
				::_exit(0);
			}, QByteArray(cut.first), nullptr, nullptr,
			   QByteArray(cut.second) + "q", 200);
			if (split.contains("TYPED[q]")) continue;
			++typed_wrong;
			const int at = split.indexOf("TYPED[");
			printf("info: a reply cut after %d byte(s) -> %s\n",
			       int(qstrlen(cut.first)), at < 0 ? "no marker"
			       : split.mid(at, 40).toPercentEncoding("[] ").constData());
		}
		CHECK(typed_wrong == 0,
		      "a terminal's reply cut in two by the end of the query is not"
		      " typed into the program, and the key after it is");

		// THE KEYBOARD PROTOCOL, END TO END, which 8.270 said was not
		// asserted on the wire and named this fixture as what it would
		// take. The preload is the terminal's answer -- CSI ? 1 u for the
		// protocol and a DA1 reply as the fence collect_caps() waits for --
		// so the child's own probe reads it and the backend then decides
		// whether to push.
		{
			const QByteArray spoke = fatal_child(true, [] {
				{
					Qtty::AnsiBackend backend;
					// resume() is where the terminal is taken, and the
					// flags go out with the rest of the entry sequence.
					// Constructing alone probes and writes nothing.
					backend.resume();
					fprintf(stderr, "\nKBD[%d]\n",
					        int(backend.capabilities().keyboard_protocol));
					backend.suspend();
				}
				::_exit(0);
			}, QByteArrayLiteral("\033[?1u\033[?62;4c"));
			CHECK(spoke.contains("KBD[1]"),
			      "a terminal that answers CSI ? u is reported as speaking "
			      "the keyboard protocol");
			CHECK(spoke.contains("\033[>5u"),
			      "and qtty pushes the disambiguating flag onto its stack");
			// THE WHOLE LOOP ON A REAL TERMINAL: a handover asks for the
			// ground again, the answer arrives late, and the backend
			// publishes it. Every part of that is asserted somewhere already
			// and the JOIN is not, which matters because the two halves were
			// measured in different fixtures with different plumbing -- the
			// pty fixture reads the query off the wire, the Feeder drives
			// the arrival down a pipe -- while a real session does both
			// through one descriptor. A correct function is not a working
			// feature.
			//
			// The preload answers the startup query with a DARK ground and
			// the fence; the late write answers the handover's re-ask with a
			// LIGHT one, 400 ms in, which is past the probe window and past
			// the suspend and resume below.
			{
				const QByteArray loop = fatal_child(true, [] {
					{
						Qtty::AnsiBackend backend;
						Recorder rec;
						backend.set_event_sink(&rec);
						backend.resume();
						const QColor first =
						    backend.capabilities().background;
						backend.suspend();
						backend.resume();        // the handover re-asks
						for (int i = 0; i < 1500; ++i) {
							QCoreApplication::processEvents();
							if (backend.capabilities().background != first)
								break;
							usleep(1000);
						}
						const QColor now =
						    backend.capabilities().background;
						fprintf(stderr, "\nGROUND[%s->%s]\n",
						        qPrintable(first.name()),
						        qPrintable(now.name()));
						backend.suspend();
					}
					::_exit(0);
				}, QByteArrayLiteral("\033]11;rgb:1c1c/1c1c/1c1c\033\\"
				                    "\033[?62;4c"),
				   nullptr, nullptr,
				   QByteArrayLiteral("\033]11;rgb:f0f0/f0f0/f0f0\033\\"),
				   400);
				const int at = loop.indexOf("GROUND[");
				printf("info: a handover's re-ask on a real terminal -> %s,"
				       " asked again %d\n",
				       at < 0 ? "no marker" : loop.mid(at, 24).constData(),
				       int(loop.contains("\033]11;?")));
				CHECK(loop.contains("GROUND[#1c1c1c->#f0f0f0]"),
				      "a handover asks the terminal for its ground again and"
				      " the late answer reaches the published capabilities,"
				      " which is the whole loop on one descriptor rather"
				      " than its halves in two fixtures");
				CHECK(loop.contains("\033]11;?"),
				      "and the query really went out on the wire, so the"
				      " answer above was not volunteered");
			}

			// A REPLY THAT ARRIVES AFTER THE NEGOTIATION, which no fixture
			// here could stage until fatal_child() learned a timed write.
			// The preload is the FENCE alone, so collect_caps() returns on
			// it; the keyboard reply follows 300 ms later, well past the
			// 100 ms probe window, and reaches the backend the way every
			// other late reply does -- on stdin, through decode_one().
			//
			// The child has to stay alive for it and has to pump, since the
			// notifier is what delivers it. Whether a forked child of this
			// suite can turn the event loop at all is the thing being found
			// out here as much as the behaviour is: KBDLATE[0] with the
			// reply never seen would say the harness cannot stage this,
			// which is its own answer and is printed either way.
			{
				const QByteArray late = fatal_child(true, [] {
					{
						Qtty::AnsiBackend backend;
						Recorder rec;
						backend.set_event_sink(&rec);
						backend.resume();
						const bool early =
						    backend.capabilities().keyboard_protocol;
						for (int i = 0; i < 1500; ++i) {
							QCoreApplication::processEvents();
							if (backend.capabilities().keyboard_protocol) break;
							usleep(1000);
						}
						fprintf(stderr, "\nKBDLATE[early=%d,now=%d]\n",
						        int(early),
						        int(backend.capabilities().keyboard_protocol));
						backend.suspend();
					}
					::_exit(0);
				}, QByteArrayLiteral("\033[?62;4c"), nullptr, nullptr,
				   QByteArrayLiteral("\033[?1u"), 300);
				const int at = late.indexOf("KBDLATE[");
				printf("info: late keyboard reply -> %s, pushes >1u %d"
				       " <u %d\n",
				       at < 0 ? "no marker at all"
				              : late.mid(at, 26).constData(),
				       int(late.contains("\033[>5u")),
				       int(late.contains("\033[<u")));
				// THE CONTROL FIRST, and it is two things at once: that the
				// reply really was late -- not yet seen when resume()
				// returned -- and that it arrived at all, which is what
				// says the timed write and the child's pump both work.
				// Without it a push that never happened and a reply that
				// never came look identical.
				CHECK(late.contains("KBDLATE[early=0,now=1]"),
				      "a keyboard-protocol reply arriving after the"
				      " negotiation is not seen by it and is seen"
				      " afterwards");
				CHECK(late.contains("\033[>5u"),
				      "and the flags are pushed when it lands, which"
				      " neither the constructor nor a resume could do -- the"
				      " one reads a capability that was false and the other"
				      " a flag only the one sets");
				// AND POPPED, in that order, which is the half that would
				// do harm: flags left pushed are flags the next program in
				// that terminal inherits. The pop is leave_terminal()'s and
				// it reads the same `g_kbd_wanted` this sets, so pushing
				// without setting it would leave them on the terminal.
				CHECK(late.indexOf("\033[<u") > late.indexOf("\033[>5u"),
				      "and popped again afterwards, the pop reading the same"
				      " flag the late push sets");
			}

			// AND POPS IT, which is the half that could do harm if it were
			// missing: flags left pushed are flags the next program in that
			// terminal inherits.
			CHECK(spoke.indexOf("\033[<u") > spoke.indexOf("\033[>5u"),
			      "and pops it again afterwards, in that order");
			// THE CONTROL, and it is the half that matters: a terminal that
			// says nothing must be left alone. Pushing flags at one that
			// never answered would be this library setting a mode it cannot
			// pop correctly if the terminal half-implements it.
			const QByteArray silent = fatal_child(true, [] {
				{
					Qtty::AnsiBackend backend;
					backend.resume();
					fprintf(stderr, "\nKBD[%d]\n",
					        int(backend.capabilities().keyboard_protocol));
					backend.suspend();
				}
				::_exit(0);
			}, QByteArrayLiteral("\033[?62;4c"));
			CHECK(silent.contains("KBD[0]") && !silent.contains("\033[>5u"),
			      "and a terminal that answered the fence and not the "
			      "keyboard query is left alone");

			// MODIFYOTHERKEYS, the step below (8.805): set where XTQMODKEYS
			// is answered and the kitty protocol is not, put back on the
			// way out -- and not where kitty answered, which supersedes it.
			const QByteArray mok = fatal_child(true, [] {
				{
					Qtty::AnsiBackend backend;
					backend.resume();
					backend.suspend();
				}
				::_exit(0);
			}, QByteArrayLiteral("\033[>4;0m\033[?62;4c"));
			CHECK(mok.contains("\033[>4;2m") && !mok.contains("\033[>5u")
			          && mok.lastIndexOf("\033[>4m") > mok.indexOf("\033[>4;2m"),
			      "a terminal answering XTQMODKEYS and not the kitty query gets"
			      " modifyOtherKeys 2, and its own value back on the way out");
			CHECK(!spoke.contains("\033[>4;2m") && !silent.contains("\033[>4;2m"),
			      "while one speaking the kitty protocol, or answering neither,"
			      " is not given it");
		}

		// The deferral's CAP, which nothing had reached. The buffer holds 256
		// distinct messages and counts the rest, and a resize storm is
		// exactly when that fires -- section 6's contrast check warns per
		// cell, per frame. Coverage is what pointed here: the two lines that
		// drop and then report were the only ones in the handler that no run
		// had entered, and unlike the abort paths around them they are not an
		// instrument artefact. Nothing was exercising them.
		//
		// exit(0) rather than _exit(0), because the atexit flush is what
		// prints the report.
		int many_status = 0;
		const QByteArray many = fatal_child(false, [] {
			for (int i = 0; i < 300; ++i)
				qWarning("qtty-check: distinct message %d", i);
			::exit(0);
		}, QByteArray(), nullptr, &many_status);
		// PRINTED, because the three checks in this family all read a
		// child's captured bytes and every one of them reads as a failure
		// of the deferral when the child simply said nothing. Measured on
		// Qt 5 under xcb: all three went red together, which an empty
		// capture explains and a broken cap does not.
		printf("info: the 300-message child %s and said %d byte(s)%s\n",
		       how_it_left(many_status).constData(), int(many.size()),
		       many.isEmpty() ? " -- NOTHING, so the checks below are about"
		                        " the child rather than the cap" : "");
		// AND A CHILD THAT HAD TO BE KILLED IS NOT EVIDENCE ABOUT THE
		// DEFERRAL. These three read a forked child's captured bytes, and
		// they need that child to COMPLETE exit(3), because the atexit
		// flush is the thing under test and _exit(2) skipping it is the
		// control twenty lines down.
		//
		// A forked child whose parent holds X resources cannot complete
		// exit. Measured 2026-10-20 under xcb on a 1280x1024 Xvfb, with a
		// probe that forks after making and destroying twenty windows:
		//
		//     windows first   Qt 5.15.15        Qt 6.8.2
		//     no              exited 0, printed killed, printed
		//     yes             KILLED, SILENT    killed, printed
		//
		// So the child hangs in exit on BOTH versions once the parent has
		// touched the X server, and the suite has touched it thoroughly by
		// the time this runs. Qt 5 blocks BEFORE qtty's atexit flush and Qt
		// 6 blocks after it -- which is why Qt 6 passes here and Qt 5 does
		// not, and why Qt 6's pass is a race it happens to win rather than
		// evidence. Stepped over on the measured condition rather than on
		// the platform's name, so the offscreen arm -- which is what `make
		// check` runs, and where the child exits 0 -- still holds the
		// deferral to all three. 8.467 has the measurement and the one
		// option that would make them run anywhere: spawning a fresh helper
		// process instead of forking, which is a new build artefact and the
		// holder's to want.
		if (WIFSIGNALED(many_status)) {
			printf("SKIP: past its cap the deferral counts what it drops\n"
			       "      the child had to be killed, so its bytes say"
			       " nothing about the cap -- project.md 8.467\n");
			printf("SKIP: and keeps the first ones rather than the last\n"
			       "      the child had to be killed -- project.md 8.467\n");
		} else {
			CHECK_LOGGED(many.contains("further distinct message(s)"),
			      "past its cap the deferral counts what it drops");
			CHECK_LOGGED(many.contains("qtty-check: distinct message 0")
			      && !many.contains("qtty-check: distinct message 299"),
			      "and keeps the first ones rather than the last");
		}

		// Interleaved, which is the case the first version of this fix left
		// open: it kept only what arrived before the first ESC. Over a slow
		// link the reply window is at its longest and a key pressed then
		// lands BETWEEN the terminal's answers. The escape here stands in for
		// one of those answers; both plain bytes must survive it, and the
		// escape itself must not become a keystroke.
		const QByteArray split = fatal_child(true, [] {
			Qtty::AnsiBackend backend;
			Recorder rec;
			backend.set_event_sink(&rec);
			QString got;
			for (const KeyEvent &k : rec.keys) got += k.text;
			fprintf(stderr, "\nTYPED[%s]\n", qPrintable(got));
			::_exit(0);
		}, QByteArrayLiteral("x\033[Ay"));
		CHECK(split.contains("TYPED[xy]"),
		      "and keys on both sides of an escape survive it");
	}

	// -- a stop and a continue, end to end -----------------------------------
	// The block further down checks that a running backend ANSWERS SIGTSTP and
	// SIGCONT, and says plainly why it cannot raise the stop: "a suite that
	// suspends itself to make a point is a worse trade". That was true while
	// there was no way to run anything in another process. There is now -- the
	// fork fixture arrived for the fatal-message checks -- so the stop can be
	// raised where it costs nothing, and the EFFECT checked rather than the
	// disposition.
	//
	// The stream a correct run produces is enter, leave, enter, leave: taken
	// at construction, given back by the stop, taken again by the continue,
	// given back by suspend().
	{
		// Both signals are raised BY THE CHILD, so that both handlers run
		// wherever the suite does; the parent's job is to watch. The child
		// really does stop -- and it did not, before the handler was fixed:
		// qtty_stop_handler() looped, writing the leave sequence four hundred
		// times until this fixture killed it. That is what the check found,
		// and the first explanation offered for it was an orphaned process
		// group discarding the stop, which measurement then disproved.
		bool stopped = false;
		const QByteArray said = fatal_child(true, [] {
			Qtty::AnsiBackend backend;              // takes the terminal
			::raise(SIGTSTP);                       // must give it back
			::raise(SIGCONT);                       // and take it again
			backend.suspend();
			::_exit(0);
		}, QByteArray(), &stopped);
		const int leave = said.indexOf("\033[?1049l");
		const int again = leave < 0 ? -1 : said.indexOf("\033[?1049h", leave);
		// Valgrind emulates signal delivery and does not hand the default
		// stop action through, so under it the child never appears stopped
		// however long the parent waits -- raising the fixture's patience to
		// a minute changed nothing. The two assertions below are about what
		// the HANDLERS wrote and are unaffected, which is why only this one
		// stands down. Skipped with the reason printed, the way
		// suite_budget's wall-clock ceiling is.
		//
		// The second reason is the KERNEL's, and it is measured rather than
		// assumed. POSIX requires a stop signal sent to an ORPHANED process
		// group to be discarded, and a group is orphaned when no member has
		// a parent in a different group within the same session. Running the
		// suite on a pseudo-terminal -- under `script`, which is the only way
		// to exercise the tty paths at all -- makes it a session leader, so
		// its children's group IS the session's leading group and nothing can
		// be outside it. Measured with a standalone fork, the same program
		// twice:
		//
		//     no pty      pgrp 11042  sid 10954   parent saw STOPPED
		//     under script pgrp 11077 sid 11077   stop discarded
		//
		// So `getsid(0) == getpgrp()` is the condition, and it is exact
		// rather than a heuristic: it says this process group is the
		// session's own, which is precisely when POSIX orphans it.
		//
		// The comment above records that an orphaned group was offered as an
		// explanation once and disproved. That was disproved for the ordinary
		// run, where it is genuinely not the cause, and it is the cause here
		// -- which is why the condition is tested rather than assumed either
		// way.
		if (!qEnvironmentVariableIsEmpty("QTTY_UNDER_VALGRIND")) {
			printf("SKIP: valgrind does not deliver the default stop action,"
			       " so the stop itself is not observable here\n");
		} else if (::getsid(0) == ::getpgrp()) {
			printf("SKIP: this process group is the session's own, so the"
			       " kernel discards a stop sent to it\n");
		} else {
			CHECK(stopped,
			      "a stop signal stops a program that owns the terminal");
		}
		CHECK(leave >= 0, "and the alternate screen is given back as it stops");
		CHECK(again > leave, "and a continue takes it again");
	}

	// -- what a dying program says, and who hears it -------------------------
	// A fatal message is the last thing a process says, and it was held back
	// like any other. Measured before the fix, with stderr on a
	// pseudo-terminal: a program whose font cannot carry the grid printed
	// NOTHING and exited 134, and one that died with a frame up left 2746
	// bytes of screen with no sentence in them. Both are one fault -- qFatal()
	// aborts as soon as the handler returns, so a message the handler holds is
	// a message nobody will ever read.
	{
		const QByteArray said = fatal_child(false, [] {
			qWarning("qtty-check: this one was held back");
			qFatal("qtty-check: the last words");
		});
		CHECK(said.contains("qtty-check: the last words"),
		      "a fatal message reaches a terminal rather than being held");
		CHECK_LOGGED(said.contains("qtty-check: this one was held back"),
		      "and takes what was held before it out with it");

		// The control, and it is the half that keeps the fix honest: a handler
		// that simply stopped deferring anything would pass both checks above.
		const QByteArray quiet = fatal_child(false, [] {
			qWarning("qtty-check: this one was held back");
			::_exit(0);
		});
		CHECK(!quiet.contains("qtty-check: this one was held back"),
		      "while an ordinary warning is still kept off the screen");

		// ...until the program ends, which is the other end the deferral was
		// missing. A program that never takes a screen never calls suspend(),
		// so nothing flushed: setup(), a warning, and a return from main
		// printed nothing at all. The control above still holds because
		// _exit(2) skips atexit handlers, which is exactly the difference
		// between the two.
		int at_exit_status = 0;
		const QByteArray at_exit = fatal_child(false, [] {
			qWarning("qtty-check: this one was held back");
			::exit(0);
		}, QByteArray(), nullptr, &at_exit_status);
		printf("info: the exit(0) child %s and said %d byte(s), the"
		       " _exit(0) one %d\n", how_it_left(at_exit_status).constData(),
		       int(at_exit.size()), int(quiet.size()));
		// Same precondition as the cap above, and for the same reason: this
		// is the check that the atexit end exists at all, so a child that
		// never finished exiting cannot answer it.
		if (WIFSIGNALED(at_exit_status)) {
			printf("SKIP: and is said when the program ends, rather than"
			       " dropped\n      the child had to be killed before it"
			       " finished exiting -- project.md 8.467\n");
		} else {
			CHECK_LOGGED(at_exit.contains("qtty-check: this one was held back"),
			      "and is said when the program ends, rather than dropped");
		}
	}
	{
		// With a frame up the screen has to go back FIRST. A message printed
		// onto the alternate screen dies with it: the SIGABRT that follows
		// runs qtty_fatal_handler(), which leaves the alternate screen and
		// takes the sentence with it. That is what 2746 bytes and no sentence
		// were.
		// The frame is PRESENTED rather than run through exec(), and that is
		// not a simplification -- it is what makes this check able to run at
		// all. Under xcb the first version killed the whole suite: a forked
		// child inherits the X connection, and one that creates widgets makes
		// requests on the parent's socket. Measured on a virtual display,
		//
		//     qt.qpa.xcb: xcb_shm_create_segment() failed for size 60800
		//     The X11 connection broke (error 7). Did the X11 server die?
		//
		// and the two suites after this one never ran. A frame on the
		// terminal needs a backend and a CellBuffer; it does not need a
		// widget, and the widget was the only thing reaching for a display.
		const QByteArray said = fatal_child(true, [] {
			Qtty::AnsiBackend backend;
			Qtty::CellBuffer frame(20, 5);
			frame.text(0, 0, QStringLiteral("a frame is on the screen"));
			backend.present(frame, QRegion());
			qFatal("qtty-check: the last words");
		});
		const int words = said.indexOf("qtty-check: the last words");
		const int leave = said.lastIndexOf("\033[?1049l");
		CHECK(words >= 0,
		      "a fatal message reaches a terminal that has a frame on it");
		CHECK(leave >= 0 && words > leave,
		      "and arrives after the alternate screen was given back");
	}
	{
		// The same thing through the seam an application drives ITSELF.
		// backend.h supports a custom frame loop, and while the owner was
		// registered by exec() that application was the one case left out:
		// exec() was the only thing that knew who had the screen, so a
		// program driving a backend directly printed its last words onto a
		// frame about to be torn down. resume() and suspend() are where that
		// actually changes, and they say so now (terminal_owner.h).
		//
		// No exec() here, and no widget: the backend is taken and the process
		// dies, which is the whole of the case.
		const QByteArray said = fatal_child(true, [] {
			Qtty::AnsiBackend backend;          // its constructor resumes
			qFatal("qtty-check: the last words");
		});
		const int words = said.indexOf("qtty-check: the last words");
		const int leave = said.lastIndexOf("\033[?1049l");
		CHECK(words >= 0 && leave >= 0 && words > leave,
		      "and so does one from a frame loop the application drives");
	}

	{
		// The emergency restore with a SECOND backend created and destroyed
		// first, which is the case the check above cannot reach. It is what
		// puts the terminal back when the process is KILLED -- suspend()
		// never runs then -- and it was armed and disarmed per instance
		// while the thing it guards is the process's one terminal. So an
		// inner backend going out of scope disarmed it while the outer one
		// was still drawing, and a crash after that left the user raw and on
		// the alternate screen with nothing to put them back: the exact
		// damage the mechanism exists to prevent, removed by the object that
		// was not using it.
		//
		// Found beside the handler release rather than by looking for it --
		// same shape, same function, four lines apart, and the fix for one
		// did not cover the other.
		const QByteArray nested = fatal_child(true, [] {
			Qtty::AnsiBackend outer;         // its constructor resumes
			{ Qtty::AnsiBackend inner; }     // and this one suspends on the way out
			qFatal("qtty-check: after the inner one went");
		});
		// TWO leaves, and the message after both. The first leave is the
		// inner backend's own suspend and is present however broken the
		// crash path is, so asserting on it alone is satisfied by a crash
		// path that never ran; the second is the emergency restore. And the
		// message must come last, which is what says the fatal handler found
		// a backend to suspend rather than printing onto a live frame.
		//
		// Three measurements, each a different fault:
		//
		//   as it stands            646 bytes, 2 leaves at 544 and 594,
		//                           words at 608
		//   disarm per instance     596 bytes, 1 leave -- the emergency
		//                           restore was switched off by the inner
		//                           backend and never ran
		//   owner as one pointer    646 bytes, 2 leaves at 544 and 632,
		//                           words at 558 -- the handler had nobody
		//                           to suspend, so the message went onto the
		//                           frame and the restore arrived after it
		//                           from the SIGABRT path
		//
		// The ORDER catches the owner stack. It does NOT catch the disarm,
		// and the first version of this comment claimed it did -- measured
		// wrong within minutes of being written. Once the handler can find
		// the outer backend it suspends it, and THAT writes the second
		// leave, so the emergency restore being switched off changes nothing
		// observable here. The two mechanisms overlap on this path; the
		// check below reaches the one where they do not.
		const int nwords = nested.indexOf("qtty-check: after the inner one went");
		const int nleaves = int(nested.count("\033[?1049l"));
		const int nlast = nested.lastIndexOf("\033[?1049l");
		CHECK(nwords >= 0 && nleaves >= 2 && nwords > nlast,
		      "and a crash after an inner backend closed restores before it"
		      " speaks");
	}

	{
		// The emergency restore ON ITS OWN, which needs a signal the Qt
		// message handler never sees. qFatal goes through that handler, and
		// the handler suspends the backend -- so it restores the terminal
		// whether or not g_restore is armed, which is exactly why the check
		// above stopped discriminating the disarm once the owner stack
		// landed. A raw SIGSEGV reaches qtty_signal_restore and nothing
		// else, so here g_restore is the only thing that can give the
		// screen back.
		//
		// Nested, because the fault is an inner backend disarming it for an
		// outer one that is still drawing.
		const QByteArray killed = fatal_child(true, [] {
			Qtty::AnsiBackend outer;         // its constructor resumes
			{ Qtty::AnsiBackend inner; }     // and this one suspends on the way out
			::raise(SIGSEGV);
		});
		// Two leaves: the inner backend's own suspend, then the emergency
		// restore. One means the restore never ran. Paired with the first,
		// because a child that died before taking the screen writes neither
		// and would satisfy a bare "the second is missing" test.
		const int kleaves = int(killed.count("\033[?1049l"));
		CHECK(killed.contains("\033[?1049h") && kleaves >= 2,
		      "and a signal the message handler never sees is restored by"
		      " the emergency path");
		const QByteArray left = fatal_child(true, [] {
			Qtty::AnsiBackend backend;
			::exit(3);
		});
		CHECK(left.contains("\033[?1049h") && left.count("\033[?1049l") == 1,
		      "and a program that calls exit() with its screen up gives the"
		      " terminal back, once");
	}

	// A CONTROL CHARACTER ON THE WIRE, THROUGH THE WRITERS THE RULE DID NOT
	// COVER. control_chars.h said "every public write path" applied it and
	// named three -- put_cluster(), text() and set_glyph() -- which are ONE
	// path, the latter two calling the first. The writers it left out are the
	// two that take a value: fill(), which copied a Cell verbatim, and the
	// mutable at() reference, whose writes are not a set anybody can
	// enumerate -- which is why no list of entry points could have been
	// complete. And put_cluster() itself read glyph.at(0) alone, so a control
	// behind an ordinary base went through the guard.
	//
	// Measured on a pty before the fix, as BYTES rather than as a predicate,
	// which is the only reason the fourth of them was believed:
	//
	//     1b 5b 48 1b 5b 30 6d 1b c2 9b e2 80 a8 61 c2 9b 20 ...
	//                          ^^ ^^^^^ ^^^^^^^^    ^^^^^
	//                         ESC  C1 CSI  U+2028     CSI after 'a'
	//
	// U+009B IS CSI, so the bytes after it are read as its parameters and the
	// rest of the row configures the terminal instead of appearing on it --
	// the escape injection 8.510 fixed for a window title, reached through a
	// cell instead. 8.578.
	//
	// ASSERTED AS BYTES AND IN BOTH DIRECTIONS. "No ESC in the frame" cannot
	// be the check: the backend's own cursor home and SGR reset are escapes,
	// and an indicator looking for \033[H followed by ESC matches the SGR
	// introducer whether the defect is there or not -- it reported 1 before
	// the fix and 1 after, discriminating nothing. So each control is named,
	// and the row's SHAPE is asserted beside their absence: each becomes
	// exactly one space and the cluster keeps its base, because stripping a
	// glyph outright would move every later cell one column left -- a
	// corrupted frame in place of a corrupted character.
	//
	// LAST IN THIS SUITE AND ON ITS OWN PTY, for the reason the keyboard
	// block in suite_exec() gives. Written first between the resize
	// checks, it made "a terminal reporting zero rows is refused" stop
	// RUNNING rather than failing -- 2441 where 2442 was due, no FAIL line
	// anywhere -- and moving it here fixed that.
	//
	// WHY is NOT established, and the three comfortable answers are
	// disproved rather than untested. Each was put back at that exact
	// position on its own: a bare `{ AnsiBackend probe; }`, the
	// fflush-and-dup2 pair with no backend, and the pty drain loop. All
	// three left the check running and the suite at 422 PASS. What is
	// untested is the combination, and present() through a second backend
	// on a live fixture's pty is the remaining suspect. Do not reinstate
	// that placement on the strength of the probes passing.
	//
	// count-check caught both disappearances and nothing else would have,
	// which is the second and third time that sentence has been needed in
	// this file.
	{
		int cw_m = -1, cw_s = -1;
		if (::openpty(&cw_m, &cw_s, nullptr, nullptr, nullptr) != 0) {
			printf("FAIL: no pty for the control-character check\n");
			++fails;
		} else {
			::fcntl(cw_m, F_SETFL, O_NONBLOCK);
			const QByteArray cw_term = qgetenv("TERM");
			const QByteArray cw_tmux = qgetenv("TMUX");
			qputenv("TERM", "xterm-kitty");
			qunsetenv("TMUX");
			const int cw_in = ::dup(0), cw_out = ::dup(1);
			QByteArray wire;
			{
				// FLUSHED BEFORE THE REDIRECT, not only after it. stdout is
				// buffered, so anything printed earlier and not yet written goes
				// out on the NEXT flush -- and with fd 1 pointed at the pty by
				// then, that is into the frame bytes, where the drain below throws
				// it away. Measured: the emergency-path check just above this one
				// stopped appearing, 2443 where 2444 was due, with no FAIL line --
				// its PASS had been written into the pty. Same disappearance the
				// keyboard block in suite_exec() records, reached from the other
				// side: that one restored too late, this one redirected too early.
				fflush(stdout);
				::dup2(cw_s, 0);
				::dup2(cw_s, 1);
				AnsiBackend cb;
				CellBuffer f(8, 2);
				f.at(0, 0).ch = QStringLiteral("\033");     // the raw reference
				f.at(1, 0).ch = QString(QChar(0x9b));       // C1 CSI
				f.at(2, 0).ch = QString(QChar(0x2028));    // LINE SEPARATOR
				QString late = QStringLiteral("a");         // past the old guard
				late.append(QChar(0x9b));
				f.put_cluster(3, 0, late, Color(), Color(), Attrs());
				Cell bell;
				bell.ch = QStringLiteral("\a");             // and through fill()
				f.fill(QRect(0, 1, 4, 1), bell);
				char drain[8192];
				while (::read(cw_m, drain, sizeof(drain)) > 0) { }
				cb.present(f, QRegion());
				for (int spin = 0; spin < 64; ++spin) {
					const ssize_t n = ::read(cw_m, drain, sizeof(drain));
					if (n <= 0) break;
					wire.append(drain, int(n));
				}
			}
			// RESTORED OUTSIDE THE SCOPE ABOVE, because the backend's destructor
			// writes its teardown to fd 1 and that has to be the pty.
			fflush(stdout);
			::dup2(cw_out, 1);
			::dup2(cw_in, 0);
			const bool none = !wire.contains(QByteArray("\xc2\x9b"))
			                  && !wire.contains(QByteArray("\xe2\x80\xa8"))
			                  && !wire.contains('\a');
			const bool shape = wire.contains(QByteArray("   a"));
			printf("info: cell wire %d byte(s), controls gone %d, shape %d\n",
			       int(wire.size()), int(none), int(shape));
			CHECK(none,
			      "a control character written through fill(), through the mutable"
			      " at() reference, or behind a base in a cluster does not reach"
			      " the wire as itself");
			CHECK(shape,
			      "and each becomes exactly one space with the cluster's own base"
			      " kept, so the row's remaining cells do not shift");
			::close(cw_in);
			::close(cw_out);
			::close(cw_m);
			::close(cw_s);
			if (cw_term.isEmpty()) qunsetenv("TERM");
			else qputenv("TERM", cw_term);
			if (!cw_tmux.isEmpty()) qputenv("TMUX", cw_tmux);
		}
	}

	// How far behind the terminal is (8.857): a frame ends in a status request
	// where the terminal answers at all, and one still unanswered long after
	// the usual says so. The same pty tells of the pointer's moves.
	{
		int pm = -1, ps = -1;
		if (::openpty(&pm, &ps, nullptr, nullptr, nullptr) != 0) {
			printf("FAIL: no pty for the congestion check\n");
			++fails;
		} else {
			::fcntl(pm, F_SETFL, O_NONBLOCK);
			const int p_in = ::dup(0), p_out = ::dup(1);
			const auto say = [&](const char *bytes) {
				const ssize_t n = ::write(pm, bytes, strlen(bytes));
				(void)n;
			};
			const auto turn = [] {
				for (int i = 0; i < 10; ++i)
					QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
			};
			const auto hear = [&] {
				QByteArray got;
				char buf[8192];
				for (ssize_t n; (n = ::read(pm, buf, sizeof buf)) > 0; )
					got.append(buf, int(n));
				return got;
			};
			bool first = false, at_once = false, late = false, caught_up = false,
			     keyless = false, severe = false;
			int moves = -1, order = -1;
			QByteArray on, off, left;
			{
				say("\033[?62;22c");
				fflush(stdout);
				::dup2(ps, 0);
				::dup2(ps, 1);
				AnsiBackend pb;
				Recorder rec;
				pb.set_event_sink(&rec);
				CellBuffer f(20, 6);
				const auto draw = [&](const char *text) {
					f.text(0, 0, QString::fromLatin1(text));
					hear();
					pb.present(f, QRegion());
					return hear();
				};
				first = draw("one").endsWith("\033[5n");
				QThread::msleep(200);
				first = first && pb.behind_ms() == 0;    // it may never answer
				say("\033[0n");
				turn();
				QThread::msleep(120);
				draw("two");
				at_once = pb.behind_ms() == 0;
				// As long as it takes: the usual is measured, and on a loaded
				// machine it is long.
				for (int i = 0; i < 6 && !late; ++i) {
					QThread::msleep(250);
					late = pb.behind_ms() > 0;
				}
				// Moves waiting to be read are not the answer.
				say("\033[<35;7;1M");
				turn();
				say("\033[<35;8;1M");
				late = late && pb.behind_ms() > 0;
				turn();
				say("\033[0n");
				turn();
				caught_up = pb.behind_ms() == 0;
				keyless = rec.keys.isEmpty();
				pb.set_pointer_motion(true);
				on = hear();
				rec.mice.clear();
				say("\033[<35;2;1M\033[<35;3;1M\033[<35;4;1M");
				turn();
				moves = int(rec.mice.size());
				rec.mice.clear();
				say("\033[<35;5;1M\033[<0;5;1M\033[<0;5;1m");
				turn();
				order = rec.mice.size() == 3 && rec.mice[0].motion
				     && rec.mice[1].press && rec.mice[2].release;
				pb.set_pointer_motion(false);
				off = hear();
				QMessageBox mb(QMessageBox::Warning, QString(),
				               QStringLiteral("text"));
				CellImage ci;
				ci.cell_rect = QRect(0, 2, 4, 2);
				ci.pixmap = mb.style()->standardIcon(
				    QStyle::SP_MessageBoxWarning, nullptr, &mb).pixmap(38, 38);
				ci.key = quint64(ci.pixmap.cacheKey());
				f.images = {ci};
				const QByteArray shown = draw("");
				severe = shown.contains("[!]") && !shown.contains("\xe2\x96\x80");
				pb.set_pointer_motion(true);
				hear();
				pb.suspend();
				left = hear();
				pb.set_pointer_motion(false);
			}
			hear();
			fflush(stdout);
			::dup2(p_out, 1);
			::dup2(p_in, 0);
			::close(p_in);
			::close(p_out);
			::close(pm);
			::close(ps);
			CHECK(first && at_once && late && caught_up && keyless,
			      "a terminal that has not answered long after it usually does"
			      " is behind, until it answers, and the answer is no key");
			CHECK(on == "\033[?1003h" && off == "\033[?1003l\033[?1002h"
			      && left.contains("\033[?1003l"),
			      "the pointer's moves are asked for and given up again, with"
			      " presses still reported, and not left on");
			CHECK(moves == 1 && order == 1,
			      "of moves that arrive together the last is delivered, and"
			      " before the press that follows it");
			CHECK(severe, "a warning's icon is a character where there are no"
			      " pictures");
		}
	}

	// The same on a link that takes 800 ms to answer, which the startup query
	// learns: an answer that comes after it was given up is not that link's
	// speed, a stop and a continue leave no question open, and a key typed
	// after the pointer moved is delivered after the move.
	{
		int pm = -1, ps = -1;
		if (::openpty(&pm, &ps, nullptr, nullptr, nullptr) != 0) {
			printf("FAIL: no pty for the late answer check\n");
			++fails;
		} else {
			::fcntl(pm, F_SETFL, O_NONBLOCK);
			const int p_in = ::dup(0), p_out = ::dup(1);
			const QByteArray was = qgetenv("QTTY_PROBE_MS");
			qputenv("QTTY_PROBE_MS", "10000");
			const auto say = [&](const char *bytes) {
				const ssize_t n = ::write(pm, bytes, strlen(bytes));
				(void)n;
			};
			const auto turn = [] {
				for (int i = 0; i < 10; ++i)
					QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
			};
			struct Order : Recorder {
				QString said;
				void on_key(const KeyEvent &k) override {
					said += k.text.isEmpty() ? QStringLiteral("K") : k.text;
				}
				void on_mouse(const MouseEvent &) override {
					said += QStringLiteral("m");
				}
			} rec;
			bool asked = false, still_far = false, open = false, closed = false;
			bool learns = false, ahead = false;
			QString handed;
			QStringList order;
			{
				fflush(stdout);
				::dup2(ps, 0);
				::dup2(ps, 1);
				std::thread far([&] {
					std::this_thread::sleep_for(std::chrono::milliseconds(800));
					say("\033[?62;22c");
				});
				AnsiBackend pb;
				far.join();
				pb.set_event_sink(&rec);
				CellBuffer f(20, 6);
				int shade = 0;
				const auto draw = [&] {
					f.text(0, 0, QString::number(++shade));
					char buf[8192];
					QByteArray got;
					while (::read(pm, buf, sizeof buf) > 0) { }
					pb.present(f, QRegion());
					for (ssize_t n; (n = ::read(pm, buf, sizeof buf)) > 0; )
						got.append(buf, int(n));
					return got.endsWith("\033[5n");
				};
				asked = draw();
				QThread::msleep(800);
				say("\033[0n");
				turn();
				asked = asked && draw();
				QThread::msleep(3100);           // past the two seconds and it
				asked = asked && draw();         // given up, and asked again
				say("\033[0n");                  // the one given up
				turn();
				QThread::msleep(150);
				say("\033[0n");                  // and the one after it
				turn();
				asked = asked && draw();
				QThread::msleep(250);
				still_far = pb.behind_ms() == 0;
				QThread::msleep(1000);
				open = pb.behind_ms() > 0;
				::raise(SIGCONT);
				turn();
				closed = pb.behind_ms() == 0;
				QThread::msleep(1700);           // it can no longer come
				learns = draw();
				say("\033[0n");                  // and the link is a quick one
				turn();
				QThread::msleep(100);
				learns = learns && draw();
				QThread::msleep(300);
				learns = learns && pb.behind_ms() > 0;
				say("\033[0n");
				turn();
				rec.said.clear();
				for (const char *key : {"x", "\r", "\033OP", "\033y",
				                        "\303\251"}) {
					say((QByteArray("\033[<35;2;1M") + key).constData());
					turn();
					order += rec.said;
					rec.said.clear();
				}
				// Handed over with a question open, and keys typed on both
				// sides of its answer.
				QThread::msleep(110);
				ahead = draw();
				say("k\033[0nz");
				pb.suspend();
				struct pollfd in = {ps, POLLIN, 0};
				char after[8] = "";
				if (::poll(&in, 1, 200) > 0) {
					const ssize_t n = ::read(ps, after, sizeof after - 1);
					(void)n;
				}
				pb.resume();
				turn();
				handed = QStringLiteral("asked %1, \"%2\" left, \"%3\" delivered")
				             .arg(int(ahead)).arg(QLatin1String(after), rec.said);
			}
			char buf[8192];
			while (::read(pm, buf, sizeof buf) > 0) { }
			fflush(stdout);
			::dup2(p_out, 1);
			::dup2(p_in, 0);
			::close(p_in);
			::close(p_out);
			::close(pm);
			::close(ps);
			if (was.isNull()) qunsetenv("QTTY_PROBE_MS");
			else              qputenv("QTTY_PROBE_MS", was);
			printf("info: asked %d, far %d, open %d, closed %d, learns %d,"
			       " order \"%s\"\n", asked, still_far, open, closed, learns,
			       qPrintable(order.join(QLatin1Char(' '))));
			CHECK(asked && still_far,
			      "an answer that comes after it was given up does not make a"
			      " far terminal a near one, and so one that is behind");
			CHECK(open && closed,
			      "a question open when the program was stopped is not waited for"
			      " when it goes on");
			CHECK(learns, "and once its answer can no longer come, how long an"
			      " answer takes is learned again");
			CHECK(order == QStringList({"mx", "mK", "mK", "my",
			                            QString("m") + QChar(0xe9)}),
			      "a key typed after the pointer moved is delivered after the"
			      " move, however it is spelled");
			printf("info: %s\n", qPrintable(handed));
			CHECK(handed == QLatin1String("asked 1, \"z\" left, \"k\" delivered"),
			      "a key typed before the terminal is handed over is the"
			      " program's when it comes back, and one after it the"
			      " next program's");
		}
	}

	// A dialog that closes while the terminal is still answering what it was
	// asked at the start, and the window that has the terminal after it.
	{
		int pm = -1, ps = -1;
		if (::openpty(&pm, &ps, nullptr, nullptr, nullptr) != 0) {
			printf("FAIL: no pty for the late answer check\n");
			++fails;
		} else {
			fflush(stdout);
			const int p_in = ::dup(0), p_out = ::dup(1);
			::dup2(ps, 0);
			::dup2(ps, 1);
			::fcntl(pm, F_SETFL, O_NONBLOCK);
			const QByteArray was = qgetenv("QTTY_PROBE_MS");
			struct Typed : Recorder {
				QString said;
				void on_key(const KeyEvent &k) override {
					said += k.text.isEmpty() ? QString::number(k.qt_key) : k.text;
				}
			} typed;
			const auto say = [&](const char *bytes) {
				const ssize_t n = ::write(pm, bytes, strlen(bytes));
				(void)n;
			};
			bool waited = false;
			{
				qputenv("QTTY_PROBE_MS", "1");
				AnsiBackend dialog;
				dialog.set_event_sink(&typed);
				say("\033P1+r726570=2570");     // half of an answer
				QCoreApplication::processEvents();
				std::thread far([&] {
					std::this_thread::sleep_for(std::chrono::milliseconds(60));
					say("31\033\\\033]4;4;rgb:0d0d/7373/cccc\033\\");
					std::this_thread::sleep_for(std::chrono::milliseconds(60));
					say("a\033[?62;cb");
				});
				dialog.suspend();
				far.join();
				struct pollfd in = {ps, POLLIN, 0};
				char next = 0;
				waited = ::poll(&in, 1, 200) > 0 && ::read(ps, &next, 1) == 1
				         && next == 'b';
			}
			{
				AnsiBackend window;
				window.set_event_sink(&typed);
				say("c");
				QElapsedTimer t;
				for (t.start(); t.elapsed() < 2000 && !typed.said.contains('c');)
					QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
			}
			char buf[8192];
			while (::read(pm, buf, sizeof buf) > 0) { }
			fflush(stdout);
			::dup2(p_out, 1);
			::dup2(p_in, 0);
			::close(p_in);
			::close(p_out);
			::close(pm);
			::close(ps);
			if (was.isNull()) qunsetenv("QTTY_PROBE_MS");
			else              qputenv("QTTY_PROBE_MS", was);
			printf("info: the window after the dialog was typed \"%s\"\n",
			       qPrintable(typed.said));
			CHECK(waited, "a terminal given back while it is answering the first"
			      " question is waited for, and what is typed after that is left");
			CHECK(typed.said == QLatin1String("ac"),
			      "and the next window has what was typed meanwhile, and none of"
			      " the answer");
		}
	}

	// A handover that was over before a backend was made is none of its own.
	{
		int pm = -1, ps = -1;
		if (::openpty(&pm, &ps, nullptr, nullptr, nullptr) != 0) {
			printf("FAIL: no pty for the handover check\n");
			++fails;
		} else {
			fflush(stdout);
			const int p_in = ::dup(0), p_out = ::dup(1);
			::dup2(ps, 0);
			::dup2(ps, 1);
			int own = -1, not_own = -1;
			const auto told = [](AnsiBackend &b, int signal) {
				::raise(signal);
				for (int i = 0; i < 10; ++i)
					QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
				return b.handovers();
			};
			{
				AnsiBackend earlier;
				own = told(earlier, SIGCONT);
			}
			{
				AnsiBackend later;
				not_own = told(later, SIGWINCH);
			}
			fflush(stdout);
			::dup2(p_out, 1);
			::dup2(p_in, 0);
			::close(p_in);
			::close(p_out);
			::close(pm);
			::close(ps);
			printf("info: handovers told to the backend there was: %d, and to the"
			       " next: %d\n", own, not_own);
			CHECK(own == 1 && not_own == 0,
			      "a backend made after a handover elsewhere in the process"
			      " does not take it for its own");
		}
	}

	// Pacing by the answers (8.813): a terminal that answered the graphics
	// query answers each picture once it has it, so pictures go out without
	// q=2, and while two are unanswered a new one is held -- the last one at
	// those cells placed again -- rather than queued. A pty of its own, and
	// one backend on it: the answer is read through the event loop, and a
	// second live backend on the same descriptor would block reading it.
	{
		int pm = -1, ps = -1;
		if (::openpty(&pm, &ps, nullptr, nullptr, nullptr) != 0) {
			printf("FAIL: no pty for the pacing check\n");
			++fails;
		} else {
			::fcntl(pm, F_SETFL, O_NONBLOCK);
			const QByteArray p_term = qgetenv("TERM");
			const QByteArray p_tmux = qgetenv("TMUX");
			const QByteArray p_gfx = qgetenv("QTTY_GRAPHICS");
			qputenv("TERM", "xterm-kitty");
			qunsetenv("TMUX");
			qputenv("QTTY_GRAPHICS", "kitty");
			const int p_in = ::dup(0), p_out = ::dup(1);
			QByteArray p1, p2, p3, p4, p_many;
			bool owed = false, keyless = false;
			{
				const QByteArray pa = "\033_Gi=31;OK\033\\\033[?62;4;22c";
				const ssize_t wp = ::write(pm, pa.constData(), pa.size());
				(void)wp;
				fflush(stdout);
				::dup2(ps, 0);
				::dup2(ps, 1);
				AnsiBackend pb;
				Recorder pb_rec;
				pb.set_event_sink(&pb_rec);
				char drain[8192];
				CellBuffer pf(20, 6);
				CellImage pi;
				pi.cell_rect = QRect(0, 0, 4, 2);
				int shade = 0;
				const auto next = [&] {
					QImage im(8, 8, QImage::Format_ARGB32);
					im.fill(QColor(shade, 0, 0));
					shade += 40;
					pi.pixmap = QPixmap::fromImage(im);
					pi.key = quint64(pi.pixmap.cacheKey());
					pf.images = {pi};
					while (::read(pm, drain, sizeof(drain)) > 0) { }
					pb.present(pf, QRegion());
					QByteArray got;
					for (int spin = 0; spin < 64; ++spin) {
						const ssize_t n = ::read(pm, drain, sizeof(drain));
						if (n <= 0) break;
						got.append(drain, int(n));
					}
					return got;
				};
				const auto answer = [&](int id) {
					const QByteArray ok = "\033_Gi=" + QByteArray::number(id)
					                    + ";OK\033\\";
					const ssize_t wo = ::write(pm, ok.constData(), ok.size());
					(void)wo;
					for (int i = 0; i < 20; ++i)
						QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
				};
				// Nothing is held until the terminal has answered a picture,
				// so the first is answered before the count matters.
				p1 = next();
				answer(1);
				p2 = next();
				const QByteArray p2b = next();
				p3 = next();
				p2.append(p2b);
				owed = pb.deferred_ms() > 0;
				answer(2);
				p4 = next();
				keyless = pb_rec.keys.isEmpty();
				// Forty pictures on one frame, enough to reach the ids the
				// query asks under: none is minted with one, so a late
				// answer to a picture cannot read as the query's.
				CellBuffer many(20, 6);
				for (int k = 0; k < 40; ++k) {
					QImage im(2, 2, QImage::Format_ARGB32);
					im.fill(QColor(k * 6, 255 - k * 6, 0));
					CellImage ck;
					ck.cell_rect = QRect(k % 20, k / 20, 1, 1);
					ck.pixmap = QPixmap::fromImage(im);
					ck.key = quint64(ck.pixmap.cacheKey());
					many.images.append(ck);
				}
				// Everything sent so far answered, so nothing is held.
				for (int id = 1; id <= 8; ++id) answer(id);
				while (::read(pm, drain, sizeof(drain)) > 0) { }
				pb.forget_screen();
				pb.present(many, QRegion());
				for (int spin = 0; spin < 256; ++spin) {
					const ssize_t n = ::read(pm, drain, sizeof(drain));
					if (n <= 0) break;
					p_many.append(drain, int(n));
				}
			}
			fflush(stdout);
			::dup2(p_out, 1);
			::dup2(p_in, 0);
			CHECK(p1.contains("a=T,f=32,C=1") && !p1.contains("a=T,f=32,q=2"),
			      "a picture to a terminal that answers goes out asking for"
			      " its answer");
			// The id the last upload went out under, read off the wire.
			const int last_at = p2.lastIndexOf(",i=");
			const QByteArray last_id = last_at < 0 ? QByteArray()
			    : p2.mid(last_at + 3, p2.indexOf(',', last_at + 3) - last_at - 3);
			printf("info: the last picture before the hold went out as i=%s\n",
			       last_id.constData());

			CHECK(p2.count("a=T") == 2 && !p3.contains("a=T") && !last_id.isEmpty()
			      && p3.contains("a=p,q=2,C=1,i=" + last_id + ";"),
			      "and once it answers, with two unanswered the next is"
			      " held, the last placed again in its stead");
			CHECK(owed, "and the screen is owed a frame while one is held");
			// Earlier checks in this process stopped and continued a
			// backend, which bumps a process-wide count; one made after
			// that took the old handover for its own at the first event
			// loop pass, and repainted and re-uploaded everything.
			CHECK(!p2.startsWith("\033[H") && !p2.contains("i=1,"),
			      "and nothing is drawn or uploaded again for that");
			CHECK(p4.contains("a=T") && keyless,
			      "and an answer lets the next frame send it, the answer"
			      " reaching no key handler");
			CHECK(p_many.contains(",i=44,") && !p_many.contains(",i=31,")
			      && !p_many.contains(",i=32,") && !p_many.contains(",i=33,")
			      && !p_many.contains(",i=34,"),
			      "no picture is minted with an id the capability query asks"
			      " under");
			::close(p_in);
			::close(p_out);
			::close(pm);
			::close(ps);
			if (p_term.isEmpty()) qunsetenv("TERM");
			else qputenv("TERM", p_term);
			if (!p_tmux.isEmpty()) qputenv("TMUX", p_tmux);
			if (p_gfx.isEmpty()) qunsetenv("QTTY_GRAPHICS");
			else qputenv("QTTY_GRAPHICS", p_gfx);
		}
	}

	// Pictures through this machine's shared memory (8.825): the terminal
	// said it read a pixel there, so one worth it goes out as a name; the
	// object is gone once the terminal answered, whether it was the
	// terminal or qtty that took it away.
	{
		int hm = -1, hs = -1;
		if (::openpty(&hm, &hs, nullptr, nullptr, nullptr) != 0) {
			printf("FAIL: no pty for the shared memory check\n");
			++fails;
		} else {
			::fcntl(hm, F_SETFL, O_NONBLOCK);
			const char *const names[] = {"TMUX", "TERM", "QTTY_GRAPHICS",
			                             "SSH_CONNECTION", "SSH_TTY"};
			QVector<QByteArray> had;
			for (const char *v : names) {
				had.append(qEnvironmentVariableIsSet(v) ? qgetenv(v)
				                                        : QByteArray());
				qunsetenv(v);
			}
			qputenv("TERM", "xterm-kitty");
			qputenv("QTTY_GRAPHICS", "kitty");
			const int h_in = ::dup(0), h_out = ::dup(1);
			const auto take = [&] {
				QByteArray got;
				char b[8192];
				ssize_t n;
				while ((n = ::read(hm, b, sizeof b)) > 0) got.append(b, int(n));
				return got;
			};
			const auto say = [&](const QByteArray &bytes) {
				const ssize_t w = ::write(hm, bytes.constData(), bytes.size());
				(void)w;
				for (int i = 0; i < 20; ++i)
					QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
			};
			// The object a command names, and its path here.
			const auto named = [](const QByteArray &out) {
				const int at = out.indexOf(",t=s,");
				const int semi = at < 0 ? -1 : out.indexOf(';', at);
				const int end = semi < 0 ? -1 : out.indexOf('\033', semi);
				return end < 0 ? QByteArray()
				    : "/dev/shm" + QByteArray::fromBase64(out.mid(semi + 1, end - semi - 1));
			};
			const auto there = [](const QByteArray &path) {
				return !path.isEmpty() && ::access(path.constData(), F_OK) == 0;
			};
			const auto picture = [](int red) {
				QImage im(100, 100, QImage::Format_RGBA8888);
				im.fill(QColor(red, 20, 30));
				return im;
			};
			QByteArray query, big, big_bytes, small_out, edit, refused, after, last;
			bool big_there = false, big_gone = false, edit_there = false;
			bool query_gone = false, refused_gone = false, last_there = false;
			{
				// It inflates too, so a picture sent in the stream is small:
				// nothing reads the pty while present() writes.
				const QByteArray all = "\033_Gi=31;OK\033\\\033_Gi=35;OK\033\\"
				                       "\033_Gi=32;OK\033\\"
				                       "\033_Gi=34,r=1;OK\033\\\033[?62;22c";
				const ssize_t w0 = ::write(hm, all.constData(), all.size());
				(void)w0;
				fflush(stdout);
				::dup2(hs, 0);
				::dup2(hs, 1);
				AnsiBackend hb;
				Recorder rec;
				hb.set_event_sink(&rec);
				query = take();
				query_gone = !named(query).isEmpty() && !there(named(query));
				CellBuffer f(20, 6);
				const auto show = [&](const QImage &im, const QRect &at) {
					CellImage ci;
					ci.cell_rect = at;
					ci.pixmap = QPixmap::fromImage(im);
					ci.key = quint64(ci.pixmap.cacheKey());
					ci.drawn = GridMetrics::cells(at.width(), at.height());
					f.images = {ci};
					hb.present(f, QRegion());
					return take();
				};
				big = show(picture(10), QRect(0, 0, 12, 6));
				{
					QFile object(QString::fromUtf8(named(big)));
					big_there = object.open(QIODevice::ReadOnly);
					big_bytes = object.readAll();
				}
				const auto id_of = [](const QByteArray &out) {
					const int s = out.indexOf(",t=s,");
					const int i = out.lastIndexOf(",i=", s) + 3;
					return out.mid(i, out.indexOf(',', i) - i);
				};
				say("\033_Gi=" + id_of(big) + ";OK\033\\");
				big_gone = !there(named(big));
				edit = show(picture(60), QRect(0, 0, 12, 6));
				edit_there = there(named(edit));
				say("\033_Gi=" + id_of(edit) + ",r=1;OK\033\\");
				QImage few(8, 8, QImage::Format_RGBA8888);
				few.fill(QColor(1, 2, 3));
				small_out = show(few, QRect(14, 0, 2, 1));
				say("\033_Gi=3;OK\033\\\033_Gi=2;OK\033\\");
				refused = show(picture(90), QRect(0, 0, 11, 6));
				say("\033_Gi=" + id_of(refused) + ";EBADF:no such object\033\\");
				refused_gone = !there(named(refused));
				after = show(picture(120), QRect(0, 0, 10, 6));
			}
			take();
			// One still unread when the program ends is left for the
			// terminal, which has the sequence naming it to come to.
			{
				const QByteArray all = "\033_Gi=31;OK\033\\\033_Gi=35;OK\033\\"
				                       "\033_Gi=32;OK\033\\\033[?62;22c";
				const ssize_t w0 = ::write(hm, all.constData(), all.size());
				(void)w0;
				AnsiBackend hb;
				Recorder rec;
				hb.set_event_sink(&rec);
				take();
				CellBuffer f(20, 6);
				CellImage ci;
				ci.cell_rect = QRect(0, 0, 12, 6);
				ci.pixmap = QPixmap::fromImage(picture(200));
				ci.key = quint64(ci.pixmap.cacheKey());
				ci.drawn = GridMetrics::cells(12, 6);
				f.images = {ci};
				hb.present(f, QRegion());
				last = take();
			}
			last_there = there(named(last));
			if (last_there) ::unlink(named(last).constData());
			// A hangup, which is how a closed terminal ends a program: no
			// destructor runs and nobody will read what was shared.
			QByteArray killed;
			bool killed_by = false;
			{
				const QByteArray all = "\033_Gi=31;OK\033\\\033_Gi=35;OK\033\\"
				                       "\033_Gi=32;OK\033\\\033[?62;22c";
				const ssize_t w0 = ::write(hm, all.constData(), all.size());
				(void)w0;
				fflush(stdout);
				const pid_t child = ::fork();
				if (child == 0) {
					AnsiBackend hb;
					CellBuffer f(20, 6);
					CellImage ci;
					ci.cell_rect = QRect(0, 0, 12, 6);
					ci.pixmap = QPixmap::fromImage(picture(220));
					ci.key = quint64(ci.pixmap.cacheKey());
					ci.drawn = GridMetrics::cells(12, 6);
					f.images = {ci};
					hb.present(f, QRegion());
					fflush(stdout);
					::raise(SIGHUP);
					::_exit(0);
				}
				int status = 0;
				::waitpid(child, &status, 0);
				killed_by = WIFSIGNALED(status) && WTERMSIG(status) == SIGHUP;
				killed = take();
				killed = killed.mid(qMax(0, int(killed.indexOf("a=T,"))));
			}
			const bool killed_gone = !named(killed).isEmpty() && !there(named(killed));
			take();
			qputenv("SSH_CONNECTION", "192.0.2.1 1 192.0.2.2 22");
			QByteArray far;
			{
				const QByteArray fence = "\033[?62;22c";
				const ssize_t w0 = ::write(hm, fence.constData(), fence.size());
				(void)w0;
				AnsiBackend hb;
				far = take();
			}
			take();
			fflush(stdout);
			::dup2(h_out, 1);
			::dup2(h_in, 0);
			CHECK(query.contains("\033_Gi=35,s=1,v=1,a=q,t=s,f=24,S=3;")
			      && query.indexOf("i=35") < query.indexOf("\033[c") && query_gone,
			      "the terminal is asked to read a pixel of shared memory, and"
			      " the object is gone once it answered");
			CHECK(far.contains("\033_Gi=31,") && !far.contains("i=35"),
			      "and over ssh it is not asked");
			CHECK(big.contains(",s=100,v=100") && big.contains(",t=s,S=40000;")
			      && !big.contains("o=z") && big_there
			      && big_bytes == QByteArray(reinterpret_cast<const char *>(
			             picture(10).constBits()), 40000),
			      "and a terminal that read it is handed a picture by name, the"
			      " object holding its pixels");
			CHECK(big_gone && refused_gone,
			      "and an answer, either way, leaves no object behind");
			CHECK(edit.contains("a=f,r=1,X=1") && edit.contains(",t=s,S=40000;")
			      && edit_there,
			      "and a frame edit goes the same way");
			CHECK(small_out.contains("a=T") && !small_out.contains("t=s"),
			      "but a small picture goes in the stream, which costs less");
			CHECK(refused.contains(",t=s,") && after.contains("a=T")
			      && !after.contains("t=s"),
			      "and a terminal that refuses one is sent the pixels from then"
			      " on");
			CHECK(last_there,
			      "and one unread when the program ends is left for the"
			      " terminal to read and remove");
			CHECK(killed_by && killed_gone,
			      "and a program killed by a signal leaves none behind");
			::close(h_in);
			::close(h_out);
			::close(hm);
			::close(hs);
			for (int i = 0; i < had.size(); ++i) {
				if (had[i].isNull()) qunsetenv(names[i]);
				else qputenv(names[i], had[i]);
			}
		}
	}

	// Sound to the terminal (8.816), in the terminal stream: opened, sent in
	// pieces of at most 4096 base64 bytes, paced a second ahead, stamped on
	// a frame, closed.
	{
		int am = -1, as = -1;
		if (::openpty(&am, &as, nullptr, nullptr, nullptr) != 0) {
			printf("FAIL: no pty for the in-band sound check\n");
			++fails;
		} else {
			::fcntl(am, F_SETFL, O_NONBLOCK);
			const QByteArray a_tmux = qgetenv("TMUX");
			const QByteArray a_term = qgetenv("TERM");
			qunsetenv("TMUX");
			qputenv("TERM", "xterm-256color");     // not screen: that is tmux to qtty
			const int a_in = ::dup(0), a_out = ::dup(1);
			QByteArray opened, sent, at_frame, away, back, closed;
			bool available = false;
			int s1 = -1, refused = -1;
			qint64 took = -1, took_more = -1, took_away = -1;
			int keys_taken = -1;
			{
				const QByteArray ans = "\033[?2026;1$y"
				    "\033_media;a=q;v=1,pcm=s16le,rates=8000-96000,ch=1:2\033\\"
				    "\033[?62;22c";
				const ssize_t wa = ::write(am, ans.constData(), ans.size());
				(void)wa;
				fflush(stdout);
				::dup2(as, 0);
				::dup2(as, 1);
				AnsiBackend ab;
				Recorder ab_rec;
				ab.set_event_sink(&ab_rec);
				// A second of PCM is about 256 KB in base64, more than a
				// pty holds, and the backend writes it blocking: a thread
				// drains the pty while it does, or the write never returns.
				std::atomic<bool> stop{false};
				std::mutex mu;
				QByteArray all;
				std::thread reader([&] {
					char buf[8192];
					while (!stop.load()) {
						const ssize_t n = ::read(am, buf, sizeof(buf));
						if (n > 0) {
							std::lock_guard<std::mutex> g(mu);
							all.append(buf, int(n));
						} else {
							std::this_thread::sleep_for(std::chrono::milliseconds(1));
						}
					}
				});
				// Waited for rather than timed: at load 50 the reader had
				// not run once in the 50 ms this used to sleep, and the
				// check read an empty answer (2026-12-16). What has come is
				// taken once it has stopped growing.
				const auto take = [&] {
					QByteArray got;
					int quiet = 0;
					for (int i = 0; i < 200 && quiet < 5; ++i) {
						std::this_thread::sleep_for(std::chrono::milliseconds(10));
						std::lock_guard<std::mutex> g(mu);
						if (!got.isEmpty()) ++quiet;
						if (all.isEmpty()) continue;
						got.append(all);
						all.clear();
						quiet = 0;
					}
					return got;
				};
				take();
				available = ab.audio_available();
				s1 = ab.audio_open(48000, 2);
				refused = ab.audio_open(4000, 2);
				opened = take();
				took = ab.audio_write(s1, QByteArray(48000 * 4 / 2, '\0'));
				took_more = ab.audio_write(s1, QByteArray(48000 * 4 * 2, '\0'));
				sent = take();
				ab.audio_sync_next_frame(s1, 24000);
				CellBuffer af(10, 2);
				af.at(0, 0).ch = QStringLiteral("x");
				ab.present(af, QRegion());
				at_frame = take();
				// A stream with room for all of it, and the terminal lent out.
				const int s2 = ab.audio_open(48000, 2);
				ab.suspend();
				take();
				took_away = ab.audio_write(s2, QByteArray(4800, '\0'));
				// As a body of shell_out() that waits in an event loop: the
				// frame timer runs on, and so did the reading of keys.
				ab.set_title(QStringLiteral("while away"));
				ab.present(af, QRegion());
				ab.set_cursor(QPoint(3, 1), CursorShape::Bar);
				away = take();
				const int keys_had = ab_rec.keys.size();
				(void)!::write(am, "vi\n", 3);
				for (int i = 0; i < 20; ++i) {
					QCoreApplication::processEvents();
					std::this_thread::sleep_for(std::chrono::milliseconds(2));
				}
				keys_taken = ab_rec.keys.size() - keys_had;
				::tcflush(as, TCIFLUSH);
				take();
				ab.resume();
				back = take();
				ab.audio_close(s1);
				closed = take();
				stop.store(true);
				reader.join();
			}
			fflush(stdout);
			::dup2(a_out, 1);
			::dup2(a_in, 0);
			CHECK(available && s1 == 1 && refused == 0
			      && opened.contains("\033_media;a=open,s=1,rate=48000,ch=2,fmt=s16le\033\\"),
			      "a terminal that plays sound has a stream opened in its stream,"
			      " and a rate it does not take is refused");
			bool pieces_ok = sent.count("\033_media;a=pcm,s=1;") >= 32;
			for (int at = sent.indexOf("a=pcm,s=1;"); at >= 0;
			     at = sent.indexOf("a=pcm,s=1;", at + 1)) {
				const int from = at + 10, to = sent.indexOf('\033', from);
				if (to < 0 || to - from > 4096) pieces_ok = false;
			}
			CHECK(took == 96000 && pieces_ok,
			      "and half a second of PCM goes out whole, in pieces of at most"
			      " 4096 base64 bytes");
			CHECK(took_more > 0 && took_more < 48000 * 4 * 2 && took_more % 4 == 0,
			      "and two seconds more are taken only to a second ahead, in"
			      " whole frames");
			const int at_pos = at_frame.indexOf("\033_media;a=at,s=1,t=24000\033\\");
			CHECK(at_pos >= 0 && at_pos < at_frame.indexOf("\033[?2026l"),
			      "and a frame stamped with a sample carries it inside its"
			      " bracket");
			CHECK(took_away == 0 && !away.contains("media"),
			      "and none of it is written while a shell or an editor has"
			      " the terminal");
			CHECK(away.isEmpty() && keys_taken == 0
			          && back.contains("while away"),
			      "nor a frame, a cursor or a title, and its keys are left to"
			      " it; the title is there when the terminal is back");
			CHECK(closed.contains("\033_media;a=close,s=1\033\\"),
			      "and closing the stream says so");
			::close(a_in);
			::close(a_out);
			::close(am);
			::close(as);
			if (!a_tmux.isEmpty()) qputenv("TMUX", a_tmux);
			if (a_term.isEmpty()) qunsetenv("TERM");
			else qputenv("TERM", a_term);
		}
	}

	// Notifications on the terminal's desktop (8.823): by OSC 99 where the
	// terminal answered for it, by the older two only to a terminal known
	// to have them, and a click heard back.
	{
		int nm = -1, ns = -1;
		if (::openpty(&nm, &ns, nullptr, nullptr, nullptr) != 0) {
			printf("FAIL: no pty for the notification check\n");
			++fails;
		} else {
			::fcntl(nm, F_SETFL, O_NONBLOCK);
			const char *const names[] = {"TMUX", "TERM", "TERM_PROGRAM"};
			QVector<QByteArray> had;
			for (const char *v : names) {
				had.append(qEnvironmentVariableIsSet(v) ? qgetenv(v)
				                                        : QByteArray());
				qunsetenv(v);
			}
			qputenv("TERM", "xterm-256color");
			const int n_in = ::dup(0), n_out = ::dup(1);
			const auto take = [&] {
				QByteArray got;
				char b[8192];
				ssize_t n;
				while ((n = ::read(nm, b, sizeof b)) > 0) got.append(b, int(n));
				return got;
			};
			const auto say = [&](const QByteArray &bytes) {
				const ssize_t w = ::write(nm, bytes.constData(), bytes.size());
				(void)w;
			};
			const auto run = [&](const QByteArray &answers,
			                     const std::function<void(AnsiBackend &)> &body) {
				say(answers + "\033[?62;22c");
				fflush(stdout);
				::dup2(ns, 0);
				::dup2(ns, 1);
				{
					AnsiBackend nb;
					Recorder rec;
					nb.set_event_sink(&rec);
					take();
					body(nb);
				}
				take();
				fflush(stdout);
				::dup2(n_out, 1);
				::dup2(n_in, 0);
			};
			const QByteArray can = "\033]99;i=qtty-query:p=?;a=focus,report:"
			                       "o=always:p=title,body\033\\";
			const QByteArray me = "qtty-" + QByteArray::number(
			    QCoreApplication::applicationPid()) + "-";
			Qtty::Notification note;
			note.title = QStringLiteral("Back\033]up;");
			note.body = QString::fromUtf8("f\xc3\xa4rdig");
			note.timeout_ms = 5000;

			bool able = false, sent = false, away = true, blank = true;
			int clicks = 0, clicks_at_once = -1, clicks_other = -1;
			QByteArray plain, named, named_again;
			run(can, [&](AnsiBackend &nb) {
				able = nb.notifications_available();
				note.clicked = [&clicks] { ++clicks; };
				sent = nb.notify(note);
				plain = take();
				const int at = plain.indexOf("i=" + me);
				const QByteArray id = plain.mid(
				    at + 2, plain.indexOf(':', at) - at - 2);
				say("\033]99;i=" + me + "999;\033\\");
				QCoreApplication::processEvents();
				QCoreApplication::processEvents();
				clicks_other = clicks;
				say("\033]99;i=" + id + ";\033\\");
				QCoreApplication::processEvents();
				QCoreApplication::processEvents();
				clicks_at_once = clicks;
				say("\033]99;i=" + id + ";\033\\");
				QCoreApplication::processEvents();
				QCoreApplication::processEvents();
				Qtty::Notification again;
				again.title = QStringLiteral("10%");
				again.replaces = QStringLiteral("progress");
				nb.notify(again);
				named = take();
				again.title = QStringLiteral("20%");
				nb.notify(again);
				named_again = take();
				blank = nb.notify(Qtty::Notification());
				nb.suspend();
				away = nb.notify(note);
				nb.resume();
			});
			note.clicked = nullptr;

			// Not asked for a report it did not offer.
			QByteArray no_report;
			run("\033]99;i=qtty-query:p=?;a=focus:p=title\033\\",
			    [&](AnsiBackend &nb) {
				note.clicked = [] {};
				nb.notify(note);
				no_report = take();
			});
			// The terminals with no query: silence is no, a name is yes.
			bool silent_able = true, silent_sent = true;
			QByteArray silent_wire;
			run(QByteArray(), [&](AnsiBackend &nb) {
				silent_able = nb.notifications_available();
				silent_sent = nb.notify(note);
				silent_wire = take();
			});
			QByteArray wezterm, iterm;
			qputenv("TERM_PROGRAM", "WezTerm");
			run(QByteArray(), [&](AnsiBackend &nb) { nb.notify(note); wezterm = take(); });
			qputenv("TERM_PROGRAM", "iTerm.app");
			run(QByteArray(), [&](AnsiBackend &nb) { nb.notify(note); iterm = take(); });
			// Two lines of text, which every one of them runs together if the
			// break is only dropped.
			Qtty::Notification lines;
			lines.title = QStringLiteral("Copy\r\ndone");
			lines.body = QStringLiteral("3 files copied\r\n1\tfailed\033");
			QByteArray lines_old, lines_99;
			run(QByteArray(), [&](AnsiBackend &nb) { nb.notify(lines); lines_old = take(); });
			run(can, [&](AnsiBackend &nb) { nb.notify(lines); lines_99 = take(); });

			const QByteArray t64 = QByteArray("Back]up;").toBase64();
			const QByteArray b64 = QByteArray("f\xc3\xa4rdig").toBase64();
			CHECK(able && sent && plain.contains(":e=1:d=0:a=focus,report")
			      && plain.contains(":w=5000;" + t64 + "\033\\")
			      && plain.contains(":e=1:d=1:p=body;" + b64 + "\033\\"),
			      "a notification goes to a terminal that answered for OSC 99,"
			      " title and body, its control characters dropped");
			CHECK(clicks_other == 0 && clicks_at_once == 1 && clicks == 1,
			      "and activating it calls the program back once, and another"
			      " notification's report does not");
			const auto id_of = [&](const QByteArray &b) {
				const int at = b.indexOf("i=" + me);
				return at < 0 ? QByteArray() : b.mid(at, b.indexOf(':', at) - at);
			};
			CHECK(!id_of(named).isEmpty() && id_of(named) == id_of(named_again)
			      && id_of(named) != id_of(plain)
			      && named.contains(":d=1") && !named.contains("p=body"),
			      "and one that replaces another of its name goes out under the"
			      " same id, and a title alone in one piece");
			CHECK(!blank && !away,
			      "and nothing is sent for an empty one, nor while the terminal"
			      " is with another program");
			CHECK(no_report.contains("\033]99;") && !no_report.contains("report"),
			      "and no report is asked of a terminal that did not offer one");
			CHECK(!silent_able && !silent_sent && !silent_wire.contains("\033]"),
			      "a terminal that said nothing is sent no notification, and"
			      " the program is told so");
			CHECK(wezterm.contains("\033]777;notify;Back]up,;f\xc3\xa4rdig\033\\")
			      && iterm.contains("\033]9;Back]up,: f\xc3\xa4rdig\033\\"),
			      "and one that names itself is sent the older sequence it has,"
			      " no semicolon left to end the title early");
			CHECK(lines_old.contains("\033]9;Copy done: 3 files copied 1 failed\033\\"),
			      "a notification of two lines keeps its words apart on one");
			CHECK(lines_99.contains(QByteArray("Copy done").toBase64())
			      && lines_99.contains(
			             QByteArray("3 files copied\n1 failed").toBase64()),
			      "and its body keeps the lines where the sequence can carry"
			      " them");
			::close(n_in);
			::close(n_out);
			::close(nm);
			::close(ns);
			for (int i = 0; i < had.size(); ++i) {
				if (had[i].isNull()) qunsetenv(names[i]);
				else qputenv(names[i], had[i]);
			}
		}
	}

	// And over the socket the terminal named: the token first, then the
	// open, then PCM with its sample position, and none of it in the stream.
	{
		int sm = -1, ss = -1;
		const int lfd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
		sockaddr_in la{};
		la.sin_family = AF_INET;
		la.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
		socklen_t ll = sizeof la;
		const bool listening = lfd >= 0
		    && ::bind(lfd, reinterpret_cast<sockaddr *>(&la), sizeof la) == 0
		    && ::listen(lfd, 1) == 0
		    && ::getsockname(lfd, reinterpret_cast<sockaddr *>(&la), &ll) == 0;
		if (!listening || ::openpty(&sm, &ss, nullptr, nullptr, nullptr) != 0) {
			printf("FAIL: no loopback listener or pty for the sound socket check\n");
			++fails;
		} else {
			::fcntl(sm, F_SETFL, O_NONBLOCK);
			const QByteArray s_tmux = qgetenv("TMUX");
			const QByteArray s_term = qgetenv("TERM");
			qunsetenv("TMUX");
			qputenv("TERM", "xterm-256color");
			const int s_in = ::dup(0), s_out = ::dup(1);
			QByteArray stream_bytes, got;
			int stream = -1;
			qint64 took = -1;
			{
				const QByteArray ans = "\033_media;a=q;v=1,pcm=s16le,rates=8000-96000,"
				    "ch=1:2,socket=tcp:127.0.0.1:"
				    + QByteArray::number(ntohs(la.sin_port)) + ",token=beef\033\\"
				    "\033[?62;22c";
				const ssize_t ws = ::write(sm, ans.constData(), ans.size());
				(void)ws;
				fflush(stdout);
				::dup2(ss, 0);
				::dup2(ss, 1);
				AnsiBackend sb;
				Recorder sb_rec;
				sb.set_event_sink(&sb_rec);
				char drain[8192];
				while (::read(sm, drain, sizeof(drain)) > 0) { }
				stream = sb.audio_open(48000, 2);
				took = sb.audio_write(stream, QByteArray(4000, '\x01'));
				for (int spin = 0; spin < 64; ++spin) {
					const ssize_t n = ::read(sm, drain, sizeof(drain));
					if (n <= 0) break;
					stream_bytes.append(drain, int(n));
				}
				pollfd pa{lfd, POLLIN, 0};
				if (::poll(&pa, 1, 2000) == 1) {
					const int cfd = ::accept(lfd, nullptr, nullptr);
					for (int spin = 0; cfd >= 0 && spin < 50 && got.size() < 4069; ++spin) {
						pollfd pc{cfd, POLLIN, 0};
						if (::poll(&pc, 1, 100) != 1) continue;
						const ssize_t n = ::read(cfd, drain, sizeof(drain));
						if (n <= 0) break;
						got.append(drain, int(n));
					}
					if (cfd >= 0) ::close(cfd);
				}
			}
			fflush(stdout);
			::dup2(s_out, 1);
			::dup2(s_in, 0);
			// Frames: 12 bytes of header each, then the payload.
			const auto u32 = [&](int at) {
				quint32 v = 0;
				for (int i = 3; i >= 0; --i)
					v = (v << 8) | quint8(got.at(at + i));
				return v;
			};
			bool token = false, open = false, pcm = false;
			int at = 0;
			while (at + 12 <= got.size()) {
				const int type = quint8(got.at(at)), sid = quint8(got.at(at + 1));
				const quint32 len = u32(at + 4), pos = u32(at + 8);
				if (at + 12 + int(len) > got.size()) break;
				const QByteArray payload = got.mid(at + 12, int(len));
				if (type == 0 && payload == "beef" && at == 0) token = true;
				if (type == 1 && sid == 1 && payload == "rate=48000,ch=2,fmt=s16le") open = true;
				if (type == 2 && sid == 1 && len == 4000 && pos == 0) pcm = true;
				at += 12 + int(len);
			}
			CHECK(stream == 1 && took == 4000 && token && open && pcm,
			      "a terminal that named a socket gets the token first, then the"
			      " open and the PCM with its sample position, over it");
			CHECK(!stream_bytes.contains("media;a=open")
			      && !stream_bytes.contains("media;a=pcm"),
			      "and none of it in the terminal stream");
			::close(s_in);
			::close(s_out);
			::close(sm);
			::close(ss);
			if (!s_tmux.isEmpty()) qputenv("TMUX", s_tmux);
			if (s_term.isEmpty()) qunsetenv("TERM");
			else qputenv("TERM", s_term);
		}
		if (lfd >= 0) ::close(lfd);
	}

	return fails;
}

// suite_exec -- the two-argument exec(), which is the front door every
// application calls and which had no coverage at all: everything else tests
// the three-argument form with a NullBackend, so the overload that builds a
// real AnsiBackend and owns it for the run was never entered.
//
// Its OWN suite, and that is not tidiness. AnsiBackend::read_input() does a
// blocking read(0) when its QSocketNotifier says stdin is ready, which is
// correct for the one backend a program has. Two of them on one descriptor
// both wake, the first takes the bytes, and the second blocks for ever --
// measured, as a hang whose syscall was read on the pty slave. suite_backend
// keeps a backend alive for the whole of its run, so this cannot live there.
// qtty owning the terminal exclusively is the design (section 5.1), so the
// test respects it rather than the product being widened to a configuration
// it excludes.
// What a program, a library in it or a child prints while its screen is up
// comes when the terminal is given back, and none of it into the frame (8.869).
static int output_held_back() {
	int master = -1, slave = -1;
	if (::openpty(&master, &slave, nullptr, nullptr, nullptr) != 0) {
		printf("SKIP: no pseudo-terminal, so holding the program's output is"
		       " untested\n");
		return 0;
	}
	termios plain{};
	::tcgetattr(slave, &plain);
	plain.c_oflag &= ~tcflag_t(OPOST);
	::tcsetattr(slave, TCSANOW, &plain);
	::fcntl(master, F_SETFL, O_NONBLOCK);
	const auto read_all = [&] {
		QByteArray out;
		char buf[4096];
		for (ssize_t n; (n = ::read(master, buf, sizeof buf)) > 0; )
			out.append(buf, int(n));
		return out;
	};
	const int keep[3] = {::dup(0), ::dup(1), ::dup(2)};
	fflush(stdout);
	fflush(stderr);
	for (int fd = 0; fd < 3; ++fd) ::dup2(slave, fd);
	hold_terminal();
	QByteArray during, after, alone, again, back;
	bool refused = false;
	{
		AnsiBackend backend;
		read_all();
		const ssize_t a = ::write(1, "one\n", 4), b = ::write(2, "two\n", 4);
		const int child = QProcess::execute(QStringLiteral("/bin/sh"),
		    {QStringLiteral("-c"), QStringLiteral("echo three; echo four >&2")});
		backend.set_title(QStringLiteral("T"));
		during = read_all();
		if (a != 4 || b != 4 || child != 0) during = "not written";
		backend.suspend();
		after = read_all();
		const ssize_t c = ::write(1, "lent\n", 5);
		alone = read_all();
		backend.resume();
		read_all();
		if (c == 5) again = "held again";
		if (::write(2, "five\n", 5) != 5 || !read_all().isEmpty()) again.clear();
	}
	back = read_all();
	// A program that never stops printing is refused, not stopped; and a
	// standard error sent elsewhere is none of ours.
	QByteArray much;
	{
		AnsiBackend backend;
		read_all();
		// Read as it comes, a terminal's buffer being smaller than this, and
		// from before the first of it: not held, it would stop the program.
		std::atomic<bool> written{false};
		std::thread reader([&] {
			for (int left = 3000; left && !much.contains("the rest is lost"); ) {
				much += read_all();
				left -= written;
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			}
		});
		const QByteArray line(1000, 'x');
		for (int i = 0; i < 1200 && !refused; ++i)
			refused = ::write(1, line.constData(), size_t(line.size())) < 0;
		backend.suspend();
		written = true;
		reader.join();
	}
	// A handler of the program's own prints on the terminal, and what comes
	// after it is held again.
	QByteArray handler, later;
	const auto had = ::signal(SIGTERM, [](int) {
		const ssize_t n = ::write(1, "mine\n", 5);
		(void)n;
	});
	{
		AnsiBackend backend;
		read_all();
		::raise(SIGTERM);
		handler = read_all();
		for (int i = 0; i < 200 && !output_held(); ++i) {
			QCoreApplication::processEvents();
			usleep(1000);
		}
		read_all();
		if (::write(1, "six\n", 4) == 4) later = read_all();
	}
	const bool in_the_end = read_all().contains("six\n");
	::signal(SIGTERM, had);
	int taken[2] = {-1, -1};
	QByteArray elsewhere;
	if (::pipe(taken) == 0) {
		::dup2(taken[1], 2);
		::fcntl(taken[0], F_SETFL, O_NONBLOCK);
		AnsiBackend backend;
		char buf[16];
		if (::write(2, "log\n", 4) == 4)
			elsewhere = QByteArray(buf, qMax(0, int(::read(taken[0], buf, sizeof buf))));
	}
	let_terminal_go();
	fflush(stdout);
	fflush(stderr);
	for (int fd = 0; fd < 3; ++fd) {
		::dup2(keep[fd], fd);
		::close(keep[fd]);
	}
	for (int fd : {master, slave, taken[0], taken[1]}) if (fd >= 0) ::close(fd);

	int failures = 0;
	const auto check = [&failures](bool ok, const char *what) {
		printf("%s: %s\n", ok ? "PASS" : "FAIL", what);
		if (!ok) ++failures;
		return ok;
	};
	const int left = after.indexOf("\033[?1049l");
	if (!check(during.contains("T") && !during.contains("one")
	           && !during.contains("two") && !during.contains("three")
	           && !during.contains("four") && left >= 0
	           && after.indexOf("one\ntwo\nthree\nfour\n") > left,
	           "what a program and its child print while the screen is up is on the"
	           " terminal when it is given back, in its order, and not in a frame"))
		printf("info: during %s, after %s\n", during.toPercentEncoding().constData(),
		       after.toPercentEncoding().constData());
	check(alone == "lent\n" && !again.isEmpty() && back.contains("five\n"),
	      "and a program the terminal is lent to prints on it, the next frame's"
	      " output being held again");
	check(handler.contains("mine\n") && !later.contains("six") && in_the_end,
	      "and so does the program's own handler of a signal");
	check(refused && much.contains("the rest is lost") && much.size() < 1200000,
	      "and one that never stops printing is refused at a megabyte and told so");
	check(elsewhere == "log\n",
	      "while a standard error that is not the terminal is left where it goes");
	return failures;
}

// A program that takes its own standard output, for a window with its messages
// in it, is drawn on the terminal it was started on all the same (8.852).
static int output_taken() {
	int master = -1, slave = -1, taken[2];
	if (::openpty(&master, &slave, nullptr, nullptr, nullptr) != 0
	    || ::pipe(taken) != 0) {
		printf("SKIP: no pseudo-terminal, so a program taking its own output is"
		       " untested\n");
		return 0;
	}
	winsize ws{};
	ws.ws_col = 20;
	ws.ws_row = 4;
	::ioctl(slave, TIOCSWINSZ, &ws);
	::fcntl(master, F_SETFL, O_NONBLOCK);
	::fcntl(taken[0], F_SETFL, O_NONBLOCK);
	const auto read_all = [](int fd) {
		QByteArray out;
		char buf[4096];
		for (ssize_t n; (n = ::read(fd, buf, sizeof buf)) > 0; )
			out.append(buf, int(n));
		return out;
	};
	const int keep_in = ::dup(0), keep_out = ::dup(1);
	fflush(stdout);
	::dup2(slave, 0);
	::dup2(slave, 1);
	hold_terminal();
	::dup2(taken[1], 1);                        // as the program does
	QByteArray screen, pipe;
	QSize cells;
	{
		AnsiBackend backend;
		cells = backend.size();
		backend.set_title(QStringLiteral("held"));
		screen = read_all(master);
		pipe = read_all(taken[0]);
	}
	screen += read_all(master);
	pipe += read_all(taken[0]);
	let_terminal_go();
	fflush(stdout);
	::dup2(keep_in, 0);
	::dup2(keep_out, 1);
	for (int fd : {keep_in, keep_out, master, slave, taken[0], taken[1]}) ::close(fd);
	const bool ok = cells == QSize(20, 4) && screen.contains("\033[?1049h")
	             && screen.contains("\033[?1049l") && pipe.isEmpty();
	printf("%s: a program that puts a pipe on its own standard output is still"
	       " drawn on its terminal, and leaves it\n", ok ? "PASS" : "FAIL");
	if (!ok) printf("info: %dx%d cells, %d bytes to the terminal and %d to the"
	                " pipe\n", cells.width(), cells.height(),
	                int(screen.size()), int(pipe.size()));
	return ok ? 0 : 1;
}

// The terminal belongs to other programs as well: what they, a forked worker
// and a person's chords do to it (8.880).
static int terminal_shared() {
	int failures = 0;
	const auto check = [&](bool ok, const char *what) {
		printf("%s: %s\n", ok ? "PASS" : "FAIL", what);
		failures += !ok;
	};
	int master = -1, slave = -1;
	if (::openpty(&master, &slave, nullptr, nullptr, nullptr) != 0) {
		printf("SKIP: no pseudo-terminal, so sharing one is untested\n");
		return 0;
	}
	winsize ws{};
	ws.ws_col = 20;
	ws.ws_row = 4;
	::ioctl(slave, TIOCSWINSZ, &ws);
	termios users{};
	::tcgetattr(slave, &users);
	::fcntl(master, F_SETFL, O_NONBLOCK);
	QByteArray screen;
	const auto drain = [&] {
		char buf[4096];
		for (ssize_t n; (n = ::read(master, buf, sizeof buf)) > 0; )
			screen.append(buf, int(n));
	};
	const auto feed = [&](const QByteArray &bytes) {
		const ssize_t n = ::write(master, bytes.constData(), size_t(bytes.size()));
		(void)n;
	};
	const auto turn = [&](int ms) {
		QElapsedTimer t;
		for (t.start(); t.elapsed() < ms; drain())
			QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
	};
	struct Heard : ITerminalEventSink {
		QStringList keys;
		int lost = 0;
		bool opens = false, inside = false;
		QString in_dialog;
		void on_key(const KeyEvent &k) override {
			keys << QStringLiteral("%1%2%3:%4").arg(QLatin1String(k.ctrl ? "C" : ""),
			        QLatin1String(k.alt ? "A" : ""), k.text)
			        .arg(k.qt_key, 0, 16);
			if (inside) in_dialog += k.text;
			if (!opens || k.qt_key != Qt::Key_Return) return;
			opens = false;
			inside = true;
			QEventLoop dialog;
			QTimer::singleShot(400, &dialog, &QEventLoop::quit);
			dialog.exec();
			inside = false;
		}
		void on_mouse(const MouseEvent &) override {}
		void on_resize(QSize) override {}
		void on_paste(const QString &) override {}
		void on_focus_change(bool) override {}
		void on_terminal_lost() override { ++lost; }
	} heard;
	const QByteArray answer = "\033[?0u\033[?62;4;22c";
	const int keep_in = ::dup(0), keep_out = ::dup(1);
	fflush(stdout);
	::dup2(slave, 0);
	::dup2(slave, 1);
	bool parent_raw = false, child_died = false;
	int left_by_child = -1, wide = 0;
	QStringList after_chords, controls;
	termios given_back{};
	for (int run = 0; run < 2; ++run) {
		feed(answer);
		AnsiBackend backend;
		backend.set_event_sink(&heard);
		turn(20);
		if (run) break;

		// A worker of the program's, killed.
		const pid_t child = ::fork();
		if (child == 0) for (;;) ::pause();
		screen.clear();
		::kill(child, SIGTERM);
		int status = 0;
		child_died = ::waitpid(child, &status, 0) == child && WIFSIGNALED(status);
		drain();
		left_by_child = int(screen.count("\033[?1049l"));
		termios now{};
		::tcgetattr(slave, &now);
		parent_raw = !(now.c_lflag & (ICANON | ECHO));

		// Another program's O_NONBLOCK, and a terminal that reads slowly.
		const int flags = ::fcntl(slave, F_GETFL);
		::fcntl(slave, F_SETFL, flags | O_NONBLOCK);
		QByteArray slow;
		std::atomic<bool> done{false};
		std::thread reader([&] {
			char buf[1024];
			for (;;) {
				const ssize_t n = ::read(master, buf, sizeof buf);
				if (n > 0) slow.append(buf, int(n));
				else if (done) return;
				::usleep(2000);
			}
		});
		backend.write_clipboard(QString(45000, QLatin1Char('i')));
		done = true;
		reader.join();
		wide = int(slow.count("aWlp")) * 4;       // three of them in base64
		::fcntl(slave, F_SETFL, flags);

		// Chords a terminal without the kitty protocol sends as ESC and what
		// opens a string, with typing after them.
		for (const char *chord : {"\033P", "\033]"}) {
			heard.keys.clear();
			feed(chord);
			turn(350);
			feed("cd");
			turn(60);
			after_chords << heard.keys.join(QLatin1Char(' '));
		}
		heard.keys.clear();
		feed(QByteArray("\0\033\r\033\x7f\033\0c", 8));
		turn(60);
		controls = heard.keys;

		heard.opens = true;
		feed("\rabc");
		turn(500);

		// Lent out to a program that is killed with its modes set.
		backend.suspend();
		termios wrecked = users;
		wrecked.c_lflag &= ~(ICANON | ECHO);
		::tcsetattr(slave, TCSANOW, &wrecked);
		backend.resume();
		backend.suspend();
		::tcgetattr(slave, &given_back);
		drain();
		screen.clear();
	}
	drain();
	fflush(stdout);
	::dup2(keep_in, 0);
	::dup2(keep_out, 1);
	for (int fd : {keep_in, keep_out, master, slave}) ::close(fd);
	const int pushes = int(screen.count("\033[>5u")), pops = int(screen.count("\033[<u"));
	printf("info: %d of 60000 bytes written, %d time(s) lost, %d push(es) and %d"
	       " pop(s), chords %s, controls %s, the dialog had %s\n", wide, heard.lost,
	       pushes, pops, qPrintable(after_chords.join(QStringLiteral(" | "))),
	       qPrintable(controls.join(QLatin1Char(' '))), qPrintable(heard.in_dialog));
	check(child_died && left_by_child == 0 && parent_raw,
	      "a forked worker that is killed leaves its parent's screen and keyboard");
	check(wide == 60000 && heard.lost == 0,
	      "a slow terminal that another program made non-blocking is waited for");
	check(after_chords == QStringList({QStringLiteral("AP:0 c:0 d:0"),
	                                   QStringLiteral("A]:0 c:0 d:0")}),
	      "Alt with a character that opens a string is that chord, and what is"
	      " typed after it arrives");
	check(controls == QStringList({QStringLiteral("C:20"),
	                               QStringLiteral("A:1000004"),
	                               QStringLiteral("A:1000003"),
	                               QStringLiteral("CA:20"), QStringLiteral("c:0")}),
	      "Ctrl+Space is that and not Ctrl+@, and Alt+Enter and Alt+Backspace"
	      " have their keys");
	check(heard.in_dialog == QStringLiteral("abc"),
	      "what was read with the key that opens a dialog reaches the dialog");
	check((given_back.c_lflag & (ICANON | ECHO)) == (users.c_lflag & (ICANON | ECHO)),
	      "the terminal is given back with the user's modes, whatever a program it"
	      " was lent to left");
	check(pushes == 1 && pops == 1,
	      "a second run takes the keyboard's flags once and gives them back once");
	return failures;
}

int suite_exec() {
	int fails = output_taken();
	fails += terminal_shared();
	fails += output_held_back();
	int master = -1, slave = -1;
	if (::openpty(&master, &slave, nullptr, nullptr, nullptr) != 0) {
		printf("FAIL: could not open a pty for the front door\n");
		return 1;
	}
	::fcntl(master, F_SETFL, O_NONBLOCK);

	// A SMALL terminal, and this is what makes the test possible at all.
	// exec() writes a whole frame from the same thread that has to drain the
	// pty, so a frame larger than the buffer blocks in fwrite with its only
	// reader stuck behind it. At 20x4 a frame is a few hundred bytes.
	winsize ws{};
	ws.ws_col = 20;
	ws.ws_row = 4;
	::ioctl(slave, TIOCSWINSZ, &ws);

	const QByteArray answer = "\033_Gi=31;OK\033\\"
	                          "\033[?2026;1$y"
	                          "\033P1+r524742=38\033\\"
	                          "\033]11;rgb:1c1c/1c1c/1c1c\033\\"
	                          "\033[6;19;10t"
	                          "\033[?62;4;22c";
	const ssize_t pre = ::write(master, answer.constData(), answer.size());
	(void)pre;

	const int keep_in = ::dup(0), keep_out = ::dup(1);
	fflush(stdout);
	::dup2(slave, 0);
	::dup2(slave, 1);

	QWidget win;
	auto *edit = new QLineEdit(&win);
	edit->setGeometry(0, 0, GridMetrics::cw() * 10, GridMetrics::ch());
	edit->setFocus();

	// Repeating, not singleShot: exec() calls processEvents() before
	// app.exec(), so a zero timer fires while there is no loop to quit and
	// the test hangs for ever. Steps rather than one deadline, so the
	// keystroke goes in after the loop is actually running.
	int step = 0;
	bool during = false;
	QTimer drive;
	drive.setInterval(10);
	QObject::connect(&drive, &QTimer::timeout, qApp, [&] {
		// Drain every tick. Nothing else reads the master during the run and
		// the scheduler writes a frame on every idle tick, so the buffer
		// fills and present() blocks inside fwrite.
		char sink[4096];
		while (::read(master, sink, sizeof(sink)) > 0) { }
		if (step == 1) {
			const ssize_t typed = ::write(master, "hi", 2);
			(void)typed;
		}
		during = during || is_tui_active();
		if (step >= 4) QCoreApplication::quit();
		++step;
	});
	drive.start();

	const bool active_before = is_tui_active();
	auto *qa = qobject_cast<QApplication *>(qApp);
	const int rc = qa ? Qtty::exec(*qa, win) : -1;
	drive.stop();
	const QString got = edit->text();
	const bool active_after = is_tui_active();

	fflush(stdout);
	::dup2(keep_in, 0);
	::dup2(keep_out, 1);
	::close(keep_in);
	::close(keep_out);
	::close(master);
	::close(slave);

	// Driven with a keystroke rather than merely started and stopped:
	// starting proves construction, and a keystroke proves the wiring exec()
	// exists to do -- backend to router to widget, through the frame callback
	// exec() installs, whose call site was uncovered for the same reason.
	CHECK(rc == 0, "exec(app, win) runs and returns cleanly");
	// Read from INSIDE the run as well. False before and false after is
	// satisfied by a flag nothing ever sets, which is the whole of what the
	// flag is for -- is_tui_active() is how a widget knows not to take the
	// GUI path (section 10.1).
	CHECK(!active_before && during && !active_after,
	      "and the TUI flag is set for the run and cleared after it");
	CHECK(got == QStringLiteral("hi"),
	      "and a byte typed during the run reaches the widget");

	// ---- a quit key asks the window, and takes no for an answer ----
	//
	// The branch called qApp->quit() directly, so a QCloseEvent never
	// happened and every Qt application's "you have unsaved changes" --
	// a closeEvent() that calls ignore() -- was skipped in silence.
	// Measured through a real exec() with a window that refuses the
	// first close and accepts the second: closeEvent asked 0 times and
	// exec returned 0, the work gone.
	//
	// Through exec() because the quit itself is only observable with a
	// loop running: QCoreApplication::quit() is a no-op without one,
	// which is why the suite's other quit checks count what ARRIVES
	// instead.
	{
		struct Guarded : QWidget {
			int asked = 0;
			bool refuse_once = true;
			void closeEvent(QCloseEvent *e) override {
				++asked;
				if (refuse_once) { refuse_once = false; e->ignore(); return; }
				e->accept();
			}
		};
		const int m3 = ::posix_openpt(O_RDWR | O_NOCTTY);
		bool ok3 = m3 >= 0 && ::grantpt(m3) == 0 && ::unlockpt(m3) == 0;
		const char *n3 = ok3 ? ::ptsname(m3) : nullptr;
		const int s3 = n3 ? ::open(n3, O_RDWR | O_NOCTTY) : -1;
		ok3 = ok3 && s3 >= 0;
		if (!ok3) {
			printf("FAIL: could not make a pty for the close-on-quit run\n");
			++fails;
		} else {
			::fcntl(m3, F_SETFL, O_NONBLOCK);
			const int in3 = ::dup(0), out3 = ::dup(1);
			fflush(stdout);
			::dup2(s3, 0);
			::dup2(s3, 1);
			Guarded guarded;
			// A BUTTON rather than a field: Ctrl+C stands down where a
			// caret is, so a focused line edit would defeat the probe --
			// as the first version of this one did.
			auto *go = new QPushButton(QStringLiteral("Go"), &guarded);
			go->setGeometry(0, 0, 100, GridMetrics::ch());
			go->setFocus();
			int beat = 0;
			bool driver_stopped = false;
			QTimer pulse;
			pulse.setInterval(10);
			QObject::connect(&pulse, &QTimer::timeout, qApp, [&] {
				char sink[4096];
				while (::read(m3, sink, sizeof(sink)) > 0) { }
				if (beat == 1 || beat == 6) {
					const ssize_t typed = ::write(m3, "\003", 1);
					(void)typed;
				}
				if (beat >= 16) {
					driver_stopped = true;
					QCoreApplication::exit(7);
				}
				++beat;
			});
			pulse.start();
			auto *qa3 = qobject_cast<QApplication *>(qApp);
			const int rc3 = qa3 ? Qtty::exec(*qa3, guarded) : -1;
			pulse.stop();
			fflush(stdout);
			::dup2(in3, 0);
			::dup2(out3, 1);
			::close(in3);
			::close(out3);
			::close(m3);
			::close(s3);
			CHECK(guarded.asked == 2 && rc3 == 0 && !driver_stopped,
			      "a quit key asks the window to close, takes no for an "
			      "answer the first time and quits on the second, which is "
			      "what every Qt application's unsaved-changes prompt "
			      "depends on");
		}
	}

	// ---- the quit keys an exec() application can now change ----
	//
	// InputRouter::set_quit_keys() was reachable by nobody here: exec()
	// builds the router on its own stack and hands it out to no one, so
	// changing Ctrl-C and Ctrl-D meant reimplementing exec() entire.
	// project.md 0e carried that as the last adoption decision and
	// Qtty::set_quit_keys() closes it.
	//
	// Checked THROUGH exec(), because that is the whole claim: the
	// process-wide default has to reach a router the application never
	// sees. The key is typed into the pty exactly as "hi" is above, and
	// what says it worked is exec() returning before the driver's own
	// quit -- a quit nobody asked for otherwise.
	{
		const int m2 = ::posix_openpt(O_RDWR | O_NOCTTY);
		bool built = m2 >= 0 && ::grantpt(m2) == 0 && ::unlockpt(m2) == 0;
		const char *name2 = built ? ::ptsname(m2) : nullptr;
		const int s2 = name2 ? ::open(name2, O_RDWR | O_NOCTTY) : -1;
		built = built && s2 >= 0;
		if (!built) {
			printf("FAIL: could not make a pty for the quit-key run\n");
			++fails;
		} else {
			// NON-BLOCKING, which the fixture above sets and this one
			// omitted: the drain loop below reads until the master is
			// empty, and on a blocking fd "empty" means it waits for
			// ever. The suite's own watchdog caught it -- a hang, not a
			// slow machine, exactly as it says.
			::fcntl(m2, F_SETFL, O_NONBLOCK);
			const int in2 = ::dup(0), out2 = ::dup(1);
			fflush(stdout);
			::dup2(s2, 0);
			::dup2(s2, 1);
			QWidget qwin;
			auto *field = new QLineEdit(&qwin);
			field->setGeometry(0, 0, GridMetrics::cw() * 10,
			                   GridMetrics::ch());
			field->setFocus();
			// Spelled as a terminal sends it: no key code, the letter
			// in the text. That is what the guide tells an application
			// to write, and what this run will actually decode.
			const KeyEvent quit_on_q{0, QStringLiteral("q"), false,
			                         false, false};
			Qtty::set_quit_keys({quit_on_q});
			int tick = 0;
			bool driver_quit = false;
			QTimer drive2;
			drive2.setInterval(10);
			QObject::connect(&drive2, &QTimer::timeout, qApp, [&] {
				char sink[4096];
				while (::read(m2, sink, sizeof(sink)) > 0) { }
				if (tick == 1) {
					const ssize_t typed = ::write(m2, "q", 1);
					(void)typed;
				}
				// The fallback, so a failure is a red check rather than
				// a suite that never ends.
				if (tick >= 12) {
					driver_quit = true;
					QCoreApplication::quit();
				}
				++tick;
			});
			drive2.start();
			auto *qa2 = qobject_cast<QApplication *>(qApp);
			const int rc2 = qa2 ? Qtty::exec(*qa2, qwin) : -1;
			drive2.stop();
			fflush(stdout);
			::dup2(in2, 0);
			::dup2(out2, 1);
			::close(in2);
			::close(out2);
			::close(m2);
			::close(s2);
			// Put the default back before anything else in this process
			// builds a router.
			const KeyEvent back_c{Qt::Key_C, QString(), true, false, false};
			const KeyEvent back_d{Qt::Key_D, QString(), true, false, false};
			Qtty::set_quit_keys({back_c, back_d});
			CHECK(rc2 == 0 && !driver_quit && field->text().isEmpty(),
			      "a quit key named with Qtty::set_quit_keys() ends an "
			      "exec() run, which is the router an application never "
			      "sees taking an instruction it could not give before");
		}
	}

	// ---- a program's own signal handler is called ----
	{
		int m = -1, t = -1;
		CHECK(::openpty(&m, &t, nullptr, nullptr, nullptr) == 0,
		      "a terminal for a program with signal handlers of its own");
		const QByteArray fence = "\033[?62;22c";
		const ssize_t sent = ::write(m, fence.constData(), fence.size());
		(void)sent;
		fflush(stdout);
		const pid_t child = ::fork();
		if (child == 0) {
			::dup2(t, 0);
			::dup2(t, 1);
			static volatile sig_atomic_t came = 0;
			struct sigaction own {};
			sigemptyset(&own.sa_mask);
			own.sa_handler = [](int) {
				came = came + 1;
				const ssize_t n = ::write(1, "OWN", 3);
				(void)n;
			};
			sigaction(SIGTERM, &own, nullptr);
			signal(SIGHUP, SIG_IGN);
			signal(SIGINT, SIG_DFL);
			{
				Qtty::AnsiBackend backend;
				::raise(SIGTERM);
				::raise(SIGTERM);
				::raise(SIGHUP);
			}
			struct sigaction after {};
			sigaction(SIGTERM, nullptr, &after);
			::_exit(came == 2 && after.sa_handler == own.sa_handler ? 0 : 3);
		}
		::fcntl(m, F_SETFL, O_NONBLOCK);
		QByteArray wrote;
		int status = -1;
		// Drained as it goes: a full pty would hold the child for ever.
		for (int i = 0; i < 1000; ++i) {
			char buf[4096];
			const ssize_t n = ::read(m, buf, sizeof buf);
			if (n > 0) { wrote.append(buf, int(n)); continue; }
			if (::waitpid(child, &status, WNOHANG) == child) break;
			::usleep(10000);
			if (i == 999) { ::kill(child, SIGKILL); ::waitpid(child, &status, 0); }
		}
		for (char buf[4096];;) {
			const ssize_t n = ::read(m, buf, sizeof buf);
			if (n <= 0) break;
			wrote.append(buf, int(n));
		}
		::close(m);
		::close(t);
		printf("info: a program with its own handler: exited %d with %d, killed"
		       " by %d\n", WIFEXITED(status), WEXITSTATUS(status),
		       WIFSIGNALED(status) ? WTERMSIG(status) : 0);
		CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0,
		      "a program's own handler for SIGTERM is called each time and the"
		      " program goes on, and a signal it ignores stays ignored");
		const int own_at = wrote.indexOf("OWN");
		const int off = wrote.lastIndexOf("\033[?1049l", own_at);
		CHECK(own_at > 0 && off > wrote.lastIndexOf("\033[?1049h", own_at)
		      && wrote.indexOf("\033[?1049h", own_at) > own_at,
		      "with the terminal given back while the handler runs and taken"
		      " again after it");
	}

	// ---- a signal restores the terminal ----
	{
		// suspend() undoes everything resume() did and runs from the
		// destructor, which a signal does not reach. Measured before this,
		// with the backend running:
		//
		//   SIGINT=dfl SIGTERM=dfl SIGHUP=dfl SIGQUIT=dfl
		//   SIGSEGV=dfl SIGABRT=dfl
		//
		// So a kill from another window, a hangup, or a crash left the
		// terminal in raw mode, on the alternate screen, with mouse
		// reporting on -- and suspend()'s own comment says what that costs:
		// an escape burst into the user's shell on every click for the rest
		// of that shell's life.
		//
		// The disposition is what is checked rather than the effect. Sending
		// a real SIGSEGV to the test process to watch the bytes come out
		// would mean forking, and a suite that kills itself to make a point
		// is a worse trade than asking the kernel what is installed.
		auto disposition = [](int sig) {
			struct sigaction old {};
			sigaction(sig, nullptr, &old);
			return old.sa_handler;
		};
		const int fatal[] = { SIGINT, SIGTERM, SIGHUP, SIGQUIT,
			                  SIGSEGV, SIGABRT, SIGBUS, SIGFPE, SIGILL };

		// A known baseline, saved and put back. "Whatever the environment
		// had" was the first version and it does not work: an earlier
		// backend in this same suite leaves handlers installed if the
		// restore is broken, so "before" and "after" move together and a
		// sabotage of the restore reddened the wrong check. Two numbers that
		// move together cannot separate anything.
		//
		// The harness's own dispositions are saved and restored around the
		// block rather than clobbered: QtTest installs a stack-dump handler,
		// and a test that takes it away permanently would change how every
		// later crash reports.
		struct sigaction outer[sizeof(fatal) / sizeof(fatal[0])];
		for (size_t i = 0; i < sizeof(fatal) / sizeof(fatal[0]); ++i) {
			struct sigaction def {};
			def.sa_handler = SIG_DFL;
			sigemptyset(&def.sa_mask);
			sigaction(fatal[i], &def, &outer[i]);
		}
		int set_before = 0;
		for (int sig : fatal)
			if (disposition(sig) != SIG_DFL) ++set_before;

		int set_during = 0, still_set_after = 0;
		{
			Feeder feeder;
			Qtty::AnsiBackend backend;
			backend.resume();
			for (int sig : fatal)
				if (disposition(sig) != SIG_DFL) ++set_during;
			backend.suspend();
			for (int sig : fatal)
				if (disposition(sig) != SIG_DFL) ++still_set_after;
		}
		// A second cycle, in this block rather than relying on an earlier
		// one somewhere else in the suite. It asserts that a backend
		// installs the handlers again after another has given them back,
		// which is a property in its own right.
		//
		// It USED to catch a broken restore as well, and that claim is
		// withdrawn. Install and release were coupled by a "did I install"
		// flag, so a restore that never happened left the flag set and the
		// second backend installed nothing. They are coupled by a COUNT now
		// (2026-09-04), which returns to zero on suspend whether or not the
		// handlers were put back -- so this cycle installs either way and
		// the sabotage that used to redden it leaves it green.
		//
		// Measured by re-running that sabotage after the count landed, which
		// is the only thing that could have shown it: removing the restore
		// reddens "puts the previous handlers back" and "the last one out
		// still puts them back", and nothing else. The direct checks carry
		// it alone now.
		int set_second = 0;
		{
			Feeder feeder;
			Qtty::AnsiBackend backend;
			backend.resume();
			for (int sig : fatal)
				if (disposition(sig) != SIG_DFL) ++set_second;
			backend.suspend();
		}
		// NESTED, which is the case the two cycles above cannot see: they
		// run one backend at a time, so a release keyed on "did anybody
		// install" and one keyed on "is anybody still using it" behave
		// identically. With one backend inside another the two separate,
		// and the flag this used to be gave the OUTER backend's handlers
		// away when the inner one went out of scope -- it was still active
		// and still owned the terminal. Found by trying to move SIGWINCH
		// into this group; the fatal handlers had the same latent fault and
		// nothing here could express it.
		int set_with_inner_gone = 0, set_after_both = 0;
		{
			Feeder feeder;
			Qtty::AnsiBackend outer_backend;
			outer_backend.resume();
			{
				Qtty::AnsiBackend inner;
				inner.resume();
				inner.suspend();
			}
			for (int sig : fatal)
				if (disposition(sig) != SIG_DFL) ++set_with_inner_gone;
			outer_backend.suspend();
			for (int sig : fatal)
				if (disposition(sig) != SIG_DFL) ++set_after_both;
		}

		for (size_t i = 0; i < sizeof(fatal) / sizeof(fatal[0]); ++i)
			sigaction(fatal[i], &outer[i], nullptr);
		CHECK(set_during == int(sizeof(fatal) / sizeof(fatal[0])),
		      "a running backend handles every signal that ends a process");
		// Paired both ways: it was not already so, and it does not stay so.
		// A backend that suspends has given the terminal back, and a crash
		// after that is not its to tidy after.
		CHECK(set_before == 0,
		      "which it was not before the backend existed");
		CHECK(still_set_after == 0,
		      "and it puts the previous handlers back when it suspends");
		// Both directions again, and the second is what makes the first mean
		// anything: "still installed" is satisfied by a release that never
		// fires at all.
		CHECK(set_with_inner_gone == int(sizeof(fatal) / sizeof(fatal[0])),
		      "an inner backend suspending leaves the outer one's handlers");
		CHECK(set_after_both == 0,
		      "and the last one out still puts them back");
		CHECK(set_second == int(sizeof(fatal) / sizeof(fatal[0])),
		      "so a second backend installs them again, as it must");
	}

	// ---- raw mode takes the keys the driver would have eaten ----
	{
		// Measured by reading, then confirmed here: the raw-mode setup
		// cleared ICANON and ECHO and left ISIG and IXON alone. With ISIG on,
		// the terminal DRIVER turns Ctrl+C into SIGINT before a byte reaches
		// read_input() -- so InputRouter's quit keys, which default to
		// Ctrl+C, and the rule that makes Ctrl+C copy inside a text field,
		// could never see that chord from a real keyboard. With IXON on,
		// Ctrl+S freezes the terminal and the application looks hung.
		//
		// This is the first check in the file to run against a real tty. The
		// raw-mode path is gated on isatty(), and the pipe every other
		// fixture uses is not one -- which is why what termios left switched
		// on had never been looked at.
		Tty tty;
		if (!tty.ok()) {
			printf("FAIL: a pseudo-terminal could not be opened, so the raw"
			       " mode checks say nothing\n");
			++fails;
		} else {
			termios before {};
			tcgetattr(0, &before);
			// The premise: a fresh pty has them ON, so the checks below are
			// about this code turning them off rather than about a terminal
			// that never had them.
			CHECK((before.c_lflag & ISIG) && (before.c_iflag & IXON),
			      "a fresh terminal signals on Ctrl+C and flow-controls on Ctrl+S");
			{
				Qtty::AnsiBackend backend;
				backend.resume();
				termios during {};
				tcgetattr(0, &during);
				CHECK(!(during.c_lflag & ISIG),
				      "and a running backend takes Ctrl+C for itself");
				CHECK(!(during.c_iflag & IXON),
				      "and Ctrl+S, which would otherwise freeze the screen");
				CHECK(!(during.c_lflag & (ICANON | ECHO)),
				      "while still doing what it already did");
				backend.suspend();
			}
			termios after {};
			tcgetattr(0, &after);
			CHECK((after.c_lflag & ISIG) && (after.c_iflag & IXON),
			      "and gives them back when it suspends");

			// ---- job control ----
			// backend.h documents suspend() as being for "SIGTSTP / shelling
			// out" and nothing implemented it, so `kill -TSTP` stopped the
			// program with its shell looking at the alternate screen, in raw
			// mode, cursor hidden, mouse reporting on. Ctrl+Z is a key now
			// that ISIG is cleared, but the signal still arrives from
			// elsewhere.
			//
			// SIGCONT is checked by RAISING it, which a running process
			// simply handles -- so this is the effect and not just the
			// disposition. SIGTSTP cannot be: raising it would stop the test
			// suite, and a suite that suspends itself to make a point is a
			// worse trade than checking what is installed.
			{
				// WHAT THIS CHECK CANNOT PROVE, measured and stated rather
				// than left to be discovered. The signal handlers are
				// installed on the FIRST backend to take the terminal and
				// restored on the LAST to give it back, so while any other
				// backend in this block is still alive, suspend() restores
				// nothing -- and the assertion below is then true whatever
				// suspend() does. Sabotaged by deleting the restore
				// outright: the check still passed.
				//
				// It is kept because the value it DOES pin is real and was
				// being pinned wrongly before: see below. Making it
				// discriminating again means a block in which this backend
				// is the only owner, which is a restructuring of the
				// surrounding fixture rather than an edit to this line.
				// Read BEFORE this backend takes the terminal, so the check
				// below can assert that suspend() puts back what it FOUND
				// rather than a value this environment happens to have --
				// bash hands a command substitution's child SIGTSTP =
				// SIG_IGN, and asserting SIG_DFL made `out=$(make test)`
				// fail while `make test` passed.
				// A FORCED baseline, saved and put back, which is the
				// pattern this file already uses for the fatal-signal
				// dispositions a hundred lines below.
				//
				// Reading the ambient disposition and comparing before with
				// after cannot detect the defect it exists for, because that
				// defect contaminates the baseline: with the restore deleted
				// from suspend(), an EARLIER backend leaves qtty's handler
				// installed, so before, during and after all read the same
				// pointer and the comparison holds. Measured -- sabotaged,
				// all three printed 0x55922d8b84db.
				//
				// Forcing SIG_DFL breaks that loop: whatever an earlier
				// backend left, or the shell the suite was launched from
				// (bash hands a command substitution's child SIG_IGN, which
				// is why the original SIG_DFL assertion was wrong to read the
				// environment at all), this block starts from a value it set
				// itself.
				struct sigaction outer_tstp {};
				sigaction(SIGTSTP, nullptr, &outer_tstp);
				struct sigaction dfl {};
				dfl.sa_handler = SIG_DFL;
				sigemptyset(&dfl.sa_mask);
				sigaction(SIGTSTP, &dfl, nullptr);
				struct sigaction before_resume {};
				sigaction(SIGTSTP, nullptr, &before_resume);
				Qtty::AnsiBackend backend;
				backend.resume();
				struct sigaction tstp {}, cont {};
				sigaction(SIGTSTP, nullptr, &tstp);
				sigaction(SIGCONT, nullptr, &cont);
				CHECK(tstp.sa_handler != SIG_DFL && cont.sa_handler != SIG_DFL,
				      "a running backend answers a stop and a continue");

				// Hand the terminal back by hand, as a stop would, then let
				// the continue handler take it again.
				termios plain {};
				tcgetattr(0, &plain);
				plain.c_lflag |= (ICANON | ECHO | ISIG);
				plain.c_iflag |= IXON;
				tcsetattr(0, TCSANOW, &plain);
				termios given_back {};
				tcgetattr(0, &given_back);
				// The premise, so the claim below is about the handler and
				// not about a terminal that was never given back.
				CHECK(given_back.c_lflag & ISIG,
				      "and the terminal really is plain before the continue");

				raise(SIGCONT);
				termios resumed {};
				tcgetattr(0, &resumed);
				CHECK(!(resumed.c_lflag & ISIG) && !(resumed.c_iflag & IXON)
				      && !(resumed.c_lflag & (ICANON | ECHO)),
				      "and SIGCONT puts raw mode back, every flag of it");
				backend.suspend();
				struct sigaction after_suspend {};
				sigaction(SIGTSTP, nullptr, &after_suspend);
				// The RELATIONSHIP, not the value. suspend() restores the
				// disposition it found, whatever that was -- and this
				// asserted SIG_DFL, which is a fact about the environment
				// the suite was launched from rather than about suspend().
				//
				// Measured: bash hands a command substitution's child
				// SIGTSTP = SIG_IGN, so `out=$(make test)` failed this one
				// check and exited 2 while `make test` alone exited 0. Any
				// wrapper that captures the suite's output -- a script, a CI
				// agent -- reddened the build for a reason that had nothing
				// to do with the code.
				CHECK(after_suspend.sa_handler == before_resume.sa_handler
				      && before_resume.sa_handler == SIG_DFL,
				      "while suspending gives the stop signal back too");
				sigaction(SIGTSTP, &outer_tstp, nullptr);
			}
		}
	}

	// ---- the offscreen platform's own notice is counted, not repeated ----
	//
	// It is emitted whenever a layout is asked to shrink below its minimum,
	// which section 7's policy does routinely: over a hundred lines in one
	// run. On a terminal the handler already coalesced duplicates; with
	// stderr REDIRECTED, which is what every measurement does, each one
	// passed through -- and this project has twice counted its own checks
	// wrongly because one landed mid-line and cut a PASS in half.
	//
	// Asserted through fd 2, because that is where the damage happened. Both
	// halves matter: the repeats must go, and ONE line must remain, since a
	// handler that dropped the notice entirely would look identical here
	// while losing something a reader should know.
	{
		const QString path = QDir::temp().filePath(
		    QStringLiteral("qtty-noise-%1").arg(QCoreApplication::applicationPid()));
		fflush(stderr);
		const int saved = ::dup(2);
		const int to = ::open(qPrintable(path), O_WRONLY | O_CREAT | O_TRUNC, 0600);
		int emitted = 0;
		// Both descriptors are closed on every path. The first version
		// leaked `saved` when the open failed and the dup did not -- a
		// fixture that leaks a file descriptor on its error path is the
		// kind of thing that only shows up in a suite run long enough to
		// exhaust them.
		if (saved >= 0 && to < 0) ::close(saved);
		if (saved < 0 && to >= 0) ::close(to);
		if (saved >= 0 && to >= 0) {
			::dup2(to, 2);
			::close(to);
			for (int i = 0; i < 8; ++i) {
				qWarning("This plugin does not support propagateSizeHints()");
				++emitted;
			}
			Qtty::flush_deferred_messages();
			fflush(stderr);
			::dup2(saved, 2);
			::close(saved);
		}
		QFile f(path);
		QString got;
		if (f.open(QIODevice::ReadOnly)) got = QString::fromUtf8(f.readAll());
		f.remove();
		const int raw = got.count(QStringLiteral(
		    "This plugin does not support propagateSizeHints()"));
		const bool explained =
		    got.contains(QStringLiteral("does not propagate size hints"));
		const bool counted = got.contains(QStringLiteral("8 time(s)"));
		CHECK_LOGGED(emitted == 8 && raw == 0 && explained && counted,
		      "the platform's size-hint notice is explained once and"
		      " counted");
	}

	// ---- a diagnostic does not land on the frame ----
	{
		// Nothing installed a message handler, and qtty emits qWarning from
		// four places of its own -- the grid guard once per off-grid widget,
		// the contrast check once per offending cell. Qt adds more: a resize
		// below the layout minimum produced over a hundred
		// propagateSizeHints lines in one run. Measured with stderr on a
		// pseudo-terminal and the backend running: the warning's text
		// arrived on that terminal, in the middle of the frame, where
		// nothing repaints over it because the cell plane never changed.
		Tty tty;
		if (!tty.ok()) {
			printf("FAIL: no pseudo-terminal, so the diagnostic checks say"
			       " nothing\n");
			++fails;
		} else {
			fcntl(tty.master, F_SETFL, O_NONBLOCK);
			auto drain = [&] {
				QByteArray got;
				char buf[4096];
				for (;;) {
					const ssize_t n = ::read(tty.master, buf, sizeof(buf));
					if (n <= 0) break;
					got.append(buf, int(n));
				}
				return got;
			};
			fflush(stderr);
			const int saved_err = ::dup(2);
			::dup2(tty.slave, 2);
			Qtty::AnsiBackend backend;
			backend.resume();
			qWarning("qtty-probe: held back");
			fflush(stderr);
			const QByteArray during = drain();
			backend.suspend();          // gives the terminal back and flushes
			fflush(stderr);
			const QByteArray after = drain();
			CHECK(!during.contains("qtty-probe: held back"),
			      "a warning while the terminal is in use does not reach it");
			// The pair, and the reason this is deferral rather than
			// suppression: a diagnostic nobody ever sees is worse than one in
			// the wrong place.
			CHECK_LOGGED(after.contains("qtty-probe: held back"),
			      "and arrives once the terminal has been given back");

			// A repeated message is the normal case, not the exception: the
			// section 6 contrast check runs on every frame and warns for up
			// to eight cells each time, so one bad colour pair on a static
			// screen emits the same sentence sixty times a second. A flat
			// buffer filled in under a second and turned everything after it
			// into "and N further messages" -- including the ones worth
			// reading.
			::dup2(tty.slave, 2);
			Qtty::AnsiBackend again;
			again.resume();
			for (int i = 0; i < 500; ++i) qWarning("qtty-probe: repeated");
			qWarning("qtty-probe: the one that matters");
			again.suspend();
			fflush(stderr);
			const QByteArray repeats = drain();
			::dup2(saved_err, 2);

			CHECK_LOGGED(repeats.contains("qtty-probe: repeated (x500)"),
			      "five hundred of one message are held as one and a count");
			// The half that says why: a message arriving after a flood is
			// still readable. Five hundred flat would have overrun the cap
			// and this one would have been a number instead of a sentence.
			CHECK_LOGGED(repeats.contains("qtty-probe: the one that matters"),
			      "and a later message is not drowned by them");
			::close(saved_err);
		}
	}


	// ---- a frame leaves the terminal where it found it ----
	{
		// Every row is terminated with a reset except the LAST, which had no
		// terminator to carry one. Measured on a frame whose last cell was
		// coloured: the bytes ended "...[91m[44m[1mzzzz" and the terminal
		// kept bright red on blue, bold, for whatever came next.
		//
		// The first version of this probe coloured two cells of a four-cell
		// row, and the trailing spaces emitted their own reset for free --
		// it reported "no trailing reset" for a reason that had nothing to
		// do with the fault. A probe that does not create the condition it
		// tests is measuring its own fixture.
		Tty tty;
		if (!tty.ok()) {
			printf("FAIL: no pseudo-terminal, so the frame-tail check says"
			       " nothing\n");
			++fails;
		} else {
			fcntl(tty.master, F_SETFL, O_NONBLOCK);
			// The colour DEPTH is pinned, because the assertion below names
			// the ANSI-16 spellings of the two colours this frame uses and
			// the backend negotiates its depth from $TERM and $COLORTERM.
			// Measured: on TERM=xterm-256color -- and on screen-256color, and
			// with TERM unset -- it emits the 256-colour form instead and
			// this check went red, so `make check` failed on the commonest
			// terminal setting there is. Neighbouring blocks in this file
			// already pin TERM for exactly this reason.
			//
			// Pinned rather than made depth-agnostic on purpose: the claim
			// underneath is "a frame ends by putting the terminal back to
			// plain", and its premise is that the frame carried colour AT
			// ALL. Accepting any spelling would keep the premise true while
			// letting the two halves drift apart, which is what pinning one
			// known depth prevents.
			const QByteArray had_term = qgetenv("TERM");
			const QByteArray had_ct = qgetenv("COLORTERM");
			qputenv("TERM", "xterm");
			qunsetenv("COLORTERM");
			Qtty::AnsiBackend backend;
			backend.resume();
			fflush(stdout);
			const int saved = ::dup(1);
			::dup2(tty.slave, 1);
			CellBuffer b(4, 2);
			b.text(0, 0, QStringLiteral("ab"), Color(), Color(), Attrs());
			b.text(0, 1, QStringLiteral("zzzz"), Color::indexed(9),
			       Color::indexed(4), Attrs(Attr::Bold));
			backend.present(b, QRegion());
			fflush(stdout);
			::dup2(saved, 1);
			::close(saved);
			QByteArray out;
			char buf[8192];
			for (;;) {
				const ssize_t n = ::read(tty.master, buf, sizeof(buf));
				if (n <= 0) break;
				out.append(buf, int(n));
			}
			backend.suspend();
			// The fixture's own premise: the last cell really did carry a
			// colour, or "ends with a reset" is a claim about a frame that
			// had nothing to reset.
			CHECK(out.contains("\033[91m") && out.contains("\033[44m"),
			      "the last row of this frame really is coloured");
			CHECK(out.endsWith("\033[0m"),
			      "and the frame ends by putting the terminal back to plain");
			if (had_term.isEmpty()) qunsetenv("TERM");
			else qputenv("TERM", had_term);
			if (!had_ct.isEmpty()) qputenv("COLORTERM", had_ct);
		}
	}

	// The pty capture fixture, at function scope because TWO blocks use
	// it: the OSC 52 checks below and the cursor-shape checks further
	// down. One fixture rather than two, so the descriptor discipline in
	// its comment -- and the warning about asserting while fd 1 is
	// redirected -- is stated once and cannot drift between copies.
	struct WireCapture {
		int master = -1, slave = -1, saved_out = -1, sink = -1;
		WireCapture() {
			if (::openpty(&master, &slave, nullptr, nullptr, nullptr) != 0)
				return;
			::fcntl(master, F_SETFL, O_NONBLOCK);
			char name[] = "/tmp/qtty-osc52-XXXXXX";
			sink = ::mkstemp(name);
			if (sink >= 0) ::unlink(name);
			fflush(stdout);
			saved_out = ::dup(1);
			::dup2(slave, 1);
		}
		bool ok() const { return slave >= 0 && sink >= 0 && saved_out >= 0; }
		// Everything written from here on goes to the file instead.
		void to_file() { fflush(stdout); ::dup2(sink, 1); }
		QByteArray taken() {
			fflush(stdout);
			const off_t end = ::lseek(sink, 0, SEEK_CUR);
			QByteArray out;
			if (end > 0) {
				::lseek(sink, 0, SEEK_SET);
				out.resize(int(end));
				const ssize_t n = ::read(sink, out.data(), size_t(end));
				out.resize(int(n > 0 ? n : 0));
			}
			// Truncated, so each check reads only its own write.
			const int rc = ::ftruncate(sink, 0);
			(void)rc;
			::lseek(sink, 0, SEEK_SET);
			return out;
		}
		// Idempotent, and called by hand before the CHECKs rather than
		// left to the destructor: the backend has to be destroyed while
		// the descriptor is still diverted, or suspend()'s mode resets
		// land in the middle of this suite's own output.
		void restore() {
			fflush(stdout);
			if (saved_out >= 0) {
				::dup2(saved_out, 1);
				::close(saved_out);
				saved_out = -1;
			}
		}
		~WireCapture() {
			restore();
			if (sink >= 0) ::close(sink);
			if (slave >= 0) ::close(slave);
			if (master >= 0) ::close(master);
		}
	};
	// ---- one picture, encoded once ------------------------------------------
	//
	// present() re-encoded every placement on every frame that carried any
	// cell damage, because compositor.cpp calls it whenever the damage region
	// is non-empty -- so a clock ticking in a corner re-encoded every picture
	// on the screen. Measured against the release library on a 40x12-cell
	// placement, best of twenty, four rounds:
	//
	//     one flat colour       3.6 -   4.6 ms      339 bytes
	//     a line chart          4.8 -   6.5 ms    3 234 bytes
	//     a smooth gradient   146   - 180   ms   15 795 bytes
	//
	// against design.md section 11's 16 ms local budget. So a photographic
	// placement was roughly ten times the entire frame budget, every frame,
	// for a picture that had not changed -- and even a flat one was a quarter
	// of it.
	//
	// The INVARIANT is asserted first: the same frame must put the same bytes
	// on the wire with a cache as without one. Then the ways a key short of a
	// field serves a STALE picture, which are the checks that matter, because
	// a wrong picture is worse than a slow one. The saving is last, and is
	// the only one of the six a duration can see at all.
	//
	// ITS OWN PTY, AND NOTHING ELSE ALIVE ON IT. The first version of this
	// block sat inside the long pty fixture above, and the cell-size half
	// could not work there: that fixture's `live` backend is active for
	// everything below it, its QSocketNotifier is on descriptor 0, and the
	// reply this feeds in goes to whichever backend the event loop reaches
	// first. That file already records the same hazard twice for SIGWINCH;
	// this is the input channel's version of it.
	{
		int master = -1, slave = -1;
		if (::openpty(&master, &slave, nullptr, nullptr, nullptr) != 0) {
			printf("FAIL: no pty for the image cache fixture\n");
			++fails;
		} else {
			::fcntl(master, F_SETFL, O_NONBLOCK);
			const QByteArray had_term = qgetenv("TERM");
			const QByteArray had_tmux = qgetenv("TMUX");
			const QByteArray had_gfx = qgetenv("QTTY_GRAPHICS");
			// $TERM explicitly and $TMUX away, as the fixture above does and
			// for the same reason: this machine's is "screen", which
			// inside_tmux() correctly reads as a multiplexer.
			qputenv("TERM", "xterm");
			qunsetenv("TMUX");
			qputenv("QTTY_GRAPHICS", "sixel");
			winsize ws{};
			ws.ws_col = 80;
			ws.ws_row = 24;
			::ioctl(slave, TIOCSWINSZ, &ws);
			// A terminal whose cell is 10x19, pre-loaded so it is already
			// readable when the constructor asks. Deliberately WITHOUT the
			// kitty acknowledgement the fixture above sends: with it, and a
			// colour depth that can carry an image id, placements would go
			// out as Unicode placeholders and never reach an encoder here.
			const QByteArray hello = "\033[?2026;1$y"
			                         "\033]11;rgb:1c1c/1c1c/1c1c\033\\"
			                         "\033[6;19;10t"
			                         "\033[?62;4;22c";
			{
				const ssize_t wh = ::write(master, hello.constData(),
				                           hello.size());
				(void)wh;
			}
			// A FILE for the frames, not the pty, and that is not a
			// preference: a photographic sixel is tens of kilobytes, a pty
			// holds a few, and nothing drains it while present() is writing
			// -- so the write blocks for ever and the suite HANGS rather
			// than fails. The fixture above records that costing a bisect.
			char sink_name[] = "/tmp/qtty-imgcache-XXXXXX";
			const int sink = ::mkstemp(sink_name);
			if (sink >= 0) ::unlink(sink_name);
			const int keep_in = ::dup(0), keep_out = ::dup(1);
			fflush(stdout);
			::dup2(slave, 0);
			::dup2(slave, 1);
			if (sink < 0) {
				fflush(stdout);
				::dup2(keep_in, 0);
				::dup2(keep_out, 1);
				printf("FAIL: no sink for the image cache fixture\n");
				++fails;
			} else {
				char drain[4096];
				// What went down fd 1 since the last call, the file
				// truncated afterwards so each frame is read on its own.
				const auto taken = [&] {
					fflush(stdout);
					QByteArray got;
					const off_t end = ::lseek(sink, 0, SEEK_CUR);
					if (end > 0) {
						::lseek(sink, 0, SEEK_SET);
						got.resize(int(end));
						const ssize_t n = ::read(sink, got.data(),
						                         size_t(end));
						got.resize(int(n > 0 ? n : 0));
					}
					const int rc = ::ftruncate(sink, 0);
					(void)rc;
					::lseek(sink, 0, SEEK_SET);
					// Asked by the clock and not by the frame (8.857).
					got.replace("\033[5n", "");
					return got;
				};
				// Every DCS payload in a frame, so that two placements in ONE
				// frame can be compared against each other rather than
				// against a literal nobody can maintain.
				const auto sixels = [](const QByteArray &wire) {
					QVector<QByteArray> out;
					int at = 0;
					for (;;) {
						const int b = wire.indexOf("\033P", at);
						if (b < 0) break;
						int e = wire.indexOf("\033\\", b);
						if (e < 0) e = wire.size();
						out.append(wire.mid(b, e - b));
						at = e + 2;
					}
					return out;
				};
				// The same for the other tier, whose frames are OSC rather
				// than DCS and end at a BEL.
				const auto iterms = [](const QByteArray &wire) {
					QVector<QByteArray> out;
					int at = 0;
					for (;;) {
						const int b = wire.indexOf("\033]1337;", at);
						if (b < 0) break;
						int e = wire.indexOf('\a', b);
						if (e < 0) e = wire.size();
						out.append(wire.mid(b, e - b));
						at = e + 1;
					}
					return out;
				};

				const int icw6 = GridMetrics::cw();
				const int ich6 = GridMetrics::ch();
				// A gradient rather than a fill, at the size the measurement
				// above was taken at. The encoder's cost is in the colours:
				// a flat picture is the cheap case, and choosing it would
				// make the saving look small and the timing check fragile.
				QImage photo(icw6 * 40, ich6 * 12, QImage::Format_ARGB32);
				for (int y = 0; y < photo.height(); ++y) {
					QRgb *row = reinterpret_cast<QRgb *>(photo.scanLine(y));
					for (int x = 0; x < photo.width(); ++x)
						row[x] = qRgb(x * 255 / photo.width(),
						              y * 255 / photo.height(),
						              (x + y) * 255
						              / (photo.width() + photo.height()));
				}
				QImage flat(icw6 * 40, ich6 * 12, QImage::Format_ARGB32);
				flat.fill(QColor(200, 30, 10));
				// Two halves in different colours, so that a crop of one
				// half cannot encode to the same bytes as the whole however
				// the quantiser rounds.
				QImage halves(icw6 * 4, ich6 * 2, QImage::Format_ARGB32);
				for (int y = 0; y < halves.height(); ++y) {
					QRgb *row = reinterpret_cast<QRgb *>(halves.scanLine(y));
					for (int x = 0; x < halves.width(); ++x)
						row[x] = x * 2 < halves.width()
						    ? qRgb(20, 180, 90) : qRgb(180, 20, 90);
				}
				const QPixmap pm_photo = QPixmap::fromImage(photo);
				const QPixmap pm_flat = QPixmap::fromImage(flat);
				const QPixmap pm_half = QPixmap::fromImage(halves);
				const auto place = [](const QPixmap &p, const QRect &at) {
					CellImage ci;
					ci.key = quint64(p.cacheKey());
					ci.cell_rect = at;
					ci.pixmap = p;
					return ci;
				};
				// Each picture keeps ONE cell_rect for the whole fixture. A
				// placement that MOVES degrades to the half-block mosaic
				// under design.md section 5.7's settle policy, which emits
				// no pixels at all -- so a fixture that moved one would be
				// asserting about frames that never reached an encoder.
				const QRect at_big(2, 1, 40, 12);
				const QRect at_half(0, 14, 4, 2);
				// The crop pair, and the two rectangles are chosen so that
				// only the CROP differs. The obvious fixture -- one
				// placement whole and the same one clipped -- cannot
				// discriminate, because clipping moves the source rectangle
				// and the visible cell extent together, so two keys that
				// carry either field stay distinct and the cache never
				// collides. Measured: with the crop deliberately dropped
				// from the key, that fixture stayed green and the sabotage
				// spec reported the code broken with nothing noticing.
				//
				// So both of these occupy TWO cells: one of them the whole
				// picture over two cells, the other four cells' worth
				// clipped down to its right half. Same extent, different
				// source, and the key has exactly one field left that can
				// tell them apart.
				const QRect at_narrow(0, 12, 2, 2);
				const QRect at_clipped(-2, 14, 4, 2);

				CellBuffer f_photo(60, 16);
				f_photo.images.append(place(pm_photo, at_big));
				CellBuffer f_flat(60, 16);
				f_flat.images.append(place(pm_flat, at_big));
				CellBuffer f_two(60, 16);
				f_two.images.append(place(pm_flat, at_big));
				f_two.images.append(place(pm_half, at_half));
				// The same image key twice in ONE frame, one of them clipped
				// by the viewport. Two source rectangles under one identity,
				// with no second frame and no clock -- which is what makes
				// it reachable at all, since moving a placement to clip it
				// would degrade the frame to the mosaic.
				CellBuffer f_crop(60, 16);
				f_crop.images.append(place(pm_half, at_narrow));
				f_crop.images.append(place(pm_half, at_clipped));
				// The other tier's fixture: one picture at one crop over two
				// different cell extents, both wholly on the grid.
				CellBuffer f_extent(60, 16);
				f_extent.images.append(place(pm_half, at_half));
				f_extent.images.append(place(pm_half, QRect(10, 14, 8, 2)));

				QByteArray wire_first, wire_again, wire_changed;
				QByteArray wire_before_cell, wire_after_cell;
				QVector<QByteArray> cropped, stretched;
				int held_photo = 0, held_changed = 0;
				int held_two = 0, held_again = 0;
				double first_ms = 0.0, again_ms = 0.0;
				QSize cell_first, cell_moved;
				// Every backend is born and dies with descriptor 1 on the
				// pty. It decides once whether stdout is a terminal, and its
				// destructor hands the terminal back -- so one destroyed on
				// the real stdout writes its mode resets into the middle of
				// this suite's own output.
				{
					AnsiBackend ic;
					Recorder ic_rec;
					ic.set_event_sink(&ic_rec);
					cell_first = ic.capabilities().cell_px;
					while (::read(master, drain, sizeof(drain)) > 0) { }
					fflush(stdout);
					::dup2(sink, 1);

					QElapsedTimer spent;
					spent.start();
					ic.present(f_photo, QRegion());
					first_ms = double(spent.nsecsElapsed()) / 1e6;
					wire_first = taken();
					spent.restart();
					ic.present(f_photo, QRegion());
					again_ms = double(spent.nsecsElapsed()) / 1e6;
					wire_again = taken();
					held_photo = ic.cached_images();

					ic.present(f_flat, QRegion());
					wire_changed = taken();
					held_changed = ic.cached_images();
					ic.present(f_two, QRegion());
					(void)taken();
					held_two = ic.cached_images();
					ic.present(f_flat, QRegion());
					(void)taken();
					held_again = ic.cached_images();

					ic.present(f_crop, QRegion());
					cropped = sixels(taken());

					// The other tier, and the one key field that is
					// load-bearing only there. OSC 1337 states an image's
					// size in CELLS, so one picture at one crop stretched
					// over two different cell extents is two different sets
					// of bytes. On sixel those same two placements really
					// are one encode and share an entry, which is the cache
					// working -- so the extent is the field sixel cannot see
					// the absence of, and this is the check that can.
					//
					// Scoped so its backend is gone before the cell-size
					// test: two live backends are two notifiers on
					// descriptor 0, and the one the event loop reaches first
					// takes the reply the other is waiting for.
					{
						fflush(stdout);
						::dup2(slave, 1);
						qputenv("QTTY_GRAPHICS", "iterm2");
						{
							const ssize_t wi = ::write(master,
							    hello.constData(), hello.size());
							(void)wi;
						}
						AnsiBackend i2;
						Recorder i2_rec;
						i2.set_event_sink(&i2_rec);
						(void)i2.capabilities();
						while (::read(master, drain, sizeof(drain)) > 0) { }
						fflush(stdout);
						::dup2(sink, 1);
						i2.present(f_extent, QRegion());
						stretched = iterms(taken());
						fflush(stdout);
						::dup2(slave, 1);
						qputenv("QTTY_GRAPHICS", "sixel");
					}
					::dup2(sink, 1);

					// The terminal's cell moves when its font size does, and
					// the answer arrives as an ordinary CSI on the input
					// channel -- the same route as the keys. dispatch_csi()
					// already drops the kitty upload cache there, which is
					// this same staleness at the tier that has a handle.
					ic.present(f_flat, QRegion());
					wire_before_cell = taken();
					{
						const QByteArray moved =
						    "\033[6;" + QByteArray::number(ich6 * 2) + ";"
						    + QByteArray::number(icw6 * 2) + "t";
						const ssize_t wm = ::write(master, moved.constData(),
						                           moved.size());
						(void)wm;
					}
					for (int i = 0; i < 50; ++i)
						QCoreApplication::processEvents();
					cell_moved = ic.capabilities().cell_px;
					ic.present(f_flat, QRegion());
					wire_after_cell = taken();
					fflush(stdout);
					::dup2(slave, 1);
				}

				fflush(stdout);
				::dup2(keep_in, 0);
				::dup2(keep_out, 1);
				// Both halves: the frame really did go out as sixel, and it
				// went out the same twice. "Equal" on its own is satisfied
				// by two empty captures, which is what a fixture whose tier
				// had fallen back to the mosaic would produce.
				CHECK(wire_first.contains("\033P0;1;0q")
				      && wire_first == wire_again,
				      "the same frame presented twice puts the same bytes on"
				      " the wire, cache or no cache");
				CHECK(!wire_changed.isEmpty() && wire_changed != wire_first,
				      "and a frame whose picture changed does not");
				CHECK(cropped.size() == 2 && cropped[0] != cropped[1],
				      "one image at two crops in one frame is two different"
				      " sixels, not the first one twice");
				// Named sizes rather than "they differ": two frames that
				// differed for the WRONG reason -- a crop that should not
				// have happened, say -- would satisfy inequality and fail
				// this.
				CHECK(stretched.size() == 2
				      && stretched[0].contains("width=4")
				      && stretched[1].contains("width=8"),
				      "and one image over two cell extents is two iTerm2"
				      " frames, each stating its own size");
				CHECK(held_photo == 1 && held_changed == 1 && held_two == 2
				      && held_again == 1,
				      "the cache holds what the last frame drew and nothing"
				      " it has stopped drawing");
				CHECK(cell_first == QSize(10, 19)
				      && cell_moved == QSize(icw6 * 2, ich6 * 2)
				      && cell_moved != cell_first,
				      "the terminal answers with a new cell size, which is"
				      " the next check's premise");
				CHECK(!wire_before_cell.isEmpty()
				      && wire_after_cell != wire_before_cell,
				      "and the same picture is re-encoded at the terminal's"
				      " new cell rather than served at the old one");
				printf("info: a 40x12-cell photographic placement: %.3f ms to"
				       " present, %.3f ms to present again unchanged\n",
				       first_ms, again_ms);
				// A duration is the weakest instrument in this file, and it
				// is the ONLY one that can see a cache whose output is
				// byte-identical. What makes this one trustworthy is the
				// margin: the encode is two orders of magnitude dearer than
				// everything else present() does for this frame. Measured
				// here, 203.985 ms and then 0.247 ms -- about 830 to one,
				// against a threshold of four. A machine running four other
				// builds stretched the same encode from 146 ms to 180 ms,
				// measured rather than guessed, which is nowhere near enough
				// to reach it, and the load would have to slow the cached
				// present by two hundredfold WITHOUT touching the first one.
				// A tighter
				// number would be a truer statement of the saving and a test
				// that goes red for reasons that are not the code's.
				//
				// Skipped under the instrument that multiplies durations, as
				// suite_budget's one asserted duration is and for the same
				// reason.
				if (!qEnvironmentVariableIsEmpty("QTTY_UNDER_VALGRIND")) {
					printf("SKIP: the encode saving measures the instrument"
					       " under valgrind, not the code\n");
				} else {
					CHECK(again_ms * 4 <= first_ms,
					      "and an unchanged picture costs a fraction of what"
					      " encoding it did");
				}
				::close(sink);
			}
			::close(keep_in);
			::close(keep_out);
			::close(master);
			::close(slave);
			if (had_term.isEmpty()) qunsetenv("TERM");
			else qputenv("TERM", had_term);
			if (!had_tmux.isEmpty()) qputenv("TMUX", had_tmux);
			if (had_gfx.isEmpty()) qunsetenv("QTTY_GRAPHICS");
			else qputenv("QTTY_GRAPHICS", had_gfx);
		}
	}

	// ---- one wire id per picture, and a key that carries the extent ---------
	//
	// Three faults of one shape, all in the image-transport path: a key that
	// had quietly dropped a field the thing it identifies depends on
	// (project.md section 8.253).
	//
	// The wire id was `quint32(ci.key & 0xFFFFFF) + 1`, and `ci.key` is
	// QPixmap::cacheKey(). Measured on Qt 6.8.2, which is what this builds
	// against: cacheKey is ((classKey << 56) | (ser_no << 32) | detach_no),
	// so the per-pixmap serial is in bits 32-55 and the low 32 bits are a
	// per-OBJECT detach counter that starts at the same value for every
	// pixmap built the same way. Three built as an application builds them
	// -- QImage, fill(), QPixmap::fromImage -- came back 0x0000000300000002,
	// 0x0000000400000002 and 0x0000000500000002. The mask kept the half with
	// no identity in it and threw away the half with all of it, so all three
	// went out as id 3.
	//
	// uploaded_ and upload_order_ were keyed on the full 64 bits and saw
	// three pictures correctly; only the wire collapsed them. So the second
	// a=T overwrote the first's data, both placements drew the same picture,
	// and retire_uploads() then emitted a delete for an id a LIVE placement
	// was still reading from.
	//
	// The id is minted per upload identity now, and the delete reads it back
	// out of the same map the upload put it in -- one derivation rather than
	// two that were wrong together.
	//
	// EVERY BACKEND IS BORN AND DIES WITH DESCRIPTOR 1 ON THE PTY, one at a
	// time, and the frames go to a FILE. Both are hazards this tree has
	// already paid for: a backend decides once whether stdout is a terminal
	// and hands the terminal back in its destructor, two live backends are
	// two notifiers on descriptor 0 and the first one the event loop reaches
	// takes the other's reply, and a photographic frame written into a pty
	// nobody is reading blocks inside present() for ever -- a hung suite
	// rather than a failing one. Nothing is asserted while fd 1 is diverted.
	{
		int master = -1, slave = -1;
		if (::openpty(&master, &slave, nullptr, nullptr, nullptr) != 0) {
			printf("FAIL: no pty for the image id fixture\n");
			++fails;
		} else {
			::fcntl(master, F_SETFL, O_NONBLOCK);
			const QByteArray had_term = qgetenv("TERM");
			const QByteArray had_tmux = qgetenv("TMUX");
			const QByteArray had_gfx = qgetenv("QTTY_GRAPHICS");
			// $TERM pinned, because this machine's is "screen" and
			// inside_tmux() correctly reads that as a multiplexer -- which
			// would put the direct-placement half of this block into the
			// placeholder tier without saying so.
			qputenv("TERM", "xterm");
			winsize iws{};
			iws.ws_col = 80;
			iws.ws_row = 24;
			::ioctl(slave, TIOCSWINSZ, &iws);
			// A kitty terminal that also answers true colour, because
			// use_placeholders() needs both: the id travels in a cell's
			// foreground colour and cannot survive 256.
			const QByteArray hello = "\033_Gi=31;OK\033\\"
			                         "\033[?2026;1$y"
			                         "\033P1+r524742=38\033\\"
			                         "\033]11;rgb:1c1c/1c1c/1c1c\033\\"
			                         "\033[6;19;10t"
			                         "\033[?62;4;22c";
			char id_sink_name[] = "/tmp/qtty-imgid-XXXXXX";
			const int sink = ::mkstemp(id_sink_name);
			if (sink >= 0) ::unlink(id_sink_name);
			const int keep_in = ::dup(0), keep_out = ::dup(1);
			fflush(stdout);
			::dup2(slave, 0);
			::dup2(slave, 1);
			if (sink < 0) {
				fflush(stdout);
				::dup2(keep_in, 0);
				::dup2(keep_out, 1);
				printf("FAIL: no sink for the image id fixture\n");
				++fails;
			} else {
				char drain[4096];
				const auto taken = [&] {
					fflush(stdout);
					QByteArray got;
					const off_t end = ::lseek(sink, 0, SEEK_CUR);
					if (end > 0) {
						::lseek(sink, 0, SEEK_SET);
						got.resize(int(end));
						const ssize_t n = ::read(sink, got.data(),
						                         size_t(end));
						got.resize(int(n > 0 ? n : 0));
					}
					const int rc = ::ftruncate(sink, 0);
					(void)rc;
					::lseek(sink, 0, SEEK_SET);
					// Asked by the clock and not by the frame (8.857).
					got.replace("\033[5n", "");
					return got;
				};
				// The CONTROL DATA of every APC graphics command in a
				// capture -- everything between ESC _ G and the semicolon
				// that ends it. The payload is deliberately left behind:
				// a transmission carries kilobytes of base64 and the
				// question here is only ever about the keys in the header.
				// Finding ESC _ G by search rather than at a fixed offset
				// is what makes this work inside tmux as well, where the
				// wrapper doubles every ESC.
				const auto controls = [](const QByteArray &wire) {
					QVector<QByteArray> out;
					int at = 0;
					for (;;) {
						const int b = wire.indexOf("\033_G", at);
						if (b < 0) break;
						int e = wire.indexOf(';', b);
						if (e < 0) e = wire.size();
						out.append(wire.mid(b + 3, e - b - 3));
						at = e + 1;
					}
					return out;
				};
				// The id a control string names, or -1 where it names none.
				// Not 0: an absent id and id 0 are different answers, and
				// collapsing them is the shape of fault this whole block is
				// about.
				const auto id_of = [](const QByteArray &ctrl) {
					const QList<QByteArray> fields = ctrl.split(',');
					for (const QByteArray &f : fields)
						if (f.startsWith("i=")) return f.mid(2).toInt();
					return -1;
				};
				const auto ids_where = [&](const QVector<QByteArray> &ctrls,
				                           const char *what) {
					QVector<int> out;
					for (const QByteArray &c : ctrls)
						if (c.contains(what)) out.append(id_of(c));
					return out;
				};
				// One backend at a time, constructed with the pty on
				// descriptor 1 so it decides it is talking to a terminal,
				// and destroyed there too. The frames in between go to the
				// file.
				const auto with_backend = [&](const char *gfx, bool tmux,
				                              auto &&body) {
					if (gfx) qputenv("QTTY_GRAPHICS", gfx);
					else qunsetenv("QTTY_GRAPHICS");
					if (tmux) qputenv("TMUX", "/tmp/qtty-fake-tmux,0,0");
					else qunsetenv("TMUX");
					fflush(stdout);
					::dup2(slave, 1);
					while (::read(master, drain, sizeof(drain)) > 0) { }
					const ssize_t wh = ::write(master, hello.constData(),
					                           hello.size());
					(void)wh;
					AnsiBackend be;
					Recorder be_rec;
					be.set_event_sink(&be_rec);
					(void)be.capabilities();
					while (::read(master, drain, sizeof(drain)) > 0) { }
					fflush(stdout);
					::dup2(sink, 1);
					(void)taken();           // whatever the constructor wrote
					body(be);
					fflush(stdout);
					::dup2(slave, 1);
				};

				const int idcw = GridMetrics::cw();
				const int idch = GridMetrics::ch();
				const auto fill_of = [](int w, int h, QRgb c) {
					QImage img(w, h, QImage::Format_ARGB32);
					img.fill(QColor::fromRgb(c));
					return img;
				};
				// Built the way an application builds one, which is the case
				// that collided. A QPixmap(w, h) constructed directly lands
				// on a different detach counter, so a fixture using those
				// would have been asking an easier question.
				const QImage img_a = fill_of(idcw * 2, idch * 2,
				                             qRgb(200, 30, 10));
				const QImage img_b = fill_of(idcw * 2, idch * 2,
				                             qRgb(10, 30, 200));
				const QPixmap pm_a = QPixmap::fromImage(img_a);
				const QPixmap pm_b = QPixmap::fromImage(img_b);
				const auto placed = [](const QPixmap &p, const QRect &at) {
					CellImage ci;
					ci.key = quint64(p.cacheKey());
					ci.cell_rect = at;
					ci.pixmap = p;
					return ci;
				};

				// -- two pictures, two ids ----------------------------------
				QVector<int> direct_ids;
				CellBuffer f_pair(20, 6);
				f_pair.images.append(placed(pm_a, QRect(0, 0, 2, 2)));
				f_pair.images.append(placed(pm_b, QRect(6, 0, 2, 2)));
				with_backend("kitty", false, [&](AnsiBackend &be) {
					be.present(f_pair, QRegion());
					direct_ids = ids_where(controls(taken()), "a=T");
				});

				// -- the same frame again: the cache must still cache -------
				QVector<int> again_sent, again_placed;
				with_backend("kitty", false, [&](AnsiBackend &be) {
					be.present(f_pair, QRegion());
					(void)taken();
					be.present(f_pair, QRegion());
					const QVector<QByteArray> c2 = controls(taken());
					again_sent = ids_where(c2, "a=T");
					again_placed = ids_where(c2, "a=p");
				});

				// -- the delete names a retired picture, not a live one -----
				//
				// retire_uploads() caps the terminal's copies at sixteen, so
				// the fixture has to push past it: eighteen throwaway
				// pictures one frame at a time, then a frame carrying two
				// live ones. Under the masked id every one of these is id 3,
				// so the deletes named exactly the picture being drawn.
				QVector<int> last_sent, last_deleted, all_deleted;
				with_backend("kitty", false, [&](AnsiBackend &be) {
					for (int i = 0; i < 18; ++i) {
						const QPixmap junk = QPixmap::fromImage(
						    fill_of(idcw * 2, idch * 2,
						            qRgb(5 + i * 7, 40, 90)));
						CellBuffer f(20, 6);
						f.images.append(placed(junk, QRect(0, 0, 2, 2)));
						be.present(f, QRegion());
						all_deleted += ids_where(controls(taken()), "d=I");
					}
					CellBuffer f_live(20, 6);
					f_live.images.append(placed(pm_a, QRect(0, 0, 2, 2)));
					f_live.images.append(placed(pm_b, QRect(6, 0, 2, 2)));
					be.present(f_live, QRegion());
					const QVector<QByteArray> cl = controls(taken());
					last_sent = ids_where(cl, "a=T");
					last_deleted = ids_where(cl, "d=I");
					all_deleted += last_deleted;
				});
				bool freed_a_live_one = false;
				for (const int d : last_deleted)
					if (last_sent.contains(d)) freed_a_live_one = true;
				// The two halves of the id are asserted separately, because
				// one sabotage can reach each. Deriving the id AGAIN in the
				// delete rather than reading back what the upload minted is
				// invisible to the check above -- the two derivations only
				// have to disagree, and a wrong one that names nobody frees
				// nothing rather than freeing the wrong thing. What it does
				// show is that every retirement names the SAME number, which
				// a per-picture id cannot do.
				const QSet<int> distinct_deleted(all_deleted.constBegin(),
				                                 all_deleted.constEnd());

				// -- the placeholder tier's extent --------------------------
				//
				// The transmission carries c=<cols>,r=<rows>, so the bytes
				// depend on the cell rectangle and the cache key did not.
				// One pixmap over two extents, then the second extent again.
				QVector<QByteArray> ph_first, ph_grown, ph_same;
				CellBuffer f_small(20, 8), f_large(20, 8);
				f_small.images.append(placed(pm_a, QRect(0, 0, 4, 2)));
				f_large.images.append(placed(pm_a, QRect(0, 0, 8, 3)));
				with_backend(nullptr, true, [&](AnsiBackend &be) {
					be.present(f_small, QRegion());
					ph_first = controls(taken());
					be.present(f_large, QRegion());
					ph_grown = controls(taken());
					be.present(f_large, QRegion());
					ph_same = controls(taken());
				});
				const auto transmits = [](const QVector<QByteArray> &cs) {
					QVector<QByteArray> out;
					for (const QByteArray &c : cs)
						if (c.contains("a=T")) out.append(c);
					return out;
				};
				const QVector<QByteArray> tx_first = transmits(ph_first);
				const QVector<QByteArray> tx_grown = transmits(ph_grown);
				const QVector<QByteArray> tx_same = transmits(ph_same);

				// -- the settle latch, end to end on the sixel tier ---------
				//
				// One pixmap at two rectangles. ScrollSettle kept one QRect
				// per key, so the two collapsed to whichever went in last,
				// every frame afterwards read the other one as a move, and
				// the debounce was refreshed for ever: sixel and iTerm2 fell
				// to the half-block mosaic on the second frame and stayed
				// there for the life of the program. FOUR frames, because
				// the second alone cannot tell a latch from a debounce that
				// is about to expire.
				QVector<int> sixel_counts;
				const QPixmap pm_twice = QPixmap::fromImage(
				    fill_of(idcw * 4, idch * 2, qRgb(20, 180, 90)));
				CellBuffer f_twice(40, 10);
				f_twice.images.append(placed(pm_twice, QRect(0, 0, 4, 2)));
				f_twice.images.append(placed(pm_twice, QRect(10, 4, 4, 2)));
				with_backend("sixel", false, [&](AnsiBackend &be) {
					for (int i = 0; i < 4; ++i) {
						be.present(f_twice, QRegion());
						sixel_counts.append(
						    taken().count(QByteArray("\033P0;1;0q")));
					}
				});

				// -- the other producer, which was never affected -----------
				//
				// cell_paint.cpp builds a PixelSurface placement's key by
				// hashing the harvested pixels rather than from cacheKey(),
				// and that hash is well distributed in its low bits -- so
				// the masked id did not collide there. The control says the
				// defect belonged to one producer rather than to placements
				// in general, which is what stops the fix being credited to
				// the wrong thing.
				//
				// CALLS THE PRODUCTION FUNCTION. This reproduced the hash
				// here as qHash over a QByteArray of the bits, which was the
				// right value while harvest() spelled it that way and became
				// a stand-in for a function it no longer matched when the
				// hash was replaced in 8.616. A control that reimplements
				// what it controls for stops being one silently: this would
				// have gone on passing, about the old hash, while saying the
				// new one was well distributed.
				const quint64 hkey_a = Qtty::content_hash(
				    img_a.constBits(), size_t(img_a.sizeInBytes()));
				const quint64 hkey_b = Qtty::content_hash(
				    img_b.constBits(), size_t(img_b.sizeInBytes()));
				QVector<int> surface_ids;
				CellBuffer f_surface(20, 6);
				{
					CellImage sa, sb;
					sa.key = hkey_a;
					sa.cell_rect = QRect(0, 0, 2, 2);
					sa.pixmap = pm_a;
					sb.key = hkey_b;
					sb.cell_rect = QRect(6, 0, 2, 2);
					sb.pixmap = pm_b;
					f_surface.images.append(sa);
					f_surface.images.append(sb);
				}
				with_backend("kitty", false, [&](AnsiBackend &be) {
					be.present(f_surface, QRegion());
					surface_ids = ids_where(controls(taken()), "a=T");
				});

				// -- AND THE SAME TWO PICTURES WITH `key` LEFT ALONE -------
				//
				// cell.h tells an application appending its own placement
				// that it "writes the three fields it knows about", and
				// `key` defaults to 0. Two different pictures of one size
				// therefore arrive carrying the SAME identity, which is the
				// one input wire_id_for() cannot recover from: it hands back
				// the id it already holds, nothing is re-uploaded, and the
				// second placement draws the first one's pixels.
				QVector<int> defaulted_ids;
				int defaulted_tx = 0;
				{
					CellBuffer f_default(20, 6);
					CellImage da, db;          // key left at its default
					da.cell_rect = QRect(0, 0, 2, 2);
					da.pixmap = pm_a;
					db.cell_rect = QRect(6, 0, 2, 2);
					db.pixmap = pm_b;
					f_default.images.append(da);
					f_default.images.append(db);
					with_backend("kitty", false, [&](AnsiBackend &be) {
						be.present(f_default, QRegion());
						const QVector<QByteArray> ctrls = controls(taken());
						defaulted_ids = ids_where(ctrls, "a=T");
						for (const QByteArray &c : ctrls)
							if (c.contains("a=T")) ++defaulted_tx;
					});
				}

				fflush(stdout);
				::dup2(keep_in, 0);
				::dup2(keep_out, 1);

				printf("info: the two cacheKeys are %016llx and %016llx --"
				       " distinct in bits 32-55 and identical in the low 24,"
				       " which is the collision\n",
				       (unsigned long long)pm_a.cacheKey(),
				       (unsigned long long)pm_b.cacheKey());
				CHECK((quint64(pm_a.cacheKey()) & 0xFFFFFF)
				          == (quint64(pm_b.cacheKey()) & 0xFFFFFF),
				      "two pixmaps an application built agree in the low 24"
				      " bits of their cacheKey, which is the next check's"
				      " premise");
				CHECK(direct_ids.size() == 2 && direct_ids[0] > 0
				      && direct_ids[1] > 0 && direct_ids[0] != direct_ids[1],
				      "and go out under two different kitty ids rather than"
				      " one picture overwriting the other");
				CHECK(again_sent.isEmpty() && again_placed.size() == 2,
				      "an unchanged frame re-places both pictures and"
				      " transmits neither");
				CHECK(last_sent.size() == 2 && !last_deleted.isEmpty()
				      && !freed_a_live_one,
				      "and the delete that retires an old picture does not"
				      " free one the same frame is still drawing from");
				CHECK(all_deleted.size() >= 2
				      && distinct_deleted.size() == all_deleted.size(),
				      "and each retirement names its own picture rather than"
				      " the one number every derivation arrives at");
				CHECK(tx_first.size() == 1 && tx_first[0].contains("c=4")
				      && tx_first[0].contains("r=2"),
				      "a placeholder transmission states the cell extent it"
				      " was made for, which is the next check's premise");
				CHECK(tx_grown.size() == 1 && tx_grown[0].contains("c=8")
				      && tx_grown[0].contains("r=3"),
				      "so the same pixmap at a new extent is transmitted"
				      " again at the new c x r");
				CHECK(tx_same.isEmpty(),
				      "and a frame that changed neither is transmitted not"
				      " at all");
				CHECK(sixel_counts == QVector<int>({2, 2, 2, 2}),
				      "one pixmap at two rectangles is two sixels on every"
				      " frame, not two and then the mosaic for ever");
				printf("info: the PixelSurface producer's keys are %016llx"
				       " and %016llx, low 24 bits %06x and %06x\n",
				       (unsigned long long)hkey_a, (unsigned long long)hkey_b,
				       unsigned(hkey_a & 0xFFFFFF),
				       unsigned(hkey_b & 0xFFFFFF));
				printf("info: two app-built placements with key left at its"
				       " default went out as %d transmission(s), ids %s\n",
				       defaulted_tx,
				       defaulted_ids.isEmpty()
				           ? "none"
				           : qPrintable(QStringLiteral("%1")
				                            .arg(defaulted_ids.size())));
				CHECK(defaulted_ids.size() == 2
				      && defaulted_ids[0] != defaulted_ids[1],
				      "two pictures an application appends without setting"
				      " key go out as two images, rather than the second"
				      " silently drawing the first one's pixels");
				CHECK((hkey_a & 0xFFFFFF) != (hkey_b & 0xFFFFFF)
				      && surface_ids.size() == 2
				      && surface_ids[0] != surface_ids[1],
				      "the content-addressed producer differs in the low 24"
				      " bits too, so it never collided and still does not");
				::close(sink);
			}
			::close(keep_in);
			::close(keep_out);
			::close(master);
			::close(slave);
			if (had_term.isEmpty()) qunsetenv("TERM");
			else qputenv("TERM", had_term);
			if (had_tmux.isEmpty()) qunsetenv("TMUX");
			else qputenv("TMUX", had_tmux);
			if (had_gfx.isEmpty()) qunsetenv("QTTY_GRAPHICS");
			else qputenv("QTTY_GRAPHICS", had_gfx);
		}
	}

	// ---- OSC 52: the clipboard going OUT -------------------------------------
	//
	// qtty decoded bracketed paste, so text came IN, and nothing ever went the
	// other way: there was no OSC 52 anywhere in the tree, and a QClipboard
	// write landed in Qt's in-process store and stopped there. Two surveyed
	// applications copy to the clipboard -- twelve call sites in one, three in
	// the other -- and neither could.
	//
	// Asserted on the BYTES, with the base64 decoded back rather than pinned as
	// a literal: a literal would be satisfied by an encoder that is wrong in
	// the same way twice.
	//
	// NOTHING IS CHECKED WHILE fd 1 IS REDIRECTED. The first version of this
	// block put its CHECKs inside, and all six PASS lines went into the file
	// it was capturing -- the run reported eleven failures and printed five,
	// and the six that were invisible were the ones under test. That is the
	// warning the Tty fixture above already carries, walked into anyway. So
	// every write is collected into a local here, the descriptor goes back,
	// and only then is anything asserted.
	{
		// Two descriptors, and they are not interchangeable. The backend
		// decides once, in resume(), whether stdout is a terminal, and this is
		// gated on that -- so it has to be CONSTRUCTED with a pty on fd 1.
		// The bytes are then collected into a file rather than out of the pty,
		// because a payload at the size bound is 266,680 bytes and a pty's
		// buffer is a few tens of kilobytes: fwrite would block with its only
		// reader on the same thread, which is a hang rather than a failure.
		// The file is unlinked at once, so nothing survives the block, and its
		// size is bounded by the same limit the checks below pin.

		// The payload out of a captured write, decoded. Returns a null
		// QByteArray when there is no OSC 52 in it at all, which is a
		// different answer from an empty payload and has to stay so: an
		// OSC 52 whose data is not base64 CLEARS the selection.
		const auto payload_of = [](const QByteArray &wire, char selection) {
			QByteArray opener = "\033]52;";
			opener += selection;
			opener += ';';
			const int at = wire.indexOf(opener);
			if (at < 0) return QByteArray();
			const int from = at + opener.size();
			int end = wire.indexOf("\033\\", from);
			if (end < 0) end = wire.indexOf('\007', from);
			if (end < 0) return QByteArray();
			return QByteArray::fromBase64(wire.mid(from, end - from));
		};

		WireCapture cap;
		// Asked ONCE, before anything moves. restore() clears the saved
		// descriptor, so cap.ok() answers false afterwards -- and the first
		// version of this block asked it again on the far side, took the
		// false, and SKIPPED all nine checks in silence. The run reported
		// five failures and nine checks that were never run print exactly
		// like nine that were never written.
		const bool built = cap.ok();
		// The PUBLIC answer, so the copies at and one past it below are what
		// pin it: an application that asks Qtty::clipboard_limit() and stays
		// within it is written, and one byte more is refused.
		const int cap_bytes = Qtty::clipboard_limit();
		const QString one = QStringLiteral("copy me");
		const QString wide =
		    QString::fromUtf8("h\xc3\xa9llo \xe4\xb8\x96 \xf0\x9f\x8e\x89");
		const QString via_qt = QStringLiteral("through QClipboard");
		QByteArray w_plain, w_wide, w_prim, w_qt, w_at, w_over, w_suspended;
		QByteArray w_image, w_html, w_empty, w_marked;
		QByteArray w_bell, w_bell_suspended;
		bool r_plain = false, r_at = false, r_over = false, r_suspended = false;
		if (built) {
			{
				AnsiBackend out_backend;
				cap.to_file();
				r_plain = out_backend.write_clipboard(one);
				w_plain = cap.taken();

				out_backend.write_clipboard(wide);
				w_wide = cap.taken();

				out_backend.write_clipboard(one,
				                            AnsiBackend::Selection::Primary);
				w_prim = cap.taken();

				QGuiApplication::clipboard()->setText(via_qt);
				QCoreApplication::processEvents();
				w_qt = cap.taken();

				r_at = out_backend.write_clipboard(
				    QString(cap_bytes, QLatin1Char('x')));
				w_at = cap.taken();
				g_said.clear();
				QtMessageHandler prev_h = qInstallMessageHandler(keep_message);
				r_over = out_backend.write_clipboard(
				    QString(cap_bytes + 1, QLatin1Char('x')));
				qInstallMessageHandler(prev_h);
				w_over = cap.taken();

				// A copy with NO text half. The wipe this pair exists
				// for: text() is empty for an image, an empty OSC 52
				// payload clears the terminal's selection, and the
				// watcher fires on every change -- so copying a picture
				// destroyed whatever the user had.
				{
					QImage img(4, 4, QImage::Format_RGB32);
					img.fill(Qt::red);
					QGuiApplication::clipboard()->setImage(img);
				}
				QCoreApplication::processEvents();
				w_image = cap.taken();

				// HTML alone, which is the same absence by a second
				// route -- a rich-text editor's copy, not an exotic one.
				{
					auto *rich = new QMimeData;
					rich->setHtml(QStringLiteral("<b>bold</b>"));
					QGuiApplication::clipboard()->setMimeData(rich);
				}
				QCoreApplication::processEvents();
				w_html = cap.taken();

				// An ECHO of a terminal paste, which has a text half
				// and must still not go out. The router mirrors an
				// arriving paste into QClipboard so Ctrl+V inside the
				// application agrees with the terminal, and forwarding
				// that back would replace the user's clipboard with a
				// middle-click's PRIMARY selection.
				//
				// Written here exactly as the router writes it, which is
				// what makes this the backend's half of the contract
				// rather than a test of both halves at once: the router
				// suite checks that a paste produces this, and this
				// checks what the backend does when it sees one.
				{
					auto *echo = new QMimeData;
					echo->setText(QStringLiteral("pasted, not copied"));
					echo->setData(
					    QLatin1String(terminal_paste_format()),
					    QByteArray("1"));
					QGuiApplication::clipboard()->setMimeData(echo);
				}
				QCoreApplication::processEvents();
				w_marked = cap.taken();

				// And the control that makes the pair a discrimination
				// rather than a silence: an application saying the text
				// is now EMPTY still reaches the terminal, because that
				// is a copy qtty can carry exactly.
				QGuiApplication::clipboard()->setText(QString());
				QCoreApplication::processEvents();
				w_empty = cap.taken();

				// The BELL, on the same wire and through the same
				// fixture: it is one byte rather than a burst of
				// base64, but it is gated on the same two things and
				// an ungated one arrives in the same wrong places.
				out_backend.bell();
				w_bell = cap.taken();

				out_backend.suspend();
				r_suspended = out_backend.write_clipboard(one);
				w_suspended = cap.taken();
				out_backend.bell();
				w_bell_suspended = cap.taken();
				out_backend.resume();
			}
			cap.restore();
		} else {
			printf("FAIL: could not build the clipboard capture\n");
			++fails;
		}

		if (built) {
			CHECK(r_plain && payload_of(w_plain, 'c') == one.toUtf8(),
			      "write_clipboard puts the text out as OSC 52 for selection c");
			// The FRAMING, separately, because a decoder that found the
			// payload has already assumed most of it. ST rather than BEL, as
			// caps_query() already writes for OSC 11 and OSC 4; measured to
			// round-trip through tmux 3.5a into xterm 398 either way.
			CHECK(w_plain.contains("\033]52;c;") && w_plain.endsWith("\033\\"),
			      "and frames it as ESC ] 52 ; c ; <base64> ST");
			// Not ASCII, because the wire is base64 of UTF-8 and an encoder
			// reaching for QString::toLatin1() would pass every check above.
			CHECK(payload_of(w_wide, 'c') == wide.toUtf8(),
			      "and carries non-ASCII text as base64 of UTF-8");
			// PRIMARY has to be reachable through this method and cannot be
			// reached any other way: measured, Qt's offscreen platform -- the
			// one qtty pins -- answers supportsSelection() false and refuses
			// setText(.., QClipboard::Selection) outright, so no clipboard
			// observer can ever see a PRIMARY write.
			CHECK(payload_of(w_prim, 'p') == one.toUtf8(),
			      "and the primary selection goes out as selection p");
			CHECK(!w_prim.contains("\033]52;c;"),
			      "and a primary copy does not also replace the clipboard");
			// The ideal the gap asked for: QClipboard::setText() alone, with
			// nothing else called, reaches the terminal.
			CHECK(payload_of(w_qt, 'c') == via_qt.toUtf8(),
			      "and a plain QClipboard::setText() reaches the terminal");
			// The bound. Refused rather than truncated, and the PAIR is what
			// makes it a bound rather than a number: one byte under goes out
			// whole, one byte over is not written at all.
			CHECK(r_at && payload_of(w_at, 'c').size() == cap_bytes,
			      "a copy exactly at the size bound goes out whole");
			CHECK(!r_over && !w_over.contains("\033]52;"),
			      "and one past it is REFUSED rather than silently truncated");
			// The wipe. NOT payload_of() == empty, which is what the bug
			// produced: the assertion is that no OSC 52 was written AT
			// ALL, because an empty payload is the destructive thing.
			CHECK(!w_image.contains("\033]52;"),
			      "a copy with no text half -- an image -- writes nothing,"
			      " an empty OSC 52 being a wipe of the user's clipboard");
			CHECK(!w_html.contains("\033]52;"),
			      "and so does HTML alone, which is a rich-text editor's"
			      " ordinary copy rather than an exotic one");
			// The echo. It HAS a text half, so hasText() lets it through
			// and only the marker stops it -- which is why this is a
			// separate check rather than a second case of the two above.
			CHECK(!w_marked.contains("\033]52;"),
			      "a mirrored terminal paste is not sent back out, an echo"
			      " of a middle click being a wipe of the user's clipboard");
			// The control, and it has to fail the way the bug failed: with
			// this check absent, a watcher that simply never wrote would
			// pass the two above and lose the feature instead.
			CHECK(w_empty.contains("\033]52;c;")
			      && payload_of(w_empty, 'c').isEmpty(),
			      "while an application setting the text to EMPTY is carried"
			      " out as an empty payload, which is what a clear means");
			// The SENTENCE, not just the refusal. A copy that does not
			// happen is invisible -- the selection is still highlighted and
			// the clipboard simply holds what it held before -- so this
			// message is the only thing that tells a user why, and it has
			// to name the size and the bound to be worth reading. Nothing
			// asserted it, which is the shape evidence.md names: pin the
			// message, because asserting that it refused leaves exactly the
			// half that rots.
			printf("info: refusing a copy said: %s\n", qPrintable(g_said));
			CHECK_LOGGED(g_said.contains(QStringLiteral("refused"))
			      && g_said.contains(QString::number(cap_bytes + 1))
			      && g_said.contains(QString::number(cap_bytes)),
			      "and says so, naming both the size refused and the bound "
			      "it broke");
			// suspend() hands the terminal to whatever the application shelled
			// out to, and read_winch() already refuses to write a geometry
			// query into an editor for exactly this reason -- the reply would
			// arrive at the editor as keystrokes. A clipboard write is worse,
			// being a burst of base64 nobody asked for.
			CHECK(!r_suspended && !w_suspended.contains("\033]52;"),
			      "and nothing is written while the terminal is suspended");

			// ---- the bell (8.239) ---------------------------------
			//
			// EXACT equality rather than a contains(), and that is the
			// check rather than pedantry: a bell is one C0 byte, so
			// "contains a BEL" would pass for an implementation that
			// wrote an OSC whose terminator happened to be one --
			// which is the only 0x07 this tree wrote before this, and
			// set_title() explicitly avoids even that because BEL is a
			// character a terminal may also ring. One byte, and it is
			// 0x07, says both halves at once.
			CHECK(w_bell == QByteArray(1, '\a'),
			      "bell() puts exactly one BEL on the wire and nothing"
			      " else");
			CHECK(w_bell.count('\a') == 1,
			      "and exactly one of them, a bell rung twice being an"
			      " annoyance rather than a signal");
			// suspend() hands the terminal to whatever the application
			// shelled out to. A BEL arriving then rings for the EDITOR
			// the user is in -- or is read as a keystroke by one -- and
			// is the same misdelivery read_winch() refuses a geometry
			// query for. A gate the code has is only a claim until
			// something watches it hold.
			CHECK(!w_bell_suspended.contains('\a'),
			      "and nothing is rung while the terminal is suspended,"
			      " the screen then belonging to whatever was shelled"
			      " out to");
		}
	}

	// A stream that is not a terminal is sent none of it, and this is the
	// tree's own line rather than a new one: setting a mode on something we do
	// not own and cannot reset is what the alternate-screen check above
	// refuses, while the FRAME is written to a pipe because that is what
	// `qtty-replay --ansi > corpus` asks for. A clipboard write is the first
	// kind -- it changes the user's system clipboard, which qtty does not own
	// and cannot put back.
	{
		int fds[2];
		if (::pipe(fds) == 0) {
			QByteArray on_pipe;
			{
				const int keep = ::dup(1);
				fflush(stdout);
				::dup2(fds[1], 1);
				{
					AnsiBackend b;
					b.write_clipboard(QStringLiteral("into a pipe"));
					b.bell();
				}
				fflush(stdout);
				::dup2(keep, 1);
				::close(keep);
			}
			::close(fds[1]);
			::fcntl(fds[0], F_SETFL, O_NONBLOCK);
			char buf[4096];
			ssize_t n;
			while ((n = ::read(fds[0], buf, sizeof(buf))) > 0)
				on_pipe.append(buf, int(n));
			::close(fds[0]);
			CHECK(!on_pipe.contains("\033]52;"),
			      "a stream that is not a terminal is sent no clipboard write");
			// And no bell either, for the same reason and with the
			// same asymmetry: nothing downstream of a pipe rings, so
			// the byte would only sit in somebody's captured corpus as
			// a control character their parser has to step over.
			CHECK(!on_pipe.contains('\a'),
			      "and no bell, nothing downstream of a pipe having one"
			      " to ring");
		} else {
			printf("FAIL: could not build the clipboard pipe\n");
			++fails;
		}
	}

	// ------------------------------------------ the title on the wire (sec 11)
	//
	// What the runtime check in suite_runtime cannot see: the BYTES. That one
	// proves a title change reaches the backend, and would pass just as
	// loudly against a backend that took the title and wrote nothing.
	{
		Tty tty;
		if (!tty.ok()) {
			printf("FAIL: no pseudo-terminal, so the title checks say"
			       " nothing\n");
			++fails;
		} else {
			fcntl(tty.master, F_SETFL, O_NONBLOCK);
			auto drain = [&] {
				fflush(stdout);
				QByteArray got;
				char buf[4096];
				for (;;) {
					const ssize_t n = ::read(tty.master, buf, sizeof(buf));
					if (n <= 0) break;
					got.append(buf, int(n));
				}
				return got;
			};
			// STDOUT this time, not stderr: a title is terminal control and
			// goes where the frames go. Restored before the first CHECK,
			// because a PASS line written onto the pseudo-terminal is a PASS
			// line nobody reads.
			fflush(stdout);
			const int saved_out = ::dup(1);
			::dup2(tty.slave, 1);

			Qtty::AnsiBackend backend;
			backend.resume();               // takes tty_out_ from fd 1
			const QByteArray entry = drain();
			const bool cap = backend.capabilities().title;

			backend.set_title(QStringLiteral("notes.txt"));
			const QByteArray plain = drain();

			// A title is APPLICATION DATA. A filename may hold a newline, and
			// a window title is whatever setWindowTitle() was given -- so an
			// escape inside one would otherwise close the OSC string early
			// and have the terminal execute what followed as a sequence of
			// its own. That is a terminal running text an application meant
			// only to display.
			backend.set_title(QStringLiteral("a\033]0;evil\007b\nc"));
			const QByteArray nasty = drain();

			backend.set_title(QString(4000, QLatin1Char('x')));
			const QByteArray huge = drain();

			backend.suspend();
			const QByteArray exit_bytes = drain();
			::dup2(saved_out, 1);
			::close(saved_out);

			CHECK(cap, "a backend that owns the terminal reports that it can "
			           "set a title");
			CHECK(plain == QByteArray("\033]2;notes.txt\033\\"),
			      "and writes the title as an OSC 2 string closed by ST");

			// Counting the ESCs is what separates stripping from not
			// stripping: two are the OSC framing, and a third could only
			// have come from the title.
			CHECK(nasty.count('\033') == 2,
			      "an escape inside a title does not reach the terminal");
			CHECK(!nasty.contains('\007') && !nasty.contains('\n')
			      && nasty.contains("a]0;evilb c"),
			      "nor any other control character, and what is left of the "
			      "title is still shown");
			// Bounded, because this goes out on every change and a terminal
			// has to hold it.
			CHECK(huge.size() < 400,
			      "and a title far longer than any titlebar is cut short");

			// The pair that makes setting one polite. Without the pop, the
			// shell prompt the user had before qtty ran does not come back.
			CHECK(entry.contains("\033[22;2t"),
			      "taking the terminal pushes the title it already had");
			CHECK(exit_bytes.contains("\033[23;2t"),
			      "and giving it back pops it");
		}
	}

	// ---- the caret's SHAPE on the wire (DECSCUSR) ----------------------------
	//
	// backend.h has declared CursorShape{Block, Underline, Bar, Hidden} and
	// taken a shape in set_cursor() from the start, and until now the
	// parameter was read once, to compare it against Hidden. Block,
	// Underline and Bar all emitted the same bytes -- a move and ESC[?25h --
	// so three of the four values were indistinguishable on the wire, and
	// two of them had no producer anywhere in the tree to be
	// indistinguishable FROM. An interface that accepts an argument and
	// discards it reports success exactly as loudly as one that honours it.
	//
	// Asserted on the BYTES rather than on the backend agreeing with itself.
	// A check reading some `last_shape()` accessor would pass against a
	// backend that stored the shape and wrote nothing, which is the defect
	// being closed here rather than a different one.
	//
	// NOTHING IS CHECKED WHILE fd 1 IS REDIRECTED, per the warning the OSC 52
	// block above pays for in full: every write is taken into a local, the
	// descriptor goes back, and only then does anything assert.
	{
		WireCapture cap;
		const bool built = cap.ok();
		QByteArray w_block, w_under, w_bar, w_same, w_hidden, w_leave;
		if (built) {
			{
				// Constructed BEFORE to_file(), because resume() decides once
				// whether stdout is a terminal and the file is not one.
				AnsiBackend b;
				cap.to_file();

				// The same cell each time, so the only thing that differs
				// between these three writes is the shape -- which is also
				// what makes them a control for the de-duplication below: a
				// backend that skipped them as identical would write nothing
				// at all and every one of the three checks would fail.
				b.set_cursor(QPoint(3, 1), CursorShape::Block);
				w_block = cap.taken();
				b.set_cursor(QPoint(3, 1), CursorShape::Underline);
				w_under = cap.taken();
				b.set_cursor(QPoint(3, 1), CursorShape::Bar);
				w_bar = cap.taken();

				// And now ASK FOR THE SAME THING AGAIN. The de-duplication
				// this must not defeat is a measurement rather than a
				// preference: render_now() calls set_cursor() after every
				// frame, and before the record existed an idle program wrote
				// 130 bytes a second for ever. Adding the shape to the write
				// without adding it to the record would have skipped every
				// shape CHANGE; adding it to neither would have written the
				// shape thirteen times a second.
				b.set_cursor(QPoint(3, 1), CursorShape::Bar);
				w_same = cap.taken();

				// Hiding is a different request from shaping, and must not
				// smuggle a shape out with it: a shape set here would be
				// sitting on a caret nobody can see, waiting for whatever
				// shows it next.
				b.set_cursor(std::nullopt, CursorShape::Hidden);
				w_hidden = cap.taken();

				// Destroyed while the descriptor is still diverted, per the
				// fixture's own note: ~AnsiBackend() calls suspend(), and
				// this is the write being asserted on.
				b.suspend();
				w_leave = cap.taken();
			}
			cap.restore();
		} else {
			printf("FAIL: could not build the cursor-shape capture\n");
			++fails;
		}

		if (built) {
			// Steady rather than blinking at every shape, which is the half a
			// reader cannot infer from "the shape is honoured": DECSCUSR's
			// odd parameters blink and its even ones do not, and a blink is a
			// timer inside the terminal that nothing in this suite can
			// observe or reproduce.
			CHECK(w_block.contains("\033[2 q"),
			      "a Block cursor asks the terminal for a steady block");
			CHECK(w_under.contains("\033[4 q"),
			      "an Underline cursor asks for a steady underline");
			CHECK(w_bar.contains("\033[6 q"),
			      "a Bar cursor asks for a steady bar");
			// The three are DIFFERENT, which is the property that was missing
			// and is not implied by any one of the checks above: each could
			// pass alone against a backend that emitted all three sequences
			// every time.
			CHECK(!w_block.contains("\033[6 q") && !w_bar.contains("\033[2 q"),
			      "and the three shapes are told apart on the wire, each "
			      "asking for its own and no other");

			CHECK(w_same.isEmpty(),
			      "asking twice for the cursor the terminal already has, "
			      "shape and all, still writes nothing");

			CHECK(w_hidden.contains("\033[?25l") && !w_hidden.contains(" q"),
			      "hiding the cursor hides it and asks for no shape");

			// The one a reader will most want to trust. A program that exits
			// leaving the user's caret a block has changed something that was
			// not its to change, and nothing tells the user what did it.
			CHECK(w_leave.contains("\033[0 q"),
			      "and giving the terminal back restores the caret the user "
			      "configured");
		}
	}

	// THE OUTPUT CHAIN AS A CHAIN. The comment above this file's typing
	// fixture says the input half was checked byte-to-widget and the chain
	// between the halves was covered nowhere; the same was true coming back
	// the other way, and less visibly. The budget fixture weighs what
	// present() emits and greps it for one row number and one glyph, which
	// is a spot check on a stream of hundreds of cells: a run addressed to
	// the wrong row, an attribute dropped, a reset emitted a cell early all
	// weigh the same and all pass.
	//
	// So: present a frame, read the bytes that went out, rebuild the cells
	// from them, and require the result to be the frame. Section 11 item 3
	// made this argument for the graphics encoders and measured it -- four of
	// five deliberate sabotages left every pre-existing structural check in
	// that file passing -- and the text plane had no equivalent.
	//
	// Glyphs and attributes only. Colour on the wire is what the terminal's
	// capabilities allow rather than what the cell holds -- a pen of
	// rgb(200,30,30) leaves as SGR 91 when nothing better can be asked for --
	// so comparing it here would be asserting the downgrade, which is a
	// different question with its own checks.
	{
		// CAPTURED THROUGH A PIPE, with no file and no temporary directory.
		// The budget fixture next door uses a file and says why -- a full
		// 200x60 frame is 33 KB and would block on a pipe nobody drains --
		// and these frames are at most a few hundred bytes against a 64 KiB
		// pipe buffer, so the warning does not reach them.
		//
		// It is not a convenience. The first draft wrote to a hardcoded path
		// under /tmp carrying one session's name, which on any other machine
		// fails to open: the capture comes back empty and all three checks go
		// red blaming the wire for a missing directory. The fix after that
		// was a QTemporaryDir and a SKIP branch for when it could not be
		// made -- correct, and a branch with no way to exercise it, since an
		// unwritable temp directory stops Qt long before this fixture runs.
		// A pipe needs no filesystem at all, so there is no branch to leave
		// untested and nothing to clean up.
		const auto emitted = [](const CellBuffer &f, const QRegion &damage,
		                        AnsiBackend *wire) {
			QByteArray raw;
			int fds[2];
			if (::pipe(fds) != 0) return raw;
			fflush(stdout);
			const int saved = ::dup(1);
			::dup2(fds[1], 1);
			wire->present(f, damage);
			fflush(stdout);
			::dup2(saved, 1);
			::close(saved);
			// The WRITE end closed before reading, or the read below waits
			// for an end-of-file that this process is itself holding open.
			::close(fds[1]);
			char buf[4096];
			for (;;) {
				const ssize_t n = ::read(fds[0], buf, sizeof buf);
				if (n <= 0) break;
				raw.append(buf, int(n));
			}
			::close(fds[0]);
			return raw;
		};
		// The COMPARISON, named once: which cells differ, and the first of
		// them spelled out. A count alone cannot be acted on.
		const auto differs = [](const CellBuffer &want, const CellBuffer &got,
		                        int *glyphs, int *attrs, QString *first) {
			*glyphs = *attrs = 0;
			for (int y = 0; y < want.rows(); ++y)
				for (int x = 0; x < want.cols(); ++x) {
					const Cell &a = want.at(x, y), &b = got.at(x, y);
					const bool g = a.ch != b.ch, t = a.attrs != b.attrs;
					if (g) ++*glyphs;
					if (t) ++*attrs;
					if ((g || t) && first->isEmpty())
						*first = QStringLiteral("%1,%2 sent '%3' attrs %4,"
						                        " read '%5' attrs %6")
						         .arg(x).arg(y).arg(a.ch)
						         .arg(int(a.attrs), 0, 16).arg(b.ch)
						         .arg(int(b.attrs), 0, 16);
				}
		};

		int total_glyph = 0, total_attr = 0;
		QString worst;
		const auto trip = [&](const CellBuffer &f) {
			AnsiBackend wire;
			const CellBuffer back = parse_frame(emitted(f, QRegion(), &wire),
			                                    f.cols(), f.rows());
			int g = 0, a = 0;
			QString first;
			differs(f, back, &g, &a, &first);
			total_glyph += g;
			total_attr += a;
			if (!first.isEmpty() && worst.isEmpty()) worst = first;
		};
		{
			CellBuffer f(10, 3);
			f.text(0, 0, QStringLiteral("hello"));
			f.text(0, 1, QStringLiteral("plain row"));
			f.text(0, 2, QStringLiteral("abc"));
			trip(f);
		}
		{
			// EVERY attribute, one per row, so a dropped one is named rather
			// than hidden behind a neighbour sharing its row's SGR run.
			CellBuffer f(12, 7);
			const Attr each[] = {Attr::Bold, Attr::Dim, Attr::Italic,
			                     Attr::Underline, Attr::Reverse, Attr::Strike,
			                     Attr::Blink};
			for (int i = 0; i < 7; ++i)
				f.text(0, i, QStringLiteral("mark"), Color(), Color(),
				       Attrs(each[i]));
			trip(f);
		}
		{
			// COMBINED and interleaved with plain cells, which is what makes
			// the emitter's run-coalescing part of the question: a reset
			// emitted one cell early or late shows up here and nowhere else.
			CellBuffer f(14, 2);
			f.text(0, 0, QStringLiteral("a"), Color(), Color(),
			       Attrs(Attr::Bold) | Attr::Underline | Attr::Reverse);
			f.text(2, 0, QStringLiteral("b"), Color(), Color(),
			       Attrs(Attr::Italic) | Attr::Strike);
			f.text(4, 0, QStringLiteral("c"));
			f.text(0, 1, QStringLiteral("d"), Color(), Color(),
			       Attrs(Attr::Bold) | Attr::Dim | Attr::Blink);
			trip(f);
		}
		printf("info: three frames out and back: %d glyph and %d attribute"
		       " mismatch(es)\n", total_glyph, total_attr);
		CHECK(total_glyph == 0,
		      "every glyph a frame carries survives the wire and comes back"
		      " in the cell it was sent from");
		if (total_attr != 0)
			printf("      condition: %s\n", qPrintable(worst));
		CHECK(total_attr == 0,
		      "and so does every attribute, which a byte count cannot see"
		      " and a grep for one glyph does not ask");

		// THE DAMAGE PATH, which is the half most able to be wrong: a frame
		// presented with its damage region carries only what changed, so it
		// is the addressing rather than the content that has to be right.
		// Applied on top of the first frame it must reproduce the second
		// exactly -- a run put on the wrong row leaves two faults, the cell
		// that did not change and the cell that should not have.
		{
			CellBuffer first(20, 5);
			for (int y = 0; y < 5; ++y)
				first.text(0, y, QStringLiteral("....................."));
			CellBuffer second(20, 5);
			for (int y = 0; y < 5; ++y)
				second.text(0, y, QStringLiteral("....................."));
			second.text(7, 3, QStringLiteral("X"), Color(), Color(),
			            Attrs(Attr::Bold));
			second.text(2, 1, QStringLiteral("yz"), Color(), Color(),
			            Attrs(Attr::Underline));
			AnsiBackend wire;
			CellBuffer shadow = parse_frame(emitted(first, QRegion(), &wire),
			                                20, 5);
			const QByteArray diff_bytes =
			    emitted(second, second.diff(first), &wire);
			parse_into(shadow, diff_bytes);
			int g = 0, a = 0;
			QString first_bad;
			differs(second, shadow, &g, &a, &first_bad);
			printf("info: a damage-limited frame is %lld byte(s) and leaves %d"
			       " glyph and %d attribute mismatch(es)\n",
			       qint64(diff_bytes.size()), g, a);
			if (g || a) printf("      condition: %s\n", qPrintable(first_bad));
			CHECK(g == 0 && a == 0,
			      "and a frame sent with only its damage region, applied"
			      " over the one before it, reproduces the whole frame --"
			      " which is what says the runs are addressed to the right"
			      " cells");
		}
	}

	// THE MOUSE CHAIN, END TO END. This file's typing fixture was written
	// because the decoder was checked exhaustively on one side and the
	// router on the other with nothing running a byte through both -- "the
	// one path a terminal library exists for" -- and it closed that for
	// KEYS only. The mouse was in the same state: the decoder is checked to
	// a recording sink ("SGR mouse press decodes with 0-based cell"), the
	// router is checked from hand-built events, and nothing drove a report
	// off the wire into the widget under the cell it names.
	//
	// Everything between is what that leaves unasserted: the wire's
	// one-based column becoming a zero-based cell, the cell becoming a pixel
	// point at its centre, and the hit test choosing a widget from it.
	{
		Feeder feeder;
		AnsiBackend backend;
		QWidget win;
		win.setAttribute(Qt::WA_DontShowOnScreen);
		win.resize(GridMetrics::cells(30, 6));
		int hit_a = 0, hit_b = 0, hit_c = 0;
		const auto button = [&win](int col, int row, int cols,
		                           const QString &name) {
			auto *p = new QPushButton(name, &win);
			p->setGeometry(col * GridMetrics::cw(), row * GridMetrics::ch(),
			               cols * GridMetrics::cw(), GridMetrics::ch());
			return p;
		};
		// PLACED SO THAT A TRANSPOSITION CANNOT PASS. A and B share a
		// column and differ by row; C differs in both and sits where the
		// transpose of its own cell is off the window entirely. Three
		// buttons at the same place would be satisfied by a chain that
		// ignored the coordinates.
		QPushButton *ba = button(0, 0, 10, QStringLiteral("A"));
		QPushButton *bb = button(0, 2, 10, QStringLiteral("B"));
		QPushButton *bc = button(15, 4, 10, QStringLiteral("C"));
		QObject::connect(ba, &QPushButton::clicked, [&hit_a] { ++hit_a; });
		QObject::connect(bb, &QPushButton::clicked, [&hit_b] { ++hit_b; });
		QObject::connect(bc, &QPushButton::clicked, [&hit_c] { ++hit_c; });
		struct Watch : QWidget {
			using QWidget::QWidget;
			int right = 0, wheel = 0;
			void mousePressEvent(QMouseEvent *e) override {
				if (e->button() == Qt::RightButton) ++right;
			}
			void wheelEvent(QWheelEvent *) override { ++wheel; }
		};
		Watch *watch = new Watch(&win);
		watch->setGeometry(0, GridMetrics::ch() * 5,
		                   GridMetrics::cw() * 30, GridMetrics::ch());
		win.show();
		QCoreApplication::processEvents();
		InputRouter router(&win);
		set_current_window(&win);
		backend.set_event_sink(&router);
		QCoreApplication::processEvents();
		const auto raw = [&](const QByteArray &b) {
			feeder.send(b);
			for (int i = 0; i < 30; ++i) QCoreApplication::processEvents();
		};
		// ONE-BASED on the wire: a report at cell (x, y) is sent as column
		// x + 1, row y + 1, which is the conversion under test and so is
		// written here rather than taken from a helper that shares it.
		const auto click = [&raw](int button_bit, int cell_x, int cell_y) {
			const QByteArray at = QByteArray::number(cell_x + 1) + ";"
			                    + QByteArray::number(cell_y + 1);
			raw("\033[<" + QByteArray::number(button_bit) + ";" + at + "M");
			raw("\033[<" + QByteArray::number(button_bit) + ";" + at + "m");
		};
		click(0, 5, 0);
		click(0, 5, 2);
		click(0, 20, 4);
		printf("info: a click in each of three buttons' cells gives"
		       " A=%d B=%d C=%d\n", hit_a, hit_b, hit_c);
		CHECK(hit_a == 1 && hit_b == 1 && hit_c == 1,
		      "a mouse report on the wire reaches the widget under the cell it"
		      " names, and only that one");
		click(0, 25, 0);                            // no widget there
		click(0, 5, 1);                             // the row between A and B
		printf("info: and after two clicks where nothing is, A=%d B=%d C=%d\n",
		       hit_a, hit_b, hit_c);
		CHECK(hit_a == 1 && hit_b == 1 && hit_c == 1,
		      "and a report naming a cell no widget covers clicks nothing,"
		      " which is what stops the check above passing on a chain that"
		      " clicks whatever it can find");
		// THE EDGES, which a click in the middle cannot discriminate: A
		// spans cells 0..9, so 0 and 9 are inside and 10 is the first that
		// is not. An off-by-one in the one-based conversion moves all three
		// by a column and leaves a middle-of-the-button click landing.
		const int before_first = hit_a;
		click(0, 0, 0);
		const int after_first = hit_a;
		click(0, 9, 0);
		const int after_last = hit_a;
		click(0, 10, 0);
		const int after_past = hit_a;
		printf("info: A's first cell +%d, its last +%d, the cell past it"
		       " +%d\n", after_first - before_first, after_last - after_first,
		       after_past - after_last);
		CHECK(after_first == before_first + 1 && after_last == after_first + 1
		      && after_past == after_last,
		      "and the wire's one-based column names the cell it means at both"
		      " edges of a widget, the cell past the end reaching nothing");
		// A RIGHT BUTTON and A WHEEL, each a decode of its own and a
		// delivery of its own -- the wheel arrives as bit 64 rather than as
		// a button at all, so a chain that mapped every report to a left
		// click would pass everything above and fail both of these.
		click(2, 6, 5);
		printf("info: a right button at row 5 arrives %d time(s) as a right"
		       " button\n", watch->right);
		CHECK(watch->right == 1,
		      "and a right button arrives as a right button rather than as"
		      " whatever the left one maps to");
		raw("\033[<64;6;6M");
		raw("\033[<65;6;6M");
		printf("info: two wheel reports arrive as %d wheel event(s)\n",
		       watch->wheel);
		CHECK(watch->wheel == 2,
		      "and a wheel report arrives as a wheel event, which is bit 64"
		      " and not a button");
		GridGuard::reset();
	}

	// THE THREE REMAINING SINKS, END TO END. ITerminalBackend::IEventSink
	// has six methods. on_key was joined to a widget by the typing fixture
	// above and on_mouse by the fixture below it; on_paste, on_resize and
	// on_focus_change were all still in the state this file's own comment
	// describes -- checked to a recording sink on the backend's side,
	// checked from a hand-built call on the router's, and joined nowhere.
	//
	// Three sinks in one fixture rather than three, because the hole is one
	// hole: the halves are exhaustively covered and the seam between them is
	// not, which is a property of the seam and not of any one event.
	{
		Feeder feeder;
		AnsiBackend backend;
		QWidget win;
		win.setAttribute(Qt::WA_DontShowOnScreen);
		win.resize(GridMetrics::cells(40, 8));
		auto *edit = new QLineEdit(&win);
		edit->setGeometry(0, 0, GridMetrics::cw() * 20, GridMetrics::ch());
		auto *doc = new QPlainTextEdit(&win);
		doc->setFrameShape(QFrame::NoFrame);
		doc->setGeometry(0, GridMetrics::ch() * 2,
		                 GridMetrics::cw() * 30, GridMetrics::ch() * 3);
		int pressed = 0;
		auto *btn = new QPushButton(QStringLiteral("Go"), &win);
		btn->setGeometry(0, GridMetrics::ch() * 6,
		                 GridMetrics::cw() * 10, GridMetrics::ch());
		QObject::connect(btn, &QPushButton::clicked, [&pressed] { ++pressed; });
		win.show();
		QCoreApplication::processEvents();
		InputRouter router(&win);
		set_current_window(&win);
		backend.set_event_sink(&router);
		const auto focus_on = [](QWidget *w) {
			w->setFocus();
			set_focus_widget(w);
			QCoreApplication::processEvents();
		};
		focus_on(edit);
		const auto raw = [&](const QByteArray &b) {
			feeder.send(b);
			for (int i = 0; i < 40; ++i) QCoreApplication::processEvents();
		};

		raw("\033[200~hello\033[201~");
		printf("info: a bracketed paste into a focused line edit leaves"
		       " '%s'\n", qPrintable(edit->text()));
		CHECK(edit->text() == QStringLiteral("hello"),
		      "a bracketed paste on the wire becomes text in the focused"
		      " widget");

		focus_on(doc);
		raw("\033[200~one\ntwo\033[201~");
		printf("info: and a paste carrying a newline leaves %d block(s):"
		       " '%s'\n", doc->document()->blockCount(),
		       qPrintable(doc->toPlainText().replace(QLatin1Char('\n'),
		                                             QLatin1Char('/'))));
		CHECK(doc->document()->blockCount() == 2
		      && doc->toPlainText() == QStringLiteral("one\ntwo"),
		      "and a newline inside one survives it, arriving as a line break"
		      " rather than ending the paste");

		// THE DISCRIMINATOR, and the two checks above need it: a path that
		// delivered pasted bytes as KEYS would satisfy both of them. With a
		// BUTTON focused a pasted space is a button press if it arrives as a
		// key, and nothing at all if it arrives as a paste -- a button
		// having nothing to paste into.
		focus_on(btn);
		raw("\033[200~a b\033[201~");
		printf("info: and a paste carrying a space, with a button focused,"
		       " presses it %d time(s)\n", pressed);
		CHECK(pressed == 0,
		      "and a paste is a paste rather than a run of keys, which a space"
		      " at a focused button is what shows");

		// RESIZE, which arrives on stdin as CSI 8 ; rows ; cols t -- rows
		// first, so a fixture using a square grid could not tell the two
		// fields apart. 60 by 12 can.
		raw("\033[8;12;60t");
		const int cols = win.width() / GridMetrics::cw();
		const int rows = win.height() / GridMetrics::ch();
		printf("info: after CSI 8;12;60t the window is %dx%d cells\n",
		       cols, rows);
		CHECK(cols == 60 && rows == 12,
		      "a resize report on the wire resizes the window to the grid it"
		      " names, rows and columns the way round the report has them");

		// FOCUS, with the PAINTED mark as the far end rather than a flag.
		// owns_focus() gates the focus attribute, so a terminal the user has
		// switched away from stops marking the focused widget -- and the
		// button is what is asked, because a focused QLineEdit draws no mark
		// of its own by design: the terminal's cursor is what says where the
		// typing goes, which this suite asserts elsewhere. Asking the line
		// edit would be asking a widget that cannot answer.
		const auto marked = [&] {
			CellBuffer b(60, 12);
			render_once(win, b);
			int n = 0;
			for (int y = 0; y < b.rows(); ++y)
				for (int x = 0; x < b.cols(); ++x)
					if (b.at(x, y).attrs & Attr::Reverse) ++n;
			return n;
		};
		focus_on(btn);
		raw("\033[I");
		const int with = marked();
		raw("\033[O");
		const int without = marked();
		raw("\033[I");
		const int again = marked();
		printf("info: reverse cells with terminal focus %d, without %d, and"
		       " with it again %d\n", with, without, again);
		CHECK(with > 0 && without == 0 && again == with,
		      "a terminal focus report on the wire reaches the painted focus"
		      " mark, which goes when the terminal loses focus and comes back"
		      " when it returns");
		GridGuard::reset();
	}

	// THE SIXTH SINK, AND THE LAST. suite_runtime's terminal-lost check says
	// in as many words that the backend half is covered by counting the call
	// on a fake sink and the router half -- "the part that actually stops" --
	// was not, and it closed the router half with a hand-built
	// router.on_terminal_lost(). So this is the same seam 8.446 is about,
	// met once more: nothing took a terminal really going away and watched
	// the program stop.
	{
		struct Run { qint64 took = -1; bool timed_out = false; bool ran = false; };
		// `hangup_at` negative means LEAVE THE TERMINAL ALONE, which is the
		// control: without it a prompt exit cannot be told from a clock that
		// happened to fire.
		const auto drive = [](int hangup_at, int net_ms) {
			Run r;
			// A PTY OF ITS OWN rather than the shared Tty helper, because
			// signalling a hangup means closing the MASTER and that helper
			// closes it again in its destructor. A second close of a
			// descriptor this process has already closed lands on whatever
			// number was reused in between -- the stale-descriptor hazard
			// running-code.md records for PIDs, wearing another hat.
			int master = posix_openpt(O_RDWR | O_NOCTTY);
			int slave = -1, saved_in = -1;
			if (master >= 0 && grantpt(master) == 0 && unlockpt(master) == 0) {
				if (const char *name = ptsname(master)) {
					slave = ::open(name, O_RDWR | O_NOCTTY);
					if (slave >= 0) { saved_in = ::dup(0); ::dup2(slave, 0); }
				}
			}
			if (slave >= 0) {
				r.ran = true;
				QWidget win;
				win.setAttribute(Qt::WA_DontShowOnScreen);
				win.resize(GridMetrics::cells(10, 3));
				win.show();
				QCoreApplication::processEvents();
				AnsiBackend backend;
				InputRouter router(&win);
				set_current_window(&win);
				backend.set_event_sink(&router);
				QCoreApplication::processEvents();
				// THE MAIN LOOP, not a nested QEventLoop. The first version
				// of this fixture used the latter and reported a three-second
				// timeout, which reads exactly like a terminal loss that does
				// not stop the program: InputRouter's handler is qApp->quit(),
				// and that ends the MAIN event loop while a nested
				// QEventLoop::exec() does not return for it. suite_runtime's
				// own terminal-lost check uses exec() and says so.
				QTimer net;
				QObject::connect(&net, &QTimer::timeout, [&r] {
					r.timed_out = true;
					QCoreApplication::quit();
				});
				net.setSingleShot(true);
				net.start(net_ms);
				QTimer hangup;
				QObject::connect(&hangup, &QTimer::timeout, [&master] {
					if (master >= 0) { ::close(master); master = -1; }
				});
				if (hangup_at >= 0) {
					hangup.setSingleShot(true);
					hangup.start(hangup_at);
				}
				const qint64 began = QDateTime::currentMSecsSinceEpoch();
				QCoreApplication::exec();
				r.took = QDateTime::currentMSecsSinceEpoch() - began;
				GridGuard::reset();
			}
			if (saved_in >= 0) { ::dup2(saved_in, 0); ::close(saved_in); }
			if (slave >= 0) ::close(slave);
			if (master >= 0) ::close(master);
			return r;
		};
		const Run lost = drive(50, 3000);
		const Run kept = drive(-1, 300);
		printf("info: a closed terminal ended the loop after %lld ms"
		       " (timed out: %d); one left open after %lld ms (timed out:"
		       " %d)\n", (long long)lost.took, int(lost.timed_out),
		       (long long)kept.took, int(kept.timed_out));
		CHECK(lost.ran && !lost.timed_out && lost.took < 1000,
		      "a terminal really going away stops the program, driven from a"
		      " hangup on a pseudo-terminal rather than from a call to the"
		      " handler");
		CHECK(kept.ran && kept.timed_out,
		      "and a terminal still there does not, which is what says the"
		      " check above measured the hangup and not the clock");
	}

	// LAST IN THIS FILE ON PURPOSE, and it has to stay last. The push sets
	// `g_kbd_wanted`, a process-global that nothing resets, and two checks
	// above assert the opposite -- that a terminal which answered the fence
	// and not the keyboard query is LEFT ALONE. Those run in forked
	// children, which inherit the flag, so constructing this backend before
	// them turns their control green by contamination rather than by the
	// code being right. Measured: placed mid-file, it broke exactly that
	// check and nothing else.
	// THE KEYBOARD PUSH AT CONSTRUCTION, which had never fired. The
	// constructor pushes `CSI > 1 u` when the terminal answered the `?u`
	// query, and `caps_.kbd_protocol` in that condition was at `taken 0%`:
	// in every fixture the answer arrives too late or not at all, so only
	// the LATE push -- added when a reply after the negotiation was found to
	// be ignored -- had ever run. The two are different code paths to the
	// same sequence and only one was exercised.
	//
	// Its own pty, because the push is gated on `tty_out_` as well: fd 1 has
	// to be a terminal, which the Tty fixture deliberately does not do. So
	// both descriptors are pointed at the slave for the construction alone
	// and restored immediately.
	//
	// The master is read while the backend is still ALIVE. Its destructor
	// pops the stack with the same bytes, so reading after the scope closed
	// would pass on the pop and say nothing about the push.
	{
		int kb_m = -1, kb_s = -1;
		if (::openpty(&kb_m, &kb_s, nullptr, nullptr, nullptr) != 0) {
			printf("SKIP: no pty for the construction-time keyboard push\n");
		} else {
			::fcntl(kb_m, F_SETFL, O_NONBLOCK);
			const QByteArray kb_term = qgetenv("TERM");
			const QByteArray kb_tmux = qgetenv("TMUX");
			qputenv("TERM", "xterm-kitty");
			qunsetenv("TMUX");
			winsize kb_ws{};
			kb_ws.ws_col = 80;
			kb_ws.ws_row = 24;
			::ioctl(kb_s, TIOCSWINSZ, &kb_ws);
			// The keyboard reply BEFORE the DA1 fence, which is what makes
			// the answer exist by the time the constructor looks. Put it
			// after the fence and this fixture would test the late path
			// again.
			const QByteArray kb_answer = "\033[?1u\033[?62;4;22c";
			const ssize_t kb_pre =
			    ::write(kb_m, kb_answer.constData(), kb_answer.size());
			(void)kb_pre;
			const int kb_in = ::dup(0), kb_out = ::dup(1);
			fflush(stdout);
			::dup2(kb_s, 0);
			::dup2(kb_s, 1);
			QByteArray kb_got;
			{
				AnsiBackend kb;
				// Read while it is ALIVE and while fd 1 is still the pty.
				// Its destructor POPS the stack with bytes of its own, so
				// restoring stdout first would send those to the real one
				// -- and stray bytes before a PASS line stop it beginning
				// with PASS, which is how a check disappears from the count
				// rather than failing. Measured: the restore sat inside
				// this scope and the geometry check of a LATER suite went
				// missing, which count-check caught and nothing else would
				// have.
				char kb_buf[8192];
				ssize_t kb_n;
				while ((kb_n = ::read(kb_m, kb_buf, sizeof(kb_buf))) > 0)
					kb_got.append(kb_buf, int(kb_n));
			}
			fflush(stdout);
			::dup2(kb_out, 1);
			::dup2(kb_in, 0);
			CHECK(kb_got.contains("\033[>5u"),
			      "a terminal that answers the keyboard query before the"
			      " fence is pushed the protocol flags by the"
			      " constructor, not only by the late path");
			::close(kb_in);
			::close(kb_out);
			::close(kb_m);
			::close(kb_s);
			if (kb_term.isEmpty()) qunsetenv("TERM");
			else qputenv("TERM", kb_term);
			if (!kb_tmux.isEmpty()) qputenv("TMUX", kb_tmux);
		}
	}

	// -- the Qt 5 qHash shims for QSize and QRect (8.617) -----------------
	//
	// A bucketing hash, so neither of these is a correctness property --
	// QHash resolves a collision with ImageEncodeKey::operator==, which
	// compares all six fields. They are here because the shims collapsed
	// and nothing noticed: Qt 5's qHash(int, uint) is `uint(key) ^ seed`,
	// so an XOR of the components let every seed fall back out, and the two
	// caches keyed on ImageEncodeKey ran at 1.6 per cent of their buckets.
	// Both pass trivially on Qt 6, which has its own overloads; on Qt 5
	// they fail against the shims these replaced.
	{
		CHECK(qHash(QSize(3, 5)) != qHash(QSize(5, 3)),
		      "a size and its transpose hash apart, where an XOR of the two"
		      " components cannot tell them apart at all");

		// Every cell rect a 200x60 terminal can hold at a few extents, which
		// is the population these are actually keyed on. The XOR form gave
		// 64 of these, and 0 for all three of (0,0,10,10), (0,0,5,5) and
		// (3,3,7,7).
		QSet<quint64> seen;
		int n = 0;
		for (int x = 0; x < 40; ++x)
			for (int y = 0; y < 20; ++y)
				for (int w = 1; w <= 12; ++w)
					for (int h = 1; h <= 6; ++h) {
						seen.insert(quint64(qHash(QRect(x, y, w, h))));
						++n;
					}
		CHECK(n == 57600 && seen.size() == n,
		      "and every cell rect a terminal can hold hashes to its own"
		      " value, so a cache keyed on one gets the buckets it asked for");
	}

	return fails;
}
