// qtty-replay -- scripted input -> text frames (section 9). Makes bug reports
// reproducible: a script drives the UI through the real InputRouter and each
// `frame` line emits the composed cell buffer.
//
// Script (stdin or file argument), one command per line:
//   text <string>     type characters
//   key <spec>        a key with optional ctrl+/alt+/shift+ modifiers;
//                     see key_map() below and `qtty-replay --help`
//   ctrl <letter>     e.g. "ctrl s"
//   click <col> <row> mouse press+release at cell
//   drag <c1> <r1> <c2> <r2>  press, move, release -- a drag
//   wheel <col> <row> <count> scroll; positive is up
//   paste <string>    a bracketed paste, not the typing path
//   focus on|off      the terminal gaining or losing focus
//   resize <c> <r>    resize the terminal through on_resize()
//   conventions on|off  the opt-in terminal key habits
//   frame             print the composed frame between markers
//   snapshot          the same, with attributes -- what `frame` cannot show
//
// --ansi: emit the raw ANSI/graphics byte stream through the real
// AnsiBackend instead of text frames -- a deterministic corpus for terminal
// parser testing (doc/beerssh.md section 4). Combine with QTTY_GRAPHICS to force a
// graphics tier into the stream.
//
// Drives the built-in sample UI, or with --ui the window a Qt Designer file
// describes; applications link libqtty and reuse InputRouter/Compositor the
// same way for their own screens.
//
// The sample carries a menu bar, a tab widget, a button, a line edit and a
// list, and `window` opens a second top-level -- one target for each key the
// library answers, so a report about any of them can be reproduced here:
//
//   key alt+f              the File menu, by mnemonic
//   conventions on         then key return on the focused Send button
//   key ctrl+pagedown      across the tabs
//   window, key f6         between the windows
//
// Both actions change something a frame can see: Send moves the field's text
// into the list, and the menu items clear and fill the field.
#include "../designer_file.h"
#include <qtty/qtty.h>
#include <qtty/version.h>
#include "../../src/backend/ansi/ansi_backend.h"
#include <QtWidgets>
#include <QTextStream>
#include <cstdio>
#include <functional>
#include <memory>
#include <optional>

using namespace Qtty;

// Lifted out of key_by_name() so --help can ASK it. The header used to list
// the names in a comment and the help repeated them, and both were wrong the
// same way: neither mentioned "enter", and the comment predated pageup and
// pagedown. A list the program owns and prose repeats is a copy waiting to be
// wrong -- which is what this guide tells applications about key hints, so a
// tool of ours keeping its own second copy was poor advertising.
static const QHash<QString, int> &key_map() {
	static const QHash<QString, int> map = {
		{"tab", Qt::Key_Tab}, {"return", Qt::Key_Return}, {"enter", Qt::Key_Return},
		{"backspace", Qt::Key_Backspace}, {"up", Qt::Key_Up}, {"down", Qt::Key_Down},
		{"left", Qt::Key_Left}, {"right", Qt::Key_Right},
		{"pageup", Qt::Key_PageUp}, {"pagedown", Qt::Key_PageDown},
		// Added because the library answers all of these and a script
		// could not send one of them: Escape is the way back out of a
		// layer, F6 moves between windows, Menu opens a context menu,
		// and none could be reproduced in a bug report.
		{"escape", Qt::Key_Escape}, {"esc", Qt::Key_Escape},
		{"menu", Qt::Key_Menu}, {"home", Qt::Key_Home},
		// Two the library answers and a script still could not send, which
		// is the same reason the row above exists. Help is CSI 28~ and
		// arrives beside Menu's CSI 29~; keypad Enter is SS3 M and is a
		// DIFFERENT key code from Return, which is why "enter" above --
		// deliberately an alias for Return -- cannot stand in for it.
		{"help", Qt::Key_Help}, {"keypad-enter", Qt::Key_Enter},
		{"end", Qt::Key_End}, {"delete", Qt::Key_Delete},
		{"insert", Qt::Key_Insert}, {"space", Qt::Key_Space},
		{"f1", Qt::Key_F1}, {"f2", Qt::Key_F2}, {"f3", Qt::Key_F3},
		{"f4", Qt::Key_F4}, {"f5", Qt::Key_F5}, {"f6", Qt::Key_F6},
		{"f7", Qt::Key_F7}, {"f8", Qt::Key_F8}, {"f9", Qt::Key_F9},
		{"f10", Qt::Key_F10}, {"f11", Qt::Key_F11},
		{"f12", Qt::Key_F12},
	};
	return map;
}

