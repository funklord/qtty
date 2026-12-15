// suite_budget -- the design.md section 11 benchmark fixture: a 200x60 grid
// carrying a 5000-row table.
//
// section 11 says the frame budget is "enforced by a benchmark test on a
// 200x60 grid with a 5000-row table", and project.md section 7.5 records that
// no such test exists -- so F9's 0.16 ms and section 16.2's 3.8 ms are spike
// measurements that nothing in the tree holds to. This suite builds the
// fixture the design names and holds the tree to the parts of the budget that
// are properties of the code rather than of the machine.
//
// The split between what is asserted and what is merely printed is the whole
// design of this file. A wall-clock threshold is a flaky test: this machine
// routinely runs concurrent builds from other sessions, and a duration that
// passes on an idle box fails on a busy one -- at which point somebody
// disables the suite and the real checks go with it. The spread is not
// hypothetical, it was measured while writing this: the same render measured
// 1.35 ms and 2.41 ms in two runs minutes apart, on the same binary.
//
// So durations are PRINTED, for a human to read against section 11's 16 ms
// local and 50 ms ssh budgets, and what is ASSERTED is the damage behaviour
// the frame loop rests on, which does not move with load:
//
//   - rendering the same tree twice produces identical buffers, so an
//     unchanged frame diffs to nothing. section 9 names this invariant --
//     "render twice, diff must be empty" -- and section 7.5 of project.md
//     records that it did not exist;
//   - one keystroke dirties a small bounded number of cells, and dirties them
//     inside the widget that changed rather than across the screen. F9
//     measured 1 cell of 400 at 80x24; it is 1 of 12000 here;
//   - diff()'s output is proportional to what changed and not to how big the
//     grid is, which is section 11's damage-driven claim written as a count
//     rather than as a duration.
//
// Each empty-diff assertion is paired with a frame that differs everywhere,
// because a diff() that returned nothing whatever it was handed would pass
// every check in the first group and fail nothing.
//
// The fixture is built once and reused by every check. At 200x60 the window
// is 2000x1140 px -- the section 5.6 backing store the design puts at roughly
// 6 MB -- and the model is 5000 rows; paying for either per check would
// dominate the very numbers this suite exists to report.
#include <qtty/qtty.h>
#include "src/backend/ansi/ansi_backend.h"
#include <QtWidgets>
#include <QElapsedTimer>
#include <QTemporaryDir>
#include <QFile>
#include <cstdio>
#include <fcntl.h>
#include <unistd.h>
#include <cstdlib>
#include <cstring>

using namespace Qtty;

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

constexpr int grid_cols = 200;
constexpr int grid_rows = 60;
constexpr int table_rows = 5000;
constexpr int table_columns = 4;

// The section 11 table. Cells are generated rather than stored: 5000 rows of
// QStandardItem would measure the item model's allocator rather than the frame
// loop, and a view only ever asks for the rows it can show -- which is itself
// one of the things asserted below.
class Rows : public QAbstractTableModel {
public:
	using QAbstractTableModel::QAbstractTableModel;
	int rowCount(const QModelIndex &parent) const override {
		return parent.isValid() ? 0 : table_rows;
	}
	int columnCount(const QModelIndex &parent) const override {
		return parent.isValid() ? 0 : table_columns;
	}
	QVariant data(const QModelIndex &ix, int role) const override {
		if (role != Qt::DisplayRole || !ix.isValid()) return {};
		return QStringLiteral("r%1c%2").arg(ix.row()).arg(ix.column());
	}
};

// Minimum over `iterations` runs, in milliseconds. The minimum rather than a
// mean on purpose: a mean taken on a loaded box measures the other sessions as
// much as it measures this code, while the minimum is the closest an
// interrupted process can get to reporting its own cost. Iterations are capped
// rather than the time, so this cannot grow into a benchmark that runs for a
// while -- the suite carries a wall-clock watchdog and the whole of it runs in
// a couple of seconds.
template <typename F>
double best_milliseconds(int iterations, F &&run) {
	double best = 0.0;
	for (int i = 0; i < iterations; ++i) {
		QElapsedTimer timer;
		timer.start();
		run();
		const double ms = double(timer.nsecsElapsed()) / 1e6;
		if (i == 0 || ms < best) best = ms;
	}
	return best;
}

bool buffer_contains(const CellBuffer &b, const QString &s) {
	for (int y = 0; y < b.rows(); ++y) {
		for (int x = 0; x + s.size() <= b.cols(); ++x) {
			bool ok = true;
			for (int i = 0; i < s.size(); ++i) {
				if (b.at(x + i, y).ch != QString(s[i])) { ok = false; break; }
			}
			if (ok) return true;
		}
	}
	return false;
}

} // namespace

