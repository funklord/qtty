// qtty test runner -- one binary, all suites (`make check`).
// --record rewrites snapshot fixtures; a suite name as argv runs just it.
#include <qtty/qtty.h>
#include "src/backend/ansi/held_terminal.h"
#include <QtWidgets>
#include <cstdio>
#include <cstring>
#include <csignal>
#include <unistd.h>
#include <fcntl.h>

int suite_cells();
int suite_theme();
int suite_render(bool record);
int suite_grid();
int suite_placements();
// BEFORE suite_router in the table below, and that is load-bearing: see
// test/suite_loops.cpp. suite_router reaches the library's qApp->quit()
// fourteen times -- the checks around them are about quit keys -- and on
// Qt 5 that latches a thread quit which kills every later nested
// QEventLoop. These fixtures need a process that has not quit. 8.629.
int suite_loops();
int suite_router();
int suite_widgets_entry(bool record);
int suite_graphics();
int suite_runtime();
int suite_backend();
int suite_exec();
int run_soak();
int suite_budget();

namespace {

// The suite bounds its own running time, and the bound is here rather than
// only in the Makefile recipe on purpose. A recipe's `timeout` protects
// `make test` and protects nobody debugging -- and debugging is exactly when
// the binary gets run directly. This tree paid for that: a suite that called
// exec() waited on an event loop that never started, and running it by hand
// to find out why hung until it was killed from another terminal.
//
// SIGALRM is the whole mechanism. A handler may call almost nothing, so it
// writes a fixed string with write(2) and leaves by _exit -- neither printf
// nor exit is legal here, and a watchdog that crashes instead of reporting is
// worse than none. QTTY_TEST_TIMEOUT raises it for a deliberately slow run.
constexpr unsigned default_timeout_seconds = 300;

extern "C" void qtty_test_watchdog(int) {
	static const char msg[] =
	    "\nFAILED: the suite exceeded its own time limit and was stopped.\n"
	    "That is a hang, not a slow machine -- raise QTTY_TEST_TIMEOUT only\n"
	    "once you know which suite is waiting and on what.\n";
	const ssize_t ignored = ::write(2, msg, sizeof msg - 1);
	(void)ignored;
	::_exit(2);
}

} // namespace


