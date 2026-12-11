// qtty-inspect -- dump a widget tree with cell geometry beside its rendering (section 9).
// A Designer file if given one, a built-in sample otherwise.
#include "../designer_file.h"
#include <qtty/qtty.h>
#include <qtty/version.h>
#include <QtWidgets>
#include <cstdio>
#include <memory>

using Qtty::GridMetrics;

// What the file's own header says, reachable from the program. Every one of
// these tools documented itself thoroughly in a comment nobody running it
// could see, and answered --help by doing its ordinary work -- which reads as
// if the flag had been understood.
static const char *const usage =
    "qtty-inspect -- dump a widget tree with cell geometry beside its"
    " rendering.\n"
    "\n"
    "usage: qtty-inspect [--attrs] [--audit] [--size COLSxROWS] [FILE.ui]\n"
    "       qtty-inspect --help | --version\n"
    "\n"
    "Prints every widget's position and size in cells, says whether each\n"
    "lands on the character grid, and then the frame they compose to: of\n"
    "the window a Qt Designer file describes, or of a built-in sample.\n"
    "\n"
    "  --attrs            show the rendering with attributes and colours\n"
    "                     instead of glyphs alone, which is the only way to\n"
    "                     see focus: a list's current item is underlined and\n"
    "                     a focused button reversed, and neither is a glyph\n"
    "  --audit            then ask what a keyboard user could not do here:\n"
    "                     what only a pointer reaches, letters claimed\n"
    "                     twice, fields with none, words only a hover shows\n"
    "  --size COLSxROWS   the terminal to lay it out in, 80x24 for a file\n";

int main(int argc, char **argv) {
	// Before QApplication, so both answer in a pipe and on a machine with no
	// terminal, which is where somebody reads --help.
	for (int i = 1; i < argc; ++i) {
		if (!qstrcmp(argv[i], "--help") || !qstrcmp(argv[i], "-h")) {
			printf("%s", usage);
			return 0;
		}
		if (!qstrcmp(argv[i], "--version") || !qstrcmp(argv[i], "-V")) {
			printf("qtty-inspect %s\n%s\n", Qtty::version_string,
			       Qtty::copyright);
			return 0;
		}
	}
	Qtty::prepare_environment();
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
	bool attrs = false, audited = false;
	QSize cells;
	QString path;
	for (int i = 1; i < argc; ++i) {
		if (!qstrcmp(argv[i], "--attrs")) { attrs = true; continue; }
		if (!qstrcmp(argv[i], "--audit")) { audited = true; continue; }
		if (!qstrcmp(argv[i], "--size")) {
			const QString spec = i + 1 < argc
			    ? QString::fromLocal8Bit(argv[++i]) : QString();
			cells = size_in_cells(spec);
			if (cells.isValid()) continue;
			fprintf(stderr, "qtty-inspect: --size takes COLSxROWS, as in"
			                " 80x24, and not '%s'\n", qPrintable(spec));
			return 2;
		}
		if (argv[i][0] == '-') {
			fprintf(stderr, "qtty-inspect: unknown option '%s'\n"
			        "try 'qtty-inspect --help'\n", argv[i]);
			return 2;
		}
		if (!path.isEmpty()) {
			fprintf(stderr, "qtty-inspect: one file at a time, not '%s' as"
			                " well\n", argv[i]);
			return 2;
		}
		path = QString::fromLocal8Bit(argv[i]);
	}
	Qtty::setup(app);
	const int cw = GridMetrics::cw(), ch = GridMetrics::ch();

	std::unique_ptr<QWidget> window;
	if (path.isEmpty()) {
		window = std::make_unique<QDialog>();
		auto *v = new QVBoxLayout(window.get());
		auto *chk = new QCheckBox("Enable telemetry");
		chk->setChecked(true);
		v->addWidget(chk);
		v->addWidget(new QLineEdit("status: connected"));
		v->addWidget(new QDialogButtonBox(QDialogButtonBox::Ok
		                                  | QDialogButtonBox::Cancel));
		if (!cells.isValid()) cells = QSize(48, 10);
	} else {
		window.reset(load_ui_file("qtty-inspect", path));
		if (!window) return 2;
		if (!cells.isValid()) cells = QSize(80, 24);
	}
	QWidget &dlg = *window;
	dlg.setAttribute(Qt::WA_DontShowOnScreen);
	dlg.resize(GridMetrics::cells(cells.width(), cells.height()));
	dlg.show();
	QCoreApplication::processEvents();

	// IN THE DIALOG'S COORDINATES, not each widget's parent's. geometry()
	// is parent-relative and findChildren() walks the whole subtree, so the
	// two push buttons -- children of the QDialogButtonBox -- reported row 0
	// while being drawn on row 7, in one column, under one heading, directly
	// above a rendering this tool invites the reader to compare against.
	//
	// And the verdict was computed on the same relative rect, so a widget
	// sitting squarely inside an off-grid parent read `aligned` while its
	// own cells were not. mapTo() answers both questions at once. 8.589.
	// WHAT DOES NOT FIT IS SAID, because the picture cannot: a window keeps
	// its minimum size whatever the terminal is, and the frame below simply
	// ends at the terminal's edge.
	const QSize needs((dlg.width() + cw - 1) / cw, (dlg.height() + ch - 1) / ch);
	if (needs.width() > cells.width() || needs.height() > cells.height())
		printf("needs %dx%d cells and has %dx%d: the rest is reached by"
		       " scrolling with the focus\n\n", needs.width(), needs.height(),
		       cells.width(), cells.height());
	printf("widget tree (cell geometry in the dialog's own coordinates,"
	       " CW=%d CH=%d):\n", cw, ch);
	for (QWidget *c : dlg.findChildren<QWidget *>()) {
		if (c->geometry().isNull() || !c->isVisible()) continue;
		const QRect g(c->mapTo(&dlg, QPoint(0, 0)), c->geometry().size());
		printf("  %-24s cells %3d,%2d %3dx%-2d  %s\n",
		       c->metaObject()->className(),
		       g.x() / cw, g.y() / ch, g.width() / cw, g.height() / ch,
		       GridMetrics::is_aligned(g) ? "aligned" : "MISALIGNED");
	}
	// A margin round the sample, which is drawn so that its edges show.
	const int margin = path.isEmpty() ? 4 : 0;
	Qtty::CellBuffer buf(cells.width() + margin, cells.height() + margin / 2);
	Qtty::render_once(dlg, buf);
	// GLYPHS by default and ATTRIBUTES on request. The guide tells an
	// implementer that a list's current item is underlined and a focused
	// button is reversed -- and this tool printed neither, so somebody
	// debugging "why does my focus not show" could not see the answer in
	// the one program built to show them their own dialog. qtty-replay
	// already has `snapshot` for the same reason; the buffer has carried
	// to_snapshot() all along.
	if (attrs)
		printf("\nrendering (attributes shown):\n%s",
		       qPrintable(buf.to_snapshot()));
	else
		printf("\nrendering:\n%s", qPrintable(buf.to_text()));
	if (audited) {
		const auto found = Qtty::audit(&dlg);
		printf("\naudit: %d finding(s)%s\n", int(found.size()),
		       found.isEmpty() ? ", nothing to report" : "");
		for (const auto &f : found)
			printf("  %-20s %s\n", qPrintable(f.first), qPrintable(f.second));
	}
	return 0;
}