int suite_budget() {
	fails = 0;
	const int cw = GridMetrics::cw(), ch = GridMetrics::ch();

	// ------------------------------------------------------------ fixture
	// Margins and spacing are zeroed and the table takes the stretch, which
	// is what keeps every child on the grid -- GridGuard is watching, and the
	// slack a box layout hands out in non-cell shares is what puts rows off
	// it (the same reason suite_render carries a stretch).
	QWidget win;
	auto *v = new QVBoxLayout(&win);
	v->setContentsMargins(0, 0, 0, 0);
	v->setSpacing(0);
	auto *edit = new QLineEdit(&win);
	auto *table = new QTableView(&win);
	Rows model;
	table->setModel(&model);
	table->setFrameShape(QFrame::NoFrame);
	table->setVerticalScrollMode(QAbstractItemView::ScrollPerItem);
	v->addWidget(edit);
	v->addWidget(table, 1);
	win.setAttribute(Qt::WA_DontShowOnScreen);
	win.resize(GridMetrics::cells(grid_cols, grid_rows));
	win.show();
	QCoreApplication::processEvents();

	// ------------------------------- section 9: render twice, diff is empty
	CellBuffer first(grid_cols, grid_rows), second(grid_cols, grid_rows);
	render_once(win, first);
	render_once(win, second);
	CHECK(second.diff_cells(first) == 0 && second.diff(first).isEmpty(),
	      "render twice: the second frame diffs to nothing (section 9)");

	// The paired probe. Without it, every empty-diff check above and below is
	// satisfied by a diff() that reports nothing whatever it is handed --
	// which is the shape of check that passes loudest while testing least.
	CellBuffer everywhere(grid_cols, grid_rows);
	Cell odd;
	odd.ch = QStringLiteral("#");
	odd.attrs = Attr::Bold;
	everywhere.fill(QRect(0, 0, grid_cols, grid_rows), odd);
	const QRegion all_damage = everywhere.diff(first);
	CHECK(everywhere.diff_cells(first) == grid_cols * grid_rows
	      && all_damage.boundingRect() == QRect(0, 0, grid_cols, grid_rows),
	      "a frame that differs everywhere reports every cell damaged");

	// ------------------------------------------- F9: one keystroke, one cell
	// The line edit takes focus before the baseline frame, so focus is not
	// part of what changes between the two renders. Measured while writing
	// this: focusing the field changes 0 cells, because the text cursor is
	// the compositor's (Compositor::cursor_cell) and is never painted into
	// the cell plane -- so Qt's cursor blink timer cannot reach these
	// numbers, and this check does not race a 1000 ms flash interval.
	edit->setFocus(Qt::OtherFocusReason);
	// And the view's delayed layout is run before the baseline rather than
	// left pending. QAbstractItemView schedules relayout on a one-shot timer,
	// so a fixture that renders twice and asserts the keystroke is the only
	// difference has a second thing in the window that can change between
	// them. The reasoning above lists only focus, and this is what it missed.
	//
	// Not offered as the explanation of anything: this check was seen to fail
	// once in fifteen runs and then did not reproduce in sixty-three more,
	// eighteen of them with six suites running at once. A pending timer in a
	// fixture that compares two frames is wrong on its own terms, and the
	// diagnostic below is what will name the cause if it happens again.
	table->doItemsLayout();                       // the public form; execute... is protected
	QCoreApplication::processEvents();
	CellBuffer before(grid_cols, grid_rows), after(grid_cols, grid_rows);
	render_once(win, before);

	InputRouter router(&win);
	router.on_key({0, QStringLiteral("a"), false, false, false});
	QCoreApplication::processEvents();
	render_once(win, after);

	const int typed_cells = after.diff_cells(before);
	const QRegion typed_damage = after.diff(before);
	printf("info: one keystroke dirties %d of %d cells\n",
	       typed_cells, grid_cols * grid_rows);
	// The ceiling is eight rather than the one this measures, so that a
	// second cell for a wide cluster, or a field that scrolls its text by a
	// column, is not a failure. What the check is about is the order of
	// magnitude: a keystroke that repaints a screen costs 12000 cells here,
	// and no headroom short of that hides one.
	CHECK(typed_cells >= 1 && typed_cells <= 8,
	      "one keystroke dirties a bounded handful of cells (F9)");

	const QRect edit_cells(edit->geometry().x() / cw, edit->geometry().y() / ch,
	                       edit->geometry().width() / cw, edit->geometry().height() / ch);
	// Named, not just counted. This check failed about one run in fifteen
	// and the condition alone said only that a rectangle was not inside
	// another one -- which is the shape of failure that costs an afternoon
	// of hypotheses, and suite_cells' CHECK macro carries the same lesson.
	if (!edit_cells.contains(typed_damage.boundingRect())) {
		printf("info: damage %d,%d %dx%d is not inside edit %d,%d %dx%d\n",
		       typed_damage.boundingRect().x(), typed_damage.boundingRect().y(),
		       typed_damage.boundingRect().width(),
		       typed_damage.boundingRect().height(),
		       edit_cells.x(), edit_cells.y(),
		       edit_cells.width(), edit_cells.height());
		int shown = 0;
		for (int y = 0; y < grid_rows && shown < 8; ++y)
			for (int x = 0; x < grid_cols && shown < 8; ++x) {
				if (edit_cells.contains(QPoint(x, y))) continue;
				const Cell &a = after.at(x, y), &b = before.at(x, y);
				if (a.ch == b.ch && a.attrs == b.attrs && a.fg == b.fg
				    && a.bg == b.bg)
					continue;
				printf("info:   cell %d,%d was '%s' now '%s'\n", x, y,
				       qPrintable(b.ch), qPrintable(a.ch));
				++shown;
			}
	}
	CHECK(edit_cells.contains(typed_damage.boundingRect()),
	      "keystroke damage stays inside the widget that changed (section 11)");

	// ------------------- damage is proportional to change, not to grid size
	// section 11's cost claim cannot be asserted as a duration without the
	// flakiness this file exists to avoid, and CellBuffer exposes no counter
	// of cells examined -- the scan is O(cells) as the design says. What is
	// assertable, and what actually decides what a frame costs a terminal, is
	// the size of the damage handed to the backend: it must follow what
	// changed and must not grow with the grid.
	CellBuffer one_changed(grid_cols, grid_rows);
	render_once(win, one_changed);
	one_changed.put_cluster(7, 3, QStringLiteral("X"));
	const QRegion one_damage = one_changed.diff(after);
	CHECK(one_damage.rectCount() == 1 && one_changed.diff_cells(after) == 1
	      && one_damage.boundingRect() == QRect(7, 3, 1, 1),
	      "one changed cell in a 200x60 frame yields one one-cell rect");

	CellBuffer small_a(20, 6), small_b(20, 6);
	small_b.put_cluster(7, 3, QStringLiteral("X"));
	const QRegion small_damage = small_b.diff(small_a);
	CHECK(small_damage.rectCount() == one_damage.rectCount()
	      && small_b.diff_cells(small_a) == one_changed.diff_cells(after)
	      && small_damage.boundingRect() == one_damage.boundingRect(),
	      "the same change in a 20x6 frame yields the identical damage");

	CellBuffer run_a(grid_cols, grid_rows), run_b(grid_cols, grid_rows);
	run_b.text(30, 12, QStringLiteral("hello"));
	const QRegion run_damage = run_b.diff(run_a);
	CHECK(run_damage.rectCount() == 1
	      && run_damage.boundingRect() == QRect(30, 12, 5, 1),
	      "a changed run is one rect spanning the run, not the row");

	// ------------------------------------------- what a frame costs the WIRE
	// The other half of section 11's budget, and the half nothing measured.
	// Everything above is what a frame costs to RENDER, in milliseconds, which
	// moves with the machine and is therefore printed. This is what it costs
	// to SEND, in bytes, which does not move at all -- so it is asserted.
	//
	// Measured, on a screen of text in two colours:
	//
	//      80x24    1920 cells    5425 bytes   one-cell change   5453
	//     200x60   12000 cells   33361 bytes   one-cell change  33389
	//
	// A keystroke costs a whole screen. present() takes a damage region and
	// ignores it -- "full-frame emission: measured cheap; damage-limited
	// output arrives with DEC 2026 bracketing in later polish" is the comment
	// it opens with -- while the diff that would have avoided it is computed
	// and asserted three checks up, at one cell. The change is 28 bytes LARGER
	// than the frame it edits, because the changed cell breaks an SGR run.
	//
	// It was written as a CHARACTERISATION check "meant to go red the day
	// damage-limited output lands". That day was 2026-09-04 and it did not go
	// red, which is worth recording rather than quietly editing: an empty
	// region still means the whole frame, because that is what every caller
	// meant by one, so this fixture measures a path that is still there and
	// still correct. A landing signal keyed on a check going red is keyed on
	// the old path DISAPPEARING, and it did not.
	//
	// What the entry was really waiting for is the sibling below: project.md's
	// next-steps list proposed an assertion comparing "damage-limited work
	// against full-redraw work" and there was no damage-limited work to
	// compare against. There is now, and the two live side by side -- the
	// same backend, the same two frames, one argument different.
	{
		QTemporaryDir tmp;
		if (!tmp.isValid()) {
			// One line per check this stands in for, because count-check
			// adds the skips back to the checks that ran. The nine came
			// from forcing this condition and reading the drop in the
			// pass count -- an earlier two came from reading the block,
			// which missed the seven in the scopes below.
			printf("SKIP: no temporary directory, so a one-cell "
			       "change's damage cost is untested\n");
			printf("SKIP: no temporary directory, so that cost "
			       "against an edit with no region is untested\n");
			printf("SKIP: no temporary directory, so a damaged "
			       "kitty frame's size is untested\n");
			printf("SKIP: no temporary directory, so its tile "
			       "corner and placement id are untested\n");
			printf("SKIP: no temporary directory, so a damaged "
			       "pixel frame's size is untested\n");
			printf("SKIP: no temporary directory, so its "
			       "addressing at the damaged cell is untested\n");
			printf("SKIP: no temporary directory, so the changed "
			       "cell's row and glyph are untested\n");
			printf("SKIP: no temporary directory, so a full "
			       "frame's size against its cells is untested\n");
			printf("SKIP: no temporary directory, so a one-cell "
			       "change with no damage named is untested\n");
		} else {
			const QByteArray whole =
			    tmp.filePath(QStringLiteral("full.bin")).toUtf8();
			const QByteArray edited =
			    tmp.filePath(QStringLiteral("typed.bin")).toUtf8();
			const QByteArray limited =
			    tmp.filePath(QStringLiteral("damaged.bin")).toUtf8();
			// stdout goes to a FILE, and it is redirected BEFORE the backend
			// is constructed. Two reasons, and both were paid for elsewhere
			// in this tree: AnsiBackend takes the terminal in its constructor
			// when both ends are one, and a suite that grabs the screen
			// halfway through is one nobody can watch run; and a full 200x60
			// frame is 33 KB, which would block on a pipe or a pseudo-terminal
			// that nobody is draining.
			fflush(stdout);
			const int saved = ::dup(1);
			const int f1 = ::open(whole.constData(),
			                      O_WRONLY | O_CREAT | O_TRUNC, 0600);
			int f2 = -1, f3 = -1;
			if (f1 >= 0) {
				::dup2(f1, 1);
				AnsiBackend wire;
				wire.present(after, QRegion());
				fflush(stdout);
				f2 = ::open(edited.constData(),
				            O_WRONLY | O_CREAT | O_TRUNC, 0600);
				if (f2 >= 0) ::dup2(f2, 1);
				wire.present(one_changed, QRegion());
				fflush(stdout);
				fflush(stdout);
			}
			// The same edit again on a FRESH backend, after one full frame,
			// this time SAYING what changed, which is what the frame loop
			// does. Fresh because `wire` already shows the edit and would
			// rightly write nothing for it.
			if (f1 >= 0) {
				const int f0 = ::open("/dev/null", O_WRONLY);
				if (f0 >= 0) ::dup2(f0, 1);
				AnsiBackend told;
				told.present(after, QRegion());
				fflush(stdout);
				if (f0 >= 0) ::close(f0);
				f3 = ::open(limited.constData(),
				            O_WRONLY | O_CREAT | O_TRUNC, 0600);
				if (f3 >= 0) ::dup2(f3, 1);
				told.present(one_changed, one_changed.diff(after));
				fflush(stdout);
			}
			::dup2(saved, 1);
			::close(saved);
			if (f1 >= 0) ::close(f1);
			if (f2 >= 0) ::close(f2);
			if (f3 >= 0) ::close(f3);
			const qint64 full =
			    QFileInfo(QString::fromUtf8(whole)).size();
			const qint64 typed =
			    QFileInfo(QString::fromUtf8(edited)).size();
			const qint64 damaged =
			    QFileInfo(QString::fromUtf8(limited)).size();
			printf("info: 200x60 on the wire: %lld bytes, and %lld after a"
			       " one-cell change\n", (long long)full, (long long)typed);
			printf("info: the same change with the damage region: %lld"
			       " byte(s)\n", (long long)damaged);
			// The pair the characterisation check above was written waiting
			// for. Both directions, because "small" is satisfied by a
			// present() that wrote nothing at all -- which is exactly what an
			// empty region would produce if it meant "nothing changed"
			// instead of "everything".
			CHECK(damaged > 0 && damaged < 1000,
			      "a one-cell change with its damage region costs one addressed"
			      " run, not a screen");
			CHECK(damaged * 10 < full,
			      "and an order of magnitude less than the whole screen");
			// SMALL is not RIGHT, and the two checks above only measure
			// small. A run that addressed the wrong row, or emitted the
			// wrong glyph, weighs the same. The edit is 'X' at cell (7,3),
			// so the bytes must carry an address for ROW 4 -- one-based --
			// and the character itself.
			// The PIXEL path's half of the same question, and it was
			// untested: present_pixels() took a damage region and ignored
			// it, so the software-composite tier encoded the whole screen
			// every frame. It crops for the positional tiers now -- sixel
			// and iTerm2 paint at the cursor and leave no handle, so a
			// partial update is an address and a smaller encode.
			//
			// Driven directly rather than through the frame loop, because
			// the loop still passes the full region: this fixes the callee,
			// and the caller cannot compute the region until it remembers
			// where the overlays WERE. section 7.4 scopes that.
			{
				const QByteArray gfx_was = qgetenv("QTTY_GRAPHICS");
				qputenv("QTTY_GRAPHICS", "sixel");
				const QByteArray whole_px =
				    tmp.filePath(QStringLiteral("px-full.bin")).toUtf8();
				const QByteArray part_px =
				    tmp.filePath(QStringLiteral("px-part.bin")).toUtf8();
				const QImage screen = rasterize(after, QGuiApplication::font(),
				                                TerminalGround::unanswered());
				fflush(stdout);
				const int keep = ::dup(1);
				const int p1 = ::open(whole_px.constData(),
				                      O_WRONLY | O_CREAT | O_TRUNC, 0600);
				int p2 = -1;
				if (p1 >= 0) {
					::dup2(p1, 1);
					AnsiBackend px;
					px.present_pixels(screen, QRegion());
					fflush(stdout);
					p2 = ::open(part_px.constData(),
					            O_WRONLY | O_CREAT | O_TRUNC, 0600);
					if (p2 >= 0) ::dup2(p2, 1);
					px.present_pixels(screen, QRegion(7, 3, 1, 1));
					fflush(stdout);
				}
				::dup2(keep, 1);
				::close(keep);
				if (p1 >= 0) ::close(p1);
				if (p2 >= 0) ::close(p2);
				if (gfx_was.isEmpty()) qunsetenv("QTTY_GRAPHICS");
				else                   qputenv("QTTY_GRAPHICS", gfx_was);

				// The same for kitty, which does it by tiles rather than by
				// cropping: a placement may only reuse an id where its
				// rectangle repeats, so the screen is a fixed grid and the
				// damaged tiles are replaced. Cell (7,3) with four-cell
				// tiles is the tile at (4,0), so the run addresses row 1,
				// column 5 -- the tile's corner, not the cell's.
				qputenv("QTTY_GRAPHICS", "kitty");
				const QByteArray kw =
				    tmp.filePath(QStringLiteral("k-full.bin")).toUtf8();
				const QByteArray kp =
				    tmp.filePath(QStringLiteral("k-part.bin")).toUtf8();
				fflush(stdout);
				const int kkeep = ::dup(1);
				const int k1 = ::open(kw.constData(),
				                      O_WRONLY | O_CREAT | O_TRUNC, 0600);
				int k2 = -1;
				if (k1 >= 0) {
					::dup2(k1, 1);
					AnsiBackend kx;
					kx.present_pixels(screen, QRegion());
					fflush(stdout);
					k2 = ::open(kp.constData(),
					            O_WRONLY | O_CREAT | O_TRUNC, 0600);
					if (k2 >= 0) ::dup2(k2, 1);
					kx.present_pixels(screen, QRegion(7, 3, 1, 1));
					fflush(stdout);
				}
				::dup2(kkeep, 1);
				::close(kkeep);
				if (k1 >= 0) ::close(k1);
				if (k2 >= 0) ::close(k2);
				const qint64 k_full = QFileInfo(QString::fromUtf8(kw)).size();
				const qint64 k_part = QFileInfo(QString::fromUtf8(kp)).size();
				printf("info: a kitty pixel frame: %lld bytes whole, %lld for"
				       " one damaged tile\n",
				       (long long)k_full, (long long)k_part);
				CHECK(k_full > 0 && k_part > 0 && k_part * 10 < k_full,
				      "a damaged kitty frame is an order of magnitude smaller"
				      " than the whole screen");
				QFile kf(QString::fromUtf8(kp));
				QByteArray kbytes;
				if (kf.open(QIODevice::ReadOnly)) kbytes = kf.readAll();
				// Small is not right, and a tile addressed at the cell
				// rather than at its own corner would be off by three. Both
				// directions: the tile's corner present AND the cell's own
				// address absent, because a run that addressed both would
				// satisfy a bare contains(). The frame still opens with a
				// bare home, which is why this is contains() and not
				// startsWith().
				CHECK(kbytes.contains("\033[1;5H")
				      && !kbytes.contains("\033[4;8H")
				      && kbytes.contains(",p="),
				      "and it addresses the tile's corner and carries a"
				      " placement id, which is what lets it be replaced");

				const qint64 px_full =
				    QFileInfo(QString::fromUtf8(whole_px)).size();
				const qint64 px_part =
				    QFileInfo(QString::fromUtf8(part_px)).size();
				printf("info: a %dx%d pixel frame: %lld bytes whole, %lld for"
				       " one cell\n", grid_cols, grid_rows,
				       (long long)px_full, (long long)px_part);
				// Both directions. "Smaller" alone is satisfied by a tier
				// that emitted nothing, and "the whole screen is big" alone
				// says nothing about the crop.
				CHECK(px_full > 0 && px_part > 0 && px_part * 10 < px_full,
				      "a damaged pixel frame is an order of magnitude smaller"
				      " than the whole screen");
				QFile pf(QString::fromUtf8(part_px));
				QByteArray pbytes;
				if (pf.open(QIODevice::ReadOnly)) pbytes = pf.readAll();
				// Small is not right, the same lesson as the text path: a
				// crop at the wrong place weighs the same. The damage names
				// cell (7,3), so the bytes address row 4, column 8.
				CHECK(pbytes.startsWith("\033[4;8H"),
				      "and it is addressed at the damaged cell, not at home");
			}

			QFile got(QString::fromUtf8(limited));
			QByteArray bytes;
			if (got.open(QIODevice::ReadOnly)) bytes = got.readAll();
			// The column is not pinned: a run backs up to the start of a
			// wide cluster, so the address may legitimately name an earlier
			// column than the changed cell. The ROW cannot move.
			CHECK(bytes.contains("\033[4;") && bytes.contains("X"),
			      "and it addresses the changed cell's row and carries its"
			      " glyph");
			// The premise, because a ratio between two empty files is 1 and
			// would satisfy the check below without anything having been sent.
			CHECK(full > qint64(grid_cols) * grid_rows,
			      "a full frame on the wire is bigger than its cell count");
			// An absolute floor as well as the ratio, and the sabotage is
			// what put it there: truncating every frame to 120 bytes -- a
			// stand-in for the damage-limited output this is watching for --
			// reddened the premise above and left the ratio GREEN, because it
			// shrank both sides equally. A ratio between two numbers from the
			// same code path cannot see a uniform change.
			//
			// 1000 bytes is twenty times what one cell can possibly need: a
			// cursor address, an SGR, a cluster and a reset come to under
			// fifty. So this says what it means -- the wire carries orders of
			// magnitude more than the damage does.
			//
			// The other side, which this once characterised the opposite
			// way: with no damage named, a one-cell change cost a whole
			// frame. The backend now writes what differs from what it last
			// wrote (8.811), so the empty region costs what the edit costs.
			CHECK(typed > 0 && typed < 1000
			      && one_changed.diff_cells(after) == 1,
			      "and a one-cell change costs one run even when the caller"
			      " names no damage, the backend knowing what it wrote");
		}
	}

	// ---------------------------------------- the 5000 rows are not painted
	// Why a 5000-row model is affordable at all: the view asks the model only
	// for the rows that fit. If that ever stops being true the render cost
	// starts tracking the model rather than the grid, and the number printed
	// below stops meaning anything.
	CHECK(buffer_contains(first, QStringLiteral("r0c0")),
	      "the table's first row is painted");
	CHECK(!buffer_contains(first, QStringLiteral("r400c0")),
	      "rows past the bottom of the grid are not painted");

	// ----------------------------------------------------- reported numbers
	CellBuffer scratch(grid_cols, grid_rows);
	const double render_ms = best_milliseconds(20, [&] { render_once(win, scratch); });
	const double diff_ms = best_milliseconds(50, [&] { (void)scratch.diff(first); });

	// The 80x24 dialog is here to anchor the number above to the one
	// design.md actually published: F9's 0.16 ms was measured on a dialog at
	// 80x24, on Qt 6.4 under offscreen. Without it the 200x60 figure is a
	// number with nothing to compare against, on a different Qt and a
	// different machine.
	QDialog dialog;
	auto *dv = new QVBoxLayout(&dialog);
	dv->setContentsMargins(0, 0, 0, 0);
	dv->setSpacing(0);
	dv->addWidget(new QCheckBox(QStringLiteral("Enable telemetry"), &dialog));
	dv->addWidget(new QRadioButton(QStringLiteral("Daily"), &dialog));
	dv->addWidget(new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel,
	                                   &dialog));
	dv->addStretch();
	dialog.setAttribute(Qt::WA_DontShowOnScreen);
	dialog.resize(GridMetrics::cells(80, 24));
	dialog.show();
	QCoreApplication::processEvents();
	CellBuffer dialog_frame(80, 24);
	const double dialog_ms = best_milliseconds(20, [&] { render_once(dialog, dialog_frame); });

	printf("info: render 200x60 with %d table rows: %.3f ms (best of 20)\n",
	       table_rows, render_ms);
	printf("info: diff  200x60: %.3f ms (best of 50)\n", diff_ms);
	printf("info: render 80x24 dialog: %.3f ms (best of 20; design.md F9 says 0.16)\n",
	       dialog_ms);
	// The pixel path's render cost. The full rasterise is what the frame
	// loop pays on its FIRST frame and whenever the grid resizes; it paid it
	// every frame until the picture was kept between them, and this number
	// is why -- 18 ms against section 11's 16 ms budget, before a byte is
	// encoded.
	//
	// The second number is what a damaged frame costs now: the same
	// rasteriser over one cell of an image that already exists. The pair is
	// the point, since the first alone reads as the per-frame cost and has
	// not been that since the buffer was kept.
	const double raster_ms =
	    best_milliseconds(20, [&] {
		    rasterize(after, QGuiApplication::font(),
		              TerminalGround::unanswered());
	    });
	QImage kept = rasterize(after, QGuiApplication::font(),
	                        TerminalGround::unanswered());
	const double raster_cell_ms = best_milliseconds(20, [&] {
		rasterize_into(kept, after, QGuiApplication::font(), QRect(7, 3, 1, 1),
		               TerminalGround::unanswered());
	});
	printf("info: rasterize 200x60 to pixels: %.3f ms whole, %.3f ms for one"
	       " damaged cell (best of 20)\n", raster_ms, raster_cell_ms);
	printf("info: section 11 budget is 16 ms local, 50 ms over ssh -- read the "
	       "five numbers above against it\n");

	// The one duration that is asserted, and the ceiling is deliberately
	// absurd: ten times the whole 16 ms local frame budget, and roughly two
	// orders of magnitude above what this measures. A machine running four
	// other builds stretches a 1.3 ms render to 2.4 ms -- measured, not
	// guessed -- so nothing short of a real order-of-magnitude regression,
	// the kind that would put a full-frame render outside the budget on any
	// machine, can trip it. A tighter number would be a truer statement of
	// the budget and a test that goes red for reasons that are not the code's.
	// The one duration that is asserted, and it is skipped under an
	// instrument that multiplies durations. Valgrind runs this suite about
	// twenty times slower, which is exactly the order-of-magnitude regression
	// the ceiling was chosen to catch -- so under it the check measures
	// valgrind and nothing else. Said out loud rather than silently relaxed:
	// a threshold quietly widened for one environment stops being a threshold
	// anywhere.
	if (!qEnvironmentVariableIsEmpty("QTTY_UNDER_VALGRIND")) {
		printf("SKIP: the frame-budget ceiling measures the instrument under"
		       " valgrind, not the code\n");
	} else {
		CHECK(render_ms < 160.0,
		      "a full 200x60 frame renders inside ten times the local budget");
	}

	// AN IDLE TERMINAL STAYS SILENT, and the case that tests it is the one
	// an ordinary application is likeliest to leave on the screen: an
	// INDETERMINATE progress bar. Fusion animates one, so the widget
	// repaints at 60 Hz for as long as the job runs -- measured, 72 paint
	// events in 1.2 seconds against 0 from a determinate bar beside it.
	//
	// None of that may reach the wire, and this is what says so. The cells
	// of an unknown-length bar do not change: CE_ProgressBar draws it as a
	// shaded run with no phase in it, so every frame the animation asks for
	// diffs to nothing and the backend is handed nothing. A terminal over
	// ssh therefore sees silence rather than 60 frames a second.
	//
	// THE CONTROL IS THE HALF THAT MAKES IT EVIDENCE. "Zero frames" passes
	// exactly as loudly from a frame loop that is not running at all, so the
	// same window, the same backend and the same instrument are then asked
	// for a change that MUST produce a frame.
	{
		struct Counter : ITerminalBackend {
			int frames = 0;
			long damaged = 0;
			QSize size() const override { return QSize(20, 4); }
			Capabilities capabilities() const override { return {}; }
			void present(const CellBuffer &, const QRegion &d) override {
				++frames;
				for (const QRect &r : d) damaged += long(r.width()) * r.height();
			}
			void set_cursor(std::optional<QPoint>, CursorShape) override {}
			void set_event_sink(ITerminalEventSink *) override {}
			void resume() override {}
			void suspend() override {}
		};
		QWidget win;
		win.setAttribute(Qt::WA_DontShowOnScreen);
		win.resize(GridMetrics::cells(20, 4));
		auto *v = new QVBoxLayout(&win);
		auto *busy = new QProgressBar;
		busy->setRange(0, 0);
		auto *known = new QProgressBar;
		known->setRange(0, 10);
		known->setValue(5);
		v->addWidget(busy);
		v->addWidget(known);
		win.show();
		QCoreApplication::processEvents();
		InputRouter router(&win);
		Compositor comp(&win, &router);
		Counter back;
		FrameScheduler sched(&back, &comp, &win);
		sched.render_now();
		back.frames = 0;
		back.damaged = 0;

		// 200 ms is twelve frame intervals at the 16 ms section 11 coalesces
		// to, so an animation reaching the wire has a dozen chances to be
		// seen. Bounded by a single-shot timer rather than by a loop that
		// decides for itself when to stop.
		QEventLoop idle;
		QTimer::singleShot(200, &idle, &QEventLoop::quit);
		idle.exec();
		printf("info: an indeterminate progress bar asked the frame loop for"
		       " %d frame(s) over 200 ms of doing nothing\n", back.frames);
		CHECK(back.frames == 0 && back.damaged == 0,
		      "an animation that changes no cell reaches no terminal, so a "
		      "busy progress bar costs an idle session nothing on the wire");

		known->setValue(7);
		QEventLoop moved;
		QTimer::singleShot(200, &moved, &QEventLoop::quit);
		moved.exec();
		CHECK(back.frames > 0 && back.damaged > 0,
		      "while a bar whose value really moved does reach it, which is "
		      "what says the silence above was the animation and not a frame "
		      "loop that had stopped");
	}

	// A BACKEND THAT STILL OWES THE SCREEN SOMETHING is handed the frame it
	// is owed, although no cell changed. The sixel and iTerm2 settle is the
	// case: it draws the half-block mosaic while a placement scrolls and the
	// real pixels once movement stops -- and that frame carries exactly the
	// cells the mosaic did, so the diff the check above relies on calls it
	// empty and the loop drops it. Measured as a scroll that ends and never
	// sharpens, with both halves of the seam innocent: the compositor built
	// the right frame and the backend was never handed it.
	//
	// ASKED AT THE SEAM rather than through the graphics stack, for the
	// reason the check above uses a progress bar. The question is whether
	// the scheduler sends a frame it can see no reason for, and a double
	// that answers deferred_ms() states the reason in one line.
	//
	// THE CONTROL IS THE SAME SHAPE and is the half that makes this
	// evidence: a loop sending a frame every tick regardless would satisfy
	// the first assertion exactly as loudly, so the same window, the same
	// double and the same instrument are then asked with nothing owed.
	{
		struct Owing : ITerminalBackend {
			int frames = 0;
			int owed = 0;
			QSize size() const override { return QSize(20, 4); }
			Capabilities capabilities() const override { return {}; }
			void present(const CellBuffer &, const QRegion &) override {
				++frames;
			}
			void set_cursor(std::optional<QPoint>, CursorShape) override {}
			void set_event_sink(ITerminalEventSink *) override {}
			void resume() override {}
			void suspend() override {}
			int deferred_ms() const override { return owed; }
		};
		QWidget win;
		win.setAttribute(Qt::WA_DontShowOnScreen);
		win.resize(GridMetrics::cells(20, 4));
		auto *v = new QVBoxLayout(&win);
		auto *still = new QProgressBar;
		still->setRange(0, 10);
		still->setValue(3);
		v->addWidget(still);
		win.show();
		QCoreApplication::processEvents();
		InputRouter router(&win);
		Compositor comp(&win, &router);
		Owing back;
		FrameScheduler sched(&back, &comp, &win);
		sched.render_now();

		// WAITED FOR RATHER THAN TIMED, because the wakeup is the 100 ms idle
		// tick the scheduler starts in its constructor and a fixed window
		// measures the machine as much as the library. Measured at load 12
		// this saw two frames in 300 ms where the arithmetic says three, and
		// the machine this runs on reaches load 170 with other work on it --
		// so a window that is three ticks wide is one a loaded box can empty.
		// A ceiling of two seconds keeps the failure a failure; the loop ends
		// on the first frame, so a healthy run pays one tick.
		back.owed = 50;
		back.frames = 0;
		QElapsedTimer waited;
		waited.start();
		while (back.frames == 0 && waited.elapsed() < 2000)
			QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
		const int while_owed = back.frames;
		const qint64 took = waited.elapsed();

		back.owed = 0;
		back.frames = 0;
		QEventLoop quiet;
		QTimer::singleShot(300, &quiet, &QEventLoop::quit);
		quiet.exec();
		const int while_quiet = back.frames;

		printf("info: a backend saying it is owed a frame was handed %d after"
		       " %lld ms, and %d over 300 ms once it said it was owed none\n",
		       while_owed, qlonglong(took), while_quiet);
		CHECK(while_owed > 0 && while_quiet == 0,
		      "a backend that still owes the screen something is handed a "
		      "frame although no cell changed, and is handed none once it "
		      "stops saying so");
	}

	return fails;
}

