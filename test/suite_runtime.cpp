// suite_runtime -- L6 (section 5.6): the backend seam, the font provisioning
// check (section 5.3, risk R3), and GridGuard (section 5.3, section 9).
#include <qtty/qtty.h>
#include "logged.h"
#include "src/qt_compat.h"
#include "src/cell_geometry.h"
#include <qtty/null_backend.h>
#include "src/runtime/late_font.h"
#include "src/runtime/title_keeper.h"
// Internal, and included for one check: proving that an application's own
// QDesktopServices::setUrlHandler() overrides qtty's DESTROYS qtty's, Qt
// keeping one handler per scheme. Without a way to put it back, the check
// that defends the escape hatch would leave every suite after this one with
// no handler at all.
#include "src/runtime/url_opener.h"
#include "src/runtime/placement_paint.h"
#include "src/runtime/platform_probe.h"
#include <QSocketNotifier>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>
#include <qtty/qapplication_beep.h>
#include <qtty/qapplication_state.h>
#include <qtty/qfontdatabase_systemfont.h>
#include <qtty/qscreen_geometry.h>
#include <QtWidgets>
#include <QScreen>
#include <QProcess>
#include <cstdio>

using namespace Qtty;

// An application's own URL handler, which is the escape hatch qtty's
// registration is designed to lose to. A moc'd class rather than a lambda
// because QDesktopServices invokes by method NAME through the meta-object
// -- the same constraint the library's own handler is shaped by, and the
// reason this file ends with a .moc include.
class AppUrlHandler : public QObject {
	Q_OBJECT
public:
	QUrl seen;
	int count = 0;
public slots:
	void handle(const QUrl &url) { seen = url; ++count; }
};

// What Qt said while a call was being made. A plain function because
// qInstallMessageHandler takes a function pointer, so the sink is a file
// static either way -- the shape suite_graphics and suite_render use.
static QString g_said;
static void keep_message(QtMsgType, const QMessageLogContext &,
                        const QString &m) {
	g_said += m;
	g_said += QLatin1Char('\n');
}