int main(int argc, char **argv) {
	unsigned limit = default_timeout_seconds;
	if (const QByteArray env = qgetenv("QTTY_TEST_TIMEOUT"); !env.isEmpty()) {
		bool ok = false;
		const unsigned v = env.toUInt(&ok);
		if (ok) limit = v;
	}
	if (limit > 0) {
		struct sigaction sa{};
		sa.sa_handler = qtty_test_watchdog;
		sigemptyset(&sa.sa_mask);
		sigaction(SIGALRM, &sa, nullptr);
		alarm(limit);
	}

	// A TERMINAL ON STDIN THAT THE SUITE CANNOT OWN IS TAKEN AWAY FROM IT.
	// Every AnsiBackend a check builds puts fd 0 into raw mode, and several
	// checks divert only fd 1 to a pty of their own, so fd 0 is whatever the
	// suite inherited. Run from a real terminal under timeout(1) -- which
	// is how `make check` runs it, and timeout puts its child in a process
	// group of its own -- that tcsetattr() is a background write to the
	// terminal: SIGTTOU stops the suite, it sits in state T until the
	// timeout, and count-check reports 2487 of 2562 checks. Measured
	// 2026-11-23 by running the gate in tmux; from a session with no
	// terminal every check passed, which is why it went unseen.
	//
	// Only where the terminal's foreground group is not ours. test-pty runs
	// the suite under script(1), as the leader of a session whose pty it
	// owns, so it keeps that terminal -- that arm exists to exercise one.
	if (::isatty(0) && ::tcgetpgrp(0) != ::getpgrp()) {
		const int null_in = ::open("/dev/null", O_RDONLY);
		if (null_in >= 0) {
			::dup2(null_in, 0);
			::close(null_in);
		}
		printf("info: stdin was a terminal this run does not own, so it "
		       "reads /dev/null instead\n");
	}

	Qtty::prepare_environment();

	// THE SUITE'S SETTINGS GO IN A SCRATCH DIRECTORY, NOT THE USER'S, and
	// until this they went in the user's. Measured 2026-10-08 in
	// ~/.config/QtProject.conf, written by this suite at 17:54 that day:
	//
	//     [FileDialog]
	//     history=file:///tmp/qtty-tests-cMCbFH, file:///tmp/...
	//     lastVisited=file:///tmp/qtty-tests-wWLNWd
	//     sidebarWidth=130
	//     viewMode=Detail
	//
	// Every one of those paths is a QTemporaryDir the file-dialog fixture
	// made and deleted, so the account's Qt applications were left with a
	// dialog history of five directories that no longer exist and a
	// lastVisited pointing at one of them. A QFileDialog saves that state
	// when it is DESTROYED, which is why a fixture that only ever opens one
	// in a scratch directory still reaches out of the tree.
	//
	// XDG_CONFIG_HOME rather than QStandardPaths::setTestModeEnabled(),
	// which puts the same files under ~/.qttest and is still the user's
	// home; and rather than QSettings::setPath(), which covers QSettings
	// and not everything else Qt reads a config location for.
	//
	// A local in main() rather than a leaked static, which is the lesson
	// from the screen file next door (section 8.408): a QTemporaryDir
	// removes its tree in its DESTRUCTOR, so it has to be an object that is
	// destroyed. main() returning destroys this one; an abnormal exit
	// leaves one directory, which is the same honest limit.
	QTemporaryDir settings_home;
	if (settings_home.isValid())
		qputenv("XDG_CONFIG_HOME", QFile::encodeName(settings_home.path()));
	else
		printf("info: no scratch config directory, so this run may write "
		       "into the user's\n");

	QApplication app(argc, argv);

	// section 10.1 inertness gate runs BEFORE setup() by necessity.
	int failures = 0;
	// dynamic_cast, not the class NAME. GridStyle carries no Q_OBJECT, so
	// metaObject()->className() answers "QProxyStyle" for every instance of
	// it -- measured, before setup() and after -- and this gate's condition
	// could never be true. It has reported PASS since it was written without
	// once being able to report anything else, which is the vacuous pass
	// this project spends its time hunting, sitting in the check that guards
	// section 10.1.
	//
	// Proved by positive control: with setup(app) moved ABOVE this gate --
	// the exact condition it exists to detect -- the old spelling still
	// printed PASS, and this one fails.
	if (dynamic_cast<Qtty::GridStyle *>(app.style())) {
		printf("FAIL: library not inert before setup()\n");
		++failures;
	} else printf("PASS: inert before setup()\n");

	// section 9: "GridGuard runs as an assertion in every test". Installed
	// here rather than in each suite, so a suite added later is covered by
	// having been written rather than by remembering to opt in -- which is
	// the failure mode a per-suite install has and this does not.
	//
	// BEFORE setup(), AND THAT IS THE WHOLE POINT. Qt calls application
	// event filters in reverse order of installation -- measured, not read
	// off the documentation: two filters on one QApplication, the second
	// installed is the first called. setup() installs GridSnap, so a guard
	// installed AFTER it is called BEFORE the snapper and judges the
	// geometry a layout just produced rather than the one the snapper
	// leaves. That is what it did until now, and it reported geometries
	// that were corrected microseconds later: 365 of the 676 it flagged
	// across nine suites were pre-snap transients, with the width and x
	// already on the grid -- taken from the snapped parent -- and only the
	// y off the row, which is the layout's own stacking before snapping.
	//
	// It stayed invisible because `suite_router` deliberately removes the
	// snapper for one fixture and puts it back, which makes GridSnap the
	// newer filter and silently corrects the order for every suite after
	// it. So the verdict depended on whether router had run: `backend` and
	// `budget` are the only suites that do not reset the counter after
	// their transients, so alone they failed and in the gate's order they
	// passed. project.md 8.635.
	Qtty::GridGuard::install(app);

	Qtty::setup(app);
	// The suites put pipes on standard output and read what is written there.
	Qtty::let_terminal_go();
	// Escapes nothing takes are pressed throughout, about other things than
	// leaving; the exit dialog would then hold the keys of the checks after.
	// Its own block in suite_router takes this off.
	qputenv("QTTY_ESCAPE", "off");

	// THE KEYBOARD CONVENTIONS ARE OFF, OBSERVED WHERE AN APPLICATION SEES
	// THEM: after setup() and before any fixture has run. suite_router
	// asserts the same thing, and cannot -- it calls
	// set_keyboard_conventions(false) in several places before reaching that
	// check, so what it tests is the flag a previous fixture left rather than
	// the default. Measured: with `s_conventions` initialised to true, that
	// check still passes. This one is the only seat from which the default
	// is visible, and setup() not turning them on is the half an adopting
	// application actually depends on.
	// AND THE OTHER TWO DOCUMENTED DEFAULTS OF PROCESS-WIDE STATE, for the
	// same reason and as a class. Each is asserted in a suite as well, and
	// each of those is sound only by ORDERING:
	//
	//   * `wide_clusters()` is claimed "by default" in suite_cells, which
	//     happens to run first and happens to touch the flag nowhere
	//     earlier -- but Compositor::compose() sets it from the backend's
	//     capabilities, so any suite that builds a compositor before that
	//     check would turn it into a test of whatever the backend said.
	//   * `terminal_focused()` is claimed in suite_router, and exec() sets
	//     it true on entry and on exit -- the same value as the default, so
	//     that check cannot tell a default from a value somebody set. Only
	//     suite order keeps an exec-driving fixture from running first.
	//
	// A default is observable once per process. Claiming one from inside a
	// suite is claiming it about whatever ran before, which is how
	// suite_router's conventions check came to assert nothing -- so the
	// claims live here, before anything can have moved them.
	const struct { bool held; const char *what; } defaults[] = {
		{ !Qtty::keyboard_conventions(),
		  "the keyboard conventions are off after setup() and before any"
		  " fixture, which is where an application sees them" },
		{ Qtty::wide_clusters(),
		  "and a wide cluster is two cells by default, read before any"
		  " fixture or backend has had the chance to say otherwise" },
		{ Qtty::terminal_focused(),
		  "and a terminal that has reported nothing counts as focused,"
		  " which only this seat can tell from a value exec() set" },
	};
	for (const auto &d : defaults) {
		printf("%s: %s\n", d.held ? "PASS" : "FAIL", d.what);
		if (!d.held) ++failures;
	}


	bool record = false, soak = false;
	// A LIST, not one name. It was a single QString and the last argument
	// won, so `qtty-tests runtime backend` ran only the backend -- and the
	// one thing a suite-filtered run cannot otherwise do is reproduce a
	// fault that needs an EARLIER suite to have run first. 8.562 is such a
	// fault: a precondition that holds alone and fails after its
	// predecessors, which is exactly what a pair of names tests.
	QStringList only;
	for (int i = 1; i < argc; ++i) {
		if (!strcmp(argv[i], "--record")) record = true;
		// The soak is not a suite and must not be counted as one: it runs
		// for minutes, prints a measurement rather than checks, and section
		// 0c is where its result belongs. Returning here keeps it out of the
		// PASS tally that count-check compares against project.md.
		else if (!strcmp(argv[i], "--soak")) soak = true;
		else only << QString::fromLatin1(argv[i]);
	}
	if (soak) return run_soak();
	struct { const char *name; std::function<int()> run; } suites[] = {
		{"cells",      [&] { return suite_cells(); }},
		{"theme",      [&] { return suite_theme(); }},
		{"render",     [&] { return suite_render(record); }},
		{"grid",       [&] { return suite_grid(); }},
		{"placements", [&] { return suite_placements(); }},
		{"loops",      [&] { return suite_loops(); }},
		{"router",     [&] { return suite_router(); }},
		{"widgets",    [&] { return suite_widgets_entry(record); }},
		{"graphics",   [&] { return suite_graphics(); }},
		{"runtime",    [&] { return suite_runtime(); }},
		{"backend",    [&] { return suite_backend(); }},
		{"exec",       [&] { return suite_exec(); }},
		{"budget",     [&] { return suite_budget(); }},
	};
	int ran = 0;
	for (auto &s : suites) {
		if (!only.isEmpty() && !only.contains(QLatin1String(s.name)))
			continue;
		++ran;
		printf("\n== %s ==\n", s.name);
		Qtty::GridGuard::reset();
		// A sweep between suites -- hide every window the last one left
		// showing -- was written here and REMOVED again, because it changed
		// nothing. Measured both ways: zero visible top-levels at the start
		// of all twelve suites, with the sweep and without it. Nothing leaks
		// ACROSS a suite boundary, so a boundary sweep buys nothing and
		// would only look like protection.
		//
		// What does leak is within a suite: a QTableView shown for one check
		// stays visible through thirty-three later ones in the same file.
		// That is where the fifteen checks recorded in section 7 are fragile,
		// and a fix belongs at those blocks rather than here.
		failures += s.run();
		// The guard's own finding, reported per suite so it names which one
		// moved a widget off the grid rather than leaving a total nobody can
		// attribute. It is a real check and counts as one.
		const int off = Qtty::GridGuard::violations();
		if (off == 0) {
			// NAMED, which this comment claimed before the line did. The
			// suite's own header sits above it, so a person reading the
			// run in order always knew which one -- and a person reading
			// a FAIL line, or grepping for it, did not, and twelve
			// identical PASS lines are what the sabotage harness counts
			// as one check named twelve times. An entry naming this
			// assertion was refused for matching twelve passing checks
			// rather than one, so the strongest guard in the tree could
			// not defend the guard.
			printf("PASS: every widget geometry landed on the grid (%s)\n",
			       s.name);
		} else {
			// THE SAME SENTENCE as the pass, with the count after it. The
			// two used to word the claim differently -- "24 widget
			// geometry/geometries off the grid in render" against "every
			// widget geometry landed on the grid" -- and a check whose
			// failure does not contain its own name cannot be named by a
			// sabotage entry at all: the harness looks for the check's
			// text inside a FAIL line, finds nothing, and reports that the
			// suite finished without running it. Measured while writing
			// the entry that defends this.
			printf("FAIL: every widget geometry landed on the grid (%s)"
			       " -- %d did not (see the qtty: warnings above)\n",
			       s.name, off);
			++failures;
		}

		// And what the suites DISOWNED, which is the number that was
		// silently doing the work. GridGuard::reset() is called 59 times
		// across these suites so a fixture can ignore an off-grid geometry
		// it made on purpose, and everything before the last call was gone
		// by the time the tally above was read: measured, a run emitting 136
		// off-grid warnings reported zero violations and passed -- though
		// those 136 turned out to come from the FORKED CHILDREN this suite
		// runs, which count in their own address space and were never in
		// this tally at all. The parent discards nothing today, which is
		// what makes zero the useful number rather than a weak one.
		//
		// Pinned, the way this project already pins its check count, and for
		// the same reason -- an off-grid widget appearing ANYWHERE moves this
		// number whatever the resets do, so a regression cannot hide behind
		// one. Update it deliberately, and only after reading the warnings
		// the run printed.
		// What reset() threw away, REPORTED and not asserted -- and the
		// reason is worth more than the assertion would have been.
		//
		// reset() lets a fixture disown an off-grid geometry it made on
		// purpose, and it is called 59 times here, so everything before the
		// last call is gone by the time the tally above is read. The same
		// deliberate violation passes or fails depending only on which side
		// of an unrelated later reset() it sits. GridGuard::forgiven() now
		// keeps the discarded count, and it works: proved standalone, where
		// a resize to 37x23, a move to (3,7) and an odd-sized child give 4,
		// 5 and 6 violations and forgiven() reads 6 after a reset.
		//
		// It is not asserted because this suite FORKS -- it is how a
		// terminal library watches a process die -- and a child inherits the
		// counter and the tail of main() with it. One run prints this line
		// nine times with rising values, one per fork point, and a getpid()
		// guard did not suppress them. Pinning a number that arrives nine
		// times with four different values would be pinning the fork
		// pattern, not the grid.
		//
		// THE FIGURE IS NOT WRITTEN HERE, and that is the correction.
		// This comment used to say "the parent's own figure is 136";
		// measured 2026-09-21 it is 235, and nothing about the grid had
		// changed -- the suites had grown fixtures, and every fixture
		// that shows a widget at a size the grid does not divide adds to
		// it. A number that moves with the tests rather than with the
		// code cannot be pinned in a comment, and pinning it made the
		// sentence wrong within a fortnight.
		//
		// The finding survives the number: these suites disown off-grid
		// geometries by the hundred, every one invisible to the check
		// above, and the line below is the live count. Watch that until
		// somebody separates the parent's from its children's.
		printf("info: reset() has disowned %d off-grid geometries in this"
		       " process\n", Qtty::GridGuard::forgiven());
	}
	// A name that matches no suite ran nothing, and a run over zero suites
	// exits 0 and reads exactly like a pass -- the same shape the `test`
	// target refuses for zero binaries. It cost an hour here:
	// `make record R=widgets_gallery` names a FIXTURE where the argument is a
	// SUITE, so it recorded nothing, printed OK, and left the snapshot it was
	// asked to rewrite untouched.
	if (!only.isEmpty() && ran == 0) {
		printf("FAIL: '%s' names no suite, so nothing ran\n      suites:",
		       qPrintable(only.join(QLatin1String(", "))));
		for (auto &s : suites) printf(" %s", s.name);
		printf("\n");
		++failures;
	}
	printf("\n%s (%d failure%s)\n", failures ? "FAILED" : "OK",
	       failures, failures == 1 ? "" : "s");
	return failures ? 1 : 0;
}