// ---------------------------------------------------------------- the soak
//
// THE ONE FAULT CLASS NO CHECK IN THIS SUITE CAN SEE. Every check is short
// and accumulation needs length, so section 0c has carried a soak since
// 2026-09-04 -- 5000 frames, flat to the kilobyte -- as PROSE describing a
// program that was never kept. That section opens by saying a measurement
// without its command is one nobody can re-take, and the soak was the one
// entry that broke it: every other names a make target or a grep.
//
// So it is a mode of this binary now, reachable as `--soak` or `make soak`.
//
// THE TIER IS FORCED, and without that the whole exercise is empty: with no
// terminal answering, negotiate_graphics() settles on half-blocks, nothing
// is uploaded, and the caches this is watching are never touched. The leak
// mechanism section 0c names is a hundred distinct upload keys against a
// cache capped at sixteen, which only exists on a tier that uploads.
//
// The backend writes escapes to descriptor 1, so that is pointed at
// /dev/null for the run and restored before the report -- otherwise the
// report is inside the frames it is reporting on.
static long rss_kb() {
	FILE *f = fopen("/proc/self/statm", "r");
	if (!f) return -1;
	long total = 0, resident = 0;
	const int got = fscanf(f, "%ld %ld", &total, &resident);
	fclose(f);
	if (got != 2) return -1;
	return resident * (sysconf(_SC_PAGESIZE) / 1024);
}