static int key_by_name(const QString &n) {
	return key_map().value(n.toLower(), 0);
}

// One that has a key of its own by counting from Key_A, which a letter outside
// ASCII has not: `ctrl` with an e acute was some key far past Z.
static bool is_letter(QChar c) {
	return c.unicode() < 0x80 && c.isLetter();
}

// `key ctrl+pagedown`, `key shift+tab`, `key alt+f`. The modifiers were
// missing entirely and the library answers all three: Alt reaches a
// mnemonic, Shift+Tab walks backwards, Ctrl+PageDown steps a tab. A tool
// for reproducible bug reports could not reproduce any report about them.
//
// A single letter after the modifiers becomes its key AND its text,
// because that is what a terminal delivers and what the router's mnemonic
// matching reads -- Alt+F arrives as ESC then 'f', so the letter is in the
// event. Withholding it from widgets that type is the router's job, not
// this tool's.
//
// Whatever it does not know gives an event with neither, which is no key: a
// modifier too, since `key foo+a` typed an `a`.
static Qtty::KeyEvent key_from_spec(const QString &spec) {
	Qtty::KeyEvent k;
	QStringList parts = spec.toLower().split(QLatin1Char('+'));
	const QString name = parts.takeLast();
	for (const QString &m : parts) {
		if (m == QLatin1String("ctrl"))  k.ctrl = true;
		else if (m == QLatin1String("alt"))   k.alt = true;
		else if (m == QLatin1String("shift")) k.shift = true;
		else return Qtty::KeyEvent();
	}
	if (const int mapped = key_by_name(name)) {
		k.qt_key = mapped;
		// The one named key that types, as the decoder sends it.
		if (mapped == Qt::Key_Space && !k.ctrl) k.text = QStringLiteral(" ");
	} else if (name.size() == 1 && is_letter(name.at(0))) {
		k.qt_key = Qt::Key_A + (name.at(0).unicode() - 'a');
		k.text = k.shift ? name.toUpper() : name;
	}
	return k;
}

// A command's numbers, all of them, or nothing: toInt() reads a word as zero,
// and `resize abc 5` was a terminal of one column.
static std::optional<QVector<int>> numbers(const QStringList &words, int count) {
	if (words.size() != count) return std::nullopt;
	QVector<int> all;
	for (const QString &w : words) {
		bool ok = false;
		all.append(w.toInt(&ok));
		if (!ok) return std::nullopt;
	}
	return all;
}

// "on" or "off", and nothing for anything else: `focus maybe` was off and
// `conventions maybe` was on.
static std::optional<bool> on_or_off(const QStringList &words) {
	const QString word = words.size() == 1 ? words.first().toLower() : QString();
	if (word == QLatin1String("on")) return true;
	if (word == QLatin1String("off")) return false;
	return std::nullopt;
}