// Its last statement is a call, so what runs is a jump and the caller's caller
// is what the callee sees.
__attribute__((noinline)) static void bring_forward(QWidget *w) {
	w->activateWindow();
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

int suite_runtime() {
	fails = 0;
	const int cw = GridMetrics::cw(), ch = GridMetrics::ch();

	// ---------------------------------------------- the backend seam (5.1/5.6)
	//
	// Before exec() took a backend, it constructed an AnsiBackend on its own
	// stack: the runtime could only ever be driven by the built-in terminal
	// backend, so NullBackend was compiled into the library and reachable from
	// nothing. This is the test that the seam is real.
	{
		// Reports something distinctive, so that what an application reads
		// back can be shown to have come from the BACKEND rather than from a
		// default that happens to look plausible.
		struct TellingBackend : NullBackend {
			using NullBackend::NullBackend;
			// Mutable, so the run can be asked TWICE and the second answer
			// shown to be the current one. A real terminal moves this: a
			// font-size change is reported as a new cell without the cell
			// COUNT moving, which is why read_winch() asks for the geometry
			// unconditionally. An application reading a value taken once
			// before the loop would size every image for the rest of the
			// session by the cell the terminal had at startup.
			QSize cell{7, 13};
			// And the terminal's own size, mutable for the same reason: a
			// user drags the window while the program runs, and an
			// application that read the count once would lay itself out
			// for a terminal that is no longer there.
			QSize extent{40, 12};
			QSize size() const override { return extent; }
			Capabilities capabilities() const override {
				Capabilities c = NullBackend::capabilities();
				c.cell_px = cell;
				c.background_known = true;
				c.background = QColor(1, 2, 3);
				c.color = Capabilities::TrueColor;
				return c;
			}
		};
		TellingBackend backend(QSize(40, 12));
		QWidget win;
		auto *v = new QVBoxLayout(&win);
		v->setContentsMargins(0, 0, 0, 0);
		v->setSpacing(0);
		auto *label = new QLabel(QStringLiteral("seam"), &win);
		v->addWidget(label);
		v->addStretch();

		win.move(7 * cw, 3 * ch);              // exec() must put this back
		CHECK(backend.sink() == nullptr, "backend has no sink before exec()");

		// A repeating timer, not singleShot(0). exec() calls processEvents()
		// after show() and before app.exec(), so a zero-timer fires while
		// there is still no event loop to quit -- quit() is a no-op then, and
		// the test hangs forever in app.exec(). A timer that keeps firing
		// quits whenever the loop actually starts, which is the property
		// wanted rather than a guess at how long setup takes.
		// Read from inside the run, which is the only place an application
		// could read it: Qtty::capabilities() answers for the session, and a
		// session is what exec() is.
		Capabilities seen;
		bool asked_during = false;
		// A plot harvested while the terminal says its cell is 7x13: drawn
		// at those pixels, and saying it stands for the grid's (8.800).
		struct Swatch : Qtty::PixelSurface {
			using Qtty::PixelSurface::PixelSurface;
			void paintEvent(QPaintEvent *) override {
				QPainter(this).fillRect(rect(), QColor(200, 30, 40));
			}
		};
		QWidget plot_host;
		plot_host.setAttribute(Qt::WA_DontShowOnScreen);
		auto *swatch = new Swatch(&plot_host);
		swatch->setGeometry(0, 0, cw * 4, ch * 2);
		plot_host.resize(cw * 6, ch * 3);
		QSize harvested_px, harvested_drawn;
		QTimer quitter;
		quitter.setInterval(10);
		Capabilities after_move;
		QSize cells_seen, cells_after, sized;
		bool asked_again = false;
		int late = 0;
		QObject::connect(&quitter, &QTimer::timeout, qApp, [&] {
			if (!asked_during) {
				// Less the strip's row where an earlier section left a
				// window open, and before the terminal grows below.
				sized = win.size()
				    + QSize(0, Qtty::window_tabs().isEmpty() ? 0 : ch);
				seen = Qtty::capabilities();
				cells_seen = Qtty::terminal_cells();
				asked_during = true;
				{
					plot_host.show();
					QCoreApplication::processEvents();
					const bool pictures = Qtty::pixel_surfaces();
					Qtty::set_pixel_surfaces(true);
					Qtty::CellBuffer b(6, 3);
					Qtty::render_once(plot_host, b);
					Qtty::set_pixel_surfaces(pictures);
					plot_host.hide();
					if (b.images.size() == 1) {
						harvested_px = b.images[0].pixmap.size();
						harvested_drawn = b.images[0].drawn_px();
					}
				}
				// The terminal's font changes under the running program.
				backend.cell = QSize(8, 16);
				// And the user drags the window wider.
				backend.extent = QSize(97, 31);
				return;                       // ask again on the next tick
			}
			if (!asked_again) {
				after_move = Qtty::capabilities();
				cells_after = Qtty::terminal_cells();
				asked_again = true;
			}
			// The plot's window was in front for a moment, and a slow frame
			// may have caught it there: the one after it is waited for.
			if (!backend.last_frame().contains(QStringLiteral("seam"))
			    && ++late < 500) return;
			QCoreApplication::quit();
		});
		quitter.start();
		CHECK(!Qtty::capabilities().cell_px.isValid(),
		      "before a run there is nothing to know, and it says so");
		CHECK(Qtty::terminal_cells().isEmpty(),
		      "and the terminal has no size before a run either, an empty"
		      " QSize meaning nothing was measured rather than nothing is"
		      " there");
		// The grid kept in the font's own cell (QTTY_GRID=font): this block
		// measures a grid that is NOT the terminal's, which is what a
		// terminal no font size fits still gets. 8.809's own checks follow
		// the late-font block below.
		qputenv("QTTY_GRID", "font");
		const int rc = exec(*qApp, win, backend);
		qunsetenv("QTTY_GRID");
		quitter.stop();

		// The gap this closes: Capabilities were reachable only through
		// ITerminalBackend, and the convenience exec() builds its backend
		// internally -- so every field on that struct was declared and
		// unreachable from the seat an application sits in.
		printf("info: a 4x2-cell surface harvested as %dx%d, drawn for %dx%d\n",
		       harvested_px.width(), harvested_px.height(),
		       harvested_drawn.width(), harvested_drawn.height());
		CHECK(harvested_px == QSize(4 * 7, 2 * 13)
		      && harvested_drawn == QSize(4 * cw, 2 * ch),
		      "a pixel surface is harvested at the cell the terminal"
		      " reported, and says the grid's size it stands for");
		CHECK(asked_during && seen.cell_px == QSize(7, 13)
		      && seen.background_known && seen.background == QColor(1, 2, 3),
		      "an application can read the negotiated capabilities during a run");
		CHECK(seen.color == Capabilities::TrueColor,
		      "and they are the backend's, not a plausible default");
		printf("info: read %dx%d during the run, then %dx%d after the cell"
		       " moved\n", seen.cell_px.width(), seen.cell_px.height(),
		       after_move.cell_px.width(), after_move.cell_px.height());
		CHECK(asked_again && after_move.cell_px == QSize(8, 16),
		      "and a later read gets the current answer, not the one taken"
		      " when the run began");
		// HOW BIG THE TERMINAL IS, which was measured, used to size the
		// window, and then withheld: ITerminalBackend::size() returns cells
		// and the convenience exec() builds its backend internally, so the
		// value an application most obviously wants -- how many columns have
		// I got -- could be reached from no installed header.
		//
		// Asked against the BACKEND rather than against a literal, so this
		// says the two agree rather than restating a number the fixture
		// already chose; and asked twice across a resize, because the
		// failure worth guarding is not an absent answer but a cached one.
		CHECK(asked_during && cells_seen == QSize(40, 12),
		      "an application can read the terminal's size in cells during"
		      " a run");
		CHECK(asked_again && cells_after == QSize(97, 31),
		      "and a later read gets the size the terminal is NOW, the user"
		      " having dragged the window in between");

		// Cleared afterwards, because a stale answer is worse than none: a
		// caller cannot tell one from a current one.
		CHECK(!Qtty::capabilities().cell_px.isValid(),
		      "and afterwards it goes back to knowing nothing");
		CHECK(Qtty::terminal_cells().isEmpty(),
		      "and so does the terminal's size, a size from a run that has"
		      " ended being a claim about a screen nobody owns");

		CHECK(rc == 0, "exec() on an injected backend returns cleanly");
		CHECK(backend.frame_count() > 0, "the injected backend received a frame");
		CHECK(backend.sink() != nullptr, "exec() wired the router into the backend");
		if (!backend.last_frame().contains(QStringLiteral("seam")))
			printf("info: %d frame(s), the last:\n%s\n", backend.frame_count(),
			       qPrintable(backend.last_frame()));
		CHECK(backend.last_frame().contains(QStringLiteral("seam")),
		      "the frame the backend received is the widget tree");
		CHECK(sized == QSize(40 * cw, 12 * ch),
		      "the window was sized from the backend's cell size");
		// Deliberately moved off the origin before exec(), because that is the
		// only way this check can fail: the compositor draws the primary
		// window at QPoint() and the router maps clicks through
		// mapFromGlobal(), so the two agree at (0,0) whether or not anything
		// enforces it. A probe that starts there cannot tell the difference.
		CHECK(win.pos() == QPoint(0, 0),
		      "exec() puts the primary window at the origin, which the "
		      "compositor and the router both assume");
		CHECK(!is_tui_active(), "exec() clears the TUI flag on the way out");
	}

	// A COMPOSING FRAME LOOP IS NOT A DRIVEN SESSION, and the public header
	// said it was. `is_tui_active()` is "true while a terminal session is
	// being driven -- by exec(), or by an application's own frame loop", and
	// there are TWO kinds of own loop: one that constructs a backend and
	// presents through it, and one that only composes, through the public
	// `render_once()`, writing the buffer out itself. The flag is
	// `s_tuiActive || g_backend != nullptr`, so the second sets neither and
	// answers false. 8.512.
	//
	// suite_backend already asserts the TRUE case, in a fixture holding a
	// real AnsiBackend -- which is 8.153's seat -- so the sentence was
	// checked for one of the two kinds it names.
	//
	// THE CONSEQUENCE IS OVERLAY'S AND IT IS SILENT. Overlay reads this flag
	// to choose between leaving the compositing to the runtime and building
	// a GUI twin, so a composing loop gets the twin: a desktop window, under
	// the platform prepare_environment() forces, which nobody can see.
	// Asserted as it STANDS rather than as it should be -- what should
	// happen is a public-header decision recorded in section 0b -- so the
	// day it changes this check goes red and the record has to be brought
	// up to date, which is this tree's habit for a measured non-decision.
	{
		QWidget win;
		win.setAttribute(Qt::WA_DontShowOnScreen);
		auto *v = new QVBoxLayout(&win);
		v->addWidget(new QLabel(QStringLiteral("body")));
		win.resize(GridMetrics::cells(30, 8));
		win.show();
		QCoreApplication::processEvents();

		QImage art(40, 38, QImage::Format_ARGB32);
		art.fill(QColor(255, 0, 0, 255));
		Overlay ov;
		ov.set_image(art);
		ov.set_rect(QRectF(1, 1, 4, 2));
		ov.show();
		QCoreApplication::processEvents();

		CHECK(!is_tui_active() && Overlay::visible_overlays().size() == 1,
		      "a loop that only composes is not a driven session, and the"
		      " overlay it registered is registered all the same -- the two"
		      " halves that make the gap silent");

		CellBuffer buf(30, 8);
		QVector<CellImage> placements;
		render_once(win, buf, &placements);
		int inked = 0;
		for (int y = 0; y < buf.rows(); ++y)
			for (int x = 0; x < buf.cols(); ++x)
				if (buf.at(x, y).bg.kind() != Color::Default) ++inked;
		CHECK(buf.to_text().contains(QStringLiteral("body")),
		      "render_once still draws the window, so a frame with no"
		      " overlay in it is not a frame with nothing in it");
		CHECK(placements.isEmpty() && inked == 0,
		      "while the overlay reaches neither the placements nor a cell,"
		      " overlays being composited in the frame path that reads the"
		      " backend's capabilities to pick a tier");
		ov.hide();
		QCoreApplication::processEvents();
		GridGuard::reset();
	}

	// ---- a tab is its label's cells, whatever its last letter's ink (8.859)
	// Qt measures a tab's text with the ink of its last glyph, and at some
	// cells a `k` reaches a pixel past its advance: hull-gui's last tab drew
	// `[Network ]` beside `[Details]` on kitty's 8x16 cell. The grid has to be
	// fitted for it to show -- at the font's own cell the ink stays inside --
	// so the 9x18 run is the control, wide enough at every size.
	{
		struct Rep : NullBackend {
			using NullBackend::NullBackend;
			QSize cell;
			Capabilities capabilities() const override {
				Capabilities c = NullBackend::capabilities();
				c.cell_px = cell;
				return c;
			}
		};
		const auto strip = [](QSize cell, int *leaning, int *spread) {
			Rep backend(QSize(60, 8));
			backend.cell = cell;
			QWidget win;
			auto *v = new QVBoxLayout(&win);
			auto *tabs = new QTabWidget;
			for (const char *t : {"&Details", "&Output", "&Usage", "&Network"})
				tabs->addTab(new QPlainTextEdit, QString::fromUtf8(t));
			v->addWidget(tabs);
			// And a menu bar, whose `View` and `Window` end in a `w` that
			// leans out as the `k` does (8.861).
			auto *bar = new QMenuBar;
			for (const char *t : {"&File", "&Edit", "&View", "&Build", "&Window", "&Help"})
				bar->addMenu(QString::fromUtf8(t));
			v->setMenuBar(bar);
			win.setAttribute(Qt::WA_DontShowOnScreen);
			QString line;
			int ticks = 0;
			QTimer quitter;
			quitter.setInterval(10);
			QObject::connect(&quitter, &QTimer::timeout, qApp, [&] {
				if (++ticks < 4) return;            // fitted, and laid out again
				CellBuffer b(60, 8);
				render_once(win, b);
				const int row = tabs->mapTo(&win, QPoint(0, 0)).y() / GridMetrics::ch();
				for (int x = 0; x < 60; ++x) line += b.at(x, row).ch;
				// Each menu title's item less its letters, which is the same
				// chrome for every one of them or some took a cell more.
				QSet<int> chrome;
				for (QAction *a : bar->actions())
					chrome << bar->actionGeometry(a).width() / GridMetrics::cw()
					              - a->text().remove(QLatin1Char('&')).size();
				*spread = chrome.size();
				const QFontMetrics fm = tabs->tabBar()->fontMetrics();
				*leaning = fm.size(Qt::TextShowMnemonic, QStringLiteral("&Network")).width()
				         - 7 * GridMetrics::cw();
				QCoreApplication::quit();
			});
			quitter.start();
			exec(*qApp, win, backend);
			quitter.stop();
			return line.trimmed();
		};
		const QString want = QStringLiteral("[Details][Output][Usage][Network]");
		int leaning = 0, any = 0, spread = 0;
		bool all = true, even = true;
		for (QSize cell : {QSize(8, 16), QSize(7, 14), QSize(9, 18)}) {
			const QString got = strip(cell, &leaning, &spread);
			if (leaning > 0) ++any;
			if (spread != 1) {
				even = false;
				printf("info: on a %dx%d cell the menu titles had %d different"
				       " widths of chrome\n", cell.width(), cell.height(), spread);
			}
			if (got != want) {
				all = false;
				printf("info: on a %dx%d cell the tabs read |%s|\n", cell.width(),
				       cell.height(), qPrintable(got));
			}
		}
		CHECK(all, "four tabs are each their label and two brackets on a fitted"
		      " 8x16, 7x14 and 9x18 cell, the last as tight as the first");
		CHECK(even, "and a menu bar's titles take the same cells beside their"
		      " letters, `View` and `Window` as many as `File`");
		// Qt 5 measures a line by its advances alone, so it never leans out and
		// the check above is a guard there and not yet a catch.
		const bool straight = QT_VERSION < QT_VERSION_CHECK(6, 0, 0) && any == 0;
		if (straight) {
			printf("SKIP: and at one of those cells Qt measured `Network` past its"
			       " seven cells, or the check above had nothing to catch\n"
			       "      Qt 5 measures the text by its advances, without the"
			       " last glyph's ink\n");
		} else {
			CHECK(any > 0, "and at one of those cells Qt measured `Network` past"
			      " its seven cells, or the check above had nothing to catch");
		}
	}
	// ---- a style sheet's border and the words inside it ------------------
	//
	// `border: 1px solid` insets what is in it by one pixel, so on the grid
	// the words have the border's own row: diskcfgd's banner of one row read
	// `-text---`.
	{
		struct Rep : NullBackend {
			using NullBackend::NullBackend;
			QSize cell;
			Capabilities capabilities() const override {
				Capabilities c = NullBackend::capabilities();
				c.cell_px = cell;
				return c;
			}
		};
		const auto drawn = [](QWidget *w, int cols, int rows) {
			w->setAttribute(Qt::WA_DontShowOnScreen);
			// Fixed, or a run fits it to the terminal.
			w->setFixedSize(GridMetrics::cells(cols, rows));
			w->show();
			QCoreApplication::processEvents();
			CellBuffer b(cols, rows);
			render_once(*w, b);
			QStringList out;
			for (const QString &line : b.to_text().split(QLatin1Char('\n'))) {
				QString s = line;
				while (s.endsWith(QLatin1Char(' '))) s.chop(1);
				out << s;
			}
			while (!out.isEmpty() && out.last().isEmpty()) out.removeLast();
			return out.join(QLatin1Char('\n'));
		};
		const auto boxed = [&](const char *border, const char *text, bool room) {
			QWidget win;
			auto *column = new QVBoxLayout(&win);
			column->setContentsMargins(0, 0, 0, 0);
			auto *box = new QWidget;
			box->setObjectName(QStringLiteral("box"));
			box->setStyleSheet(QStringLiteral("QWidget#box { %1 }")
			                       .arg(QLatin1String(border)));
			auto *in = new QVBoxLayout(box);
			if (room)
				in->setContentsMargins(GridMetrics::cw(), GridMetrics::ch(),
				                       GridMetrics::cw(), GridMetrics::ch());
			auto *label = new QLabel(QString::fromLatin1(text));
			label->setWordWrap(true);
			in->addWidget(label);
			column->addWidget(box);
			column->addStretch(1);
			return drawn(&win, 12, 7);
		};
		// A child of its own window, so many columns by so many rows.
		const auto alone = [&](QWidget *w, const char *sheet, int rows) {
			QWidget win;
			w->setParent(&win);
			w->setObjectName(QStringLiteral("box"));
			w->setStyleSheet(QString::fromLatin1(sheet));
			w->setGeometry(0, 0, 14 * GridMetrics::cw(), rows * GridMetrics::ch());
			return drawn(&win, 16, rows + 1);
		};
		const char *const thin = "border: 1px solid gray;";
		struct Seen {
			QString one, three, room, styles, label, button, edit, items, named,
			        titled, beside;
		};
		const auto look = [&] {
			Seen s;
			s.one = boxed(thin, "text", false);
			s.three = boxed(thin, "one two three four five six", false);
			s.room = boxed(thin, "text", true);
			for (const char *border : {"border: 1px solid gray; border-radius: 4px;",
			                           "border: 1px dashed gray;",
			                           "border: 3px double gray;",
			                           "border: 2px outset gray;",
			                           "border-bottom: 1px solid gray;"})
				s.styles += boxed(border, "text", false).trimmed()
				          + QLatin1Char('|');
			s.label = alone(new QLabel(QStringLiteral("text")), thin, 1);
			s.button = alone(new QPushButton(QStringLiteral("text")), thin, 1);
			s.edit = alone(new QLineEdit(QStringLiteral("text")), thin, 1);
			auto *list = new QListWidget;
			list->setFrameShape(QFrame::NoFrame);
			list->addItems({QStringLiteral("text"), QStringLiteral("more")});
			s.items = alone(list, "QListWidget::item {"
			                " border-bottom: 1px solid gray; }", 4);
			s.named = alone(new QGroupBox(QStringLiteral("Name")),
			                "QGroupBox { border: 1px solid gray; margin-top: 10px; }"
			                "QGroupBox::title { subcontrol-origin: margin;"
			                " left: 10px; }", 4);
			auto *outer = new QWidget;
			(new QVBoxLayout(outer))->addWidget(
			    new QGroupBox(QStringLiteral("Name")));
			s.titled = alone(outer, "QWidget#box { border: 1px solid gray; }", 5);
			QWidget win;
			auto *box = new QFrame(&win);
			box->setStyleSheet(QLatin1String(thin));
			box->setGeometry(0, 0, 14 * GridMetrics::cw(), 3 * GridMetrics::ch());
			auto *over = new QLabel(QStringLiteral("over"), &win);
			over->setGeometry(8 * GridMetrics::cw(), 0, 4 * GridMetrics::cw(),
			                  GridMetrics::ch());
			s.beside = drawn(&win, 16, 4);
			return s;
		};
		const Seen own = look();
		Seen fitted;
		QSize grid;
		Rep backend(QSize(40, 10));
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
		backend.cell = QSize(8, 16);
#else
		// Whose 8x16 is laid on its own grid: 9.5 wide, rounded (8.901).
		backend.cell = QSize(8, 17);
#endif
		QWidget win;
		win.setAttribute(Qt::WA_DontShowOnScreen);
		int ticks = 0;
		QTimer quitter;
		quitter.setInterval(10);
		QObject::connect(&quitter, &QTimer::timeout, qApp, [&] {
			if (++ticks < 4) return;
			quitter.stop();
			grid = QSize(GridMetrics::cw(), GridMetrics::ch());
			fitted = look();
			QCoreApplication::quit();
		});
		quitter.start();
		exec(*qApp, win, backend);
		// What both grids drew, said where it is not what was wanted.
		const auto both = [&](QString Seen::*what, const char *want) {
			const QString w = QString::fromUtf8(want);
			for (const Seen *s : {&own, const_cast<const Seen *>(&fitted)})
				if (s->*what != w)
					printf("info: %s grid drew\n%s\n      for\n%s\n",
					       s == &own ? "the font's own" : "the 8x16",
					       qPrintable(s->*what), want);
			return own.*what == w && fitted.*what == w;
		};
		printf("info: a terminal's cell gave a %dx%d grid\n",
		       grid.width(), grid.height());
		CHECK(grid != QSize(GridMetrics::cw(), GridMetrics::ch())
		          && both(&Seen::one, " text"),
		      "a style sheet's border on a box of one row is not drawn through"
		      " its words, on the font's own grid and on one fitted to 8x16");
		CHECK(both(&Seen::three, " one two\n three four\n five six"),
		      "nor on one of three, whose words are in its first and last row:"
		      " the box is whole or it is not there");
		CHECK(both(&Seen::room, "┌──────────┐\n│text      │\n└──────────┘"),
		      "and one with a row to itself on every side is whole");
		CHECK(both(&Seen::styles, "text|text|text|text|text|"),
		      "and a round, a dashed, a double, a raised and a one-sided border"
		      " leave nothing beside the words either");
		CHECK(both(&Seen::label, " text"),
		      "and a label's own border goes for its own words");
		CHECK(both(&Seen::button, "─────text─────")
		          && both(&Seen::edit, "text──────────"),
		      "while a button and a field keep theirs in the one row they have");
		CHECK(both(&Seen::items, "text\nmore\n──────────────"),
		      "and a line a sheet puts under a list's items is not drawn beside"
		      " an item's words, only on a row of its own");
		CHECK(both(&Seen::named, "──Name────────\n│            │\n"
		                         "│            │\n└────────────┘"),
		      "and a group box keeps the border its name stands in");
		CHECK(both(&Seen::titled, " Name\n ┌──────────┐\n │          │\n"
		                          " │          │\n └──────────┘"),
		      "and a border taken back leaves the box that is drawn in the same"
		      " cells");
		CHECK(both(&Seen::beside, "┌───────over─┐\n│            │\n"
		                          "└────────────┘"),
		      "and a neighbour laid over a border takes none of it but its own"
		      " cells");
	}
	// ---- an editor that draws its own text (8.903) ------------------------
	{
		// As QScintilla does: a run to a style, the blanks left out, its own
		// height to a line, and the caret in its viewport's pixels.
		struct Editor : QAbstractScrollArea {
			QFont own;
			int line = 22, caret = 0;           // the place in the last line
			QStringList words{QStringLiteral("size"), QStringLiteral("="),
			                  QStringLiteral("true")};
			Editor() {
				setAttribute(Qt::WA_InputMethodEnabled);
				setFocusPolicy(Qt::StrongFocus);
			}
			int advance() const {
				return QFontMetrics(own).horizontalAdvance(QLatin1Char('M'));
			}
			void paintEvent(QPaintEvent *) override {
				QPainter p(viewport());
				p.setFont(own);
				for (int row = 0; row < 8; ++row) {
					int at = 0;
					for (const QString &w : words) {
						p.drawText(at * advance(),
						           row * line + QFontMetrics(own).ascent(), w);
						at += int(w.size()) + 1;
					}
				}
			}
			QVariant inputMethodQuery(Qt::InputMethodQuery q) const override {
				if (q != Qt::ImCursorRectangle)
					return QAbstractScrollArea::inputMethodQuery(q);
				return QRect(caret * advance(), 7 * line, 1, line);
			}
		};
		QWidget win;                            // first, as it owns the editor
		Editor ed;
		ed.own = QFont(qApp->font().family());
		ed.own.setPixelSize(12);
		win.setAttribute(Qt::WA_DontShowOnScreen);
		auto *v = new QVBoxLayout(&win);
		v->addWidget(&ed);
		win.resize(GridMetrics::cells(40, 14));
		win.show();
		ed.setFocus();
		QCoreApplication::processEvents();
		InputRouter r(&win);
		Compositor c(&win, &r);
		CellBuffer b(40, 14);
		c.compose(b);
		const QStringList rows = b.to_text().split(QLatin1Char('\n'));
		int last = -1;
		for (int i = 0; i < rows.size(); ++i)
			if (rows.at(i).contains(QStringLiteral("true"))) last = i;
		const QString row = last < 0 ? QString() : rows.at(last);
		CHECK(row.contains(QStringLiteral("size = true")),
		      "a space an editor leaves between two words is one, though its font"
		      " is narrower than the grid's");
		bool on_text = last >= 0;
		const int start = int(row.indexOf(QStringLiteral("size")));
		const int places[][2] = {{0, 0}, {2, 2}, {4, 4}, {7, 7}, {9, 9}, {11, 11}};
		for (const auto &at : places) {
			ed.caret = at[0];
			c.compose(b);
			const auto cell = c.cursor_cell();
			if (!cell || *cell != QPoint(start + at[1], last)) {
				printf("info: the caret before letter %d of `%s` is at %d,%d and"
				       " its line begins at %d,%d\n", at[0], qPrintable(row.trimmed()),
				       cell ? cell->x() : -1, cell ? cell->y() : -1, start, last);
				on_text = false;
			}
		}
		CHECK(on_text, "and its caret is in the row and at the letter its text was"
		      " drawn at, not where its pixels are");
		const QFont fixed = QFontDatabase::systemFont(QFontDatabase::FixedFont);
		CHECK(QFontInfo(fixed).fixedPitch() && fixed.pointSizeF() > 0
		      && QFontMetrics(fixed).height() == GridMetrics::ch()
		      && QFontMetrics(fixed).horizontalAdvance(QLatin1Char('M'))
		         == GridMetrics::cw(),
		      "a program that asks for the system's fixed font has the grid's");
	}

	// ---- the grid in the terminal's own cell shape (8.809) ---------------
	{
		const int cw0 = GridMetrics::cw(), ch0 = GridMetrics::ch();
		const QFont base = grid_font_request();
		const auto shape = [](const QFont &f) {
			const QFontMetrics fm(f);
			return QSize(fm.horizontalAdvance(QStringLiteral("M")), fm.height());
		};
		const QFont kitty = grid_font_for_cell(base, QSize(9, 18));
		CHECK(shape(kitty) == QSize(9, 18) && kitty.letterSpacing() == 0
		          && grid_font_problem(kitty).isEmpty(),
		      "kitty's 9x18 cell is a size of the grid's own font, unspaced");
		const QFont xterm = grid_font_for_cell(base, QSize(6, 13));
		CHECK(shape(xterm) == QSize(6, 13) && grid_font_problem(xterm).isEmpty(),
		      "and xterm's 6x13 is reached by a size and a letter spacing");
		const QFont kept = grid_font_for_cell(base, QSize(6, 13), true);
		CHECK(kept.pixelSize() == base.pixelSize()
		          && shape(kept) == QSize(9, ch0),
		      "a size the user chose is kept, and the spacing alone gives the"
		      " cell its shape");
		CHECK(grid_font_for_cell(base, QSize()) == base,
		      "and no cell reported changes nothing");

		struct Reporting : NullBackend {
			using NullBackend::NullBackend;
			QSize cell{9, 18};
			Capabilities capabilities() const override {
				Capabilities c = NullBackend::capabilities();
				c.cell_px = cell;
				return c;
			}
		};
		int label_spacing = 0, six_lines = 0;
		bool by_hand = false, whole = false, fits = false;
		const auto run = [&](QSize *grid, QSize *window, QSize cell = QSize(9, 18)) {
			Reporting backend(QSize(40, 12));
			backend.cell = cell;
			QWidget win;
			auto *v = new QVBoxLayout(&win);
			auto *label = new QLabel(QStringLiteral("cells"));
			v->addWidget(label);
			// Placed by its own hand, on the grid there was at the time.
			auto *board = new QWidget;
			auto *first = new QLabel(QStringLiteral("one"), board);
			auto *second = new QLabel(QStringLiteral("two"), board);
			first->setGeometry(cw0, ch0, 4 * cw0, ch0);
			second->setGeometry(6 * cw0, 2 * ch0, 5 * cw0, ch0);
			// A list whose items ask for the width the view has.
			struct Wide : QStyledItemDelegate {
				using QStyledItemDelegate::QStyledItemDelegate;
				QSize sizeHint(const QStyleOptionViewItem &,
				               const QModelIndex &) const override {
					const auto *of = qobject_cast<QAbstractItemView *>(parent());
					return QSize(of->viewport()->width(), GridMetrics::ch());
				}
			};
			auto *list = new QListWidget;
			list->setItemDelegate(new Wide(list));
			list->addItem(QStringLiteral("row"));
			v->addWidget(list, 2);
			auto *boat = new QLabel(board);
			boat->setPixmap(QPixmap(120, 76));
			boat->setGeometry(cw0, 4 * ch0, 120, 76);
			v->addWidget(board, 1);
			win.setAttribute(Qt::WA_DontShowOnScreen);
			int ticks = 0;
			QTimer quitter;
			quitter.setInterval(10);
			QObject::connect(&quitter, &QTimer::timeout, qApp, [&] {
				if (++ticks < 3) return;            // a frame or two first
				*grid = QSize(GridMetrics::cw(), GridMetrics::ch());
				*window = win.size();
				label_spacing = qRound(label->font().letterSpacing());
				six_lines = QLabel(QStringLiteral("1\n2\n3\n4\n5\n6"))
				                .sizeHint().height();
				const int w = GridMetrics::cw(), h = GridMetrics::ch();
				by_hand = first->geometry() == QRect(w, h, 4 * w, h)
				       && second->geometry() == QRect(6 * w, 2 * h, 5 * w, h);
				fits = list->horizontalScrollBar()->maximum() == 0;
				whole = boat->pos() == QPoint(w, 4 * h)
				     && boat->width() + w / 2 >= 120
				     && boat->height() + h / 2 >= 76;
				QCoreApplication::quit();
			});
			quitter.start();
			exec(*qApp, win, backend);
			quitter.stop();
		};
		QSize grid, window;
		// Qt 5 has no size of 18 whose lines are a row apart, so it keeps the
		// font's own and has the cell's shape as near as whole pixels come.
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
		const QSize fitted(9, 18), narrow(6, 13);
#else
		const QSize fitted(10, 19), narrow(9, 19);
#endif
		run(&grid, &window);
		CHECK(grid == fitted
		      && window == QSize(40 * fitted.width(), 12 * fitted.height()),
		      "a terminal reporting a 9x18 cell gets a 9x18 grid, and the window"
		      " is its cells in that grid");
		CHECK(by_hand, "and what the application placed by hand is in the"
		      " cells it was put in");
		CHECK(fits, "and a list's items are laid out in the width the view has"
		      " after it");
		CHECK(whole, "and a picture so placed is not cut down with them");
		CHECK(GridMetrics::cw() == cw0 && GridMetrics::ch() == ch0,
		      "and the grid goes back when the run ends");
		run(&grid, &window, QSize(6, 13));
		CHECK(grid == narrow && label_spacing == -1,
		      "a 6x13 cell, reached with letter spacing, is measured with it,"
		      " and every widget carries the spacing");
		// Qt 5 only: DejaVu Sans Mono's lines are closer than its height there.
		run(&grid, &window, QSize(8, 17));
		printf("info: an 8x17 cell gave a grid of %dx%d, and a label of six lines"
		       " %d px\n", grid.width(), grid.height(), six_lines);
		CHECK(six_lines == 6 * grid.height(),
		      "a label of six lines asks for six rows on a grid fitted to 8x17");
		run(&grid, &window, QSize(18, 36));
		CHECK(grid == fitted
		      && window == QSize(40 * fitted.width(), 12 * fitted.height()),
		      "a cell twice the font's own gives its shape to the grid and not"
		      " its size, so what a program sizes in pixels holds as much");
		qputenv("QTTY_GRID", "font");
		run(&grid, &window);
		qunsetenv("QTTY_GRID");
		CHECK(grid == QSize(cw0, ch0),
		      "QTTY_GRID=font keeps the font's own cell");
		// Before any window, from what the kernel knows of the terminal.
		const int tty = ::posix_openpt(O_RDWR | O_NOCTTY);
		winsize ws{};
		ws.ws_col = 80;
		ws.ws_row = 24;
		::ioctl(tty, TIOCSWINSZ, &ws);
		CHECK(!fit_grid_to_terminal(tty) && GridMetrics::cw() == cw0,
		      "a terminal whose kernel gives no pixels leaves the grid to be"
		      " fitted when it answers");
		ws.ws_xpixel = 80 * 9 + 5;                 // and a margin
		ws.ws_ypixel = 24 * 18 + 5;
		::ioctl(tty, TIOCSWINSZ, &ws);
		const auto is_fitted = [&] {
			return QSize(GridMetrics::cw(), GridMetrics::ch()) == fitted;
		};
		CHECK(fit_grid_to_terminal(tty) == (fitted != QSize(cw0, ch0))
		          && is_fitted(),
		      "and one that gives them has its cell before the program's"
		      " first window");
		run(&grid, &window);
		CHECK(is_fitted(),
		      "which a question asked first, a run of its own, leaves as it was");
		apply_font_now();
		const QRect before = QGuiApplication::primaryScreen()->geometry();
		CHECK(before == QRect(QPoint(0, 0), GridMetrics::cells(80, 24)),
		      "a program that asks for its screen is given the terminal, before"
		      " its first window");
		::close(tty);
		fit_grid_to_terminal(-1);
		QWidget shown;
		QRect full, usable;
		int menu = 0;
		QTimer asks;
		QObject::connect(&asks, &QTimer::timeout, qApp, [&] {
			asks.stop();
			full = QGuiApplication::primaryScreen()->geometry();
			usable = QGuiApplication::screens().first()->availableGeometry();
			// Forty rows, in Qt's own code: one column on Qt's own screen.
			QMenu tall;
			for (int i = 0; i < 40; ++i) tall.addAction(QStringLiteral("Item"));
			menu = tall.sizeHint().height() / GridMetrics::ch();
			QCoreApplication::quit();
		});
		asks.start(20);
		{
			NullBackend small(QSize(40, 12));
			exec(*qApp, shown, small);
		}
		asks.stop();
		const QRect here(QPoint(0, 0), GridMetrics::cells(40, 12));
		CHECK(full == here && usable == here,
		      "and the one it runs in, while it runs");
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
		CHECK(menu >= 40, "but Qt is not, or it would fold a menu of forty rows");
#else
		(void)menu;
		printf("SKIP: but Qt is not, or it would fold a menu of forty rows: the"
		       " screen of Qt 5 is no larger\n");
#endif
	}

	// ---- a program that decides at its start, and what it holds ------------
	{
		NullBackend backend(QSize(40, 12));
		QWidget win;
		auto *v = new QVBoxLayout(&win);
		QLineEdit *field[3];
		for (QLineEdit *&f : field) v->addWidget(f = new QLineEdit);
		// Before any loop runs quit() does nothing, so what is still running
		// is ended by a timer, with another status.
		QObject guard;
		const auto run = [&](int ms) {
			QTimer end;
			QObject::connect(&end, &QTimer::timeout, &guard,
			                 [] { QCoreApplication::exit(99); });
			end.start(ms);
			return exec(*qApp, win, backend);
		};
		QTimer::singleShot(0, &guard, [] { QCoreApplication::exit(3); });
		CHECK(run(3000) == 3,
		      "a program that leaves in its first events has left, with its own"
		      " status");

		// The style it set, set again by the same pointer.
		QPointer<QStyle> chosen;
		QTimer::singleShot(0, &guard, [&] {
			chosen = QStyleFactory::create(QStringLiteral("Windows"));
			QApplication::setStyle(chosen);
			QApplication::setStyle(chosen);
			QTimer::singleShot(50, &guard, [] { QCoreApplication::exit(4); });
		});
		run(3000);
		CHECK(chosen, "a style a program sets twice is still there for it");
		QApplication::setStyle(QStringLiteral("Fusion"));    // for what follows
		QCoreApplication::processEvents();

		// Shown before the run, which makes the window active to Qt.
		struct Told : QObject {
			int in = 0, out = 0;
			bool eventFilter(QObject *, QEvent *e) override {
				in += e->type() == QEvent::FocusIn;
				out += e->type() == QEvent::FocusOut;
				return false;
			}
		} first, third;
		QWidget other;
		other.resize(GridMetrics::cells(40, 12));
		bool at_once = false, forward = false;
		int step = 0, waited = 0;
		win.show();
		QT_WARNING_PUSH
		QT_WARNING_DISABLE_DEPRECATED
		QApplication::setActiveWindow(&win);
		QT_WARNING_POP
		field[0]->setFocus();
		QTimer steps;
		QObject::connect(&steps, &QTimer::timeout, &guard, [&] {
			if (QThread::currentThread()->loopLevel() < 1) return;
			switch (step++) {
			case 0: {
				field[0]->installEventFilter(&first);
				field[2]->installEventFilter(&third);
				MouseEvent m;
				const QPoint px = field[2]->mapTo(&win, QPoint(GridMetrics::cw(),
				                                              GridMetrics::ch() / 2));
				m.cell = QPoint(px.x() / GridMetrics::cw(),
				                px.y() / GridMetrics::ch());
				m.button = 1;
				m.press = true;
				backend.sink()->on_mouse(m);
				m.press = false;
				m.release = true;
				backend.sink()->on_mouse(m);
				break;
			}
			case 1: {
				field[0]->removeEventFilter(&first);
				field[2]->removeEventFilter(&third);
				field[1]->setFocus();
				const bool has = field[1]->hasFocus(), had = field[2]->hasFocus();
				at_once = has && !had && QApplication::focusWidget() == field[1];
				other.show();
				break;
			}
			case 2: bring_forward(&win); break;
			case 3:
				forward = current_window() == &win;
				if (!forward && ++waited < 50) { --step; break; }
				QCoreApplication::exit(5);
				break;
			default: break;
			}
		});
		steps.start(60);
		const int status = run(20000);
		CHECK(status == 5 && first.out == 1 && third.in == 1 && !first.in
		      && !third.out, "a press tells the field it leaves and the one it"
		      " reaches once each, where Qt sends the events as well");
		CHECK(at_once, "setFocus() is there to be asked about at once");
		CHECK(forward, "and activateWindow() works as an event handler's last"
		      " statement");
	}

	// ---- a font chosen DURING a run re-lays every window ------------------
	//
	// Section 0b asked whether a late set_font() should work rather than
	// warn, and named the cost: cw and ch size every widget, so making it
	// work means re-measuring and then re-laying every window. 8.516 took
	// it on the holder's instruction, and this is the half the warning
	// could never have -- the window has to come out the same size in CELLS
	// and a different size in pixels.
	//
	// Driven from inside exec() by a repeating timer, which is the pattern
	// the backend-seam fixture above establishes and for its reason: a
	// zero-timer fires before app.exec() and the run never ends.
	//
	// A BIGGER font deliberately. The offscreen platform refuses to shrink a
	// window below its layout's minimum and says so, so a smaller font would
	// measure the clamp rather than the relayout -- which is the kind of
	// fixture that passes on the safe side of its own hazard.
	{
		NullBackend backend(QSize(40, 12));
		QWidget win;
		auto *v = new QVBoxLayout(&win);
		auto *body = new QLabel(QStringLiteral("body"));
		v->addWidget(body);
		const int cw0 = GridMetrics::cw(), ch0 = GridMetrics::ch();

		bool changed = false;
		QSize cells_before, cells_after, px_after;
		int cw1 = 0, ch1 = 0, widget_px = 0;
		QTimer tick;
		tick.setInterval(10);
		QObject::connect(&tick, &QTimer::timeout, qApp, [&] {
			if (!changed) {
				cells_before = Qtty::terminal_cells();
				Qtty::set_font(QStringLiteral("DejaVu Sans Mono"), 24);
				changed = true;
				return;                   // let the resize settle a tick
			}
			cw1 = GridMetrics::cw();
			ch1 = GridMetrics::ch();
			cells_after = Qtty::terminal_cells();
			px_after = win.size();
			// A WIDGET's font, which is the only thing that witnesses
			// FontEnforcer being told. It holds a copy of the base and
			// reacts to FontChange -- and setFont() raises one -- so a
			// stale base puts every widget straight back to the family the
			// grid is no longer measured against. Asserted on the widget
			// rather than on QApplication::font(), because the enforcer
			// runs between the two.
			widget_px = body->font().pixelSize();
			QCoreApplication::quit();
		});
		tick.start();
		exec(*qApp, win, backend);
		tick.stop();
		Qtty::set_font(QString(), 0);              // leave the grid as found
		QCoreApplication::processEvents();

		CHECK(cells_before == QSize(40, 12) && cells_after == cells_before,
		      "a font change does not move the terminal's cell count, which"
		      " is the premise: the window is the same size in cells and a"
		      " different size in pixels");
		CHECK(cw1 > cw0 && ch1 > ch0,
		      "and the grid was re-measured from the font chosen during the"
		      " run, rather than stored for a reader that had already run");
		CHECK(px_after == QSize(40 * cw1, 12 * ch1),
		      "so the window comes out the terminal's cell count times the"
		      " NEW cell, which is the re-laying the warning could not do");
		CHECK(widget_px == 24,
		      "and a widget carries the new size too, the font enforcer"
		      " having been told -- left holding its old base it would put"
		      " every widget back on the FontChange setFont() raises");
		CHECK(GridMetrics::cw() == cw0 && GridMetrics::ch() == ch0,
		      "and the grid is back as this check found it, so nothing after"
		      " it is measuring a font this one chose");
	}

	// ----------------- whether the terminal is dark, which Qt cannot say
	//
	// The premise first, because the whole function rests on it: Qt's own
	// spelling is permanently Unknown under qtty. prepare_environment()
	// pins QT_QPA_PLATFORMTHEME empty on purpose, and Qt's generic theme
	// reports no colour scheme -- so an application asking the way it knows
	// how gets nothing, for ever, and would have no signal that it had.
	// Asserted rather than assumed: if a Qt release ever answers here, this
	// reddens and somebody re-reads the paragraph above.
	{
		// QStyleHints::colorScheme() ARRIVED IN Qt 6.5, and this check is
		// about Qt's OWN answer rather than about qtty's -- so on a build
		// where Qt has no such accessor there is nothing to ask and the
		// check steps over. It is the one check in this file that is about
		// Qt's spelling rather than about the terminal.
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
		printf("info: qApp->styleHints()->colorScheme() is %d, Qt's"
		       " Unknown being %d\n",
		       int(qApp->styleHints()->colorScheme()),
		       int(Qt::ColorScheme::Unknown));
		CHECK(qApp->styleHints()->colorScheme() == Qt::ColorScheme::Unknown,
		      "Qt's own colour scheme is Unknown under qtty's pinned"
		      " platform theme, which is why the terminal is asked instead");
#else
		printf("SKIP: Qt's own colour scheme is Unknown under qtty's pinned"
		       " platform theme, which is why the terminal is asked"
		       " instead\n      QStyleHints::colorScheme() arrived in"
		       " Qt 6.5\n");
#endif

		// Mutable colours, so one run can be asked about several terminals.
		// The same shape as TellingBackend above and for the same reason: a
		// value read once before the loop cannot show that the answer is
		// being computed rather than remembered.
		struct SchemeBackend : NullBackend {
			using NullBackend::NullBackend;
			bool bg_known = true, fg_known = true;
			QColor bg = QColor(0x1c, 0x1c, 0x1c);
			QColor fg = QColor(0xd0, 0xd0, 0xd0);
			Capabilities capabilities() const override {
				Capabilities c = NullBackend::capabilities();
				c.background_known = bg_known;
				c.background = bg;
				c.foreground_known = fg_known;
				c.foreground = fg;
				return c;
			}
		};
		SchemeBackend backend(QSize(20, 6));
		QWidget win;
		win.resize(GridMetrics::cells(20, 6));

		// Before the run, for the same reason capabilities() and
		// terminal_cells() are asked before theirs: with no backend there is
		// nothing to know, and saying so is what stops a caller acting on a
		// default that happens to look plausible.
		CHECK(Qtty::color_scheme() == Qtty::ColorScheme::Unknown,
		      "before a run the terminal's colour scheme is Unknown, there"
		      " being no terminal to have asked");

		// Each configuration read from INSIDE the run, which is the only
		// seat an application could read it from.
		Qtty::ColorScheme dark_seen = Qtty::ColorScheme::Light;
		Qtty::ColorScheme light_seen = Qtty::ColorScheme::Dark;
		Qtty::ColorScheme no_bg = Qtty::ColorScheme::Dark;
		Qtty::ColorScheme no_fg = Qtty::ColorScheme::Dark;
		Qtty::ColorScheme grey_light_fg = Qtty::ColorScheme::Unknown;
		Qtty::ColorScheme grey_dark_fg = Qtty::ColorScheme::Unknown;
		// A translucent shape over the terminal's own ground, washed against
		// the colour the terminal said it has (8.800). Asked here because it
		// needs a terminal that has said one, and this run has two.
		auto wash_over_terminal = [] {
			Qtty::CellBuffer b(4, 1);
			Qtty::CellPaintDevice dev(b);
			QPainter p(&dev);
			p.setPen(Qt::NoPen);
			p.setBrush(QColor(0xff, 0x8b, 0x33, 80));
			const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
			p.drawPolygon(QPolygonF({QPointF(0, 0), QPointF(cw * 8, 0),
			                         QPointF(0, ch * 2)}));
			p.end();
			return b.at(1, 0).bg;
		};
		Qtty::Color wash_said, wash_unsaid;
		int step = 0;
		QTimer stepper;
		stepper.setInterval(5);
		QObject::connect(&stepper, &QTimer::timeout, qApp, [&] {
			switch (step) {
			case 0:
				dark_seen = Qtty::color_scheme();
				wash_said = wash_over_terminal();
				// The reverse terminal: a light ground under dark text.
				backend.bg = QColor(0xff, 0xff, 0xff);
				backend.fg = QColor(0x20, 0x20, 0x20);
				break;
			case 1:
				light_seen = Qtty::color_scheme();
				// A terminal that answered OSC 11 and ignored OSC 10.
				backend.bg = QColor(0x1c, 0x1c, 0x1c);
				backend.fg = QColor(0xd0, 0xd0, 0xd0);
				backend.fg_known = false;
				break;
			case 2:
				no_fg = Qtty::color_scheme();
				backend.fg_known = true;
				backend.bg_known = false;
				break;
			case 3:
				no_bg = Qtty::color_scheme();
				wash_unsaid = wash_over_terminal();
				backend.bg_known = true;
				// THE CONTROL. A mid-grey ground -- #636464 is one a real
				// desktop ships -- with a foreground on either side of it.
				// A comparison against a fixed midpoint answers the same
				// thing twice here, because the background it is weighing
				// has not moved; only the pair the terminal actually
				// reports separates them.
				backend.bg = QColor(0x63, 0x64, 0x64);
				backend.fg = QColor(0xd0, 0xd0, 0xd0);
				break;
			case 4:
				grey_light_fg = Qtty::color_scheme();
				backend.fg = QColor(0x20, 0x20, 0x20);
				break;
			case 5:
				grey_dark_fg = Qtty::color_scheme();
				break;
			default:
				QCoreApplication::quit();
				return;
			}
			++step;
		});
		stepper.start();
		const int scheme_rc = exec(*qApp, win, backend);
		stepper.stop();

		CHECK(scheme_rc == 0, "the colour-scheme run returns cleanly");
		CHECK(dark_seen == Qtty::ColorScheme::Dark,
		      "a terminal reporting a dark background under a light"
		      " foreground answers Dark");
		CHECK(light_seen == Qtty::ColorScheme::Light,
		      "and the reverse pair answers Light");
		CHECK(no_fg == Qtty::ColorScheme::Unknown,
		      "a terminal that answered OSC 11 and not OSC 10 answers"
		      " Unknown, one colour saying nothing about a comparison");
		CHECK(no_bg == Qtty::ColorScheme::Unknown,
		      "and so does one that answered OSC 10 and not OSC 11, the"
		      " two halves failing separately");
		{
			// Between the brush and #1c1c1c per channel: a mix with the
			// ground the terminal reported, and not the brush laid opaque.
			const QRgb w = wash_said.value();
			CHECK(wash_said.kind() == Qtty::Color::Rgb
			      && qRed(w) > 0x1c && qRed(w) < 0xff
			      && qGreen(w) > 0x1c && qGreen(w) < 0x8b
			      && qBlue(w) > 0x1c && qBlue(w) < 0x33,
			      "a translucent shape over the terminal's own ground is"
			      " mixed with the background the terminal reported");
			CHECK(wash_unsaid.kind() == Qtty::Color::Rgb
			      && (wash_unsaid.value() & 0xffffff) == 0xff8b33u,
			      "and where it reported none the shape is laid down opaque,"
			      " which is the control: the same code with nothing said");
		}
		printf("info: mid-grey #636464 answers %d under a light foreground"
		       " and %d under a dark one, Dark being %d\n",
		       int(grey_light_fg), int(grey_dark_fg),
		       int(Qtty::ColorScheme::Dark));
		CHECK(grey_light_fg == Qtty::ColorScheme::Dark
		      && grey_dark_fg == Qtty::ColorScheme::Light,
		      "and one mid-grey background answers differently under a"
		      " lighter foreground than under a darker one, which a"
		      " comparison against a fixed midpoint cannot do");

		// Cleared afterwards, like capabilities() and terminal_cells(): a
		// scheme from a run that has ended is a claim about a screen nobody
		// owns, and a caller cannot tell a stale answer from a current one.
		CHECK(Qtty::color_scheme() == Qtty::ColorScheme::Unknown,
		      "and afterwards it goes back to Unknown");
	}

	// ------------------------- a modal dialog run with exec() (nested loop)
	{
		// `if (d.exec() == QDialog::Accepted)` is how a large share of Qt
		// applications ask a question, and it runs a NESTED QEventLoop --
		// which nothing here had ever run. It works because this library
		// owns no loop of its own: input arrives on a QSocketNotifier and
		// frames on a timer, so a nested loop pumps both exactly as the
		// outer one does.
		//
		// That is worth pinning rather than inferring. A backend that grew
		// a read loop of its own would freeze every dialog in every
		// application at once, and the application would look hung with
		// nothing anywhere to say why.
		//
		// BOUNDED BY THE SUITE'S OWN TIMEOUT and not by anything here: if
		// the nested loop does not run, exec() never returns and no timer
		// inside it can fire, so this hangs rather than failing.
		// running-code.md calls that worse than no gate, and it is the
		// same tax the drag checks pay -- the alternative is not testing
		// the thing at all.
		NullBackend backend(QSize(40, 12));
		QWidget win;
		auto *v = new QVBoxLayout(&win);
		v->setContentsMargins(0, 0, 0, 0);
		v->setSpacing(0);
		v->addWidget(new QLabel(QStringLiteral("under"), &win));
		v->addStretch();

		int result = -1;
		QString drawn_while_up, before_up;
		bool opened = false;
		// Repeating rather than singleShot(0), for the reason the capability
		// block above gives: a zero timer fires before there is a loop to
		// run in, and this one has to run INSIDE one.
		int waited = 0;
		QTimer opener;
		opener.setInterval(10);
		QObject::connect(&opener, &QTimer::timeout, [&] {
			// Once there is a frame, which on a loaded machine may be later
			// than this timer. By tries, as below.
			if (opened || (backend.last_frame().isEmpty() && ++waited < 400))
				return;
			opened = true;
			// What the screen held BEFORE the dialog, so the check
			// below discriminates: "the frame contains MODAL" would
			// pass just as well if it always had.
			before_up = backend.last_frame();
			QDialog d(&win);
			d.setModal(true);
			auto *dv = new QVBoxLayout(&d);
			dv->addWidget(new QLabel(QStringLiteral("MODAL")));
			// Read what the terminal is drawing from INSIDE the nested
			// loop, which is the whole question: not whether exec()
			// returns, but whether the screen went on living while it
			// was up.
			// POLLS rather than sampling once. The first version read
			// last_frame() from a single 10 ms timer and assumed the
			// compositor had drawn the dialog by then -- true on an
			// ordinary run, and a race it loses under valgrind, where
			// it failed while 1199 other checks passed. Waiting for
			// the condition tests the same thing and stops asserting
			// a schedule.
			//
			// Bounded by TRIES, not by wall clock: valgrind stretches
			// the clock and a wall-clock bound would shrink with it,
			// which is how a timing fix becomes a second timing bug.
			QTimer closer;
			int tries = 0;
			closer.setInterval(10);
			QObject::connect(&closer, &QTimer::timeout, [&] {
				drawn_while_up = backend.last_frame();
				if (drawn_while_up.contains(QStringLiteral("MODAL"))
				    || ++tries > 400)
					d.accept();
			});
			closer.start();
			result = d.exec();
			qApp->quit();
		});
		opener.start();
		const int rc = exec(*qApp, win, backend);
		opener.stop();

		CHECK(rc == 0 && result == QDialog::Accepted,
		      "a modal dialog run with exec() returns, so a nested event "
		      "loop runs here at all");
		CHECK(!before_up.isEmpty()
		      && !before_up.contains(QStringLiteral("MODAL"))
		      && drawn_while_up.contains(QStringLiteral("MODAL")),
		      "and the terminal drew the dialog while that loop was "
		      "spinning -- absent before it opened, present during it, "
		      "which is what an application asking with exec() depends on");
	}

	// ---- windows the program sizes for a desktop, and the terminal's own ----
	{
		// Sets its size back each time it is changed, a moment later.
		struct Insists : QWidget {
			int times = 0;
			void resizeEvent(QResizeEvent *) override {
				if (size() == QSize(300, 150) || ++times > 500) return;
				QTimer::singleShot(0, this, [this] { resize(300, 150); });
			}
		};
		const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
		// What earlier sections left open would each be a tab in the strip.
		QVector<QPointer<QWidget>> left;
		for (QWidget *w : QApplication::topLevelWidgets())
			if (w->isVisible()) { left.append(w); w->hide(); }
		NullBackend backend(QSize(40, 12));
		QWidget win;
		(new QVBoxLayout(&win))->addWidget(new QTextEdit);
		QDialog big(&win);
		auto *form = new QVBoxLayout(&big);
		form->addWidget(new QTextEdit);
		form->addWidget(new QPushButton(QStringLiteral("Accept")));
		QWidget other;
		other.setWindowTitle(QStringLiteral("other"));
		auto *column = new QVBoxLayout(&other);
		column->setContentsMargins(0, 0, 0, 0);
		column->addWidget(new QListWidget);
		column->addWidget(new QLabel(QStringLiteral("LASTROW")));
		QWidget placed;
		auto *field = new QLineEdit(&placed);
		field->setGeometry(0, 0, cw * 10, ch);
		auto *far = new QPushButton(QStringLiteral("Faraway"), &placed);
		far->setGeometry(0, ch * 20, cw * 12, ch);
		Insists stubborn;

		QSize dialog_px, again_px, small_px, alone_px, placed_px, stubborn_px;
		QString dialog_frame, tab_frame, far_frame;
		int step = 0, stubborn_times = 0;
		QTimer steps;
		steps.setInterval(20);
		QObject::connect(&steps, &QTimer::timeout, [&] {
			if (QThread::currentThread()->loopLevel() < 1) return;
			// Drawn now, whatever the machine's load, so that a step sees
			// what the one before it did.
			Qtty::redraw();
			Qtty::redraw();
			switch (step++) {
			case 0: big.resize(900, 700); big.open(); break;
			case 1:
				dialog_px = big.size();
				dialog_frame = backend.last_frame();
				big.close();
				win.resize(1600, 900);
				break;
			case 2: again_px = win.size(); other.resize(100, 60); other.show(); break;
			case 3:
				small_px = other.size();
				tab_frame = backend.last_frame();
				win.hide();
				break;
			case 4: alone_px = other.size(); placed.resize(700, ch * 22);
				placed.show(); other.hide(); break;
			case 5: placed_px = placed.size(); far->setFocus();
				backend.sink()->on_key(KeyEvent{Qt::Key_Shift, {}, false, false, true});
				break;
			case 6: far_frame = backend.last_frame(); placed.hide();
				stubborn.resize(300, 150); stubborn.show(); break;
			case 9: stubborn_px = stubborn.size(); stubborn_times = stubborn.times;
				stubborn.hide(); QCoreApplication::exit(0); break;
			default: break;
			}
		});
		steps.start();
		exec(*qApp, win, backend);
		steps.stop();
		for (const QPointer<QWidget> &w : left) if (w) w->show();
		printf("info: in 40x12 cells (%dx%d px): a dialog of 900x700 is %dx%d,"
		       " the window resized to 1600x900 %dx%d, a second one %dx%d and"
		       " alone %dx%d, one placed by hand %dx%d, one that insists %dx%d"
		       " after %d\n", 40 * cw, 12 * ch, dialog_px.width(),
		       dialog_px.height(), again_px.width(), again_px.height(),
		       small_px.width(), small_px.height(), alone_px.width(),
		       alone_px.height(), placed_px.width(), placed_px.height(),
		       stubborn_px.width(), stubborn_px.height(), stubborn_times);
		CHECK(dialog_px == QSize(40 * cw, 12 * ch)
		      && dialog_frame.contains(QStringLiteral("Accept")),
		      "a dialog sized for a desktop is fitted to the terminal, its"
		      " buttons on the screen");
		CHECK(again_px == QSize(40 * cw, 12 * ch),
		      "and a window the program resizes while it runs keeps the"
		      " terminal's size");
		CHECK(small_px == QSize(40 * cw, 11 * ch)
		      && tab_frame.contains(QStringLiteral("LASTROW")),
		      "a window opened later has the terminal, less the strip's row,"
		      " and its last row is seen");
		CHECK(alone_px == QSize(40 * cw, 12 * ch),
		      "and that row too once it is the only one");
		CHECK(placed_px == QSize(40 * cw, 21 * ch)
		      && far_frame.contains(QStringLiteral("Faraway")),
		      "a window whose widgets were placed by hand is as tall as they"
		      " reach, so that the last of them can be scrolled to");
		CHECK(stubborn_px == QSize(300, 150) && stubborn_times < 5,
		      "and one that sets its own size again is let have it");
	}

	// ---- a window opened later, the first hidden, as after a login ----
	{
		QVector<QPointer<QWidget>> left;
		for (QWidget *w : QApplication::topLevelWidgets())
			if (w->isVisible()) { left.append(w); w->hide(); }
		const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
		NullBackend backend(QSize(40, 12));
		QWidget login;
		auto *wrong = new QPushButton(QStringLiteral("Log in"), &login);
		wrong->setGeometry(0, 0, cw * 20, ch * 4);
		QWidget main;
		auto *right = new QPushButton(QStringLiteral("Open"), &main);
		right->setGeometry(0, ch * 2, cw * 20, ch);
		auto *field = new QLineEdit(&main);
		field->setGeometry(0, ch * 4, cw * 20, ch);
		auto *view = new QTextEdit(QStringLiteral("film"), &main);
		view->setGeometry(0, ch * 6, cw * 20, ch * 4);
		int pressed = 0, elsewhere = 0, step = 0;
		QObject::connect(right, &QPushButton::clicked, [&] { ++pressed; });
		QObject::connect(wrong, &QPushButton::clicked, [&] { ++elsewhere; });
		QWidget *after_hide = nullptr;
		QString whole, back;
		QTimer steps;
		steps.setInterval(20);
		QObject::connect(&steps, &QTimer::timeout, [&] {
			if (QThread::currentThread()->loopLevel() < 1) return;
			// Drawn now, whatever the machine's load, so that a step sees
			// what the one before it did.
			Qtty::redraw();
			Qtty::redraw();
			MouseEvent m;
			switch (step++) {
			case 0: main.show(); login.hide(); break;
			case 1:
				m.cell = QPoint(3, 2); m.button = 1; m.press = true;
				backend.sink()->on_mouse(m);
				m.press = false; m.release = true;
				backend.sink()->on_mouse(m);
				break;
			case 2: field->setFocus(); break;
			case 3: field->hide(); break;
			case 4: after_hide = main.focusWidget(); break;
			case 5: view->setWindowFlags(Qt::Window); view->showFullScreen(); break;
			case 6: whole = backend.last_frame();
				view->setWindowFlags(Qt::Widget);
				view->setGeometry(0, ch * 6, cw * 20, ch * 4);
				view->showNormal();
				break;
			case 7: back = backend.last_frame(); QCoreApplication::exit(0); break;
			default: break;
			}
		});
		steps.start();
		exec(*qApp, login, backend);
		steps.stop();
		for (const QPointer<QWidget> &w : left) if (w) w->show();
		printf("info: the press reached the window shown %d time(s) and the"
		       " hidden one %d\n", pressed, elsewhere);
		CHECK(pressed == 1 && elsewhere == 0,
		      "a press in a window opened later reaches it, and not what the"
		      " first has at that place");
		CHECK(after_hide && after_hide->isVisible(),
		      "and has its focus put right when the widget with it goes");
		CHECK(whole.contains(QStringLiteral("film"))
		      && !whole.contains(QStringLiteral("<Open>")),
		      "and a window it opens comes to the front, the first one being"
		      " hidden");
		CHECK(back.contains(QStringLiteral("<Open>")),
		      "a view that filled the screen gives it back once it is a child"
		      " again");
	}

	// ---- a tall dialog placed at the terminal's edge keeps its frame ----
	{
		QVector<QPointer<QWidget>> left;
		for (QWidget *w : QApplication::topLevelWidgets())
			if (w->isVisible()) { left.append(w); w->hide(); }
		QWidget win;
		win.setAttribute(Qt::WA_DontShowOnScreen);
		win.resize(GridMetrics::cells(40, 14));
		win.show();
		QDialog tall(&win);
		tall.setAttribute(Qt::WA_DontShowOnScreen);
		tall.setModal(true);
		tall.setWindowTitle(QStringLiteral("Settings"));
		tall.resize(GridMetrics::cells(20, 12));
		tall.show();
		InputRouter r(&win);
		Compositor c(&win, &r);
		int framed = 0;
		for (const QPoint &at : { QPoint(0, 0), QPoint(20, 2), QPoint(5, 1) }) {
			tall.move(at.x() * GridMetrics::cw(), at.y() * GridMetrics::ch());
			CellBuffer b(40, 14);
			c.compose(b);
			framed += b.to_text().contains(QStringLiteral("Settings"));
		}
		CHECK(framed == 3, "a dialog against the terminal's edge stands off it"
		      " by its frame, where there is room for one");
		tall.resize(GridMetrics::cells(20, 13));
		tall.move(0, GridMetrics::ch());
		CellBuffer b(40, 14);
		c.compose(b);
		CHECK(!b.to_text().contains(QStringLiteral("Settings"))
		      && tall.y() == GridMetrics::ch(),
		      "and where there is none it stays where it was put");
		tall.hide();
		for (const QPointer<QWidget> &w : left) if (w) w->show();
	}

	// ---- a graphics effect is off for as long as a run draws the window ----
	{
		QVector<QPointer<QWidget>> left;
		for (QWidget *w : QApplication::topLevelWidgets())
			if (w->isVisible()) { left.append(w); w->hide(); }
		QWidget win;
		win.setAttribute(Qt::WA_DontShowOnScreen);
		win.resize(GridMetrics::cells(20, 3));
		QLabel words(QStringLiteral("shaded"), &win);
		words.setGeometry(QRect(QPoint(0, GridMetrics::ch()), GridMetrics::cells(10, 1)));
		auto *const fade = new QGraphicsOpacityEffect;
		fade->setOpacity(0.7);
		words.setGraphicsEffect(fade);
		win.show();
		InputRouter r(&win);
		bool drawn = false, off = false, hidden = false;
		{
			Compositor c(&win, &r);
			const auto frame = [&c] {
				CellBuffer b(20, 3);
				c.compose(b);
				return b.to_text();
			};
			drawn = frame().contains(QStringLiteral("shaded"));
			off = !fade->isEnabled();
			fade->setOpacity(0);
			hidden = !frame().contains(QStringLiteral("shaded"));
		}
		CHECK(drawn && off, "a run turns an effect off and draws the words");
		CHECK(hidden, "until the effect hides them, as one that fades does");
		fade->setOpacity(0.7);
		{ Compositor c(&win, &r); CellBuffer b(20, 3); c.compose(b); }
		CHECK(fade->isEnabled(), "and it is on again when the run is over");
		for (const QPointer<QWidget> &w : left) if (w) w->show();
	}

	// ---- a dialog beside a window the platform had made the active one ----
	{
		QVector<QPointer<QWidget>> left;
		for (QWidget *w : QApplication::topLevelWidgets())
			if (w->isVisible()) { left.append(w); w->hide(); }
		struct Counts : QDialog {
			int shows = 0;
			void showEvent(QShowEvent *e) override {
				++shows;
				QDialog::showEvent(e);
			}
		};
		NullBackend backend(QSize(40, 12));
		Counts first;
		auto *list = new QListWidget(&first);
		list->addItem(QStringLiteral("row"));
		list->setFocus();
		int behind = 0;
		QObject::connect(new QShortcut(QKeySequence(Qt::Key_Escape), &first),
		                 &QShortcut::activated, [&] { ++behind; });
		// As an unmodified program does, before exec() has the window.
		first.show();
		QT_WARNING_PUSH
		QT_WARNING_DISABLE_DEPRECATED
		QApplication::setActiveWindow(&first);
		QT_WARNING_POP
		// A popup has the keys and does not make its window the active one.
		struct Choices : QWidget {
			using QWidget::QWidget;
			int pressed = 0, left = 0;
			void keyPressEvent(QKeyEvent *) override { ++pressed; }
			bool eventFilter(QObject *, QEvent *e) override {
				left += isVisible() && e->type() == QEvent::WindowDeactivate;
				return false;
			}
		};
		Choices choices(&first, Qt::Popup);
		first.installEventFilter(&choices);
		QDialog settings;
		auto *field = new QListWidget(&settings);
		field->addItem(QStringLiteral("setting"));
		field->setFocus();
		bool open = true;
		int step = 0;
		QTimer steps;
		steps.setInterval(20);
		QObject::connect(&steps, &QTimer::timeout, [&] {
			if (QThread::currentThread()->loopLevel() < 1) return;
			Qtty::redraw();
			Qtty::redraw();
			switch (step++) {
			case 0: settings.show(); break;
			case 1:
				backend.sink()->on_key({Qt::Key_Escape, QString(), false,
				                        false, false});
				break;
			case 2: open = settings.isVisible(); break;
			case 3:
				QT_WARNING_PUSH
				QT_WARNING_DISABLE_DEPRECATED
				QApplication::setActiveWindow(&first);
				QT_WARNING_POP
				choices.resize(GridMetrics::cells(8, 2));
				choices.show();
				break;
			case 4:
				backend.sink()->on_key({Qt::Key_Down, QString(), false,
				                        false, false});
				break;
			case 5:
				choices.hide();
				QCoreApplication::exit(0);
				break;
			default: break;
			}
		});
		steps.start();
		exec(*qApp, first, backend);
		steps.stop();
		CHECK(choices.pressed == 1 && choices.left == 0,
		      "a popup has the keys while the window behind it stays the active one");
		QT_WARNING_PUSH
		QT_WARNING_DISABLE_DEPRECATED
		QApplication::setActiveWindow(nullptr);
		QT_WARNING_POP
		for (const QPointer<QWidget> &w : left) if (w) w->show();
		printf("info: Escape closed the dialog %d, reached the window behind"
		       " %d time(s); %d showEvent()s\n", int(!open), behind, first.shows);
		CHECK(!open && behind == 0,
		      "Escape closes the dialog in front, whatever shortcut the active"
		      " window behind it has");
		CHECK(first.shows == 1,
		      "and a window the program had shown is not shown a second time");
	}

	// ---- leaving asks every window, not the one exec() was given ----
	{
		struct Asks : QWidget {
			bool saved = false;
			int asked = 0;
			void closeEvent(QCloseEvent *e) override {
				++asked;
				if (!saved) e->ignore();
			}
		};
		QVector<QPointer<QWidget>> left;
		for (QWidget *w : QApplication::topLevelWidgets())
			if (w->isVisible()) { left.append(w); w->hide(); }
		NullBackend backend(QSize(40, 12));
		QWidget login;
		(new QVBoxLayout(&login))->addWidget(new QPushButton(QStringLiteral("In")));
		Asks document;
		(new QVBoxLayout(&document))->addWidget(new QPushButton(QStringLiteral("Ok")));
		int step = 0, asked_first = 0;
		bool lived = false;
		QTimer steps;
		steps.setInterval(20);
		QObject::connect(&steps, &QTimer::timeout, [&] {
			if (QThread::currentThread()->loopLevel() < 1) return;
			// Drawn now, whatever the machine's load, so that a step sees
			// what the one before it did.
			Qtty::redraw();
			Qtty::redraw();
			const KeyEvent leave{Qt::Key_D, QString(), true, false, false};
			switch (step++) {
			case 0: document.show(); login.hide(); break;
			case 1: backend.sink()->on_key(leave); break;
			case 2: lived = document.isVisible(); asked_first = document.asked;
				document.saved = true; backend.sink()->on_key(leave); break;
			case 5: QCoreApplication::exit(7); break;
			default: break;
			}
		});
		steps.start();
		const int rc = exec(*qApp, login, backend);
		steps.stop();
		for (const QPointer<QWidget> &w : left) if (w) w->show();
		printf("info: the document was asked %d time(s) and then %d, and exec()"
		       " returned %d after %d steps\n", asked_first, document.asked, rc,
		       step);
		CHECK(lived && asked_first == 1 && step > 2,
		      "leaving the program asks the window the user is in, which can"
		      " refuse, and not only the one exec() was given");
		CHECK(rc == 0 && document.asked == 2 && !document.isVisible(),
		      "and leaves once it agrees");
	}

	// ------------------- the idiom an application actually writes: the
	// static QMessageBox helpers, which construct, exec() and destroy in
	// one call. Nothing here had ever run one, and the difference is not
	// academic: 8.196's crash needed a QMessageBox specifically -- three
	// QDialogs opened and closed happily against the unfixed library and
	// the second message box took the process down. Two in a row, because
	// one proves only that the first survives.
	{
		NullBackend backend(QSize(40, 12));
		QWidget win;
		auto *v = new QVBoxLayout(&win);
		v->setContentsMargins(0, 0, 0, 0);
		v->addWidget(new QLabel(QStringLiteral("under"), &win));
		v->addStretch();

		int answered = 0;
		bool asked = false;
		QTimer opener;
		opener.setInterval(10);
		QObject::connect(&opener, &QTimer::timeout, [&] {
			if (asked) return;
			asked = true;
			// The box answers itself: a timer inside the nested loop
			// presses its default. Bounded by tries rather than by the
			// clock, for the reason the block above gives.
			for (int round = 0; round < 2; ++round) {
				QTimer closer;
				int tries = 0;
				closer.setInterval(10);
				QObject::connect(&closer, &QTimer::timeout, [&] {
					// CLICK the button rather than accept() the
					// dialog. QMessageBox::exec() returns the standard
					// button that was clicked, and a bare accept()
					// leaves clickedButton() null -- so it returned
					// NoButton, which is 0, and the first version of
					// this check read that as a failure of the library
					// rather than of the fixture.
					if (auto *box = qobject_cast<QMessageBox *>(
					        QApplication::activeModalWidget())) {
						if (auto *yes = box->button(QMessageBox::Yes))
							yes->click();
						return;
					}
					if (++tries > 400) qApp->quit();
				});
				closer.start();
				const int got = QMessageBox::question(
				    &win, QStringLiteral("t"), QStringLiteral("body"));
				if (got == QMessageBox::Yes) ++answered;
				printf("info: message box %d answered %s after %d idle "
				       "turn(s)\n", round,
				       got == QMessageBox::Yes ? "Yes" : "something else",
				       tries);
				closer.stop();
			}
			qApp->quit();
		});
		opener.start();
		const int rc = exec(*qApp, win, backend);
		opener.stop();
		CHECK(rc == 0 && answered == 2,
		      "two QMessageBox::question() calls in a row each open, run "
		      "their nested loop and answer -- the commonest dialog idiom "
		      "in Qt, and the one no fixture here had ever run");
	}

	// --------------------------------------- font provisioning (5.3, risk R3)
	{
		// The font setup() installed, rather than a second one built here to
		// the same recipe. The two parted company the moment the recipe grew
		// a hinting request: reconstructing it drops whatever the copy does
		// not remember to repeat, and this check then reports on a font no
		// program uses. Read from the application and it is the grid font by
		// construction.
		const QFont mono = QApplication::font();
		// The ambient scaling levers are pinned by prepare_environment(), and
		// this is what notices if that stops happening. It discriminates under
		// a clean environment precisely because nothing else sets these: an
		// empty value means the pin is gone, not that the machine is tidy.
		//
		// It is not cosmetic. With QT_SCALE_FACTOR=2 the line height came out
		// 18.6406 px and setup() refused to start -- the font guard working
		// correctly on a cause that was the environment, so every qtty program
		// simply would not run on a HiDPI desktop that sets it.
		CHECK(qgetenv("QT_SCALE_FACTOR") == QByteArray("1"),
		      "prepare_environment() pins QT_SCALE_FACTOR");
		CHECK(qgetenv("QT_SCREEN_SCALE_FACTORS").isEmpty(),
		      "and QT_SCREEN_SCALE_FACTORS");

		// The fourth lever, and the one that is not an environment variable:
		// hinting comes from the user's fontconfig. setup() asks for full
		// hinting on the font it builds, and this is what notices if that
		// stops happening.
		//
		// It discriminates everywhere, which the end-to-end form does not.
		// On an account whose fontconfig already selects hintfull -- the
		// account this tree was written on -- the metrics are 10x19 with the
		// request and 10x19 without it, so an assertion on the numbers
		// inspects nothing there. Reading the request back off the installed
		// font fails the moment the line is deleted, on any account.
		//
		// The command that discriminates end-to-end, on a machine whose
		// fontconfig leaves the packaged hintslight default in place, is to
		// run the suite at all: without the request the metrics come back
		// 9.625 x 18.6406 and setup() aborts before the first check.
		CHECK(QApplication::font().hintingPreference() == QFont::PreferFullHinting,
		      "setup() installed a font that asks for full hinting");
		// That the ENFORCER carries it too is checked in suite_grid, beside
		// the class-font simulation, because that is the only place a widget's
		// font is actually rebuilt. A plain widget here inherits the
		// application font untouched -- the enforcer returns early on it --
		// so a probe placed at this end would report on inheritance and pass
		// whatever the enforcer does. Confirmed by sabotage: it did.

		CHECK(grid_font_problem(mono).isEmpty(),
		      "the grid font passes the integral-metrics check");

		// The guard above is about metrics, and a substitute satisfies it
		// whenever its own happen to be whole numbers. Measured with DejaVu
		// Sans Mono taken out of the font list: qtty ran on Noto Mono, same
		// 10x19 cell, and the whole suite passed without a word about it --
		// 828 checks that day, dated because it records a run rather than
		// describing this one. A
		// family cannot be pinned the way the platform, the theme, the scaling
		// and the hinting are -- a font that is not installed cannot be
		// conjured -- so it is announced.
		CHECK(grid_font_substitution(mono).isEmpty(),
		      "the grid font is the one that was asked for");
		QFont absent(QStringLiteral("No Such Family At All"));
		absent.setPixelSize(16);
		const QString said = grid_font_substitution(absent);
		CHECK(!said.isEmpty(),
		      "and a family Qt resolves elsewhere is reported, not accepted");
		CHECK(said.contains(QStringLiteral("No Such Family At All"))
		      && said.contains(QFontInfo(absent).family()),
		      "naming both what was asked for and what arrived");

		// LEADING, which every other check here is blind to. ch comes from
		// height() and a text document lays out at lineSpacing(); a font
		// where those differ puts every editor line on two rows, and
		// nothing said so. Reported from fuzznet, who measured a framed
		// editor one setting at a time and found neither the frame nor the
		// read-only flag mattered while the font made all of it.
		//
		// The partition is asserted first, because this machine's grid
		// font has no leading and a check that only ever sees zero cannot
		// tell a working detector from a broken one.
		CHECK(grid_font_leading(mono).isEmpty(),
		      "the grid font lays its lines out one to a row");

		// SEVERAL CANDIDATES, NOT ONE, and the reason is measured. This
		// named gallant12x22 alone, which carries 1.44 px of leading on
		// Qt 6 -- and 0.00 on Qt 5, where height() answers 17 rather than
		// 16 so the two metrics coincide. The whole block therefore stepped
		// over on Qt 5 under the message "no font with leading is
		// installed", which was not true of this machine: of 2334 families
		// here, 1897 report leading on Qt 5 against 95 on Qt 6. The skip
		// blamed the font set for a property of the Qt, and the detector
		// went unexercised on that arm for as long as it existed.
		//
		// Fixed pitch first, because the fault being detected is an editor
		// in a monospace grid, then two that carry leading on both arms.
		// EACH MUST RESOLVE TO ITSELF: an absent family resolves to a
		// substitute, and the substitute's leading is not evidence about
		// the family named -- measured, Atari800 and C059 do not resolve
		// here while reporting leading, so taking the metric alone would
		// have tested an accident.
		static const char *const leaded_candidates[] = {
			"gallant12x22", "Classic Console",
			"DejaVu Math TeX Gyre", "Bitstream Charter",
		};
		QFont leaded;
		QString leaded_name;
		for (const char *cand : leaded_candidates) {
			const QString want = QString::fromLatin1(cand);
			QFont f(want);
			f.setPixelSize(16);
			if (QFontInfo(f).family() != want) continue;
			const QFontMetricsF m(f);
			if (qAbs(m.lineSpacing() - m.height()) < 0.01) continue;
			leaded = f;
			leaded_name = want;
			break;
		}
		if (leaded_name.isEmpty()) {
			printf("SKIP: no candidate family resolves with leading under "
			       "this Qt, so the detector cannot be shown to fire\n");
			printf("SKIP: no candidate family resolves with leading under "
			       "this Qt, so what it says the leading costs is "
			       "untested\n");
		} else {
			const QFontMetricsF lfm(leaded);
			printf("info: leading fixture is '%s', height %.2f px and line "
			       "spacing %.2f px\n", qPrintable(leaded_name),
			       lfm.height(), lfm.lineSpacing());
			const QString lead = grid_font_leading(leaded);
			CHECK(!lead.isEmpty(),
			      "and a font whose leading is not zero is reported");
			CHECK(lead.contains(QStringLiteral("leading"))
			      && lead.contains(QStringLiteral("row")),
			      "saying what it costs rather than only that it differs");
		}

		// The check this replaced compared the advance of 'i' with that of
		// 'M', which a proportional font fails on the same pair -- but it was
		// an assert, so it did nothing in a release build. This one is a
		// value, and is read in both.
		QFont prop(QStringLiteral("DejaVu Sans"));
		prop.setPixelSize(16);
		if (QFontInfo(prop).fixedPitch()) {
			printf("SKIP: no proportional font resolved, so "
			       "rejecting one is untested\n");
			printf("SKIP: no proportional font resolved, so the "
			       "rejection's wording is untested\n");
		} else {
			CHECK(!grid_font_problem(prop).isEmpty(),
			      "a proportional font is rejected");
			CHECK(grid_font_problem(prop).contains(QStringLiteral("fixed pitch")),
			      "the rejection says what was wrong with it");


			// The guard's NUMERIC branches are unreachable here, and this is a
			// measurement rather than an assumption. grid_font_problem() refuses
			// a fractional line height, a fractional advance, and either of them
			// at zero or less; only the fixed-pitch message above has ever been
			// produced by a test.
			//
			// Tried, all giving integral metrics on this font engine: letter
			// spacing (which QFontMetricsF::horizontalAdvance(QChar) ignores
			// entirely -- it is applied when laying out a run, not to a single
			// character), stretch at 50, 62, 75 and 150, stretch at 1, 3, 5 and 8
			// which the engine clamps so the advance never falls below 1, and
			// fractional point sizes of 10.5, 11.3 and 13.7. Every one produced a
			// whole-number advance and a height of 19.
			//
			// They are not dead code: an engine with subpixel metrics or a
			// fractional device pixel ratio produces exactly what they refuse,
			// which is the case qtty pins QT_SCALE_FACTOR to avoid. Left
			// uncovered deliberately, said here rather than left as a silent gap
			// for somebody to rediscover.
		}

		// A DUAL-WIDTH font is accepted although fontconfig does not call it
		// fixed pitch: its narrow glyphs share one advance and its wide ones
		// advance exactly twice it, so it is the one kind of font that
		// carries wide text on the grid. Refused until 2026-11-24.
		QFont dual;
		bool found = false;             // a QFont with no name has the default's
		for (const char *family : {"TakaoGothic", "Noto Sans Mono CJK JP",
		                           "Noto Sans Mono CJK SC", "Sarasa Mono SC"}) {
			QFont f(QString::fromLatin1(family));
			f.setPixelSize(20);
			f.setHintingPreference(QFont::PreferFullHinting);
			// Asked of the database: QFontInfo answers with the name it was
			// given where the machine has none by it and a fallback stands in.
			if (QFontDatabase().families().contains(f.family())) {
				dual = f;
				found = true;
				break;
			}
		}
		if (!found) {
			printf("SKIP: no dual-width font is installed, so accepting "
			       "one is untested\n");
			printf("SKIP: no dual-width font is installed, so its wide "
			       "advance is unmeasured\n");
		} else {
			const QFontMetricsF dm(dual);
			printf("info: dual-width font %s, advances %.2f and %.2f, fixed"
			       " pitch %d\n", qPrintable(dual.family()),
			       dm.horizontalAdvance(QChar(u'M')),
			       dm.horizontalAdvance(QChar(u'一')),
			       QFontInfo(dual).fixedPitch());
			// The premise: the font really is one the old fixed-pitch test
			// refused, and its wide glyph really is two narrow ones.
			CHECK(!QFontInfo(dual).fixedPitch()
			      && qFuzzyCompare(dm.horizontalAdvance(QChar(u'一')),
			                       2 * dm.horizontalAdvance(QChar(u'M'))),
			      "a dual-width font is not fixed pitch to fontconfig, and "
			      "its wide glyph advances exactly two narrow ones");
			CHECK(grid_font_problem(dual).isEmpty(),
			      "and the grid accepts it, being the one kind of font that "
			      "carries wide text in whole cells");
		}
	}

	// Where Qt puts a menu on a terminal WIDER than the offscreen QScreen.
	// QMenu::popup() clamps its result into screen()->availableGeometry(),
	// and the offscreen platform's screen is a fixed 800x800 -- which at a
	// 10x19 cell is 80 columns by 42 rows. A maximised terminal on an
	// ordinary display is around 200x55, so the clamp is not an edge case:
	// it is where most users are.
	//
	// The compositor takes a popup's own geometry as the anchor, so a menu
	// Qt has already moved is drawn where Qt moved it -- detached from the
	// item that opened it, by as many columns as the terminal is wide.
	//
	// Asserted as the RELATIONSHIP between where it was asked for and where
	// it went, not as a column number, which would be measuring this test's
	// arithmetic.
	{
		QMenu m(QStringLiteral("Wide"));
		m.addAction(QStringLiteral("Item"));
		// 100 columns by 26 rows, which is (1000, 494) px. Chosen to sit
		// beyond the 800x800 default and inside the 1280x1024 Xvfb screen
		// the xcb arm runs on, so the check discriminates the fix on BOTH
		// platforms rather than asserting a property only true where qtty
		// owns the screen. The first version asked for column 150, which is
		// off a real 1280-pixel display -- so it failed under xcb, and it
		// was right to: a real screen genuinely has an edge.
		const QPoint asked(100 * cw, 26 * ch);
		m.popup(asked);
		QCoreApplication::processEvents();
		const QPoint got = m.geometry().topLeft();
		const QRect want(asked, m.geometry().size());
		const QRect avail = QGuiApplication::primaryScreen()->availableGeometry();
		printf("info: a menu asked for px (%d,%d) was placed at (%d,%d),"
		       " on a %dx%d screen\n", asked.x(), asked.y(), got.x(), got.y(),
		       avail.width(), avail.height());
		m.close();
		QCoreApplication::processEvents();
		// WHETHER THE SCREEN COULD BE ENLARGED IS A PROPERTY OF THE PLUGIN
		// AND IS ASKED RATHER THAN ASSUMED. prepare_environment() hands the
		// offscreen platform a 10000x10000 screen through `configfile=`, an
		// option Qt 5.15's offscreen plugin does not have -- it ignores the
		// argument silently and keeps its 800x600 default, measured in
		// 8.466. So the clamp Qt applies there is unavoidable from this
		// library, and a check asserting otherwise is asserting a platform
		// it is not running on.
		//
		// Asked as a run-time precondition rather than `#if QT_VERSION`,
		// which would be the wrong question in three ways: it is right
		// under xcb on BOTH versions, where the screen is real and holds
		// the asked position; it would still fire if a Qt 6 plugin stopped
		// honouring the option; and it states what the check actually
		// needs, which a version number does not.
		if (!avail.contains(want)) {
			printf("SKIP: a menu opens where it was asked to, past the 80"
			       " columns the offscreen platform defaults to\n      the"
			       " screen is %dx%d and cannot hold a menu at (%d,%d), so"
			       " Qt's own clamp is not this library's to undo"
			       " -- project.md 8.466\n",
			       avail.width(), avail.height(), asked.x(), asked.y());
		} else {
			CHECK(got == asked,
			      "a menu opens where it was asked to, past the 80 columns the"
			      " offscreen platform defaults to");
		}
	}

	// THE TERMINAL GOING AWAY STOPS THE PROGRAM, which nothing checked.
	// InputRouter::on_terminal_lost() is one line -- qApp->quit() -- and
	// its comment says why it is a seam at all: the same thing used to
	// arrive as a synthesised Ctrl+D and went through the quit-key loop,
	// so set_quit_keys() or a text field claiming the chord took it away
	// with them. The seam exists because the old path was breakable, and
	// nothing guarded the new one: a change making it conditional again
	// would have gone unnoticed.
	//
	// The backend half IS covered -- suite_backend counts the call on a
	// fake sink -- and the router half, the part that actually stops,
	// was not.
	{
		QWidget win;
		win.setAttribute(Qt::WA_DontShowOnScreen);
		win.resize(GridMetrics::cells(10, 3));
		win.show();
		InputRouter router(&win);
		QCoreApplication::processEvents();

		// A REPEATING trigger, for the reason the exec() check above
		// gives in as many words: a zero-timer fires before the loop is
		// running, quit() is a no-op then, and the test hangs. This one
		// fires whenever the loop actually starts.
		QTimer trigger;
		int fired = 0;
		QObject::connect(&trigger, &QTimer::timeout, [&] {
			++fired;
			router.on_terminal_lost();
		});
		trigger.start(10);
		// AND A SAFETY NET, so a failure is a red check rather than a
		// hung suite. If the router stops asking, this quits at five
		// seconds and the elapsed time is what says which of the two
		// did it.
		QTimer safety;
		safety.setSingleShot(true);
		QObject::connect(&safety, &QTimer::timeout, qApp,
		                 &QCoreApplication::quit);
		safety.start(5000);
		QElapsedTimer elapsed;
		elapsed.start();
		qApp->exec();
		trigger.stop();
		safety.stop();
		printf("info: the loop ended after %lld ms, %d trigger(s)\n",
		       static_cast<long long>(elapsed.elapsed()), fired);
		CHECK(fired > 0 && elapsed.elapsed() < 2500,
		      "a terminal that goes away stops the program, unconditionally "
		      "and not through the quit keys that used to carry it");
	}

	// ------------------------------------------------------ GridGuard (5.3/9)
	{
		GridGuard::install(*qApp);

		// WHETHER A GUARD IS WATCHING AT ALL, which violations() cannot
		// say: it returns a count, and zero means both "every geometry
		// landed on the grid" and "nothing was looking". That is not a
		// hypothetical -- setup() installs the guard inside
		// `#ifndef QT_NO_DEBUG`, so a RELEASE build has none, and this
		// suite only ever sees the installed case because the line above
		// installs it by hand.
		//
		// Measured on a release build of a scratch program: a window with
		// a deliberately off-grid child reported 0 violations, and the
		// same binary with install(app) called by hand reported 2. An
		// application asserting the count without asserting this is
		// asserting nothing on the build it ships.
		//
		// The false case is NOT reachable from here -- the guard is
		// installed for the life of the process and there is no uninstall
		// -- so this check proves the accessor answers and the scratch
		// measurement above is what proves it discriminates. Said rather
		// than implied.
		CHECK(GridGuard::installed(),
		      "the grid guard says whether it is watching, which a count "
		      "of zero cannot");

		// The widgets have to be shown, and that is not a detail. QWidget::resize()
		// on a hidden widget sets the geometry and defers the QResizeEvent until
		// the widget is shown, so a guard driven by resize events sees nothing
		// from one that never appears. The first version of this test resized two
		// hidden widgets: the misaligned one was not caught, and the aligned one
		// "raised nothing" because nothing was ever delivered to raise. One half
		// failed honestly and the other passed vacuously, off the same mistake.
		QWidget aligned;
		aligned.setAttribute(Qt::WA_DontShowOnScreen);
		aligned.show();
		QCoreApplication::processEvents();
		GridGuard::reset();                       // ignore whatever show() sized it to
		CHECK(GridGuard::violations() == 0, "guard starts clean");

		aligned.resize(GridMetrics::cells(10, 4));
		aligned.move(cw * 2, ch * 3);
		QCoreApplication::processEvents();
		CHECK(GridGuard::violations() == 0,
		      "a cell-multiple geometry raises nothing");

		QWidget off;
		off.setAttribute(Qt::WA_DontShowOnScreen);
		off.show();
		QCoreApplication::processEvents();
		GridGuard::reset();
		off.resize(10 * cw + 1, 4 * ch);
		QCoreApplication::processEvents();
		CHECK(GridGuard::violations() > 0,
		      "a width one pixel off the grid is caught");

		// AND THE MESSAGE NAMES THE WIDGET'S OWN CLASS, which the checks
		// here never read: they count violations, so the warning could have
		// said anything. It said the nearest class that declared Q_OBJECT --
		// and a custom widget needs no signals, slots or properties, so one
		// that declares none was reported as `QWidget`. This message exists
		// so an author can FIND the widget whose geometry they can correct,
		// and a base class name is nothing to search a tree for. 8.585.
		//
		// The fixture declares no Q_OBJECT deliberately, because that is the
		// case that was broken; a widget carrying the macro was named
		// correctly all along and cannot tell the two spellings apart.
		{
			struct OffGridPlot : QWidget { using QWidget::QWidget; };
			OffGridPlot plot;
			plot.setAttribute(Qt::WA_DontShowOnScreen);
			plot.show();
			QCoreApplication::processEvents();
			GridGuard::reset();
			g_said.clear();
			QtMessageHandler prev = qInstallMessageHandler(keep_message);
			plot.resize(10 * cw + 3, 4 * ch);
			QCoreApplication::processEvents();
			qInstallMessageHandler(prev);
			printf("info: the guard said '%s'\n", qPrintable(g_said.trimmed()));
			CHECK_LOGGED(g_said.contains(QStringLiteral("OffGridPlot"))
			          && !g_said.contains(QStringLiteral("QWidget '")),
			      "and names the widget's own class rather than the nearest one"
			      " that declared Q_OBJECT, which is what an author has to"
			      " search their tree for");
		}

		// F5: QHeaderView and QScrollBar self-size and land off the grid however
		// the style is written. They are exempt by name so that the guard does not
		// fire on every item view -- which is how a guard becomes noise and then
		// gets switched off.
		QScrollBar bar;
		CHECK(GridGuard::is_exempt(&bar), "QScrollBar is exempt (F5)");
		QTreeWidget tree;
		CHECK(GridGuard::is_exempt(tree.header()), "QHeaderView is exempt (F5)");
		CHECK(!GridGuard::is_exempt(&off), "a plain widget is not exempt");

		// AND A WIDGET QT'S OWN LAYOUT PLACES, which is what made a
		// QMainWindow unusable with the guard on. Measured on a window
		// shaped like netcfgd's -- menu bar, toolbar, tab widget, dock,
		// status bar -- the guard reported NINE violations and forgave
		// none: the dock's editor, the QDockWidget and the QStatusBar,
		// each placed by QMainWindowLayout or QDockWidgetLayout, layouts
		// an application cannot instantiate, name or configure.
		{
			QMainWindow main;
			main.menuBar()->addMenu(QStringLiteral("&File"));
			main.setCentralWidget(new QTabWidget);
			main.statusBar()->addWidget(new QLabel(QStringLiteral("up")));
			auto *dock = new QDockWidget(QStringLiteral("Log"));
			dock->setWidget(new QPlainTextEdit);
			main.addDockWidget(Qt::BottomDockWidgetArea, dock);
			main.setAttribute(Qt::WA_DontShowOnScreen);
			main.resize(60 * cw, 20 * ch);
			main.show();
			QCoreApplication::processEvents();
			CHECK(GridGuard::is_exempt(main.statusBar())
			      && GridGuard::is_exempt(dock),
			      "a status bar and a dock widget are exempt, being placed "
			      "by a layout no application can reach");

			// THE FIRST CONTROL, and it is the case the guard exists for: a
			// widget the application placed with a layout it wrote down is
			// still checked, however far inside a QMainWindow it sits.
			auto *page = new QWidget;
			auto *mine = new QVBoxLayout(page);
			auto *ours = new QLabel(QStringLiteral("mine"));
			mine->addWidget(ours);
			main.setCentralWidget(page);
			QCoreApplication::processEvents();
			CHECK(!GridGuard::is_exempt(ours),
			      "while a widget in the application's own layout is not, "
			      "which is the case the guard exists for");

			// THE SECOND CONTROL, for the other half of the test. A layout
			// class the APPLICATION defines must not be forgiven just for
			// being unusual -- a custom layout is exactly where a program
			// puts widgets off the grid -- and the module comparison is
			// what separates it from QMainWindowLayout. Without that half
			// this passes for the wrong reason.
			struct OwnLayout : QLayout {
				QList<QLayoutItem *> items;
				void addItem(QLayoutItem *i) override { items.append(i); }
				int count() const override { return int(items.size()); }
				QLayoutItem *itemAt(int i) const override {
					return items.value(i);
				}
				QLayoutItem *takeAt(int i) override {
					return i >= 0 && i < items.size() ? items.takeAt(i)
					                                  : nullptr;
				}
				// A LAYOUT OWNS THE ITEMS IT IS GIVEN. addWidget() calls
				// QLayoutPrivate::createWidgetItem(), and Qt's own layouts
				// delete theirs in their destructors; this one did not, so
				// it leaked 88 bytes per run. Caught by the sanitized arm
				// of the six configurations and by nothing else -- the
				// plain suite and make check had been green on it since
				// the fixture landed.
				~OwnLayout() override {
					while (QLayoutItem *i = takeAt(0)) delete i;
				}
				QSize sizeHint() const override { return QSize(40, 40); }
				void setGeometry(const QRect &r) override {
					QLayout::setGeometry(r);
					for (QLayoutItem *i : items)
						i->setGeometry(QRect(r.topLeft(), QSize(41, 41)));
				}
			};
			auto *odd = new QWidget;
			auto *own = new OwnLayout;
			odd->setLayout(own);
			auto *inside = new QLabel(QStringLiteral("x"));
			own->addWidget(inside);
			main.setCentralWidget(odd);
			QCoreApplication::processEvents();
			CHECK(!GridGuard::is_exempt(inside),
			      "nor one in a layout the application wrote itself, which "
			      "is what the module comparison is for");
			GridGuard::reset();
		}

		GridGuard::reset();
		CHECK(GridGuard::violations() == 0, "reset clears the count");
	}

	// A widget is painted for the frame and not also into Qt's own backing
	// store, which nobody is shown (8.824) -- while a picture the program
	// takes of it is painted as ever, and the next update still asks.
	{
		struct Counted : QWidget {
			int paints = 0;
			using QWidget::QWidget;
			void paintEvent(QPaintEvent *) override {
				++paints;
				QPainter p(this);
				p.fillRect(rect(), paints % 2 ? Qt::red : Qt::blue);
			}
		};
		NullBackend backend(QSize(20, 4));
		QWidget win;
		win.setAttribute(Qt::WA_DontShowOnScreen);
		auto *w = new Counted(&win);
		w->setGeometry(0, 0, cw * 10, ch * 2);
		win.resize(GridMetrics::cells(20, 4));
		win.show();
		QCoreApplication::processEvents();
		InputRouter router(&win);
		Compositor comp(&win, &router);
		FrameScheduler sched(&backend, &comp, &win);
		sched.set_frame_interval(60000);          // frames only when asked
		sched.render_now();
		QCoreApplication::processEvents();

		w->paints = 0;
		w->update();
		QCoreApplication::processEvents();
		const int unseen = w->paints;
		sched.render_now();
		const int seen = w->paints;
		w->update();
		QCoreApplication::processEvents();
		sched.render_now();
		const int again = w->paints;
		CHECK(unseen == 0 && seen == 1 && again == 2,
		      "an updated widget is painted once, for the frame, and not into"
		      " a backing store nobody sees");
		const int before = w->paints;
		w->update();
		QCoreApplication::processEvents();
		const QImage shot = w->grab().toImage();
		const QRgb px = shot.isNull() ? 0 : shot.pixel(1, 1);
		CHECK(w->paints == before + 1 && (qRed(px) > 200 || qBlue(px) > 200),
		      "and a grab() of it is painted as ever");
	}

	// The other half of section 9's damage invariant. suite_budget asserts
	// that an unchanged tree diffs to NOTHING, with a paired everywhere-
	// different frame so a diff() returning nothing whatever it was handed
	// would fail -- the parse half, done carefully. What nothing asserted is
	// what the frame loop DOES with that answer: FrameScheduler skips
	// present() entirely when the damage is empty, and skipping is the entire
	// point of computing it.
	//
	// Found with the beerssh session's search key -- find the well-tested
	// parser, then ask what consumes it and whether anything asserts the
	// consumption.
	{
		NullBackend backend(QSize(30, 8));
		QWidget win;
		win.setAttribute(Qt::WA_DontShowOnScreen);
		auto *label = new QLabel(QStringLiteral("steady"), &win);
		label->setGeometry(0, 0, cw * 10, ch);
		win.resize(GridMetrics::cells(30, 8));
		win.show();
		QCoreApplication::processEvents();

		InputRouter router(&win);
		Compositor comp(&win, &router);
		FrameScheduler sched(&backend, &comp, &win);

		sched.render_now();
		const int first = backend.frame_count();
		CHECK(first > 0, "the first frame is always presented, having no predecessor");

		sched.render_now();
		CHECK(backend.frame_count() == first,
		      "and an unchanged tree is not presented again");

		// Paired with a frame that DID change, for the reason suite_budget
		// pairs its empty-diff checks: a scheduler that never presented
		// anything would pass the check above and fail nothing.
		label->setText(QStringLiteral("moved"));
		QCoreApplication::processEvents();
		sched.render_now();
		CHECK(backend.frame_count() > first,
		      "while a tree that changed is");

		// AND Ctrl+L FORCES ONE, which is the binding 0b held open: the
		// mechanism has been Qtty::redraw() since 8.318 and had no key,
		// so an application had to bind the most universal terminal
		// convention after Ctrl+C for itself. Taken on the copyright
		// holder's instruction 2026-10-22.
		//
		// MEASURED THROUGH THE SCHEDULER, which is the only thing that
		// can say it happened: an unchanged tree presents nothing, so a
		// frame appearing with nothing changed IS the redraw. The
		// conventions-off pass is the control, and it is the half that
		// says this is an opt-in convention rather than a key the
		// library takes.
		sched.render_now();
		const int settled = backend.frame_count();
		set_keyboard_conventions(false);
		router.on_key({Qt::Key_L, QString(), true, false, false});
		QCoreApplication::processEvents();
		sched.render_now();
		const int without = backend.frame_count();
		set_keyboard_conventions(true);
		router.on_key({Qt::Key_L, QString(), true, false, false});
		QCoreApplication::processEvents();
		sched.render_now();
		const int with = backend.frame_count();
		set_keyboard_conventions(false);
		printf("info: frames settled at %d, %d after Ctrl+L without the"
		       " conventions, %d with\n", settled, without, with);
		CHECK(with > without,
		      "Ctrl+L redraws the screen under the conventions, which is"
		      " the recourse a corrupted terminal has and had no key");
		CHECK(without == settled,
		      "and does nothing without them, the frame after it being as"
		      " quiet as any other");
	}
	{
		// The OTHER branch of that same gate, which the check above cannot
		// reach and which no widget test can see: `images_changed` compares
		// frame.images.SIZE. CellImage carries a content-addressed key --
		// the upload-once identity, and the only field that can tell two
		// pictures apart -- and the gate counts them instead.
		//
		// So a picture that changes without changing the CELLS under it
		// diffs to nothing, counts the same, and is never presented. Both
		// halves of the seam stay innocent: the compositor built the right
		// frame, and present() would have written it correctly had it been
		// called.
		struct Plot : PixelSurface {
			using PixelSurface::PixelSurface;
			QColor c = QColor(200, 40, 40);
			void paintEvent(QPaintEvent *) override {
				QPainter p(this);
				p.fillRect(rect(), c);
			}
		};
		// A terminal with pictures: in cells, a plot's pixels are its cells.
		struct Pictured : NullBackend {
			using NullBackend::NullBackend;
			Capabilities capabilities() const override {
				Capabilities can = NullBackend::capabilities();
				can.graphics = Capabilities::Kitty;
				return can;
			}
		} backend(QSize(30, 8));
		QWidget win;
		win.setAttribute(Qt::WA_DontShowOnScreen);
		auto *plot = new Plot(&win);
		plot->setGeometry(0, 0, cw * 4, ch * 2);
		win.resize(GridMetrics::cells(30, 8));
		win.show();
		QCoreApplication::processEvents();

		InputRouter router(&win);
		Compositor comp(&win, &router);
		FrameScheduler sched(&backend, &comp, &win);
		sched.render_now();
		const int before = backend.frame_count();
		sched.render_now();
		CHECK(backend.frame_count() == before,
		      "an unchanged picture is not presented again either");

		// Only the PIXELS move. The widget keeps its geometry, so the cells
		// it occupies are identical and the placement count is identical --
		// which is exactly the case a size comparison cannot express.
		plot->c = QColor(40, 200, 40);
		plot->update();
		QCoreApplication::processEvents();
		sched.render_now();
		CHECK(backend.frame_count() > before,
		      "and a picture whose pixels changed under unchanged cells is");

		// The second field of that comparison, which the first case cannot
		// reach: a picture that MOVES keeps its key, because the key is the
		// pixels. Comparing keys alone would leave it drawn where it was.
		const int moved_from = backend.frame_count();
		plot->move(cw * 6, ch * 3);
		QCoreApplication::processEvents();
		sched.render_now();
		CHECK(backend.frame_count() > moved_from,
		      "and a picture that moved with the same pixels is too");

		// And where text changed in the same frame, the region names the
		// cells the picture left and the ones it came to: a backend puts it
		// over the cells after the diff, so the diff cannot. An icon whose
		// list moved stayed behind as half blocks.
		{
			struct Region : NullBackend {
				using NullBackend::NullBackend;
				QRegion last;
				void present(const CellBuffer &f, const QRegion &d) override {
					last = d;
					NullBackend::present(f, d);
				}
			};
			Region told(QSize(30, 8));
			auto *word = new QLabel(QStringLiteral("one"), &win);
			word->setGeometry(cw * 20, ch * 7, cw * 5, ch);
			word->show();
			// A pixmap and not the surface above, which this backend's
			// terminal has painted in cells, where the diff sees it.
			QPixmap art(cw * 4, ch * 2);
			art.fill(Qt::red);
			auto *icon = new QLabel(&win);
			icon->setPixmap(art);
			icon->setGeometry(cw * 6, ch * 3, cw * 4, ch * 2);
			icon->show();
			plot->hide();
			FrameScheduler again(&told, &comp, &win);
			again.render_now();
			again.render_now();
			const QRect from(6, 3, 4, 2), to(12, 0, 4, 2);
			icon->move(cw * 12, 0);
			word->setText(QStringLiteral("two"));
			QCoreApplication::processEvents();
			again.render_now();
			QString said;
			for (const QRect &r : told.last)
				said += QStringLiteral(" %1,%2 %3x%4").arg(r.x()).arg(r.y())
				            .arg(r.width()).arg(r.height());
			printf("info: a picture moved beside a word, region%s\n",
			       qPrintable(said));
			CHECK(told.last.intersects(QRect(20, 7, 3, 1))
			      && QRegion(from).subtracted(told.last).isEmpty()
			      && QRegion(to).subtracted(told.last).isEmpty()
			      && !told.last.contains(QPoint(0, 0)),
			      "a picture that moved beside changed text has both its"
			      " places repainted");
			delete word;
			delete icon;
			plot->show();
		}

		// THE THIRD FIELD, and the one this gate is most easily blind to.
		// design.md section 5.7 gives CellImage a `z`; the struct had lost
		// it, and adding it back without adding it HERE is a trap that
		// leaves every ordering check green and the screen wrong.
		//
		// The reason is this gate. Two pictures swapping which is on top is
		// a change to the z fields and to nothing else: the keys are the
		// same pixels, the cell rectangles are the same cells, so the cells
		// under them diff to NOTHING and `damage` is empty. `images_changed`
		// is then the only thing left that can make the frame worth sending,
		// and with z outside operator== it compares equal and the reorder is
		// never presented. The stacking would be right in the buffer and
		// wrong on the terminal, with both halves innocent -- the compositor
		// composited what it was given, and present() is correct about not
		// writing a frame nobody handed it. Exactly the shape this gate was
		// already fixed once for, when it compared placements by COUNT,
		// arriving by a second route.
		//
		// Asserted on the gate's own two terms rather than through the frame
		// loop, and the reason is a real limitation rather than convenience:
		// NOTHING in this tree can set z. Both producers in cell_paint.cpp
		// leave it at its default, so every placement the compositor can
		// build agrees about depth, and a check driving FrameScheduler can
		// only ever present frames whose z fields are all 0 -- the question
		// cannot be put to it. What is asserted instead is the conjunction
		// the gate evaluates, both halves, because either alone passes for
		// the wrong reason: an empty diff with no image comparison is a
		// frame that is correctly dropped, and an image comparison over a
		// non-empty diff would have been sent anyway on the cells.
		{
			QPixmap red(cw * 3, ch * 2), blue(cw * 3, ch * 2);
			red.fill(Qt::red);
			blue.fill(Qt::blue);
			const auto two = [&](int za, int zb) {
				CellBuffer b(30, 8);
				CellImage a_img, b_img;
				a_img.key = quint64(red.cacheKey());
				a_img.cell_rect = QRect(0, 0, 3, 2);
				a_img.pixmap = red;
				a_img.z = za;
				b_img.key = quint64(blue.cacheKey());
				b_img.cell_rect = QRect(1, 0, 3, 2);
				b_img.pixmap = blue;
				b_img.z = zb;
				b.images.append(a_img);
				b.images.append(b_img);
				return b;
			};
			const CellBuffer was = two(0, 1), now = two(1, 0);
			CHECK(was.diff(now).isEmpty(),
			      "swapping two placements' z changes no cell at all");
			CHECK(was.images != now.images,
			      "and the frame gate still calls that a different frame");

			// THE SAME QUESTION FOR THE CLIP, and it has to be asked here
			// rather than end to end. 8.502 first asserted it on two real
			// placements of a scrolled surface -- same picture, clip moved
			// -- and the sabotage that drops `clip` from operator== left
			// that check GREEN, because those two placements also differ in
			// cell_rect and the comparison still reads that. An assertion
			// satisfied by a field other than the one it names, which is the
			// shape 8.501's scrolled check was caught in a day earlier.
			//
			// So the fixture differs in NOTHING ELSE: one picture, one
			// rectangle, one z, two clips. That is a real frame -- a
			// terminal resized under a surface whose widget has not moved
			// changes what its ancestors leave visible and nothing else --
			// and the cells it would produce are identical, so the gate is
			// the only thing that can notice.
			const auto clipped = [&](bool has, const QRect &r) {
				CellBuffer b(30, 8);
				CellImage im;
				im.key = quint64(red.cacheKey());
				im.cell_rect = QRect(0, 0, 3, 2);
				im.pixmap = red;
				im.has_clip = has;
				im.clip = r;
				b.images.append(im);
				return b;
			};
			const CellBuffer wide_clip = clipped(true, QRect(0, 0, 3, 2));
			const CellBuffer narrow = clipped(true, QRect(0, 0, 3, 1));
			CHECK(wide_clip.diff(narrow).isEmpty(),
			      "narrowing a placement's clip changes no cell either");
			CHECK(wide_clip.images != narrow.images,
			      "and the frame gate calls that a different frame too, so a"
			      " surface whose visible part changed is presented");
			// And the FLAG, separately: a placement that stops being clipped
			// keeps whatever rectangle it had, so comparing only the
			// rectangle would call the two identical.
			CHECK(clipped(false, QRect(0, 0, 3, 1)).images != narrow.images,
			      "and dropping the clip is a different frame from keeping"
			      " it, the rectangle beside the flag being unchanged");
			{
				// AND WHAT A FIXTURE RECORDS OF IT, which nothing read.
				// project.md 8.739.
				//
				// to_text() appends " clip x,y WxH" to a placement's line, and
				// the comment at that site says why it appends rather than
				// inserts: so every existing fixture of an unclipped
				// placement stays byte-identical. Both halves of that were
				// unasserted -- the first whole-tree coverage put those three
				// lines at zero executions -- and a fixture is how a consumer
				// characterises a scrolled surface before changing it, so a
				// wrong suffix makes every such fixture wrong together.
				//
				// THE CONTROL IS THE CLAIM ITSELF: an unclipped placement's
				// line must carry no "clip" at all. Reading only the clipped
				// case would pass for an implementation that printed the
				// suffix unconditionally, which is the one thing the comment
				// promises it does not do.
				// to_snapshot(), not to_text(): the clip is in the
				// snapshot's image block, and the comment at that site
				// draws the distinction -- to_text() could not see the
				// attribute and colour planes either. Asking the wrong
				// one of the two reads an empty line and says nothing,
				// which is what the first version of this check did.
				const QString with =
				    clipped(true, QRect(1, 0, 2, 1)).to_snapshot();
				const QString without =
				    clipped(false, QRect(1, 0, 2, 1)).to_snapshot();
				QString shown = QStringLiteral("(no image line)");
				for (const QString &l :
				     with.split(QLatin1Char('\n'), Qt::SkipEmptyParts))
					if (l.contains(QStringLiteral(" z"))) shown = l;
				printf("info: a clipped placement records \"%s\"\n",
				       qPrintable(shown));
				CHECK(with.contains(QStringLiteral(" clip 1,0 2x1"))
				      && !without.contains(QStringLiteral("clip")),
				      "a fixture records a placement's clip, and records none"
				      " for a placement that has no clip");
			}
		}
	}

	{
		// design.md section 5.7's z, at the tier that has to honour it in
		// PIXELS. The software composite -- sixel, iTerm2 and plain kitty,
		// which cannot blend over live text -- paints every placement onto
		// one finished picture, so the LAST one painted is the one on top.
		// That makes the paint order the stacking order, and the whole point
		// of z is to override it.
		//
		// THE FIXTURE IS CHOSEN SO THE PLAUSIBLE WRONG ANSWER AND THE RIGHT
		// ONE DIFFER, which for an ordering means the two orders must
		// disagree: the FIRST placement carries the HIGHER z. Two pictures
		// appended in the order a painter would produce them and left to
		// vector order give a defined, stable, fully deterministic picture
		// -- which is why "draw A then B, B is on top" passes against code
		// that has never heard of z and proves nothing. Reversing which one
		// z says is on top is the only arrangement where the two hypotheses
		// come apart.
		//
		// Called through the seam rather than through the frame loop for the
		// reason placement_paint.h states: a composed frame's placements come
		// from the widget tree, nothing sets z, and so the question cannot be
		// asked of FrameScheduler at all. The loop's own wiring is covered by
		// the software-tier checks in suite_graphics, which fail if a
		// placement stops reaching the composed picture.
		QImage canvas(cw * 8, ch * 4, QImage::Format_ARGB32);
		// Filled, not merely allocated: QImage(w, h, fmt) leaves its pixels
		// undefined, so an unfilled canvas is a fixture whose answer depends
		// on the heap -- and a check that reads one pixel out of it would be
		// the cheapest possible way to look like it was measuring something.
		canvas.fill(Qt::black);
		QPixmap first(cw * 4, ch * 2), second(cw * 4, ch * 2);
		first.fill(Qt::red);
		second.fill(Qt::blue);

		// They overlap in cells 2..3, and each keeps two cells to itself so
		// that a check reading the overlap can be paired with checks reading
		// the parts only one of them covers. Without those, a composite that
		// painted nothing but the first image would satisfy the overlap
		// assertion perfectly.
		const auto placed = [&](int z_first, int z_second) {
			QVector<CellImage> v;
			CellImage a, b;
			a.key = quint64(first.cacheKey());
			a.cell_rect = QRect(0, 0, 4, 2);
			a.pixmap = first;
			a.z = z_first;
			b.key = quint64(second.cacheKey());
			b.cell_rect = QRect(2, 0, 4, 2);
			b.pixmap = second;
			b.z = z_second;
			v.append(a);
			v.append(b);
			return v;
		};
		// The middle of a cell, so that a rounding error at a boundary
		// cannot decide which picture a check thinks it is reading.
		const auto at = [&](const QImage &img, int col, int row) {
			return img.pixel(col * cw + cw / 2, row * ch + ch / 2);
		};

		{
			QImage out = canvas;
			QPainter p(&out);
			paint_placements(p, placed(5, 1), cw, ch);
			p.end();
			CHECK(at(out, 2, 0) == qRgb(255, 0, 0),
			      "z puts the FIRST placement over a later one it overlaps");
			// The controls. An implementation that painted only the
			// higher-z placement, or that dropped the lower one entirely,
			// would pass the check above and is a different bug.
			CHECK(at(out, 0, 0) == qRgb(255, 0, 0),
			      "and the higher one still covers the cells it alone has");
			CHECK(at(out, 5, 0) == qRgb(0, 0, 255),
			      "while the lower one is drawn, not dropped");
		}
		{
			// AND THE PRODUCER'S CLIP, applied by the raster path, which
			// nothing had ever painted. project.md 8.738.
			//
			// paint_placements()'s own comment states the invariant this
			// is for: it is the path a GUI build and qtty-inspect take,
			// and it "has to agree with what the terminal tiers draw or
			// the two frontends disagree about a scrolled surface". The
			// two halves were tested apart -- the cell side asserts what
			// a clip does to a CellBuffer, and every placement painted
			// here carried has_clip false -- so the raster half of that
			// sentence was asserted by nothing, and the first whole-tree
			// coverage put the setClipRect lines at zero executions.
			//
			// A scrolled sticker is the case: half of it has left the
			// viewport, and the clip is the only thing that stops the
			// painter drawing the rest over whatever is there.
			QVector<CellImage> one;
			CellImage c;
			c.key = quint64(first.cacheKey());
			c.cell_rect = QRect(0, 0, 4, 2);
			c.pixmap = first;
			c.has_clip = true;
			c.clip = QRect(0, 0, 4, 1);        // the top row only
			one.append(c);

			QImage clipped_out = canvas;
			{ QPainter p(&clipped_out); paint_placements(p, one, cw, ch); }

			// THE CONTROL IS THE SAME PLACEMENT WITHOUT THE FLAG, in the
			// same condition, because "row 1 is black" is also true of a
			// painter that drew nothing at all -- which is exactly what a
			// clip set to the wrong rectangle would look like.
			one[0].has_clip = false;
			QImage whole_out = canvas;
			{ QPainter p(&whole_out); paint_placements(p, one, cw, ch); }

			printf("info: a placement clipped to its top row paints"
			       " (%d,%d) and (%d,%d); unclipped it paints (%d,%d)\n",
			       qRed(at(clipped_out, 1, 0)), qBlue(at(clipped_out, 1, 0)),
			       qRed(at(clipped_out, 1, 1)), qBlue(at(clipped_out, 1, 1)),
			       qRed(at(whole_out, 1, 1)), qBlue(at(whole_out, 1, 1)));
			CHECK(at(clipped_out, 1, 0) == qRgb(255, 0, 0)
			      && at(clipped_out, 1, 1) == qRgb(0, 0, 0)
			      && at(whole_out, 1, 1) == qRgb(255, 0, 0),
			      "the raster path honours a placement's clip, drawing the"
			      " row inside it and leaving the row outside alone, which"
			      " the same placement unclipped does paint");
		}
		{
			// Equal z, which is every placement in the tree today: the
			// ordering must then say nothing and leave the painter's own
			// order standing, so the LATER one wins. This pins what the
			// default of 0 means, and it is what makes a stable sort the
			// right one -- though it cannot PROVE stability, since a plain
			// sort is free to leave two equal elements alone and generally
			// does. The comment in paint_placements() carries that argument;
			// this carries the behaviour it has to keep.
			QImage out = canvas;
			QPainter p(&out);
			paint_placements(p, placed(0, 0), cw, ch);
			p.end();
			CHECK(at(out, 2, 0) == qRgb(0, 0, 255),
			      "equal z leaves the paint order standing, so the later wins");
		}
		{
			// And the same pair with the z values the other way round, which
			// is the arrangement vector order already produces. Paired with
			// the first case deliberately: a sort with its comparison
			// backwards passes one of these two and fails the other, and
			// neither one alone can tell a working sort from a reversed one.
			QImage out = canvas;
			QPainter p(&out);
			paint_placements(p, placed(1, 5), cw, ch);
			p.end();
			CHECK(at(out, 2, 0) == qRgb(0, 0, 255),
			      "and the later placement wins when z agrees with the order");
		}
	}

	{
		// The idle heartbeat, which nothing had exercised. Its comment says
		// it catches timer-driven updates, and that is a real class: the
		// compositor paints a widget by calling render() on it directly, so
		// a widget whose output changes without Qt ever posting an
		// UpdateRequest -- a clock, a meter reading a sensor, anything drawn
		// from state rather than from a repaint -- produces a different frame
		// with nothing to say so. Without the 100 ms tick nothing would ask
		// for that frame and the screen would sit still.
		struct Ticking : QWidget {
			using QWidget::QWidget;
			mutable int paints = 0;
			void paintEvent(QPaintEvent *) override {
				QPainter p(this);
				p.drawText(rect(), Qt::AlignLeft, QString::number(++paints));
			}
		};
		NullBackend backend(QSize(30, 8));
		QWidget win;
		win.setAttribute(Qt::WA_DontShowOnScreen);
		auto *tick = new Ticking(&win);
		tick->setGeometry(0, 0, cw * 8, ch);
		win.resize(GridMetrics::cells(30, 8));
		win.show();
		QCoreApplication::processEvents();

		InputRouter router(&win);
		Compositor comp(&win, &router);
		FrameScheduler sched(&backend, &comp, &win);
		sched.render_now();
		const int settled = backend.frame_count();

		// Nothing touches the widget from here: no event is posted, no
		// update() is called, and the loop only turns. Bounded by wall clock
		// as well as by the answer, so a scheduler that never fires ends the
		// test rather than the suite's watchdog.
		QElapsedTimer clock;
		clock.start();
		while (backend.frame_count() <= settled && clock.elapsed() < 1000)
			QCoreApplication::processEvents(QEventLoop::WaitForMoreEvents,
			                                20);
		CHECK(backend.frame_count() > settled,
		      "an idle tick redraws a widget that changed with no event to say so");
	}

	// And it backs off while it finds nothing (8.826): a program nobody
	// touches composes a frame a second, not ten. Any event a widget gets
	// brings it back.
	{
		struct Still : QWidget {
			int paints = 0;
			using QWidget::QWidget;
			void paintEvent(QPaintEvent *) override { ++paints; }
		};
		NullBackend backend(QSize(20, 4));
		QWidget win;
		win.setAttribute(Qt::WA_DontShowOnScreen);
		auto *still = new Still(&win);
		still->setGeometry(0, 0, cw * 4, ch);
		win.resize(GridMetrics::cells(20, 4));
		win.show();
		QCoreApplication::processEvents();
		InputRouter router(&win);
		Compositor comp(&win, &router);
		FrameScheduler sched(&backend, &comp, &win);
		sched.render_now();
		still->paints = 0;
		QElapsedTimer clock;
		const auto turn = [&](int ms, int until) {
			clock.start();
			while (clock.elapsed() < ms && still->paints < until)
				QCoreApplication::processEvents(QEventLoop::WaitForMoreEvents, 20);
			return int(clock.elapsed());
		};
		turn(1700, 1000);              // ticks at 100, 300, 700 and 1500 ms
		const int quiet = still->paints;
		QEvent nudge(QEvent::User);
		QCoreApplication::sendEvent(still, &nudge);
		const int waited = turn(2000, quiet + 1);
		printf("info: %d idle frame(s) in 1.7 s, the next %d ms after an event\n",
		       quiet, waited);
		CHECK(quiet >= 1 && quiet <= 6,
		      "an idle program is looked at less and less often, not ten times"
		      " a second");
		CHECK(still->paints == quiet + 1 && waited < 600,
		      "and soon again once a widget has had an event");
	}

	// ------------------------------------------------- section 7.8: GridSnap
	// The guard's other half. Its policy is a proof rather than a preference,
	// so the proof is asserted directly on rectangles before any widget is
	// involved -- a widget test can only sample, and the property is universal.
	{
		const int ch = GridMetrics::ch();     // cw is not used by the samples
		const QRect samples[] = {
			QRect(0, 0, 45, ch), QRect(46, 0, 45, ch), QRect(3, 7, 3, 3),
			QRect(10, 19, 88, 19), QRect(-4, 0, 27, 40), QRect(0, 0, 0, 0),
		};
		bool idempotent = true;
		for (const QRect &r : samples)
			idempotent = idempotent && GridSnap::snap(GridSnap::snap(r)) == GridSnap::snap(r);
		// Not decoration: idempotence is what makes the filter terminate. It
		// sets geometry only when the snapped rect differs, so a snap that
		// moved twice would set geometry from inside its own resize for ever.
		CHECK(idempotent, "snapping a snapped rectangle changes nothing");

		bool disjoint_stays = true;
		for (const QRect &a : samples)
			for (const QRect &b : samples)
				if (!a.intersects(b) && GridSnap::snap(a).intersects(GridSnap::snap(b)))
					disjoint_stays = false;
		CHECK(disjoint_stays, "snapping never overlaps two disjoint rectangles");

		// The control for the check above, and the reason the policy is
		// round-to-nearest: the rejected policy fails this exact pair. A 1px
		// gap survives rounding and does not survive floor-origin/ceil-size,
		// so a run where the check above passes vacuously is one where these
		// two rectangles were never disjoint to begin with.
		CHECK(!QRect(0, 0, 45, ch).intersects(QRect(46, 0, 45, ch)),
		      "the 1px-gap pair really is disjoint before snapping");
	}
	{
		// setup() installs it, which is the decision section 7.8 records as
		// taken. Asserted through its EFFECT and not only through
		// installed(): a plain box layout, nothing explicit anywhere, must
		// land its children on the grid because the library put the filter
		// there. A check on installed() alone would pass against a filter
		// that was installed and did nothing.
		QWidget h;
		h.setAttribute(Qt::WA_DontShowOnScreen);
		auto *l = new QHBoxLayout(&h);
		for (int i = 0; i < 4; ++i)
			l->addWidget(new QPushButton(QStringLiteral("b%1").arg(i)));
		h.resize(GridMetrics::cells(40, 12));
		h.show();
		QCoreApplication::processEvents();
		l->activate();
		QCoreApplication::processEvents();
		int off = 0;
		for (QObject *o : h.children())
			if (auto *w = qobject_cast<QWidget *>(o))
				if (!GridMetrics::is_aligned(w->geometry())) ++off;
		CHECK(GridSnap::installed() && off == 0,
		      "setup() installs GridSnap, so a plain layout lands on the grid");
	}
	{
		// Inert unless installed (section 10.1's rule, which this has to obey
		// as much as the paint filter does). setup() installs it now, so this
		// half has to take it away first -- and putting it back is not
		// optional, because every case after this one runs under the library
		// as an application gets it.
		GridSnap::remove();
		QWidget h;
		h.setAttribute(Qt::WA_DontShowOnScreen);
		auto *l = new QHBoxLayout(&h);
		for (int i = 0; i < 4; ++i)
			l->addWidget(new QPushButton(QStringLiteral("b%1").arg(i)));
		h.resize(GridMetrics::cells(40, 12));
		h.show();
		QCoreApplication::processEvents();
		l->activate();
		QCoreApplication::processEvents();
		int off = 0;
		for (QObject *o : h.children())
			if (auto *w = qobject_cast<QWidget *>(o))
				if (!GridMetrics::is_aligned(w->geometry())) ++off;
		CHECK(!GridSnap::installed() && off > 0,
		      "without GridSnap a box layout leaves its children off the grid");
	}
	{
		GridSnap::install(*qApp);
		QWidget h;
		h.setAttribute(Qt::WA_DontShowOnScreen);
		auto *l = new QHBoxLayout(&h);
		for (int i = 0; i < 4; ++i)
			l->addWidget(new QPushButton(QStringLiteral("b%1").arg(i)));
		h.resize(GridMetrics::cells(40, 12));
		h.show();
		QCoreApplication::processEvents();
		l->activate();
		QCoreApplication::processEvents();
		int off = 0, overlaps = 0;
		QVector<QRect> rs;
		for (QObject *o : h.children())
			if (auto *w = qobject_cast<QWidget *>(o)) {
				rs.append(w->geometry());
				if (!GridMetrics::is_aligned(w->geometry())) ++off;
			}
		for (int i = 0; i < rs.size(); ++i)
			for (int j = i + 1; j < rs.size(); ++j)
				if (rs[i].intersects(rs[j])) ++overlaps;
		CHECK(off == 0, "with GridSnap the same layout lands on the grid");
		CHECK(overlaps == 0, "and no two children overlap");

		// The boundary, asserted rather than left to be discovered: Qt clamps
		// setGeometry to a widget's size constraints, so a fixed size that is
		// not a cell multiple cannot be snapped and the guard goes on
		// reporting it. That is the right division of labour -- it is the
		// application's number -- but only if it is written down. The pair
		// discriminates: 23 resists, 20 does not, so the check is about the
		// constraint and not about fixed widths in general.
		auto *stubborn = new QPushButton(QStringLiteral("x"), &h);
		stubborn->setFixedWidth(23);
		stubborn->setGeometry(0, 0, 23, ch);
		auto *willing = new QPushButton(QStringLiteral("y"), &h);
		willing->setFixedWidth(2 * cw);
		willing->setGeometry(0, 2 * ch, 2 * cw, ch);
		QCoreApplication::processEvents();
		CHECK(stubborn->width() == 23,
		      "a fixed size off the grid resists snapping (the application's to fix)");
		CHECK(GridMetrics::is_aligned(willing->geometry()),
		      "a fixed size on the grid does not");

		GridSnap::remove();
		CHECK(!GridSnap::installed(), "remove() uninstalls it");
		GridSnap::install(*qApp);      // as setup() left it, for what follows
	}
	GridGuard::reset();      // the fixed-width button above is a reported one

	// Layout margins: nothing above and below, one column either side. That
	// is the rule the spacings already state -- PM_LayoutVerticalSpacing is 0
	// and PM_LayoutHorizontalSpacing is cw -- and the margins used to say the
	// opposite, spending a whole row above the first widget and another below
	// the last.
	//
	// It cost more than the eight per cent of a 24-row screen: at 80x1 a
	// window with a plain QVBoxLayout rendered entirely blank, its first
	// widget one row below the only row there was. The pair is what says the
	// rule rather than "no margins": vertical zero AND horizontal one.
	{
		QWidget win;
		win.setAttribute(Qt::WA_DontShowOnScreen);
		auto *v = new QVBoxLayout(&win);            // Qt's defaults, untouched
		auto *bar = new QMenuBar(&win);
		bar->addMenu(QStringLiteral("File"));
		v->addWidget(bar);
		win.resize(GridMetrics::cells(80, 1));
		win.show();
		QCoreApplication::processEvents();
		InputRouter r(&win);
		Compositor comp(&win, &r);
		CellBuffer b(80, 1);
		comp.compose(b);
		const QString row = b.to_text().section(QLatin1Char('\n'), 0, 0);
		CHECK(row.contains(QStringLiteral("File")),
		      "a one-row terminal shows its first widget, not a margin");
		CHECK(v->contentsMargins().top() == 0 && v->contentsMargins().bottom() == 0
		      && v->contentsMargins().left() == GridMetrics::cw(),
		      "and the margins are nothing vertically, one column either side");
		GridGuard::reset();      // an 80x1 window cannot hold a menu bar on the grid
	}

	// A terminal with no cells. The sweep that found this rendered the whole
	// tier at sizes nothing had rendered at -- one cell, one row, one column,
	// three by three, two hundred by two -- and every one of them composed
	// without complaint. Zero was the one that did not: the buffer is empty,
	// rasterize() answers a null QImage, and the software composite path opens
	// a QPainter on it, which fails and then warns on every call into the
	// stderr that is the terminal.
	//
	// Paired with a size that DOES produce a frame, because "no frame" is also
	// what a scheduler that never presents anything produces.
	{
		QWidget win;
		win.setAttribute(Qt::WA_DontShowOnScreen);
		auto *label = new QLabel(QStringLiteral("hello"), &win);
		label->setGeometry(0, 0, GridMetrics::cw() * 10, GridMetrics::ch());
		win.resize(GridMetrics::cells(20, 4));
		win.show();
		QCoreApplication::processEvents();
		InputRouter router(&win);
		Compositor comp(&win, &router);

		NullBackend empty(QSize(0, 0));
		FrameScheduler none(&empty, &comp, &win);
		none.render_now();
		CHECK(empty.frame_count() == 0, "a terminal with no cells is given no frame");

		NullBackend sized(QSize(20, 4));
		FrameScheduler some(&sized, &comp, &win);
		some.render_now();
		CHECK(sized.frame_count() == 1, "and one with cells still is");
	}

	// The cell size the snapshot fixtures were recorded at, named rather than
	// assumed. Both fixtures record CELLS, and every position in them comes
	// from cw and ch, which setup() derives from the locally installed DejaVu
	// Sans Mono -- so a machine whose font differs invalidates them.
	//
	// How fragile that is, measured here rather than feared: of 102
	// fixed-pitch families installed, all 102 give integral metrics at pixel
	// size 16 once full hinting is asked for -- so integrality is no longer
	// the exposure -- but they give **eleven distinct cell sizes**, and only
	// seven families give the 10x19 these fixtures assume. 8x16 is the
	// commonest at 35.
	//
	// This check is what turns that from two unexplained snapshot diffs into
	// one sentence. It cannot be satisfied by a bundled font that nobody has
	// chosen (project.md 7.9 and 11) -- it is the guard for the machine that
	// has not got the same one.
	{
		CHECK(GridMetrics::cw() == 10 && GridMetrics::ch() == 19,
		      "the cell is 10x19, which is what the snapshot fixtures assume");
	}



	// A window whose layout minimum exceeds the terminal, which is the case
	// design.md section 7 measured and left unanswered. A layout refuses to
	// shrink below its minimum, so the window keeps its size and the frame
	// simply stops: measured on a nine-cell dialog in a six-row terminal,
	// which showed six fields and neither the last two nor the button that
	// closes it. Nothing scrolled, nothing said so, and Tab could move focus
	// to a widget nobody could see.
	//
	// The root scrolls to follow the focus now. Following the focus rather
	// than binding a key is what makes it free: arrow keys belong to the
	// focused widget and a chord would have to be learned, but Tab already
	// walks the form.
	{
		QWidget win;
		win.setAttribute(Qt::WA_DontShowOnScreen);
		auto *v = new QVBoxLayout(&win);
		for (int i = 0; i < 8; ++i) {
			auto *row = new QHBoxLayout;
			row->addWidget(new QLabel(QStringLiteral("Field %1").arg(i)));
			row->addWidget(new QLineEdit(QStringLiteral("value %1").arg(i)));
			v->addLayout(row);
		}
		auto *close = new QPushButton(QStringLiteral("&Close"));
		v->addWidget(close);
		win.show();
		win.resize(GridMetrics::cells(30, 6));
		QCoreApplication::processEvents();
		InputRouter r(&win);
		Compositor c(&win, &r);

		CellBuffer top(30, 6);
		c.compose(top);
		const QString at_top = top.to_text();
		close->setFocus();
		QCoreApplication::processEvents();
		CellBuffer bottom(30, 6);
		c.compose(bottom);
		const QString at_bottom = bottom.to_text();
		// The pair, because either half alone is satisfied by a bug. "The
		// button is visible" would pass against a frame that showed
		// everything; "the first field is gone" would pass against a frame
		// that showed nothing at all.
		CHECK(!at_top.contains(QStringLiteral("Close"))
		      && at_bottom.contains(QStringLiteral("Close"))
		      && at_top.contains(QStringLiteral("Field 0"))
		      && !at_bottom.contains(QStringLiteral("Field 0")),
		      "a window taller than the terminal scrolls to its focus");

		// AND BACK. Branch coverage said `if (left < state.scroll.x())` and
		// `if (top < state.scroll.y())` had never been true: the layer had
		// scrolled DOWN to reach a focus and never back UP. Both arms are
		// one `if`/`else if` apart and only one of them had ever run.
		//
		// It is the ordinary way a user meets it -- Tab to the end of a
		// form, Shift+Tab back to the first field -- and the failure is
		// silent: focus really is on the field, the application really did
		// move it, and the field is off the top of the screen with no
		// indication that anything is wrong.
		auto *first = win.findChild<QLineEdit *>();
		first->setFocus();
		QCoreApplication::processEvents();
		CellBuffer again(30, 6);
		c.compose(again);
		const QString back_at_top = again.to_text();
		CHECK(back_at_top.contains(QStringLiteral("Field 0"))
		      && !back_at_top.contains(QStringLiteral("Close")),
		      "and back up again when the focus returns to the top, which "
		      "is Shift+Tab out of the last field");
		GridGuard::reset();
	}

	// And the control: a window that FITS must not move, however the focus
	// travels. Without this the check above is satisfied by a compositor that
	// scrolls whenever it feels like it, and every ordinary dialog would
	// wander under the Tab key.
	{
		QWidget win;
		win.setAttribute(Qt::WA_DontShowOnScreen);
		auto *v = new QVBoxLayout(&win);
		auto *first = new QLineEdit(QStringLiteral("one"));
		auto *last = new QPushButton(QStringLiteral("&Go"));
		v->addWidget(first);
		v->addWidget(last);
		win.show();
		win.resize(GridMetrics::cells(20, 8));
		QCoreApplication::processEvents();
		InputRouter r(&win);
		Compositor c(&win, &r);
		first->setFocus();
		QCoreApplication::processEvents();
		CellBuffer a(20, 8);
		c.compose(a);
		last->setFocus();
		QCoreApplication::processEvents();
		CellBuffer b(20, 8);
		c.compose(b);
		CHECK(a.to_text() == b.to_text(),
		      "and a window that fits does not scroll at all");

		// AND THE SAME ON THE OTHER AXIS, with the whole widget brought
		// in rather than a cell of it. follow_rect() follows a text
		// widget's CARET rather than its rectangle, and it decided which
		// widgets have one by asking whether ImCursorRectangle is VALID
		// -- which every QWidget answers, with a one-pixel rect at its
		// own middle:
		//
		//     QLineEdit    WA_InputMethodEnabled 1, rect valid 1
		//     QLabel       WA_InputMethodEnabled 0, rect valid 1
		//     QPushButton  WA_InputMethodEnabled 0, rect valid 1
		//     QListWidget  WA_InputMethodEnabled 0, rect valid 1
		//
		// So every focus scrolled a single cell into view instead of the
		// control. Measured 2026-10-22 on a window 41 cells wide in a
		// 20-cell view, two buttons at the ends of one row: tabbing to
		// the right one scrolled to 16 and drew `<Right`, six of its
		// eleven cells off the screen. A focused control only partly
		// visible is what this function exists to prevent, and it
		// fitted.
		//
		// ASSERTED AS THE WHOLE LABEL, both ways, because the fault left
		// the first half or the second half on screen depending on which
		// direction the view had come from -- a check for "some of it"
		// passes against both. The horizontal axis had no check of its
		// own at all: the vertical one is asserted above, and the only
		// horizontal cases were a caret and a menu.
		{
			// ALONE ON THE SCREEN, because earlier checks in this file
			// leave top-level windows up: with a second one visible the
			// compositor draws a window tab strip on row 0 and the
			// fixture read a strip of window names three times instead of
			// its own buttons. The same leftover hazard the modal ring's
			// check in suite_router records, met on the other axis.
			QVector<QWidget *> hidden;
			for (QWidget *other : QApplication::topLevelWidgets())
				if (other->isVisible()) {
					other->hide();
					hidden.append(other);
				}
			QCoreApplication::processEvents();
			QWidget wide;
			wide.setAttribute(Qt::WA_DontShowOnScreen);
			auto *far_left = new QPushButton(QStringLiteral("LeftEnd"),
			                                 &wide);
			auto *far_right = new QPushButton(QStringLiteral("RightEnd"),
			                                  &wide);
			far_left->setGeometry(0, 0, 10 * cw, ch);
			far_right->setGeometry(30 * cw, 0, 11 * cw, ch);
			wide.resize(41 * cw, 3 * ch);
			wide.show();
			QCoreApplication::processEvents();
			InputRouter wr(&wide);
			Compositor wc(&wide, &wr);
			const auto row_of = [&](QWidget *focus) {
				focus->setFocus();
				set_focus_widget(wide.focusWidget());
				QCoreApplication::processEvents();
				CellBuffer b(20, 3);
				wc.compose(b);
				QString row;
				for (int x = 0; x < b.cols(); ++x) row += b.at(x, 0).ch;
				return row;
			};
			const QString at_left = row_of(far_left);
			const QString at_right = row_of(far_right);
			const QString back = row_of(far_left);
			printf("info: a 41-cell window in 20 cells: |%s| |%s| |%s|\n",
			       qPrintable(at_left.trimmed()),
			       qPrintable(at_right.trimmed()),
			       qPrintable(back.trimmed()));
			CHECK(at_left.contains(QStringLiteral("<LeftEnd>"))
			      && at_right.contains(QStringLiteral("<RightEnd>")),
			      "a window wider than the terminal scrolls to its focus"
			      " and brings the WHOLE control in, not the one cell a"
			      " plain QWidget calls its cursor");
			CHECK(back.contains(QStringLiteral("<LeftEnd>")),
			      "and scrolls back when the focus returns, which is the"
			      " horizontal arm of the pair the vertical one asserts");
			for (QWidget *other : hidden) other->show();
			QCoreApplication::processEvents();
			GridGuard::reset();
		}

		// WHICH INPUT-METHOD QUERIES ARE A CAPABILITY TEST AND WHICH ARE
		// NOT, pinned because three places in this library depend on the
		// difference and 8.497 was one of them getting it wrong.
		//
		// Measured 2026-10-22 across five widget kinds:
		//
		//     query                 line edit, text edit   label, button, list
		//     ImCursorRectangle     valid                  VALID
		//     ImCursorPosition      valid                  invalid
		//     ImSurroundingText     valid                  invalid
		//
		// So `isValid()` on the RECTANGLE says nothing about whether a
		// widget edits text -- QWidget answers it with a one-pixel rect
		// at its own middle -- while on the other two it is a real
		// capability test. follow_rect() and the cursor placement ask
		// WA_InputMethodEnabled for exactly that reason; the router's
		// click correction relies on the position and the surrounding
		// text being absent on a button, which is what lets it leave a
		// press on a spin box's arrow alone.
		//
		// A Qt that started answering the other two from QWidget would
		// make that correction fire on every widget, silently. This is
		// the check that would say so.
		//
		// NOT DEFENDED BY A SABOTAGE, and it cannot be: what it asserts
		// is Qt's behaviour rather than this library's, so no edit here
		// can redden it. It is a guard on an assumption three of this
		// tree's own guards rest on, which is the one kind of check
		// worth keeping without one -- the same ground the
		// setFrame(false) check beside the line edit stands on.
		{
			QLineEdit a_field(QStringLiteral("abc"));
			QLabel a_label(QStringLiteral("label text"));
			QPushButton a_button(QStringLiteral("press"));
			QListWidget a_list;
			a_list.addItem(QStringLiteral("row"));
			QTextEdit a_doc;
			a_doc.setPlainText(QStringLiteral("one two"));
			int edits = 0, others = 0, rect_everywhere = 0, asked = 0;
			for (QWidget *w : { static_cast<QWidget *>(&a_field),
			                    static_cast<QWidget *>(&a_doc),
			                    static_cast<QWidget *>(&a_label),
			                    static_cast<QWidget *>(&a_button),
			                    static_cast<QWidget *>(&a_list) }) {
				++asked;
				const bool ime =
				    w->testAttribute(Qt::WA_InputMethodEnabled);
				const bool pos = w->inputMethodQuery(Qt::ImCursorPosition)
				                     .isValid();
				const bool around =
				    w->inputMethodQuery(Qt::ImSurroundingText).isValid();
				if (w->inputMethodQuery(Qt::ImCursorRectangle)
				        .toRect().isValid())
					++rect_everywhere;
				if (ime && pos && around) ++edits;
				if (!ime && !pos && !around) ++others;
			}
			printf("info: %d of %d widget(s) answer a valid cursor"
			       " RECTANGLE; %d edit text and answer all three, %d"
			       " answer none but the rectangle\n", rect_everywhere,
			       asked, edits, others);
			CHECK(asked == 5 && rect_everywhere == 5,
			      "every widget answers a valid cursor rectangle, so that"
			      " query's validity is no test of whether one edits text");
			CHECK(edits == 2 && others == 3,
			      "while the cursor POSITION and the surrounding text are"
			      " answered only by the two that do, which is what makes"
			      " those two a capability test and the rectangle not");
		}
		GridGuard::reset();
	}



	// design.md section 7's Tier-2 hint, and the half of the small-terminal
	// policy that needs the application: only it can say what a screen can
	// afford to lose. Carried as a property so it is a no-op in a GUI build.
	//
	// Four things are asserted because each fails on its own. A pass that
	// drops nothing, a pass that drops everything, a pass that never puts
	// anything back, and a pass that hides the widget holding focus are four
	// different bugs and only the first is caught by "the screen fits".
	{
		QWidget win;
		win.setAttribute(Qt::WA_DontShowOnScreen);
		auto *v = new QVBoxLayout(&win);
		auto *keep = new QLabel(QStringLiteral("Required"));
		v->addWidget(keep);
		QVector<QLabel *> optional;
		for (int i = 0; i < 6; ++i) {
			auto *l = new QLabel(QStringLiteral("Extra %1").arg(i));
			set_priority(l, Priority::Optional);
			optional.append(l);
			v->addWidget(l);
		}
		win.show();
		keep->setFocus();
		QCoreApplication::processEvents();

		InputRouter r(&win);
		Compositor c(&win, &r);

		win.resize(GridMetrics::cells(20, 12));
		QCoreApplication::processEvents();
		CellBuffer big(20, 12);
		c.compose(big);
		const bool none_dropped = keep->isVisible() && optional.first()->isVisible();

		win.resize(GridMetrics::cells(20, 3));
		QCoreApplication::processEvents();
		CellBuffer small(20, 3);
		c.compose(small);
		int hidden = 0;
		for (QLabel *l : std::as_const(optional))
			if (!l->isVisible()) ++hidden;
		const bool kept_required = keep->isVisible();
		// Another frame of the same: showing them to ask again is an update,
		// and so another frame, without end.
		struct Shows : QObject {
			int count = 0;
			bool eventFilter(QObject *, QEvent *e) override {
				count += e->type() == QEvent::Show || e->type() == QEvent::ShowToParent;
				return false;
			}
		} shows;
		for (QLabel *l : std::as_const(optional)) l->installEventFilter(&shows);
		c.compose(small);
		const int shown_again = shows.count;
		// One that is needed no longer makes room for one that was hidden.
		keep->hide();
		QCoreApplication::processEvents();
		c.compose(small);
		int hidden_after = 0;
		for (QLabel *l : std::as_const(optional)) hidden_after += !l->isVisible();
		keep->show();
		QCoreApplication::processEvents();

		win.resize(GridMetrics::cells(20, 12));
		QCoreApplication::processEvents();
		CellBuffer back(20, 12);
		c.compose(back);
		int restored = 0;
		for (QLabel *l : std::as_const(optional))
			if (l->isVisible()) ++restored;

		CHECK(none_dropped, "a terminal with room drops no optional widget");
		CHECK(hidden > 0, "and one without room drops them");
		CHECK(shown_again == 0,
		      "and leaves them so at the next frame, which is not another change");
		CHECK(hidden_after < hidden,
		      "until something else on the screen needs less room");
		CHECK(kept_required, "but never a required one");
		CHECK(restored == optional.size(), "and a terminal that grows back shows them again");
		GridGuard::reset();
	}

	// The DOCUMENTED contract is the PROPERTY, not the setter, and every
	// check above goes through the setter. grid.h says the whole point of a
	// dynamic property is that an application "does not have to link qtty or
	// branch on target to set it" and that it "can equally be set from a .ui
	// file" -- so the path applications actually use is setProperty(), and
	// nothing exercised it. Rename the constant in set_priority() and
	// priority_of() together and the suite stays green while every
	// application that followed the documentation breaks.
	//
	// The value is asserted as a literal too, because a .ui file carries a
	// number and not an enumerator: reordering Priority would move it under
	// a suite that never looks.
	// AND THE SETTER'S OTHER ARM, which nothing had called. Every
	// set_priority() in this file passes Optional, so the Required arm --
	// which CLEARS the property rather than writing Required into it -- had
	// never run. Its contract is in grid.h and it is about the property
	// above being the documented path: a widget explicitly told it is
	// required must be the same object as one that was never told anything,
	// or an application that sets the hint back is left with a stale 1 and
	// reads as Optional to everything that looks at the property directly.
	{
		QWidget w;
		set_priority(&w, Priority::Optional);
		// The control, without which a set_priority() that did nothing at
		// all would satisfy the assertion below.
		CHECK(w.property("qtty.priority").isValid(),
		      "a widget given a priority hint carries the property, which is"
		      " what makes the clearing below mean something");
		set_priority(&w, Priority::Required);
		QWidget untouched;
		CHECK(!w.property("qtty.priority").isValid()
		      && priority_of(&w) == Priority::Required
		      && w.property("qtty.priority")
		             == untouched.property("qtty.priority"),
		      "setting a widget back to Required clears the property rather"
		      " than writing Required into it, leaving it indistinguishable"
		      " from a widget that was never given a hint");
	}

	{
		CHECK(int(Priority::Optional) == 1,
		      "the priority a .ui file writes as 1 is the optional one");

		QWidget probe;
		probe.setProperty("qtty.priority", 1);
		QWidget typo;
		typo.setProperty("qtty.priority", 99);
		CHECK(priority_of(&probe) == Priority::Optional
		          && priority_of(&typo) == Priority::Required,
		      "the property is read under its documented name, and a bad"
		      " value stays required");

		// End to end, with the property-marked widget the ONLY optional one
		// and the terminal far too small -- the lesson of the focused-widget
		// fixture below: a pass that stops as soon as the screen fits lets a
		// widget survive because it was never reached.
		QWidget win;
		win.setAttribute(Qt::WA_DontShowOnScreen);
		auto *v = new QVBoxLayout(&win);
		auto *keep = new QLabel(QStringLiteral("Required"));
		v->addWidget(keep);
		auto *by_property = new QLabel(QStringLiteral("Optional"));
		by_property->setProperty("qtty.priority", 1);
		v->addWidget(by_property);
		win.show();
		keep->setFocus();
		QCoreApplication::processEvents();

		InputRouter r(&win);
		Compositor c(&win, &r);
		win.resize(GridMetrics::cells(20, 1));
		QCoreApplication::processEvents();
		CellBuffer tiny(20, 1);
		c.compose(tiny);
		CHECK(!by_property->isVisible() && keep->isVisible(),
		      "and a widget marked optional by property alone is dropped");
		GridGuard::reset();
	}

	// The focused widget is never dropped, whatever its priority: hiding the
	// widget that owns input moves focus somewhere the application did not
	// choose, and a terminal has no pointer to put it back with.
	//
	// Its own fixture, because the first version of this check was VACUOUS and
	// the sabotage said so. It marked a focused line edit optional among six
	// other optional labels, and the pass stops as soon as the screen fits --
	// so the edit survived because it was never reached, not because it held
	// the focus, and removing the focus rule changed nothing. Here the focused
	// widget is the ONLY optional one and the terminal is far too small, so
	// nothing but the rule can save it.
	{
		QWidget win;
		win.setAttribute(Qt::WA_DontShowOnScreen);
		auto *v = new QVBoxLayout(&win);
		auto *edit = new QLineEdit(QStringLiteral("field"));
		set_priority(edit, Priority::Optional);
		v->addWidget(edit);
		for (int i = 0; i < 4; ++i)
			v->addWidget(new QLabel(QStringLiteral("Required %1").arg(i)));
		win.show();
		edit->setFocus();
		win.resize(GridMetrics::cells(20, 2));
		QCoreApplication::processEvents();
		InputRouter r(&win);
		Compositor c(&win, &r);
		CellBuffer b(20, 2);
		c.compose(b);
		CHECK(edit->isVisible(),
		      "nor the one holding the focus, whatever its priority");
		GridGuard::reset();
	}



	// A group box's contents rectangle, which Fusion answers in pixels: 25 for
	// the contents top, and 25 is 1.3 cells. GridSnap rounds to NEAREST, so a
	// squeezed box rounded its first child DOWN onto the frame's own top row
	// and drew through it:
	//
	//     +[ ]-Option 0--------+   the frame's own top border
	//     |                    |
	//     +[ ]-Option 2--------+   and its bottom one
	//
	// This is the overlap section 7.8 named as the risk to measure before
	// writing any snapping, arriving in the wild. The answer is not to change
	// the rounding but to hand it rectangles it cannot round wrong: a titled
	// box spends one row on the title and one on the frame's top border, and
	// starts its contents on the row after.
	//
	// Asserted where the two collide rather than on a whole frame: the row
	// that carries the frame's top corner must carry nothing else. A check on
	// "the box renders" passes against the broken version, which is exactly
	// how this survived until a five-row terminal.
	{
		QWidget win;
		win.setAttribute(Qt::WA_DontShowOnScreen);
		auto *v = new QVBoxLayout(&win);
		auto *gb = new QGroupBox(QStringLiteral("Advanced"));
		auto *gv = new QVBoxLayout(gb);
		for (int i = 0; i < 3; ++i)
			gv->addWidget(new QCheckBox(QStringLiteral("Option %1").arg(i)));
		v->addWidget(gb);
		win.resize(GridMetrics::cells(24, 5));
		win.show();
		QCoreApplication::processEvents();
		CellBuffer b(24, 5);
		render_once(win, b);
		QString top, bottom;
		for (const QString &line : b.to_text().split(QLatin1Char('\n'))) {
			if (line.contains(QStringLiteral("┌"))) top = line;
			if (line.contains(QStringLiteral("└"))) bottom = line;
		}
		CHECK(!top.isEmpty() && !top.contains(QLatin1Char('['))
		      && !bottom.contains(QLatin1Char('[')),
		      "a group box's frame carries no widget on its border rows");
		GridGuard::reset();
	}



	// A popup's frame, and the row its contents lost to it. PM_MenuPanelWidth
	// is one number and a cell is not square: `cw` is a whole column and
	// 10/19 of a row, so a combo box's popup came out 3.05 cells tall --
	// measured at 220x58 px with its list view at y=10 -- and the second item
	// drew ON the frame's bottom border. The same fault as the group box, in
	// another widget, found by opening a popup over a scrolled root.
	//
	// PM_MenuVMargin makes the vertical frame up to a whole row. Asserted as
	// the two things that were wrong: the popup is a whole number of rows, and
	// nothing but frame is on its border rows.
	for (const bool editable : {false, true}) {
		QWidget win;
		win.setAttribute(Qt::WA_DontShowOnScreen);
		auto *v = new QVBoxLayout(&win);
		auto *combo = new QComboBox;
		combo->setEditable(editable);               // a list below, and cramped
		combo->addItems({QStringLiteral("alpha"), QStringLiteral("beta")});
		v->addWidget(combo);
		win.show();
		win.resize(GridMetrics::cells(24, 6));
		QCoreApplication::processEvents();
		InputRouter r(&win);
		Compositor c(&win, &r);
		combo->showPopup();
		QCoreApplication::processEvents();
		CellBuffer b(24, 6);
		c.compose(b);
		const auto pops = r.popups();
		const int h = pops.isEmpty() ? 0 : pops.first()->height();
		QString top, bottom;
		for (const QString &line : b.to_text().split(QLatin1Char('\n'))) {
			if (line.contains(QStringLiteral("┌"))) top = line;
			if (line.contains(QStringLiteral("└"))) bottom = line;
		}
		printf("info: popup height %d px, ch %d, remainder %d\n",
		       h, GridMetrics::ch(), h % GridMetrics::ch());
		CHECK(h > 0 && h % GridMetrics::ch() == 0,
		      "a popup is a whole number of rows tall");
		CHECK(!top.isEmpty() && !bottom.isEmpty()
		      && !bottom.contains(QStringLiteral("beta")),
		      "and its bottom border carries no item");
		combo->hidePopup();
		QCoreApplication::processEvents();
		GridGuard::reset();
	}


	// Compositor::compose() walks EVERY visible top-level (section 5.4 step
	// 3), and the cases above leave theirs alive and visible -- so a frame
	// composed below carries widgets this fixture never built, and an
	// assertion about what is on the screen answers partly for somebody
	// else's window. Reaping the deferred deletes is not enough, because
	// nothing here is deleted; the other top-levels are HIDDEN for the length
	// of a case and shown again when it ends.
	struct OnlyTopLevel {
		QVector<QPointer<QWidget>> hid;
		explicit OnlyTopLevel(QWidget *keep) {
			const auto tops = QApplication::topLevelWidgets();
			for (QWidget *w : tops) {
				if (w == keep || !w->isVisible()) continue;
				w->hide();
				hid.append(w);
			}
		}
		~OnlyTopLevel() {
			for (const QPointer<QWidget> &w : std::as_const(hid))
				if (w) w->show();
		}
	};

	// Dropping the optional widgets lowers the layout minimum, and that is the
	// only thing in section 7's policy that can make a screen FIT -- scrolling
	// never does, it only makes the rest reachable. But the resize that
	// provoked the drop was REFUSED before anything was hidden, and nothing
	// re-issued it: InputRouter::on_resize() resizes and returns, and the drop
	// happens a frame later inside compose().
	//
	// Measured 2026-09-02 at a 20x3 terminal: the window stayed 200x133 px
	// against a minimum that the drop had brought down to 57, two of six
	// optional widgets were still up, and exactly one of the three rows
	// carried anything.
	//
	// Paired with the content, because "the window is small enough" is
	// satisfied by a window shrunk to nothing and by a frame with nothing in
	// it. The required label has to still be on the screen afterwards.
	{
		QWidget win;
		win.setAttribute(Qt::WA_DontShowOnScreen);
		OnlyTopLevel only(&win);
		auto *v = new QVBoxLayout(&win);
		auto *keep = new QLabel(QStringLiteral("Required"));
		v->addWidget(keep);
		for (int i = 0; i < 6; ++i) {
			auto *l = new QLabel(QStringLiteral("Extra %1").arg(i));
			set_priority(l, Priority::Optional);
			v->addWidget(l);
		}
		win.show();
		keep->setFocus();
		win.resize(GridMetrics::cells(20, 12));
		QCoreApplication::processEvents();
		InputRouter r(&win);
		Compositor c(&win, &r);
		CellBuffer roomy(20, 12);
		c.compose(roomy);

		win.resize(GridMetrics::cells(20, 3));
		QCoreApplication::processEvents();
		CellBuffer three(20, 3);
		c.compose(three);
		printf("info: at a 20x3 terminal the window comes down to %d px"
		       " of a terminal's %d\n", win.height(), 3 * ch);
		CHECK(win.height() <= 3 * ch
		      && three.to_text().contains(QStringLiteral("Required")),
		      "dropping the optional widgets brings the window down to the terminal");

		// One row is the case a fits() test cannot serve: nothing makes a
		// 19-pixel screen hold a 19-pixel label inside nine-pixel margins, so
		// asking whether the window fits before re-issuing the resize declines
		// to ask at all and leaves 133 pixels of window on 19 pixels of
		// terminal -- which showed as an entirely blank frame.
		win.resize(GridMetrics::cells(20, 1));
		QCoreApplication::processEvents();
		CellBuffer one(20, 1);
		c.compose(one);
		printf("info: at a 20x1 terminal it comes down to %d px, and the"
		       " layout refuses below %d\n", win.height(),
		       win.minimumSizeHint().height());
		CHECK(one.to_text().contains(QStringLiteral("Required")),
		      "and a one-row terminal is not left blank");
		GridGuard::reset();
	}

	// The drop pass asked findChildren() for the widgets to consider, which is
	// recursive over the QObject TREE rather than over this window -- so a
	// dialog parented to the root arrived in the list along with everything
	// inside it. Hiding content in another top-level cannot make this one fit,
	// because fits() measures the ROOT's minimumSizeHint(): measured
	// 2026-09-02, a widget inside a child dialog went dark while the root's
	// minimum stayed at 95 px against a 57 px terminal.
	//
	// Paired, because "nothing was dropped anywhere" satisfies the half that
	// matters. The root's own optional widget has to be gone in the same pass
	// that leaves the dialog's alone.
	{
		QWidget win;
		win.setAttribute(Qt::WA_DontShowOnScreen);
		OnlyTopLevel only(&win);
		auto *v = new QVBoxLayout(&win);
		auto *keep = new QLabel(QStringLiteral("Required"));
		v->addWidget(keep);
		auto *root_extra = new QLabel(QStringLiteral("Root extra"));
		set_priority(root_extra, Priority::Optional);
		v->addWidget(root_extra);
		for (int i = 0; i < 4; ++i)
			v->addWidget(new QLabel(QStringLiteral("Pad %1").arg(i)));
		win.show();
		keep->setFocus();
		win.resize(GridMetrics::cells(20, 12));
		QCoreApplication::processEvents();

		QDialog dlg(&win);
		dlg.setAttribute(Qt::WA_DontShowOnScreen);
		auto *dv = new QVBoxLayout(&dlg);
		auto *dialog_extra = new QLabel(QStringLiteral("Dialog extra"));
		set_priority(dialog_extra, Priority::Optional);
		dv->addWidget(dialog_extra);
		dlg.show();
		QCoreApplication::processEvents();

		InputRouter r(&win);
		Compositor c(&win, &r);
		win.resize(GridMetrics::cells(20, 3));
		QCoreApplication::processEvents();
		c.apply_priority(20, 3);
		CHECK(dialog_extra->isVisible() && !root_extra->isVisible(),
		      "the drop pass never reaches into another top-level");
		dlg.hide();
		QCoreApplication::processEvents();
		GridGuard::reset();
	}

	{
		// What a layer hid must not outlive the layer. compose() drops a
		// modal's optional widgets on a terminal too small for them and puts
		// them back when the modal goes away -- and nothing exercised the
		// second half. Coverage is what said so: both restores, the modal's
		// and the popup's, had no caller in a whole run.
		QWidget win;
		win.setAttribute(Qt::WA_DontShowOnScreen);
		auto *v = new QVBoxLayout(&win);
		v->addWidget(new QLabel(QStringLiteral("Root")));
		win.resize(GridMetrics::cells(20, 6));
		win.show();
		QCoreApplication::processEvents();

		QDialog dlg(&win);
		dlg.setAttribute(Qt::WA_DontShowOnScreen);
		dlg.setModal(true);
		auto *dv = new QVBoxLayout(&dlg);
		auto *keep = new QLabel(QStringLiteral("Required"));
		dv->addWidget(keep);
		auto *extra = new QLabel(QStringLiteral("Dialog extra"));
		set_priority(extra, Priority::Optional);
		dv->addWidget(extra);
		for (int i = 0; i < 6; ++i)
			dv->addWidget(new QLabel(QStringLiteral("Pad %1").arg(i)));
		dlg.resize(GridMetrics::cells(18, 10));
		dlg.show();
		keep->setFocus();
		QCoreApplication::processEvents();

		InputRouter r(&win);
		Compositor c(&win, &r);
		CellBuffer b(20, 4);
		c.compose(b);
		const bool dropped = !extra->isVisible();
		dlg.hide();
		QCoreApplication::processEvents();
		c.compose(b);                                // the restore happens here
		// isHidden(), not isVisible(): the widget's parent is a closed dialog,
		// so isVisible() is false for a reason that has nothing to do with the
		// restore. The first version of this check asked the wrong one and
		// reported a defect that was not there -- the compositor had put the
		// widget back correctly all along.
		const bool unhidden = !extra->isHidden();
		dlg.show();                                  // and the user's question
		QCoreApplication::processEvents();
		CHECK(dropped,
		      "a modal too big for the terminal drops its optional widgets");
		CHECK(unhidden && extra->isVisible(),
		      "and they are back when it opens again");
		win.hide();
		QCoreApplication::processEvents();
		GridGuard::reset();
	}

	{
		// The POPUP twin of the check above, which coverage said had never
		// run: one line in compose(), putting back what the popup layer
		// dropped when that layer changes. It is the only thing that can put
		// them back, and the reason is the hysteresis.
		//
		// While a popup stays the top of the stack, apply_priority() runs on
		// it every frame -- restoring, re-measuring, and dropping again
		// because it still does not fit. The moment the popup goes away it is
		// no longer in popups(), so apply_priority() is never called for it
		// again, and the state it dropped would be wiped by `popup_ =
		// Layer()` with the widgets left hidden. Not for the life of the
		// popup: for the life of the WIDGET, which an application that keeps
		// its menu around gets back empty the next time it opens it.
		QWidget win;
		auto *v = new QVBoxLayout(&win);
		v->addWidget(new QLabel(QStringLiteral("Root")));
		win.resize(GridMetrics::cells(20, 6));
		win.show();
		QCoreApplication::processEvents();

		InputRouter r(&win);
		Compositor c(&win, &r);

		// Qt::Popup is what makes the router adopt it -- is_popup_layer()
		// asks the window flags, and the router sets WA_DontShowOnScreen on
		// anything that shows up after it is installed.
		QWidget pop;
		pop.setWindowFlags(Qt::Popup);
		auto *pv = new QVBoxLayout(&pop);
		auto *keep = new QLabel(QStringLiteral("Required"));
		pv->addWidget(keep);
		auto *extra = new QLabel(QStringLiteral("Popup extra"));
		set_priority(extra, Priority::Optional);
		pv->addWidget(extra);
		for (int i = 0; i < 8; ++i)
			pv->addWidget(new QLabel(QStringLiteral("Pad %1").arg(i)));
		pop.resize(GridMetrics::cells(18, 12));
		pop.show();
		keep->setFocus();
		QCoreApplication::processEvents();

		CellBuffer b(20, 4);
		c.compose(b);
		const bool dropped = !extra->isVisible();
		pop.hide();
		QCoreApplication::processEvents();
		c.compose(b);                                // the restore happens here
		// isHidden() rather than isVisible(), for the reason the modal check
		// above records: the parent is a closed popup, so isVisible() is
		// false for a reason that has nothing to do with the restore.
		const bool unhidden = !extra->isHidden();
		pop.show();
		QCoreApplication::processEvents();
		CHECK(dropped,
		      "a popup too big for the terminal drops its optional widgets");
		CHECK(unhidden && extra->isVisible(),
		      "and the popup layer putting itself away hands them back, "
		      "which nothing else will do once it has left the stack");
		pop.hide();
		win.hide();
		QCoreApplication::processEvents();
		GridGuard::reset();
	}

	{
		// TWO modals at once, which is what reaches compose()'s branch for a
		// modal that is not the ACTIVE one. Nothing had: with a single modal
		// the active-layer path takes it every time, and coverage showed the
		// other branch with no caller in a whole run.
		//
		// The first attempt at this check used a MODELESS dialog, on a
		// misreading of which loop the branch belongs to, and passed with the
		// branch sabotaged two different ways. Sizes matter too: two modals
		// of similar size cover each other completely, so the one behind is
		// drawn and invisible. The one behind is deliberately the WIDER here,
		// and its ends show on either side of the one in front:
		//
		//     |           BBBB               |
		//     |  AAAAAAAA        AAAAAAAA    |
		QWidget win;
		win.setAttribute(Qt::WA_DontShowOnScreen);
		auto *v = new QVBoxLayout(&win);
		v->addWidget(new QLabel(QStringLiteral("RootLabel")));
		win.resize(GridMetrics::cells(30, 8));
		win.show();
		QCoreApplication::processEvents();

		const auto modal = [&win](const QString &text, int cols, int rows) {
			auto *d = new QDialog(&win);
			d->setAttribute(Qt::WA_DontShowOnScreen);
			d->setModal(true);
			auto *dv = new QVBoxLayout(d);
			dv->addWidget(new QLabel(text));
			d->resize(GridMetrics::cells(cols, rows));
			d->show();
			QCoreApplication::processEvents();
			return d;
		};
		QDialog *behind = modal(QStringLiteral("AAAAAAAAAAAAAAAAAAAAAAAA"), 26, 5);
		QDialog *front = modal(QStringLiteral("BBBB"), 8, 3);

		InputRouter r(&win);
		Compositor c(&win, &r);
		CellBuffer b(30, 8);
		c.compose(b);
		int widest = 0;
		for (const QString &row : b.to_text().split(QLatin1Char('\n')))
			widest = qMax(widest, int(row.count(QLatin1Char('A'))));
		CHECK(QApplication::activeModalWidget() == front
		      && b.to_text().contains(QStringLiteral("BBBB")),
		      "the newest modal is the active one and is drawn on top");
		CHECK(widest >= 8,
		      "and the modal behind it is drawn too, not left to nobody");
		front->hide();
		behind->hide();
		win.hide();
		QCoreApplication::processEvents();
		GridGuard::reset();
	}

	// ---- an application's own descriptor, while the TUI runs -------------
	//
	// NOTHING ASSERTED THIS, although G3 rests on it.
	//
	// Both production consumers are socket CLIENTS. netcfgd's terminal UI
	// subscribes to a daemon over a unix socket and renders what it pushes
	// -- 2510 lines of C in `c/src/cli/tui.c` and `tui_term.c`, measured
	// 2026-11-11 -- and that shape is exactly what G3 asks this library to
	// replace. qtty installs a QSocketNotifier on stdin and another on the
	// SIGWINCH pipe, so "the library watches descriptors" was never in
	// doubt; what was never checked is that an APPLICATION's notifier keeps
	// firing once exec() owns the loop. Were it starved, every consumer
	// would have to keep an event loop of its own and G3 could not be met
	// by this design at all.
	//
	// BOTH DIRECTIONS, because either alone is satisfied by starving the
	// other: the descriptor is served, AND frames had reached the backend
	// by the time it was. A library that served the socket and stopped
	// painting would pass a check that only looked at the socket.
	//
	// It terminates three ways and the watchdog is the one that matters:
	// the notifier quits the loop, a failed write quits it, and a 2000 ms
	// watchdog quits it regardless -- so a starved notifier, which is the
	// defect this exists to catch, fails the check instead of hanging the
	// suite.
	{
		int fds[2] = { -1, -1 };
		const bool piped = ::pipe(fds) == 0;
		struct CountingBackend : NullBackend {
			using NullBackend::NullBackend;
			int presents = 0;
			void present(const CellBuffer &frame,
			             const QRegion &damage) override {
				++presents;
				NullBackend::present(frame, damage);
			}
		};
		CountingBackend backend(QSize(40, 12));
		QWidget win;
		auto *v = new QVBoxLayout(&win);
		v->addWidget(new QLabel(QStringLiteral("serving"), &win));

		int served = 0, presents_when_served = -1;
		bool timed_out = false;
		if (piped) {
			QSocketNotifier watch(fds[0], QSocketNotifier::Read);
			QObject::connect(&watch, &QSocketNotifier::activated, qApp,
			                 [&] {
				char byte = 0;
				if (::read(fds[0], &byte, 1) == 1) {
					++served;
					presents_when_served = backend.presents;
				}
				QCoreApplication::quit();
			});
			QTimer poke;
			poke.setInterval(10);
			QObject::connect(&poke, &QTimer::timeout, qApp, [&] {
				poke.stop();
				const char byte = 'x';
				if (::write(fds[1], &byte, 1) != 1)
					QCoreApplication::quit();
			});
			QTimer watchdog;
			watchdog.setSingleShot(true);
			QObject::connect(&watchdog, &QTimer::timeout, qApp, [&] {
				timed_out = true;
				QCoreApplication::quit();
			});
			poke.start();
			watchdog.start(2000);
			exec(*qApp, win, backend);
			poke.stop();
			watchdog.stop();
		}
		if (fds[0] >= 0) ::close(fds[0]);
		if (fds[1] >= 0) ::close(fds[1]);
		printf("info: an application's notifier fired %d time(s) after %d"
		       " frame(s)%s\n", served, presents_when_served,
		       timed_out ? ", having timed out" : "");
		CHECK(piped && served == 1 && !timed_out,
		      "an application's own QSocketNotifier still fires while qtty"
		      " owns the terminal and the event loop, which is what lets a"
		      " socket client keep its socket");
		CHECK(piped && presents_when_served >= 1,
		      "and frames had already reached the backend by then, so"
		      " neither the descriptor nor the painting starves the other");
	}

	// ---- the frame interval, which design.md has always called configurable
	{
		// Two claims in the design document that the code did not hold.
		// Section 5.4: "FrameScheduler coalesces to at most one frame per
		// ~16 ms (configurable; terminals over ssh want less)". Section 11,
		// going further: "frame budget 16 ms local, 50 ms over ssh;
		// FrameScheduler coalesces to whichever applies". The number was a
		// bare literal 16 inside one expression -- nothing could reach it,
		// nothing detected a link, and no environment variable touched it,
		// while eleven other knobs in this tree are read from the
		// environment.
		const QByteArray had_ms = qgetenv("QTTY_FRAME_MS");
		const QByteArray had_conn = qgetenv("SSH_CONNECTION");
		const QByteArray had_tty = qgetenv("SSH_TTY");
		qunsetenv("QTTY_FRAME_MS");
		qunsetenv("SSH_CONNECTION");
		qunsetenv("SSH_TTY");

		NullBackend backend(QSize(40, 12));
		QWidget win;
		win.setAttribute(Qt::WA_DontShowOnScreen);
		win.resize(GridMetrics::cells(40, 12));
		auto *label = new QLabel(QStringLiteral("frame"), &win);
		label->move(0, 0);
		win.show();
		QCoreApplication::processEvents();
		InputRouter router(&win);
		Compositor comp(&win, &router);

		// Each in its own scope: a scheduler filters the application for
		// UpdateRequest and runs an idle timer, so two alive at once would
		// each answer the same damage and the frame counts below would be
		// measuring the fixture.
		{
			FrameScheduler local(&backend, &comp, &win);
			CHECK(local.frame_interval() == 16,
			      "with nothing said, the frame interval is section 11's"
			      " local budget of 16 ms");
		}
		{
			qputenv("SSH_CONNECTION", "10.0.0.2 51000 10.0.0.1 22");
			FrameScheduler remote(&backend, &comp, &win);
			qunsetenv("SSH_CONNECTION");
			CHECK(remote.frame_interval() == 50,
			      "and over ssh it is the 50 ms section 11 names, which"
			      " nothing detected before");
		}
		{
			// An exported-but-empty variable is a shell artefact, not a
			// statement about the link. Without this the guess fires for
			// anybody whose profile writes SSH_CONNECTION= unconditionally.
			qputenv("SSH_CONNECTION", "");
			FrameScheduler empty(&backend, &comp, &win);
			qunsetenv("SSH_CONNECTION");
			CHECK(empty.frame_interval() == 16,
			      "while an empty SSH_CONNECTION is not a link, so the"
			      " local budget stands");
		}
		{
			// The override in front of the guess, because the guess has
			// real limits -- a tmux session started over ssh and reattached
			// locally keeps a stale SSH_CONNECTION, and mosh sets neither.
			qputenv("QTTY_FRAME_MS", "7");
			qputenv("SSH_CONNECTION", "10.0.0.2 51000 10.0.0.1 22");
			FrameScheduler named(&backend, &comp, &win);
			qunsetenv("QTTY_FRAME_MS");
			qunsetenv("SSH_CONNECTION");
			CHECK(named.frame_interval() == 7,
			      "and QTTY_FRAME_MS beats the guess, which is why the"
			      " guess is allowed to be a guess");
		}
		{
			// AND THE LEVER AN APPLICATION USING exec() CAN REACH, which
			// is the one that did not exist. FrameScheduler has carried
			// set_frame_interval() since design.md section 5.4 called the
			// interval configurable, and exec() builds the scheduler on
			// its own stack and hands it to nobody -- so the only way to
			// the setting was to reimplement exec(). Same shape as the
			// quit keys, and the same answer: a process-wide default that
			// also reaches whatever is running.
			Qtty::set_frame_interval(5);
			{
				FrameScheduler after(&backend, &comp, &win);
				CHECK(after.frame_interval() == 5,
				      "a scheduler built after set_frame_interval starts "
				      "at what the application asked for");
			}
			FrameScheduler live(&backend, &comp, &win);
			Qtty::set_frame_interval(33);
			CHECK(live.frame_interval() == 33,
			      "and one already running is re-timed, so a call from a "
			      "slot is about the screen being drawn now");
			// REFUSED, not clamped, and asserted on the PROCESS DEFAULT
			// rather than on the scheduler. The member refuses a negative
			// on its own account, so a check reading the scheduler passes
			// whatever this function does -- measured: the sabotage that
			// removes this guard left that reading green and reddened a
			// different check. What the guard protects is the stored
			// default: -1 is the internal spelling of "nobody has said",
			// so letting one through would silently discard the interval
			// an application had chosen and go back to guessing.
			Qtty::set_frame_interval(-1);
			CHECK(Qtty::frame_interval() == 33,
			      "while a negative interval is refused rather than "
			      "discarding the one the application chose");
			// The member still overrides, which is what makes the free
			// function a DEFAULT rather than a replacement.
			live.set_frame_interval(7);
			CHECK(live.frame_interval() == 7
			      && Qtty::frame_interval() == 33,
			      "and one scheduler told directly keeps its own answer, "
			      "the process default being unchanged");
			// Put the process back, or every later check in this binary
			// runs on a 33 ms scheduler.
			Qtty::set_frame_interval(16);
			CHECK(Qtty::frame_interval() == 16,
			      "and the process is left as it was found, this being "
			      "process-wide state a check can change");
		}

		// THE PART THAT MATTERS, because an accessor agreeing with a setter
		// proves the setter. What was wrong is that request_frame() used a
		// literal, so a knob could be right while the frame loop ignored it
		// entirely -- a correct function and no working feature.
		//
		// Long against zero rather than two close numbers, so this measures
		// a decision and not the clock: a few turns of the event loop take
		// microseconds, so 5000 ms cannot elapse by accident and 0 cannot
		// fail to.
		{
			// A REAL event loop for a measured stretch, because
			// processEvents() returns the moment the queue is empty and
			// never waits for a timer -- so pumping it, however many
			// times, cannot tell a 16 ms deadline from a 5000 ms one.
			// The sabotage harness said so twice: the check passed with
			// the literal put back until this went in.
			const auto spin = [](int ms) {
				QEventLoop loop;
				QTimer::singleShot(ms, &loop, &QEventLoop::quit);
				loop.exec();
			};
			FrameScheduler s(&backend, &comp, &win);
			const int before = backend.frame_count();
			s.set_frame_interval(5000);
			s.request_frame();
			// Three hundred milliseconds: long enough that the old 16 ms
			// budget must fire, short enough that 5000 cannot.
			spin(300);
			CHECK(backend.frame_count() == before,
			      "a long frame interval holds a requested frame back, so"
			      " the interval reaches the loop and not only the getter");
			// And the pending frame is re-timed rather than left on the old
			// clock: without that, the first call after a burst of damage
			// does nothing, which is exactly when an application decides
			// the link is slower than it thought.
			s.set_frame_interval(0);
			spin(50);
			CHECK(backend.frame_count() > before,
			      "and lowering it re-times the frame already waiting"
			      " rather than leaving it on the old clock");
		}
		{
			FrameScheduler s(&backend, &comp, &win);
			const int was = s.frame_interval();
			s.set_frame_interval(-1);
			CHECK(s.frame_interval() == was,
			      "a negative interval is refused rather than clamped to"
			      " zero, which would render as fast as the loop allows");
		}

		if (!had_ms.isEmpty()) qputenv("QTTY_FRAME_MS", had_ms);
		if (!had_conn.isEmpty()) qputenv("SSH_CONNECTION", had_conn);
		if (!had_tty.isEmpty()) qputenv("SSH_TTY", had_tty);
	}

	// ---- where a dialog lands when nobody said -----------------------------
	//
	// Qt places an unparented dialog by centring it on the primary screen,
	// and the screen here is a fiction: the offscreen plugin reports 800x800
	// whatever the terminal is. So `QMessageBox::information(nullptr, ...)`
	// -- as ordinary an idiom as Qt has -- asked for +326+325 and the clamp
	// put it flush against the bottom-right corner. Measured at 80x24 and at
	// 40x12 before the fix, the same ask both times.
	{
		QWidget win;
		win.setAttribute(Qt::WA_DontShowOnScreen);
		win.move(0, 0);
		win.resize(GridMetrics::cells(40, 12));
		win.show();
		QCoreApplication::processEvents();
		InputRouter r(&win);
		Compositor c(&win, &r);

		const auto dialog = [](QWidget *parent, int cols, int rows) {
			auto *d = new QDialog(parent);
			d->setAttribute(Qt::WA_DontShowOnScreen);
			d->setModal(true);
			d->resize(GridMetrics::cells(cols, rows));
			return d;
		};

		// The control first: Qt's own answer is outside this terminal
		// altogether, so a check that merely found the dialog inside would
		// pass against the clamp doing its old job.
		QDialog *loose = dialog(nullptr, 12, 4);
		loose->show();
		QCoreApplication::processEvents();
		const QRect asked = loose->geometry();
		CellBuffer b(40, 12);
		c.compose(b);
		const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
		CHECK(asked.x() + asked.width() > 40 * cw
		      || asked.y() + asked.height() > 12 * ch,
		      "the case is real: Qt's own placement puts an unparented dialog "
		      "outside the terminal");
		CHECK(loose->x() == ((40 * cw - loose->width()) / 2 / cw) * cw
		      && loose->y() == ((12 * ch - loose->height()) / 2 / ch) * ch,
		      "a dialog nobody placed is centred in the terminal rather than "
		      "clamped into its corner");

		// The half that stops this over-reaching: an application that moved
		// its dialog is obeyed. WA_Moved is what separates the two, measured
		// -- Qt leaves it clear after its own default placement.
		QDialog *put = dialog(nullptr, 10, 3);
		put->move(3 * cw, 2 * ch);
		put->show();
		QCoreApplication::processEvents();
		CellBuffer b2(40, 12);
		c.compose(b2);
		CHECK(put->x() == 3 * cw && put->y() == 2 * ch,
		      "while a dialog the application placed itself stays where it "
		      "was put");

		// And a parented one is Qt's business, which it already gets right:
		// it centres over the parent, and the parent is inside the terminal.
		put->hide();
		QDialog *child = dialog(&win, 12, 4);
		child->show();
		QCoreApplication::processEvents();
		const QPoint before = child->geometry().topLeft();
		CellBuffer b3(40, 12);
		c.compose(b3);
		// Qt's position, snapped to the grid -- which every layer is, and
		// which is not the same as being placed. The centred position is
		// asserted to DIFFER first, because Qt centres a parented dialog over
		// its parent and the parent fills the terminal: without that, "it is
		// where Qt put it" and "we centred it" would be the same point and
		// the check could not tell the two apart.
		const QPoint snapped((before.x() / cw) * cw, (before.y() / ch) * ch);
		const QPoint centre(((40 * cw - child->width()) / 2 / cw) * cw,
		                    ((12 * ch - child->height()) / 2 / ch) * ch);
		CHECK(snapped != centre,
		      "the parented case can be told apart: Qt's placement over the "
		      "parent is not the terminal's centre");
		CHECK(child->geometry().topLeft() == snapped,
		      "and a dialog with a parent is left where Qt put it, snapped to "
		      "the grid like every layer but not moved");

		// And it stays centred when the terminal changes size, which the
		// guide now promises. Composing into a bigger buffer is what a
		// SIGWINCH reaches, and the centre is recomputed from the buffer
		// rather than remembered -- so the dialog has to move.
		child->hide();
		QCoreApplication::processEvents();
		win.resize(GridMetrics::cells(80, 24));
		CellBuffer wide(80, 24);
		c.compose(wide);
		CHECK(loose->x() == ((80 * cw - loose->width()) / 2 / cw) * cw
		      && loose->y() == ((24 * ch - loose->height()) / 2 / ch) * ch,
		      "and a centred dialog re-centres when the terminal is resized "
		      "rather than staying where the old size put it");

		// DELETED, not merely hidden. `loose` and `put` have no parent --
		// that is the case under test -- so nothing else will ever free
		// them, and LeakSanitizer counted 7706 bytes in 48 allocations for
		// the pair, every one indirect from two QDialogs. `child` is
		// parented and goes with `win`.
		//
		// `make check` cannot see this: the leak check lives in the
		// sanitized configuration, which is a separate target, so a fixture
		// can start leaking while the gate a session actually runs stays
		// green.
		loose->hide();
		win.hide();
		QCoreApplication::processEvents();
		delete loose;
		delete put;
		GridGuard::reset();
	}

	// Section 7's policy belongs to the layer that OWNS INPUT, and a modal
	// owns input while it is up (section 8.3). It was only ever run on the
	// root, and the follow-the-focus scroll was root-only too, so a modal
	// bigger than the terminal was merely clamped inside it and the rest was
	// unreachable -- which is worse in a modal than in the root, because there
	// is no Tab away to a window that does scroll.
	//
	// Measured 2026-09-02 with a control that separates the layer from the
	// fixture: the same eight-field form built once in the root and once in a
	// modal. In the root "Accept" reached the frame at 30x6 and at 30x3; in
	// the modal it reached neither.
	//
	// The pair is the same one the root's check uses, because either half
	// alone is satisfied by a bug: "the button is visible" passes against a
	// frame showing everything, and "the first field is gone" passes against a
	// frame showing nothing at all.
	{
		QWidget win;
		win.setAttribute(Qt::WA_DontShowOnScreen);
		OnlyTopLevel only(&win);
		win.resize(GridMetrics::cells(30, 6));
		win.show();
		QCoreApplication::processEvents();
		InputRouter r(&win);
		Compositor c(&win, &r);

		QDialog dlg(&win);
		dlg.setAttribute(Qt::WA_DontShowOnScreen);
		auto *v = new QVBoxLayout(&dlg);
		QVector<QLabel *> fields;
		for (int i = 0; i < 8; ++i) {
			auto *l = new QLabel(QStringLiteral("Field %1").arg(i));
			fields.append(l);
			v->addWidget(l);
		}
		auto *accept = new QPushButton(QStringLiteral("Accept"));
		v->addWidget(accept);
		dlg.setModal(true);
		dlg.show();
		dlg.resize(GridMetrics::cells(30, 9));
		QCoreApplication::processEvents();
		CHECK(QApplication::activeModalWidget() == &dlg,
		      "the dialog this case is about really is the active modal");

		fields.first()->setFocus();
		QCoreApplication::processEvents();
		CellBuffer top(30, 6);
		c.compose(top);
		const QString at_top = top.to_text();
		accept->setFocus();
		QCoreApplication::processEvents();
		CellBuffer bottom(30, 6);
		c.compose(bottom);
		const QString at_bottom = bottom.to_text();
		CHECK(at_top.contains(QStringLiteral("Field 0"))
		      && !at_top.contains(QStringLiteral("Accept"))
		      && at_bottom.contains(QStringLiteral("Accept"))
		      && !at_bottom.contains(QStringLiteral("Field 0")),
		      "a modal taller than the terminal scrolls to its focus");

		// The control, and it is the same one the root's scroll needed:
		// without it the check above is satisfied by a compositor that scrolls
		// whenever it likes, and every ordinary dialog would wander under the
		// Tab key. It has to be a modal that has ALREADY scrolled, though. A
		// dialog that never overflowed gives a clamp nothing to undo -- the
		// focus rule only moves the offset for a widget outside the viewport,
		// so a check on a dialog that always fitted passes against every
		// version of this code, sabotaged or not. Here the terminal grows
		// under the dialog that just scrolled three rows, and the frame has to
		// come back to the top of its own accord.
		//
		// Paired at both ends, so that neither a blank frame nor one showing
		// only the button satisfies it.
		CellBuffer roomy(30, 12);
		c.compose(roomy);
		const QString grown = roomy.to_text();
		CHECK(grown.contains(QStringLiteral("Field 0"))
		      && grown.contains(QStringLiteral("Accept")),
		      "and a modal that fits again scrolls by nothing");
		dlg.hide();
		QCoreApplication::processEvents();
		GridGuard::reset();
	}

	// And the other half of the policy on the same layer: a modal drops its
	// own optional widgets. Its own fixture rather than the one above, so that
	// the root is deliberately small enough to fit -- which makes the root's
	// optional label the control. It is not dropped by the root's pass,
	// because the root has room, and it must not be dropped by the modal's
	// either, because it is not the modal's to lose.
	{
		QWidget win;
		win.setAttribute(Qt::WA_DontShowOnScreen);
		OnlyTopLevel only(&win);
		auto *rv = new QVBoxLayout(&win);
		auto *root_extra = new QLabel(QStringLiteral("Root extra"));
		set_priority(root_extra, Priority::Optional);
		rv->addWidget(root_extra);
		win.resize(GridMetrics::cells(20, 8));
		win.show();
		QCoreApplication::processEvents();
		InputRouter r(&win);
		Compositor c(&win, &r);

		QDialog dlg(&win);
		dlg.setAttribute(Qt::WA_DontShowOnScreen);
		auto *v = new QVBoxLayout(&dlg);
		auto *keep = new QLabel(QStringLiteral("Keep me"));
		v->addWidget(keep);
		QVector<QLabel *> optional;
		for (int i = 0; i < 6; ++i) {
			auto *l = new QLabel(QStringLiteral("Spare %1").arg(i));
			set_priority(l, Priority::Optional);
			optional.append(l);
			v->addWidget(l);
		}
		dlg.setModal(true);
		dlg.show();
		keep->setFocus();
		QCoreApplication::processEvents();

		CellBuffer b(20, 3);
		c.compose(b);
		int hidden = 0;
		for (QLabel *l : std::as_const(optional))
			if (!l->isVisible()) ++hidden;
		printf("info: the modal dropped %d of %d optional widgets\n",
		       hidden, int(optional.size()));
		CHECK(hidden > 0 && keep->isVisible() && root_extra->isVisible(),
		      "and a modal drops its own optional widgets, not the root's");
		dlg.hide();
		QCoreApplication::processEvents();
		GridGuard::reset();
	}

	// design.md section 7's policy on the POPUP layer, which is the layer it
	// never reached -- and a menu is the case with no way out of it at all.
	// There is no Tab away from an open menu the way there is from the root,
	// and Qt will not paginate one either: prepare_environment() hands the
	// offscreen plugin a 10000x10000 screen, so nothing tells Qt how tall
	// the terminal is. On Qt 5 that option does not exist and the screen
	// stays 800x600, which is why the control below asks how many columns
	// Qt built before asserting on one (8.466).
	//
	// Measured 2026-09-02 before the fix: a 30-item menu is 608 px in a 190 px
	// terminal, and after twenty Down presses the active item was "Item 19"
	// while the frame was byte-identical to the one taken before them. Two
	// things were wrong at once. placed_at() clamps y to 0, so nothing below
	// the fold could ever be drawn; and follow_focus() tracked
	// layer->focusWidget(), which is null for every menu ever opened -- a
	// QMenu keeps its current item in QMenu::activeAction() and calls
	// setFocus() on nothing.
	//
	// The pair is the one the root's check and the modal's both use, because
	// either half alone is satisfied by a bug: "Item 19 is on screen" passes
	// against a frame showing everything, and "Item 0 is gone" passes against
	// a frame showing nothing at all.
	{
		QWidget win;
		win.setAttribute(Qt::WA_DontShowOnScreen);
		OnlyTopLevel only(&win);
		win.show();
		win.resize(GridMetrics::cells(40, 10));
		QCoreApplication::processEvents();
		InputRouter r(&win);
		Compositor c(&win, &r);

		QMenu menu(&win);
		for (int i = 0; i < 30; ++i)
			menu.addAction(QStringLiteral("Item %1").arg(i));
		menu.popup(QPoint(0, 0));
		QCoreApplication::processEvents();
		CellBuffer before(40, 10);
		c.compose(before);
		for (int i = 0; i < 20; ++i)
			r.on_key({Qt::Key_Down, QString(), false, false, false});
		QCoreApplication::processEvents();
		CellBuffer after(40, 10);
		c.compose(after);
		printf("info: a %d px menu in a %d px terminal, active item '%s'\n",
		       menu.height(), 10 * ch,
		       menu.activeAction() ? qPrintable(menu.activeAction()->text())
		                           : "(none)");
		CHECK(before.to_text().contains(QStringLiteral("Item 0"))
		      && !before.to_text().contains(QStringLiteral("Item 19"))
		      && after.to_text().contains(QStringLiteral("Item 19"))
		      && !after.to_text().contains(QStringLiteral("Item 0")),
		      "a menu taller than the terminal scrolls to its active item");

		// The first control, and it is the modal's verbatim: the terminal grows
		// under a menu that has ALREADY scrolled, and the offset has to come
		// back to nothing of its own accord. It has to be a menu that scrolled,
		// because the follow rule only ever moves the offset for an item
		// outside the viewport -- on a menu that always fitted this passes
		// against every version of the code, sabotaged or not. Paired at both
		// ends, so that neither a blank frame nor one showing only the tail
		// satisfies it.
		CellBuffer roomy(40, 40);
		c.compose(roomy);
		CHECK(roomy.to_text().contains(QStringLiteral("Item 0"))
		      && roomy.to_text().contains(QStringLiteral("Item 29")),
		      "and a menu that fits again scrolls by nothing");
		menu.close();
		QCoreApplication::processEvents();
		GridGuard::reset();
	}

	// And the second control. It is NOT "a menu that fits does not scroll" --
	// that one was written first and REPLACED, because no sabotage could
	// redden it. The offset is clamped to what overflows and a menu that fits
	// overflows by nothing, so the sentence is true whatever the follow rule
	// does: it stayed green through every sabotage that reddened the check it
	// was supposed to be controlling, which is the whole of the argument
	// against it.
	//
	// What can go wrong is scrolling too FAR. A rule that puts the active item
	// at the top of the terminal rather than merely inside it walks the last
	// item of a menu to the top row with nine blank rows under it, and the
	// scrolling check passes against that -- the item it names is on the
	// screen either way. So the control is that the offset is exactly what
	// overflows: standing on the last item, the nine above it are on the
	// screen too.
	{
		QWidget win;
		win.setAttribute(Qt::WA_DontShowOnScreen);
		OnlyTopLevel only(&win);
		win.show();
		win.resize(GridMetrics::cells(40, 10));
		QCoreApplication::processEvents();
		InputRouter r(&win);
		Compositor c(&win, &r);

		QMenu menu(&win);
		for (int i = 0; i < 30; ++i)
			menu.addAction(QStringLiteral("Item %1").arg(i));
		menu.popup(QPoint(0, 0));
		QCoreApplication::processEvents();
		for (int i = 0; i < 30; ++i)          // the first Down selects Item 0
			r.on_key({Qt::Key_Down, QString(), false, false, false});
		QCoreApplication::processEvents();
		CellBuffer b(40, 10);
		c.compose(b);
		printf("info: standing on '%s', the frame holds:\n%s",
		       menu.activeAction() ? qPrintable(menu.activeAction()->text())
		                           : "(none)",
		       qPrintable(b.to_text()));
		// ONE COLUMN IS THE PRECONDITION, and it is asked rather than
		// assumed. "The nine above it are on the screen too" is a statement
		// about a single column of items; Qt column-wraps a menu taller
		// than ITS OWN screen, and on Qt 5 that screen is 800x600 whatever
		// prepare_environment() hands the plugin, because the offscreen
		// plugin there has no configfile option (8.466). A wrapped menu put
		// Item 29 beside Item 0 and this check read it as not having
		// scrolled -- a true report of a menu the check is not about.
		int columns = 0, last_x = -1;
		for (QAction *a : menu.actions()) {
			const int ax = menu.actionGeometry(a).x();
			if (ax != last_x) { ++columns; last_x = ax; }
		}
		if (columns > 1) {
			printf("SKIP: and it scrolls by what overflows and no further\n"
			       "      Qt laid the menu out in %d columns against its own"
			       " screen -- project.md 8.466\n", columns);
		} else {
			CHECK(b.to_text().contains(QStringLiteral("Item 29"))
			      && b.to_text().contains(QStringLiteral("Item 20"))
			      && !b.to_text().contains(QStringLiteral("Item 19")),
			      "and it scrolls by what overflows and no further");
		}
		menu.close();
		QCoreApplication::processEvents();
		GridGuard::reset();
	}

	// A popup anchored inside the root has to move WITH the root. compose()
	// draws the root at -scroll rather than moving it, so a popup left at its
	// own geometry stays beside the widget that used to be at that screen row.
	//
	// Measured 2026-09-02 with a menu that fits exactly where it was opened,
	// so that neither placed_at()'s clamp nor its flip can explain the result:
	// the root scrolled and the menu did not, and it sat beside the wrong
	// widget.
	//
	// Read out of the FRAME rather than recomputed. The whole fault is that
	// window coordinates and screen coordinates have come apart, so a check
	// that derives the expected position the way the compositor does would
	// agree with the compositor whatever the compositor did.
	{
		// Which of two windows is drawn: the one that has just opened, the
		// one the program raised, and the one somebody switched to.
		const auto make = [&](QWidget &w, const char *title) {
			w.setAttribute(Qt::WA_DontShowOnScreen);
			w.setWindowTitle(QString::fromLatin1(title));
			w.resize(GridMetrics::cells(30, 8));
		};
		QWidget win, other, quiet;
		make(win, "Main");
		make(other, "Settings");
		make(quiet, "Quiet");
		quiet.setAttribute(Qt::WA_ShowWithoutActivating);
		InputRouter r(&win);
		Compositor c(&win, &r);
		CellBuffer b(30, 8);
		const auto drawn = [&] {
			QCoreApplication::processEvents();
			c.compose(b);
			return Qtty::current_window();
		};
		win.show();
		Qtty::set_current_window(&win);
		drawn();
		drawn();
		other.show();
		CHECK(drawn() == &other, "a window that opens comes to the front");
		Qtty::set_current_window(&win);
		CHECK(drawn() == &win && drawn() == &win,
		      "and stays in the strip once somebody has switched away");
		other.raise();
		CHECK(drawn() == &other,
		      "raise() brings a window that is already open to the front");
		Qtty::set_current_window(&win);
		quiet.show();
		drawn();
		quiet.hide();
		drawn();
		quiet.show();
		CHECK(drawn() == &win,
		      "one that asks to open without activating does not come forward");
		QMenu menu(&win);
		menu.addAction(QStringLiteral("Cut"));
		other.hide();
		drawn();
		menu.popup(QPoint());
		QCoreApplication::processEvents();
		other.show();
		const bool waited = drawn() == &win;
		const int layers = int(r.popups().size());
		menu.close();
		const QWidget *const after = drawn();
		printf("info: under a menu %s was drawn, with %d popup(s); after it,"
		       " %s, with %d\n", waited ? "Main" : "another", layers,
		       qPrintable(after->windowTitle()), int(r.popups().size()));
		// Qt 5 closes the menu itself when a window opens, and then there
		// is nothing to wait for.
		CHECK(waited == (layers > 0) && after == &other,
		      "a window that opens under a menu waits for the menu to close");
	}
	{
		// A window that remembered where it was and was shown before exec(),
		// which is where raidcfgd's clicks went a row low. exec() marks it
		// WA_DontShowOnScreen, and from then on moving the widget leaves the
		// platform's window behind, which is what maps a click.
		QByteArray kept;
		{
			QWidget before;
			before.resize(GridMetrics::cells(30, 8));
			before.move(0, 0);
			before.show();
			QCoreApplication::processEvents();
			kept = before.saveGeometry();
		}
		QWidget win;
		auto *tick = new QCheckBox(QStringLiteral("Tick"), &win);
		tick->setGeometry(0, ch * 2, cw * 10, ch);
		win.restoreGeometry(kept);
		win.show();
		QCoreApplication::processEvents();
		const QPoint was = win.mapToGlobal(QPoint());
		win.setAttribute(Qt::WA_DontShowOnScreen);
		win.move(0, 0);
		win.resize(GridMetrics::cells(30, 8));
		QCoreApplication::processEvents();
		InputRouter r(&win);
		Compositor c(&win, &r);
		CellBuffer b(30, 8);
		c.compose(b);
		QCoreApplication::processEvents();
		const QPoint now = win.mapToGlobal(QPoint());
		MouseEvent m;
		m.cell = QPoint(1, 2);
		m.button = 1;
		m.press = true;
		r.on_mouse(m);
		m.press = false;
		m.release = true;
		r.on_mouse(m);
		printf("info: a restored window was at %d,%d to Qt and is at %d,%d,"
		       " %dx%d\n", was.x(), was.y(), now.x(), now.y(),
		       win.width() / cw, win.height() / ch);
		CHECK(tick->isChecked() && now == QPoint()
		      && win.size() == GridMetrics::cells(30, 8),
		      "a window that restored its place is clicked where it is drawn");
	}
	{
		QWidget win;
		win.setAttribute(Qt::WA_DontShowOnScreen);
		OnlyTopLevel only(&win);
		auto *v = new QVBoxLayout(&win);
		v->setContentsMargins(0, 0, 0, 0);
		v->setSpacing(0);
		for (int i = 0; i < 13; ++i)
			v->addWidget(new QLabel(QStringLiteral("row%1").arg(i)));
		auto *bottom = new QPushButton(QStringLiteral("Bottom"));
		v->addWidget(bottom);
		win.show();
		win.resize(GridMetrics::cells(30, 14));
		QCoreApplication::processEvents();
		InputRouter r(&win);
		Compositor c(&win, &r);
		bottom->setFocus();
		QCoreApplication::processEvents();

		// Opened beside "row5" and clear of its text, and small enough to fit
		// on the screen at its own unscrolled position too -- so the clamp
		// never fires and the only thing that can move it is the root.
		// The window opens at its top: nobody has used the focus it opened
		// with. The first key says somebody has, whatever the key.
		{
			CellBuffer opened(30, 10);
			c.compose(opened);
			CHECK(opened.to_text().contains(QStringLiteral("row0")),
			      "a window opens at its top-left, not at its first tab stop");
			r.on_key({Qt::Key_Shift, QString(), false, false, true});
			c.compose(opened);
			CHECK(opened.to_text().contains(QStringLiteral("Bottom")),
			      "and the first key brings the focused widget into view");
		}

		QMenu menu(&win);
		menu.addAction(QStringLiteral("Cut"));
		menu.addAction(QStringLiteral("Copy"));
		menu.popup(QPoint(15 * cw, 5 * ch));
		QCoreApplication::processEvents();
		CellBuffer b(30, 10);
		c.compose(b);
		const auto rows_of = [](const CellBuffer &buf, const QString &text) {
			const auto lines = buf.to_text().split(QLatin1Char('\n'));
			for (int i = 0; i < lines.size(); ++i)
				if (lines.at(i).contains(text)) return i;
			return -1;
		};
		const int row5 = rows_of(b, QStringLiteral("row5"));
		const int cut = rows_of(b, QStringLiteral("Cut"));
		printf("info: over a scrolled root, 'row5' is on frame row %d and the"
		       " menu's first item on %d\n", row5, cut);
		if (row5 < 0 || cut != row5 + 1)
			printf("info: the frame holds:\n%s", qPrintable(b.to_text()));
		// Paired with "the root really did scroll", because a root that never
		// moved satisfies the relation for the wrong reason -- and that is
		// exactly the state this check was written against.
		CHECK(!b.to_text().contains(QStringLiteral("row0"))
		      && row5 >= 0 && cut == row5 + 1,
		      "a popup anchored in the root is drawn beside the widget it was "
		      "opened at, over a root that has scrolled");

		// Composing again must not move it again. The popup is MOVED to where
		// it is drawn (the router hit-tests it against its own geometry), so
		// its geometry stops being the position it was opened at -- and an
		// implementation that subtracts the scroll from the geometry every
		// frame walks the menu off the top of the screen one frame at a time.
		CellBuffer twice(30, 10);
		c.compose(twice);
		CHECK(twice.to_text() == b.to_text(),
		      "and composing the same frame again does not move it further");
		menu.close();
		QCoreApplication::processEvents();
		GridGuard::reset();
	}

	// AND THE CASE WHERE THE CLAMP DOES FIRE, which the pair above is
	// deliberately sized to avoid -- its own comment says so -- and which
	// nothing else reached. project.md 8.721.
	//
	// placed_at() bounds a layer's x and its y to the terminal. Dropping
	// the Y upper bound reddens a check at once; dropping the X upper bound
	// reddened NOTHING, measured by doing exactly that, so a layer could
	// slide off the right edge and no check would say so.
	//
	// It needs a layer that can neither fit at its anchor nor flip: wider
	// than the room to its right AND wider than the room to its left.
	// Anchored at 25 cells of 30 with a menu wider than 25, both hold, so
	// sliding is the only answer left and the bound is what supplies it.
	//
	// ASSERTED ON THE ROOT AS WELL AS ON THE MENU, and the root half is the
	// one with teeth. Showing the menu's own text is satisfied by the
	// follow rule scrolling the whole composition to chase a layer that has
	// gone off screen -- which is how the first attempt at this check
	// passed with the bound removed. What a person would see then is the
	// window moving sideways because a menu opened, so the check requires
	// the root to be exactly where it was.
	{
		QWidget win;
		win.setAttribute(Qt::WA_DontShowOnScreen);
		OnlyTopLevel only(&win);
		auto *v = new QVBoxLayout(&win);
		v->setContentsMargins(0, 0, 0, 0);
		v->setSpacing(0);
		for (int i = 0; i < 6; ++i)
			v->addWidget(new QLabel(QStringLiteral("row%1").arg(i)));
		win.show();
		win.resize(GridMetrics::cells(30, 6));
		QCoreApplication::processEvents();
		InputRouter r(&win);
		Compositor c(&win, &r);

		// A MODAL, not a menu, and that distinction is the finding.
		// QMenu::popup() clamps to the available screen itself, so Qt has
		// already moved a menu inside the terminal before the compositor
		// sees it and placed_at()'s own bound never decides anything --
		// measured, a 34-cell menu anchored at 25 lands at column 0 with
		// the bound removed. A modal goes through the same function with
		// flip = false and nothing clamps it first, so it is the layer
		// whose placement this bound actually owns.
		QDialog dlg(&win);
		dlg.setAttribute(Qt::WA_DontShowOnScreen);
		dlg.setModal(true);
		auto *dv = new QVBoxLayout(&dlg);
		dv->setContentsMargins(0, 0, 0, 0);
		dv->addWidget(new QLabel(QStringLiteral("Discard changes")));
		dlg.resize(GridMetrics::cells(20, 3));
		dlg.show();
		dlg.move(25 * cw, 1 * ch);
		QCoreApplication::processEvents();
		CellBuffer b(30, 6);
		c.compose(b);
		const auto lines = b.to_text().split(QLatin1Char('\n'));
		int row5_at = -1;
		for (const QString &l : lines)
			if (l.contains(QStringLiteral("row5")))
				row5_at = l.indexOf(QStringLiteral("row5"));
		printf("info: a 20-cell modal moved to 25 of 30 sits at x=%d, 'row5'"
		       " is at column %d and its label is %s\n",
		       dlg.geometry().x() / cw, row5_at,
		       b.to_text().contains(QStringLiteral("Discard"))
		           ? "on screen" : "OFF SCREEN");
		if (!b.to_text().contains(QStringLiteral("Discard")))
			printf("info: the frame holds:\n%s", qPrintable(b.to_text()));
		// And one with no room for a frame beside it, which is moved in for
		// its own edge and not for its frame's.
		dlg.resize(GridMetrics::cells(29, 3));
		dlg.move(25 * cw, 1 * ch);
		c.compose(b);
		const int wide_at = dlg.geometry().x() / cw;
		printf("info: and one of 29 cells sits at x=%d\n", wide_at);
		CHECK(b.to_text().contains(QStringLiteral("Discard"))
		      && row5_at == 0 && wide_at == 1,
		      "a modal moved past the terminal's right edge slides back onto"
		      " it, rather than off the screen or taking the window behind"
		      " it sideways");
		dlg.close();
		QCoreApplication::processEvents();
		GridGuard::reset();
	}

	// The control for the pair above: the same fixture on a terminal big
	// enough that the root does not scroll at all. Without it, a compositor
	// that subtracts a fixed offset from every popup passes the check above --
	// the menu would be beside "row5" for a reason that has nothing to do with
	// the root's position.
	{
		QWidget win;
		win.setAttribute(Qt::WA_DontShowOnScreen);
		OnlyTopLevel only(&win);
		auto *v = new QVBoxLayout(&win);
		v->setContentsMargins(0, 0, 0, 0);
		v->setSpacing(0);
		for (int i = 0; i < 13; ++i)
			v->addWidget(new QLabel(QStringLiteral("row%1").arg(i)));
		auto *bottom = new QPushButton(QStringLiteral("Bottom"));
		v->addWidget(bottom);
		win.show();
		win.resize(GridMetrics::cells(30, 14));
		QCoreApplication::processEvents();
		InputRouter r(&win);
		Compositor c(&win, &r);
		bottom->setFocus();
		QCoreApplication::processEvents();

		QMenu menu(&win);
		menu.addAction(QStringLiteral("Cut"));
		menu.addAction(QStringLiteral("Copy"));
		menu.popup(QPoint(15 * cw, 5 * ch));
		QCoreApplication::processEvents();
		CellBuffer b(30, 14);
		c.compose(b);
		const auto lines = b.to_text().split(QLatin1Char('\n'));
		int row5 = -1, cut = -1;
		for (int i = 0; i < lines.size(); ++i) {
			if (lines.at(i).contains(QStringLiteral("row5"))) row5 = i;
			if (lines.at(i).contains(QStringLiteral("Cut"))) cut = i;
		}
		printf("info: over an unscrolled root, 'row5' is on frame row %d and"
		       " the menu's first item on %d\n", row5, cut);
		CHECK(b.to_text().contains(QStringLiteral("row0"))
		      && row5 == 5 && cut == 6,
		      "and a popup over a root that has not scrolled stays exactly "
		      "where it was opened");
		menu.close();
		QCoreApplication::processEvents();
		GridGuard::reset();
	}

	// ------------------------------------------------- the title (section 11)
	//
	// A terminal shows a title where a desktop shows a title bar, and an
	// unmodified Qt application already sets one -- so this is wiring rather
	// than an interface an application has to learn.
	{
		// NullBackend's own recorder, not a private one made for the check.
		// A harness accessor a test declines to use is an accessor with no
		// caller, which is the defect this section was written to close.
		// The COUNT matters as much as the title: a keeper that re-sent on
		// every event would satisfy every assertion below and put an escape
		// sequence on the wire for each keystroke.
		NullBackend b;
		QWidget win;
		win.setWindowTitle(QStringLiteral("Editor -- untitled"));
		{
			TitleKeeper keeper(win, b);
			// The title the window already had. An application sets it while
			// building the window, which is before exec() and therefore
			// before any change event exists to observe.
			CHECK(b.title_count() == 1
			      && b.last_title() == QStringLiteral("Editor -- untitled"),
			      "a window's existing title reaches the backend when the "
			      "keeper is installed");

			win.setWindowTitle(QStringLiteral("Editor -- notes.txt"));
			QCoreApplication::processEvents();
			CHECK(b.title_count() == 2
			      && b.last_title() == QStringLiteral("Editor -- notes.txt"),
			      "and a later change reaches it too");

			// Nothing else does. A widget sees a great many events and only
			// one of them is a title change; a filter that answered to more
			// would re-send on every repaint.
			const int before = b.title_count();
			win.resize(win.width() + 1, win.height() + 1);
			win.setToolTip(QStringLiteral("not a title"));
			QCoreApplication::processEvents();
			CHECK(b.title_count() == before,
			      "and nothing else the window does sends a title");

			// The window you are IN, which a terminal has one title for
			// and a window manager would take from the active window.
			// Measured before the keeper learned to follow: switching to
			// the second window left the terminal saying
			// "Editor -- notes.txt", so a tabbed terminal named the window
			// nobody was looking at.
			QWidget two;
			two.setWindowTitle(QStringLiteral("Log -- live"));
			two.setAttribute(Qt::WA_DontShowOnScreen);
			two.resize(GridMetrics::cells(10, 2));
			two.show();
			QCoreApplication::processEvents();
			Qtty::set_current_window(&two);
			QCoreApplication::processEvents();
			CHECK(b.last_title() == QStringLiteral("Log -- live"),
			      "the terminal takes its title from the window switched to");

			// And keeps taking it from there. A rename of the window you are
			// in is the ordinary case -- an editor opening a file -- and it
			// arrives through a filter that has to have MOVED to reach it.
			two.setWindowTitle(QStringLiteral("Log -- rotated"));
			QCoreApplication::processEvents();
			CHECK(b.last_title() == QStringLiteral("Log -- rotated"),
			      "and from that window's later renames");

			// The other half: the window left behind renames itself and the
			// terminal says nothing. A keeper that answered to any window's
			// rename would pass the two checks above and fail this one.
			//
			// NO SINGLE-LINE SABOTAGE REDDENS THIS ONE, and that is worth
			// knowing rather than discovering. Two mechanisms hold it and
			// either alone is enough: the filter MOVES off the old window,
			// so its rename never reaches the filter, and the filter's
			// GUARD rejects an event from anything but the window being
			// followed. Both were sabotaged separately and this check
			// stayed green both times; breaking the pair together fails it,
			// measured. So it has no entry in sabotage.toml -- an entry
			// that cannot redden its check is worse than none, because it
			// reads as cover.
			//
			// evidence.md names the shape: a guard shipped as two
			// conditions each independently saving the reported case, where
			// each one's sabotage stays green because the other covers it.
			const int before_quiet = b.title_count();
			win.setWindowTitle(QStringLiteral("Editor -- other.txt"));
			QCoreApplication::processEvents();
			CHECK(b.title_count() == before_quiet
			      && b.last_title() == QStringLiteral("Log -- rotated"),
			      "while the window left behind renames itself unheard");

			// Two windows with one name -- a document open twice -- is a
			// switch that changes nothing, and nothing is what should go on
			// the wire.
			QWidget same;
			same.setWindowTitle(QStringLiteral("Log -- rotated"));
			same.setAttribute(Qt::WA_DontShowOnScreen);
			same.resize(GridMetrics::cells(10, 2));
			same.show();
			QCoreApplication::processEvents();
			const int before_same = b.title_count();
			Qtty::set_current_window(&same);
			QCoreApplication::processEvents();
			CHECK(b.title_count() == before_same,
			      "and switching to a window with the same name sends no "
			      "second copy of it");

			// CLOSING the window you are in, which is the other way the
			// current window changes and the one that carried nothing.
			// compose() picks a new one when the old has gone, and that
			// pick used to assign the global directly: measured, the
			// terminal went on naming a window that no longer existed.
			//
			// A compositor is needed because the pick happens inside
			// compose() -- set_current_window() is the route that was
			// already right, and asserting on it would prove nothing here.
			{
				InputRouter cr(&win);
				Compositor cc(&win, &cr);
				auto *doomed = new QWidget;
				doomed->setAttribute(Qt::WA_DontShowOnScreen);
				doomed->setWindowTitle(QStringLiteral("Doomed"));
				doomed->resize(GridMetrics::cells(20, 3));
				doomed->show();
				QCoreApplication::processEvents();
				Qtty::set_current_window(doomed);
				QCoreApplication::processEvents();
				CHECK(b.last_title() == QStringLiteral("Doomed"),
				      "the control: the terminal is named for the window "
				      "about to be closed");

				delete doomed;             // as an application closes one
				QCoreApplication::processEvents();
				CellBuffer after(20, 4);
				cc.compose(after);
				CHECK(b.last_title() != QStringLiteral("Doomed")
				      && Qtty::current_window()
				      && b.last_title()
				         == Qtty::current_window()->windowTitle(),
				      "and closing it moves the terminal's name to whichever "
				      "window is drawn instead, rather than leaving it on one "
				      "that no longer exists");
			}

			Qtty::set_current_window(&win);
			same.hide();
			two.hide();
			QCoreApplication::processEvents();
		}
		// The event filter is removed with the keeper. A destroyed filter
		// that is still installed is a dangling pointer Qt will call, and
		// this is the arrangement in exec(): both live on the stack, and
		// the order they are destroyed in is the compiler's.
		const int after_death = b.title_count();
		win.setWindowTitle(QStringLiteral("gone"));
		QCoreApplication::processEvents();
		CHECK(b.title_count() == after_death,
		      "and a destroyed keeper is no longer listening");

		// A backend that cannot set a title is a normal thing rather than a
		// broken one, which is why ITerminalBackend::set_title is defaulted
		// rather than pure -- every backend outside this tree would stop
		// compiling if it were. NullBackend overrides it to record, so the
		// DEFAULT needs a backend that does not: this one implements the
		// four pure methods and nothing else, which is exactly what an
		// adopter's minimal backend looks like.
		struct BareBackend : ITerminalBackend {
			Capabilities capabilities() const override { return {}; }
			QSize size() const override { return {80, 24}; }
			void present(const CellBuffer &, const QRegion &) override {}
			void set_cursor(std::optional<QPoint>, CursorShape) override {}
			void set_event_sink(ITerminalEventSink *) override {}
			void suspend() override {}
			void resume() override {}
		};
		BareBackend bare;
		QWidget other;
		other.setWindowTitle(QStringLiteral("ignored"));
		TitleKeeper quiet(other, bare);       // must compile, and do nothing
		CHECK(!bare.capabilities().title,
		      "a backend that implements no title support still compiles, "
		      "takes one without complaint, and says it cannot show it");
	}

	// ----------------------------- the document-window idiom (section 11)
	//
	// setWindowTitle("notes.txt[*]") with setWindowModified() is how every
	// Qt document window says "unsaved", and BOTH halves of it were broken
	// here -- on screen every second such a program ran. See 8.230.
	//
	// The expected strings below are not this reimplementation's output
	// read back. They were taken from Qt ITSELF, by giving a shown widget
	// each caption and reading the resolved one out of
	// QWindow::title() -- 44 cases over both modified states, 0
	// disagreements, and the oracle shown able to disagree by deleting the
	// collapse clause from the copy under test (18 DIFFs). Freezing this
	// implementation's own answers would have been one witness twice.
	{
		NullBackend b;
		QWidget win;
		win.setWindowTitle(QStringLiteral("notes.txt[*]"));
		TitleKeeper keeper(win, b);

		// The placeholder is Qt's, not the user's, and a terminal tab has
		// no business showing it. Measured before the fix: windowTitle()
		// answers the caption as SET, so "notes.txt[*]" went out whole and
		// the sanitiser kept every byte of it.
		CHECK(b.title_count() == 1
		      && b.last_title() == QStringLiteral("notes.txt"),
		      "an unmodified document window puts no placeholder on the "
		      "terminal");

		// The half that was inert. No WindowTitleChange is sent for this
		// -- measured, the count stays at one -- so a keeper watching only
		// that event never learned the document had been edited.
		win.setWindowModified(true);
		QCoreApplication::processEvents();
		CHECK(b.title_count() == 2
		      && b.last_title() == QStringLiteral("notes.txt*"),
		      "and marking it modified reaches the terminal as an asterisk");

		// BOTH directions, which is the check a fix that only resolved the
		// placeholder would fail: it would satisfy the two above by
		// reading the flag at install time and never hear it move.
		win.setWindowModified(false);
		QCoreApplication::processEvents();
		CHECK(b.title_count() == 3
		      && b.last_title() == QStringLiteral("notes.txt"),
		      "and saving it takes the asterisk away again");

		// A PRECONDITION CONTROL on Qt, not on this library, and it has no
		// sabotage entry because nothing in this tree can redden it. What
		// it pins is the reading of the two checks above: the caption is
		// untouched through all three publications, so what moved the
		// terminal was the modified flag and not a changed title. Without
		// it, a reader could take those two for the WindowTitleChange
		// route working and the inert half still inert.
		CHECK(win.windowTitle() == QStringLiteral("notes.txt[*]"),
		      "with the application's own caption untouched throughout");
	}

	// The escape, and the clause a reimplementation is likeliest to get
	// wrong. Qt's rule counts each RUN of consecutive "[*]": an odd run
	// spends its last one as the placeholder, and "[*][*]" then collapses
	// to a literal "[*]". So a doubled placeholder is how an application
	// writes a title that really does contain those three characters --
	// and the modified flag becomes invisible in it, correctly.
	{
		NullBackend b;
		QWidget win;
		win.setWindowTitle(QStringLiteral("log[*][*]"));
		TitleKeeper keeper(win, b);
		const QString unmodified = b.last_title();
		win.setWindowModified(true);
		QCoreApplication::processEvents();
		CHECK(unmodified == QStringLiteral("log[*]")
		      && b.last_title() == QStringLiteral("log[*]")
		      && b.title_count() == 1,
		      "a doubled placeholder is one literal [*] and takes no "
		      "asterisk in either state");

		// An ODD run of three: two collapse to a literal and the third is
		// spent. A port that tested "contains [*]" rather than counting
		// the run gets this one wrong in both states.
		//
		// A DIFFERENT stem from the window above, on purpose. publish()
		// drops a title equal to the one already sent, so reusing "log"
		// here would let this check pass on the previous window's
		// publication -- right by coincidence, and it would go on passing
		// with the follow wiring cut out entirely.
		QWidget three;
		three.setWindowTitle(QStringLiteral("run[*][*][*]"));
		Qtty::set_current_window(&three);
		QCoreApplication::processEvents();
		const QString odd_clean = b.last_title();
		three.setWindowModified(true);
		QCoreApplication::processEvents();
		CHECK(odd_clean == QStringLiteral("run[*]")
		      && b.last_title() == QStringLiteral("run[*]*"),
		      "a run of three spends its last one and collapses the pair");

		// "[[*]]" is a placeholder inside literal brackets, which is NOT
		// the doubled form and does not behave like it.
		QWidget nested;
		nested.setWindowTitle(QStringLiteral("[[*]]"));
		Qtty::set_current_window(&nested);
		QCoreApplication::processEvents();
		const QString nested_clean = b.last_title();
		nested.setWindowModified(true);
		QCoreApplication::processEvents();
		CHECK(nested_clean == QStringLiteral("[]")
		      && b.last_title() == QStringLiteral("[*]"),
		      "and a placeholder inside brackets leaves the brackets");
		Qtty::set_current_window(&win);
		QCoreApplication::processEvents();
	}

	// THE CONTROL, and the section is worth nothing without it: a fix that
	// mangles ordinary titles passes every check above. Most windows carry
	// no placeholder at all and must reach the terminal byte for byte.
	{
		NullBackend b;
		QWidget win;
		win.setWindowTitle(QStringLiteral("Editor -- plain.txt"));
		TitleKeeper keeper(win, b);
		CHECK(b.title_count() == 1
		      && b.last_title() == QStringLiteral("Editor -- plain.txt"),
		      "a title with no placeholder reaches the terminal unchanged");

		// And costs nothing when the flag moves. Qt sends ModifiedChange
		// either way and warns that there is nowhere to put the mark; the
		// resolved caption is the string already on the wire, so publish()
		// drops it. Without this, a keeper could re-send the same title on
		// every edit an application makes.
		win.setWindowModified(true);
		win.setWindowModified(false);
		QCoreApplication::processEvents();
		CHECK(b.title_count() == 1,
		      "and the modified flag puts nothing on the wire when the "
		      "title has nowhere to show it");
	}

	// setWindowFilePath() is the third spelling of the idiom, and this is
	// the half of it that works. Qt's windowTitle() falls back to the file
	// name with "[*]" appended when no caption was set -- measured,
	// setWindowFilePath("/tmp/report.md") makes windowTitle() answer
	// "report.md[*]" -- so resolving the placeholder is all it needs.
	//
	// NOT IN SCOPE, and deliberately: a LATER setWindowFilePath() sends no
	// event of any kind. Measured, zero WindowTitleChange and zero
	// ModifiedChange, because Qt's non-macOS path calls
	// setWindowTitle_helper() straight through. Hearing it would mean
	// polling or an application-wide filter, which is the cost this class
	// exists to avoid. 8.230 records it as open.
	{
		NullBackend b;
		QWidget win;
		win.setWindowFilePath(QStringLiteral("/tmp/report.md"));
		TitleKeeper keeper(win, b);
		CHECK(b.title_count() == 1
		      && b.last_title() == QStringLiteral("report.md"),
		      "a window named by its file path reaches the terminal with "
		      "the placeholder Qt appended already resolved");
	}

	// ------------------------------------ the cursor reaches the backend
	//
	// `NullBackend::cursor()` is a shipped harness accessor that no line of
	// this project had ever called -- the 8.41 shape found by a
	// caller-grep rather than by reading, and the third instance of it.
	// Nothing had confirmed the harness reports the cursor at all.
	{
		QWidget win;
		win.resize(20 * cw, 4 * ch);
		auto *edit = new QLineEdit(&win);
		edit->setGeometry(0, 0, 10 * cw, ch);
		edit->setText(QStringLiteral("ab"));
		edit->setFocus();
		QCoreApplication::processEvents();

		NullBackend b;
		Compositor comp(&win, nullptr);
		FrameScheduler sched(&b, &comp, &win);
		sched.render_now();
		const auto seen = b.cursor();
		const CursorShape seen_shape = b.cursor_shape();
		// Against the caret's own column, not a literal: what matters is
		// that the backend was told where the caret IS, and a pinned
		// number would be asserting on the line edit's insets instead.
		CHECK(seen.has_value() && seen == comp.cursor_cell()
		      && seen_shape != CursorShape::Hidden,
		      "a rendered frame tells the backend where the cursor is, and "
		      "the harness backend reports it back");

		// And the other half, which is what CursorShape::Hidden is for: a
		// window with nothing to type into must not leave a caret behind
		// on the terminal.
		edit->hide();
		win.setFocus();
		QCoreApplication::processEvents();
		sched.render_now();
		CHECK(!b.cursor().has_value(),
		      "and a frame with nothing focused to type into hides it");
		// The SHAPE travels with the position, and the harness records it
		// now. Both halves matter to an application: where the caret is,
		// and whether the frame wanted one at all.
		CHECK(b.cursor_shape() == CursorShape::Hidden,
		      "and says the shape it was given, which for a frame with no "
		      "caret is Hidden rather than a shape at no position");
	}

	// ------------------------------- and the shape says which caret to draw
	//
	// The scheduler used to write the shape itself, as a literal:
	//
	//     backend_->set_cursor(comp_->cursor_cell(),
	//                          comp_->cursor_cell() ? CursorShape::Bar
	//                                               : CursorShape::Hidden);
	//
	// so qtty's only chooser could produce exactly two of the four values
	// CursorShape declares, and Block and Underline had no producer anywhere
	// in the tree. The check above passes against that code -- it asks only
	// that the shape is not Hidden -- which is what made this worth a check
	// of its own rather than a stronger assertion there.
	//
	// Asserted THROUGH the scheduler, not against Compositor's helper. A test
	// that called the shape function directly would agree with it by
	// construction and could not see the defect actually being closed, which
	// was that nothing consulted it: the whole fault was in the caller.
	//
	// A bar sits BETWEEN two characters and a block sits ON one, which is
	// the convention every terminal editor already follows -- so overwrite
	// mode is the thing the caret should follow, and it is a fact the
	// application has already given Qt rather than a new thing to ask it for.
	{
		QWidget win;
		win.resize(30 * cw, 6 * ch);
		auto *doc = new QPlainTextEdit(&win);
		doc->setGeometry(0, 0, 20 * cw, 4 * ch);
		doc->setPlainText(QStringLiteral("hello"));
		doc->setFocus();
		QCoreApplication::processEvents();

		NullBackend b;
		Compositor comp(&win, nullptr);
		FrameScheduler sched(&b, &comp, &win);

		// Inserting: the default, and the case every other focused widget
		// falls into as well.
		doc->setOverwriteMode(false);
		QCoreApplication::processEvents();
		sched.render_now();
		const CursorShape inserting = b.cursor_shape();

		// Overwriting: the same widget, the same frame, one property
		// different. Choosing the fixture this way is what makes the pair
		// mean something -- two different widgets could differ for any
		// reason, while one widget toggled can only differ for this one.
		doc->setOverwriteMode(true);
		QCoreApplication::processEvents();
		sched.render_now();
		const CursorShape overwriting = b.cursor_shape();

		CHECK(inserting == CursorShape::Bar,
		      "a text editor that inserts asks for a bar, which sits "
		      "between the characters where the next one will go");
		CHECK(overwriting == CursorShape::Block,
		      "and the same editor in overwrite mode asks for a block, "
		      "which sits on the character about to be replaced");
	}

	// THE CONTROL, and it is the reason the pair above is not enough on its
	// own: a widget with no overwrite mode at all must keep the bar. Without
	// this, a compositor that answered Block for everything focused would
	// pass the overwrite half and fail nothing -- and QLineEdit is where that
	// would be seen first, being the widget almost every form is made of.
	{
		QWidget win;
		win.resize(20 * cw, 4 * ch);
		auto *edit = new QLineEdit(&win);
		edit->setGeometry(0, 0, 10 * cw, ch);
		edit->setText(QStringLiteral("ab"));
		edit->setFocus();
		QCoreApplication::processEvents();

		NullBackend b;
		Compositor comp(&win, nullptr);
		FrameScheduler sched(&b, &comp, &win);
		sched.render_now();
		CHECK(b.cursor_shape() == CursorShape::Bar,
		      "a focused line edit, which has no overwrite mode to read, "
		      "keeps the bar");
	}

	// CursorShape::Underline has a consumer and no producer, and after
	// 8.250 that is the ANSWER rather than the gap 8.249 filed it as.
	//
	// What shape_for() can see is one property: overwriteMode(), which has
	// two values and already has two shapes. Hidden is the third state --
	// no focus widget, or a caret off the grid -- so every condition qtty
	// can read is spoken for, and an underline would need a fourth
	// condition invented for it. The one candidate anybody reaches for is
	// read-only, and project.md's section 0b already records that marking
	// read-only "needs vocabulary" and is an open scope question; answering it
	// by choosing a caret shape would be settling that question sideways,
	// in the one place nobody would look for the decision. The other
	// candidate -- letting the application ask for a shape -- shape_for()'s
	// own comment refuses, because it would be a second way to say what
	// overwriteMode() already says and two of them drift.
	//
	// So Underline is not dead: it is a value the PUBLIC interface admits,
	// ITerminalBackend::set_cursor() takes it, and AnsiBackend encodes it
	// as ESC[4 q for an application driving its own frame loop -- which
	// suite_backend checks on the wire. What has no producer is qtty's own
	// chooser, deliberately.
	//
	// The population is asserted rather than the absence. "No underline"
	// alone passes for a shape_for() that had stopped answering at all, so
	// the check also demands that both shapes it IS supposed to produce
	// appear, over a list that includes the read-only case on all three
	// widget kinds the chooser names.
	//
	// THROUGH the scheduler, for the reason the block above states: the
	// helper is private, and a check that reached it would agree with it by
	// construction and say nothing about what the caller does with it.
	//
	// WHAT THIS CANNOT SEE, measured by sabotaging it: a producer keyed on
	// READ-ONLY. Qt reports no cursor rectangle for a read-only editor, so
	// the compositor never asks for a shape and the caret is Hidden -- three
	// of the nine states below are read-only and all three come back Hidden.
	// The first sabotage written for this check made a read-only widget ask
	// for an underline and the check stayed green, which is the harness
	// doing its job. The entry in the spec is the fallthrough instead, which
	// is a state this does reach. The read-only states stay in the list
	// because they are what makes the four Hidden legible, not because this
	// check discriminates over them.
	{
		QWidget win;
		win.resize(40 * cw, 12 * ch);
		auto *line = new QLineEdit(&win);
		line->setGeometry(0, 0, 20 * cw, ch);
		line->setText(QStringLiteral("ab"));
		auto *line_ro = new QLineEdit(&win);
		line_ro->setGeometry(0, ch, 20 * cw, ch);
		line_ro->setText(QStringLiteral("ab"));
		line_ro->setReadOnly(true);
		auto *doc = new QTextEdit(&win);
		doc->setGeometry(0, 2 * ch, 20 * cw, 3 * ch);
		doc->setPlainText(QStringLiteral("hello"));
		auto *doc_ro = new QTextEdit(&win);
		doc_ro->setGeometry(0, 5 * ch, 20 * cw, 3 * ch);
		doc_ro->setPlainText(QStringLiteral("hello"));
		doc_ro->setReadOnly(true);
		auto *flat = new QPlainTextEdit(&win);
		flat->setGeometry(0, 8 * ch, 20 * cw, 3 * ch);
		flat->setPlainText(QStringLiteral("hello"));
		auto *button = new QPushButton(QStringLiteral("go"), &win);
		button->setGeometry(0, 11 * ch, 8 * cw, ch);
		QCoreApplication::processEvents();

		NullBackend b;
		Compositor comp(&win, nullptr);
		FrameScheduler sched(&b, &comp, &win);

		int bars = 0, blocks = 0, hidden = 0, underlines = 0;
		const auto focus_and_render = [&](QWidget *w, bool overwrite) {
			if (auto *te = qobject_cast<QTextEdit *>(w))
				te->setOverwriteMode(overwrite);
			if (auto *pe = qobject_cast<QPlainTextEdit *>(w))
				pe->setOverwriteMode(overwrite);
			w->setFocus();
			QCoreApplication::processEvents();
			sched.render_now();
			switch (b.cursor_shape()) {
			case CursorShape::Bar:       ++bars; break;
			case CursorShape::Block:     ++blocks; break;
			case CursorShape::Hidden:    ++hidden; break;
			case CursorShape::Underline: ++underlines; break;
			}
		};
		focus_and_render(line, false);
		focus_and_render(line_ro, false);
		focus_and_render(doc, false);
		focus_and_render(doc, true);
		focus_and_render(doc_ro, false);
		focus_and_render(doc_ro, true);
		focus_and_render(flat, false);
		focus_and_render(flat, true);
		focus_and_render(button, false);
		printf("info: nine focused states -- %d bar, %d block, %d hidden,"
		       " %d underline\n", bars, blocks, hidden, underlines);
		CHECK(underlines == 0 && bars > 0 && blocks > 0,
		      "no widget state qtty can read asks for an underline caret, "
		      "and the two it does produce are both reachable");
	}

	// ------------------------------------- the width capability is absorbed
	//
	// The suite_cells checks prove the width table obeys the flag. They would
	// pass just as loudly if nothing ever read the BACKEND's answer, which is
	// the state the field was in: declared, documented in cell.h, set by
	// AnsiBackend, and consulted by no line in the tree.
	{
		struct NarrowTerminal : NullBackend {
			using NullBackend::NullBackend;
			Capabilities capabilities() const override {
				Capabilities c;
				c.unicode_wide = false;      // a terminal that will not
				return c;                    // advance two columns
			}
		};
		QWidget win;
		win.resize(20 * cw, 4 * ch);
		Compositor comp(&win, nullptr);
		{
			NarrowTerminal narrow;
			FrameScheduler sched(&narrow, &comp, &win);
			CHECK(!wide_clusters(),
			      "a backend reporting no wide-cluster support turns the "
			      "width table off when it takes the terminal");
		}
		{
			NullBackend ordinary;            // reports the default, true
			FrameScheduler sched(&ordinary, &comp, &win);
			CHECK(wide_clusters(),
			      "and an ordinary backend turns it back on");
		}
	}

	// ---- a link an application offers (8.236) ------------------------------
	//
	// QDesktopServices::openUrl() is the standard spelling -- a Help ->
	// Website action, an About box, QLabel::linkActivated -- and under the
	// offscreen platform prepare_environment() pins it returns false and
	// warns. The warning goes into the deferred buffer, so before setup()
	// registered a handler the user pressed Enter on a link, nothing on the
	// screen changed, and the explanation arrived at the shell prompt after
	// the program had exited.
	{
		const QString link = QStringLiteral("https://qtty.invalid/page");
		QClipboard *const board = QGuiApplication::clipboard();
		board->setText(QStringLiteral("something else"));

		// The VISIBLE message boxes, which is the population every check
		// below counts. Visibility rather than existence, because a box
		// dismissed with WA_DeleteOnClose is hidden at once and deleted on
		// the next turn -- counting existence would report a box that is
		// gone from the screen.
		const auto boxes = [] {
			QVector<QMessageBox *> out;
			for (QWidget *w : QApplication::topLevelWidgets())
				if (auto *b = qobject_cast<QMessageBox *>(w))
					if (b->isVisible()) out.append(b);
			return out;
		};
		CHECK(boxes().isEmpty(),
		      "no message box is up before a link is opened, so counting "
		      "them below discriminates rather than finding one already "
		      "there");

		const bool accepted = QDesktopServices::openUrl(QUrl(link));
		// Read with NOTHING processed in between. This is the whole of the
		// queuing check: a handler that put its dialog up synchronously
		// would already have one here.
		const QVector<QMessageBox *> at_once = boxes();
		const QString copied = board->text();
		QCoreApplication::processEvents();
		const QVector<QMessageBox *> after = boxes();

		CHECK(accepted,
		      "an application's QDesktopServices::openUrl() is accepted, "
		      "where the platform Qt is running on refuses it");
		CHECK(copied == link,
		      "and the link goes on the clipboard, which is the one "
		      "mechanism here that is still right when the program is "
		      "remote -- the terminal emulator does the write");
		CHECK(at_once.isEmpty() && after.size() == 1,
		      "the handler RETURNS before the dialog exists -- no box the "
		      "instant openUrl() returned, one on the next turn of the "
		      "loop -- because openUrl() promises an immediate return and "
		      "a nested modal loop inside the handler would break it");

		QString drawn;
		if (after.size() == 1) {
			QMessageBox *const box = after.first();
			CellBuffer b((box->width() + cw - 1) / cw,
			             (box->height() + ch - 1) / ch);
			render_once(*box, b);
			for (int y = 0; y < b.rows(); ++y)
				for (int x = 0; x < b.cols(); ++x) drawn += b.at(x, y).ch;
		}
		CHECK(drawn.contains(link),
		      "and the dialog NAMES the link, drawn in cells -- a box "
		      "saying only that something was copied would leave the user "
		      "guessing what");

		// Enter and Escape dismiss it. An ordinary QMessageBox is supposed
		// to give both away free, which is why it was chosen -- and a
		// runtime where no window ever activates is exactly the sort of
		// place a free thing stops being free, so it is asserted here
		// rather than assumed. Through the ROUTER, because that is the
		// road a terminal key takes to a widget.
		QWidget host;
		host.setAttribute(Qt::WA_DontShowOnScreen);
		host.resize(GridMetrics::cells(40, 12));
		host.show();
		QCoreApplication::processEvents();
		InputRouter router(&host);

		const bool up_before_escape = boxes().size() == 1;
		router.on_key({Qt::Key_Escape, QString(), false, false, false});
		QCoreApplication::processEvents();
		CHECK(up_before_escape && boxes().isEmpty(),
		      "Escape dismisses the link dialog");

		QDesktopServices::openUrl(QUrl(link));
		QCoreApplication::processEvents();
		const bool up_before_enter = boxes().size() == 1;
		router.on_key({Qt::Key_Return, QString(), false, false, false});
		QCoreApplication::processEvents();
		CHECK(up_before_enter && boxes().isEmpty(),
		      "and Enter dismisses it too, so a keyboard-only user is not "
		      "left with a box they cannot close");

		// A LINK LONGER THAN THE TERMINAL, which is the case that made the
		// box unusable before it was folded: QMessageBox hands one line to
		// a QLabel, a QLabel word-wraps and a URL is one word, so the
		// window came out 1115 pixels -- 111 cells against an 80-column
		// terminal, with the rest of it clipped. Measured by GridGuard
		// printing the geometry; nothing else in the tree would have said
		// anything, the box being correct on a desktop.
		const QString long_link = QStringLiteral("https://qtty.invalid/")
		                          + QString(300, QLatin1Char('a'));
		QDesktopServices::openUrl(QUrl(long_link));
		QCoreApplication::processEvents();
		const QVector<QMessageBox *> wide = boxes();
		const int box_cells = wide.isEmpty() ? -1
		                      : (wide.first()->width() + cw - 1) / cw;
		const auto widest_line = [](const QVector<QMessageBox *> &bs) {
			int n = 0;
			if (!bs.isEmpty())
				for (const QString &ln :
				     bs.first()->text().split(QLatin1Char('\n')))
					n = qMax(n, text_cells(ln));
			return n;
		};
		const int widest_ascii = widest_line(wide);
		CHECK(board->text() == long_link && box_cells > 0 && box_cells <= 80,
		      "a link longer than the terminal is copied whole and folded "
		      "to fit the screen, rather than making a dialog wider than "
		      "the terminal it is drawn on");
		if (!wide.isEmpty()) wide.first()->close();
		QCoreApplication::processEvents();

		// ONE THAT IS ENCODED, copied so and not as it reads: decoded it was
		// two words and a letter no link may hold.
		const QByteArray coded("https://qtty.invalid/my%20report%20%C3%A5.pdf?q=a%26b");
		QDesktopServices::openUrl(QUrl::fromEncoded(coded));
		QCoreApplication::processEvents();
		const QVector<QMessageBox *> coded_box = boxes();
		CHECK(board->text() == QString::fromLatin1(coded),
		      "a link with a space and a letter of another alphabet is copied"
		      " percent-encoded, as a browser takes it");
		CHECK(coded_box.size() == 1
		      && coded_box.first()->text().contains(
		             QString::fromUtf8("/my%20report%20\xc3\xa5.pdf")),
		      "and shown with its letters to be read, still one word");
		if (!coded_box.isEmpty()) coded_box.first()->close();
		QCoreApplication::processEvents();

		// AND A LINK THAT IS NOT ASCII, which the fold measured in code
		// units. The comment on message_columns() says "in characters" and
		// records the incident this is the other half of -- a box wider
		// than the terminal it is drawn on -- and a character is a cell
		// only while the text is ASCII. QUrl::toString() answers
		// PrettyDecoded, so a path with CJK in it arrives here as CJK
		// rather than as percent-encoding.
		QString cjk_path;
		for (int k = 0; k < 150; ++k) cjk_path += QChar(0x4fdd + (k % 8));
		const QString wide_link = QStringLiteral("https://qtty.invalid/")
		                        + cjk_path;
		QDesktopServices::openUrl(QUrl(wide_link));
		QCoreApplication::processEvents();
		const QVector<QMessageBox *> cjk_box = boxes();
		const int cjk_cells = cjk_box.isEmpty() ? -1
		                      : (cjk_box.first()->width() + cw - 1) / cw;
		const int widest_cjk = widest_line(cjk_box);
		printf("info: the widest folded line is %d cell(s) for 300 ascii"
		       " characters and %d for 150 CJK ones; the CJK box is %d"
		       " cell(s) wide\n", widest_ascii, widest_cjk, cjk_cells);
		// ASSERTED AGAINST THE ASCII CASE rather than against a column
		// count, because the budget is message_columns()' and restating it
		// here would be this check doing the library's arithmetic again.
		// Both links go through the same budget, so a fold that counts
		// cells gives them the same widest line and one that counts code
		// units gives the CJK one twice as many -- measured, 140 against
		// 70 before this was fixed.
		CHECK(widest_ascii > 0 && widest_cjk == widest_ascii,
		      "and a link whose characters are two cells wide folds to the"
		      " same budget, the fold counting cells rather than code"
		      " units");
		// WHAT THE FOLD CANNOT FIX, recorded rather than asserted: the box
		// is 50 cells and the folded line is 70, because QMessageBox sizes
		// itself from Qt's font metrics and the font's advance for a wide
		// glyph is not two cells. grid_font_problem() probes
		// `MilW@#0oX|._`, which is all narrow Latin, and never asks what a
		// wide glyph advances by -- so a box sized by Qt is too narrow for
		// text a terminal renders at two cells a character. That is a
		// question about what font the grid requires and is section 0b's,
		// not this check's.
		if (!cjk_box.isEmpty()) cjk_box.first()->close();
		QCoreApplication::processEvents();

		// THE ESCAPE HATCH, and it is checked DURING A RUN on purpose.
		//
		// That an application's handler registered after setup() wins is
		// Qt's own last-registration-wins, so a check made outside a run
		// would pass against a library that had never registered anything
		// -- and would go on passing if qtty took the scheme back when
		// exec() started. Opening the link from inside exec() is what
		// pins the ordering claim rather than Qt's behaviour: the
		// application registers, the run starts, and the application's
		// handler is still the one that gets the link.
		AppUrlHandler own;
		QDesktopServices::setUrlHandler(QStringLiteral("https"), &own,
		                                "handle");
		{
			NullBackend backend(QSize(40, 12));
			QWidget win;
			auto *v = new QVBoxLayout(&win);
			v->setContentsMargins(0, 0, 0, 0);
			v->addWidget(new QLabel(QStringLiteral("under"), &win));
			v->addStretch();
			bool asked = false;
			// Repeating rather than singleShot(0), for the reason the
			// blocks above give: a zero timer fires before there is a
			// loop to quit.
			QTimer opener;
			opener.setInterval(10);
			QObject::connect(&opener, &QTimer::timeout, [&] {
				if (!asked) {
					asked = true;
					QDesktopServices::openUrl(QUrl(link));
					return;              // let a turn pass for a box
				}
				QCoreApplication::quit();
			});
			opener.start();
			exec(*qApp, win, backend);
			opener.stop();
		}
		QCoreApplication::processEvents();
		CHECK(own.count == 1 && own.seen.toString() == link
		      && boxes().isEmpty(),
		      "an application's own setUrlHandler() registered after "
		      "setup() keeps the scheme through a run -- its handler got "
		      "the link, and qtty's put up no box");

		// qtty's handler back, because Qt keeps one per scheme and the
		// check above replaced it. Nothing else in the suite opens a URL
		// today, which is exactly why leaving it broken would be
		// invisible.
		install_url_handlers();

		// SCOPE, asserted through qtty's OWN side effects rather than
		// through what openUrl() returns -- and the xcb arm of
		// `make test-platforms` is what taught this fixture the
		// difference, which is the whole argument for that arm existing.
		//
		// The first version read `!openUrl("mailto:...")`. That is a
		// claim about the PLATFORM, not about qtty: the offscreen
		// platform this suite normally runs under cannot open anything
		// and answers false, while a real one can and answers true. It
		// passed everywhere the suite is usually run and failed the
		// moment anybody ran it under xcb. The claim being made is that
		// qtty's registration is scoped to http and https; whether the
		// desktop underneath could have opened a mailto: is no part of
		// it.
		//
		// The polarity is the smaller half. The old version let the call
		// REACH the platform, and under xcb it does what it says:
		// measured with a standalone program under Xvfb, `openUrl` on a
		// mailto: URL ran `xdg-open`, which launched **mutt** -- found
		// orphaned to init and still running five minutes later, with
		// the program that started it long gone. A check that launches a
		// mail client nothing reaps is worse than a check that is
		// occasionally wrong.
		//
		// So the call is intercepted before it can get out. An
		// application's own handler for the scheme proves the same thing
		// better: it runs, and qtty's does not -- no box, and the
		// clipboard qtty's handler would have written is untouched.
		{
			AppUrlHandler mail;
			QDesktopServices::setUrlHandler(QStringLiteral("mailto"),
			                                &mail, "handle");
			board->setText(QStringLiteral("not qtty's doing"));
			const QUrl to(QStringLiteral("mailto:someone@qtty.invalid"));
			const bool took = QDesktopServices::openUrl(to);
			QCoreApplication::processEvents();
			QDesktopServices::unsetUrlHandler(QStringLiteral("mailto"));
			CHECK(took && mail.count == 1 && mail.seen == to
			      && boxes().isEmpty()
			      && board->text() == QStringLiteral("not qtty's doing"),
			      "a scheme qtty does not claim is left to the "
			      "application: its handler got the link, qtty's put up "
			      "no box and wrote no clipboard");
		}

		board->setText(QString());
		host.hide();
		QCoreApplication::processEvents();
		// The off-grid geometries this fixture made on purpose, disowned
		// the way the other fifty-nine in this suite are: a QMessageBox
		// shown with no compositor is not placed by one, and
		// Compositor::compose() is what snaps a top-level (GridSnap leaves
		// windows alone, and says why).
		GridGuard::reset();
	}

	// ------------------------------------- the terminal's bell (8.239)
	//
	// QApplication::beep() reaches QPlatformIntegration::beep(), whose base
	// implementation is an empty function the offscreen plugin does not
	// override, and QApplication::alert() reaches QWindow::alert(), which
	// returns at once when there is no platform window -- which under
	// Qt::WA_DontShowOnScreen there never is. So the bell is reached by name;
	// what is checked here is that the name works, that it is silent everywhere
	// it has no terminal to ring, and that Qt's two calls ring it in a program
	// that has included qtty/qapplication_beep.h, as the top of this file does.
	{
		NullBackend backend(QSize(30, 8));
		QWidget win;
		auto *label = new QLabel(QStringLiteral("bell"), &win);
		label->move(0, 0);

		// Outside a run, and FIRST, so the counter this reads is one nothing
		// has touched yet. It is the same "nothing was measured" state
		// capabilities() and terminal_cells() are checked in above: there is
		// no terminal qtty was given, and ringing the process's controlling
		// one anyway would be a write to a screen the library does not own.
		Qtty::bell();
		CHECK(backend.bell_count() == 0,
		      "Qtty::bell() before a run rings nothing, there being no"
		      " terminal the library was given");

		int rang_during = -1, rang_beep = -1, rang_here = -1, rang_away = -1;
		QTimer quitter;                       // repeating, per the note above
		quitter.setInterval(10);
		QObject::connect(&quitter, &QTimer::timeout, qApp, [&] {
			if (rang_during < 0) {
				Qtty::bell();
				rang_during = backend.bell_count();
				QApplication::beep();
				rang_beep = backend.bell_count();
				QApplication::alert(&win);
				rang_here = backend.bell_count();
				set_terminal_focused(false);
				QApplication::alert(&win);
				rang_away = backend.bell_count();
			}
			QCoreApplication::quit();
		});
		quitter.start();
		const int rc = exec(*qApp, win, backend);
		quitter.stop();

		CHECK(rc == 0 && rang_during == 1,
		      "Qtty::bell() during a run reaches the backend driving it,"
		      " exactly once per call");
		CHECK(rang_beep == 2,
		      "and so does QApplication::beep(), in a program that has"
		      " included qtty/qapplication_beep.h");
		CHECK(rang_here == 2 && rang_away == 3,
		      "and QApplication::alert(), while the terminal is not the one"
		      " being typed into and not while it is");
		// And stops again, for the reason the capabilities pointer is
		// cleared on the way out: a run that has ended is a claim about a
		// screen nobody owns.
		Qtty::bell();
		CHECK(backend.bell_count() == rang_away,
		      "and rings nothing after the run, the backend it reached"
		      " having stopped driving anything");
	}

	// The control that makes ITerminalBackend::bell() a decision rather than
	// an accident. This backend implements the pure virtuals and NOTHING
	// else, which is what an adopter's backend written before the bell
	// existed looks like -- and tool/consume-check builds against the
	// installed headers for the same reason. Were bell() pure, this would not
	// COMPILE, which is the half of the check no runner can print; what it
	// can print is that a run over such a backend survives a bell and does
	// nothing with it.
	{
		struct AdopterBackend : ITerminalBackend {
			Capabilities capabilities() const override { return {}; }
			QSize size() const override { return QSize(24, 6); }
			void present(const CellBuffer &, const QRegion &) override {
				++frames;
			}
			void set_cursor(std::optional<QPoint>, CursorShape) override {}
			void set_event_sink(ITerminalEventSink *) override {}
			void suspend() override {}
			void resume() override {}
			int frames = 0;
		};
		AdopterBackend backend;
		QWidget win;
		bool rang = false;
		QTimer quitter;
		quitter.setInterval(10);
		QObject::connect(&quitter, &QTimer::timeout, qApp, [&] {
			Qtty::bell();              // the inherited default, doing nothing
			rang = true;
			QCoreApplication::quit();
		});
		quitter.start();
		const int rc = exec(*qApp, win, backend);
		quitter.stop();
		CHECK(rc == 0 && rang && backend.frames > 0,
		      "a backend overriding nothing but the pure virtuals still"
		      " compiles and runs, a bell reaching its inherited default"
		      " and doing nothing");
	}

	// ---- a compositor and a scheduler that outlive their window ----------
	//
	// 8.237 MADE InputRouter::win_ A QPointer AND LEFT TWO MORE BEHIND.
	// exec() builds InputRouter, Compositor and FrameScheduler on three
	// consecutive lines over the same `&win`, all three keep it for as long
	// as they live, and none of them owns it -- the window is the CALLER's,
	// so Qt::WA_DeleteOnClose on it, or an application that owns a second
	// one, destroys it under all three while the loop is still running.
	//
	// The reason the earlier pass could not have found these is the shape of
	// its fixture rather than anything it failed to look at: the regression
	// in suite_router.cpp builds an InputRouter over the doomed window and
	// NOTHING ELSE. No compositor, no scheduler. A fixture is a claim about
	// the objects it builds, and that one was a claim about one of the
	// three, so the other two survived a pass that was about exactly their
	// defect.
	//
	// The three cases differ in what has to happen before the freed memory
	// is read, and the ORDER IS THE POINT:
	//
	//     InputRouter      a queued focus repair, posted from inside the
	//                      window's own destructor, delivered next pass
	//     Compositor       any UpdateRequest -> render_now() -> compose()
	//     FrameScheduler   nothing at all. idle_ is started in the
	//                      constructor at 100 ms and stopped by nobody, so
	//                      the tick after the delete reads the freed widget
	//                      on its own.
	//
	// processEvents(AllEvents, ms) CANNOT BE USED TO WAIT FOR THAT TICK: it
	// processes what is queued and returns as soon as the queue is empty,
	// whichever comes first, so it returns in well under a millisecond and
	// no timer has fired. A nested QEventLoop quit by a single-shot is what
	// actually lets wall-clock time pass.
	{
		const auto wait_ms = [](int ms) {
			QEventLoop loop;
			QTimer::singleShot(ms, &loop, &QEventLoop::quit);
			loop.exec();
		};

		// A widget whose text is a plain member. Writing it posts no
		// UpdateRequest and no LayoutRequest, so the scheduler's qApp event
		// filter has nothing to react to and the IDLE TICK is the only path
		// that can carry the change into a frame -- which is what the tick
		// is for, and what makes it observable at all.
		struct SilentModel : QWidget {
			using QWidget::QWidget;
			QString text = QStringLiteral("before");
			void paintEvent(QPaintEvent *) override {
				QPainter p(this);
				p.drawText(rect(), Qt::AlignLeft | Qt::AlignVCenter, text);
			}
		};

		QVector<QWidget *> hidden;
		for (QWidget *t : QApplication::topLevelWidgets())
			if (t->isVisible()) { t->hide(); hidden.append(t); }

		// ---- FrameScheduler: the tick that needs no application action ---
		//
		// THE COMPOSITOR HERE IS OVER A WINDOW THAT LIVES, and only the
		// SCHEDULER's window is destroyed. That separation is what makes the
		// tick observable: a frame the tick asks for still has something to
		// draw, so "the change reached a frame" reports on whether the tick
		// asked rather than on whether there was anything left to show.
		{
			NullBackend backend(QSize(40, 10));
			QWidget host;
			host.setAttribute(Qt::WA_DontShowOnScreen);
			auto *model = new SilentModel(&host);
			model->setGeometry(0, 0, cw * 20, ch);
			host.resize(GridMetrics::cells(40, 10));
			host.show();

			auto *doomed = new QWidget;
			doomed->setAttribute(Qt::WA_DontShowOnScreen);
			doomed->resize(GridMetrics::cells(40, 10));
			doomed->show();
			QCoreApplication::processEvents();

			InputRouter router(&host);
			Compositor comp(&host, &router);
			FrameScheduler sched(&backend, &comp, doomed);
			sched.render_now();
			// EVERYTHING ALREADY QUEUED GOES OUT FIRST, and then the picture
			// is settled again, so that from here on nothing has posted an
			// event the scheduler's qApp filter could turn into a frame. The
			// control below says the idle tick is the only path left, and it
			// is only true if this has happened.
			QCoreApplication::processEvents();
			wait_ms(150);
			sched.render_now();

			// THE CONTROL, and the check under it means nothing without it:
			// a check that a dead window's tick asks for no frame passes
			// just as loudly on a tick that never fired at all.
			const int settled = backend.frame_count();
			model->text = QStringLiteral("alive");
			// Four ticks rather than one. This machine is shared and its load
			// average reaches the forties, and a control that needs a timer to
			// have fired is the half of the pair that a late tick turns red.
			wait_ms(400);
			CHECK(backend.frame_count() > settled
			      && backend.last_frame().contains(QStringLiteral("alive")),
			      "the idle tick is live and is the only path that carries a"
			      " model change nothing posted an event for into a frame");

			delete doomed;
			QCoreApplication::processEvents();
			// Whatever the deletion queued goes out first, so the count
			// below is not carrying somebody else's frame.
			wait_ms(150);

			model->text = QStringLiteral("orphan");
			const int quiet = backend.frame_count();
			wait_ms(250);
			CHECK(backend.frame_count() == quiet
			      && !backend.last_frame().contains(QStringLiteral("orphan")),
			      "and a scheduler whose window has been destroyed survives"
			      " its own idle tick and asks for no frame, rather than"
			      " reading isVisible() out of the freed window");
		}

		// ---- Compositor: the quiet half, which is the worse one ----------
		//
		// BEFORE THE LOUD ONE, deliberately. With the library reverted the
		// loud half segfaults on its own action, and anything after it in the
		// same run is never reached -- so an order that reads better would
		// have cost the evidence that this check can fail at all.
		//
		// Qt REUSES HEAP ADDRESSES. compose() decides what is a layer of its
		// own with `w == win_`, so a top-level built where the dead window
		// stood compares EQUAL to a raw win_ and is skipped -- and a modal
		// skipped there is never appended to `modals`, which is the only
		// list anything draws a modal from. It is up, it owns input, and the
		// terminal does not show it. No crash, no message, nothing to
		// notice.
		//
		// THE ADDRESS IS FORCED RATHER THAN HOPED FOR. Both dialogs are
		// constructed in one block of static storage with placement new, so
		// the second one IS at the first one's address by construction, in
		// every configuration.
		//
		// Waiting on the allocator was tried first and is where the two facts
		// worth keeping came from. In an ordinary build glibc hands the 40
		// bytes straight back, exactly as 8.237's fixture found -- a pool of
		// QDialog candidates got the freed address on the first run, and the
		// check that asserted it passed. Under AddressSanitizer it never can:
		// a quarantining allocator does not reuse a freed chunk, so that same
		// check FAILED on the sanitized arm and would have made a real defect
		// out of an allocator policy. Placement new is the same event made
		// repeatable, not a different one.
		//
		// `host` stays alive throughout and is what the frame is drawn FROM,
		// so this asks only whether the modal is drawn on top of it. With no
		// live root the frame would be empty for the other reason, which is
		// the check below and not this one.
		//
		// THE RING, not the title, is the discriminator. A title on its own
		// is no evidence: with the address reused, collect_window_tabs()
		// takes the modal for its own root and the strip writes the same word
		// into row 0. Only the modal stack draws frame_layer()'s ring, so the
		// corner and the title together are a claim that the modal was drawn
		// AS A MODAL.
		{
			auto *host = new QWidget;
			host->setAttribute(Qt::WA_DontShowOnScreen);
			host->setWindowTitle(QStringLiteral("Host"));
			host->resize(GridMetrics::cells(40, 14));
			host->show();

			alignas(QDialog) static unsigned char slot[sizeof(QDialog)];
			auto *gone = new (slot) QDialog;
			gone->setAttribute(Qt::WA_DontShowOnScreen);
			gone->setWindowTitle(QStringLiteral("Gone"));
			gone->resize(GridMetrics::cells(40, 14));
			gone->show();
			QCoreApplication::processEvents();

			InputRouter router(gone);
			Compositor comp(gone, &router);
			CellBuffer warm(40, 14);
			comp.compose(warm);

			// The DESTRUCTOR by hand, since the storage is not the heap's to
			// take back. Everything a delete would do to Qt's bookkeeping --
			// leaving the top-level list, sending Hide, clearing every
			// QPointer that named it -- happens here.
			gone->~QDialog();
			QCoreApplication::processEvents();

			auto *reused = new (slot) QDialog;
			reused->setAttribute(Qt::WA_DontShowOnScreen);
			reused->setModal(true);
			reused->setWindowTitle(QStringLiteral("Reused"));
			reused->resize(GridMetrics::cells(12, 3));
			reused->show();
			QCoreApplication::processEvents();

			CellBuffer out(40, 14);
			comp.compose(out);
			CHECK(out.to_text().contains(
			          QStringLiteral("\u250c\u2500 Reused ")),
			      "and a modal standing at the dead window's own address is"
			      " still drawn, ring and title, rather than skipped by an"
			      " ownership test matching a window that no longer exists");
			reused->~QDialog();
			delete host;
			QCoreApplication::processEvents();
		}

		// ---- Compositor: the loud half -----------------------------------
		//
		// collect_window_tabs() already tests `if (root && ...)` before
		// asking is_compositable(), and that is not a guard against this: a
		// FREED pointer is not a null one. It passes the test and is then
		// dereferenced.
		{
			auto *gone = new QWidget;
			gone->setAttribute(Qt::WA_DontShowOnScreen);
			auto *label = new QLabel(QStringLiteral("drawn"), gone);
			label->setGeometry(0, 0, cw * 10, ch);
			gone->resize(GridMetrics::cells(30, 8));
			gone->show();
			QCoreApplication::processEvents();

			InputRouter router(gone);
			Compositor comp(gone, &router);
			CellBuffer warm(30, 8);
			comp.compose(warm);
			CHECK(warm.to_text().contains(QStringLiteral("drawn")),
			      "the fixture composes something while its window is alive,"
			      " so an empty frame below is the window going rather than"
			      " the fixture never having drawn");

			delete gone;
			QCoreApplication::processEvents();

			// BOTH ENTRY POINTS, and apply_priority() first because it is
			// the one with no null test anywhere in its path: it hands win_
			// straight to the overload that asks minimumSizeHint() of it.
			comp.apply_priority(20, 3);
			CellBuffer out(30, 8);
			comp.compose(out);
			CHECK(out.to_text().trimmed().isEmpty(),
			      "a compositor whose window has been destroyed composes an"
			      " empty frame and survives apply_priority(), rather than"
			      " rendering out of the freed window");
		}

		for (QWidget *t : hidden) t->show();
		QCoreApplication::processEvents();
		GridGuard::reset();
	}

	// A CHILD PROCESS IS THE OTHER SOURCE OF STRAY BYTES IN A FRAME, and the
	// page's own section on output did not mention it. A TUI that runs a
	// build, a git command or a compiler starts one, and the section's rule
	// applies with full force: what lands in the frame stays there, because
	// the cell plane never changed and the next frame is as quiet as any
	// other.
	//
	// The distinction is Qt's channel mode and it is worth knowing exactly:
	//
	//   QProcess::start()    SeparateChannels -- the output is CAPTURED
	//   QProcess::execute()  ForwardedChannels -- it goes to the terminal
	//
	// Measured both ways in a probe: start() returned "CAPTURED" from
	// readAllStandardOutput() with nothing on the parent's stdout, and
	// execute() put "FORWARDED" on the parent's stdout between two markers.
	//
	// ONLY THE CAPTURING HALF IS ASSERTED HERE, and the reason is this
	// suite's own output: asserting the forwarded half means redirecting fd 1
	// around the call, and fd 1 is what the gate parses for PASS lines. A
	// leaked redirect would lose the suite's output and fail count-check
	// with no sign of why. The forwarded half is recorded with its method
	// instead -- which is what `evidence.md` asks of a fact whose instrument
	// is worse than the fact.
	//
	// AND IT DOES NOT RUN UNDER VALGRIND, which is the fourth SKIP in this
	// suite and has the same shape as the other three: the instrument cannot
	// answer the question. Qt's own wait path calls `waitid()` with a NULL
	// `infop` -- legal on Linux, not POSIX -- and memcheck reports it as
	// "Syscall param waitid(infop) points to unaddressable byte(s)" from
	// inside libQt6Core, which trips --error-exitcode=99 and fails the arm
	// with the suite itself reporting OK (0 failures). Measured: that is
	// exactly what happened on 2026-09-28 when this check was added.
	//
	// The repeated leak summaries in that log are NOT this check's, which is
	// worth saying because they sit right beside the error and read as
	// though they were: four PIDs report one at exit with the check skipped
	// too. Something else in this suite forks under memcheck and each child
	// reports the parent's heap. Those are 0 errors from 0 contexts; only
	// the waitid line was an error, and only that one was ours.
	//
	// SKIPPED rather than SUPPRESSED, deliberately. A suppression for
	// "Syscall param points to unaddressable" is wide enough to hide a real
	// fault elsewhere, and a gate carrying a long ignore list has been
	// switched off by instalments. And skipped rather than rewritten to
	// avoid the syscall: deforming a fixture to satisfy a checker that is
	// wrong about somebody else's library is the thing `evidence.md` names
	// as worse than the checker being wrong.
	if (!qEnvironmentVariableIsEmpty("QTTY_UNDER_VALGRIND")) {
		printf("SKIP: memcheck reports Qt's own waitid(NULL) rather than "
		       "anything this check is about\n");
	} else {
		QProcess child;
		child.start(QStringLiteral("/bin/echo"), {QStringLiteral("CAPTURED")});
		const bool finished = child.waitForFinished(5000);
		const QByteArray out = child.readAllStandardOutput().trimmed();
		CHECK(finished
		          && child.processChannelMode() == QProcess::SeparateChannels
		          && out == QByteArrayLiteral("CAPTURED"),
		      "a child started with QProcess::start() has its output "
		      "captured rather than written into the frame, which is what an "
		      "application wanting to SHOW that output already does");
	}

	// AND A QTTY PROCESS LEAVES NO SCREEN FILE BEHIND, which is a leak
	// counted rather than reasoned about. prepare_environment() writes a
	// one-line JSON screen description for the offscreen plugin and keeps
	// the QTemporaryFile alive deliberately -- the plugin reads it inside
	// the QApplication constructor, so the object has to outlive that -- and
	// an object kept alive by leaking it never runs the destructor that
	// removes the file. Measured 2026-10-08: 16,739 of them in /tmp, 66 MB,
	// the oldest 2026-09-12, one per process that ever called this.
	//
	// ASSERTED FROM A CHILD, because the running process is the one case
	// that cannot answer: this suite's own file exists for as long as the
	// suite does and goes at ITS exit, so an in-process count can see the
	// file but never its removal. A child that starts, reaches
	// prepare_environment(), and exits is the whole of the question.
	//
	// The suite binary itself is the child, with a suite name nothing
	// matches: it runs no checks, prints its own inert-before-setup line
	// into a pipe nobody reads, and exits -- while taking exactly the path
	// under test. QTTY_QPA_PLATFORM is what decides that path and is
	// inherited, so no environment surgery is needed.
	//
	// THE CHILD EXITS 1 AND THAT IS BESIDE THE POINT. An unmatched suite
	// name is a deliberate failure in main() -- recorded there, because a
	// run over zero suites exits 0 and reads exactly like a pass -- so the
	// child reports FAIL into a pipe nobody reads and returns 1. What the
	// count needs is a process that reached prepare_environment() and left
	// normally, which is why the assertion reads exitStatus() and the exit
	// CODE is only printed.
	//
	// SKIPPED UNDER VALGRIND for the reason the check above it carries:
	// memcheck reports Qt's own waitid(NULL) from inside libQt6Core, which
	// trips --error-exitcode=99 and fails the arm while the suite reports OK.
	// That is the instrument being unable to answer, not a finding.
	if (!qEnvironmentVariableIsEmpty("QTTY_UNDER_VALGRIND")) {
		printf("SKIP: a child process cannot be waited for under memcheck "
		       "-- see the channel-mode check above\n");
	} else {
		// IN A DIRECTORY ONLY THE CHILD CAN TOUCH, because counting the
		// shared one by PREFIX is the measuring side of the mistake this
		// project's own rules name on the deleting side: never act on what
		// matches a prefix, only on what this process made. The count was
		// of every `qtty-screen-*.json` in /tmp, so ANY other qtty process
		// finishing inside the window moved it -- and this workspace runs
		// several sessions.
		//
		// Measured 2026-10-21: three suite runs overlapping by accident took
		// the count from 92 to 91 and failed this check, with the library
		// behaving correctly throughout. Run alone a moment later it was 90
		// to 90. A check that two concurrent runs can redden is a check that
		// will cry wolf, and the first thing anybody does with one is stop
		// believing it.
		//
		// TMPDIR is what QDir::tempPath() reads on Unix, and
		// prepare_environment() builds the screen file's name from that --
		// so handing the child its own TMPDIR redirects the file under test
		// without touching the code that writes it. The parent's own file
		// stays where it was, in the real temp directory, and is no longer
		// in the population being counted.
		QTemporaryDir own_tmp;
		if (!own_tmp.isValid()) {
			printf("SKIP: no private temp directory, so a shared count"
			       " could not be avoided\n");
		} else {
			const QString pattern = QStringLiteral("qtty-screen-*.json");
			const QString where = own_tmp.path();
			const auto count_now = [&pattern, &where] {
				return QDir(where).entryList({pattern}, QDir::Files).size();
			};
			const int before = count_now();
			QProcess child;
			QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
			env.insert(QStringLiteral("TMPDIR"), where);
			child.setProcessEnvironment(env);
			child.start(QCoreApplication::applicationFilePath(),
			            {QStringLiteral("no-such-suite")});
			const bool ran = child.waitForFinished(30000)
			              && child.exitStatus() == QProcess::NormalExit;
			const int after = count_now();
			printf("info: %d screen file(s) in the temp directory before a child "
			       "qtty process and %d after it, child exit %d\n", before, after,
			       child.exitCode());
			CHECK(ran && after == before,
			      "a qtty process removes the screen description it wrote for "
			       "the offscreen plugin, so running one leaves nothing in the "
			       "temp directory");
		}
	}

	// ---- the fatal a deployment meets says how to recover ----------------
	//
	// A font whose metrics are not integral ends the program at startup,
	// and that is right: a grid that cannot be laid is not a program that
	// should carry on. But the sentence was mute about recovery -- "the
	// grid needs a font with integral metrics: line height is 18.6406 px,
	// which is not a whole number" tells a reader exactly what is wrong
	// and nothing about changing it.
	//
	// The history is why this matters more than a wording preference.
	// application.cpp records that stock Debian's slight hinting gave
	// advance 9.625 and height 18.6406, so every qtty program failed to
	// start for any user who had not turned full hinting on in their own
	// fontconfig. That cause is pinned now, which leaves the case where a
	// font genuinely cannot carry the grid -- and the two things that
	// change it are QTTY_FONT and Qtty::set_font().
	//
	// Driven through a CHILD PROCESS, because the refusal is in setup()
	// and this one has already run it. The pattern is the screen-file
	// check's above: spawn our own binary with an argument that names no
	// suite, so it reaches setup() and leaves.
	//
	// SKIPS RATHER THAN FAILS when the environment will not produce a
	// refusal. Asking for a proportional family is the way to provoke one,
	// and whether a given name resolves to something proportional is a
	// property of the machine's fonts rather than of this library -- so a
	// child that started normally says so and asserts nothing, which is
	// honest about what the fixture can control.
	{
		QProcess child;
		QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
		env.insert(QStringLiteral("QTTY_FONT"), QStringLiteral("DejaVu Sans"));
		child.setProcessEnvironment(env);
		child.start(QCoreApplication::applicationFilePath(),
		            {QStringLiteral("no-such-suite")});
		const bool ran = child.waitForFinished(30000);
		const QByteArray err = child.readAllStandardError();
		const bool refused = ran
		    && child.exitStatus() != QProcess::NormalExit
		    && err.contains("integral metrics");
		if (!refused) {
			printf("SKIP: asking for a proportional family did not produce a"
			       " refusal on this machine, so the advice could not be"
			       " read -- exit %d, status %d\n", child.exitCode(),
			       int(child.exitStatus()));
		} else {
			printf("info: the refusal said: %s\n",
			       err.trimmed().constData());
			CHECK(err.contains("QTTY_FONT")
			      && err.contains("Qtty::set_font"),
			      "the startup font refusal names the two levers that"
			      " change it, a fatal that cannot be acted on being the"
			      " one message a deployment is sure to meet");
			// AND WHICH FAMILIES, which is the half the levers leave to
			// guesswork. Either form is a real answer: a list of families
			// that pass at the size in use, or the statement that none on
			// this machine does -- the second being what a minimal image
			// says, and the one that sends somebody to install a font
			// rather than to try names.
			CHECK(err.contains("these pass:")
			      || err.contains("no family on this machine"),
			      "and says which families would work, or that none here"
			      " would, so the advice names fonts rather than a search");
		}
		// AND THE FUNCTION ASKED DIRECTLY, because the message check above
		// accepts EITHER form -- a list or "none here" -- and so cannot
		// fail for a candidate list that is always empty. That is
		// evidence.md's check whose pass includes the failure, and it is
		// mine: the either-or is right for the message, which must cope
		// with a machine that has no usable font, and wrong as the only
		// assertion. This one cannot be satisfied by returning nothing.
		{
			const QFont in_use = grid_font_request();
			const QStringList all =
			    grid_font_candidates(in_use.pixelSize(), 0);
			printf("info: %lld famil(y/ies) pass at %d px, and the grid is"
			       " laid on '%s'\n", (long long)all.size(),
			       in_use.pixelSize(), qPrintable(in_use.family()));
			CHECK(all.contains(in_use.family()),
			      "and the family the grid is actually laid on is among"
			      " the ones it names, which no check on the message's"
			      " wording could show");
			// AND THE CAP, because the fatal is the process's last words
			// and a desktop answers with a hundred families. A limit that
			// did not bind would turn one sentence into a catalogue, and
			// nothing else would notice -- the wording check matches any
			// list and the assertion above only needs one name in it.
			const QStringList two = grid_font_candidates(in_use.pixelSize(),
			                                             2);
			CHECK(two.size() <= 2 && !two.isEmpty()
			      && all.size() >= two.size(),
			      "and the limit binds, so the refusal names a few"
			      " families rather than every one the machine has");
		}
	}

	// ---- R2b's vendor-check: is the platform qtty forces installed? -------
	//
	// design.md section 13 names two mitigations for R2b and this is the one
	// nothing did until 8.783. The predicate is pure and takes both facts as
	// arguments, so every way of NOT knowing is testable on a Qt that is
	// missing nothing -- which is the only Qt this suite ever runs on.
	{
		const QString here = qtty_plugins_path();
		CHECK(!Qtty::offscreen_plugin_absent(here, false),
		      "the offscreen plugin is found where this Qt keeps its"
		      " plugins, so the startup notice stays silent here");
		// A directory with no offscreen plugin in it, which is the one case
		// worth reporting. QDir::tempPath() has no `platforms` child, so
		// build one and leave it empty.
		QTemporaryDir empty;
		CHECK(empty.isValid()
		      && QDir(empty.path()).mkdir(QStringLiteral("platforms")),
		      "and the fixture for the absent case is a real empty"
		      " platforms directory, not a path that does not exist");
		CHECK(Qtty::offscreen_plugin_absent(empty.path(), false),
		      "an installed Qt with no offscreen plugin is reported");
		// THE TWO WAYS OF NOT KNOWING, which must stay quiet. A static Qt
		// has no plugin files at all, so a file test proves nothing about
		// it; and a directory that is not there means Qt is somewhere this
		// cannot see, which is not evidence either.
		CHECK(!Qtty::offscreen_plugin_absent(empty.path(), true),
		      "a build linking static plugins is not reported, having no"
		      " files to find");
		CHECK(!Qtty::offscreen_plugin_absent(
		          empty.path() + QStringLiteral("/nowhere"), false),
		      "and neither is a plugins directory that does not exist,"
		      " which says nothing about the plugin");
	}

	// ---- what a program asks Qt about the moment ---------------------------
	//
	// An unmodified one: it shows its window, runs, and has an Edit menu that
	// sends Copy to whatever QApplication says has the focus.
	{
		QList<QPointer<QWidget>> left;
		for (QWidget *w : QApplication::topLevelWidgets())
			if (w->isVisible()) { left.append(w); w->hide(); }
		struct Pad : QWidget {
			using QWidget::QWidget;
			Qt::MouseButtons pressed, let_go = Qt::AllButtons;
			Qt::KeyboardModifiers held;
			QWidget *under = nullptr;
			void mousePressEvent(QMouseEvent *) override {
				pressed = QApplication::mouseButtons();
				held = QApplication::keyboardModifiers();
				under = QApplication::widgetAt(QCursor::pos());
			}
			void mouseReleaseEvent(QMouseEvent *) override {
				let_go = QApplication::mouseButtons();
			}
		};
		QMainWindow win;
		auto *const middle = new QWidget;
		win.setCentralWidget(middle);
		auto *const field = new QLineEdit(middle);
		auto *const other = new QLineEdit(middle);
		auto *const pad = new Pad(middle);
		const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
		field->setGeometry(0, 0, 20 * cw, ch);
		other->setGeometry(0, 2 * ch, 20 * cw, ch);
		pad->setGeometry(0, 4 * ch, 20 * cw, 3 * ch);
		QString copied;
		QMenu *const edit = win.menuBar()->addMenu(QStringLiteral("&Edit"));
		edit->addAction(QStringLiteral("&Copy"), &win, [&] {
			if (auto *e = qobject_cast<QLineEdit *>(QApplication::focusWidget()))
				copied = e->text();
		});
		win.resize(GridMetrics::cells(40, 12));
		win.show();
		QCoreApplication::processEvents();
		NullBackend backend(QSize(40, 12));
		int step = 0, moves = 0;
		QWidget *was = nullptr, *now = nullptr;
		bool active = false, in_dialog = false, focus = false, away = true;
		Qt::KeyboardModifiers later = Qt::ControlModifier;
		QDialog dialog(&win);
		dialog.resize(GridMetrics::cells(10, 3));
		QWidget second;
		second.setWindowTitle(QStringLiteral("Second"));
		second.resize(GridMetrics::cells(40, 11));
		bool forward = false, qt_is_told = true;
		int late = 0;
		struct Focused : QObject {
			int times = 0;
			bool eventFilter(QObject *, QEvent *e) override {
				if (e->type() == QEvent::FocusIn) ++times;
				return false;
			}
		} focused;
		QObject follow;
		QObject::connect(qApp, &QApplication::focusChanged, &follow,
		                 [&](QWidget *from, QWidget *to) {
			if (step > 2) return;              // the menu's and the dialog's
			++moves;
			was = from;
			now = to;
		});
		const auto key = [&](int code, const QString &text, bool alt) {
			KeyEvent k;
			k.qt_key = code;
			k.text = text;
			k.alt = alt;
			backend.sink()->on_key(k);
		};
		const auto at = [&](QWidget *w, bool press, bool ctrl) {
			MouseEvent m;
			const QPoint px = w->mapToGlobal(QPoint(cw, ch / 2));
			m.cell = QPoint(px.x() / cw, px.y() / ch);
			m.button = 1;
			m.press = press;
			m.release = !press;
			m.ctrl = ctrl;
			backend.sink()->on_mouse(m);
		};
		QTimer steps;
		steps.setInterval(20);
		QObject::connect(&steps, &QTimer::timeout, [&] {
			if (QThread::currentThread()->loopLevel() < 1) return;
			switch (step++) {
			case 0: at(field, true, false); at(field, false, false); break;
			case 1:
				moves = 0;
				other->installEventFilter(&focused);
				at(other, true, false);
				at(other, false, false);
				key(0, QStringLiteral("w"), false);
				break;
			case 2:
				focus = other->hasFocus() && !field->hasFocus();
				other->removeEventFilter(&focused);
				active = win.isActiveWindow() && QApplication::activeWindow() == &win;
				key(0, QStringLiteral("e"), true);
				break;
			case 3: key(0, QStringLiteral("c"), false); break;
			case 4: at(pad, true, true); at(pad, false, false); break;
			case 5:
				later = QApplication::keyboardModifiers();
				second.show();
				break;
			// Each takes effect with a frame, however late that is.
			case 6:
				forward = current_window() == &second;
				if (!forward && ++late < 500) { --step; break; }
				win.activateWindow();
				break;
			case 7:
				if (current_window() != &win && ++late < 500) { --step; break; }
				forward = forward && current_window() == &win;
				dialog.open();
				break;
			case 8:
				qt_is_told = Qtty::state_detail::ours(
				    Qtty::state_detail::qt<void>("_ZNK7QWidget8hasFocusEv"));
				in_dialog = QApplication::activeWindow() == &dialog
				            && dialog.isActiveWindow() && !win.isActiveWindow();
				dialog.close();
				break;
			case 9:
				backend.sink()->on_focus_change(false);
				away = other->hasFocus() || QApplication::activeWindow()
				       || QApplication::focusWidget();
				backend.sink()->on_focus_change(true);
				QCoreApplication::exit(0);
				break;
			default: break;
			}
		});
		steps.start();
		exec(*qApp, win, backend);
		steps.stop();
		for (const QPointer<QWidget> &w : left) if (w) w->show();
		printf("info: copied \"%s\", the focus moved %d time(s), a press had"
		       " buttons %d modifiers %x and its release %d\n", qPrintable(copied),
		       moves, int(pad->pressed), int(pad->held), int(pad->let_go));
		CHECK(copied == QStringLiteral("w") && focus,
		      "a program's Copy reaches the field QApplication says has the focus");
		CHECK(moves == 1 && was == field && now == other,
		      "and QApplication says once that it moved, from where and to where");
		CHECK(focused.times == 1 && !qt_is_told,
		      "and the field is told once, Qt's own calls keeping Qt's answers");
		CHECK(active && in_dialog,
		      "the active window is the one shown, and a dialog over it");
		CHECK(!away, "and nothing is active or focused while the terminal is not");
		CHECK(forward, "and activateWindow() alone brings a window to the front");
		CHECK(pad->pressed == Qt::LeftButton && pad->held == Qt::ControlModifier
		      && !pad->let_go && !later,
		      "the button and the Ctrl of a press are held as it is handled, and"
		      " not after it");
		CHECK(pad->under == pad, "and the widget at the pointer is the one pressed");
		CHECK(!field->hasFocus() && !QApplication::mouseButtons(),
		      "where no terminal is driven the answers are Qt's own");
	}

	// ---- the strip of windows, a dialog's place, and what each is called --
	{
		QVector<QPointer<QWidget>> left;
		for (QWidget *w : QApplication::topLevelWidgets())
			if (w->isVisible()) { left.append(w); w->hide(); }
		const auto named = [](const QString &title) {
			auto w = std::make_unique<QWidget>();
			w->setAttribute(Qt::WA_DontShowOnScreen);
			w->setWindowTitle(title);
			w->resize(GridMetrics::cells(30, 4));
			w->show();
			return w;
		};
		std::vector<std::unique_ptr<QWidget>> windows;
		for (int i = 0; i < 9; ++i)
			windows.push_back(named(QStringLiteral("%1 has a long name").arg(i)));
		QCoreApplication::processEvents();
		InputRouter r(windows[0].get());
		Compositor c(windows[0].get(), &r);
		const auto row = [&](int cols) {
			CellBuffer b(cols, 6);
			c.compose(b);
			return b.to_text().section(QLatin1Char('\n'), 0, 0);
		};
		row(140);
		const QVector<QWidget *> tabs = window_tabs();
		bool in_order = tabs.size() == 9;
		for (int i = 0; i < tabs.size() && in_order; ++i)
			in_order = tabs[i] == windows[size_t(i)].get();
		CHECK(in_order, "windows opened before the first frame are in the strip"
		      " in the order they were opened");

		const QString even = row(110);
		int shown = 0;
		for (int i = 0; i < 9; ++i)
			shown += even.contains(QStringLiteral("%1 has a").arg(i));
		printf("info: nine windows in 110 cells |%s|\n", qPrintable(even));
		CHECK(shown == 9 && even.count(QChar(0x2026)) == 9,
		      "windows that do not fit have their names shortened alike, and"
		      " are all there");
		int seen = 0, reached = 0, asked = 0;
		for (int cols : { 9, 12, 20, 40, 80 })
			for (int i = 0; i < 9; ++i) {
				set_current_window(windows[size_t(i)].get());
				const QString at = row(cols);
				++asked;
				seen += at.contains(QStringLiteral("[%1").arg(i));
				if (i == 4 && cols == 40)
					printf("info: the fifth of nine in 40 cells |%s|\n",
					       qPrintable(at));
				const int before = at.indexOf(QChar(0x25c2));
				const int after = at.indexOf(QChar(0x25b8));
				QWidget *const back = before < 0 ? nullptr
				    : window_tab_at(QPoint(before, 0));
				QWidget *const on = after < 0 ? nullptr
				    : window_tab_at(QPoint(after, 0));
				// The one a mark goes to is not in the row, and is nearer
				// than any other that is not.
				const auto away = [&](QWidget *w) {
					return w ? int(tabs.indexOf(w)) : -1;
				};
				reached += (before < 0 || (away(back) >= 0 && away(back) < i
				            && !at.contains(QStringLiteral("%1 h").arg(away(back)))))
				        && (after < 0 || (away(on) > i
				            && !at.contains(QStringLiteral("%1 h").arg(away(on)))))
				        && (before >= 0 || after >= 0);
			}
		printf("info: of %d strips too short for nine, %d had the current one and"
		       " %d marks that led to the rest\n", asked, seen, reached);
		CHECK(seen == asked, "the window that is shown is in the strip however"
		      " many there are");
		CHECK(reached == asked, "and a mark at the end is a press away from the"
		      " ones that are not");

		// A document window's title, as a desktop writes it.
		while (windows.size() > 2) windows.pop_back();
		windows[1]->setWindowTitle(QStringLiteral("notes[*]"));
		windows[1]->setWindowModified(true);
		set_current_window(windows[0].get());
		const QString dirty = row(60);
		windows[1]->setWindowModified(false);
		const QString clean = row(60);
		CHECK(dirty.trimmed().endsWith(QStringLiteral(" notes*"))
		      && clean.trimmed().endsWith(QStringLiteral(" notes")),
		      "the strip says a document is modified as a desktop's title does");
		windows.pop_back();

		{
			QDialog over(windows[0].get());
			over.setModal(true);
			over.setAttribute(Qt::WA_DontShowOnScreen);
			over.setWindowTitle(QStringLiteral("edit[*]"));
			over.setWindowModified(true);
			over.resize(GridMetrics::cells(20, 5));
			windows[0]->resize(GridMetrics::cells(80, 24));
			over.show();
			QCoreApplication::processEvents();
			QVector<QPoint> at;
			QString framed;
			for (const QSize &size : { QSize(80, 24), QSize(24, 7), QSize(80, 24) }) {
				CellBuffer b(size.width(), size.height());
				c.compose(b);
				c.compose(b);
				at.append(over.geometry().topLeft());
				framed = b.to_text();
			}
			printf("info: a dialog over its window at %d,%d, in a small terminal"
			       " %d,%d and then %d,%d\n", at[0].x(), at[0].y(), at[1].x(),
			       at[1].y(), at[2].x(), at[2].y());
			CHECK(at[1] != at[0] && at[2] == at[0],
			      "a dialog a small terminal moved is back in its place when the"
			      " terminal is large again");
			CHECK(framed.contains(QStringLiteral(" edit* ")),
			      "and its frame says it is modified");
			over.hide();
			QWidget elsewhere;
			elsewhere.setGeometry(4760, 4800, 400, 300);
			QDialog error(&elsewhere);
			error.setModal(true);
			error.setAttribute(Qt::WA_DontShowOnScreen);
			error.resize(GridMetrics::cells(20, 5));
			error.show();
			QCoreApplication::processEvents();
			const QPoint put = error.geometry().topLeft();
			CellBuffer b(80, 24);
			c.compose(b);
			const QPoint seen = error.geometry().topLeft();
			printf("info: Qt put a dialog over a window out of sight at %d,%d, and"
			       " it is drawn at %d,%d\n", put.x(), put.y(), seen.x(), seen.y());
			// Qt 5 stops it at the edge of a screen of 800 by 800.
			CHECK(put != seen
			      && seen == QPoint(GridMetrics::cw() * 30, GridMetrics::ch() * 9),
			      "a dialog over a window that is nowhere on the terminal is in the"
			      " middle of it");
		}

		// The first cell of a right-to-left line, at the terminal's edge.
		QTextEdit rtl(QStringLiteral("\u0633\u0644\u0627\u0645"));
		rtl.setFrameShape(QFrame::NoFrame);
		rtl.setAttribute(Qt::WA_DontShowOnScreen);
		rtl.resize(GridMetrics::cells(14, 3));
		windows.clear();
		rtl.show();
		QCoreApplication::processEvents();
		{
			InputRouter er(&rtl);
			Compositor ec(&rtl, &er);
			rtl.setFocus();
			set_focus_widget(&rtl);
			CellBuffer b(14, 3);
			ec.compose(b);
			CHECK(ec.cursor_cell() == std::optional<QPoint>(QPoint(13, 0)),
			      "a line that starts at the terminal's right edge has its caret"
			      " in the last cell");
		}
		rtl.hide();
		for (const QPointer<QWidget> &w : left) if (w) w->show();
		GridGuard::reset();
	}

	return fails;
}

#include "suite_runtime.moc"