int run_soak() {
	const QByteArray had_force = qgetenv("QTTY_GRAPHICS");
	qputenv("QTTY_GRAPHICS", "kitty");

	const int frames = 5000;
	QVector<QPair<int, long>> marks;
	const int keep_out = ::dup(1);
	const int devnull = ::open("/dev/null", O_WRONLY);
	fflush(stdout);
	if (devnull >= 0) ::dup2(devnull, 1);
	{
		Qtty::AnsiBackend backend;
		Qtty::CellBuffer frame(80, 24);
		QPixmap art(GridMetrics::cw() * 2, GridMetrics::ch() * 2);
		for (int i = 0; i < frames; ++i) {
			frame.text(0, 0, QStringLiteral("frame %1").arg(i));
			frame.text(0, 1, QStringLiteral("cell %1").arg(i % 97));
			// A NEW IDENTITY every fifty frames, which is what makes this a
			// soak rather than a long idle: fill() detaches the pixmap, so
			// cacheKey() changes and the backend sees an image it has never
			// uploaded. A hundred of them over the run.
			if (i % 50 == 0) {
				art.fill(QColor(i % 256, (i / 7) % 256, 90));
				Qtty::CellImage ci;
				ci.key = quint64(art.cacheKey());
				ci.cell_rect = QRect(2, 2, 2, 2);
				ci.pixmap = art;
				frame.images = QVector<Qtty::CellImage>{ci};
			}
			backend.present(frame, QRegion(0, 0, frame.cols(), frame.rows()));
			if (i % 1000 == 0 || i == frames - 1)
				marks.append(qMakePair(i, rss_kb()));
		}
	}
	// THE INSTRUMENT, before the result is believed. Section 0c's own note
	// says flat to the kilobyte is exactly flat enough to be suspicious, so
	// the reader is tested: touching 60 MB has to move it and freeing has to
	// give it back. A frozen number reads as a perfect program.
	//
	// THE BLOCK HAS TO BE READ, not merely written, and the first version of
	// this was not: `block` was malloc'd, memset and freed without anything
	// ever looking at it, so at -Os the compiler removed the allocation and
	// the probe reported that touching 60 MB moved the reading by 0 kB.
	// Which the check then correctly called a broken instrument -- it was
	// broken, and it was this line rather than /proc. A dead store is how an
	// instrument that cannot fail gets written.
	const long before = rss_kb();
	const size_t probe = 60u * 1024 * 1024;
	char *block = static_cast<char *>(malloc(probe));
	volatile char sink = 0;
	if (block) {
		memset(block, 1, probe);
		for (size_t k = 0; k < probe; k += 4096)
			sink = char(sink + block[k]);
	}
	const long touched = rss_kb();
	free(block);
	const long released = rss_kb();

	fflush(stdout);
	if (keep_out >= 0) ::dup2(keep_out, 1);
	if (devnull >= 0) ::close(devnull);
	if (keep_out >= 0) ::close(keep_out);
	if (had_force.isEmpty()) qunsetenv("QTTY_GRAPHICS");
	else qputenv("QTTY_GRAPHICS", had_force);

	for (const auto &m : marks)
		printf("frame %5d  rss %7ld kB\n", m.first, m.second);
	const long warm = marks.size() > 1 ? marks[1].second : -1;
	const long end = marks.isEmpty() ? -1 : marks.last().second;
	printf("growth after warm-up: %ld kB over %d frames\n",
	       (warm < 0 || end < 0) ? -1 : end - warm,
	       frames - (marks.size() > 1 ? marks[1].first : 0) - 1);
	printf("instrument: %ld kB -> %ld kB touched -> %ld kB freed"
	       " (checksum %d, which is what stops the touch being elided)\n",
	       before, touched, released, int(sink));
	if (touched - before < 50000) {
		printf("FAIL: touching 60 MB moved the reading by %ld kB, so the"
		       " reading is not measuring memory and the flatness above"
		       " means nothing\n", touched - before);
		return 1;
	}
	printf("PASS: the instrument responds, so the growth figure is the"
	       " program's\n");
	return 0;
}