static const char *const usage =
    "qtty-replay -- scripted input to text frames, so a bug report is"
    " reproducible.\n"
    "\n"
    "usage: qtty-replay [--ansi] [--ui FILE.ui] [--help] [--version] [script]\n"
    "\n"
    "Reads the script from a file argument or stdin, one command per line,\n"
    "and drives the built-in sample UI, or the one --ui names, through the\n"
    "real InputRouter:\n"
    "\n"
    "  text <string>      type characters\n"
    "  key <spec>         a key, with optional modifiers joined by +:\n"
    "                     key tab, key shift+tab, key ctrl+pagedown,\n"
    "                     key alt+f, key escape, key f6, key menu.\n"
    "                     A single letter becomes its key and its text,\n"
    "                     which is what a terminal delivers. Names below\n"
    "  ctrl <letter>      e.g. \"ctrl s\"\n"
    "  click <col> <row>  mouse press and release at a cell\n"
    "  drag <c1> <r1> <c2> <r2>  press, move and release -- a drag,\n"
    "                     which click cannot express\n"
    "  wheel <col> <row> <count>  scroll; positive is up\n"
    "  paste <string>     a bracketed paste, which is not the same path\n"
    "                     as typing the characters\n"    "  focus on|off       the terminal gaining or losing focus, which\n"
    "                     withholds the focus mark while it is off\n"    "  window             open a second top-level window, so F6 has\n"
    "                     somewhere to go. It is not open at the start,\n"
    "                     because two windows put a strip in row 0 of\n"
    "                     every frame and that is every script's output\n"
    "  conventions on|off  turn the terminal keyboard conventions on, as\n"
    "                     an application does with\n"
    "                     Qtty::set_keyboard_conventions(). They are off\n"
    "                     by default here, as they are in the library\n"
    "  resize <cols> <rows>  resize the terminal, through the same sink a\n"
    "                     SIGWINCH reaches, so optional widgets drop and\n"
    "                     the view re-follows the focus as they would\n"
    "  frame              print the composed frame between markers\n"
    "  snapshot           the same with attributes, which frame cannot show\n"
    "\n"
    "  --ui FILE.ui       drive the window this Qt Designer file describes,\n"
    "                     so that a report is about the screen it is about\n"
    "  --ansi             emit the raw ANSI and graphics byte stream through\n"
    "                     the real backend instead of text frames, which is a\n"
    "                     deterministic corpus for terminal parser testing.\n"
    "                     Set QTTY_GRAPHICS to force a graphics tier into it.\n";

// A mouse event built by NAMED FIELD. The struct is six positional
// members and the sixth is the wheel, so `{cell, button, false, false,
// true, button}` -- which is what a reader writes for "move with the
// button down" -- makes every drag move scroll whatever it passes over.
// That is not hypothetical; it is the bug the library's own test helper
// had in its first draft.
//
// And the button is not an SGR number: the decoder writes `1 + (b & 3)`,
// so the left button is 1 and zero means NO button, which reaches
// nothing at all.
enum class Mouse { Press, Release, Motion };
static MouseEvent mouse_at(const QPoint &cell, Mouse what, int button = 1) {
	MouseEvent e;
	e.cell = cell;
	e.button = button;
	e.press = what == Mouse::Press;
	e.release = what == Mouse::Release;
	e.motion = what == Mouse::Motion;
	return e;
}

int main(int argc, char **argv) {
	// Before QApplication, for the reason the same block in qtty-negotiate
	// gives: these must answer in a pipe and with no terminal present.
	for (int i = 1; i < argc; ++i) {
		if (!qstrcmp(argv[i], "--help") || !qstrcmp(argv[i], "-h")) {
			printf("%s", usage);
			QStringList names = key_map().keys();
			names.sort();
			printf("\nkey names: %s\n",
			       qPrintable(names.join(QLatin1Char(' '))));
			return 0;
		}
		if (!qstrcmp(argv[i], "--version") || !qstrcmp(argv[i], "-V")) {
			printf("qtty-replay %s\n%s\n", version_string, copyright);
			return 0;
		}
	}
	prepare_environment();
	QApplication app(argc, argv);
	// An unrecognised option was IGNORED, and the tool then did its
	// ordinary work and exited 0 -- so `--probs` for `--probes` reads as
	// "the probes are off" rather than as a typo, in a program whose whole
	// job is telling somebody what is really happening.
	//
	// AFTER QApplication, deliberately: Qt removes the arguments it
	// recognises (-platform, -style and the rest) from argv, so what is
	// left is this program's to judge. Doing it before would refuse
	// perfectly good Qt options.
	for (int i = 1; i < argc; ++i) {
		static const char *const known[] = { "--help", "-h", "--version", "-V", "--ansi",
		                                     "--ui" };
		if (argv[i][0] != '-') continue;
		if (!qstrcmp(argv[i], "--ui") && ++i >= argc) {
			fprintf(stderr, "qtty-replay: --ui takes a Designer file\n");
			return 2;
		}
		if (!qstrcmp(argv[i - 1], "--ui")) continue;
		bool ok = false;
		for (const char *k : known) ok = ok || !qstrcmp(argv[i], k);
		if (ok) continue;
		fprintf(stderr, "qtty-replay: unknown option '%s'\n"
		        "try 'qtty-replay --help'\n", argv[i]);
		return 2;
	}
	setup(app);

	// The sample UI. Replace it with your screen when you link the library;
	// what it is FOR here is giving every key the library answers something
	// to aim at, which it did not.
	//
	// It was a line edit and a list, and four of the six opt-in conventions
	// could not be driven from a script at all for want of a target: Enter on
	// a focused BUTTON, Ctrl+PageUp and PageDown across a TAB WIDGET, F6
	// between two WINDOWS, and Alt+letter against a MENU BAR. A tool for
	// reproducible bug reports could not reproduce a report about any of
	// them.
	//
	// The line edit keeps its place and its focus deliberately: the replay
	// gate asserts that `text hi` reaches a frame and that `ctrl a` changes
	// the snapshot without changing the glyphs, which are claims about THIS
	// widget being focused at the start. It lives in the first tab page now,
	// which is visible from the first frame, so those hold.
	QWidget sample;
	auto *v = new QVBoxLayout(&sample);
	v->setContentsMargins(0, 0, 0, 0); v->setSpacing(0);

	// A menu bar, for Alt+letter. Its items carry mnemonics too, so a bare
	// letter in the open menu reaches them the way a desktop's does.
	auto *bar = new QMenuBar(&sample);
	QMenu *file_menu = bar->addMenu(QStringLiteral("&File"));
	auto *edit_menu = bar->addMenu(QStringLiteral("&Edit"));
	v->addWidget(bar);

	auto *tabs = new QTabWidget(&sample);
	tabs->setDocumentMode(true);
	auto *page_one = new QWidget;
	auto *pv = new QVBoxLayout(page_one);
	pv->setContentsMargins(0, 0, 0, 0); pv->setSpacing(0);
	auto *edit = new QLineEdit(page_one);
	edit->setPlaceholderText("type here");
	auto *send = new QPushButton(QStringLiteral("&Send"), page_one);
	pv->addWidget(edit); pv->addWidget(send);
	tabs->addTab(page_one, QStringLiteral("&One"));
	auto *page_two = new QWidget;
	auto *pv2 = new QVBoxLayout(page_two);
	pv2->addWidget(new QLabel(QStringLiteral("second page"), page_two));
	tabs->addTab(page_two, QStringLiteral("&Two"));
	v->addWidget(tabs);

	auto *list = new QListView(&sample);
	auto *model = new QStringListModel(&sample);
	QStringList rows;
	for (int i = 0; i < 40; ++i) rows << QStringLiteral("item %1").arg(i);
	model->setStringList(rows);
	list->setModel(model);
	list->setFrameShape(QFrame::NoFrame);
	list->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
	v->addWidget(list, 1);

	// Both actions change something a frame can SEE, because a script that
	// fires one has to be able to tell that it did: an action whose only
	// evidence is that no error appeared proves nothing.
	QObject::connect(send, &QPushButton::clicked, [&] {
		if (edit->text().isEmpty()) return;
		QStringList now = model->stringList();
		now.prepend(edit->text());
		model->setStringList(now);
		edit->clear();
	});
	QAction *clear = file_menu->addAction(QStringLiteral("&Clear the field"));
	QObject::connect(clear, &QAction::triggered, [&] { edit->clear(); });
	QAction *fill = edit_menu->addAction(QStringLiteral("&Fill the field"));
	QObject::connect(fill, &QAction::triggered,
	                 [&] { edit->setText(QStringLiteral("filled")); });
	bool ansi = false;
	QString script_path, ui_path;
	for (int i = 1; i < argc; ++i) {
		if (!qstrcmp(argv[i], "--ansi")) ansi = true;
		else if (!qstrcmp(argv[i], "--ui")) ui_path = QString::fromLocal8Bit(argv[++i]);
		else if (script_path.isEmpty()) script_path = QString::fromLocal8Bit(argv[i]);
		else {
			// The last of two won, and nothing said the first was not read.
			fprintf(stderr, "qtty-replay: one script at a time, and '%s' is a"
			        " second\n", argv[i]);
			return 2;
		}
	}
	std::unique_ptr<QWidget> given;
	if (!ui_path.isEmpty()) {
		given.reset(load_ui_file("qtty-replay", ui_path));
		if (!given) return 2;
	}
	QWidget &win = given ? *given : sample;
	// Titled, because the window strip names each window and an untitled one
	// comes out as "QWidget 1" -- which is Qt's fallback and reads like a
	// fault in the strip rather than a window nobody named.
	if (!given || win.windowTitle().isEmpty())
		win.setWindowTitle(QStringLiteral("replay"));
	win.setAttribute(Qt::WA_DontShowOnScreen);
	// The script's current terminal size. Fixed at 48x14 until now, so a
	// report about a layout that breaks when the terminal is resized could
	// not be reproduced with this tool at all -- and resize is where the
	// small-terminal behaviour lives: optional widgets are dropped, and
	// what is left scrolls to follow the focus.
	int term_cols = 48, term_rows = 14;
	win.resize(GridMetrics::cells(term_cols, term_rows));
	win.show();
	if (!given) edit->setFocus();
	QCoreApplication::processEvents();

	InputRouter router(&win);
	Compositor comp(&win, &router);
	std::unique_ptr<QWidget> second;          // the `window` command builds it

	std::unique_ptr<AnsiBackend> backend;
	if (ansi) backend = std::make_unique<AnsiBackend>();

	// A SCRIPT THAT COULD NOT BE READ IS A FAILURE, and this discarded
	// open()'s answer. `qtty-replay /path/that/is/not/there` printed nothing
	// and exited 0: the file read as empty, the loop below ran over no lines,
	// and a tool whose whole purpose is that "a bug report is reproducible"
	// reported success for a report it never saw. A directory did the same.
	//
	// This tool already refuses an unknown OPTION with exit 2 -- the comment
	// beside that says why, `--probs` for `--probes` having once done ordinary
	// work and exited 0. The same argument was never carried to the script.
	// It is the shape test/main.cpp was fixed for, "the same way the `test`
	// target refuses a run over zero binaries and for the same reason".
	QFile file;
	if (!script_path.isEmpty()) {
		file.setFileName(script_path);
		if (!file.open(QIODevice::ReadOnly)) {
			fprintf(stderr, "qtty-replay: cannot read '%s': %s\n",
			        qPrintable(script_path), qPrintable(file.errorString()));
			return 2;
		}
	} else if (!file.open(stdin, QIODevice::ReadOnly)) {
		fprintf(stderr, "qtty-replay: cannot read stdin\n");
		return 2;
	}
	QTextStream in(&file);

	// What the script asked for, and what it got wrong. Both are reported at
	// the end rather than at the first fault, because somebody fixing a
	// script wants every line that is wrong and not the earliest one.
	int understood = 0, unknown = 0;
	int frame_no = 0;
	const auto obey = [&](const QString &line_raw) {
		const QString line = line_raw.trimmed();
		if (line.isEmpty() || line.startsWith(QLatin1Char('#'))) return;
		// By words, whatever is between them, and with an indent or without:
		// `click  3 4` was an unknown command.
		static const QRegularExpression space(QStringLiteral("\\s+"));
		QStringList args = line.split(space);
		const QString cmd = args.takeFirst().toLower();
		// What is typed and pasted is the line as it stands past the command
		// and one space, any more of them included.
		const auto rest = [&] {
			return line_raw.mid(line_raw.indexOf(line.at(0)) + cmd.size() + 1);
		};
		const auto refuse = [&](const char *takes) {
			fprintf(stderr, "qtty-replay: %s takes %s, not '%s'\n",
			        qPrintable(cmd), takes, qPrintable(args.join(QLatin1Char(' '))));
			++unknown;
		};
		if (cmd == QLatin1String("text") && !args.isEmpty()) {
			const QString t = rest();
			for (const QString &cl : to_clusters(t))
				router.on_key({0, cl, false, false, false});
		} else if (cmd == QLatin1String("key") && args.size() == 1) {
			// A SPEC NOBODY RECOGNISED IS NOT A KEY. key_from_spec() leaves
			// the event empty when the name is neither a known key nor a
			// single letter, and an event with no key and no text does
			// nothing at all -- which is the guide's own "{Qt::Key_Z,
			// QString()} types nothing". So `key zzzznotakey` drove a no-op
			// and exited 0, and the frames that came out were not the frames
			// the script asked for.
			//
			// This is the case the exit status matters most for: a misspelled
			// COMMAND is visible in the script, and a misspelled key name
			// looks exactly like a key.
			const Qtty::KeyEvent k = key_from_spec(args[0]);
			if (k.qt_key == 0 && k.text.isEmpty()) {
				fprintf(stderr, "qtty-replay: '%s' is not a key\n",
				        qPrintable(args[0]));
				++unknown;
				return;
			}
			router.on_key(k);
		} else if (cmd == QLatin1String("ctrl")) {
			// `ctrl 9` computed Qt::Key_A + ('9' - 'a'), a NEGATIVE offset,
			// and delivered whatever key that landed on. Same family, same
			// remedy: say so and fail.
			if (args.size() != 1 || args[0].size() != 1 || !is_letter(args[0].at(0)))
				return refuse("a letter");
			router.on_key({Qt::Key_A + (args[0].at(0).toLower().unicode() - 'a'),
			               QString(), true, false, false});
		} else if (cmd == QLatin1String("conventions")) {
			// The terminal habits are OPT-IN, so an application that
			// asked for them and an application that did not answer
			// different keys -- and this tool could only ever be the
			// second. A report that Down does not move focus, or that
			// F6 does not change window, was unreproducible with it for
			// exactly the applications those reports come from.
			const std::optional<bool> on = on_or_off(args);
			if (!on) return refuse("on or off");
			Qtty::set_keyboard_conventions(*on);
		} else if (cmd == QLatin1String("window") && args.isEmpty()) {
			// A SECOND top-level, on demand rather than at startup. F6
			// moves between windows and there was only ever one, so that
			// convention could not be driven at all -- and creating it
			// up front would put the window strip in row 0 of every
			// frame this tool has ever printed, which is a change to
			// every existing script's output for the sake of one key.
			if (!second) {
				second = std::make_unique<QWidget>();
				second->setAttribute(Qt::WA_DontShowOnScreen);
				second->setWindowTitle(QStringLiteral("second"));
				auto *sv = new QVBoxLayout(second.get());
				sv->addWidget(new QLineEdit(QStringLiteral("in the second"),
				                            second.get()));
				second->resize(GridMetrics::cells(term_cols, term_rows));
				second->show();
				sv->activate();
				QCoreApplication::processEvents();
				// Compose once into a buffer nobody prints. The window
				// registry the strip and F6 read is built DURING
				// compose(), so without this a script that opens a
				// window and presses F6 finds nothing to switch to --
				// and would have to know to put a `frame` between them,
				// which is a hidden step and therefore a trap. A real
				// application composes every frame and never meets it.
				CellBuffer settle(term_cols, term_rows);
				comp.compose(settle);
			}
		} else if (cmd == QLatin1String("resize")) {
			// Through the SINK, not by resizing the widget: on_resize is
			// what a real SIGWINCH reaches, and it is the path that
			// drops optional widgets and re-follows the focus. Resizing
			// the window directly would skip exactly what a resize bug
			// is about.
			const auto to = numbers(args, 2);
			if (!to || to->at(0) < 1 || to->at(1) < 1)
				return refuse("columns and rows");
			term_cols = to->at(0);
			term_rows = to->at(1);
			router.on_resize(QSize(term_cols, term_rows));
		} else if (cmd == QLatin1String("click")) {
			const auto at = numbers(args, 2);
			if (!at) return refuse("a column and a row");
			const QPoint cell(at->at(0), at->at(1));
			router.on_mouse(mouse_at(cell, Mouse::Press));
			router.on_mouse(mouse_at(cell, Mouse::Release));
		} else if (cmd == QLatin1String("paste") && !args.isEmpty()) {
			// A WHOLE INPUT PATH THIS TOOL COULD NOT REACH. A bracketed
			// paste is not the characters typed one at a time: it
			// arrives as one string, it is not read as keys, and the
			// library has a section of its own about what it does with
			// newlines and with a field that takes only one line. A
			// report about any of that was not reproducible here.
			router.on_paste(rest());
		} else if (cmd == QLatin1String("wheel")) {
			// Positive is UP, which is the library's own spelling --
			// measured, +1 takes a scroll bar from 50 to 47.
			const auto turn = numbers(args, 3);
			if (!turn) return refuse("a column, a row and a count");
			MouseEvent e;
			e.cell = QPoint(turn->at(0), turn->at(1));
			e.wheel = turn->at(2);
			router.on_mouse(e);
		} else if (cmd == QLatin1String("drag")) {
			// Press, move, release -- the three events a drag is, which
			// `click` cannot express and which is the shape every drag
			// bug takes. The move carries the BUTTON, because a motion
			// with none is a hover and reaches something else entirely.
			//
			// WHAT IT DEMONSTRATES IS THE SEQUENCE. Whether anything
			// accepts the drop is the UI's business, and the built-in
			// sample has no drop target -- so `drag` on it delivers
			// three events and changes nothing, which is correct and
			// is worth saying before somebody reads that as a bug.
			const auto ends = numbers(args, 4);
			if (!ends) return refuse("two columns and rows");
			const QPoint from(ends->at(0), ends->at(1));
			const QPoint to(ends->at(2), ends->at(3));
			router.on_mouse(mouse_at(from, Mouse::Press));
			router.on_mouse(mouse_at(to, Mouse::Motion));
			router.on_mouse(mouse_at(to, Mouse::Release));
		} else if (cmd == QLatin1String("focus")) {
			// THE TERMINAL'S OWN FOCUS, which the emulator reports and
			// which changes what is drawn: a focus mark is withheld
			// while the terminal is not focused, so the user is not
			// told where their keystrokes would go when they are going
			// somewhere else. Measured on a two-control form -- the
			// focused button's six reversed cells become none, and come
			// back -- so a report about a mark that is missing needs
			// this line to be reproducible at all.
			const std::optional<bool> on = on_or_off(args);
			if (!on) return refuse("on or off");
			router.on_focus_change(*on);
		} else if (cmd == QLatin1String("frame") && args.isEmpty()) {
			CellBuffer buf(term_cols, term_rows);
			comp.compose(buf);
			if (backend) {
				backend->present(buf, QRegion(0, 0, buf.cols(), buf.rows()));
				++frame_no;
			} else {
				printf("--- frame %d ---\n%s--- end ---\n", frame_no++, qPrintable(buf.to_text()));
			}
		} else if (cmd == QLatin1String("snapshot") && args.isEmpty()) {
			// The same frame with its ATTRIBUTES, which `frame` cannot show.
			// to_text() is glyphs only, so a selection, a focus mark and a
			// highlight are all invisible in it -- measured here: `text hi`
			// then `ctrl a` then two frames come out byte-identical, and the
			// second one has the whole field in reverse video.
			//
			// That matters for the one thing this tool is for. A bug report
			// built from `frame` output omits exactly the states its own
			// `click`, `ctrl` and `key Tab` commands produce. The suite hit
			// this and fixed it the same way: section 9's snapshots carry
			// attributes because "a frame that stopped drawing a selection
			// compared equal to one that drew it".
			//
			// Added rather than swapped: `frame` keeps its format, because
			// something may be reading it.
			CellBuffer buf(term_cols, term_rows);
			comp.compose(buf);
			printf("--- snapshot %d ---\n%s--- end ---\n",
			       frame_no++, qPrintable(buf.to_snapshot()));
		} else {
			// The line and not its first word, which may be right.
			fprintf(stderr, "qtty-replay: unknown command '%s'\n", qPrintable(line));
			++unknown;
			return;
		}
		++understood;
	};
	// A LINE CAN OPEN A LOOP OF ITS OWN: a context menu or a dialog run with
	// exec() does not return until it is closed, and the keys that close it
	// are further down the script. They are fed to it from inside, a line at
	// a time so that the loop may end between two, and what is still open
	// when the script runs out is closed. Without this any report about such
	// a menu stopped the tool for good -- a spin box's, for one.
	//
	// Only while a DEEPER loop runs: a command handles events before it
	// returns, and the next line must not run inside this one.
	int level = QThread::currentThread()->loopLevel();
	std::function<void()> inside = [&] {
		QTimer::singleShot(1, &app, inside);
		const int now = QThread::currentThread()->loopLevel();
		if (now <= level) return;
		if (in.atEnd()) {
			// Looked for, since activePopupWidget() knows only the popups
			// a window system was given and these are not given to one.
			QWidget *open = QApplication::activeModalWidget();
			for (QWidget *w : QApplication::topLevelWidgets())
				if (w->isVisible() && w->windowType() == Qt::Popup) open = w;
			if (open) open->close();
			return;
		}
		const int outer = level;
		level = now;
		obey(in.readLine());
		level = outer;
	};
	inside();
	while (!in.atEnd()) obey(in.readLine());

	// A COMMAND NOBODY RECOGNISED USED TO BE A NOTE ON STDERR AND AN EXIT OF
	// ZERO, so a script with a typo passed -- in a shell, in a Makefile, in
	// anything reading the status. `key` with no argument and `key
	// zzzznotakey` land here too, which is the case that matters: a report
	// driven by a misspelled key name produces frames that are not the frames
	// the reporter meant, and nothing said so.
	if (unknown > 0) {
		fprintf(stderr, "qtty-replay: %d line(s) were not understood, so the "
		                "frames above are not the script that was meant\n",
		        unknown);
		return 2;
	}
	// And a script with nothing in it at all: the same argument one step on.
	// Reading the wrong file, or piping from something that produced nothing,
	// leaves a run that did no work and said so nowhere.
	if (understood == 0) {
		fprintf(stderr, "qtty-replay: the script had no commands in it, so "
		                "nothing was driven\n");
		return 2;
	}
	return 0;
}
