// suite_widgets -- section 17.2 Channel A coverage: targeted asserts per widget plus
// the widgets_gallery snapshot.
#include <qtty/qtty.h>
#include "logged.h"
#include "out_of_reach.h"
#include <qtty/delegate.h>
#include "src/core/bidi.h"
#include "src/runtime/terminal_owner.h"
#include "src/runtime/early_dialog.h"
#include "src/render/root_paint.h"
#include "src/standard_icons.h"
#include <QtWidgets>
#include <QUndoStack>
#include <QUndoView>
#include <QUndoCommand>
#include <QDataWidgetMapper>
#include <cstdio>
#include <functional>
#include <memory>

using namespace Qtty;

static int fails = 0;
static bool g_record = false;
// The failure carries the condition that was false, not only the sentence.
// A message that cannot separate the hypotheses it will generate guarantees
// the guessing: twice in one day an assertion here had to be diagnosed by
// adding a temporary print, which is the proof that what it printed was not
// enough. Named by the beerssh session, which paid two container runs and
// three wrong theories for the same lesson.
#define CHECK(c, m) do { if (c) printf("PASS: %s\n", m); \
                         else { printf("FAIL: %s\n      condition: %s\n", \
                                       m, #c); ++fails; } } while (0)

static bool buffer_contains(const CellBuffer &b, const QString &glyph) {
	for (int y = 0; y < b.rows(); ++y)
		for (int x = 0; x < b.cols(); ++x)
			if (b.at(x, y).ch == glyph) return true;
	return false;
}

static QPoint findText(const CellBuffer &b, const QString &s) {
	// Braced throughout, deliberately. tool/style_gate.py mis-nests a braceless
	// loop whose body opens a block -- it drops the braceless level at the inner
	// closing brace and then reports the following lines a tab too deep. This
	// function previously worked around that by indenting one line with two tabs
	// and four spaces, which is the mixed tab-then-space indent code-style.md
	// rule 2 forbids and which the gate accepts because it counts leading tabs.
	// Bracing is the honest fix: correct code that passes for the right reason.
	// The defect is signalled in claude-guidelines rather than worked around
	// further.
	for (int y = 0; y < b.rows(); ++y) {
		for (int x = 0; x + s.size() <= b.cols(); ++x) {
			bool ok = true;
			for (int i = 0; i < s.size(); ++i) {
				if (b.at(x + i, y).ch != QString(s[i])) { ok = false; break; }
			}
			if (ok) return {x, y};
		}
	}
	return {-1, -1};
}

// An item as a list in a popup draws it, with the border it stands beside.
// Qt 5 gives such a list its older QItemDelegate, which draws a row without
// asking the style, so there it has no indent.
static QString popup_item(const char *name) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
	return QStringLiteral("\u2502 ") + QLatin1String(name);
#else
	return QStringLiteral("\u2502") + QLatin1String(name);
#endif
}

static void show(QWidget &w, int cols, int rows) {
	w.setAttribute(Qt::WA_DontShowOnScreen);
	w.resize(GridMetrics::cells(cols, rows));
	w.show();
	QCoreApplication::processEvents();
}

// A delegate that reaches the style at no point at all: it writes its label
// through QPainter and never calls CE_ItemViewItem. That is what an
// application painting its own rows does, and it is the fixture that
// SEPARATES the two sites an alternating band is written at. The default
// delegate and CellItemDelegate both end up in CE_ItemViewItem, so neither
// can say whether the row panel the VIEW draws carries the band; this one
// can, because the row panel is the only thing that runs.
class OwnPaintDelegate : public QStyledItemDelegate {
public:
	using QStyledItemDelegate::QStyledItemDelegate;
	void paint(QPainter *p, const QStyleOptionViewItem &opt,
	           const QModelIndex &index) const override {
		p->drawText(opt.rect, Qt::AlignLeft | Qt::AlignVCenter,
		            index.data(Qt::DisplayRole).toString());
	}
};

// What qtty says of a style sheet's font. A function, qInstallMessageHandler()
// taking nothing else.
static QStringList s_sheet_said;
static void keep_sheet_words(QtMsgType, const QMessageLogContext &,
                             const QString &m) {
	if (m.contains(QLatin1String("style sheet"))) s_sheet_said.append(m);
}

// Controls read and pressed as a user does, after a review of the style: what
// is drawn against what a press reaches, and what is left out of a control at
// the size it asks for.
static void controls_reviewed() {
	const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
	const auto up = [](QWidget &w, int cols, int rows) {
		w.setAttribute(Qt::WA_DontShowOnScreen);
		w.resize(GridMetrics::cells(cols, rows));
		w.show();
		QCoreApplication::processEvents();
		CellBuffer b(cols, rows);
		render_once(w, b);
		return b;
	};
	const auto row_of = [](const CellBuffer &b, int y) {
		QString line;
		for (int x = 0; x < b.cols(); ++x) line += b.at(x, y).ch;
		return line;
	};
	const auto press = [](QWidget &w, int x, int y) {
		InputRouter router(&w);
		MouseEvent m;
		m.cell = QPoint(x, y);
		m.button = 1;
		m.press = true;
		router.on_mouse(m);
		m.press = false;
		m.release = true;
		router.on_mouse(m);
		QCoreApplication::processEvents();
	};
	const QString handle = QStringLiteral("\u25cf");
	const QString thumb = QStringLiteral("\u2588");

	// ------------------------------------------------ what a press reaches
	{
		int beside = 0, pressed = 0;
		for (const bool mirrored : { false, true }) {
			for (const Qt::Orientation way : { Qt::Horizontal, Qt::Vertical }) {
				const bool down = way == Qt::Vertical;
				QSlider s(way);
				if (mirrored) s.setLayoutDirection(Qt::RightToLeft);
				s.setRange(0, 100);
				const int cols = down ? 1 : 22, rows = down ? 10 : 1;
				up(s, cols, rows);
				for (int i = 0; i < qMax(cols, rows); ++i) {
					const QPoint at(down ? 0 : i, down ? i : 0);
					press(s, at.x(), at.y());
					CellBuffer b(cols, rows);
					render_once(s, b);
					++pressed;
					if (b.at(at.x(), at.y()).ch != handle) ++beside;
				}
			}
		}
		printf("info: %d of %d presses left a slider's handle in another"
		       " cell\n", beside, pressed);
		CHECK(pressed == 64 && beside == 0,
		      "a slider's handle stands in the cell pressed, up, down and"
		      " mirrored");
	}
	{
		const auto after = [&](int x) {
			QScrollBar bar(Qt::Horizontal);
			bar.setLayoutDirection(Qt::RightToLeft);
			bar.setRange(0, 100);
			bar.setPageStep(20);
			bar.setSingleStep(5);
			up(bar, 30, 1);
			bar.setValue(50);
			press(bar, x, 0);
			return bar.value();
		};
		const int left = after(0), before = after(3);
		const int behind = after(26), right = after(29);
		printf("info: a mirrored bar at 50 goes to %d, %d, %d and %d\n",
		       left, before, behind, right);
		CHECK(left == 55 && right == 45,
		      "the left arrow of a mirrored scroll bar goes left");
		CHECK(before == 70 && behind == 30,
		      "and its track pages towards the press");
	}
	{
		QDial dial;
		dial.setRange(0, 100);
		up(dial, 30, 5);
		int beside = 0;
		for (int x = 0; x < 30; ++x) {
			press(dial, x, 2);
			CellBuffer b(30, 5);
			render_once(dial, b);
			if (b.at(x, 2).ch != handle) ++beside;
		}
		press(dial, 0, 2);
		const int low = dial.value();
		press(dial, 29, 2);
		printf("info: a dial pressed at its ends is %d and %d, and %d of 30"
		       " presses miss\n", low, dial.value(), beside);
		CHECK(beside == 0 && low == 0 && dial.value() == 100
		      && !dial.isSliderDown(),
		      "a dial takes the value of the column pressed, from end to end");
	}

	// ------------------------------------------------------- long ranges
	{
		const int far = 200000000;
		QSlider s(Qt::Horizontal);
		s.setRange(0, far);
		s.setValue(far / 4 * 3);
		const int at = int(row_of(up(s, 41, 1), 0).indexOf(handle));
		QDial d;
		d.setRange(0, far);
		d.setValue(far / 4 * 3);
		const int dial_at = int(row_of(up(d, 41, 1), 0).indexOf(handle));
		CHECK(at == 30 && dial_at == 30,
		      "a slider and a dial over a long range stand where their value"
		      " is");
		QScrollBar bar(Qt::Horizontal);
		bar.setRange(0, far);
		bar.setPageStep(far);
		bar.setValue(far / 4 * 3);
		const QString drawn = row_of(up(bar, 42, 1), 0);
		QStyleOptionSlider o;
		o.initFrom(&bar);
		o.orientation = Qt::Horizontal;
		o.minimum = 0;
		o.maximum = far;
		o.pageStep = far;
		o.sliderPosition = o.sliderValue = bar.value();
		const QRect hit = bar.style()->subControlRect(QStyle::CC_ScrollBar, &o,
		    QStyle::SC_ScrollBarSlider, &bar);
		printf("info: a long bar [%s], its thumb pressed at %d for %d\n",
		       qPrintable(drawn), hit.left() / cw, hit.width() / cw);
		CHECK(drawn.count(thumb) == 20 && drawn.indexOf(thumb) == 16,
		      "a scroll bar over a long range has its thumb where and as long"
		      " as it should be");
		CHECK(hit == QRect(16 * cw, 0, 20 * cw, ch),
		      "and is pressed there");
	}

	// ---------------------------------------------------- an item's lines
	for (const bool delegate : { false, true }) {
		QListWidget list;
		list.setFrameShape(QFrame::NoFrame);
		list.setWordWrap(true);
		list.setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
		// Qt 5 measures beside a bar that may come, and draws without one.
		list.setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
		if (delegate) list.setItemDelegate(new CellItemDelegate(&list));
		list.addItem(QStringLiteral("Wrap this long item over lines"));
		list.addItem(QStringLiteral("one\ntwo"));
		list.addItem(QStringLiteral("after"));
		const CellBuffer b = up(list, 16, 8);
		QStringList rows;
		for (int y = 0; y < 6; ++y) rows << row_of(b, y).trimmed();
		printf("info: a wrapping list%s [%s]\n",
		       delegate ? " with the delegate" : "",
		       qPrintable(rows.join(QLatin1Char('|'))));
		const bool all = rows == QStringList({ QStringLiteral("Wrap this long"),
		    QStringLiteral("item over lines"), QStringLiteral("one"),
		    QStringLiteral("two"), QStringLiteral("after"), QString() });
		if (delegate)
			CHECK(all, "and so has one that CellItemDelegate draws");
		else
			CHECK(all, "an item has a row for each of its lines, and a view that"
			      " wraps breaks a long one between its words");
	}
	{
		QTableWidget table(2, 1);
		table.setFrameShape(QFrame::NoFrame);
		table.horizontalHeader()->hide();
		table.setColumnWidth(0, 12 * cw);
		table.setItem(0, 0, new QTableWidgetItem(QStringLiteral("mid")));
		table.setItem(1, 0, new QTableWidgetItem(
		    QStringLiteral("one two three four five six seven")));
		table.setRowHeight(0, 3 * ch);
		table.setRowHeight(1, 2 * ch);
		const CellBuffer b = up(table, 20, 6);
		CHECK(row_of(b, 1).contains(QStringLiteral("mid"))
		      && row_of(b, 1).startsWith(QLatin1Char('1')),
		      "a tall row's words stand where the item's alignment has them,"
		      " and the row's number beside them");
		CHECK(row_of(b, 3).contains(QStringLiteral("one two"))
		      && row_of(b, 4).contains(QStringLiteral("three four\u2026")),
		      "and what has no more rows is elided in the last");
	}
	for (const bool delegate : { false, true }) {
		QTableWidget table(40, 1);
		if (delegate) table.setItemDelegate(new CellItemDelegate(&table));
		for (int i = 0; i < 40; ++i)
			table.setItem(i, 0, new QTableWidgetItem(QStringLiteral("r")));
		table.setItem(3, 0, new QTableWidgetItem(QStringLiteral("a\nb")));
		up(table, 20, 30);
		table.resizeRowsToContents();
		const int one = table.rowHeight(0), two = table.rowHeight(3);
		printf("info: rows sized to contents%s are %d and %d px, a cell %d\n",
		       delegate ? " by the delegate" : "", one, two, ch);
		if (delegate)
			CHECK(one == ch && two == 2 * ch,
			      "and so are the rows CellItemDelegate measures");
		else
			CHECK(one == ch && two == 2 * ch,
			      "a table's rows sized to their contents are whole cells,"
			      " the grid's pixel in them");
	}

	// ------------------------------------- all of it at the size asked for
	const auto asked = [&](QWidget &w) {
		return row_of(up(w, (w.sizeHint().width() + cw - 1) / cw, 1), 0);
	};
	const QString wide = QStringLiteral("\u65e5\u672c\u8a9e\u30c6\u30ad\u30b9"
	                                    "\u30c8");
	const auto has = [&](const QString &row, const QString &text) {
		// A wide character's second cell reads as nothing in a row.
		return row.contains(text);
	};
	{
		QSpinBox s;
		s.setSpecialValueText(QStringLiteral("Auto"));
		const QString row = asked(s);
		printf("info: a special value [%s]\n", qPrintable(row));
		CHECK(has(row, QStringLiteral("[Auto\u25b4\u25be]")),
		      "a spin box is wide enough for its special value");
		QSpinBox plain;
		plain.setRange(0, 99);
		CHECK(plain.sizeHint().width() == 6 * cw,
		      "and an ordinary one no wider than it was");
	}
	{
		QSpinBox s;
		s.setSuffix(wide);
		QComboBox c;
		c.addItem(wide);
		QPushButton p(wide);
		p.setMenu(new QMenu(&p));
		const QString spin = asked(s), combo = asked(c), button = asked(p);
		printf("info: in wide characters [%s] [%s] [%s]\n", qPrintable(spin),
		       qPrintable(combo), qPrintable(button));
		CHECK(has(spin, wide) && spin.endsWith(QStringLiteral("\u25b4\u25be]")),
		      "a spin box is wide enough for a suffix in wide characters");
		CHECK(has(combo, wide) && combo.endsWith(QStringLiteral("\u25be]")),
		      "a combo box is wide enough for an item in them, and its arrow");
		CHECK(has(button, wide) && button.endsWith(QStringLiteral("\u25be>")),
		      "and a button for its words and the mark of its menu");
	}
	{
		QTabBar bar;
		bar.setShape(QTabBar::RoundedEast);
		bar.setTabsClosable(true);
		bar.addTab(QStringLiteral("Document"));
		bar.addTab(QStringLiteral("Other"));
		const CellBuffer b = up(bar, 10, 4);
		CHECK(row_of(b, 0) == QStringLiteral("[Document]")
		      && row_of(b, 1).contains(QStringLiteral("\u2715")),
		      "a tab on the right has its close button under its name, not in"
		      " it");
	}
	{
		QMenu menu;
		menu.addSection(QStringLiteral("Editing"));
		menu.addAction(QStringLiteral("Cut"));
		menu.addSection(QStringLiteral("A long name of a section"));
		menu.addAction(QStringLiteral("Zoom"));
		const CellBuffer b = up(menu, (menu.sizeHint().width() + cw - 1) / cw, 7);
		const QString said = b.to_text();
		printf("info: a menu of sections\n%s", qPrintable(said));
		CHECK(said.contains(QStringLiteral(" Editing \u2500"))
		      && said.contains(QStringLiteral(" A long name of a section \u2500")),
		      "a menu's section has its name on its rule, whole");
	}
	{
		QProgressBar bar;
		bar.setValue(50);
		bar.setFormat(QString());
		const QString silent = row_of(up(bar, 20, 1), 0);
		bar.setFormat(QStringLiteral("%p%"));
		CellBuffer b(20, 1);
		render_once(bar, b);
		CHECK(!silent.contains(QLatin1Char('%'))
		      && row_of(b, 0).contains(QStringLiteral("50%")),
		      "a progress bar given an empty format has no words");
	}
	{
		QTableWidget table(1, 2);
		table.setFrameShape(QFrame::NoFrame);
		table.verticalHeader()->hide();
		table.setColumnWidth(0, 10 * cw);
		QPixmap red(16, 16);
		red.fill(Qt::red);
		table.setHorizontalHeaderItem(0, new QTableWidgetItem(
		    qApp->style()->standardIcon(QStyle::SP_MediaPlay), QString()));
		table.setHorizontalHeaderItem(1, new QTableWidgetItem(
		    QIcon(red), QStringLiteral("Name")));
		const QString head = row_of(up(table, 24, 3), 0);
		printf("info: headings with icons [%s]\n", qPrintable(head));
		CHECK(head.indexOf(QStringLiteral("\u25ba")) == 1
		      && head.indexOf(QStringLiteral("Name")) == 14,
		      "a heading shows its icon, before its words");
	}
	{
		const auto title = [&](Qt::Alignment at) {
			QGroupBox g(QStringLiteral("Title"));
			g.setCheckable(true);
			g.setAlignment(at);
			return int(row_of(up(g, 29, 3), 0).indexOf(QStringLiteral("[x] Title")));
		};
		const int left = title(Qt::AlignLeft), middle = title(Qt::AlignHCenter);
		const int right = title(Qt::AlignRight);
		printf("info: a checkable group's title at %d, %d and %d\n",
		       left, middle, right);
		CHECK(left == 0 && middle == 10 && right == 20,
		      "a group box's title keeps its check box beside it, wherever it"
		      " is aligned");
	}
	{
		QCommandLinkButton link(QStringLiteral("Link"),
		                        QStringLiteral("Some description text"));
		const CellBuffer b = up(link, 17, 4);
		CHECK(row_of(b, 0).trimmed() == QStringLiteral("Link")
		      && row_of(b, 1).trimmed() == QStringLiteral("Some")
		      && row_of(b, 2).trimmed() == QStringLiteral("description")
		      && row_of(b, 3).trimmed() == QStringLiteral("text"),
		      "a command link loses no word of its description");
		QCommandLinkButton other(wide, QStringLiteral("What"));
		const CellBuffer c = up(other, 20, 3);
		CHECK(row_of(c, 0).contains(wide)
		      && row_of(c, 1).contains(QStringLiteral("What")),
		      "nor its title, in wide characters");
	}
}

int suite_widgets() {
	fails = 0;
	// A FIXED-WIDTH TABLE LOSES QT'S SEPARATORS AS SOON AS IT HAS AN
	// EMPTY ROW, AND GAINS A RULE WHERE EACH ONE IS.
	//
	// polish() takes a table's grid over only where there is drift to fix
	// -- a ResizeToContents column, whose width comes from
	// sizeHintForColumn() and so carries Qt's one grid pixel. A table whose
	// widths the application set is deliberately left alone, and the reason
	// recorded there is that taking it over "would cost it Qt's separators
	// while grid_sep_cells() declines to draw ours: a loss on both sides
	// for a defect it does not have".
	//
	// Measured, that premise holds only while every row is populated. One
	// variable, the row count, on a table with items in row 0 and nothing
	// else changed:
	//
	//     1 row     | a       | b       |     Qt's separators, as claimed
	//     3 rows    | a         b             no separator at all
	//               |--------------------     and a rule where row 1 is
	//               |--------------------     and another for row 2
	//
	// Both have showGrid() true and neither carries `_qtty_grid`, so this
	// is Qt's own grid on a table qtty deliberately did not touch -- not a
	// separator qtty failed to draw. That property is ASSERTED already,
	// by "the grid is taken over only where a column's width comes from
	// this style", with a sabotage entry of its own, so this block adds no
	// check of it: the measurement is what is new here, not the property. Turning showGrid off removes the rules
	// and the separators together, which is the control: with it off, row 0
	// reads `a         b` and rows 1 and 2 are blank.
	//
	// So a fixed-width table gets Qt's separators or stray horizontal
	// rules depending on whether anything has filled its rows, and an
	// unpopulated table -- a model not yet loaded, a QTableWidget given a
	// rowCount before its items -- shows a rule per empty row. On a
	// character grid that reads as a stray rule, which is the shape
	// netcfgd reported from a real window.
	//
	// REPORTED, NOT ASSERTED, and not fixed: what a table's borders become
	// on a cell grid is one of the four questions 0b carries as a single
	// decision, and this is a measurement against it rather than a new
	// question. 8.751.
	{
		for (int rows : {1, 3}) {
			QWidget win;
			auto *v = new QVBoxLayout(&win);
			auto *t = new QTableWidget(rows, 2, &win);
			t->setHorizontalHeaderLabels({QStringLiteral("key"),
			                              QStringLiteral("value")});
			t->verticalHeader()->hide();
			t->setItem(0, 0, new QTableWidgetItem(QStringLiteral("a")));
			t->setItem(0, 1, new QTableWidgetItem(QStringLiteral("b")));
			v->addWidget(t);
			show(win, 40, 8);
			CellBuffer b(40, 8);
			render_once(win, b);
			const QStringList out = b.to_text().split(QLatin1Char('\n'));
			int seps = 0, rules = 0;
			for (const QString &line : out) {
				if (line.contains(QStringLiteral("a"))
				    && line.contains(QStringLiteral("b")))
					seps = line.count(QStringLiteral("\u2502")) - 2;
				if (line.count(QStringLiteral("\u2500")) > 10
				    && !line.contains(QStringLiteral("\u250c"))
				    && !line.contains(QStringLiteral("\u2514")))
					++rules;
			}
			printf("info: a %d-row fixed-width table draws %d separator(s) "
			       "in its populated row and %d rule(s) elsewhere; "
			       "showGrid %s, taken over %s\n",
			       rows, seps, rules, t->showGrid() ? "on" : "off",
			       t->property("_qtty_grid").isValid() ? "yes" : "no");
		}
	}
	// A FRAME SHOWN BEFORE IT IS LAID OUT CACHES A TEN-PIXEL INSET AND
	// KEEPS IT. The same class as 8.747 on a second consumer: QFrame
	// computes four frame widths from SE_ShapedFrameContents in
	// QFramePrivate::updateStyledFrameWidths() and caches them, and Qt
	// calls that from a style change, a parent change, Polish,
	// setFrameStyle, setLineWidth and setMidLineWidth -- never from a
	// resize. So whatever this style answers before a layout has run is
	// what the widget keeps.
	//
	// The usual path is safe and for a good reason rather than by luck:
	// a frame is normally polished at 640x480 or larger, where the
	// `>= 3 * ch` branch applies and its four insets are CONSTANT --
	// cw, ch, cw, ch at any height. Measured: polish at 640x480 gives
	// (10, 19, 10, 19) and it survives the layout.
	//
	// The fall-through is not. A frame resized under three rows and shown
	// lands past both branches, takes the base style's answer, and caches
	// PM_DefaultFrameWidth on all four sides -- ten pixels, where a row
	// is nineteen. Measured at 30, 40 and 56 pixels tall: born
	// (10, 10, 10, 10) and still (10, 10, 10, 10) after growing to eight
	// rows. A viewport ten pixels down a nineteen-pixel row is exactly
	// the fault this arm was written to fix, section 16.3's cell-safety
	// broken permanently by a question asked early.
	//
	// 56 is not an arbitrary probe: the arm's own comment records a combo
	// box popup whose margins collapsed from 76 px to 56, "three rows
	// less one pixel and no longer a whole number of anything".
	//
	// The second branch already guards this case -- `height() % ch == 0`
	// is there to keep it away from a widget nothing has sized -- and the
	// fall-through past it does not, which is the whole defect.
	//
	// THE OBVIOUS FIX WAS TRIED AND IT COSTS A MEASURED CASE. Answering
	// the unlaid-out query with constant insets, the way 8.747 does for
	// the group box, breaks "a popup is a whole number of rows tall":
	// the combo popup SIZES itself from this same rectangle while it is
	// unlaid-out, and a smaller contents rect shrinks it -- 76 px became
	// 86 px with a remainder of 10. So the unlaid-out query has a sizing
	// consumer as well as a caching one, and one rectangle cannot serve
	// both. 8.749 carries the three options and whose they are; the
	// vertical half is reported rather than asserted until one is
	// chosen.
	{
		const int ch = GridMetrics::ch(), cw = GridMetrics::cw();
		for (int h : {30, 40, 56}) {
			QWidget host;
			auto *hv = new QVBoxLayout(&host);
			auto *f = new QTableWidget(1, 1);
			f->resize(200, h);
			f->setAttribute(Qt::WA_DontShowOnScreen);
			f->show();
			QCoreApplication::processEvents();
			hv->addWidget(f);
			host.setAttribute(Qt::WA_DontShowOnScreen);
			host.resize(GridMetrics::cells(40, 8));
			host.show();
			QCoreApplication::processEvents();
			const QMargins m = f->contentsMargins();
			// ASSERTED IN BOTH AXES SINCE 8.771. It was reported and not
			// asserted while the vertical half was a defect nobody had
			// chosen how to fix: a CHECK would have failed the gate on it,
			// and asserting the numbers it actually produced would have
			// pinned the defect. The print stays, because the numbers are
			// what a reader wants when this does fail.
			printf("info: a frame shown at %d px caches margins "
			       "%d,%d,%d,%d and keeps them at %d px; one row is %d "
			       "and one column %d\n",
			       h, m.left(), m.top(), m.right(), m.bottom(),
			       f->height(), ch, cw);
			CHECK(m.left() == cw && m.right() == cw
			      && m.top() == ch && m.bottom() == ch,
			      "a frame shown before a layout sized it insets its "
			      "viewport by whole cells once it is grown, in both axes");
		}

		// ONCE PER FRAME, WHICH THE MARGINS CANNOT SHOW. The insets above
		// would look right whether the style was re-asked once or on every
		// resize for ever, and the second costs a repolish per resize for
		// the life of the application. The count is the only way to tell
		// them apart from outside, which is why GridSnap publishes one.
		{
			const int before = GridSnap::frames_repolished();
			QWidget host;
			auto *hv = new QVBoxLayout(&host);
			auto *f = new QTableWidget(1, 1);
			f->resize(200, 40);
			f->setAttribute(Qt::WA_DontShowOnScreen);
			f->show();
			QCoreApplication::processEvents();
			hv->addWidget(f);
			host.setAttribute(Qt::WA_DontShowOnScreen);
			host.resize(GridMetrics::cells(40, 8));
			host.show();
			QCoreApplication::processEvents();
			const int once = GridSnap::frames_repolished() - before;
			host.resize(GridMetrics::cells(40, 12));
			QCoreApplication::processEvents();
			const int twice = GridSnap::frames_repolished() - before;
			printf("info: a frame born off the grid was re-asked %d time(s)"
			       " and %d after a second resize\n", once, twice);
			CHECK(once >= 1 && twice == once,
			      "a frame's insets are re-asked once and not again, so a"
			      " resize cannot cost a repolish for ever");
		}

		// AND A SHAPE THE STYLE DOES NOT CORRECT, which is the case that
		// makes "off the grid" the wrong test. An HLine's inset comes from
		// the base style and is one pixel; the style leaves it alone,
		// because its correction applies only where the base inset is
		// PM_DefaultFrameWidth on both edges. A mechanism keyed on "not a
		// whole row" would therefore re-ask for this frame on every resize
		// for the life of the application, and the frame would look no
		// different either way -- so only a count can see it.
		{
			QWidget host;
			auto *hv = new QVBoxLayout(&host);
			auto *line = new QFrame;
			line->setFrameShape(QFrame::HLine);
			line->resize(200, 40);
			line->setAttribute(Qt::WA_DontShowOnScreen);
			line->show();
			QCoreApplication::processEvents();
			hv->addWidget(line);
			host.setAttribute(Qt::WA_DontShowOnScreen);
			host.resize(GridMetrics::cells(40, 8));
			host.show();
			QCoreApplication::processEvents();
			const int before = GridSnap::frames_repolished();
			for (int rows : {10, 12, 14}) {
				host.resize(GridMetrics::cells(40, rows));
				QCoreApplication::processEvents();
			}
			printf("info: an HLine frame insets by %d and was re-asked %d"
			       " time(s) over three resizes\n",
			       line->contentsMargins().top(),
			       GridSnap::frames_repolished() - before);
			CHECK(GridSnap::frames_repolished() == before,
			      "a frame shape the style does not correct is never"
			      " re-asked, however often it is resized");
		}

		// AND A TOP-LEVEL FRAME, which the mechanism's first version
		// excluded along with every other window. It is the CACHING
		// consumer like any child -- only the popup family sizes itself
		// from this rectangle -- and it is reachable: in a terminal under
		// three rows tall every top-level is born under three rows, so
		// growing the terminal would leave each one holding a ten-pixel
		// inset for life. 8.778.
		{
			QTableWidget top(1, 1);
			top.resize(200, 40);
			top.setAttribute(Qt::WA_DontShowOnScreen);
			top.show();
			QCoreApplication::processEvents();
			top.resize(GridMetrics::cells(40, 8));
			QCoreApplication::processEvents();
			const QMargins m = top.contentsMargins();
			printf("info: a top-level frame born at 40 px caches margins"
			       " %d,%d,%d,%d and is %d px tall\n",
			       m.left(), m.top(), m.right(), m.bottom(), top.height());
			CHECK(m.top() == ch && m.bottom() == ch,
			      "a top-level frame grown onto the grid insets its"
			      " viewport by whole rows too");
		}
	}
	// A TITLED GROUP BOX'S CONTENTS MARGINS ARE COMPUTED ONCE, FROM A
	// WIDGET THAT IS STILL 100x30. QGroupBox asks this style for
	// SC_GroupBoxContents in its constructor -- from setTitle(), by way of
	// calculateFrame() -- and turns the answer into contents margins it
	// caches for the widget's whole life. Nothing asks again on a resize.
	//
	// At that moment the box has a fresh widget's default 100x30: one and a
	// half rows, too short to hold a title row, the frame's top row and a
	// row of contents. The rectangle this style computes therefore lies
	// entirely BELOW the option's rect, subControlRect()'s funnel
	// intersects the two, and the result is empty -- which QGroupBox reads
	// as margins of (0, 0, width, height).
	//
	// Measured on netcfgd's own nesting, a 48x11-cell box: margins
	// (0, 0, 100, 30) where (10, 38, 10, 19) was due. The contents then
	// start on the title's own row and lose ten columns at the right, so
	// the child's frame paints over the title -- "interface" rendered as a
	// bare "i" -- and over the frame's top row, which turned the header
	// into "|-network|-security|". The child's own bottom rule went with
	// it, which is the stray rule netcfgd reported under the last row.
	//
	// 8.476's sweep could not see it: it resizes each box to four rows,
	// where the rectangle is comfortably inside the option's rect, so the
	// funnel never fires. The same shape as every other hole this run has
	// found -- something between the break and the assertion supplies the
	// right answer, here the size the question is asked at.
	//
	// So this asks the widget what it CACHED, at a real size, which is the
	// only question whose answer an application depends on.
	{
		const int ch = GridMetrics::ch(), cw = GridMetrics::cw();
		QWidget win;
		auto *v = new QVBoxLayout(&win);
		auto *g = new QGroupBox(QStringLiteral("interface"), &win);
		v->addWidget(g);
		auto *gv = new QVBoxLayout(g);
		auto *t = new QTableWidget(2, 3, g);
		t->horizontalHeader()->setSectionResizeMode(
		    QHeaderView::ResizeToContents);
		t->verticalHeader()->hide();
		t->setHorizontalHeaderLabels({QStringLiteral("network"),
			QStringLiteral("security"), QStringLiteral("credential")});
		t->setItem(0, 0, new QTableWidgetItem(QStringLiteral("Cafe")));
		gv->addWidget(t);
		show(win, 50, 11);
		const QMargins m = g->contentsMargins();
		CHECK(m.top() == 2 * ch,
		      "a titled group box keeps a title row and a frame row above "
		      "its contents, at the size it is shown rather than the size "
		      "it was born");
		CHECK(m.left() == cw && m.right() == cw,
		      "and one column of frame on each side of them");
		CHECK(m.bottom() == ch,
		      "and one row of frame below them");
		CHECK(t->y() == 2 * ch,
		      "so the first child of a titled group box starts two rows "
		      "below the box's own top");
		CellBuffer b(50, 11);
		render_once(win, b);
		CHECK(findText(b, QStringLiteral("interface")).y() >= 0,
		      "and the title survives whole, rather than being painted "
		      "over by the child's frame");
		// The control that separates the two reserved rows: an untitled box
		// has no title row to spend, so a top margin of one row is the
		// right answer there and the wrong one above.
		QWidget bare_win;
		auto *bv = new QVBoxLayout(&bare_win);
		auto *bare = new QGroupBox(&bare_win);
		bv->addWidget(bare);
		auto *bgv = new QVBoxLayout(bare);
		bgv->addWidget(new QLabel(QStringLiteral("x"), bare));
		show(bare_win, 50, 11);
		CHECK(bare->contentsMargins().top() == ch,
		      "while an untitled group box reserves the frame row alone");
	}
	// A STYLE SHEET TAKES A CONTROL'S TERMINAL AFFORDANCE AWAY. Nothing
	// in this tree mentioned style sheets before 8.86, and they are a
	// very common way a Qt application styles itself.
	//
	// Measured, a ten-cell push button at three settings:
	//
	//     no sheet                       <Hi>
	//     background/border/padding      Hi      -- the brackets are gone
	//     color: red                             -- nothing at all
	//
	// A QLabel with the same colour rule is unharmed, so this is about
	// controls rather than about drawing. The brackets are how a terminal
	// user knows a thing is a button, so the first row is not decoration:
	// a styled button still takes Enter and still shows focus, and NOTHING
	// ON SCREEN SAYS IT IS A BUTTON.
	//
	// PINNED AS MEASURED, NOT AS WANTED. Qt's style-sheet machinery takes
	// drawing over from the application style, which is what it is for;
	// what this check exists to catch is the behaviour CHANGING, in either
	// direction, since 0b carries the question of whether qtty should
	// notice a sheet at all.
	{
		const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
		const auto render = [&](QWidget &w) {
			w.setFixedSize(10 * cw, ch);
			show(w, 12, 2);
			CellBuffer b(12, 2);
			render_once(w, b);
			GridGuard::reset();
			return b.to_text().trimmed();
		};
		QPushButton plain(QStringLiteral("Hi"));
		QPushButton boxed(QStringLiteral("Hi"));
		boxed.setStyleSheet(QStringLiteral(
		    "background-color: red; border: 2px solid blue; padding: 6px;"));
		QPushButton tinted(QStringLiteral("Hi"));
		tinted.setStyleSheet(QStringLiteral("color: red;"));
		QLabel lab(QStringLiteral("Hi"));
		lab.setStyleSheet(QStringLiteral("color: red;"));

		const QString a1 = render(plain), a2 = render(boxed);
		const QString a3 = render(tinted), a4 = render(lab);
		printf("info: a button draws [%s]; with a box-model sheet [%s];"
		       " with a colour sheet [%s]; a label with one [%s]\n",
		       qPrintable(a1), qPrintable(a2), qPrintable(a3),
		       qPrintable(a4));
		// The colour-only one drew nothing at all on Qt 6, and the words
		// without their brackets on Qt 5.
		CHECK(a1 == QStringLiteral("<Hi>") && a3 == QStringLiteral("<Hi>")
		      && a4 == QStringLiteral("Hi"),
		      "a button that a style sheet only colours is a button still");
		// A SHEET THAT SAYS NOTHING OF THE BUTTON LEAVES IT AS IT IS, its menu's
		// arrow too: the brackets were there twice, `<OK>    >`. One that pads
		// it has two rows of it, and the brackets were in the wrong one.
		const auto button_with = [&](const char *sheet, int rows, bool menu) {
			QWidget host;
			QPushButton b(QStringLiteral("Hi"), &host);
			QMenu choices;
			if (menu) b.setMenu(&choices);
			b.setStyleSheet(QString::fromLatin1(sheet));
			b.setGeometry(cw, 0, 10 * cw, rows * ch);
			show(host, 12, rows);
			CellBuffer had(12, rows);
			render_once(host, had);
			GridGuard::reset();
			return had.to_text().split(QLatin1Char('\n'));
		};
		const QString plain_menu = button_with("", 1, true).value(0);
		CHECK(plain_menu.contains(QStringLiteral("Hi\u25be>"))
		      && button_with("QLabel{color:red}", 1, true).value(0) == plain_menu
		      && button_with("QLabel{color:red}", 1, false).value(0)
		         == button_with("", 1, false).value(0),
		      "a button under a sheet that is not about it has its brackets once");
		const QStringList padded = button_with("padding:2px", 2, false);
		CHECK(padded.value(0).trimmed().isEmpty()
		      && padded.value(1).startsWith(QStringLiteral(" <"))
		      && padded.value(1).contains(QStringLiteral("Hi"))
		      && padded.value(1).trimmed().endsWith(QLatin1Char('>')),
		      "and one with padding has them in the row of its words");

		// A round corner is as good as a square one, wherever Qt draws it from.
		const auto boxed_with = [&](int radius) {
			QLabel l(QStringLiteral("Hi"));
			l.setAlignment(Qt::AlignCenter);
			l.setStyleSheet(QStringLiteral("border:1px solid #888;"
			                               "border-radius:%1px").arg(radius));
			show(l, 12, 3);
			CellBuffer had(12, 3);
			render_once(l, had);
			GridGuard::reset();
			return had.to_text();
		};
		bool all_round = boxed_with(0).contains(QChar(0x250C));
		for (const int radius : {2, 4, 6, 8, 10})
			all_round = all_round && boxed_with(radius) == boxed_with(0);
		CHECK(all_round, "a border with round corners is closed at all four");

		// The ground a program gives a field to say it is wrong.
		const auto ground_of = [&](QWidget &w) {
			// In a window, since a window's own ground is Qt's to draw.
			QWidget host;
			w.setParent(&host);
			w.setGeometry(0, 0, 12 * cw, ch);
			show(host, 12, 1);
			CellBuffer had(12, 1);
			render_once(host, had);
			w.setParent(nullptr);
			GridGuard::reset();
			for (int x = 0; x < 12; ++x)
				if (had.at(x, 0).bg != had.at(0, 0).bg) return Color();
			return had.at(0, 0).bg;
		};
		const Color pink = Color::rgb(qRgb(255, 204, 204));
		const QString wrong = QStringLiteral("background:#ffcccc");
		QLineEdit by_sheet(QStringLiteral("x")), by_palette(QStringLiteral("x"));
		QPalette pal = by_palette.palette();
		pal.setColor(QPalette::Base, QColor(255, 204, 204));
		by_palette.setPalette(pal);
		by_sheet.setStyleSheet(wrong);
		QSpinBox spin;
		spin.setPalette(pal);
		QComboBox combo;
		combo.addItem(QStringLiteral("x"));
		combo.setStyleSheet(QStringLiteral("QComboBox{%1}").arg(wrong));
		QPushButton push(QStringLiteral("x"));
		push.setStyleSheet(QStringLiteral("QPushButton{%1}").arg(wrong));
		CHECK(ground_of(by_sheet) == pink && ground_of(by_palette) == pink,
		      "a field has the ground its program gives it, to say it is wrong");
		CHECK(ground_of(spin) == pink, "and a spin box, the whole of it");
		QWidget page_of_its_own;
		QPalette paper;
		paper.setColor(QPalette::Window, QColor(255, 204, 204));
		page_of_its_own.setPalette(paper);
		page_of_its_own.setAutoFillBackground(true);
		QLineEdit glass(QStringLiteral("x"), &page_of_its_own);
		paper.setColor(QPalette::Base, Qt::transparent);
		glass.setPalette(paper);
		glass.setGeometry(cw, 0, 8 * cw, ch);
		show(page_of_its_own, 12, 1);
		CellBuffer through(12, 1);
		render_once(page_of_its_own, through);
		GridGuard::reset();
		CHECK(through.at(0, 0).bg == pink && through.at(4, 0).bg == pink,
		      "and one whose paper is glass has the ground under it");
		CHECK(ground_of(combo) == pink && ground_of(push) == pink,
		      "and a combo box and a button");

		// Chinese in a field too long for it, which took the brackets away.
		QWidget page;
		QLineEdit wide(QString::fromUtf8("a\u6f22\u5b57\u6f22\u5b57\u6f22\u5b57"
		                                 "\u6f22\u5b57\u6f22\u5b57"), &page);
		bool closed = true;
		for (int cells = 8; cells <= 9; ++cells) {
			wide.setGeometry(cw, 0, cells * cw, ch);
			show(page, 14, 1);
			for (const int at : {0, 4, 7, 11}) {
				wide.setCursorPosition(at);
				CellBuffer had(14, 1);
				render_once(page, had);
				closed = closed && had.at(1, 0).ch == QStringLiteral("[")
				    && had.at(cells, 0).ch == QStringLiteral("]");
			}
		}
		GridGuard::reset();
		CHECK(closed, "a wide letter cut by a field's edge leaves its bracket");

		// A tool tip in HTML is a button's name without its tags.
		QToolButton icon_only;
		QPixmap dot(16, 16);
		dot.fill(Qt::red);
		icon_only.setIcon(dot);
		icon_only.setToolTip(QStringLiteral(
		    "<div style=\"white-space:pre\">Close <b>it</b></div>\nnow"));
		CHECK(render(icon_only) == QStringLiteral("[Close it]"),
		      "a button named by a tool tip in HTML has its words and no tags");

		// The rows of a form from designer, six pixels apart in nine.
		QWidget form_host;
		auto *const form = new QGridLayout(&form_host);
		form->setSpacing(6);
		form->setContentsMargins(9, 9, 9, 9);
		QVector<QWidget *> fields;
		for (int i = 0; i < 6; ++i) {
			auto *const field = new QSpinBox;
			fields << field;
			form->addWidget(new QLabel(QStringLiteral("Row")), i, 0);
			form->addWidget(field, i, 1);
		}
		show(form_host, 30, 6);
		bool rows_kept = form_host.minimumSizeHint().height() == 6 * ch;
		for (int i = 0; i < fields.size(); ++i)
			rows_kept = rows_kept && fields.at(i)->geometry().top() == i * ch
			    && fields.at(i)->height() == ch;
		GridGuard::reset();
		CHECK(rows_kept, "a form with spacing in pixels has a row for each of its rows");
		form->setVerticalSpacing(5);
		QCoreApplication::processEvents();
		CHECK(form->verticalSpacing() == 0 && form->horizontalSpacing() == cw,
		      "and one whose spacing is set while it is shown");

		// A theme that names its surfaces, where the terminal has sixteen colours.
		const CellTheme had_theme = theme();
		set_theme(CellTheme::from_palette(QApplication::palette()));
		QListWidget list;
		list.addItem(QStringLiteral("one"));
		list.addItem(QStringLiteral("two"));
		list.setCurrentRow(0);
		QWidget every;
		auto *const col = new QVBoxLayout(&every);
		col->addWidget(new QPushButton(QStringLiteral("Push")));
		col->addWidget(new QLineEdit(QStringLiteral("text")));
		col->addWidget(new QSpinBox);
		col->addWidget(&list);
		show(every, 20, 8);
		CellBuffer sixteen(20, 8);
		render_once(every, sixteen);
		int inked = 0, unseen = 0;
		for (int y = 0; y < 8; ++y)
			for (int x = 0; x < 20; ++x) {
				const Cell &one = sixteen.at(x, y);
				if (one.ch.trimmed().isEmpty()) continue;
				++inked;
				if (one.bg.kind() == Color::Default || one.fg.kind() == Color::Default
				    || one.fg.to_ansi16() == one.bg.to_ansi16()) ++unseen;
			}
		list.setParent(nullptr);
		set_theme(had_theme);
		GridGuard::reset();
		printf("info: %d inked cells, %d in the colour they stand on\n", inked, unseen);
		CHECK(inked > 40 && !unseen,
		      "with the palette for a theme all can be read in sixteen colours");
		CHECK(a2 == QStringLiteral("\u2500\u2500\u2500\u2500Hi\u2500\u2500\u2500\u2500"),
		      "and one it gives a border has the border, in one row of it");
	}


	// QGridLayout and QStackedWidget, neither of which this suite had ever
	// rendered, and both of which the consumers lean on: 37 uses of the
	// layout and 63 of the stack across the five Qt Widgets applications.
	{
		QWidget win;
		auto *g = new QGridLayout(&win);
		g->addWidget(new QLabel(QStringLiteral("Host")), 0, 0);
		g->addWidget(new QLineEdit(QStringLiteral("alpha")), 0, 1);
		g->addWidget(new QLabel(QStringLiteral("Port")), 1, 0);
		g->addWidget(new QSpinBox, 1, 1);
		// The spanning cell, which is what a grid layout does that a form
		// layout cannot, and the reason to render one at all.
		g->addWidget(new QPushButton(QStringLiteral("Connect")), 2, 0, 1, 2);
		show(win, 34, 6);
		CellBuffer b(34, 6);
		render_once(win, b);
		const QStringList rows = b.to_text().split(QLatin1Char('\n'));
		int host = -1, port = -1, conn = -1;
		for (int i = 0; i < rows.size(); ++i) {
			if (rows.at(i).contains(QStringLiteral("Host"))) host = i;
			if (rows.at(i).contains(QStringLiteral("Port"))) port = i;
			if (rows.at(i).contains(QStringLiteral("Connect"))) conn = i;
		}
		printf("info: grid layout -- Host row %d, Port row %d, Connect row"
		       " %d\n", host, port, conn);
		CHECK(host >= 0 && port > host && conn > port,
		      "a grid layout renders its rows in order, each on its own");
		// The spanning widget reaches past the field column's left edge,
		// which is what makes it a span rather than a third cell.
		const int field = rows.value(host).indexOf(QLatin1Char('['));
		CHECK(field > 0
		      && rows.value(conn).indexOf(QStringLiteral("<Connect>")) < field,
		      "and a widget spanning two columns starts left of the field "
		      "column rather than inside it");
		// The row spacing is UNEVEN and that is 7.8's decision showing
		// through rather than a defect: the layout puts its rows 33 px
		// apart on a 19 px grid, GridSnap rounds each to the nearest cell,
		// and 1.7 cells rounds to one gap and then to two. Recorded here
		// because a consumer will see it and nothing else says why.
		GridGuard::reset();
	}
	{
		QWidget win;
		auto *v = new QVBoxLayout(&win);
		auto *stack = new QStackedWidget;
		for (const char *t : { "PAGE-ONE", "PAGE-TWO" }) {
			auto *page = new QWidget;
			auto *pv = new QVBoxLayout(page);
			pv->addWidget(new QLabel(QString::fromLatin1(t)));
			stack->addWidget(page);
		}
		v->addWidget(stack);
		show(win, 30, 6);
		CellBuffer first(30, 6);
		render_once(win, first);
		stack->setCurrentIndex(1);
		QCoreApplication::processEvents();
		CellBuffer second(30, 6);
		render_once(win, second);
		const QString a = first.to_text(), b2 = second.to_text();
		// Both directions, because "the current page is drawn" passes
		// against a stack that draws every page on top of itself.
		//
		// What this defends is the DELEGATION rather than an arithmetic of
		// qtty's own: hidden children are skipped by `QWidget::render()`,
		// which `compose()` calls on the top level, so the property holds
		// because qtty hands the tree to Qt rather than walking it. That
		// is worth pinning precisely because the compositor DOES walk
		// children elsewhere -- for popups, modals and the priority pass --
		// and a change that composited children individually for damage
		// would put every page on the screen at once. No single-line
		// sabotage reddens this today; the fixture is here for the change
		// that would.
		CHECK(a.contains(QStringLiteral("PAGE-ONE"))
		      && !a.contains(QStringLiteral("PAGE-TWO")),
		      "a stacked widget draws its current page and not the ones "
		      "behind it");
		CHECK(b2.contains(QStringLiteral("PAGE-TWO"))
		      && !b2.contains(QStringLiteral("PAGE-ONE")),
		      "and changing the page changes what is drawn");
	}

	// A STATUS BAR, which nothing here had rendered either and which
	// netcfgd's main window uses -- `statusBar()->addWidget(status)`. It is
	// the one piece of a QMainWindow that carries text a user reads
	// continuously, so where it lands is the whole question: it must be the
	// LAST row and it must not collide with whatever the central widget put
	// at its bottom.
	//
	// That is not free. `QMainWindowLayout` splits the window in pixels
	// without regard to the cell, so the boundary falls mid-cell -- measured
	// on a 7-row window, the central widget gets 109 px of a 19 px grid and
	// the status bar starts there. The two still round onto separate rows,
	// and this check is what says so.
	{
		QMainWindow win;
		auto *c = new QWidget;
		auto *v = new QVBoxLayout(c);
		v->addWidget(new QLabel(QStringLiteral("Interfaces")));
		v->addStretch();
		v->addWidget(new QPushButton(QStringLiteral("Apply")));
		win.setCentralWidget(c);
		win.statusBar()->addWidget(new QLabel(QStringLiteral("wlan0 up")));
		show(win, 30, 7);
		CellBuffer b(30, 7);
		render_once(win, b);
		const QStringList rows = b.to_text().split(QLatin1Char('\n'));
		int apply = -1, status = -1;
		for (int i = 0; i < rows.size(); ++i) {
			if (rows.at(i).contains(QStringLiteral("Apply"))) apply = i;
			if (rows.at(i).contains(QStringLiteral("wlan0"))) status = i;
		}
		printf("info: main window -- Apply on row %d, status bar on row %d\n",
		       apply, status);
		CHECK(status >= 0 && apply >= 0 && status > apply,
		      "a status bar renders below the central widget's own last row "
		      "rather than in the same cell as it");
		// Qt's own furniture is off the grid here and cannot be placed from
		// the style -- 8.61 sizes it. Reset so the count this block leaves
		// is not attributed to whatever runs next, which is what the dock
		// block above does for the same reason.
		GridGuard::reset();
	}

	// QFormLayout, which nothing here had ever rendered. It is not an
	// exotic class: netcfgd, which vendors this library as a submodule,
	// uses it eleven times, and it is how nearly every settings dialog is
	// built.
	//
	// What a form layout IS, is the alignment: a label column sized to the
	// widest label and a field column that starts at one x for every row.
	// The width is computed in PIXELS from font metrics, so rounding it
	// onto cells is exactly where a grid can lose it -- and a form whose
	// fields start at four different columns still contains every widget,
	// so nothing but the alignment says it went wrong.
	{
		QWidget win;
		auto *form = new QFormLayout(&win);
		form->addRow(QStringLiteral("SSID"), new QLineEdit);
		form->addRow(QStringLiteral("Security"), new QComboBox);
		form->addRow(QStringLiteral("Priority"), new QSpinBox);
		show(win, 40, 8);
		CellBuffer b(40, 8);
		render_once(win, b);
		const QStringList rows = b.to_text().split(QLatin1Char('\n'));
		// Where each field begins, taken from the frame rather than from
		// the widgets: a check reading geometry would be asking Qt what it
		// intended, and the question is what reached the cells.
		QVector<int> starts;
		for (const QString &r : rows) {
			const int at = r.indexOf(QLatin1Char('['));
			if (at >= 0) starts.append(at);
		}
		printf("info: form fields begin at column(s)");
		for (int x : starts) printf(" %d", x);
		printf("\n");
		// The column alignment is printed and NOT asserted, which took a
		// sabotage to establish. QFormLayout gives every field one column,
		// so they share one pixel x, and one pixel x rounds to one cell x
		// -- the assertion holds by construction and tests Qt rather than
		// this library. Measured: with GridSnap::snap() returning its
		// argument unchanged the fields still land at 10, 10, 10. A check
		// that cannot fail is worse than none, so what is asserted below is
		// what qtty actually decides.
		CHECK(starts.size() == 3
		      && rows.value(0).contains(QStringLiteral("SSID"))
		      && rows.value(1).contains(QStringLiteral("Security"))
		      && rows.value(2).contains(QStringLiteral("Priority")),
		      "a form layout renders every row, each label on its own "
		      "field's row and each field drawn");
	}

	// combo: box + dropdown arrow
	{
		QComboBox combo;
		combo.addItems({"Alpha", "Beta"});
		show(combo, 20, 3);
		CellBuffer b(22, 4);
		render_once(combo, b);
		CHECK(buffer_contains(b, QStringLiteral("▾")), "combo draws dropdown arrow");
		CHECK(findText(b, QStringLiteral("Alpha")).x() >= 0, "combo label renders");
	}
	// progress bar: fill + percentage
	{
		QProgressBar pb;
		pb.setRange(0, 100); pb.setValue(50);
		show(pb, 20, 1);
		CellBuffer b(22, 2);
		render_once(pb, b);
		CHECK(buffer_contains(b, QStringLiteral("█")) && buffer_contains(b, QStringLiteral("░")),
		      "progress bar fills half");
		CHECK(findText(b, QStringLiteral("50%")).x() >= 0, "progress label centred");
	}
	// A font's emphasis at the sites GridStyle writes itself. Text that goes
	// through QPainter already carries it -- CellPaintEngine reads the
	// painter's font -- so a check on a QLabel would pass against a style
	// that does nothing, and did. These two are on labels the style writes.
	//
	// A pair again, for the reason the item-view checks are one: "the bold
	// button is bold" is satisfied by a style that bolds every button.
	{
		QFont bold = QApplication::font();
		bold.setBold(true);
		QWidget host;
		auto *lay = new QVBoxLayout(&host);
		auto *heavy = new QPushButton(QStringLiteral("heavy"), &host);
		heavy->setFont(bold);
		lay->addWidget(heavy);
		auto *light = new QPushButton(QStringLiteral("light"), &host);
		lay->addWidget(light);
		show(host, 24, 4);
		CellBuffer b(26, 5);
		render_once(host, b);
		const QPoint h = findText(b, QStringLiteral("heavy"));
		const QPoint l = findText(b, QStringLiteral("light"));
		CHECK(h.x() >= 0 && l.x() >= 0 && (b.at(h.x(), h.y()).attrs & Attr::Bold)
		      && !(b.at(l.x(), l.y()).attrs & Attr::Bold),
		      "a bold push button's label is bold and a plain one's is not");
	}
	// The menu bar is the case that settles WHICH font the answer comes from,
	// and it is why label_attrs() unions the widget's with the option's
	// rather than preferring one. Measured: QMenuBar leaves
	// QStyleOptionMenuItem::font at the application font, so an italic menu
	// bar read as plain while the option's font was taken as authoritative --
	// and a default menu action carries bold in the option and nowhere on the
	// widget. Neither font alone answers for both.
	{
		QFont ital = QApplication::font();
		ital.setItalic(true);
		QMenuBar bar;
		bar.addMenu(QStringLiteral("File"));
		bar.setFont(ital);
		show(bar, 24, 1);
		CellBuffer b(26, 2);
		render_once(bar, b);
		const QPoint f = findText(b, QStringLiteral("File"));
		CHECK(f.x() >= 0 && (b.at(f.x(), f.y()).attrs & Attr::Italic),
		      "a menu bar's font reaches its items, which the option's does not carry");
	}
	// The disabled state at the controls that draw themselves with
	// put_cluster rather than text(). GridStyle carries State_Enabled into
	// every label it writes, and carried it into no GLYPH it writes -- so a
	// disabled slider, scroll bar and progress bar were pixel-for-cell
	// identical to working ones, and the progress bar was the tell: its
	// percentage was dim because that goes through text(), while the bar
	// under it was not, so one widget showed both answers at once.
	//
	// A pair again. "The disabled one is dim" is satisfied by a style that
	// dims everything, and the enabled half is what says otherwise.
	{
		auto dim_run = [](const CellBuffer &b, int row) {
			int n = 0;
			for (int x = 0; x < b.cols(); ++x)
				if (b.at(x, row).attrs & Attr::Dim) ++n;
			return n;
		};
		auto build = [&](bool enabled) {
			auto *h = new QWidget;
			h->setAttribute(Qt::WA_DontShowOnScreen);
			auto *lay = new QVBoxLayout(h);
			lay->setContentsMargins(0, 0, 0, 0);
			lay->setSpacing(0);
			auto *sl = new QSlider(Qt::Horizontal, h);
			sl->setRange(0, 10); sl->setValue(5);
			sl->setFixedHeight(GridMetrics::ch());
			auto *sb = new QScrollBar(Qt::Horizontal, h);
			sb->setRange(0, 100); sb->setValue(20);
			sb->setFixedHeight(GridMetrics::ch());
			auto *pb = new QProgressBar(h);
			pb->setRange(0, 100); pb->setValue(40);
			pb->setFixedHeight(GridMetrics::ch());
			lay->addWidget(sl); lay->addWidget(sb); lay->addWidget(pb);
			sl->setEnabled(enabled); sb->setEnabled(enabled); pb->setEnabled(enabled);
			return h;
		};
		QWidget *off = build(false);
		show(*off, 20, 3);
		CellBuffer b_off(22, 4);
		render_once(*off, b_off);
		QWidget *on = build(true);
		show(*on, 20, 3);
		CellBuffer b_on(22, 4);
		render_once(*on, b_on);
		CHECK(dim_run(b_off, 0) == 20 && dim_run(b_on, 0) == 0,
		      "a disabled slider's groove and handle are dim");
		CHECK(dim_run(b_off, 1) == 20 && dim_run(b_on, 1) == 0,
		      "and a disabled scroll bar's arrows, track and thumb are");
		CHECK(dim_run(b_off, 2) == 20 && dim_run(b_on, 2) == 0,
		      "and a disabled progress bar's fill is, not only its percentage");
		delete off;
		delete on;
	}
	// The other direction, and the sweep this came from: what a control looks
	// like WHILE it is being used. Qt reports State_Sunken on a button held
	// under the pointer and on a slider whose handle has been grabbed; this
	// style spells pressed as reverse video at the tool button and the menu
	// bar item, and spelt it nowhere else -- so pressing a push button gave
	// no feedback at all, and a slider handle looked the same whether it was
	// being dragged or sitting where it was left.
	{
		QWidget h;
		h.setAttribute(Qt::WA_DontShowOnScreen);
		auto *btn = new QPushButton(QStringLiteral("Press"), &h);
		btn->setGeometry(0, 0, GridMetrics::cw() * 10, GridMetrics::ch());
		auto *sl = new QSlider(Qt::Horizontal, &h);
		sl->setRange(0, 100);
		sl->setValue(0);
		sl->setGeometry(0, GridMetrics::ch(), GridMetrics::cw() * 20, GridMetrics::ch());
		// The press gives neither the focus, which is reverse as well.
		btn->setFocusPolicy(Qt::NoFocus);
		sl->setFocusPolicy(Qt::NoFocus);
		h.resize(GridMetrics::cells(20, 2));
		h.show();
		QCoreApplication::processEvents();
		auto shot = [&](CellBuffer &b) { render_once(h, b); };

		CellBuffer rest(22, 3);
		shot(rest);
		const QPoint label = findText(rest, QStringLiteral("Press"));

		InputRouter r(&h);
		r.on_mouse({QPoint(3, 0), 1, true, false, false, 0});
		QCoreApplication::processEvents();
		CellBuffer held(22, 3);
		shot(held);
		r.on_mouse({QPoint(3, 0), 1, false, true, false, 0});
		QCoreApplication::processEvents();
		CellBuffer after(22, 3);
		shot(after);
		CHECK(label.x() >= 0 && (held.at(label.x(), label.y()).attrs & Attr::Reverse)
		      && !(rest.at(label.x(), label.y()).attrs & Attr::Reverse)
		      && !(after.at(label.x(), label.y()).attrs & Attr::Reverse),
		      "a push button held down is reverse, and is not before or after");

		// The slider's handle moves as it is dragged, so the cell to read is
		// the one the handle is in at the moment of the frame, not a fixed
		// column. Found by writing it the other way first: a check on the
		// press column passes on the groove, which is never reversed.
		auto handle_of = [](const CellBuffer &b, int row) {
			for (int x = 0; x < b.cols(); ++x)
				if (b.at(x, row).ch == QStringLiteral("●")) return x;
			return -1;
		};
		InputRouter r2(&h);
		r2.on_mouse({QPoint(0, 1), 1, true, false, false, 0});
		for (int x = 1; x <= 10; ++x)
			r2.on_mouse({QPoint(x, 1), 1, false, false, true, 0});
		QCoreApplication::processEvents();
		CellBuffer dragging(22, 3);
		shot(dragging);
		r2.on_mouse({QPoint(10, 1), 1, false, true, false, 0});
		QCoreApplication::processEvents();
		CellBuffer dropped(22, 3);
		shot(dropped);
		const int held_at = handle_of(dragging, 1), rest_at = handle_of(dropped, 1);
		CHECK(held_at >= 0 && rest_at >= 0
		      && (dragging.at(held_at, 1).attrs & Attr::Reverse)
		      && !(dropped.at(rest_at, 1).attrs & Attr::Reverse),
		      "a slider handle being dragged is reverse, and is not once dropped");
	}
	// A mnemonic underline is a rule one cell long that starts a pixel early,
	// and it used to paint the cell before the letter. Found by rendering
	// dialogs nobody had rendered: a QErrorMessage drew a rule between its
	// check box's indicator and the first letter of its label. Every check
	// box, radio button and group box carrying a mnemonic had it.
	//
	// Four items, varying the mnemonic and the check state separately,
	// because the first version of this probe varied both at once and could
	// not have said which one produced the rule. The letter keeps its
	// underline attribute either way -- that arrives through the font, not
	// through the line -- so the check is on the gap cell and on the
	// attribute, which is what says the mnemonic still reads as one.
	{
		QWidget host;
		auto *v = new QVBoxLayout(&host);
		v->setContentsMargins(0, 0, 0, 0);
		v->setSpacing(0);
		auto add = [&](const QString &text, bool checked) {
			auto *c = new QCheckBox(text, &host);
			c->setChecked(checked);
			c->setFixedHeight(GridMetrics::ch());
			v->addWidget(c);
		};
		add(QStringLiteral("&Mnemonic checked"), true);
		add(QStringLiteral("Plain checked"), true);
		show(host, 30, 2);
		CellBuffer b(32, 3);
		render_once(host, b);
		const QPoint marked = findText(b, QStringLiteral("Mnemonic"));
		const QPoint plain = findText(b, QStringLiteral("Plain"));
		// THE CELL, not the glyph, and the next check is why: a mnemonic is
		// an UNDERLINE here, so "puts nothing in the gap" tested on glyphs
		// alone cannot see the one mark a mnemonic actually makes. The
		// attribute is compared against the plain label's for the same
		// reason the glyph is -- what is asserted is that the two labels'
		// leading gaps are indistinguishable.
		CHECK(marked.x() > 0 && plain.x() > 0
		      && b.at(marked.x() - 1, marked.y()).ch
		         == b.at(plain.x() - 1, plain.y()).ch
		      && b.at(marked.x() - 1, marked.y()).attrs
		         == b.at(plain.x() - 1, plain.y()).attrs,
		      "a mnemonic puts nothing in the gap a plain label leaves empty");
		CHECK(marked.x() > 0 && (b.at(marked.x(), marked.y()).attrs & Attr::Underline)
		      && !(b.at(plain.x(), plain.y()).attrs & Attr::Underline),
		      "and the marked letter is still underlined");
	}
	// The other half of that rule, and the reason it is a coverage test
	// rather than a "do not draw short lines" test: a rule that does cover
	// its cells still draws. Without this the fix above is satisfied by an
	// engine that has stopped drawing rules at all.
	{
		QWidget host;
		auto *v = new QVBoxLayout(&host);
		v->setContentsMargins(0, 0, 0, 0);
		v->setSpacing(0);
		auto *rule = new QFrame(&host);
		rule->setFrameShape(QFrame::HLine);
		rule->setFixedHeight(GridMetrics::ch());
		v->addWidget(rule);
		show(host, 20, 1);
		CellBuffer b(22, 2);
		render_once(host, b);
		int drawn = 0;
		for (int x = 0; x < b.cols(); ++x)
			if (b.at(x, 0).ch == QStringLiteral("─")) ++drawn;
		printf("info: rule drew %d cells of a %d-cell widget\n",
		       drawn, rule->width() / GridMetrics::cw());
		CHECK(drawn == rule->width() / GridMetrics::cw(),
		      "a rule spanning its widget still draws every cell of it");
	}
	// tabs: selected tab reverse-video
	{
		QTabWidget tabs;
		tabs.addTab(new QWidget, "First");
		tabs.addTab(new QWidget, "Second");
		show(tabs, 30, 8);
		CellBuffer b(32, 9);
		render_once(tabs, b);
		QPoint p1 = findText(b, QStringLiteral("First"));
		QPoint p2 = findText(b, QStringLiteral("Second"));
		CHECK(p1.x() >= 0 && p2.x() >= 0, "both tab labels render");
		CHECK(p1.x() >= 0 && (b.at(p1.x(), p1.y()).attrs & Attr::Reverse),
		      "selected tab is reverse-video");
		CHECK(p2.x() < 0 || !(b.at(p2.x(), p2.y()).attrs & Attr::Reverse),
		      "unselected tab is plain");
	}
	// tree: branch glyphs + bold header + item selection
	{
		QTreeWidget tree;
		tree.setHeaderLabels({"Name", "Value"});
		auto *root = new QTreeWidgetItem(&tree);
		root->setText(0, "parent");
		auto *kid = new QTreeWidgetItem(root);
		kid->setText(0, "child");
		tree.expandAll();
		tree.setFrameShape(QFrame::NoFrame);
		show(tree, 30, 8);
		tree.setCurrentItem(kid);
		QCoreApplication::processEvents();
		CellBuffer b(32, 9);
		render_once(tree, b);
		CHECK(buffer_contains(b, QStringLiteral("▾")), "expanded branch shows ▾");
		QPoint h = findText(b, QStringLiteral("Name"));
		CHECK(h.x() >= 0 && (b.at(h.x(), h.y()).attrs & Attr::Bold), "header label bold");
		QPoint k = findText(b, QStringLiteral("child"));
		CHECK(k.x() >= 0 && (b.at(k.x(), k.y()).attrs & Attr::Reverse),
		      "selected row reverse-video");
		QPoint pr = findText(b, QStringLiteral("parent"));
		CHECK(pr.x() >= 0 && !(b.at(pr.x(), pr.y()).attrs & Attr::Reverse),
		      "unselected row plain");
	}
	// A FILE MANAGER WALKED, which is the fourth application archetype, and
	// it is made of two things nothing here asserted: moving through a tree
	// with the arrows, and renaming an item in place.
	//
	// The rename found a real fault. Qt's own delegate places an inline
	// editor at SE_ItemViewItemText, GridStyle answered nothing for it, and
	// so the editor was handed the item's whole rectangle while
	// CE_ItemViewItem indents the text it draws by a cell. Measured on a
	// list before the fix: the delegate drew the name in column 2 and the
	// editor drew it in column 1, so pressing F2 jumped the name one cell
	// left and committing jumped it back.
	//
	// Each case asserts the RELATIONSHIP -- the same column with the editor
	// open as without it -- rather than the column, which differs per indent
	// and would pin a number that says nothing about the fault. The three
	// cases are the three indents that exist: a plain item, one behind a
	// tree's branch indicator, and one behind a check box.
	{
		// The column the name starts in, first as the delegate draws it
		// and then with the editor open on the same item.
		auto columns = [](QWidget &host, QAbstractItemView &view,
		                  const QString &name, int row) {
			InputRouter r(&host);
			Qtty::set_current_window(&host);
			view.setFocus();
			QCoreApplication::processEvents();
			auto text_of = [&] {
				CellBuffer b(34, 8);
				render_once(host, b);
				QString s;
				for (int x = 0; x < b.cols(); ++x) s += b.at(x, row).ch;
				return s;
			};
			const int before = text_of().indexOf(name);
			r.on_key({Qt::Key_F2, QString(), false, false, false});
			QCoreApplication::processEvents();
			return QPair<int, int>(before, text_of().indexOf(name));
		};

		{
			QWidget host;
			host.setAttribute(Qt::WA_DontShowOnScreen);
			host.resize(GridMetrics::cells(34, 8));
			auto *v = new QVBoxLayout(&host);
			auto *list = new QListWidget;
			list->setFrameShape(QFrame::NoFrame);
			list->setEditTriggers(QAbstractItemView::EditKeyPressed);
			auto *it = new QListWidgetItem(QStringLiteral("src"), list);
			it->setFlags(it->flags() | Qt::ItemIsEditable);
			v->addWidget(list);
			host.show();
			list->setCurrentItem(it);
			const QPair<int, int> c =
			    columns(host, *list, QStringLiteral("src"), 0);
			CHECK(c.first > 0 && c.first == c.second,
			      "an inline editor opens where the item's own text was, so "
			      "renaming does not jump the name sideways");
		}

		{
			QWidget host;
			host.setAttribute(Qt::WA_DontShowOnScreen);
			host.resize(GridMetrics::cells(34, 8));
			auto *v = new QVBoxLayout(&host);
			auto *tree = new QTreeWidget;
			tree->setHeaderHidden(true);
			tree->setFrameShape(QFrame::NoFrame);
			tree->setEditTriggers(QAbstractItemView::EditKeyPressed);
			auto *dir = new QTreeWidgetItem(tree,
			                                QStringList{QStringLiteral("src")});
			dir->setFlags(dir->flags() | Qt::ItemIsEditable);
			new QTreeWidgetItem(dir, QStringList{QStringLiteral("main.cpp")});
			v->addWidget(tree);
			host.show();
			tree->setCurrentItem(dir);
			const QPair<int, int> c =
			    columns(host, *tree, QStringLiteral("src"), 0);
			CHECK(c.first > 0 && c.first == c.second,
			      "and it clears a tree's branch indicator, which is the "
			      "indent the editor was landing on top of");
		}

		{
			QWidget host;
			host.setAttribute(Qt::WA_DontShowOnScreen);
			host.resize(GridMetrics::cells(34, 8));
			auto *v = new QVBoxLayout(&host);
			auto *list = new QListWidget;
			list->setFrameShape(QFrame::NoFrame);
			list->setItemDelegate(new CellItemDelegate(list));
			list->setEditTriggers(QAbstractItemView::EditKeyPressed);
			auto *it = new QListWidgetItem(QStringLiteral("src"), list);
			it->setFlags(it->flags() | Qt::ItemIsEditable
			             | Qt::ItemIsUserCheckable);
			it->setCheckState(Qt::Checked);
			v->addWidget(list);
			host.show();
			list->setCurrentItem(it);
			const QPair<int, int> c =
			    columns(host, *list, QStringLiteral("src"), 0);
			CHECK(c.first > 0 && c.first == c.second,
			      "and a check box keeps its cells while its item is being "
			      "renamed, which is four more cells of indent again");
		}
	}
	// AND THE ARROWS A TREE IS WALKED WITH, which the guide's table covers
	// only as "arrows work inside a control that wants them". A file manager
	// is the control that wants them, and the glyph is how its user knows
	// which state a folder is in -- so what is asserted is that the two
	// follow each other, not that either is what it is today.
	{
		QWidget host;
		host.setAttribute(Qt::WA_DontShowOnScreen);
		host.resize(GridMetrics::cells(34, 8));
		auto *v = new QVBoxLayout(&host);
		auto *tree = new QTreeWidget;
		tree->setHeaderHidden(true);
		tree->setFrameShape(QFrame::NoFrame);
		auto *dir = new QTreeWidgetItem(tree, QStringList{QStringLiteral("src")});
		new QTreeWidgetItem(dir, QStringList{QStringLiteral("main.cpp")});
		v->addWidget(tree);
		host.show();
		InputRouter r(&host);
		Qtty::set_current_window(&host);
		tree->setCurrentItem(dir);
		tree->setFocus();
		QCoreApplication::processEvents();
		auto shown = [&] {
			CellBuffer b(34, 8);
			render_once(host, b);
			return QPair<bool, bool>(buffer_contains(b, QStringLiteral("\u25B8")),
			                         buffer_contains(b, QStringLiteral("\u25BE")));
		};
		const QPair<bool, bool> closed = shown();
		CHECK(!dir->isExpanded() && closed.first && !closed.second,
		      "a collapsed folder draws the mark that says it opens, and not "
		      "the one that says it is open");
		r.on_key({Qt::Key_Right, QString(), false, false, false});
		QCoreApplication::processEvents();
		const QPair<bool, bool> open = shown();
		CHECK(dir->isExpanded() && open.second && !open.first,
		      "Right opens it and the mark turns over with it, which is how "
		      "a user with no pointer knows the arrow did anything");
		r.on_key({Qt::Key_Left, QString(), false, false, false});
		QCoreApplication::processEvents();
		const QPair<bool, bool> again = shown();
		CHECK(!dir->isExpanded() && again == closed,
		      "and Left shuts it again, leaving the row it started as");
	}
	// FOUR WIDGETS AN ORDINARY APPLICATION USES AND NOTHING HERE HAD TRIED.
	// Found by population rather than by archetype: of QtWidgets' 194 public
	// classes, 90 appear nowhere in this tree, and almost all of those are
	// graphics-scene items, gestures and style-option structs a terminal
	// will never meet. These four are not.
	{
		// A DOUBLE SPIN BOX beside the plain one the marks table publishes.
		// The same brackets and the same two arrows, and the value it steps
		// by is its own.
		QWidget w;
		w.setAttribute(Qt::WA_DontShowOnScreen);
		w.resize(GridMetrics::cells(20, 4));
		auto *v = new QVBoxLayout(&w);
		auto *sd = new QDoubleSpinBox;
		sd->setRange(0, 100);
		sd->setValue(3.5);
		v->addWidget(sd);
		w.show();
		QCoreApplication::processEvents();
		const QString drawn = Qtty::test::snapshot_of(w, 20, 4);
		InputRouter r(&w);
		Qtty::set_current_window(&w);
		sd->setFocus();
		Qtty::set_focus_widget(w.focusWidget());
		QCoreApplication::processEvents();
		r.on_key({Qt::Key_Up, QString(), false, false, false});
		QCoreApplication::processEvents();
		CHECK(drawn.contains(QStringLiteral("[3.50"))
		          && drawn.contains(QStringLiteral("▴▾]"))
		          && sd->value() > 3.5,
		      "a double spin box draws its decimals inside the same brackets "
		      "and the same two arrows, and steps on Up");
		GridGuard::reset();
	}
	{
		// THE LEGACY QItemDelegate, which predates QStyledItemDelegate and
		// is still what a great deal of code installs. Asserted against a
		// view with the default delegate rather than against a picture, so
		// what it says is that the old one is not a second rendering.
		const auto text_of = [](bool legacy) {
			QWidget w;
			w.setAttribute(Qt::WA_DontShowOnScreen);
			w.resize(GridMetrics::cells(20, 4));
			auto *v = new QVBoxLayout(&w);
			auto *list = new QListWidget;
			list->setFrameShape(QFrame::NoFrame);
			if (legacy) list->setItemDelegate(new QItemDelegate(list));
			new QListWidgetItem(QStringLiteral("alpha"), list);
			new QListWidgetItem(QStringLiteral("beta"), list);
			v->addWidget(list);
			w.show();
			QCoreApplication::processEvents();
			return Qtty::test::snapshot_of(w, 20, 4);
		};
		const QString legacy = text_of(true);
		const QString modern = text_of(false);
		// AND THEY DIFFER BY EXACTLY ONE CELL, which is measured rather
		// than hoped for. QItemDelegate predates the style-driven path and
		// draws its own text, so it never reaches CE_ItemViewItem and never
		// gets the one cell of indent that puts an item's text where this
		// library draws it. Same family as the inline editor that was a
		// cell out, and not fixed for the reason that one was: the margin
		// QItemDelegate reads is PM_FocusFrameHMargin, which is 0 here on
		// purpose and which SE_ItemViewItemCheckIndicator already
		// compensates for -- so moving it would double-count in the
		// rectangle that check exists to correct.
		//
		// Pinned as the RELATIONSHIP, so a change that made the two agree
		// is as visible as one that made them differ more.
		const int legacy_at = legacy.indexOf(QStringLiteral("alpha"));
		const int modern_at = modern.indexOf(QStringLiteral("alpha"));
		CHECK(legacy_at > 0 && modern_at == legacy_at + 1
		          && legacy.contains(QStringLiteral("beta")),
		      "a view drawn by the legacy QItemDelegate draws every item, "
		      "one cell left of where the default delegate draws it, that "
		      "cell being the indent only CE_ItemViewItem applies");
		GridGuard::reset();
	}
	{
		// A QWidgetAction: a real widget living inside a menu, which is how
		// an application puts a slider or a search field in one.
		QWidget host;
		host.setAttribute(Qt::WA_DontShowOnScreen);
		host.resize(GridMetrics::cells(30, 8));
		host.show();
		QCoreApplication::processEvents();
		QMenu m(&host);
		m.addAction(QStringLiteral("Plain"));
		auto *wa = new QWidgetAction(&m);
		auto *slider = new QSlider(Qt::Horizontal);
		slider->setRange(0, 10);
		slider->setValue(5);
		wa->setDefaultWidget(slider);
		m.addAction(wa);
		m.addAction(QStringLiteral("After"));
		m.popup(QPoint(0, 0));
		QCoreApplication::processEvents();
		const QString drawn = Qtty::test::snapshot_of(m, 30, 8);
		m.close();
		QCoreApplication::processEvents();
		CHECK(drawn.contains(QStringLiteral("Plain"))
		          && drawn.contains(QStringLiteral("After"))
		          && drawn.contains(QStringLiteral("●")),
		      "a menu holding a QWidgetAction draws the widget between its "
		      "ordinary items rather than a gap where one should be");
		GridGuard::reset();
	}
	{
		// AND QColorDialog, the other stock dialog an application opens.
		// Its swatches carry no GLYPH, so a text snapshot shows an empty
		// grid and the first reading of this said the dialog was blank.
		// They are cells with BACKGROUNDS, which is the one thing a
		// character grid can say about a colour, and the control is that
		// they are distinct: a grid of one colour would read as present
		// and be useless.
		QColorDialog dlg;
		dlg.setOption(QColorDialog::DontUseNativeDialog, true);
		dlg.setAttribute(Qt::WA_DontShowOnScreen);
		dlg.resize(GridMetrics::cells(60, 20));
		dlg.show();
		QCoreApplication::processEvents();
		CellBuffer b(60, 20);
		render_once(dlg, b);
		QSet<QRgb> swatches;
		for (int y = 0; y < b.rows(); ++y) {
			for (int x = 0; x < b.cols(); ++x) {
				const Cell &c = b.at(x, y);
				if (c.bg.kind() == Color::Rgb) swatches.insert(c.bg.value());
			}
		}
		const QString text = b.to_text();
		CHECK(swatches.size() > 20
		          && text.contains(QStringLiteral("HTML"))
		          && text.contains(QStringLiteral("<OK>")),
		      "a colour dialog draws its swatches as distinct cell grounds "
		      "and keeps the hex field a keyboard user actually types into");
		GridGuard::reset();
	}
	// A RUBBER BAND MARKS ITS CELLS RATHER THAN COVERING THEM, which is a
	// documented route with nothing readable at the end of it until now:
	// practice 13 names rubber-band selection as what a drag in a view
	// falls back to, and QCommonStyle draws a band as a filled rectangle
	// with a frame. Measured before the fix, a band over four rows of a
	// list replaced every one of them with box-drawing glyphs -- a drag to
	// select hid exactly the rows it was selecting.
	{
		const auto render = [](bool selected, bool band) {
			QWidget w;
			w.setAttribute(Qt::WA_DontShowOnScreen);
			w.resize(GridMetrics::cells(20, 6));
			auto *v = new QVBoxLayout(&w);
			auto *list = new QListWidget;
			list->setFrameShape(QFrame::NoFrame);
			list->setSelectionMode(QAbstractItemView::ExtendedSelection);
			for (int i = 0; i < 4; ++i)
				new QListWidgetItem(QStringLiteral("row %1").arg(i), list);
			v->addWidget(list);
			w.show();
			if (selected) list->item(0)->setSelected(true);
			QCoreApplication::processEvents();
			if (band) {
				auto *rb = new QRubberBand(QRubberBand::Rectangle,
				                           list->viewport());
				rb->setGeometry(0, 0, GridMetrics::cw() * 8,
				                GridMetrics::ch() * 4);
				rb->show();
				QCoreApplication::processEvents();
			}
			CellBuffer b(20, 6);
			render_once(w, b);
			QString text, marks;
			for (int y = 0; y < 4; ++y) {
				for (int x = 0; x < b.cols(); ++x) {
					text += b.at(x, y).ch;
					marks += (b.at(x, y).attrs & Attr::Reverse)
					             ? QLatin1Char('R') : QLatin1Char('.');
				}
			}
			return QPair<QString, QString>(text, marks);
		};
		const QPair<QString, QString> plain = render(false, false);
		const QPair<QString, QString> banded = render(false, true);
		CHECK(plain.first.contains(QStringLiteral("row 3"))
		          && banded.first == plain.first,
		      "a rubber band over four rows leaves every glyph under it "
		      "exactly as it was, so a drag to select does not hide what "
		      "it is selecting");
		CHECK(banded.second != plain.second
		          && banded.second.count(QLatin1Char('R')) == 32,
		      "and marks its own cells instead -- eight columns of four "
		      "rows, which is the band and nothing else");

		// AND IT IS VISIBLE OVER AN ALREADY-SELECTED ROW, which is why the
		// mark is toggled rather than set: a band is a provisional
		// selection dragged across rows that may already be selected, and
		// setting reverse would make it invisible over exactly those.
		const QPair<QString, QString> chosen = render(true, false);
		const QPair<QString, QString> both = render(true, true);
		// LOOKED AT IN THE SELECTED ROW ALONE, which the first version of
		// this did not: it compared the whole four-row map, and rows one
		// to three change whichever way the mark is applied -- so the
		// sabotage that set instead of toggling left it green. A control
		// that can fire is not a control aimed at the population the
		// thing it guards actually fails in.
		const int cols = 20;
		const QString chosen_row0 = chosen.second.left(cols).left(9);
		const QString both_row0 = both.second.left(cols).left(9);
		CHECK(both.first == chosen.first && both_row0 != chosen_row0,
		      "a band over a row that is already selected still shows "
		      "IN THAT ROW, the mark being toggled rather than set");
		GridGuard::reset();
	}
	// FIVE MORE OF THE NINETY, and the reason each is here is its own.
	{
		// A CUSTOM WIDGET DRAWN WITH QStylePainter, which is what Qt's own
		// documentation tells somebody writing one to use -- so it is the
		// guide's custom-widget audience reaching for the tool they were
		// pointed at. It goes through the same drawControl() as everything
		// else and comes out as a button.
		struct StyleDrawn : QWidget {
			using QWidget::QWidget;
			void paintEvent(QPaintEvent *) override {
				QStylePainter p(this);
				QStyleOptionButton o;
				o.initFrom(this);
				o.text = QStringLiteral("Custom");
				o.rect = rect();
				p.drawControl(QStyle::CE_PushButton, o);
			}
		};
		QWidget w;
		w.setAttribute(Qt::WA_DontShowOnScreen);
		w.resize(GridMetrics::cells(20, 4));
		auto *v = new QVBoxLayout(&w);
		v->addWidget(new StyleDrawn);
		w.show();
		QCoreApplication::processEvents();
		CHECK(Qtty::test::snapshot_of(w, 20, 4)
		          .contains(QStringLiteral("<Custom>")),
		      "a custom widget that draws itself through QStylePainter gets "
		      "the same brackets as a push button, the tool Qt points a "
		      "widget author at going through this style like any other");
		GridGuard::reset();
	}
	{
		// A QFocusFrame, which draws a frame AROUND a widget and is the
		// same hazard the rubber band turned out to be. It draws nothing
		// here, and nothing is the right answer: focus is the router's
		// mark, and a frame would cover the field it decorates.
		const auto render = [](bool framed) {
			QWidget w;
			w.setAttribute(Qt::WA_DontShowOnScreen);
			w.resize(GridMetrics::cells(20, 5));
			auto *v = new QVBoxLayout(&w);
			auto *edit = new QLineEdit(QStringLiteral("text"));
			v->addWidget(edit);
			w.show();
			QCoreApplication::processEvents();
			if (framed) {
				auto *ff = new QFocusFrame(&w);
				ff->setWidget(edit);
				QCoreApplication::processEvents();
			}
			return Qtty::test::snapshot_of(w, 20, 5);
		};
		CHECK(render(false).contains(QStringLiteral("[text"))
		          && render(true) == render(false),
		      "a QFocusFrame changes no cell, which is the right answer "
		      "rather than an absent one: focus is drawn by the router and "
		      "a frame would cover the field it decorates");
		GridGuard::reset();
	}
	{
		// A QColumnView, a stock item view nothing here had drawn.
		QWidget w;
		w.setAttribute(Qt::WA_DontShowOnScreen);
		w.resize(GridMetrics::cells(40, 8));
		auto *v = new QVBoxLayout(&w);
		auto *cv = new QColumnView;
		auto *model = new QStandardItemModel(cv);
		auto *root = new QStandardItem(QStringLiteral("src"));
		root->appendRow(new QStandardItem(QStringLiteral("main.cpp")));
		model->appendRow(root);
		model->appendRow(new QStandardItem(QStringLiteral("README")));
		cv->setModel(model);
		v->addWidget(cv);
		w.show();
		QCoreApplication::processEvents();
		const QString drawn = Qtty::test::snapshot_of(w, 40, 8);
		CHECK(drawn.count(QStringLiteral("\u25b8")) == 1,
		      "a column view marks the item with more behind it, and only"
		      " that one");
		CHECK(drawn.contains(QStringLiteral("src"))
		          && drawn.contains(QStringLiteral("README")),
		      "a column view draws its first column's names, which is the "
		      "one thing a reader needs from it");
		GridGuard::reset();
	}
	{
		// A QTimeEdit beside the QDateTimeEdit already covered, and a
		// QButtonGroup, which is how exclusivity is usually expressed.
		QWidget w;
		w.setAttribute(Qt::WA_DontShowOnScreen);
		w.resize(GridMetrics::cells(20, 6));
		auto *v = new QVBoxLayout(&w);
		auto *te = new QTimeEdit(QTime(9, 30));
		v->addWidget(te);
		auto *g = new QButtonGroup(&w);
		auto *one = new QRadioButton(QStringLiteral("One"));
		auto *two = new QRadioButton(QStringLiteral("Two"));
		g->addButton(one);
		g->addButton(two);
		one->setChecked(true);
		v->addWidget(one);
		v->addWidget(two);
		w.show();
		QCoreApplication::processEvents();
		const QString drawn = Qtty::test::snapshot_of(w, 20, 6);
		InputRouter r(&w);
		Qtty::set_current_window(&w);
		te->setFocus();
		Qtty::set_focus_widget(w.focusWidget());
		QCoreApplication::processEvents();
		const QTime was = te->time();
		r.on_key({Qt::Key_Up, QString(), false, false, false});
		QCoreApplication::processEvents();
		CHECK(drawn.contains(QStringLiteral("9:30"))
		          && drawn.contains(QStringLiteral("▴▾]"))
		          && te->time() != was,
		      "a time edit draws its time in the spin box's own brackets "
		      "and steps on Up");
		CHECK(drawn.contains(QStringLiteral("(o) One"))
		          && drawn.contains(QStringLiteral("( ) Two"))
		          && g->exclusive(),
		      "and a QButtonGroup's radios draw the chosen one and the "
		      "rest, which is the mark the vocabulary publishes");
		GridGuard::reset();
	}
	// A DROP INDICATOR IS DROPPED, and the rule that drops it is correct.
	//
	// The lens is the rubber band's: CE_RubberBand was unanswered and covered
	// what it selected. Swept over all three element enums -- 48 control
	// elements, 52 primitives, 10 complex controls, derived from the source
	// rather than listed -- 26, 30 and 4 are unanswered, and almost all are
	// reached through a parent this style does answer. Two draw OVER content.
	// One is CE_ColumnViewGrip, which draws a vertical bar between columns
	// and leaves the names either side intact, measured on a column view with
	// nine-character names. The other is this.
	//
	// PE_IndicatorItemViewItemDrop is what a view draws while something is
	// being dragged into it, and it is REACHABLE: Qtty::exec_drag() exists
	// precisely because Qt's own drag cannot start here, and its contract is
	// to deliver "the enter, move, leave and drop events to whatever the
	// pointer is over". So a view does draw this, and left to the base style
	// (measured 2026-09-28, before 8.860):
	//
	//   the between-rows form, clean buffer    draws a rule of 10 cells
	//   the between-rows form, over the items  draws NOTHING
	//   the on-item form (a full row)          touches nothing at all
	//
	// The mechanism is named rather than guessed: a horizontal rule refuses
	// to draw into a run holding any non-blank cell (`clear_run` in
	// cell_paint.cpp), which exists because a rule landing on a label put a
	// box-drawing glyph in place of every space. That rule is right for
	// frames and rules and the drop indicator is neither -- it is FEEDBACK,
	// and the cells it wants are always the ones an item's name is in.
	//
	// WHAT IT NEEDS IS A MARK (8.860): onto an item, the lift the pointer's
	// hover gives a row, since that is where the pointer is; between two,
	// an underline on the upper row, whose lower edge is where Qt's line
	// lies. Above the first row the first row carries it.
	{
		const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
		QListWidget list;
		list.setAttribute(Qt::WA_DontShowOnScreen);
		list.setFrameShape(QFrame::NoFrame);
		for (int i = 0; i < 4; ++i)
			new QListWidgetItem(QStringLiteral("row %1").arg(i), &list);
		list.resize(GridMetrics::cells(20, 5));
		list.show();
		QCoreApplication::processEvents();
		const auto ask = [&list](CellBuffer &b, const QRect &r) {
			Qtty::CellPaintDevice d(b);
			QPainter p(&d);
			QStyleOption o;
			o.state = QStyle::State_Enabled;
			o.rect = r;
			QApplication::style()->drawPrimitive(
			    QStyle::PE_IndicatorItemViewItemDrop, &o, &p, &list);
			p.end();
		};
		// Which cells of a row carry an attribute, as a count of ten.
		const auto marked = [](const CellBuffer &b, int y, Attr a) {
			int n = 0;
			for (int x = 0; x < 10; ++x)
				if (b.at(x, y).attrs.testFlag(a)) ++n;
			return n;
		};
		// THE CONTROL FIRST: a buffer nothing was asked of has no mark.
		CellBuffer plain(20, 5);
		Qtty::render_once(list, plain);
		CHECK(marked(plain, 1, Attr::Underline) == 0 && marked(plain, 3, Attr::Bold) == 0,
		      "a list nothing is dragged over has no underline and no lifted row");

		CellBuffer between(20, 5);
		Qtty::render_once(list, between);
		ask(between, QRect(0, 2 * ch, 10 * cw, 0));
		CHECK(marked(between, 1, Attr::Underline) == 10
		          && marked(between, 2, Attr::Underline) == 0
		          && between.to_text() == plain.to_text(),
		      "a drop between rows 1 and 2 underlines row 1 across the line, over"
		      " its words and its blanks, and leaves every character as it was");

		CellBuffer top(20, 5);
		Qtty::render_once(list, top);
		ask(top, QRect(0, 0, 10 * cw, 0));
		CHECK(marked(top, 0, Attr::Underline) == 10,
		      "and one above the first row, which has no row above it in the"
		      " view, underlines the first");

		CellBuffer on_item(20, 5);
		Qtty::render_once(list, on_item);
		ask(on_item, QRect(0, 3 * ch, 10 * cw, ch));
		const auto lifted = [&](int y) {
			int n = 0;
			for (int x = 0; x < 10; ++x) {
				const Cell &now = on_item.at(x, y), &was = plain.at(x, y);
				if (now.bg != was.bg || now.attrs != was.attrs) ++n;
			}
			return n;
		};
		CHECK(lifted(3) > 0 && lifted(2) == 0 && lifted(4) == 0
		          && on_item.to_text() == plain.to_text(),
		      "a drop onto row 3 lifts row 3 as the pointer's hover would, and"
		      " no other row");
		GridGuard::reset();
	}
	// TWO MORE OF THE NINETY, and the first is a loose end rather than a new
	// find: a table column that edits with a COMBO BOX was measured working
	// when QItemEditorFactory was probed and never got a check. It is the
	// shape a settings table has, and it is the case the inline-editor fix
	// has to hold for -- a combo editor is wider than the text it replaces
	// and carries its own mark.
	{
		class ComboCreator : public QItemEditorCreatorBase {
		public:
			QWidget *createWidget(QWidget *parent) const override {
				auto *c = new QComboBox(parent);
				c->addItems({QStringLiteral("fast"), QStringLiteral("slow")});
				return c;
			}
			QByteArray valuePropertyName() const override {
				return QByteArrayLiteral("currentText");
			}
		};
		QWidget win;
		win.setAttribute(Qt::WA_DontShowOnScreen);
		win.resize(GridMetrics::cells(30, 8));
		auto *v = new QVBoxLayout(&win);
		auto *table = new QTableWidget(2, 1);
		table->setHorizontalHeaderLabels({QStringLiteral("Mode")});
		table->setEditTriggers(QAbstractItemView::EditKeyPressed);
		table->setItem(0, 0, new QTableWidgetItem(QStringLiteral("fast")));
		table->setItem(1, 0, new QTableWidgetItem(QStringLiteral("slow")));
		auto *factory = new QItemEditorFactory;
		factory->registerEditor(QMetaType::QString, new ComboCreator);
		auto *delegate = new QStyledItemDelegate(table);
		delegate->setItemEditorFactory(factory);
		table->setItemDelegate(delegate);
		v->addWidget(table);
		win.show();
		InputRouter r(&win);
		Qtty::set_current_window(&win);
		table->setCurrentCell(0, 0);
		table->setFocus();
		QCoreApplication::processEvents();
		r.on_key({Qt::Key_F2, QString(), false, false, false});
		QCoreApplication::processEvents();
		const QString editing = Qtty::test::snapshot_of(win, 30, 8);
		const int combos = table->findChildren<QComboBox *>().size();
		r.on_key({Qt::Key_Down, QString(), false, false, false});
		QCoreApplication::processEvents();
		r.on_key({Qt::Key_Return, QString(), false, false, false});
		QCoreApplication::processEvents();
		CHECK(combos == 1
		          && editing.contains(QStringLiteral("[fast  ▾]"))
		          && table->item(0, 0)->text() == QStringLiteral("slow"),
		      "a column whose editor a factory supplies opens a combo box in "
		      "the cell, walks with Down and commits with Return, which is "
		      "what a settings table is made of");
		// AND THE FOCUS MARK FOLLOWS THE EDITOR, which is the half a
		// snapshot of the cell alone would not say: the table's own frame
		// is doubled while it owns focus and single while its editor does.
		CHECK(!editing.contains(QStringLiteral("╔")),
		      "and the table's frame stops being the focused one while the "
		      "editor holds the keyboard, so the mark is where the keys are");
		delete factory;
		GridGuard::reset();
	}
	{
		// A QSpacerItem, which no .ui file is without and which this tree
		// does not mention once. Its size is in PIXELS, so the question is
		// what a caller gets on a grid -- and the answer is the NEAREST
		// whole row, not a floor and not a ceiling.
		const int ch = GridMetrics::ch();
		const auto gap_for = [ch](int px) {
			QWidget w;
			w.setAttribute(Qt::WA_DontShowOnScreen);
			w.resize(GridMetrics::cells(20, 8));
			auto *v = new QVBoxLayout(&w);
			v->setContentsMargins(0, 0, 0, 0);
			v->setSpacing(0);
			v->addWidget(new QLabel(QStringLiteral("top")));
			v->addItem(new QSpacerItem(0, px, QSizePolicy::Minimum,
			                           QSizePolicy::Fixed));
			v->addWidget(new QLabel(QStringLiteral("bottom")));
			v->addStretch();
			w.show();
			QCoreApplication::processEvents();
			CellBuffer b(20, 8);
			render_once(w, b);
			int top = -1, bottom = -1;
			for (int y = 0; y < b.rows(); ++y) {
				QString row;
				for (int x = 0; x < b.cols(); ++x) row += b.at(x, y).ch;
				if (row.contains(QStringLiteral("top"))) top = y;
				if (row.contains(QStringLiteral("bottom"))) bottom = y;
			}
			return (top >= 0 && bottom > top) ? bottom - top - 1 : -1;
		};
		// Asserted against the ARITHMETIC rather than against three numbers,
		// so a different cell height does not make this a fixture about 19
		// pixels: one pixel under two rows still gives two, and one pixel
		// over one row still gives one.
		bool nearest = true;
		QString wrong;
		for (int px : { 2 * ch, 2 * ch - 1, ch + 1, 3 * ch }) {
			const int want = qRound(double(px) / ch);
			const int got = gap_for(px);
			if (got == want) continue;
			nearest = false;
			if (wrong.isEmpty())
				wrong = QStringLiteral("%1 px wanted %2 row(s), got %3")
				            .arg(px).arg(want).arg(got);
		}
		CHECK(nearest,
		      nearest ? "a fixed spacer becomes the NEAREST whole number of "
		                "rows, so a height that is nearly two rows is two and "
		                "one that is barely over one is one"
		              : wrong.toUtf8().constData());
		GridGuard::reset();
	}
	// THE LAST TWO OF THE NINETY an ordinary application reaches for, which
	// closes that population: everything still unmentioned is a
	// graphics-scene item, a gesture, a style-option struct or a layout
	// primitive used implicitly.
	{
		// A QUndoView is what an editor shows for its history, and what a
		// reader needs from it is the command TEXTS -- so that is what is
		// asserted, against the stack rather than against a picture.
		struct Named : QUndoCommand {
			explicit Named(const QString &t) { setText(t); }
			void undo() override {}
			void redo() override {}
		};
		QWidget w;
		w.setAttribute(Qt::WA_DontShowOnScreen);
		w.resize(GridMetrics::cells(24, 8));
		auto *v = new QVBoxLayout(&w);
		auto *stack = new QUndoStack(&w);
		auto *view = new QUndoView(stack);
		view->setFrameShape(QFrame::NoFrame);
		v->addWidget(view);
		stack->push(new Named(QStringLiteral("type a")));
		stack->push(new Named(QStringLiteral("type b")));
		w.show();
		QCoreApplication::processEvents();
		const QString drawn = Qtty::test::snapshot_of(w, 24, 8);
		CHECK(stack->count() == 2
		          && drawn.contains(QStringLiteral("type a"))
		          && drawn.contains(QStringLiteral("type b")),
		      "an undo view draws one row per command on the stack, which is "
		      "the whole of what a reader takes from a history");
		GridGuard::reset();
	}
	{
		// A QDataWidgetMapper draws nothing of its own -- it drives other
		// widgets from a model row -- so the question is whether what it
		// drives still reaches the screen. Asserted on the DRAWN text and
		// not only on the property, which is the difference between the
		// mapper working and the frame showing it.
		QWidget w;
		w.setAttribute(Qt::WA_DontShowOnScreen);
		w.resize(GridMetrics::cells(24, 6));
		auto *v = new QVBoxLayout(&w);
		auto *model = new QStandardItemModel(2, 1, &w);
		model->setItem(0, 0, new QStandardItem(QStringLiteral("alpha")));
		model->setItem(1, 0, new QStandardItem(QStringLiteral("beta")));
		auto *edit = new QLineEdit;
		v->addWidget(edit);
		auto *mapper = new QDataWidgetMapper(&w);
		mapper->setModel(model);
		mapper->addMapping(edit, 0);
		mapper->toFirst();
		w.show();
		QCoreApplication::processEvents();
		const QString first = Qtty::test::snapshot_of(w, 24, 6);
		mapper->toNext();
		QCoreApplication::processEvents();
		const QString next = Qtty::test::snapshot_of(w, 24, 6);
		CHECK(first.contains(QStringLiteral("alpha"))
		          && !first.contains(QStringLiteral("beta"))
		          && next.contains(QStringLiteral("beta"))
		          && edit->text() == QStringLiteral("beta"),
		      "a mapped form shows the row the mapper is on and changes with "
		      "it, so binding a form to a model reaches the frame rather "
		      "than only the widget");
		GridGuard::reset();
	}
	// scrollbar column: arrows, thumb, groove (F5 fix)
	{
		QListView list;
		auto *m = new QStringListModel(&list);
		QStringList rows;
		for (int i = 0; i < 100; ++i) rows << QStringLiteral("row %1").arg(i);
		m->setStringList(rows);
		list.setModel(m);
		list.setFrameShape(QFrame::NoFrame);
		show(list, 24, 10);
		CellBuffer b(26, 11);
		render_once(list, b);
		CHECK(buffer_contains(b, QStringLiteral("▲")) && buffer_contains(b, QStringLiteral("▼")),
		      "scrollbar arrows render");
		CHECK(buffer_contains(b, QStringLiteral("█")) && buffer_contains(b, QStringLiteral("░")),
		      "scrollbar thumb + groove render");
	}
	// slider: handle on track
	{
		QSlider slider(Qt::Horizontal);
		slider.setRange(0, 10); slider.setValue(5);
		show(slider, 20, 1);
		CellBuffer b(22, 2);
		render_once(slider, b);
		CHECK(buffer_contains(b, QStringLiteral("●")), "slider handle renders");
		CHECK(buffer_contains(b, QStringLiteral("─")), "slider track renders");
	}
	// splitter handle between panes
	{
		QSplitter split(Qt::Horizontal);
		split.addWidget(new QLabel("left"));
		split.addWidget(new QLabel("right"));
		// A splitter divides its width by the panes' size hints, and a QLabel's
		// hint is however wide its text happens to be -- 129 and 161 px here,
		// neither a cell multiple. The sizes are the application's to state, so
		// state them: 30 cells of width less the one-cell handle
		// (PM_SplitterWidth) leaves 29 to divide, 14 and 15.
		//
		// The order is the point, and show() from the helper above cannot give
		// it. setSizes() lays the panes out against the width the splitter has
		// when it is called, so the resize has to come first; and it has to
		// come before show(), because the guard counts the layout that show()
		// performs. Setting the sizes afterwards leaves the right pixels
		// behind a violation that has already been recorded -- measured: the
		// panes were 140 and 150 by the time anything rendered, and the suite
		// still reported four QLabel geometries off the grid.
		split.setAttribute(Qt::WA_DontShowOnScreen);
		split.resize(GridMetrics::cells(30, 4));
		split.setSizes({14 * GridMetrics::cw(), 15 * GridMetrics::cw()});
		split.show();
		QCoreApplication::processEvents();
		CellBuffer b(32, 5);
		render_once(split, b);
		CHECK(buffer_contains(b, QStringLiteral("│")), "splitter handle renders");
	}
	// A toolbar button underlines its mnemonic, read off the ACTION.
	//
	// Its key works: Alt+C on a toolbar action "&Cut" triggers it,
	// measured. What makes this different from the menu cases is where the
	// marker survives -- by the time a tool button reaches the style,
	// `QStyleOptionToolButton::text` is already "Cut", Qt having stripped
	// it. A QStyleOptionMenuItem keeps its marker; this one does not. An
	// index taken from the option is therefore always -1, and the first
	// version of this fix was a silent no-op that rendered exactly as
	// before.
	//
	// So the check would pass against a style that never marked anything if
	// it only asserted "nothing is underlined outside the label" -- it pins
	// the letter instead.
	{
		QToolBar bar;
		bar.addAction(QStringLiteral("&Cut"));
		bar.setAttribute(Qt::WA_DontShowOnScreen);
		bar.resize(GridMetrics::cells(20, 1));
		bar.show();
		QCoreApplication::processEvents();
		CellBuffer b(20, 1);
		render_once(bar, b);
		QString under;
		for (int x = 0; x < b.cols(); ++x)
			if (b.at(x, 0).attrs & Attrs(Attr::Underline)) under += b.at(x, 0).ch;
		CHECK(under == QStringLiteral("C"),
		      "a toolbar button underlines the letter its mnemonic uses");
	}

	// A menu ITEM does the same, and keeps a doubled ampersand literal.
	//
	// The item is a working key too: pressing 'o' in an open menu carrying
	// "&Open" triggers it, measured. It also carried the bug the menu bar
	// was fixed for -- `remove('&')` rather than `strip_mnemonic()`, which
	// does not know that "&&" is one literal ampersand, so "A && B"
	// rendered as "A  B".
	//
	// Both halves in one fixture, because they are the same rule seen twice:
	// the marked letter must be underlined AND the doubled one must survive
	// unmarked. A fix that underlined the wrong character would still print
	// the right text, and one that printed the right text could still
	// underline nothing.
	{
		QMenu menu;
		menu.addAction(QStringLiteral("&Open"));
		menu.addAction(QStringLiteral("A && B"));
		menu.setAttribute(Qt::WA_DontShowOnScreen);
		menu.resize(GridMetrics::cells(20, 4));
		menu.show();
		QCoreApplication::processEvents();
		CellBuffer b(20, 4);
		render_once(menu, b);
		QString text, under;
		for (int y = 0; y < b.rows(); ++y)
			for (int x = 0; x < b.cols(); ++x) {
				text += b.at(x, y).ch;
				if (b.at(x, y).attrs & Attrs(Attr::Underline))
					under += b.at(x, y).ch;
			}
		CHECK(text.contains(QStringLiteral("A & B")) && under == QStringLiteral("O"),
		      "a menu item underlines its mnemonic and keeps a doubled"
		      " ampersand");
	}

	// THE SAME AGREEMENT ON A VERTICAL BAR, AT BOTH ENDS. The thumb
	// arithmetic exists twice on purpose -- subControlRect copies
	// drawComplexControl's, because the hit test has to agree with the
	// picture -- and the check above asks that of a HORIZONTAL bar at one
	// value. The case the style's own comment measured is the other one: a
	// six-row VERTICAL bar, where clicking each drawn row gave 49, 40, 50,
	// 50, 60, 51 and the row drawn as track did nothing.
	//
	// Set equality rather than containment, which is what the horizontal
	// check asserts: every drawn thumb row is in the hit rect AND every row
	// of the hit rect is drawn as thumb. Containment alone passes a rect
	// that claims rows the picture calls track -- the exact fault measured.
	{
		const int cw3 = GridMetrics::cw(), ch3 = GridMetrics::ch();
		bool agree = true, drew = true;
		for (int value : {0, 50, 100}) {
			QScrollBar sb(Qt::Vertical);
			sb.setRange(0, 100);
			sb.setValue(value);
			sb.setPageStep(10);
			sb.setFixedSize(cw3, ch3 * 6);
			show(sb, 3, 6);
			CellBuffer b(3, 6);
			render_once(sb, b);
			QSet<int> drawn, hit;
			for (int y = 0; y < b.rows(); ++y)
				if (b.at(0, y).ch == QString(QChar(0x2588))) drawn.insert(y);
			QStyleOptionSlider o;
			o.initFrom(&sb);
			o.minimum = 0;
			o.maximum = 100;
			o.sliderPosition = value;
			o.sliderValue = value;
			o.pageStep = 10;
			o.orientation = Qt::Vertical;
			o.rect = sb.rect();
			o.subControls = QStyle::SC_All;
			const QRect th = sb.style()->subControlRect(
			    QStyle::CC_ScrollBar, &o, QStyle::SC_ScrollBarSlider, &sb);
			for (int y = th.top() / ch3; y <= th.bottom() / ch3; ++y)
				if (y >= 0 && y < b.rows()) hit.insert(y);
			if (drawn.isEmpty()) drew = false;
			if (drawn != hit) {
				agree = false;
				printf("info: vertical bar at %d draws thumb rows %d and the"
				       " hit test claims %d\n", value,
				       int(drawn.size()), int(hit.size()));
			}
		}
		CHECK(drew && agree,
		      "a vertical scroll bar's drawn thumb and its hit rectangle"
		      " cover the same rows, at both ends of the range and in the"
		      " middle");
	}

	// A menu bar underlines the letter its mnemonic uses.
	//
	// Measured before marking it: Alt+F on a bar carrying "&File" opens the
	// menu, so the affordance was real and invisible -- the oldest
	// convention a terminal menu bar has, missing while the key worked.
	//
	// The check pins WHICH letter, not merely that something is underlined:
	// marking the wrong character is the failure this can actually have,
	// since "&&" is a literal ampersand and counting one as a marker shifts
	// the mark. "E&xit" is the fixture for that -- the marked letter is not
	// the first.
	{
		QMenuBar bar;
		bar.addMenu(QStringLiteral("&File"));
		bar.addMenu(QStringLiteral("E&xit"));
		bar.setAttribute(Qt::WA_DontShowOnScreen);
		bar.resize(GridMetrics::cells(24, 1));
		bar.show();
		QCoreApplication::processEvents();
		CellBuffer b(24, 1);
		render_once(bar, b);
		QString under;
		for (int x = 0; x < b.cols(); ++x)
			if (b.at(x, 0).attrs & Attrs(Attr::Underline))
				under += b.at(x, 0).ch;
		CHECK(under == QStringLiteral("Fx"),
		      "a menu bar underlines the letter its mnemonic uses");
	}

	// The DEFAULT button is marked, because Enter activates it.
	//
	// Measured on a dialog whose focus was elsewhere: Enter fired the
	// default button and not the focused one, so the behaviour was right
	// while nothing on screen said WHICH button that was. A terminal user
	// pressing Enter could not tell what would happen.
	//
	// Bold rather than another bracket: a second pair costs two columns on
	// a screen short of them and collides with the brackets that already
	// mean "button", while an attribute costs none.
	{
		auto bold_cells = [](bool dflt) {
			QPushButton b(QStringLiteral("Go"));
			b.setDefault(dflt);
			b.setAttribute(Qt::WA_DontShowOnScreen);
			b.resize(GridMetrics::cells(12, 1));
			b.show();
			QCoreApplication::processEvents();
			CellBuffer buf(12, 1);
			render_once(b, buf);
			int n = 0;
			for (int x = 0; x < buf.cols(); ++x)
				if (buf.at(x, 0).attrs & Attrs(Attr::Bold)) ++n;
			return n;
		};
		// Both directions: marking everything would satisfy "the default is
		// bold" while saying nothing, and marking nothing would satisfy a
		// check that only looked at the ordinary button.
		CHECK(bold_cells(true) > 0 && bold_cells(false) == 0,
		      "a default button is marked and an ordinary one is not");
	}

	// A FLAT group box draws only its top rule.
	//
	// Qt documents `flat` as "only the top part of the frame is drawn in
	// most styles", and this drew the whole box either way -- measured, 36
	// border cells with `setFlat(true)` and 36 without, so the property
	// changed nothing at all.
	//
	// Asserted as fewer-and-still-something rather than as an exact count:
	// a flat box that drew NOTHING would satisfy "fewer" while losing the
	// rule Qt says to keep, and an exact number would pin this to one
	// width.
	{
		auto borders = [](bool flat) {
			QGroupBox g(QStringLiteral("Group"));
			g.setFlat(flat);
			auto *v = new QVBoxLayout(&g);
			v->addWidget(new QLabel(QStringLiteral("body")));
			g.setAttribute(Qt::WA_DontShowOnScreen);
			g.resize(GridMetrics::cells(18, 5));
			g.show();
			QCoreApplication::processEvents();
			CellBuffer b(18, 5);
			render_once(g, b);
			int n = 0;
			for (int y = 0; y < b.rows(); ++y)
				for (int x = 0; x < b.cols(); ++x) {
					const QString &ch = b.at(x, y).ch;
					if (ch == QStringLiteral("│") || ch == QStringLiteral("─")
					    || ch == QStringLiteral("┌") || ch == QStringLiteral("┐")
					    || ch == QStringLiteral("└") || ch == QStringLiteral("┘"))
						++n;
				}
			return n;
		};
		const int boxed = borders(false), flat = borders(true);
		CHECK(flat > 0 && flat < boxed,
		      "a flat group box draws its top rule and not the whole box");
	}

	// A line edit that says it has no frame gets none -- and one that says
	// it has a frame still gets it.
	//
	// Both directions, because they fail in opposite ways: honouring the
	// flag by drawing nothing at all would pass a check that only asked
	// about the spin box, and drawing regardless would pass one that only
	// asked about a plain editor.
	//
	// The case that found it is a QSpinBox. Its internal QLineEdit is
	// frameless by construction, since the spin box draws the frame and
	// the editor sits inside it -- so a box drawn for the editor anyway
	// put two borders in adjacent columns and the widget opened with two
	// corners.
	{
		QSpinBox spin;
		spin.setRange(0, 999);
		spin.setValue(42);
		spin.setAttribute(Qt::WA_DontShowOnScreen);
		spin.resize(GridMetrics::cells(14, 3));
		spin.show();
		QCoreApplication::processEvents();
		CellBuffer sb(14, 3);
		render_once(spin, sb);
		int corners = 0;
		for (int x = 0; x < sb.cols(); ++x)
			if (sb.at(x, 0).ch == QStringLiteral("┌")) ++corners;

		QLineEdit plain;
		plain.setText(QStringLiteral("hi"));
		plain.setAttribute(Qt::WA_DontShowOnScreen);
		plain.resize(GridMetrics::cells(14, 3));
		plain.show();
		QCoreApplication::processEvents();
		CellBuffer pb(14, 3);
		render_once(plain, pb);
		bool framed = false;
		for (int x = 0; x < pb.cols(); ++x)
			if (pb.at(x, 0).ch == QStringLiteral("┌")) framed = true;

		// AND ONE TALL ENOUGH TO BE BOXED IF THE RULE WERE DROPPED, which
		// the spin box above no longer is. Its editor is the frameless one,
		// and 9c34bf8 inset that editor to the rows INSIDE the frame -- so
		// at three rows it is one row tall, the `c.height() >= 2` arm that
		// draws the box cannot be reached, and removing the frameless
		// early return changes nothing. Measured by the full sweep: the
		// entry for that rule reddened no check at all.
		//
		// A frameless editor of its own, three rows tall, restores the
		// question: the early return is the only thing standing between it
		// and a box.
		QLineEdit bare;
		bare.setFrame(false);
		bare.setText(QStringLiteral("hi"));
		bare.setAttribute(Qt::WA_DontShowOnScreen);
		bare.resize(GridMetrics::cells(14, 3));
		bare.show();
		QCoreApplication::processEvents();
		CellBuffer bb(14, 3);
		render_once(bare, bb);
		bool bare_boxed = false;
		for (int x = 0; x < bb.cols(); ++x)
			if (bb.at(x, 0).ch == QStringLiteral("┌")) bare_boxed = true;
		printf("info: a 3-row spin box shows %d corner(s), a framed editor"
		       " %d, a frameless one %d\n", corners, int(framed),
		       int(bare_boxed));
		CHECK(corners == 1 && framed && !bare_boxed,
		      "a frameless line edit draws no box and a framed one still"
		      " does");
	}

	// No container puts its own border flush against a framed child's.
	//
	// This is the tab defect's family swept rather than its one instance:
	// a container draws a one-cell border and then insets its content by
	// something that is not a cell, so a framed child -- an item view, a
	// nested QFrame -- lands its edge in the next column and the two read
	// as one doubled rule.
	//
	// The population is NAMED and its one exemption is named with it,
	// because a sweep that quietly skipped the awkward case would pass for
	// the wrong reason. QScrollArea is excluded and is not a defect: its
	// viewport IS inset a full cell -- measured, x=10 at cw=10 -- and the
	// child's own border then sits immediately inside it. That is two
	// frames with no margin between them, which is the open question in
	// section 8.25 rather than a wrong inset, and it stays visible here so
	// that settling it settles this line too.
	{
		const auto doubled = [](QWidget *host, int cols, int rows) {
			host->setAttribute(Qt::WA_DontShowOnScreen);
			host->resize(GridMetrics::cells(cols, rows));
			host->show();
			QCoreApplication::processEvents();
			CellBuffer b(cols, rows);
			render_once(*host, b);
			int n = 0;
			for (int y = 0; y < b.rows(); ++y)
				for (int x = 0; x + 1 < b.cols(); ++x)
					if (b.at(x, y).ch == QStringLiteral("│")
					    && b.at(x + 1, y).ch == QStringLiteral("│"))
						++n;
			return n;
		};
		int offenders = 0, swept = 0;
		{
			QGroupBox g(QStringLiteral("Group"));
			auto *v = new QVBoxLayout(&g);
			auto *l = new QListWidget; l->addItem(QStringLiteral("x"));
			v->addWidget(l);
			++swept; if (doubled(&g, 24, 7)) ++offenders;
		}
		{
			QTabWidget t;
			auto *page = new QWidget;
			auto *v = new QVBoxLayout(page);
			auto *l = new QListWidget; l->addItem(QStringLiteral("x"));
			v->addWidget(l);
			t.addTab(page, QStringLiteral("T"));
			++swept; if (doubled(&t, 24, 8)) ++offenders;
		}
		{
			QToolBox tb;
			auto *page = new QWidget;
			auto *v = new QVBoxLayout(page);
			auto *l = new QListWidget; l->addItem(QStringLiteral("x"));
			v->addWidget(l);
			tb.addItem(page, QStringLiteral("One"));
			++swept; if (doubled(&tb, 24, 8)) ++offenders;
		}
		{
			QFrame f; f.setFrameStyle(QFrame::StyledPanel);
			auto *v = new QVBoxLayout(&f);
			auto *l = new QListWidget; l->addItem(QStringLiteral("x"));
			v->addWidget(l);
			++swept; if (doubled(&f, 24, 7)) ++offenders;
		}
		{
			QMainWindow mw;
			auto *l = new QListWidget; l->addItem(QStringLiteral("x"));
			mw.setCentralWidget(l);
			++swept; if (doubled(&mw, 24, 7)) ++offenders;
		}
		{
			QDockWidget d(QStringLiteral("Dock"));
			auto *l = new QListWidget; l->addItem(QStringLiteral("x"));
			d.setWidget(l);
			++swept; if (doubled(&d, 24, 7)) ++offenders;
		}
		// The name says COLUMN, and the precision is the point. Sweeping
		// the other axis -- two horizontal rules on adjacent ROWS -- every
		// one of these fails: 36 cells in a QFrame, 18 in a QGroupBox, 17
		// in a QToolBox. That is not the same defect and not a defect at
		// all. `PM_LayoutTopMargin` is deliberately 0 where the left and
		// right margins are a cell, and the reason is written beside it:
		// "a column of eighty is cheap where a row of twenty-four is not".
		// So nested frames are separated by a column and stacked without a
		// row, on purpose.
		//
		// A check called "no container's border sits flush against a
		// framed child's" would therefore claim an axis it never looked
		// at, and would be false on the axis it implied.
		CHECK(swept == 6 && offenders == 0,
		      "no container's border shares a column with a framed"
		      " child's");
	}

	// A QTabWidget's page must clear the frame that is actually DRAWN.
	//
	// The pane's border is one cell wide, and the base style inset the page
	// by its own two-pixel frame width -- so a framed child put its edge in
	// the column next to the tab's, and the two read as one doubled rule.
	// Reported from fuzzypickles, whose chat tab "opens with two corners and
	// runs two rules down both panes"; their panes are item views, which are
	// QFrames carrying a StyledPanel.
	//
	// Asserted as a RELATIONSHIP -- the gap between the two borders -- rather
	// than as a column number, which would pin this to one terminal width and
	// one frame width.
	{
		// initStyleOption() is protected, and the option is what lets this
		// ask the style the same question Qt's own layout asks it.
		class Tabs : public QTabWidget {
		public:
			QStyleOptionTabWidgetFrame frame_option() const {
				QStyleOptionTabWidgetFrame o;
				initStyleOption(&o);
				return o;
			}
		};
		Tabs tabs;
		auto *page = new QWidget;
		auto *v = new QVBoxLayout(page);
		auto *inner = new QListWidget;
		inner->addItem(QStringLiteral("x"));
		v->addWidget(inner);
		tabs.addTab(page, QStringLiteral("T"));
		tabs.setAttribute(Qt::WA_DontShowOnScreen);
		tabs.resize(GridMetrics::cells(20, 7));
		tabs.show();
		QCoreApplication::processEvents();
		CellBuffer b(20, 7);
		render_once(tabs, b);
		// The row through the middle: the tab's rule, then the pane's, with
		// at least one cell that is neither between them.
		int first = -1, second = -1;
		const int row = 3;
		for (int x = 0; x < b.cols(); ++x)
			if (b.at(x, row).ch == QStringLiteral("│")) {
				if (first < 0) first = x;
				else if (second < 0) { second = x; break; }
			}
		CHECK(first >= 0 && second > first + 1,
		      "a tab widget's page clears the border it draws");
		// AND THE SAME QUESTION ABOUT THE OTHER AXIS, which the scan above
		// structurally cannot ask: it walks a ROW looking for two vertical
		// bars, so it is blind to anything the top and bottom borders do.
		// They did the wrong thing for as long as it took to look --
		// SE_TabWidgetTabContents stated its horizontal inset in cells and
		// left r.top() and r.height() at the base style's two pixels, which
		// round to no rows at all, so the page began ON the pane's top rule.
		//
		// Found while rendering netcfgd's nesting for 8.747 rather than by
		// this fixture, which is the lesson: a check is blind along the axis
		// it scans.
		//
		// Asserted as the gap between the two borders on each edge, in
		// cells, for the same reason the row scan above is a relationship --
		// a row number would pin it to one terminal height.
		const QStyleOptionTabWidgetFrame fo = tabs.frame_option();
		const QRect pane = tabs.style()->subElementRect(
		    QStyle::SE_TabWidgetTabPane, &fo, &tabs);
		const QRect page_rect = tabs.style()->subElementRect(
		    QStyle::SE_TabWidgetTabContents, &fo, &tabs);
		const int ch = GridMetrics::ch();
		CHECK(page_rect.top() - pane.top() >= ch,
		      "and clears it above as well, the top border being drawn no "
		      "less than the sides");
		CHECK(pane.bottom() - page_rect.bottom() >= ch,
		      "and below, which is the same border's other end");
		// The rendered consequence, which is what a reader of the terminal
		// sees: the pane's top rule carries the pane's own corner and
		// nobody else's. With the page on that row, the child's corner
		// landed in it and the row held two.
		int top_row = -1, corners = 0;
		for (int y = 0; y < b.rows() && top_row < 0; ++y)
			for (int x = 0; x < b.cols(); ++x)
				if (b.at(x, y).ch == QStringLiteral("\u250c")) {
					top_row = y;
					break;
				}
		if (top_row >= 0) {
			for (int x = 0; x < b.cols(); ++x)
				if (b.at(x, top_row).ch == QStringLiteral("\u250c"))
					++corners;
		}
		CHECK(top_row >= 0 && corners == 1,
		      "so the topmost rule drawn carries one opening corner, not a "
		      "framed child's as well");
	}

	// AND THE SIZE A TAB WIDGET ASKS FOR HAS ROOM FOR THAT BORDER. 8.904.
	for (const bool document : {false, true}) {
		QTabWidget tabs;
		tabs.setDocumentMode(document);
		auto *page = new QWidget;
		auto *v = new QVBoxLayout(page);
		for (int i = 0; i < 4; ++i)
			v->addWidget(new QCheckBox(QStringLiteral("a check box, one row")));
		tabs.addTab(page, QStringLiteral("T"));
		tabs.setAttribute(Qt::WA_DontShowOnScreen);
		tabs.resize(tabs.minimumSizeHint());
		tabs.show();
		QCoreApplication::processEvents();
		const int rows = tabs.height() / GridMetrics::ch();
		printf("info: a tab widget %d rows high gives its page %dx%d of %dx%d\n",
		       rows, page->width(), page->height(), page->minimumSizeHint().width(),
		       page->minimumSizeHint().height());
		if (document) {
			CHECK(rows == 5 && page->height() == page->minimumSizeHint().height(),
			      "one in document mode has no border and takes no room for one");
			continue;
		}
		CHECK(page->height() >= page->minimumSizeHint().height()
		      && page->width() >= page->minimumSizeHint().width(),
		      "a tab widget at its smallest has room for its page inside the"
		      " border it draws");
	}

	// The same handle between FRAMED panes, where it must not render.
	//
	// Reported from fuzzypickles, whose chat tab splits two framed panes:
	// the handle drew a bar between the two panes' own borders, so a
	// terminal showed three vertical rules side by side where it wants
	// one. The bar is right above and wrong here, and the difference is
	// whether anything else is already drawing an edge in that column.
	//
	// Both directions are asserted, because a fix that simply stopped
	// drawing the handle would pass this and fail the check above -- and
	// one that changed nothing would pass that and fail this.
	{
		QSplitter split(Qt::Horizontal);
		for (const char *t : {"left", "right"}) {
			auto *f = new QFrame;
			f->setFrameStyle(QFrame::StyledPanel);
			auto *v = new QVBoxLayout(f);
			v->addWidget(new QLabel(QLatin1String(t)));
			split.addWidget(f);
		}
		split.setAttribute(Qt::WA_DontShowOnScreen);
		split.resize(GridMetrics::cells(30, 5));
		split.setSizes({14 * GridMetrics::cw(), 15 * GridMetrics::cw()});
		split.show();
		QCoreApplication::processEvents();
		CellBuffer b(32, 6);
		render_once(split, b);
		// The row through the middle of the panes: exactly two vertical
		// rules on the left pane's side of centre and its neighbour's,
		// with a blank between them rather than a third.
		int rules = 0, blank_between = 0;
		const int row = 2;
		for (int x = 0; x + 1 < b.cols(); ++x) {
			if (b.at(x, row).ch == QStringLiteral("│")) {
				++rules;
				if (b.at(x + 1, row).ch == QStringLiteral(" ")
				    && b.at(x + 2, row).ch == QStringLiteral("│"))
					++blank_between;
			}
		}
		CHECK(rules == 4 && blank_between == 1,
		      "a splitter between framed panes leaves a gap, not a third"
		      " rule");
	}
	// A MIXED splitter keeps its bar, which is what "all panes" rather than
	// "any pane" buys.
	//
	// The style cannot tell which handle it is drawing -- `opt->rect` is the
	// handle's own rect at origin (0,0) while `handle(i)->geometry()` is its
	// place in the splitter, measured -- so the question it CAN answer is
	// about the panes as a set. All framed means no bar is needed anywhere.
	// One unframed pane means some junction has nothing else marking it, and
	// a missing separator is worse than a doubled rule.
	{
		QSplitter split(Qt::Horizontal);
		auto *f = new QFrame;
		f->setFrameStyle(QFrame::StyledPanel);
		auto *fv = new QVBoxLayout(f);
		fv->addWidget(new QLabel(QStringLiteral("framed")));
		split.addWidget(f);
		auto *bare = new QLabel(QStringLiteral("bare"));
		bare->setFrameStyle(QFrame::NoFrame);
		split.addWidget(bare);
		split.setAttribute(Qt::WA_DontShowOnScreen);
		split.resize(GridMetrics::cells(30, 5));
		split.setSizes({14 * GridMetrics::cw(), 15 * GridMetrics::cw()});
		split.show();
		QCoreApplication::processEvents();
		CellBuffer b(32, 6);
		render_once(split, b);
		// The row through the middle carries the framed pane's two edges
		// AND the handle's bar: three rules, where two framed panes give
		// two.
		int rules = 0;
		for (int x = 0; x < b.cols(); ++x)
			if (b.at(x, 2).ch == QStringLiteral("│")) ++rules;
		CHECK(rules >= 3,
		      "and a splitter with one unframed pane keeps its bar");
	}
	// line edit: a selection is reverse video, the same as every other
	// selection in the program.
	//
	// It used to be the desktop's QPalette::Highlight as a literal RGB, which
	// qtty/theme.h's own rule forbids -- the default theme keeps every role at
	// Color::Default and marks emphasis with attrs, not colour -- and which
	// made the most common highlight in a program depend on which desktop
	// launched it. Measured side by side before the change: a QLineEdit's
	// selection came out bg=#308cc6 while a list's came out reverse.
	{
		QLineEdit edit;
		edit.setText("hello");
		show(edit, 20, 3);
		edit.selectAll();
		QCoreApplication::processEvents();
		CellBuffer b(22, 4);
		render_once(edit, b);
		QPoint h = findText(b, QStringLiteral("hello"));
		CHECK(h.x() >= 0, "line edit text renders");
		CHECK(h.x() >= 0 && (b.at(h.x(), h.y()).attrs & Attr::Reverse)
		      && b.at(h.x(), h.y()).bg.kind() == Color::Default,
		      "a text selection is reverse video, not the desktop's colour");
	}
	// menu: items, separator, shortcut, selected item highlight
	{
		QMenu menu;
		QAction *open = menu.addAction("Open");
		open->setShortcut(QKeySequence(QStringLiteral("Ctrl+O")));
		menu.addSeparator();
		menu.addAction("Quit");
		menu.setAttribute(Qt::WA_DontShowOnScreen);
		menu.popup(QPoint(0, 0));
		menu.setActiveAction(open);
		QCoreApplication::processEvents();
		CellBuffer b(30, 8);
		render_once(menu, b);
		QPoint o = findText(b, QStringLiteral("Open"));
		CHECK(o.x() >= 0, "menu item renders");
		CHECK(o.x() >= 0 && (b.at(o.x(), o.y()).attrs & Attr::Reverse),
		      "active menu item highlighted");
		CHECK(buffer_contains(b, QStringLiteral("─")), "separator renders");
		CHECK(findText(b, QStringLiteral("Ctrl+O")).x() >= 0, "shortcut right-aligned");
		menu.close();
	}

	// item views: the roles CellItemDelegate carries (design.md sections 8.4,
	// 8.6 and 17.2), on the QTableView the tier had never exercised at all.
	// Channel A already draws an item's frame -- the selection fill, and the
	// suppression of the pixel panels -- from CE_ItemViewItem, and the checks
	// below deliberately assert none of that. What they assert is the DATA the
	// style is handed and cannot lay out: the check state, the decoration, and
	// where the alignment asks for the text. Every one of them fails with the
	// delegate left uninstalled.
	{
		const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
		QStandardItemModel model(2, 2);
		auto *checked = new QStandardItem(QStringLiteral("open"));
		checked->setCheckable(true);
		checked->setCheckState(Qt::Checked);
		auto *clear = new QStandardItem(QStringLiteral("shut"));
		clear->setCheckable(true);
		clear->setCheckState(Qt::Unchecked);
		model.setItem(0, 0, checked);
		model.setItem(1, 0, clear);
		auto *right = new QStandardItem(QStringLiteral("42"));
		right->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
		model.setItem(0, 1, right);
		model.setItem(1, 1, new QStandardItem(QStringLiteral("7")));

		QTableView table;
		table.setModel(&model);
		table.setItemDelegate(new CellItemDelegate(&table));
		table.setFrameShape(QFrame::NoFrame);
		// Both headers sized in cells, stated rather than left to the header's
		// own hint -- and shown rather than hidden, which is not cosmetic: the
		// corner button between them takes its geometry from the two headers,
		// and a QTableView whose headers are hidden leaves it at the size it
		// was constructed with, which is off the row grid. GridGuard does not
		// exempt it, so hiding the headers here costs a violation.
		table.horizontalHeader()->setFixedHeight(ch);
		table.horizontalHeader()->setDefaultSectionSize(12 * cw);
		table.verticalHeader()->setFixedWidth(4 * cw);
		table.verticalHeader()->setDefaultSectionSize(ch);
		show(table, 30, 6);
		table.setRowHeight(1, 3 * ch);
		QCoreApplication::processEvents();
		CellBuffer b(32, 7);
		render_once(table, b);

		// An item wider than the view it is in. Every write the delegate
		// makes goes straight into the buffer, so nothing bounds them: the
		// budget is the ITEM's rectangle, and an item is entitled to be
		// wider than the view showing it. GridStyle installs a clip on each
		// of its three entry points; the drawControl() the delegate calls
		// installs and tears down its own before returning, so it does not
		// cover the delegate's own writes.
		//
		// Four things had to be true at once for this to be visible, which
		// is why no existing fixture sees it: the buffer must be wider than
		// the view (or CellBuffer::at() absorbs the overdraw into its junk
		// cell), a column must exceed the viewport, the text must be RIGHT
		// aligned so the whole label lands past the edge, and something must
		// own the cells it lands in so the damage is not blank-on-blank.
		{
			QWidget host;
			auto *narrow = new QTableView(&host);
			auto *m2 = new QStandardItemModel(1, 2, &host);
			m2->setItem(0, 0, new QStandardItem(QStringLiteral("alpha")));
			auto *wide = new QStandardItem(QStringLiteral("TOTAL"));
			wide->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
			m2->setItem(0, 1, wide);
			narrow->setModel(m2);
			narrow->setFrameShape(QFrame::NoFrame);
			narrow->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
			narrow->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
			narrow->horizontalHeader()->setFixedHeight(ch);
			narrow->horizontalHeader()->setDefaultSectionSize(12 * cw);
			narrow->verticalHeader()->setFixedWidth(2 * cw);
			narrow->verticalHeader()->setDefaultSectionSize(ch);
			narrow->setItemDelegate(new CellItemDelegate(narrow));
			narrow->setGeometry(0, 0, 16 * cw, 6 * ch);
			// The cells to the right belong to somebody else.
			auto *sib = new QLabel(QStringLiteral("....................."), &host);
			sib->setGeometry(16 * cw, 0, 20 * cw, ch);
			show(host, 40, 6);
			CellBuffer wideb(40, 7);
			render_once(host, wideb);

			const int view_right = 16;
			const QPoint spill = findText(wideb, QStringLiteral("TOTAL"));
			const QPoint kept = findText(wideb, QStringLiteral("alpha"));
			printf("info: TOTAL at x=%d, alpha at x=%d, view ends at %d\n",
			       spill.x(), kept.x(), view_right);
			// Both halves. "Nothing outside" alone is satisfied by a
			// delegate that draws nothing at all, which is the failure the
			// suite's other item-view checks exist to catch.
			CHECK(kept.x() >= 0 && kept.x() < view_right,
			      "an item view still draws the labels that fit");
			CHECK(spill.x() < 0 || spill.x() < view_right,
			      "and writes none of them past the edge of the view");
		}

		// Two labels written with no budget at all. The push button's is
		// cut by its own clip, so a long label loses its closing bracket
		// with nothing to say it was cut -- the tab's fault again, in
		// another control. The menu bar item's clip is the whole BAR, not
		// the item, so an over-long title is not cut at all: it writes into
		// the next item's cells.
		{
			const auto draw_into = [&](CellBuffer &b, QStyle::ControlElement ce,
			                           const QStyleOption &o) {
				Qtty::CellPaintDevice d(b);
				QPainter p(&d);
				QApplication::style()->drawControl(ce, &o, &p, nullptr);
				p.end();
				return b.to_text().split(QLatin1Char('\n')).value(0);
			};

			CellBuffer bb(10, 1);
			QStyleOptionButton bo;
			bo.rect = QRect(0, 0, 8 * cw, ch);
			bo.state = QStyle::State_Enabled;
			bo.text = QStringLiteral("Save Changes");
			const QString btn = draw_into(bb, QStyle::CE_PushButtonLabel, bo);

			CellBuffer mb(16, 1);
			QStyleOptionMenuItem mo;
			mo.rect = QRect(0, 0, 6 * cw, ch);
			mo.state = QStyle::State_Enabled;
			mo.menuItemType = QStyleOptionMenuItem::Normal;
			mo.text = QStringLiteral("Formatting");
			const QString mbi = draw_into(mb, QStyle::CE_MenuBarItem, mo);

			printf("info: a squeezed button is [%s] and a menu bar item"
			       " [%s]\n", qPrintable(btn.trimmed()),
			       qPrintable(mbi.trimmed()));
			CHECK(btn.contains(QLatin1Char('>')),
			      "a button too narrow for its label keeps its closing"
			      " bracket");
			CHECK(mbi.trimmed().size() <= 6,
			      "and a menu bar item does not write past its own cells");
		}

		// A progress bar nobody has set a value on. Qt constructs one with
		// value -1 against a minimum of 0, and QProgressBar::text() returns
		// an EMPTY string for a value below the minimum -- that empty string
		// is Qt saying "there is no percentage to show", and the style read
		// it as "nobody supplied text, so make one up". A fresh or reset bar
		// wrote -1% across itself.
		//
		// The CONTROL is the same bar with a value: the number must still be
		// written, or this would be "fixed" by never labelling anything.
		{
			const auto bar_text = [&](bool set_value) {
				QProgressBar pb;
				if (set_value) pb.setValue(40);
				pb.setFixedSize(cw * 18, ch);
				show(pb, 20, 2);
				CellBuffer b(20, 2);
				render_once(pb, b);
				return b.to_text().trimmed();
			};
			const QString fresh = bar_text(false), set = bar_text(true);
			printf("info: a fresh progress bar reads [%s]; one at 40 reads"
			       " [%s]\n", qPrintable(fresh), qPrintable(set));
			CHECK(set.contains(QStringLiteral("40%")),
			      "a progress bar with a value writes it");
			CHECK(!fresh.contains(QStringLiteral("-1")),
			      "and one with no value yet writes no percentage at all");
		}

		// THE VOCABULARY, PINNED AGAINST THE PAGE THAT PUBLISHES IT.
		// `doc/keyboard-first.md` has a table under "What the marks
		// mean" -- the whole set of characters a control says what it is
		// with -- and a table copied out of source goes stale the first
		// time a glyph moves, silently, in the one document an adopter
		// reads to learn the vocabulary.
		//
		// It exists because the absence cost something measurable: a
		// mark was nearly spelled "(X)" for a message box, which is a
		// CHOSEN RADIO BUTTON here, and the collision was found by
		// remembering the source rather than by reading anything.
		//
		// EVERY ROW, and that is the point of the list rather than a
		// sample of it. The first version of this check covered five of
		// twenty-one and the page said "every row above is rendered by a
		// check" -- a name claiming exhaustiveness over an enumeration
		// that had not achieved it, which is the one shape `evidence.md`
		// says to verify the quantifier of rather than the assertion.
		{
			// A table of DATA and one factory with a switch, rather than a
			// lambda per row: twenty-four inline lambdas nest two levels
			// deeper than the list that holds them, which the style gate
			// reads as under-indentation and which is genuinely harder to
			// scan than a switch.
			struct Row { const char *what; const char *mark; int kind; int cols; };
			static const Row rows[] = {
				{ "push button",              "<Save>",        0, 16 },
				{ "push button with a menu",  "<Save\u25BE>",   1, 16 },
				{ "check box, clear",         "[ ] Wrap",      2, 16 },
				{ "check box, ticked",        "[x] Wrap",      3, 16 },
				{ "check box, partial",       "[-] Wrap",      4, 16 },
				{ "radio, unchosen",          "( ) One",       5, 16 },
				{ "radio, chosen",            "(o) One",       6, 16 },
				{ "line edit",                "[text",         7, 16 },
				{ "password field",           "\u25CF\u25CF\u25CF",  8, 16 },
				{ "field with a clear button", "\u2715]",        9, 16 },
				{ "combo box",                "\u25BE]",        10, 16 },
				{ "spin box",                 "\u25B4\u25BE]",  11, 16 },
				{ "tool button with a menu",  "\u25BE",         12, 16 },
				{ "slider",                   "\u25CF",         13, 16 },
				{ "scroll bar",               "\u25C0",         14, 16 },
				{ "progress bar",             "\u2588",         15, 20 },
				{ "tabs",                     "[One      ][Two      ]", 16, 22 },
				{ "tabs you can close",       "\u2715]",        17, 22 },
				{ "a ticked menu item",       "\u2713 Word wrap", 18, 22 },
				{ "a chosen exclusive item",  "\u2022 By name", 19, 22 },
				{ "a submenu",                "\u25B8",         20, 22 },
				{ "a tree row that opens",    "\u25B8 Folder",  21, 22 },
				{ "a tree row that is open",  "\u25BE Folder",  24, 22 },
				// FIVE THE PAGE DID NOT PUBLISH, found by comparing the
				// glyphs this style draws against the glyphs that table
				// names -- which is the quantifier checked from the other
				// side. "The whole visual vocabulary, in one place" was
				// missing the box a framed widget draws, the doubled box
				// it draws when it has the focus, a vertical scroll bar's
				// arrows, a dock's float button and the left-pointing
				// arrow. A user meeting one of those had nowhere to look.
				{ "a framed widget",          "\u250C",         25, 16 },
				{ "a framed widget, focused", "\u2554",         26, 16 },
				{ "a vertical scroll bar",    "\u25B2",         27, 4 },
				{ "a dock's float button",    "\u2197",         28, 24 },
				{ "a left-pointing arrow",    "\u25C2",         29, 8 },
				{ "the file dialog's buttons",
				  "\u25C2 \u25B8 \u25B4 + \u2237 \u2261",         30, 80 },
				{ "Qt's own pictures on buttons",
				  "[\u25BA][\u2016][\u25A0][\u00AB][\u00BB][_][\u25A1][\u25AB][\u21BB]",
				  31, 30 },
				{ "a widget out of reach",    "QVideoWidget", 22, 22 },
				// The shaded cell, the one row of the table that is not a
				// control's own mark. It used to stand for a picture too
				// small to place, and that rule has moved to the backend --
				// a small image is a placement now and a terminal that
				// cannot draw one composes it as a mosaic. What still draws
				// the shade is a bar with no length to report.
				{ "a bar whose length is unknown", "\u2592",   23, 20 },
			};
			const auto marked_menu = []() {
				auto *m = new QMenu;
				auto *wrap = m->addAction(QStringLiteral("Word wrap"));
				wrap->setCheckable(true);
				wrap->setChecked(true);
				auto *g = new QActionGroup(m);
				g->setExclusive(true);
				auto *by = m->addAction(QStringLiteral("By name"));
				by->setCheckable(true);
				g->addAction(by);
				by->setChecked(true);
				m->addMenu(QStringLiteral("Recent"))
				    ->addAction(QStringLiteral("a.txt"));
				return static_cast<QWidget *>(m);
			};
			const auto make = [&](int kind) -> QWidget * {
				switch (kind) {
				case 0:
					return new QPushButton(QStringLiteral("Save"));
				case 1: {
					auto *b = new QPushButton(QStringLiteral("Save"));
					auto *m = new QMenu(b);
					m->addAction(QStringLiteral("x"));
					b->setMenu(m);
					return b;
				}
				case 2:
					return new QCheckBox(QStringLiteral("Wrap"));
				case 3: {
					auto *c = new QCheckBox(QStringLiteral("Wrap"));
					c->setChecked(true);
					return c;
				}
				case 4: {
					auto *c = new QCheckBox(QStringLiteral("Wrap"));
					c->setTristate(true);
					c->setCheckState(Qt::PartiallyChecked);
					return c;
				}
				case 5:
					return new QRadioButton(QStringLiteral("One"));
				case 6: {
					auto *b = new QRadioButton(QStringLiteral("One"));
					b->setChecked(true);
					return b;
				}
				case 7:
					return new QLineEdit(QStringLiteral("text"));
				case 8: {
					auto *e = new QLineEdit(QStringLiteral("secret"));
					e->setEchoMode(QLineEdit::Password);
					return e;
				}
				case 9: {
					auto *e = new QLineEdit(QStringLiteral("query"));
					e->setClearButtonEnabled(true);
					return e;
				}
				case 10: {
					auto *c = new QComboBox;
					c->addItem(QStringLiteral("One"));
					return c;
				}
				case 11: {
					auto *sp = new QSpinBox;
					sp->setValue(3);
					return sp;
				}
				case 12: {
					auto *t = new QToolButton;
					t->setText(QStringLiteral("Cut"));
					auto *m = new QMenu(t);
					m->addAction(QStringLiteral("x"));
					t->setMenu(m);
					return t;
				}
				case 13: {
					auto *sl = new QSlider(Qt::Horizontal);
					sl->setValue(50);
					return sl;
				}
				case 14: {
					auto *sb = new QScrollBar(Qt::Horizontal);
					sb->setRange(0, 100);
					sb->setValue(20);
					return sb;
				}
				case 15: {
					auto *pb = new QProgressBar;
					pb->setValue(40);
					return pb;
				}
				case 16: case 17: {
					auto *t = new QTabBar;
					t->addTab(QStringLiteral("One"));
					t->addTab(QStringLiteral("Two"));
					t->setTabsClosable(kind == 17);
					return t;
				}
				case 18: case 19: case 20:
					return marked_menu();
				case 21: {
					auto *t = new QTreeWidget;
					t->setHeaderHidden(true);
					auto *top = new QTreeWidgetItem(
					    t, QStringList(QStringLiteral("Folder")));
					new QTreeWidgetItem(top, QStringList(QStringLiteral("k")));
					return t;
				}
				case 24: {
					// The same tree, expanded. The open mark had no row in the
					// vocabulary at all until a file manager was walked against
					// this library: the page published the mark that says a
					// folder OPENS and never the one that says it is open,
					// which is half of the only thing a tree tells its user.
					auto *t = new QTreeWidget;
					t->setHeaderHidden(true);
					auto *top = new QTreeWidgetItem(
					    t, QStringList(QStringLiteral("Folder")));
					new QTreeWidgetItem(top, QStringList(QStringLiteral("k")));
					t->expandAll();
					return t;
				}
				case 25: {
					auto *l = new QListWidget;
					new QListWidgetItem(QStringLiteral("one"), l);
					return l;
				}
				case 26: {
					// The doubled box is drawn for a framed widget that
					// OWNS FOCUS, so the fixture has to own it -- set in
					// showEvent because the harness shows the widget
					// after the factory has returned it.
					struct FocusedList : QListWidget {
						using QListWidget::QListWidget;
						void showEvent(QShowEvent *e) override {
							QListWidget::showEvent(e);
							setFocus();
							Qtty::set_focus_widget(this);
						}
					};
					auto *l = new FocusedList;
					new QListWidgetItem(QStringLiteral("one"), l);
					return l;
				}
				case 27: {
					auto *sb = new QScrollBar(Qt::Vertical);
					sb->setRange(0, 100);
					sb->setValue(50);
					return sb;
				}
				case 28: {
					// IN A MAIN WINDOW, because a dock shown on its own is
					// floating and draws no title-bar buttons at all --
					// measured, a plain box. The buttons are what this row
					// is about, and they exist where a dock is docked.
					auto *win = new QMainWindow;
					win->setCentralWidget(new QTextEdit);
					auto *d = new QDockWidget(QStringLiteral("Files"), win);
					d->setFeatures(QDockWidget::DockWidgetClosable
					               | QDockWidget::DockWidgetFloatable);
					d->setWidget(new QListWidget);
					win->addDockWidget(Qt::LeftDockWidgetArea, d);
					return win;
				}
				case 29: {
					auto *t = new QToolButton;
					t->setArrowType(Qt::LeftArrow);
					return t;
				}
				case 31: {
					// With neither text nor a tool tip, which is what
					// brings the marks out.
					auto *row = new QWidget;
					const QStyle::StandardPixmap icons[] = {
						QStyle::SP_MediaPlay, QStyle::SP_MediaPause,
						QStyle::SP_MediaStop, QStyle::SP_MediaSkipBackward,
						QStyle::SP_MediaSkipForward,
						QStyle::SP_TitleBarMinButton,
						QStyle::SP_TitleBarMaxButton,
						QStyle::SP_TitleBarNormalButton,
						QStyle::SP_BrowserReload };
					int at = 0;
					for (const QStyle::StandardPixmap which : icons) {
						auto *b = new QToolButton(row);
						b->setIcon(qApp->style()->standardIcon(which));
						b->setGeometry(at * cw, 0, 3 * cw, ch);
						at += 3;
					}
					return row;
				}
				case 30: {
					auto *d = new QFileDialog(
					    nullptr, QString(),
					    QStringLiteral(QTTY_SOURCE_DIR) + QStringLiteral("/doc"));
					d->setOption(QFileDialog::DontUseNativeDialog);
					return d;
				}
				case 22:
					return new QVideoWidget;
				case 23: {
					auto *pb = new QProgressBar;
					pb->setRange(0, 0);           // indeterminate
					return pb;
				}
				default:
					return nullptr;
				}
			};
			int wrong = 0;
			QString first_bad;
			for (const Row &row : rows) {
				QWidget *w = make(row.kind);
				w->setAttribute(Qt::WA_DontShowOnScreen);
				// A BOX NEEDS ROOM FOR ONE. draw_box() refuses below two
				// cells each way and the frame inset refuses below three
				// rows, so a framed fixture given one row draws no box
				// and the row would fail for want of space rather than
				// for want of the mark.
				const int high = qobject_cast<QFileDialog *>(w) ? 22
				              : qobject_cast<QMenu *>(w)
				              || qobject_cast<QTreeWidget *>(w)
				              || qobject_cast<QListWidget *>(w)
				              || qobject_cast<QScrollBar *>(w)
				              || qobject_cast<QDockWidget *>(w)
				              || qobject_cast<QMainWindow *>(w)
				              || qobject_cast<QVideoWidget *>(w) ? 6 : 1;
				w->setFixedSize(cw * row.cols, ch * high);
				show(*w, row.cols, high);
				CellBuffer b(row.cols + 2, high + 1);
				render_once(*w, b);
				if (!b.to_text().contains(QString::fromUtf8(row.mark))) {
					++wrong;
					if (first_bad.isEmpty())
						first_bad = QStringLiteral("%1 wanted '%2', got [%3]")
						            .arg(QString::fromLatin1(row.what),
						                 QString::fromUtf8(row.mark),
						                 b.to_text().trimmed()
						                     .split(QLatin1Char('\n')).value(0));
				}
				delete w;
			}
			// AND THE COUNT, READ OFF THE PAGE. The list above is an
			// enumeration and the sentence on the page says "every row",
			// so the quantifier is the thing to verify rather than the
			// assertion under it -- count the population independently
			// of the list the test walks. A row added to the table with
			// no check, or a check with no row, fails here.
			int published = -1;
			QString table;                 // the rows, for the sweep below
			QFile page(QStringLiteral(QTTY_SOURCE_DIR)
			           + QStringLiteral("/doc/keyboard-first.md"));
			if (page.open(QIODevice::ReadOnly | QIODevice::Text)) {
				const QStringList lines =
				    QString::fromUtf8(page.readAll()).split(QLatin1Char('\n'));
				bool in_section = false, in_table = false;
				published = 0;
				for (const QString &line : lines) {
					if (line.startsWith(QStringLiteral("## What the marks mean"))) {
						in_section = true;
						continue;
					}
					if (!in_section) continue;
					if (line.startsWith(QStringLiteral("| the cells"))) {
						in_table = true;                  // the header itself
						continue;
					}
					if (!in_table) continue;
					if (line.startsWith(QStringLiteral("|---"))) continue;
					if (!line.startsWith(QStringLiteral("| "))) break;
					++published;
					table += line;
				}
			}
			printf("info: the page publishes %d mark(s), the check renders "
			       "%d; %d did not render\n", published,
			       int(sizeof(rows) / sizeof(rows[0])),
			       wrong);
			CHECK(published == int(sizeof(rows) / sizeof(rows[0])),
			      "the table on the page and the list in this check name "
			      "the same number of marks, so neither can grow alone");

			// AND THE QUANTIFIER FROM THE OTHER SIDE, which is what was
			// missing and is why five marks went unpublished for as long
			// as the page has existed. The two checks above ask whether
			// every row the PAGE names is drawn; neither can notice a
			// glyph the style draws that the page never named, because a
			// row that does not exist cannot fail.
			//
			// So read the style's own source and take every non-ASCII
			// character it writes through QStringLiteral -- which is the
			// set a user can meet -- and require the page to carry each
			// one. Literals rather than the whole file, so that the
			// glyphs quoted in comments (this table is echoed in several)
			// do not count as things the style draws.
			QSet<QChar> drawn;
			QFile style(QStringLiteral(QTTY_SOURCE_DIR)
			            + QStringLiteral("/src/grid/grid_style.cpp"));
			if (style.open(QIODevice::ReadOnly | QIODevice::Text)) {
				const QString src = QString::fromUtf8(style.readAll());
				const QString open = QStringLiteral("QStringLiteral(\"");
				int at = 0;
				while ((at = src.indexOf(open, at)) >= 0) {
					const int from = at + open.size();
					const int end = src.indexOf(QLatin1Char('"'), from);
					if (end < 0) break;
					const QString lit = src.mid(from, end - from);
					for (int i = 0; i < lit.size(); ++i) {
						// A GLYPH WRITTEN AS AN ESCAPE COUNTS TOO, and
						// this check could not see one until a sabotage
						// said so: it inserted QStringLiteral("\\u2593"),
						// whose characters in the SOURCE are all ASCII,
						// and the sweep reported nothing unpublished
						// while the style drew a mark the page does not
						// name. The check was reading the file rather
						// than the string the compiler makes of it.
						if (lit.at(i) == QLatin1Char('\\')
						    && i + 5 < lit.size()
						    && lit.at(i + 1) == QLatin1Char('u')) {
							bool ok = false;
							const uint code =
							    lit.mid(i + 2, 4).toUInt(&ok, 16);
							if (ok && code > 0x7f)
								drawn.insert(QChar(code));
							if (ok) { i += 5; continue; }
						}
						if (lit.at(i).unicode() > 0x7f)
							drawn.insert(lit.at(i));
					}
					at = end + 1;
				}
			}
			QString unpublished;
			for (const QChar &ch : drawn)
				if (!table.contains(ch)) unpublished += ch;
			printf("info: the style draws %d non-ASCII glyph(s); %d are not "
			       "on the page\n", int(drawn.size()),
			       int(unpublished.size()));
			CHECK(!drawn.isEmpty() && unpublished.isEmpty(),
			      unpublished.isEmpty()
			        ? "and every glyph the style can draw is published in "
			          "that table, which is the quantifier asked from the "
			          "side a missing row cannot answer from"
			        : QStringLiteral("and every glyph the style can draw is "
			                         "published -- these are not: %1")
			              .arg(unpublished).toUtf8().constData());
			CHECK(wrong == 0,
			      wrong == 0
			        ? "every mark the page publishes is the mark the style "
			          "draws, all of them rather than a sample"
			        : QStringLiteral("every mark the page publishes is the "
			                         "mark the style draws -- %1")
			              .arg(first_bad).toUtf8().constData());
			// THE COLLISION the page warns about, asserted rather than
			// asserted-about: a chosen radio really is "(o)" and not
			// "(x)", so a mark of somebody's own spelled with brackets
			// or parentheses really would be read as a control.
			QRadioButton chosen(QStringLiteral("One"));
			chosen.setChecked(true);
			chosen.setFixedSize(cw * 16, ch);
			show(chosen, 16, 2);
			CellBuffer rb(18, 3);
			render_once(chosen, rb);
			CHECK(rb.to_text().contains(QStringLiteral("(o)"))
			      && !rb.to_text().contains(QStringLiteral("(x)")),
			      "and a chosen radio is spelled so that a mark of your "
			      "own in parentheses would be read as one");
		}

		// A READ-ONLY LINE EDIT, which section 0b recorded as unmarked
		// and which is marked. The row there was measured at 8.33 --
		// "it renders identically to an editable one, so a user cannot
		// tell they cannot type" -- and the caret-or-mark work answered
		// it afterwards without anybody connecting the two.
		//
		// Measured through a compositor, which is what has the caret:
		//
		//   read-only focused   [readonly] reversed WHOLE, no caret
		//   editable focused    only the selected text reversed, caret
		//
		// The brackets are the difference. A caretless editor gets the
		// mark precisely because it gets no caret, so the two states a
		// user must tell apart are told apart by the rule this library
		// already has -- which is why this is a check rather than a
		// vocabulary decision.
		{
			// THE OTHER WINDOWS GO DOWN FIRST. A compositor composes the
			// SCREEN, so a top level another fixture left up puts its own
			// cells -- and a window tab strip -- into this frame. Measured
			// here: a reversed bracket was found in both states and
			// belonged to neither field. The chat-example block below does
			// the same thing for the same reason.
			QVector<QWidget *> hidden;
			for (QWidget *t : QApplication::topLevelWidgets())
				if (t->isVisible()) { t->hide(); hidden.append(t); }
			QWidget host;
			host.setAttribute(Qt::WA_DontShowOnScreen);
			host.resize(GridMetrics::cells(30, 6));
			auto *v = new QVBoxLayout(&host);
			auto *editable = new QLineEdit(QStringLiteral("editable"));
			auto *ro = new QLineEdit(QStringLiteral("readonly"));
			ro->setReadOnly(true);
			v->addWidget(editable);
			v->addWidget(ro);
			host.show();
			InputRouter r(&host);
			QCoreApplication::processEvents();
			const auto look = [&]() {
				CellBuffer b(30, 6);
				Compositor c(&host, &r);
				c.compose(b);
				struct Seen { bool bracket_marked = false; bool caret = false; };
				Seen out;
				out.caret = c.cursor_cell().has_value();
				for (int y = 0; y < 6; ++y)
					for (int x = 0; x < 30; ++x)
						if ((b.at(x, y).attrs & Attr::Reverse)
						    && b.at(x, y).ch == QStringLiteral("["))
							out.bracket_marked = true;
				return out;
			};
			Qtty::test::press(r, Qt::Key_Tab);
			QCoreApplication::processEvents();
			const bool ro_first = host.focusWidget() == ro;
			const auto first = look();
			Qtty::test::press(r, Qt::Key_Tab);
			QCoreApplication::processEvents();
			const auto second = look();
			const auto on_ro = ro_first ? first : second;
			const auto on_edit = ro_first ? second : first;
			CHECK(on_ro.bracket_marked && !on_ro.caret,
			      "a focused read-only line edit marks its brackets and "
			      "shows no caret, which is the caret-or-mark rule "
			      "answering what section 0b left open");
			CHECK(!on_edit.bracket_marked && on_edit.caret,
			      "while a focused editable one shows a caret and leaves "
			      "its brackets alone, so the two are told apart");
			for (QWidget *t : hidden) t->show();
			QCoreApplication::processEvents();
			GridGuard::reset();
		}

		// A LINE EDIT'S CLEAR BUTTON, which drew a cell of noise. It is
		// a private QToolButton subclass whose paintEvent draws the icon
		// itself, so it never reaches QStyle and grid_style.cpp's list of
		// Qt's own furniture could not cover it; what a search field
		// showed was the pixmap substitution's shaded block. The same
		// library already draws a close mark on a closable tab and on a
		// dock widget's title bar, and clearing a field is that act.
		{
			// ONE cell high, which is a line edit's natural height here
			// and the shape a form gives it. At two Qt lays the clear
			// button out at 30x0 -- measured -- so it paints nothing and
			// there is no mark to find: a fixture that says the feature
			// is missing when what is missing is the button. Read as the
			// whole frame rather than the first non-blank row, since a
			// framed edit puts its border there.
			const auto field_row = [&](QLineEdit &e) {
				show(e, 20, 1);
				CellBuffer buf(20, 2);
				render_once(e, buf);
				return buf.to_text();
			};
			QLineEdit e(QStringLiteral("query"));
			e.setClearButtonEnabled(true);
			const QString with_text = field_row(e);
			CHECK(with_text.contains(QChar(0x2715)),
			      "a line edit's clear button draws the same close mark a "
			      "closable tab does");

			// ONLY WHILE THERE IS SOMETHING TO CLEAR. Qt fades the button
			// out on an empty field and hides it when the ANIMATION
			// finishes, so between those two moments it is a visible
			// widget at zero opacity -- and a terminal has no opacity.
			// Measured before this was handled: clear the text, process
			// events once, and the mark was still there.
			e.clear();
			QCoreApplication::processEvents();
			CHECK(!field_row(e).contains(QChar(0x2715)),
			      "and none on an empty field, where a terminal has no "
			      "opacity to fade it with");

			// THE CONTROL: an application's own side widget is NOT the
			// clear button and keeps the substitution. Without it the
			// check above passes for a rule that marks every icon button
			// inside a line edit.
			QLineEdit own(QStringLiteral("query"));
			QAction act(QStringLiteral("Search"), &own);
			act.setIcon(own.style()->standardIcon(QStyle::SP_FileDialogContentsView));
			own.addAction(&act, QLineEdit::TrailingPosition);
			CHECK(!field_row(own).contains(QChar(0x2715)),
			      "while an application's own side widget is left alone, "
			      "the mark naming Qt's clear action rather than any icon "
			      "button in a field");
		}

		// A PUSH BUTTON WITH A MENU, which drew exactly like one without.
		// The tool button arm settles this in as many words -- a menu is
		// an affordance or it is nothing -- and the same argument had not
		// reached the control most applications actually use, so the only
		// way to discover the menu was to press the button.
		//
		// The behaviour was measured before the arrow was drawn, because
		// an affordance for something a key cannot reach is a lie:
		//
		//   Space   activates the button, and opens the menu, in both
		//           a window and a dialog
		//   Enter   activates only in a dialog, plain and menu button
		//           alike, which is Qt's autoDefault and not a gap
		{
			const auto button_cells = [&](bool with_menu) {
				QPushButton b(QStringLiteral("Open"));
				QMenu m(&b);
				m.addAction(QStringLiteral("Recent"));
				if (with_menu) b.setMenu(&m);
				b.setFixedSize(cw * 12, ch);
				show(b, 12, 2);
				CellBuffer buf(12, 2);
				render_once(b, buf);
				return buf.to_text().trimmed();
			};
			const QString plain = button_cells(false);
			const QString menu = button_cells(true);
			CHECK(menu.contains(QChar(0x25BE)) && menu.endsWith(QLatin1Char('>')),
			      "a push button with a menu says so, inside its closing "
			      "bracket");
			// THE CONTROL: one without a menu must NOT carry the arrow,
			// or the check above passes for a style that draws it on
			// every button.
			CHECK(plain == QStringLiteral("<Open>"),
			      "while one without a menu is unchanged, so the arrow "
			      "marks the menu rather than the button");
			// AND THE ARROW COMES OUT OF THE LABEL'S ROOM. A button is as
			// wide as the layout gave it, so an arrow added beside the
			// bracket would push the bracket off the end -- which is the
			// elide fault this arm already carries a comment about.
			QPushButton tight(QStringLiteral("Openable"));
			QMenu tm(&tight);
			tm.addAction(QStringLiteral("Recent"));
			tight.setMenu(&tm);
			tight.setFixedSize(cw * 7, ch);
			show(tight, 7, 2);
			CellBuffer tb(7, 2);
			render_once(tight, tb);
			const QString cut = tb.to_text().trimmed();
			CHECK(cut.startsWith(QLatin1Char('<'))
			      && cut.endsWith(QLatin1Char('>'))
			      && cut.size() == 7 && cut.contains(QChar(0x25BE)),
			      "and a button too narrow for its label keeps both "
			      "brackets and the arrow, losing only label");
		}

		// An application that installs a style of its OWN after setup().
		// QApplication::setStyle() REPLACES, so GridStyle went away and with
		// it every Channel A drawing in the program -- silently, everywhere
		// at once. A surveyed sibling does this today to supply its toolbar
		// icons, which is an ordinary thing for a Qt program to want.
		//
		// The CONTROL is the button BEFORE the replacement: it must draw as
		// cells to begin with, or the assertion after would pass against a
		// button that never drew properly at all.
		//
		// Note this check cannot put the old style back and does not try.
		// setStyle() ADOPTS its argument and DELETES the previous style, so
		// saving the pointer and restoring it follows a dangling one -- which
		// segfaulted the whole suite when this was first written that way.
		// It is safe to leave because the fix re-wraps: what the suite is
		// left with is a GridStyle again.
		{
			const auto render_button = [&] {
				QPushButton b(QStringLiteral("Push"));
				b.setFixedSize(cw * 8, ch);
				show(b, 10, 2);
				CellBuffer buf(10, 2);
				render_once(b, buf);
				return buf.to_text().trimmed();
			};
			const QString before = render_button();
			QApplication::setStyle(QStringLiteral("Fusion"));
			QCoreApplication::processEvents();
			const QString after = render_button();
			printf("info: a button draws [%s]; after the application sets its"
			       " own style, [%s]\n", qPrintable(before), qPrintable(after));
			CHECK(before == QStringLiteral("<Push>"),
			      "a button draws as cells");
			CHECK(after == before,
			      "and still does after the application installs its own"
			      " style");
		}

		// AN APPLICATION STYLE SHEET, which is the other way Qt replaces
		// the app style and which CRASHED. setStyleSheet() wraps the
		// current style in a QStyleSheetStyle and installs that; the
		// filter above saw a StyleChange to something that is not a
		// GridStyle and re-wrapped from inside Qt's own setStyle(), which
		// deleted the sheet style while the outer call was still using it.
		// Segfault in QMetaObject::cast(), reproduced in forty lines of
		// plain Qt with no qtty in them.
		//
		// The sheet is CLEARED at the end, and that matters beyond
		// tidiness: everything this suite renders afterwards would
		// otherwise be drawn through it.
		{
			const auto render_three = [&] {
				QWidget host;
				auto *v = new QVBoxLayout(&host);
				v->addWidget(new QPushButton(QStringLiteral("Save")));
				v->addWidget(new QCheckBox(QStringLiteral("Wrap")));
				show(host, 24, 6);
				CellBuffer buf(24, 6);
				render_once(host, buf);
				return buf.to_text();
			};
			const QString before = render_three();
			qApp->setStyleSheet(QStringLiteral("QPushButton { padding: 2px }"));
			QCoreApplication::processEvents();
			const QString during = render_three();
			qApp->setStyleSheet(QString());
			QCoreApplication::processEvents();
			const QString after = render_three();
			// Reaching this line at all is most of the check: the crash
			// was inside setStyleSheet() and took the process with it.
			CHECK(during.contains(QStringLiteral("Save")),
			      "an application style sheet does not take the process "
			      "down with it");
			// The sheet matches QPushButton and nothing else, so the
			// check box is the control that says GridStyle is still
			// underneath rather than gone.
			CHECK(during.contains(QStringLiteral("[ ] Wrap")),
			      "and a control the sheet does not match still draws as "
			      "cells, so GridStyle is still the sheet's base");
			// THE CONTROL, and it is what says the sheet did anything at
			// all: without it both checks above pass for a sheet that was
			// silently dropped.
			CHECK(before.contains(QStringLiteral("<Save>"))
			      && !during.contains(QStringLiteral("<Save>")),
			      "while the button the sheet DOES match loses its "
			      "brackets, which is practice 12 measured");
			CHECK(after == before,
			      "and clearing the sheet puts every one of them back");
		}

		// RIGHT TO LEFT, which nothing in this library mentioned. Qt's
		// layouts mirror on their own and GridStyle followed them for
		// anything laid out -- a form's rows, a check box's indicator, a
		// tab bar's order. What it did NOT follow is the four controls it
		// positions itself, and for those a mirrored layout read wrong
		// rather than merely looking unfamiliar: a progress bar filled
		// from the wrong end, so a meter showed its own complement.
		//
		// The intent is Qt's, measured rather than assumed, with plain Qt
		// and Fusion and nothing of this library in it:
		//
		//   QProgressBar at 25%  every lit pixel left, then every one right
		//   QScrollBar 10/100    thumb 35..60, then 199..224, of 260
		//   QSpinBox             up-button 108..121, then -2..11, of 120
		//   QLabel               ink left BOTH times -- Qt does not mirror it
		//
		// The label is in that list because it was the first suspicion and
		// the measurement refused it. It is drawn the same in both
		// directions here, and that is correct.
		{
			const auto in_both = [&](std::function<QWidget *()> make,
			                         int cols, int rows) {
				QApplication::setLayoutDirection(Qt::LeftToRight);
				QWidget *a = make();
				a->setFixedSize(cw * cols, ch * rows);
				show(*a, cols, rows + 1);
				CellBuffer ab(cols, rows + 1);
				render_once(*a, ab);
				const QString ltr = ab.to_text();
				delete a;
				QApplication::setLayoutDirection(Qt::RightToLeft);
				QWidget *b = make();
				b->setFixedSize(cw * cols, ch * rows);
				show(*b, cols, rows + 1);
				CellBuffer bb(cols, rows + 1);
				render_once(*b, bb);
				const QString rtl = bb.to_text();
				delete b;
				QApplication::setLayoutDirection(Qt::LeftToRight);
				return QPair<QString, QString>(ltr.trimmed(), rtl.trimmed());
			};
			const auto bar = in_both([] {
				auto *p = new QProgressBar;
				p->setRange(0, 100);
				p->setValue(40);
				return static_cast<QWidget *>(p);
			}, 20, 1);
			// The lit run is at the start in one direction and at the end
			// in the other. Asserted on WHERE the fill is rather than on
			// the whole row, because the percentage sits in the middle and
			// is the same either way.
			const QChar full(0x2588);
			CHECK(bar.first.startsWith(full) && !bar.first.endsWith(full),
			      "a progress bar fills from the left in a left-to-right "
			      "layout");
			CHECK(bar.second.endsWith(full) && !bar.second.startsWith(full),
			      "and from the right in a right-to-left one, which is "
			      "Qt's own behaviour and was the complement of it");

			// THE CONTROL, and it is the one the measurement above earned:
			// a label is NOT mirrored, so a change that mirrored
			// everything would be caught here rather than praised.
			const auto lbl = in_both([] {
				return static_cast<QWidget *>(new QLabel(QStringLiteral("Hi")));
			}, 20, 1);
			CHECK(lbl.first == lbl.second && lbl.first.startsWith(QStringLiteral("Hi")),
			      "while a label is drawn the same in both, because Qt "
			      "does not mirror one either");
		}

		// BIDIRECTIONAL TEXT reaches the cells in VISUAL order, as the
		// Unicode bidirectional algorithm (UAX #9) lays it out, and Arabic
		// in its JOINED forms, since the terminal is asked not to reorder
		// and most terminals do not shape. The expected cells are read off
		// the Unicode charts, Arabic Presentation Forms-B, and not off
		// qtty's own table.
		{
			// "marhaba" and "salaam": meem initial, reh final, hah initial,
			// beh medial, alef final; and seen initial, the lam-alef ligature
			// final, meem isolated -- three cells for four letters.
			const QString marhaba = QStringLiteral("\u0645\u0631\u062D\u0628\u0627");
			const QString marhaba_cells =
			    QStringLiteral("\uFE8E\uFE92\uFEA3\uFEAE\uFEE3");
			const QString salaam = QStringLiteral("\u0633\u0644\u0627\u0645");
			const QString salaam_cells = QStringLiteral("\uFEE1\uFEFC\uFEB3");
			const auto row_of = [&](QWidget &w, int cols, int rows, int row) {
				show(w, cols, rows);
				CellBuffer b(cols, rows);
				render_once(w, b);
				return b.to_text().split(QLatin1Char('\n')).value(row);
			};
			const auto first_row = [&](const QString &text, Qt::Alignment align) {
				QLabel lab(text);
				if (align) lab.setAlignment(align);
				return row_of(lab, 20, 1, 0);
			};
			const QString right = first_row(marhaba, Qt::Alignment());
			CHECK(right.trimmed() == marhaba_cells && right.endsWith(marhaba_cells),
			      "an Arabic word reaches the cells whole, joined and in visual "
			      "order, ending at the label's right edge");
			CHECK(first_row(marhaba, Qt::AlignLeft | Qt::AlignAbsolute)
			          .startsWith(marhaba_cells),
			      "and whole when it is aligned to the left instead");
			CHECK(first_row(salaam, Qt::Alignment()).endsWith(salaam_cells)
			      && text_cells(salaam) == 3,
			      "a lam and its alef become the one-cell ligature, and the "
			      "text is counted as the cells it takes");
			// A mark between two letters does not part them.
			CHECK(first_row(QStringLiteral("\u0628\u064E\u0628"),
			                Qt::Alignment()).trimmed()
			          == QStringLiteral("\uFE90\uFE91\u064E"),
			      "a vowel mark between two letters leaves them joined, and "
			      "stays on its own");
			// L4 measured where no fallback font is involved: an override
			// makes Latin right-to-left, so every glyph is the grid font's.
			const QString overridden = first_row(
			    QString(QChar(0x202E)) + QStringLiteral("(abc)") + QChar(0x202C),
			    Qt::Alignment());
			CHECK(overridden.trimmed() == QStringLiteral("(cba)"),
			      "a bracket in right-to-left text is mirrored, so it still "
			      "opens towards what it encloses");

			// A LINE OF SEVERAL RUNS IS LAID OUT TOGETHER. The second line
			// is four letters of a script the grid font lacks, 31 pixels
			// for four cells, which is what one run at a time could not
			// place: the space drawn after the word took its first cell.
			CHECK(first_row(marhaba + QStringLiteral(" abc ") + salaam,
			                Qt::Alignment()).trimmed()
			          == salaam_cells + QStringLiteral(" abc ") + marhaba_cells,
			      "a line mixing Arabic and Latin is whole, and reads from the "
			      "right as its first word asks");
			const QString narrow =
			    QStringLiteral("\u05E9\u05DC\u05D5\u05DD");
			CHECK(first_row(narrow + QStringLiteral(" abc"), Qt::Alignment())
			          .endsWith(QStringLiteral("abc \u05DD\u05D5\u05DC\u05E9")),
			      "and so is one whose letters are narrower in pixels than in "
			      "cells, which lost a letter while runs were placed singly");

			// Longer than its cells and aligned left: fourteen cells in
			// thirteen, though 113 pixels of 130. What goes is the end of
			// the text, which is on the left.
			const QString long_one = narrow + QLatin1Char(' ') + narrow
			    + QLatin1Char(' ') + narrow;
			QLabel tight(long_one);
			tight.setAlignment(Qt::AlignLeft | Qt::AlignAbsolute);
			CHECK(row_of(tight, 13, 1, 0)
			          .endsWith(QStringLiteral(" \u05DD\u05D5\u05DC\u05E9")),
			      "a right-to-left line too long for its cells loses its end "
			      "and keeps its beginning, whichever side it is aligned to");

			// AND WHAT A STYLE WRITES ITSELF, which Qt never splits into
			// runs: a button's label went out in logical order, back to
			// front, while a label beside it was right. The brackets and the
			// arrow are the control's, and stay where they were.
			const QString mixed = QStringLiteral("abc ") + marhaba;
			const QString mixed_cells = QStringLiteral("abc ") + marhaba_cells;
			{
				QPushButton button(marhaba);
				CHECK(row_of(button, 7, 1, 0)
				          == QLatin1Char('<') + marhaba_cells + QLatin1Char('>'),
				      "a push button's Arabic label is joined and in visual order");
				QMenu menu;
				QPushButton drops(marhaba);
				drops.setMenu(&menu);
				CHECK(row_of(drops, 8, 1, 0)
				          == QLatin1Char('<') + marhaba_cells
				             + QStringLiteral("\u25BE>"),
				      "and its menu arrow stays after the label, not inside it");
				QListWidget list;
				list.addItem(mixed);
				CHECK(row_of(list, 20, 3, 1).contains(mixed_cells),
				      "a list item mixing scripts is in visual order");
				QTabBar tabs;
				tabs.addTab(marhaba);
				CHECK(row_of(tabs, 20, 1, 0).startsWith(
				          QLatin1Char('[') + marhaba_cells),
				      "and so is a tab's title");
				QMenuBar bar;
				bar.addMenu(marhaba);
				CHECK(row_of(bar, 20, 1, 0).contains(marhaba_cells),
				      "and a menu bar's");
				QTreeWidget tree;
				tree.setHeaderLabel(mixed);
				CHECK(row_of(tree, 20, 4, 1).contains(mixed_cells),
				      "and a heading's");
			}

			// THE MNEMONIC IS MARKED ON ITS LETTER'S CELL, which its index
			// in the text is not: two cells before it here for each wide
			// character, and the other end of the word for Arabic.
			const auto marked = [&](const QString &title) {
				QMenuBar bar;
				bar.addMenu(title);
				show(bar, 20, 1);
				CellBuffer b(20, 1);
				render_once(bar, b);
				QString out;
				for (int x = 0; x < 20; ++x)
					if (b.at(x, 0).attrs & Attr::Underline) out += b.at(x, 0).ch;
				return out;
			};
			CHECK(marked(QStringLiteral("\u6587\u4EF6(&F)"))
			          == QStringLiteral("F"),
			      "a mnemonic after wide characters is underlined on its own "
			      "letter");
			CHECK(marked(QLatin1Char('&') + marhaba) == QStringLiteral("\uFEE3"),
			      "and an Arabic label's first letter at the right, where it is");

			// TYPING INTO IT. Qt hangs a tick on the caret beside right-to-
			// left text, two short lines that became a rule over whatever
			// stood in the caret's cell, and hands a selection over as a
			// path, which took a cell too many at each end.
			{
				QWidget win;
				auto *v = new QVBoxLayout(&win);
				v->setContentsMargins(0, 0, 0, 0);
				auto *edit = new QLineEdit(QStringLiteral("abc ") + marhaba
				                           + QStringLiteral(" xy"));
				v->addWidget(edit);
				v->addStretch();
				show(win, 20, 3);
				edit->setFocus();
				InputRouter router(&win);
				set_focus_widget(edit);
				const QString whole = QStringLiteral("[abc ") + marhaba_cells
				    + QStringLiteral(" xy      ]");
				QString spoiled, carets;
				int field_row = 0;
				for (int at = 0; at <= 12; ++at) {
					edit->setCursorPosition(at);
					Compositor c(&win, &router);
					CellBuffer b(20, 3);
					c.compose(b);
					const auto cell = c.cursor_cell();
					// The field's own row: windows this suite left standing
					// put a strip above it.
					field_row = cell ? cell->y() : 0;
					if (b.to_text().split(QLatin1Char('\n')).value(field_row) != whole)
						spoiled += QString::number(at) + QLatin1Char(' ');
					// Where the scripts meet there are two places that are
					// both right, and Qt 5 and Qt 6 choose differently.
					if (cell && at != 4 && at != 9)
						carets += QString::number(cell->x()) + QLatin1Char(' ');
				}
				CHECK(spoiled.isEmpty(),
				      "a caret beside Arabic leaves the text as it is, at "
				      "every position in the field");
				CHECK(carets == QStringLiteral("1 2 3 4 9 8 7 6 11 12 13 "),
				      "and walks right to left through the word and left to "
				      "right around it");
				// AND WITHOUT ANY ARABIC, WHEREVER THE TEXT IS ALIGNED. Qt
				// insets it from the edge it is aligned to, so a right-
				// aligned number's caret stood a cell before where typing
				// went, and a click landed after the digit it was on.
				QString adrift;
				for (const Qt::Alignment align : { Qt::AlignLeft,
				                                   Qt::AlignRight,
				                                   Qt::AlignHCenter }) {
					edit->setText(QStringLiteral("12345"));
					edit->setAlignment(align);
					for (int at = 0; at <= 5; ++at) {
						edit->setCursorPosition(at);
						Compositor c(&win, &router);
						CellBuffer b(20, 3);
						c.compose(b);
						const auto cell = c.cursor_cell();
						const int from = cell ? int(
						    b.to_text().split(QLatin1Char('\n'))
						        .value(cell->y()).indexOf(QLatin1Char('1'))) : -1;
						if (!cell || cell->x() != from + at) {
							adrift += QStringLiteral("caret %1 ").arg(at);
							continue;
						}
						edit->setCursorPosition(5 - at);
						Qtty::test::click(router,
						                  QPoint(from + at, cell->y()));
						if (edit->cursorPosition() != at)
							adrift += QStringLiteral("click %1 ").arg(at);
					}
				}
				if (!adrift.isEmpty())
					printf("info: off its character: %s\n", qPrintable(adrift));
				CHECK(adrift.isEmpty(),
				      "a caret stands before its character and a click lands on "
				      "it, in text aligned left, right or centre");
				edit->setText(QStringLiteral("abc ") + marhaba
				              + QStringLiteral(" xy"));
				edit->setAlignment(Qt::AlignLeft);
				edit->setSelection(2, 4);       // "c", a space, two letters
				Compositor c(&win, &router);
				CellBuffer b(20, 3);
				c.compose(b);
				QString reversed;
				for (int x = 0; x < 20; ++x)
					if (b.at(x, field_row).attrs & Attr::Reverse)
						reversed += QString::number(x) + QLatin1Char(' ');
				CHECK(reversed == QStringLiteral("3 4 8 9 "),
				      "a selection across the two scripts reverses exactly the "
				      "selected characters' cells");
			}

			// THE CONTROLS THEMSELVES, mirrored: what a list of names kept
			// missing, so each is drawn both ways and compared whole. A
			// closable tab lost its title's first letter to the button, a
			// heading stood at the far side of its column, and a menu was
			// not mirrored at all.
			{
				const auto both = [&](const std::function<QWidget *()> &make,
				                      int cols, int rows, int row) {
					QStringList out;
					for (const Qt::LayoutDirection d : { Qt::LeftToRight,
					                                     Qt::RightToLeft }) {
						QApplication::setLayoutDirection(d);
						const std::unique_ptr<QWidget> w(make());
						out += row_of(*w, cols, rows, row);
					}
					QApplication::setLayoutDirection(Qt::LeftToRight);
					return out.join(QLatin1Char('\n'));
				};
				const auto menu = [] {
					auto *m = new QMenu;
					m->addAction(QStringLiteral("&Open"))
					    ->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_O));
					auto *wrap = m->addAction(QStringLiteral("Wrap"));
					wrap->setCheckable(true);
					wrap->setChecked(true);
					m->addMenu(QStringLiteral("Export"));
					return m;
				};
				// At its own width, which differs by two cells between Qt 5
				// and Qt 6.
				int wide = 0;
				{
					const std::unique_ptr<QMenu> m(menu());
					m->ensurePolished();
					wide = m->sizeHint().width() / cw;
				}
				const auto line = [wide](const char16_t *left,
				                         const char16_t *right) {
					const QString a = QString::fromUtf16(left),
					              b = QString::fromUtf16(right);
					return a + QString(qMax(0, wide - int(a.size() + b.size())),
					                   QLatin1Char(' ')) + b;
				};
				const auto pair = [](const QString &ltr, const QString &rtl) {
					return ltr + QLatin1Char('\n') + rtl;
				};
				CHECK(both(menu, wide, 5, 1)
				          == pair(line(u"\u2502   Open", u"Ctrl+O \u2502"),
				                  line(u"\u2502 Ctrl+O", u"Open   \u2502"))
				      && both(menu, wide, 5, 2)
				          == pair(line(u"\u2502 \u2713 Wrap", u"\u2502"),
				                  line(u"\u2502", u"Wrap \u2713 \u2502"))
				      && both(menu, wide, 5, 3)
				          == pair(line(u"\u2502   Export", u"\u25B8\u2502"),
				                  line(u"\u2502\u25C2", u"Export   \u2502")),
				      "a menu runs right to left whole: its marks and labels "
				      "at the right, its shortcuts and submenu arrows at the "
				      "left");
				const auto closable = [] {
					auto *t = new QTabBar;
					t->setTabsClosable(true);
					t->addTab(QStringLiteral("One"));
					return t;
				};
				CHECK(both(closable, 12, 1, 0) == QStringLiteral(
				          "[One      \u2715]\n[\u2715      One]"),
				      "a closable tab's button is at the other end from its "
				      "title, not over the title's first letter");
				const auto calendar = [] { return new QCalendarWidget; };
				const QStringList months =
				    both(calendar, 40, 9, 0).split(QLatin1Char('\n'));
				CHECK(months.size() == 2
				      && months.at(0).startsWith(QStringLiteral("[\u25C2]"))
				      && months.at(0).endsWith(QStringLiteral("[\u25B8]"))
				      && months.at(1).startsWith(QStringLiteral("[\u25C2]"))
				      && months.at(1).endsWith(QStringLiteral("[\u25B8]")),
				      "a calendar's month arrows point outwards whichever way "
				      "it runs, the next month being on the left in one");
				const auto tree = [] {
					auto *t = new QTreeWidget;
					t->setHeaderLabel(QStringLiteral("Name"));
					auto *folder = new QTreeWidgetItem(
					    t, { QStringLiteral("folder") });
					new QTreeWidgetItem(folder, { QStringLiteral("file") });
					return t;
				};
				CHECK(both(tree, 20, 5, 2) == QStringLiteral(
				          "\u2502 \u25B8 folder         \u2502\n"
				          "\u2502         folder \u25C2 \u2502"),
				      "a tree's expander stands beside its label and points at "
				      "what it would open");
				const auto table = [] {
					auto *t = new QTableWidget(1, 3);
					t->setHorizontalHeaderLabels({ QStringLiteral("Net"),
					    QStringLiteral("Via"), QStringLiteral("Cost") });
					t->setItem(0, 0, new QTableWidgetItem(QStringLiteral("a")));
					t->setItem(0, 1, new QTableWidgetItem(
					                     QStringLiteral("192.0.2.7")));
					t->setItem(0, 2, new QTableWidgetItem(QStringLiteral("200")));
					t->verticalHeader()->hide();
					t->horizontalHeader()->setSectionResizeMode(
					    QHeaderView::Stretch);
					t->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
					return t;
				};
				CHECK(both(table, 25, 4, 1) == QStringLiteral(
				          "\u2502 Net     Via    Cost   \u2502\n"
				          "\u2502   Cost    Via     Net \u2502"),
				      "a heading nobody aligned is at the side its column's "
				      "data starts from");
				// 230 pixels for three columns: sections of 77, 77 and 76,
				// none of them on the grid.
				CHECK(both(table, 25, 4, 2).section(QLatin1Char('\n'), 0, 0)
				          .contains(QRegularExpression(
				              QStringLiteral("192\\.0\u2026[ \u2502]200"))),
				      "and two columns stretched off the grid keep a cell "
				      "between their text");
			}

			// THE ORDER ITSELF, AGAINST QT'S. A style's text is ordered by
			// qtty's own UAX #9 and a QLabel's by Qt's, so the two are
			// independent and must agree on every line. A fixed seed, and
			// strings that mix scripts, digits, brackets and punctuation.
			const QStringList words = {
				marhaba, salaam, QStringLiteral("abc"), QStringLiteral("x"),
				QStringLiteral("12"), QStringLiteral("\u0663\u0664"),
				QStringLiteral("(ab)"), QStringLiteral("(\u0644\u0627)"),
				QStringLiteral("-"), QStringLiteral("."), QStringLiteral(","),
				QStringLiteral("5%"), QStringLiteral("[\u0628]"),
			};
			quint32 seed = 1;
			const auto next = [&seed](int n) {
				seed = seed * 1103515245u + 12345u;
				return int((seed >> 16) % quint32(n));
			};
			int compared = 0;
			QString differs;
			for (int i = 0; i < 300; ++i) {
				QString line;
				for (int k = 1 + next(5); k > 0; --k)
					line += words.at(next(int(words.size())))
					        + (next(4) ? QStringLiteral(" ") : QString());
				QString ours;
				for (const VisualCluster &v :
				     visual_clusters(line, Qt::LayoutDirectionAuto))
					ours += v.text;
				QLabel lab(line);
				lab.setTextFormat(Qt::PlainText);
				const QString theirs = row_of(lab, 60, 1, 0);
				++compared;
				if (theirs.trimmed() != ours.trimmed() && differs.isEmpty())
					differs = line;
			}
			if (!differs.isEmpty())
				printf("info: ordered differently: %s\n", qPrintable(differs));
			CHECK(compared == 300 && differs.isEmpty(),
			      "qtty orders 300 mixed lines as Qt's own layout does");
		}

		// A STYLE SHEET THAT SETS A FONT SIZE, which ended the program. Qt
		// puts the sheet's font back from inside the setFont() that puts the
		// grid's back, and each answered the other until the stack ran out.
		// The filter here stands in front of the library's and stops a run
		// of them, so that the fault reddens this check and not the suite.
		{
			struct Fuse : QObject {
				QObject *on = nullptr;
				int seen = 0;
				bool eventFilter(QObject *o, QEvent *e) override {
					return o == on && e->type() == QEvent::FontChange
					    && ++seen > 60;
				}
			};
			int most = 0;
			for (const char *sheet : { "font-size: 18px", "font: bold 14px Sans",
			                           "font-family: Sans" }) {
				Fuse fuse;
				QWidget win;
				auto *v = new QVBoxLayout(&win);
				auto *label = new QLabel(QStringLiteral("heading"));
				v->addWidget(label);
				fuse.on = label;
				qApp->installEventFilter(&fuse);
				label->setStyleSheet(QLatin1String(sheet));
				show(win, 20, 3);
				qApp->removeEventFilter(&fuse);
				most = qMax(most, fuse.seen);
			}
			printf("info: a sheet's font was changed back at most %d time(s)\n",
			       most);
			CHECK(most > 0 && most < 20,
			      "a style sheet that sets a font is settled with and not "
			      "argued with until the stack ends");
		}

		// And it is said, once for each font and for no sheet that leaves the
		// font alone, since a word can go missing at the end of a line.
		{
			const auto styled = [](const char *sheet, int labels) {
				QWidget win;
				auto *v = new QVBoxLayout(&win);
				for (int i = 0; i < labels; ++i) {
					auto *label = new QLabel(QStringLiteral("words"));
					label->setObjectName(QStringLiteral("small_print"));
					v->addWidget(label);
				}
				win.setStyleSheet(QLatin1String(sheet));
				show(win, 30, 6);
			};
			s_sheet_said.clear();
			QtMessageHandler prev = qInstallMessageHandler(keep_sheet_words);
			styled("QLabel { font-size: 11px }", 3);
			const QStringList small = s_sheet_said;
			s_sheet_said.clear();
			styled("QLabel { font-size: 11px }", 1);
			styled("QLabel { color: red; font-weight: bold }", 1);
			const QStringList quiet = s_sheet_said;
			qInstallMessageHandler(prev);
			printf("info: a sheet's 11px said %d thing(s): %s\n",
			       int(small.size()), qPrintable(small.join(QLatin1Char('|'))));
			CHECK_LOGGED(small.size() == 1 && quiet.isEmpty()
			      && small.first().contains(QStringLiteral("small_print"))
			      && small.first().contains(QStringLiteral("11px")),
			      "a style sheet's own font is warned of, once, by name and "
			      "size, and a sheet that leaves the font alone is not");
		}

		// EVERY CARET AND EVERY CLICK AGAINST THE TEXT AS DRAWN, in the three
		// text widgets. A framed editor's cursor stood on its border, a
		// column left of the insertion point and a row above it, plain text
		// included; a tab was counted as one cell; and a click on wide text
		// landed a character late. The columns wanted are counted here from
		// the characters, and the cell there has to hold the character.
		{
			const QStringList texts = {
				QStringLiteral("plain"), QStringLiteral("ab\u65E5\u672Ccd"),
				QStringLiteral("e\u0301a\u0301x"), QStringLiteral("a\tb"),
				QStringLiteral("\tx\ty"), QStringLiteral("\u65E5\tx"),
			};
			QStringList wrong;
			int asked = 0;
			for (int kind = 0; kind < 3; ++kind)
				for (const QString &text : texts) {
					if (!kind && text.contains(QLatin1Char('\t'))) continue;
					QWidget win;
					auto *v = new QVBoxLayout(&win);
					v->setContentsMargins(0, 0, 0, 0);
					auto *field = kind == 0 ? new QLineEdit(text) : nullptr;
					auto *plain = kind == 1 ? new QPlainTextEdit : nullptr;
					auto *rich = kind == 2 ? new QTextEdit : nullptr;
					const QString second = QStringLiteral("second ") + text;
					if (plain) plain->setPlainText(text + QLatin1Char('\n') + second);
					if (rich) rich->setPlainText(text + QLatin1Char('\n') + second);
					QWidget *editor = kind == 0 ? static_cast<QWidget *>(field)
					    : kind == 1 ? static_cast<QWidget *>(plain)
					                : static_cast<QWidget *>(rich);
					v->addWidget(editor);
					show(win, 40, 8);
					editor->setFocus();
					InputRouter router(&win);
					Qtty::set_current_window(&win);
					set_focus_widget(editor);
					Compositor c(&win, &router);
					const auto place = [&](int at) {
						if (field) field->setCursorPosition(at);
						QTextCursor t = plain ? plain->textCursor()
						              : rich ? rich->textCursor() : QTextCursor();
						if (!field) t.setPosition(at);
						if (plain) plain->setTextCursor(t);
						if (rich) rich->setTextCursor(t);
					};
					const auto placed = [&] {
						return field ? field->cursorPosition()
						     : plain ? plain->textCursor().position()
						             : rich->textCursor().position();
					};
					for (int line = 0; line < (kind ? 2 : 1); ++line) {
						const QString drawn = line ? second : text;
						int at = line ? int(text.size()) + 1 : 0, col = 1;
						QVector<QString> clusters = to_clusters(drawn);
						clusters.append(QString());         // after the last
						for (const QString &cl : clusters) {
							place(at);
							CellBuffer b(40, 8);
							c.compose(b);
							const auto cell = c.cursor_cell();
							++asked;
							// The cell under the cursor is the character's.
							const bool glyph = !cl.isEmpty()
							    && cl != QLatin1String("\t");
							if (!cell || cell->x() != col
							    || (glyph && b.at(col, cell->y()).ch != cl)) {
								wrong += QStringLiteral("%1/%2 caret %3")
								             .arg(kind).arg(line).arg(at);
								break;
							}
							if (!cl.isEmpty()) {
								place(line ? 0 : int(text.size()));
								Qtty::test::click(router, *cell);
								if (placed() != at)
									wrong += QStringLiteral("%1/%2 click %3")
									             .arg(kind).arg(line).arg(at);
							}
							at += int(cl.size());
							col = cl == QLatin1String("\t")
							    ? 1 + ((col - 1) / 8 + 1) * 8
							    : col + (cl.isEmpty() ? 0 : cluster_width(cl));
						}
					}
				}
			if (!wrong.isEmpty())
				printf("info: the caret and the text disagree: %s\n",
				       qPrintable(wrong.mid(0, 8).join(QStringLiteral(", "))));
			CHECK(asked > 100 && wrong.isEmpty(),
			      "in a field and in both editors the caret stands before its "
			      "character, and a click on a character puts it there");
		}

		// A MESSAGE BOX ON A NARROW TERMINAL, which Qt sizes from a screen
		// that is not there: fifty cells, or forty on Qt 5, with words lost
		// off each line and the last button out of sight. Its text wraps to
		// the terminal, and widens with it again.
		{
			QMainWindow win;
			for (const char *name : { "&File", "&Edit", "&View", "&Help" })
				win.menuBar()->addMenu(QLatin1String(name))
				    ->addAction(QStringLiteral("Item"));
			win.setCentralWidget(new QWidget);
			show(win, 34, 12);
			InputRouter router(&win);
			QMessageBox box(QMessageBox::Question, QStringLiteral("Save"),
			                QStringLiteral("Do you want to save the changes to "
			                               "this document before closing?"),
			                QMessageBox::Save | QMessageBox::Discard
			                    | QMessageBox::Cancel, &win);
			box.setAttribute(Qt::WA_DontShowOnScreen);
			box.open();
			QCoreApplication::processEvents();
			const int asked = box.width() / cw;
			const auto screen = [&](int cols) {
				return Qtty::test::snapshot_of_screen(win, router, cols, 12)
				    .section(QStringLiteral("--- attrs"), 0, 0).simplified();
			};
			const QString narrow = screen(34);
			const int fitted = box.width() / cw;
			CHECK(asked > 34 && fitted <= 34
			      && narrow.contains(QStringLiteral(
			             "Do you want to save the changes to this document "
			             "before closing?"))
			      && narrow.contains(QStringLiteral("<Save>"))
			      && narrow.contains(QStringLiteral("<Discard>"))
			      && narrow.contains(QStringLiteral("<Cancel>")),
			      "a message box wider than the terminal is wrapped to it, "
			      "every word and every button in sight");
			screen(80);
			CHECK(box.width() / cw == asked,
			      "and is as wide as Qt made it again when the terminal grows");
			box.close();

			// The menus that do not fit are behind one button, a cell wide.
			show(win, 24, 12);
			CHECK(screen(24).contains(QStringLiteral("View \u25B8")),
			      "a menu bar too narrow for its menus says there are more");
		}

		// AND THE HIT TEST AGREES WITH THE PICTURE IN BOTH DIRECTIONS,
		// which is the half that breaks silently: a mirrored drawing whose
		// subControlRect stayed put puts the arrow in a cell no click
		// reaches. Both derivations were changed together for exactly this
		// reason, and this is what says they still match. The first
		// version of the spin box mirror failed here, one cell out.
		{
			for (int pass = 0; pass < 2; ++pass) {
				const bool rtl = pass == 1;
				QApplication::setLayoutDirection(rtl ? Qt::RightToLeft
				                                     : Qt::LeftToRight);
				QScrollBar sb(Qt::Horizontal);
				sb.setRange(0, 100);
				sb.setValue(20);
				sb.setPageStep(10);
				sb.setFixedSize(cw * 20, ch);
				show(sb, 20, 2);
				CellBuffer b(20, 2);
				render_once(sb, b);
				const QString row = b.to_text().split(QLatin1Char('\n')).value(0);
				const int drawn = row.indexOf(QChar(0x2588));
				QStyleOptionSlider o;
				o.initFrom(&sb);
				o.minimum = 0; o.maximum = 100; o.sliderPosition = 20;
				o.sliderValue = 20; o.pageStep = 10;
				o.orientation = Qt::Horizontal; o.rect = sb.rect();
				o.subControls = QStyle::SC_All;
				const QRect th = sb.style()->subControlRect(
				    QStyle::CC_ScrollBar, &o, QStyle::SC_ScrollBarSlider, &sb);
				CHECK(drawn >= 0 && drawn * cw >= th.left()
				      && drawn * cw <= th.right(),
				      rtl ? "a right-to-left scroll bar's thumb is where a "
				            "click reaches it"
				          : "a left-to-right scroll bar's thumb is where a "
				            "click reaches it");

				// THE COMBO'S ARROW, the fifth control of this family
				// and the one 8.284 missed. Found by re-measuring
				// section 0b's right-to-left row, which still named it
				// among the things that do not mirror -- and was right
				// about that one while being stale about three others.
				QComboBox cb;
				cb.addItem(QStringLiteral("One"));
				cb.setFixedSize(cw * 18, ch);
				show(cb, 18, 2);
				CellBuffer cbb(19, 2);
				render_once(cb, cbb);
				const QString crow = cbb.to_text().split(QLatin1Char('\n')).value(0);
				const int arrow_drawn = crow.indexOf(QChar(0x25BE));
				QStyleOptionComboBox co;
				co.initFrom(&cb);
				co.rect = cb.rect();
				co.subControls = QStyle::SC_All;
				// AND THE FIELDS initFrom() DOES NOT CARRY. It copies the
				// rect, the palette, the state and the direction, and
				// nothing a QStyleOptionComboBox or SpinBox adds -- those
				// are set by the widget's own initStyleOption(), which is
				// what Qt calls before hit-testing. A hand-built option is
				// therefore only as faithful as the lines that fill it,
				// and `frame` DEFAULTS TO FALSE on both.
				//
				// It could not matter while the style ignored those fields.
				// It does now that they are honoured, and this check caught
				// the change: the drawing read the widget's real option and
				// said framed, the hit test read this one and said not, and
				// the arrow moved a cell between them. A field nothing reads
				// cannot make a fixture unfaithful; honouring it can.
				co.frame = cb.hasFrame();
				const QRect ar = cb.style()->subControlRect(
				    QStyle::CC_ComboBox, &co, QStyle::SC_ComboBoxArrow, &cb);
				CHECK(arrow_drawn >= 0 && arrow_drawn == ar.left() / cw,
				      rtl ? "and a right-to-left combo box's arrow is drawn"
				            " in the cell its hit test names"
				          : "and a left-to-right combo box's arrow is drawn"
				            " in the cell its hit test names");

				// The combo's own `frame`, the third flag of this family.
				// The arrow stays -- a combo with none would not read as a
				// combo -- so only the border cell moves, and the drawing
				// and the hit test move together or a click lands beside it.
				QComboBox flat;
				flat.addItems({QStringLiteral("alpha")});
				flat.setFrame(false);
				flat.setFixedSize(cw * 14, ch);
				show(flat, 14, 2);
				CellBuffer fb(14, 2);
				render_once(flat, fb);
				const QString frow = fb.to_text().split(QLatin1Char('\n')).value(0);
				QStyleOptionComboBox fo;
				fo.initFrom(&flat);
				fo.rect = flat.rect();
				fo.subControls = QStyle::SC_All;
				fo.frame = flat.hasFrame();
				const QRect far = flat.style()->subControlRect(
				    QStyle::CC_ComboBox, &fo, QStyle::SC_ComboBoxArrow, &flat);
				const int flat_arrow = frow.indexOf(QChar(0x25BE));
				// AND NO BRACKET EITHER, which "draws none" claims and this
				// did not test. It looked for the box-drawing corner and for
				// the arrow landing where the hit test says -- and while
				// `framed` and the arrow's offset were one expression, moving
				// the arrow was how a sabotage of the frame showed up. They
				// are two expressions since 8.472, so that sabotage stopped
				// reddening this and the harness said so: the check had been
				// defended by a coincidence of the code's shape rather than
				// by asserting its own sentence. A one-row combo brackets
				// rather than boxing, so the bracket is what "draws none"
				// is about.
				CHECK(!frow.contains(QChar(0x250C))
				      && !frow.contains(QLatin1Char('['))
				      && !frow.contains(QLatin1Char(']')) && flat_arrow >= 0
				      && flat_arrow == far.left() / cw,
				      rtl ? "and a right-to-left combo asked for no frame"
				            " draws none, its arrow moving with the hit test"
				          : "and a combo asked for no frame draws none, its"
				            " arrow moving with the hit test");

				// AND THE ARROW HAD NO FLOOR, so below four cells it
				// marched left out of its own rectangle. Its x was the
				// right edge less two cells with nothing stopping it,
				// while the edit field kept a qMax() floor of one cell --
				// two claims that cannot both hold in three cells.
				// Measured 2026-10-20, in cells from the left:
				//
				//     width   arrow rect   a click reached
				//     1 cell  -1..0        the frame; the field was outside
				//     2 cells 0..0         the opening bracket's cell
				//     3 cells 1..1         THE FIELD'S ONLY CELL
				//     4 cells 2..2         correct, and the first that was
				//
				// The three-cell case is the one that cost something: an
				// editable combo there had nowhere a click could place a
				// cursor, because the cell showing the value hit-tested as
				// the arrow and opened the popup instead.
				//
				// Asserted as the RELATIONSHIP at every width rather than
				// as a column, because a column number is this fixture's
				// arithmetic and the fault was two rectangles overlapping.
				int bad_width = 0, no_field = 0;
				for (int cells = 1; cells <= 6; ++cells) {
					QComboBox n;
					n.addItems({QStringLiteral("Hi")});
					n.setFixedSize(cw * cells, ch);
					if (rtl) n.setLayoutDirection(Qt::RightToLeft);
					show(n, cells, 1);
					QStyleOptionComboBox no;
					no.initFrom(&n);
					no.rect = n.rect();
					no.subControls = QStyle::SC_All;
					no.frame = n.hasFrame();
					const QRect na = n.style()->subControlRect(
					    QStyle::CC_ComboBox, &no, QStyle::SC_ComboBoxArrow, &n);
					const QRect nf = n.style()->subControlRect(
					    QStyle::CC_ComboBox, &no, QStyle::SC_ComboBoxEditField,
					    &n);
					if (na.isEmpty() || !n.rect().contains(na)
					    || na.intersects(nf))
						++bad_width;
					// And a field wherever there is room for one, which is
					// every width but the first: one cell holds the arrow
					// alone, and that is the deliberate half.
					if (cells >= 2 && nf.isEmpty()) ++no_field;
					GridGuard::reset();
				}
				printf("info: %d of 6 widths put a combo's arrow outside"
				       " itself or on its field, %d lost the field\n",
				       bad_width, no_field);
				CHECK(bad_width == 0,
				      rtl ? "a right-to-left combo box's arrow stays inside"
				            " the widget and clear of its field at every"
				            " width"
				          : "a combo box's arrow stays inside the widget and"
				            " clear of its field at every width");
				CHECK(no_field == 0,
				      rtl ? "and a right-to-left combo keeps an edit field"
				            " wherever two cells allow one"
				          : "and a combo keeps an edit field wherever two"
				            " cells allow one");

				// AND THE SPIN BOX AT EVERY WIDTH, which is the same
				// question one control along. 8.472 measured the same
				// unfloored arithmetic here, found that no click reached it
				// -- the internal QLineEdit covers the field and takes the
				// press -- and left it on the ground that "which arrow a
				// three-cell spin box should keep is a decision rather than
				// a transliteration".
				//
				// It was not a decision. That sentence says five cells hold
				// two borders, a value and two arrows, "so collapsing the
				// borders still leaves two arrows wanting one cell" -- and
				// five less two borders is THREE, which is a value and two
				// arrows exactly. The arithmetic was wrong, and measuring
				// it dissolved the question instead of answering it.
				//
				// What it was, measured 2026-10-21 in cells from the left:
				//
				//     width   up      down    drawn
				//     1 cell  -2..-1  -1..0   both arrows OUTSIDE the widget
				//     2 cells -1..0   0..0    up outside, down on the value
				//     3 cells 0..0    1..1    up over the OPENING BRACKET
				//     4 cells 1..1    2..2    up on the value's cell, and
				//                             painted over by it
				//
				// Asserted as the relationship rather than as columns, for
				// the combo's reason above: the fault is rectangles
				// overlapping, and a column number is this fixture doing
				// the style's arithmetic again.
				int spin_bad = 0, spin_no_field = 0;
				for (int cells = 1; cells <= 7; ++cells) {
					QSpinBox n;
					n.setFixedSize(cw * cells, ch);
					if (rtl) n.setLayoutDirection(Qt::RightToLeft);
					show(n, cells, 1);
					QStyleOptionSpinBox no;
					no.initFrom(&n);
					no.rect = n.rect();
					no.subControls = QStyle::SC_All;
					no.frame = n.hasFrame();           // see the combo above
					no.buttonSymbols = n.buttonSymbols();
					const auto part = [&](QStyle::SubControl sc) {
						return n.style()->subControlRect(QStyle::CC_SpinBox,
						                                 &no, sc, &n);
					};
					const QRect nu = part(QStyle::SC_SpinBoxUp);
					const QRect nd = part(QStyle::SC_SpinBoxDown);
					const QRect nf = part(QStyle::SC_SpinBoxEditField);
					// An arrow is either absent or wholly inside the widget
					// and clear of both the other arrow and the value. An
					// arrow drawn where a click cannot reach it, and a cell
					// a click reaches with no arrow in it, are the two
					// halves of this file's standing spin box fault.
					for (const QRect &a : { nu, nd })
						if (!a.isEmpty()
						    && (!n.rect().contains(a) || a.intersects(nf)))
							++spin_bad;
					if (!nu.isEmpty() && nu.intersects(nd)) ++spin_bad;
					// And the value survives at every width, which is the
					// half that must never yield: 8.473 paid for a spin box
					// whose number could be changed and not read.
					if (nf.isEmpty() || !n.rect().contains(nf))
						++spin_no_field;
					GridGuard::reset();
				}
				printf("info: %d of 7 spin box widths put an arrow outside"
				       " itself or on another part, %d lost the value\n",
				       spin_bad, spin_no_field);
				CHECK(spin_bad == 0,
				      rtl ? "a right-to-left spin box's arrows stay inside"
				            " the widget and clear of each other and the"
				            " value at every width"
				          : "a spin box's arrows stay inside the widget and"
				            " clear of each other and the value at every"
				            " width");
				CHECK(spin_no_field == 0,
				      rtl ? "and a right-to-left spin box keeps a readable"
				            " value at every width, the arrows being what"
				            " yield"
				          : "and a spin box keeps a readable value at every"
				            " width, the arrows being what yield");

				QSpinBox sp;
				sp.setFixedSize(cw * 12, ch);
				show(sp, 12, 2);
				CellBuffer sb2(12, 2);
				render_once(sp, sb2);
				const QString srow = sb2.to_text().split(QLatin1Char('\n')).value(0);
				const int up_drawn = srow.indexOf(QChar(0x25B4));
				QStyleOptionSpinBox so;
				so.initFrom(&sp);
				so.rect = sp.rect();
				so.subControls = QStyle::SC_All;
				so.frame = sp.hasFrame();            // see the combo above
				so.buttonSymbols = sp.buttonSymbols();
				const QRect up = sp.style()->subControlRect(
				    QStyle::CC_SpinBox, &so, QStyle::SC_SpinBoxUp, &sp);
				CHECK(up_drawn >= 0 && up_drawn == up.left() / cw,
				      rtl ? "and a right-to-left spin box's step-up arrow is"
				            " drawn in the cell its hit test names"
				          : "and a left-to-right spin box's step-up arrow is"
				            " drawn in the cell its hit test names");

				// AND THE TWO CONFIGURATIONS THE OPTION CAN ASK FOR, which
				// the style used to ignore: a spin box with no frame and one
				// with no buttons. Both are ordinary -- a table-cell editor
				// asks for the first, a compact form for either -- and both
				// got a frame and a pair of arrows anyway, with two cells
				// taken out of the edit field for arrows nobody asked for.
				//
				// The SAME relationship as above rather than a count of
				// cells: the frame's absence moves the arrow one cell, so
				// the drawing and the hit test have to move together or the
				// arrow is in a cell a click cannot reach.
				QSpinBox bare;
				bare.setFrame(false);
				bare.setFixedSize(cw * 12, ch);
				show(bare, 12, 2);
				CellBuffer bb(12, 2);
				render_once(bare, bb);
				const QString brow = bb.to_text().split(QLatin1Char('\n')).value(0);
				QStyleOptionSpinBox bo;
				bo.initFrom(&bare);
				bo.rect = bare.rect();
				bo.subControls = QStyle::SC_All;
				bo.frame = bare.hasFrame();
				bo.buttonSymbols = bare.buttonSymbols();
				const QRect bup = bare.style()->subControlRect(
				    QStyle::CC_SpinBox, &bo, QStyle::SC_SpinBoxUp, &bare);
				const int bare_up = brow.indexOf(QChar(0x25B4));
				// AND NO BRACKET EITHER, for the combo's reason two cases
				// up and found the same way: a one-row spin box brackets
				// rather than boxing, so the box-drawing corner this used
				// to look for can never appear at this size. The frame and
				// the arrow's offset were one expression, so a sabotage
				// forcing the frame moved the arrow and this noticed; they
				// are two since the width floor arrived, and the harness
				// reported the check passing against broken code. The
				// combo's twin was corrected in 8.471 and this one was not,
				// because nothing had broken it yet.
				CHECK(!brow.contains(QChar(0x250C))
				      && !brow.contains(QLatin1Char('['))
				      && !brow.contains(QLatin1Char(']')) && bare_up >= 0
				      && bare_up == bup.left() / cw,
				      rtl ? "and a right-to-left spin box asked for no frame"
				            " draws none, its arrow moving with the hit test"
				          : "and a spin box asked for no frame draws none,"
				            " its arrow moving with the hit test");

				QSpinBox quiet;
				quiet.setButtonSymbols(QAbstractSpinBox::NoButtons);
				quiet.setFixedSize(cw * 12, ch);
				show(quiet, 12, 2);
				CellBuffer qb(12, 2);
				render_once(quiet, qb);
				// ROW 0, not row 1. The widget is one cell tall --
				// setFixedSize(cw * 12, ch) -- so the arrows would be drawn
				// at c.top() + c.height() / 2, which is row 0. The first
				// version of this read row 1, where nothing is ever drawn,
				// so "no arrows here" was true however the style behaved:
				// the sabotage forcing the arrows on left it passing, which
				// is the one thing that target exists to find.
				const QString qrow = qb.to_text().split(QLatin1Char('\n')).value(0);
				QStyleOptionSpinBox qo;
				qo.initFrom(&quiet);
				qo.rect = quiet.rect();
				qo.subControls = QStyle::SC_All;
				qo.frame = quiet.hasFrame();
				qo.buttonSymbols = quiet.buttonSymbols();
				const QRect qup = quiet.style()->subControlRect(
				    QStyle::CC_SpinBox, &qo, QStyle::SC_SpinBoxUp, &quiet);
				// A null rect as well, which is what Qt's own styles answer:
				// a control that is not drawn is not one a click can reach,
				// and a rect for it would be a cell swallowing a press meant
				// for the text.
				//
				// THE RECT IS THE HALF THAT CARRIES THIS, and the glyph test
				// beside it is the user-visible result rather than a guard
				// on the drawing. Measured: forcing the drawing to emit
				// arrows while the rect still reserves nothing leaves this
				// passing, because the edit field -- correctly widened over
				// those cells when there are no buttons -- paints over them.
				// Forcing the RECT to reserve them instead brings the arrows
				// back in the two cells the field gave up, which is what
				// says they were erased rather than never drawn. A
				// drawing-only regression here
				// is invisible by construction, and the entry that tried to
				// prove one was withdrawn rather than kept as a green line.
				CHECK(!qrow.contains(QChar(0x25B4)) && !qrow.contains(QChar(0x25BE))
				      && qup.isNull(),
				      rtl ? "and a right-to-left spin box asked for no buttons"
				            " draws none and offers no cell to click"
				          : "and a spin box asked for no buttons draws none"
				            " and offers no cell to click");
			}
			QApplication::setLayoutDirection(Qt::LeftToRight);
		}

		// A scroll bar squeezed to ONE cell. The control returned without
		// drawing anything at all below two cells, so the cell was blank and
		// nothing said the view scrolls.
		//
		// It is reached by qtty's own documented hint: setting the
		// "qtty.cells" property to 1x1 is how an application says a control
		// needs one cell, and saying it produced an invisible control. A
		// table with both bars in a two-row slot reaches it too, the
		// horizontal bar taking the vertical one's second row.
		//
		// The two-cell CONTROL is what makes this mean anything: at two
		// cells the arrows are drawn and no position at all, so the guard
		// was not withholding position information -- it was withholding
		// the last "a bar is here". The same argument CC_ToolButton settles
		// three arms away in this function, the other way round: "two cells
		// of [] say a button is here and nothing else, and that is more
		// than two blank cells say".
		{
			const auto bar_cells = [&](int rows) {
				QScrollBar sb(Qt::Vertical);
				sb.setRange(0, 100);
				sb.setValue(50);
				sb.setFixedSize(cw, rows * ch);
				show(sb, 3, rows + 1);
				CellBuffer b(3, rows + 1);
				render_once(sb, b);
				return b.to_text().trimmed();
			};
			const QString one = bar_cells(1), two = bar_cells(2);
			printf("info: a scroll bar draws [%s] at one cell and [%s] at"
			       " two\n", qPrintable(one.simplified()),
			       qPrintable(two.simplified()));
			CHECK(!two.isEmpty(), "a two-cell scroll bar draws something");
			CHECK(!one.isEmpty(),
			      "and a one-cell scroll bar says a bar is there");

			// AND WHICH END IT IS AT, which is the whole of what one cell
			// can carry and which coverage found half-untested: the branch
			// returning the at-maximum arrow and the one for an empty range
			// had never run, so two glyphs a user reads were drawn by no
			// test. An arrow pointing the wrong way is not a missing
			// affordance, it is a lie about where the view is.
			//
			// Seven states rather than two, as a population: both ends and
			// the middle in both orientations, plus the empty range that
			// has nothing to point at. The horizontal pair is a separate
			// arm of the same ternary and was uncovered with it.
			const auto end_glyph = [&](Qt::Orientation o, int lo, int hi,
			                           int at) {
				QScrollBar sb(o);
				sb.setRange(lo, hi);
				sb.setValue(at);
				sb.setFixedSize(cw, ch);
				show(sb, 3, 2);
				CellBuffer b(3, 2);
				render_once(sb, b);
				return b.to_text().trimmed();
			};
			const struct { Qt::Orientation o; int lo, hi, at;
			               const char *want; const char *what; } ends[] = {
				{ Qt::Vertical,   0, 100,   0, "\u25bc", "vertical at the top" },
				{ Qt::Vertical,   0, 100, 100, "\u25b2", "vertical at the bottom" },
				{ Qt::Vertical,   0, 100,  50, "\u2588", "vertical between" },
				{ Qt::Horizontal, 0, 100,   0, "\u25b6", "horizontal at the left" },
				{ Qt::Horizontal, 0, 100, 100, "\u25c0", "horizontal at the right" },
				{ Qt::Horizontal, 0, 100,  50, "\u2588", "horizontal between" },
				{ Qt::Vertical,   0,   0,   0, "\u2591", "nothing to scroll" },
			};
			QStringList wrong;
			for (const auto &e : ends) {
				const QString got = end_glyph(e.o, e.lo, e.hi, e.at);
				if (got != QString::fromUtf8(e.want))
					wrong << QStringLiteral("%1 drew '%2' for '%3'")
					             .arg(QLatin1String(e.what), got,
					                  QString::fromUtf8(e.want));
			}
			if (!wrong.isEmpty())
				printf("info: one-cell scroll bar ends: %s\n",
				       qPrintable(wrong.join(QStringLiteral("; "))));
			CHECK(wrong.isEmpty() && sizeof(ends) / sizeof(ends[0]) == 7,
			      "and a one-cell scroll bar says WHICH end the view is at, "
			      "in both orientations, with a different glyph again when "
			      "there is nothing to scroll");
		}

		// A framed scroll area shorter than three rows. SE_FrameContents
		// insets by PM_DefaultFrameWidth on all four sides, so at two rows
		// QCommonStyle's answer is a viewport of nearly nothing and at one
		// row it is NEGATIVE -- and this style declined to correct either,
		// because the branch carried an r.isValid() guard and a
		// three-row floor. The comment said Fusion's answer was "wrong by
		// less than an empty viewport is"; measured, Fusion's answer IS an
		// empty viewport.
		//
		// Asserted on the ITEM TEXT rather than on the rectangle, because
		// the rectangle being right is not the claim -- the claim is that
		// a list two rows tall shows a list.
		{
			const auto rows_of = [&](int cells_tall) {
				QListWidget lw;
				lw.addItem(QStringLiteral("one"));
				lw.addItem(QStringLiteral("two"));
				lw.setFixedSize(6 * cw, cells_tall * ch);
				show(lw, 8, cells_tall + 1);
				CellBuffer b(8, cells_tall + 1);
				render_once(lw, b);
				return b.to_text();
			};
			const QString two = rows_of(2), four = rows_of(4);
			printf("info: a 2-row list shows [%s]; a 4-row list shows"
			       " [%s]\n",
			       qPrintable(two.simplified()),
			       qPrintable(four.simplified()));
			// The 4-row case is the CONTROL: it must show an item either
			// way, or a blank 2-row result would only prove the fixture
			// was broken.
			CHECK(four.contains(QStringLiteral("one")),
			      "a framed list four rows tall shows its first item");
			CHECK(two.contains(QStringLiteral("one")),
			      "and a framed list two rows tall shows it too");
		}

		// A tab bar with more tabs than fit. Qt gives it two scroll
		// QToolButtons sized from PM_TabBarScrollButtonWidth -- 16 px,
		// which is 1.6 columns here -- and those two widgets are exempt
		// from BOTH GridGuard and GridSnap (a QToolButton child of a
		// QTabBar, by name). So they are the one class of off-grid widget
		// nothing reports and nothing repairs, and they are clickable.
		{
			QWidget host;
			auto *bar = new QTabBar(&host);
			for (int i = 0; i < 12; ++i)
				bar->addTab(QStringLiteral("Tab %1").arg(i));
			bar->setGeometry(0, 0, 20 * cw, ch);
			show(host, 22, 4);
			// VISIBLE ones. QTabBar constructs both scroll buttons in its
			// init() unconditionally -- before it reads the hint -- and the
			// hint decides only whether they are shown and positioned. A
			// check counting children therefore finds two either way and
			// cannot fail.
			int off_grid = 0, buttons = 0;
			for (QObject *o : bar->children()) {
				auto *b = qobject_cast<QWidget *>(o);
				if (!b || !qobject_cast<QToolButton *>(b) || b->isHidden())
					continue;
				++buttons;
				const QRect g = b->geometry();
				if (g.x() % cw || g.width() % cw || g.y() % ch
				    || g.height() % ch)
					++off_grid;
			}
			printf("info: an overflowing tab bar has %d tool button(s), %d"
			       " off the grid\n", buttons, off_grid);
			CHECK(off_grid == 0,
			      "an overflowing tab bar puts no off-grid widget on the"
			      " screen");
		}

		// A VERTICAL closable tab bar. CT_TabBarTab's West/East branch
		// rebuilds the width from the text and the two brackets, discarding
		// the proxied width -- which is where Qt reserves room for the close
		// button. So the button has nowhere of its own to go, and
		// SE_TabBarTabRightButton snaps it onto a neighbouring tab's row.
		{
			QWidget host;
			auto *bar = new QTabBar(&host);
			bar->setShape(QTabBar::RoundedWest);
			bar->setTabsClosable(true);
			bar->addTab(QStringLiteral("General"));
			bar->addTab(QStringLiteral("Advanced"));
			// The HINT is what this asserts, below; the render uses the
			// size the bar asks for. Squeezed to one row per tab the button
			// has nowhere to go and the defect returns -- which is true of
			// any widget below its hint, and is why the hint is the thing
			// to fix.
			bar->setGeometry(0, 0, 14 * cw, bar->sizeHint().height());
			show(host, 16, 6);
			CellBuffer vb(16, 6);
			render_once(host, vb);
			const QStringList rows = vb.to_text().split(QLatin1Char('\n'));
			for (int i = 0; i < qMin(4, int(rows.size())); ++i)
				printf("info: vertical tab row %d [%s]\n", i,
				       qPrintable(rows.value(i)));
			// The close glyph must not land inside a word. Asserted as: no
			// row carries the glyph with a letter immediately either side of
			// it, which is what "drawn into the neighbour's label" looks
			// like and holds however many tabs there are.
			bool inside_a_word = false;
			for (const QString &row : rows) {
				const int x = row.indexOf(QChar(0x2715));
				if (x > 0 && x + 1 < row.size()
				    && row.at(x - 1).isLetter() && row.at(x + 1).isLetter())
					inside_a_word = true;
			}
			CHECK(!inside_a_word,
			      "a vertical tab's close button is not drawn inside a"
			      " neighbouring label");

			// And the measurement that makes it so, which is what a squeezed
			// bar cannot show: a vertical tab carrying a close button is
			// measured for a row to put it in.
			QStyleOptionTab vt;
			vt.shape = QTabBar::RoundedWest;
			vt.text = QStringLiteral("General");
			const int plain_h = QApplication::style()->sizeFromContents(
			    QStyle::CT_TabBarTab, &vt, QSize(), nullptr).height();
			vt.rightButtonSize = QSize(cw, ch);
			const int with_button = QApplication::style()->sizeFromContents(
			    QStyle::CT_TabBarTab, &vt, QSize(), nullptr).height();
			printf("info: a vertical tab is %d row(s), and %d with a close"
			       " button\n", plain_h / ch, with_button / ch);
			CHECK(plain_h == ch && with_button == 2 * ch,
			      "and a vertical tab with one is measured for the row it"
			      " needs");
		}

		// A tab pads its label to the width of the tab, and it counted the
		// padding in QCHARS while the room is in CELLS. A wide cluster is
		// one QChar and two cells, so a tab titled with one CJK character
		// was padded as though it were one cell wide -- the label then
		// overran the tab and the outer elide dropped the closing bracket
		// for an ellipsis. A tab that is not truncated then looks as though
		// it is, and the bracket is what says where a tab ENDS.
		{
			QWidget host;
			auto *bar = new QTabBar(&host);
			bar->addTab(QString::fromUtf8("\u4e2d"));
			bar->setGeometry(0, 0, 8 * cw, ch);
			show(host, 12, 3);
			CellBuffer tb(12, 3);
			render_once(host, tb);
			const QString row = tb.to_text().split(QLatin1Char('\n')).value(0);
			printf("info: a tab titled with one wide cluster renders [%s]\n",
			       qPrintable(row.trimmed()));
			CHECK(row.contains(QLatin1Char(']')),
			      "a tab that fits keeps its closing bracket");
			CHECK(!row.contains(QChar(0x2026)),
			      "and is not elided when it did not need to be");
		}

		// A framed view's viewport, which is inset by PM_DefaultFrameWidth on
		// ALL FOUR sides -- and that metric is cw, a width. On the vertical
		// axis cw is not a row, so the viewport starts part-way down a cell
		// and every model row is offset by the remainder. At 10x19 the paint
		// and the click happen to round the same way; at 8x16 they do not,
		// and a click on the cell showing row 0 selects row 1.
		//
		// Asserted as the RULE rather than a coordinate, so it holds at any
		// cell: the viewport's origin is a whole number of cells in both
		// axes. The second half refuses a fix that removes the frame.
		//
		// The DEFAULT frame, deliberately. Twenty-seven fixtures in this
		// tree call setFrameShape(NoFrame), which is why nothing had ever
		// exercised this.
		{
			QWidget host;
			auto *lw = new QListWidget(&host);
			lw->addItem(QStringLiteral("r0"));
			lw->addItem(QStringLiteral("r1"));
			lw->setGeometry(0, 0, 12 * cw, 5 * ch);
			show(host, 14, 6);
			const QPoint off = lw->viewport()->mapTo(lw, QPoint(0, 0));
			printf("info: a framed view's viewport sits at %d,%d on a %dx%d"
			       " cell\n", off.x(), off.y(), cw, ch);
			CHECK(off.x() % cw == 0 && off.y() % ch == 0,
			      "a framed view's viewport starts on a cell in both axes");
			CHECK(off.y() > 0,
			      "and it still has a frame above it");

			// And the smallest thing the inset can describe is three rows:
			// two borders and one of content. At exactly two the
			// subtraction gives a height of zero, which QRect calls invalid
			// and QFrame derives its four widths from.
			//
			// Asked of subElementRect directly rather than through a
			// widget. The first version built a two-row QListWidget and
			// asserted its viewport was valid -- and passed with the guard
			// removed, because a widget that small never reaches this
			// branch at all: Fusion's own inset is not the one the guard
			// recognises. A check that cannot fail is worse than none, so
			// this asks the function the question instead.
			// A QStyleOptionFrame with a lineWidth, which is what
			// QCommonStyle needs to answer SE_FrameContents at all: asked
			// with a bare QStyleOption it returns an empty rect and the
			// check reads 0x0 whatever the guard says.
			QStyleOptionFrame fo;
			fo.lineWidth = QApplication::style()->pixelMetric(
			    QStyle::PM_DefaultFrameWidth);
			fo.frameShape = QFrame::StyledPanel;
			fo.rect = QRect(0, 0, 12 * cw, 2 * ch);
			const QRect tinyc = QApplication::style()->subElementRect(
			    QStyle::SE_FrameContents, &fo, nullptr);
			fo.rect = QRect(0, 0, 12 * cw, 3 * ch);
			const QRect okc = QApplication::style()->subElementRect(
			    QStyle::SE_FrameContents, &fo, nullptr);
			printf("info: frame contents are %dx%d at two rows and %dx%d at"
			       " three\n", tinyc.width(), tinyc.height(),
			       okc.width(), okc.height());
			CHECK(tinyc.height() > 0 && okc.height() == ch,
			      "a frame too short for the inset keeps a contents rect,"
			      " and a taller one gets its row");
		}

		// A tree's indent band is both the expander's picture and its hit
		// target: QTreeView::drawBranches and itemDecorationRect build the
		// same rectangle from PM_TreeViewIndentation. QCommonStyle answers a
		// hardcoded 20 px, so the band is a whole number of cells only where
		// cw divides 20 -- at cw = 8 it rounds to three cells, the glyph is
		// drawn in a cell whose centre is past the band's right edge, and
		// the expander cannot be clicked at any level.
		//
		// Asked at TWO cell sizes, which is the whole of the check: 20 is a
		// multiple of this machine's 10, so "the metric is a multiple of cw"
		// is true of the broken value and discriminates nothing. Only the
		// second size separates a constant from a derived one.
		{
			const auto indent = [] {
				return QApplication::style()->pixelMetric(
				    QStyle::PM_TreeViewIndentation);
			};
			const int here = indent();
			GridMetrics::set(cw + 3, ch + 5);
			const int there = indent();
			GridMetrics::set(cw, ch);
			printf("info: a tree indents %d px on a %d-wide cell and %d on a"
			       " %d-wide one\n", here, cw, there, cw + 3);
			CHECK(here == 2 * cw && there == 2 * (cw + 3),
			      "a tree's indent is two columns, at either cell size");

			// The header's sort mark, for the same reason and by the same
			// method. QCommonStyle answers a fraction of the font height,
			// which need not be a whole column -- and SE_HeaderLabel and
			// SE_HeaderArrow are derived from it by independent roundings,
			// so where it lands on a half column the arrow takes the
			// label's last cell, which is its ellipsis whenever the label
			// was elided.
			const auto mark = [] {
				return QApplication::style()->pixelMetric(
				    QStyle::PM_HeaderMarkSize);
			};
			const int mark_here = mark();
			GridMetrics::set(cw + 3, ch + 5);
			const int mark_there = mark();
			GridMetrics::set(cw, ch);
			printf("info: a header's sort mark is %d px and %d px at the two"
			       " cell sizes\n", mark_here, mark_there);
			CHECK(mark_here == cw && mark_there == cw + 3,
			      "a header's sort mark is one column, at either cell size");

			// A menu's tearoff and scroller strips, the same shape again:
			// both are heights QCommonStyle answers as 10 px, and each is
			// added to the y-origin of every item below it.
			const auto strip = [](QStyle::PixelMetric m) {
				return QApplication::style()->pixelMetric(m);
			};
			const int tear_here = strip(QStyle::PM_MenuTearoffHeight);
			const int scroll_here = strip(QStyle::PM_MenuScrollerHeight);
			GridMetrics::set(cw + 3, ch + 5);
			const int tear_there = strip(QStyle::PM_MenuTearoffHeight);
			GridMetrics::set(cw, ch);
			printf("info: a menu's tearoff is %d px and %d px; its scroller"
			       " %d px\n", tear_here, tear_there, scroll_here);
			CHECK(tear_here == ch && tear_there == ch + 5
			      && scroll_here == ch,
			      "a menu's tearoff and scroller are one row, at either cell"
			      " size");
		}

		// THE LAYOUT MARGINS, which nothing asserted until now. 66db797
		// made the vertical pair 0 where each had been a whole row, and the
		// symptom was severe rather than cosmetic: measured on an 80x1
		// terminal, a window with a plain QVBoxLayout rendered entirely
		// blank, its first widget one row below the only row there was.
		// 0e went on listing it as an open question for five weeks after it
		// was settled, and nothing in the suite would have noticed the
		// `return 0` going back.
		//
		// Asserted at TWO cell sizes, which is what separates a metric that
		// tracks the cell from a constant that happens to match it -- the
		// same care the tearoff check above takes. And asserted as the
		// RELATIONSHIP the fix was argued from, vertical space being
		// precious where horizontal is not, rather than as four numbers:
		// PM_LayoutVerticalSpacing already said so two lines below the one
		// at fault, and the margins said the opposite.
		{
			const auto metric = [](QStyle::PixelMetric p) {
				return QApplication::style()->pixelMetric(p);
			};
			const int left = metric(QStyle::PM_LayoutLeftMargin);
			const int right = metric(QStyle::PM_LayoutRightMargin);
			const int top = metric(QStyle::PM_LayoutTopMargin);
			const int bottom = metric(QStyle::PM_LayoutBottomMargin);
			const int hspace = metric(QStyle::PM_LayoutHorizontalSpacing);
			const int vspace = metric(QStyle::PM_LayoutVerticalSpacing);
			GridMetrics::set(cw + 3, ch + 5);
			const int wide_left = metric(QStyle::PM_LayoutLeftMargin);
			const int wide_top = metric(QStyle::PM_LayoutTopMargin);
			GridMetrics::set(cw, ch);
			printf("info: layout margins l=%d r=%d t=%d b=%d, spacing h=%d"
			       " v=%d; at a wider cell l=%d t=%d\n", left, right, top,
			       bottom, hspace, vspace, wide_left, wide_top);
			CHECK(top == 0 && bottom == 0 && vspace == 0 && wide_top == 0,
			      "a layout spends no ROWS on margins or spacing, at either"
			      " cell size, which is what an 80x1 terminal needs to show"
			      " anything at all");
			CHECK(left == cw && right == cw && hspace == cw
			      && wide_left == cw + 3,
			      "while it spends a COLUMN on each, tracking the cell"
			      " rather than a constant that happens to match");
		}

		// A menu row, drawn straight rather than through a QMenu. QMenu only
		// ever GROWS a column -- it takes the maximum of every item's hint
		// and floors it -- so an auto-sized menu always has slack and the
		// budget never binds. The narrow case that is reachable in a real
		// program is a non-editable QComboBox popup, whose items are drawn
		// at the combo's own width. Calling drawControl directly asks the
		// same question without the popup.
		{
			const auto menu_row = [&](const QString &text, int cells) {
				CellBuffer mb(cells, 1);
				Qtty::CellPaintDevice mdev(mb);
				QPainter mp(&mdev);
				QStyleOptionMenuItem mi;
				mi.rect = QRect(0, 0, cells * cw, ch);
				mi.state = QStyle::State_Enabled;
				mi.menuItemType = QStyleOptionMenuItem::Normal;
				mi.checkType = QStyleOptionMenuItem::NotCheckable;
				// Said outright, because the DEFAULT is the other way:
				// QStyleOptionMenuItem constructs with
				// menuHasCheckableItems TRUE, so an option built by hand
				// claims its menu has toggles in it unless told otherwise --
				// and the style then reserves the check column for this row,
				// which is two cells of the twelve this fixture is counting.
				// Measured rather than assumed, a real QMenu setting the
				// field correctly and only a hand-built option meeting the
				// default.
				mi.menuHasCheckableItems = false;
				mi.text = text;
				QApplication::style()->drawControl(QStyle::CE_MenuItem, &mi,
				                                   &mp, nullptr);
				mp.end();
				return mb.to_text().trimmed();
			};
			// Eleven characters in a twelve-cell row: one cell of indent and
			// eleven of label is exactly the row. One shorter and it fits
			// either way, which is a fixture that proves nothing.
			const QString full = menu_row(QStringLiteral("Preferences"), 12);
			// And a label that does NOT fit beside its shortcut. The
			// shortcut is written after the label, so it lands on the
			// label's own tail -- and on its ellipsis, which is what makes a
			// truncated item read as a complete shorter one.
			const QString tight = menu_row(QStringLiteral("Save As\tCtrl+S"), 12);
			printf("info: menu rows are [%s] and [%s]\n",
			       qPrintable(full), qPrintable(tight));
			CHECK(full == QStringLiteral("Preferences"),
			      "a menu label may use the last cell of its own row");
			CHECK(tight.contains(QStringLiteral("Ctrl+S"))
			      && tight.contains(QChar(0x2026)),
			      "and a label that does not fit beside its shortcut is"
			      " elided rather than overwritten");
			// And narrower still, where there is no room for both at all.
			// elide_to_cells returns nothing for a budget of zero or less,
			// so the label contributed no cells and the shortcut alone
			// became the item's name -- the same damage as the twelve-cell
			// case, reached at a width the fix for it did not cover. A
			// command's NAME is what identifies it; the accelerator is
			// redundant beside it, so the name wins the room.
			const QString narrow = menu_row(QStringLiteral("Save As\tCtrl+S"), 8);
			printf("info: the same item in eight cells is [%s]\n",
			       qPrintable(narrow));
			CHECK(narrow.contains(QStringLiteral("Sa")),
			      "a menu item too narrow for both keeps its own name");
		}

		// What the style MEASURES an item as, against the row it DRAWS.
		// CT_ItemViewItem fell to the default arm, which ceilings Fusion's
		// answer -- and Fusion's omits the cell of indent this style draws
		// and absorbs the indicator's two-pixel margin in the ceiling. So a
		// column sized to its contents came out one cell short and the last
		// character elided. CellItemDelegate::sizeHint derives it correctly,
		// so this bites only where the delegate is absent and the style
		// draws the row itself.
		//
		// The plain case is asserted as well as the checkable one: the
		// missing cell is the INDENT, which both have, and a fix written as
		// a check-box special case would leave the plain row short.
		{
			QStyleOptionViewItem vo;
			vo.features = QStyleOptionViewItem::HasDisplay
			            | QStyleOptionViewItem::HasCheckIndicator;
			vo.text = QStringLiteral("label");
			QStyle *st = QApplication::style();
			const int checkable =
			    st->sizeFromContents(QStyle::CT_ItemViewItem, &vo, QSize(),
			                         nullptr).width();
			vo.features &= ~QStyleOptionViewItem::HasCheckIndicator;
			const int plain =
			    st->sizeFromContents(QStyle::CT_ItemViewItem, &vo, QSize(),
			                         nullptr).width();
			printf("info: an item measures %d cell(s) checkable and %d plain,"
			       " for a five-cell label\n", checkable / cw, plain / cw);
			// 1 indent + 4 for "[x] " + 5 label, and 1 + 5 without.
			CHECK(checkable == (1 + 4 + 5) * cw,
			      "a checkable item is measured for the indent it is drawn"
			      " with");
			CHECK(plain == (1 + 5) * cw,
			      "and so is a plain one");
		}

		// A CHECKABLE group box, which is a different drawing from a plain
		// one: CC_GroupBox is not drawn by this style, so QCommonStyle draws
		// the title and then the indicator, in that order. The title goes
		// into SC_GroupBoxLabel -- the whole top row here, with nothing
		// reserved -- and QCommonStyle forces AlignHCenter, which beats
		// QGroupBox's AlignLeft. The indicator then lands at eight PIXELS
		// in, which rounds to cell 1, and overwrites the centred title's
		// first letters.
		//
		// Fourteen cells, and the width is the discriminating part: the
		// title is centred, so it only reaches the indicator's cells when
		// the box is narrow enough. "Advanced" is eight cells, so a box of
		// 24 renders correctly today and would prove nothing.
		{
			QWidget host;
			auto *box = new QGroupBox(QStringLiteral("Advanced"), &host);
			box->setCheckable(true);
			box->setMinimumSize(0, 0);
			box->setGeometry(2 * cw, 1 * ch, 14 * cw, 4 * ch);
			show(host, 20, 7);
			CellBuffer gb(20, 7);
			render_once(host, gb);

			const QPoint title = findText(gb, QStringLiteral("Advanced"));
			// [x], not [ ]: a checkable QGroupBox starts checked.
			const QPoint mark = findText(gb, QStringLiteral("[x]"));
			printf("info: a checkable group box puts its indicator at %d,%d and its"
			       " title at %d,%d\n", mark.x(), mark.y(),
			       title.x(), title.y());

			CHECK(title.x() >= 0,
			      "a checkable group box's title survives its own check box");
			CHECK(mark.x() >= 0 && title.x() >= 0 && mark.y() == title.y()
			      && title.x() > mark.x() + 2,
			      "and begins after the indicator rather than under it");
		}

		const QPoint on = findText(b, QStringLiteral("[x]"));
		const QPoint off = findText(b, QStringLiteral("[ ]"));
		CHECK(on.x() >= 0 && off.x() >= 0, "table draws check state as [x] and [ ]");
		const QPoint label = findText(b, QStringLiteral("open"));
		CHECK(on.x() >= 0 && label.y() == on.y()
		      && label.x() == on.x() + CellItemDelegate::check_cells(),
		      "display text follows the check indicator");
		// The far edge of column 1, in cells. Derived from the view rather
		// than written down, so the check holds if a section size changes.
		const int column_right = (table.viewport()->x() + table.columnViewportPosition(1)
		                          + table.columnWidth(1)) / cw - 1;
		const QPoint number = findText(b, QStringLiteral("42"));
		CHECK(number.x() >= 0 && number.x() + 1 == column_right,
		      "AlignRight lands against the column's far edge");
		const int row_top = (table.viewport()->y() + table.rowViewportPosition(1)) / ch;
		CHECK(findText(b, QStringLiteral("shut")).y() == row_top + 1,
		      "AlignVCenter centres text in a three-row section");
	}
	// The state and the font, which are the two the delegate wrote nothing for
	// and which the probe method found by rendering a configuration nothing
	// exercised (project.md section 0d).
	//
	// Both checks are a PAIR against a neighbouring item, deliberately.
	// Asserting that a disabled label is dim, alone, passes on any row the
	// style has filled dim underneath -- and the fill was already correct
	// while the label was not, which is the exact state that shipped. What
	// discriminates is the difference between two items in one view.
	{
		QStandardItemModel m;
		auto *on = new QStandardItem(QStringLiteral("enabled"));
		auto *off = new QStandardItem(QStringLiteral("disabled"));
		off->setFlags(Qt::ItemIsSelectable);           // everything but enabled
		m.appendRow(on);
		m.appendRow(off);
		QListView list;
		list.setModel(&m);
		list.setItemDelegate(new CellItemDelegate(&list));
		list.setFrameShape(QFrame::NoFrame);
		show(list, 20, 3);
		CellBuffer b(22, 4);
		render_once(list, b);
		const QPoint live = findText(b, QStringLiteral("enabled"));
		const QPoint dead = findText(b, QStringLiteral("disabled"));
		CHECK(live.x() >= 0 && dead.x() >= 0 && !(b.at(live.x(), live.y()).attrs & Attr::Dim)
		      && (b.at(dead.x(), dead.y()).attrs & Attr::Dim),
		      "a disabled item's label is dim and an enabled one's is not");
	}
	{
		QStandardItemModel m;
		QFont bold = QApplication::font();
		bold.setBold(true);
		auto *heavy = new QStandardItem(QStringLiteral("heavy"));
		heavy->setData(bold, Qt::FontRole);
		m.appendRow(heavy);
		m.appendRow(new QStandardItem(QStringLiteral("light")));
		QListView list;
		list.setModel(&m);
		list.setItemDelegate(new CellItemDelegate(&list));
		list.setFrameShape(QFrame::NoFrame);
		show(list, 20, 3);
		CellBuffer b(22, 4);
		render_once(list, b);
		const QPoint heavy_at = findText(b, QStringLiteral("heavy"));
		const QPoint light_at = findText(b, QStringLiteral("light"));
		CHECK(heavy_at.x() >= 0 && light_at.x() >= 0
		      && (b.at(heavy_at.x(), heavy_at.y()).attrs & Attr::Bold)
		      && !(b.at(light_at.x(), light_at.y()).attrs & Attr::Bold),
		      "Qt::FontRole reaches the cells: a bold row is bold");
	}
	// decoration role (section 8.6). The delegate does not decide what an icon
	// becomes: it hands the pixmap to QPainter, and CellPaintEngine::drawPixmap
	// is already the funnel -- every image is a section 5.7 placement, at
	// whatever size, and the backend turns it into pixels or into a mosaic
	// according to what the terminal can do. Both sizes are asserted here
	// because the delegate is what makes an item view reach that funnel at
	// all: CE_ItemViewItem drops the icon.
	{
		const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
		QPixmap avatar(4 * cw, 2 * ch);
		avatar.fill(Qt::red);
		QStandardItemModel model;
		model.appendRow(new QStandardItem(QIcon(avatar), QStringLiteral("avatar")));
		QListView list;
		list.setModel(&model);
		list.setItemDelegate(new CellItemDelegate(&list));
		list.setFrameShape(QFrame::NoFrame);
		list.setIconSize(QSize(4 * cw, 2 * ch));
		show(list, 24, 6);
		CellBuffer b(26, 7);
		QVector<CellImage> placements;
		render_once(list, b, &placements);
		CHECK(placements.size() == 1 && placements[0].cell_rect.size() == QSize(4, 2),
		      "a readable decoration becomes a 4x2 placement");
		const QPoint label = findText(b, QStringLiteral("avatar"));
		CHECK(!placements.isEmpty() && label.y() >= 0
		      && label.x() == placements[0].cell_rect.right() + 2,
		      "text starts one cell past the decoration");

		QPixmap dot(cw, ch);
		dot.fill(Qt::red);
		QStandardItemModel one;
		one.appendRow(new QStandardItem(QIcon(dot), QStringLiteral("dot")));
		QListView narrow;
		narrow.setModel(&one);
		narrow.setItemDelegate(new CellItemDelegate(&narrow));
		narrow.setFrameShape(QFrame::NoFrame);
		narrow.setIconSize(QSize(cw, ch));
		show(narrow, 24, 4);
		CellBuffer nb(26, 5);
		QVector<CellImage> none;
		render_once(narrow, nb, &none);
		CHECK(none.size() == 1 && none[0].cell_rect.size() == QSize(1, 1)
		      && !buffer_contains(nb, QStringLiteral("▒")),
		      "and a one-cell decoration is a placement of one cell, with no "
		      "glyph standing in for it");
	}
	// sizeHint. Neither "it is a cell multiple" nor "it is exactly the cells
	// a plain row occupies" is a check: GridStyle already snaps
	// CT_ItemViewItem, and measured against the delegate this replaces, a
	// plain five-character item comes back 60x19 from both. The first version
	// asserted exactly that and passed with the whole override taken out.
	//
	// What discriminates is the part of the row the proxied answer sizes
	// differently -- the indicator (four cells here against Fusion's three,
	// because "[x] " is what gets drawn) and the decoration with the gap after
	// it. Both were measured before being written down.
	{
		const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
		QStandardItemModel model(3, 1);
		model.setItem(0, 0, new QStandardItem(QStringLiteral("label")));
		auto *checkable = new QStandardItem(QStringLiteral("label"));
		checkable->setCheckable(true);
		model.setItem(1, 0, checkable);
		QPixmap avatar(4 * cw, 2 * ch);
		avatar.fill(Qt::red);
		model.setItem(2, 0, new QStandardItem(QIcon(avatar), QStringLiteral("label")));

		CellItemDelegate delegate;
		QStyleOptionViewItem option;
		option.decorationSize = QSize(4 * cw, 2 * ch);   // what a view would set
		const QSize plain = delegate.sizeHint(option, model.index(0, 0));
		const QSize with_check = delegate.sizeHint(option, model.index(1, 0));
		const QSize with_icon = delegate.sizeHint(option, model.index(2, 0));
		CHECK(with_check.width() - plain.width() == CellItemDelegate::check_cells() * cw,
		      "sizeHint reserves the indicator it draws");
		// indent + four cells of decoration + the gap + five cells of "label".
		CHECK(with_icon.width() == (CellItemDelegate::indent_cells() + 4 + 1 + 5) * cw
		      && with_icon.height() % ch == 0 && with_icon.height() >= 2 * ch,
		      "sizeHint reserves the decoration and the gap, in whole cells");
	}

	// AN MDI SUBWINDOW'S NAME, which had nowhere to go. A desktop gives it a
	// title bar of its own; here that row IS the top border, and the two were
	// fighting over it -- Qt sizes the bar at 24 pixels against a 19-pixel
	// row, and the frame is painted after the title bar and twice, so the
	// name was written and then covered. Two subwindows showed two identical
	// boxes and nothing to tell them apart.
	{
		QMdiArea mdi;
		mdi.setAttribute(Qt::WA_DontShowOnScreen);
		auto *sub = mdi.addSubWindow(new QTextEdit(QStringLiteral("body")));
		sub->setWindowTitle(QStringLiteral("Report.txt"));
		mdi.resize(GridMetrics::cells(40, 10));
		mdi.show();
		sub->resize(GridMetrics::cells(30, 7));
		QCoreApplication::processEvents();
		CellBuffer buf(40, 10);
		Qtty::render_once(mdi, buf);
		const QString top = buf.to_text().section(QLatin1Char('\n'), 0, 0);
		CHECK(top.contains(QStringLiteral("Report.txt")),
		      "an MDI subwindow wears its name on its top border, a terminal "
		      "having no row to spare for a title bar of its own");
		CHECK(top.startsWith(QStringLiteral("\u250c\u2500 ")),
		      "and the border is still a border either side of it, rather "
		      "than a line of text where a frame should be");

		// Nothing of the base style's bar behind it, and its buttons shown in
		// the cells a press reaches them in.
		bool grounded = false;
		for (int x = 0; x < 30; ++x)
			grounded = grounded || buf.at(x, 0).bg.kind() != Color::Default;
		CHECK(!grounded, "and the name stands on the terminal's own ground,"
		      " whether the window is the current one or not");
		const int close_at = top.indexOf(QStringLiteral("\u2715"));
		const QPointer<QMdiSubWindow> open = sub;
		InputRouter mr(&mdi);
		mr.on_mouse({QPoint(close_at, 0), 1, true, false, false, 0});
		mr.on_mouse({QPoint(close_at, 0), 1, false, true, false, 0});
		QCoreApplication::processEvents();
		CHECK(close_at > 0 && (!open || !open->isVisible()),
		      "and a press on the mark that closes it does");

		// The title bar is one row, which is what lets the name share the
		// border rather than straddling two.
		CHECK(mdi.style()->pixelMetric(QStyle::PM_TitleBarHeight, nullptr, &mdi)
		          == GridMetrics::ch(),
		      "the title bar itself measures one row, Qt's own 24 pixels "
		      "against nineteen being what put it between two");
	}

	// A CALENDAR's month arrows, which Qt draws as pixmaps rather than by
	// setting arrowType -- so the arrow branch cannot see them -- and which
	// carry no text, no tool tip and no action: measured, every one of those
	// is empty. They came out as `[]` twice, a previous and a next nobody
	// could tell apart, in Qt's own QCalendarWidget.
	//
	// Named from the widget, which is the dock buttons' rule one widget
	// along: identity read from the object rather than from a picture.
	{
		QCalendarWidget cal;
		cal.setAttribute(Qt::WA_DontShowOnScreen);
		cal.setSelectedDate(QDate(2026, 9, 15));
		cal.resize(GridMetrics::cells(34, 12));
		cal.show();
		QCoreApplication::processEvents();
		CellBuffer buf(34, 12);
		Qtty::render_once(cal, buf);
		const QString top = buf.to_text().section(QLatin1Char('\n'), 0, 0);
		CHECK(top.contains(QStringLiteral("◂")) && top.contains(QStringLiteral("▸")),
		      "a calendar's month arrows say which way they go, Qt giving "
		      "them a pixmap and nothing else a terminal can read");
		CHECK(top.indexOf(QStringLiteral("◂")) < top.indexOf(QStringLiteral("▸")),
		      "and the previous one is on the left, which is the half a "
		      "single glyph for both would have hidden");
		// Arabic: the next month is the one on the left, and points there. The
		// icon alone says the opposite.
		cal.setLayoutDirection(Qt::RightToLeft);
		cal.resize(GridMetrics::cells(34, 12));
		QCoreApplication::processEvents();
		CellBuffer turned(34, 12);
		Qtty::render_once(cal, turned);
		const QString back = turned.to_text().section(QLatin1Char('\n'), 0, 0);
		CHECK(back.contains(QStringLiteral("▸"))
		      && back.indexOf(QStringLiteral("◂")) < back.indexOf(QStringLiteral("▸")),
		      "and in a calendar that runs from the right each points the way it"
		      " goes too");
	}

	// A SMALL icon beside the text costs no second row, which is what a
	// terminal can afford to be strict about: the icon is drawn as a glyph in
	// the item's own row, so a row measured for 16 pixels of picture shows
	// nothing in its lower half.
	//
	// Measured in Qt's own QFileDialog before this: every file was followed
	// by a blank line, so a twenty-row terminal listed ten files. A
	// QTreeWidget item with an icon measured 38 pixels against a 19-pixel
	// row -- the base style wants the icon plus margins, and the snap to
	// whole rows then takes it to two.
	{
		const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
		// THROUGH A REAL VIEW, because a bare option does not reach the
		// case: with no widget to ask, the base style answers one row for a
		// 16-pixel icon anyway, so an option-only check passes whatever this
		// style does -- the sabotage run said so, reverting the rule and
		// watching the check stay green. What changes is a view's own row,
		// which is the thing the terminal shows.
		QPixmap icon(16, 16);
		icon.fill(Qt::red);
		QTreeWidget tree;
		tree.setAttribute(Qt::WA_DontShowOnScreen);
		tree.setColumnCount(1);
		auto *plain_row = new QTreeWidgetItem(&tree, QStringList{QStringLiteral("plain")});
		auto *iconed = new QTreeWidgetItem(&tree, QStringList{QStringLiteral("iconed")});
		iconed->setIcon(0, QIcon(icon));
		tree.resize(GridMetrics::cells(30, 8));
		tree.show();
		QCoreApplication::processEvents();
		CHECK(tree.visualItemRect(iconed).height() == ch
		      && tree.visualItemRect(plain_row).height() == ch,
		      "an item whose icon sits beside its text is one row tall, the "
		      "icon being a glyph here rather than a picture needing room");

		QStyleOptionViewItem option;
		option.text = QStringLiteral("file");
		option.features = QStyleOptionViewItem::HasDecoration;
		option.decorationPosition = QStyleOptionViewItem::Left;

		// The first exception: an application asking for a decoration
		// TALLER than a row has asked for an avatar, and a style that
		// shrank it would be overruling a request rather than declining to
		// waste a row on a 16-pixel icon.
		option.decorationSize = QSize(4 * cw, 2 * ch);
		const QSize avatar = QApplication::style()->sizeFromContents(
		    QStyle::CT_ItemViewItem, &option, QSize(cw, ch), nullptr);
		CHECK(avatar.height() >= 2 * ch,
		      "while a decoration taller than a row keeps its rows, an "
		      "application that asked for an avatar having asked for it");

		// The second exception is ICON MODE, and it is asserted through a
		// real view rather than through a bare option: with no widget to ask,
		// the base style answers one row for a top decoration as readily as
		// for a side one, so an option-only check would pass whatever this
		// style did. A QListView in IconMode puts the picture above the
		// caption, and one row would leave the caption nowhere.
		QPixmap dot(16, 16);
		dot.fill(Qt::blue);
		QListWidget icons;
		icons.setAttribute(Qt::WA_DontShowOnScreen);
		icons.setViewMode(QListView::IconMode);
		auto *tile = new QListWidgetItem(QIcon(dot), QStringLiteral("name"));
		icons.addItem(tile);
		icons.resize(GridMetrics::cells(20, 6));
		icons.show();
		QCoreApplication::processEvents();
		CHECK(icons.visualItemRect(tile).height() >= 2 * ch,
		      "and an icon-mode tile keeps room for the caption under its "
		      "picture");
	}

	// Qt::ForegroundRole and Qt::BackgroundRole, which reached nothing at all
	// -- and were deferred once as a design question, wrongly. The project had
	// already decided this somewhere else under a different name:
	// CellPaintEngine passes a colour no palette role explains through as the
	// application's own, which is why a QLabel given a red palette comes out
	// red. Measured, in one program: three answers to one question -- the
	// label red, the same red on a model row nothing, and the same row with no
	// delegate installed nothing again.
	{
		QStandardItemModel m;
		auto *red = new QStandardItem(QStringLiteral("red row"));
		red->setForeground(QBrush(QColor(255, 0, 0)));
		auto *blue = new QStandardItem(QStringLiteral("bg row"));
		blue->setBackground(QBrush(QColor(0, 0, 255)));
		m.appendRow(red);
		m.appendRow(blue);
		m.appendRow(new QStandardItem(QStringLiteral("plain row")));

		auto render = [&](QListView &v, CellBuffer &b) {
			v.setModel(&m);
			v.setFrameShape(QFrame::NoFrame);
			show(v, 24, 4);
			render_once(v, b);
		};
		QListView with;
		with.setItemDelegate(new CellItemDelegate(&with));
		CellBuffer wb(26, 5);
		render(with, wb);

		const QPoint red_at = findText(wb, QStringLiteral("red row"));
		const QPoint plain_at = findText(wb, QStringLiteral("plain row"));
		CHECK(red_at.x() >= 0 && plain_at.x() >= 0
		      && wb.at(red_at.x(), red_at.y()).fg == Color::rgb(qRgb(255, 0, 0))
		      && wb.at(plain_at.x(), plain_at.y()).fg.kind() == Color::Default,
		      "Qt::ForegroundRole reaches the cells, and a plain row stays plain");

		// The whole row, not the cells the label happens to occupy. A
		// background role that coloured only the text would pass any check
		// taken at the label's position, and leave a stripe the width of the
		// word on the screen.
		const QPoint bg_at = findText(wb, QStringLiteral("bg row"));
		int coloured = 0;
		if (bg_at.y() >= 0)
			for (int x = 0; x < 24; ++x)
				if (wb.at(x, bg_at.y()).bg == Color::rgb(qRgb(0, 0, 255))) ++coloured;
		CHECK(coloured == 24, "Qt::BackgroundRole fills the row, not the label");

		// The same model with no delegate. GridStyle's own CE_ItemViewItem is
		// the other half of the same question, and it answered differently
		// until it was asked -- so this is the check that says one program
		// gives one answer.
		QListView without;
		CellBuffer ob(26, 5);
		render(without, ob);
		const QPoint bare_red = findText(ob, QStringLiteral("red row"));
		const QPoint bare_bg = findText(ob, QStringLiteral("bg row"));
		CHECK(bare_red.x() >= 0 && bare_bg.y() >= 0
		      && ob.at(bare_red.x(), bare_red.y()).fg
		             == wb.at(red_at.x(), red_at.y()).fg
		      && ob.at(0, bare_bg.y()).bg == Color::rgb(qRgb(0, 0, 255)),
		      "and the style's own path answers the same with no delegate");
	}

	// A header's default SECTION size, which is where an item view's rows and
	// columns come from. GridStyle overrode every other metric that shapes
	// geometry and not these two, so Fusion's answers stood: 30 px for a row
	// on a 19-px grid, and 100 px for a column.
	//
	// Both are asked at a SECOND cell size, and that is the check rather than
	// thoroughness. 100 divides exactly by this machine's 10-px cell, so
	// "the metric is a multiple of cw" is true of the BROKEN metric here and
	// discriminates nothing; the horizontal half was aligned by luck and
	// nothing on this machine could see it. A metric derived from the grid
	// moves when the grid moves, and a constant does not.
	{
		const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
		const auto metric = [](QStyle::PixelMetric m) {
			return QApplication::style()->pixelMetric(m);
		};
		const int v_here = metric(QStyle::PM_HeaderDefaultSectionSizeVertical);
		const int h_here = metric(QStyle::PM_HeaderDefaultSectionSizeHorizontal);
		GridMetrics::set(cw + 3, ch + 5);
		const int v_there = metric(QStyle::PM_HeaderDefaultSectionSizeVertical);
		const int h_there = metric(QStyle::PM_HeaderDefaultSectionSizeHorizontal);
		GridMetrics::set(cw, ch);
		printf("info: header sections are %dx%d px on a %dx%d cell, %dx%d on a %dx%d one\n",
		       h_here, v_here, cw, ch, h_there, v_there, cw + 3, ch + 5);
		CHECK(v_here == ch && v_there == ch + 5,
		      "a header section defaults to exactly one row, at either cell size");
		CHECK(h_here > 0 && h_here % cw == 0 && h_there > 0 && h_there % (cw + 3) == 0,
		      "and to a whole number of columns, at either cell size");
	}

	// What that metric costs on the screen. Nothing here is stated in cells:
	// the default section size is the subject, so setting one -- which every
	// other table in this file does -- would remove it.
	//
	// Measured before the fix, with the vertical header hidden: rows at pixel
	// 0, 30, 60 and 90 landed on buffer rows 1, 3, 4 and 6, a blank line
	// between the first pair and none between the second, and the selected
	// row reversed two buffer rows rather than one.
	{
		QStandardItemModel m(4, 1);
		for (int r = 0; r < 4; ++r)
			m.setItem(r, 0, new QStandardItem(QStringLiteral("row%1").arg(r)));
		m.setHorizontalHeaderLabels({QStringLiteral("Name")});
		QTableView t;
		t.setModel(&m);
		t.setFrameShape(QFrame::NoFrame);
		t.verticalHeader()->hide();
		show(t, 20, 7);
		t.selectRow(1);
		QCoreApplication::processEvents();
		CellBuffer b(22, 8);
		render_once(t, b);
		int y[4];
		for (int r = 0; r < 4; ++r)
			y[r] = findText(b, QStringLiteral("row%1").arg(r)).y();
		printf("info: four default rows land on buffer rows %d %d %d %d\n",
		       y[0], y[1], y[2], y[3]);
		CHECK(y[0] >= 0 && y[1] == y[0] + 1 && y[2] == y[0] + 2 && y[3] == y[0] + 3,
		      "a table's rows land one per buffer row, with none skipped");
		// The pair, and it is not the same assertion twice. A view that
		// reversed nothing at all would satisfy "the highlight does not reach
		// the row below" on its own, which is what a check for the absence
		// alone would be asking.
		int reversed = 0;
		for (int r = 0; r < b.rows(); ++r)
			if (b.at(0, r).attrs & Attr::Reverse) ++reversed;
		printf("info: a selected row reverses %d buffer row(s)\n", reversed);
		CHECK(reversed == 1 && y[1] >= 0 && (b.at(0, y[1]).attrs & Attr::Reverse),
		      "and a selected row's highlight is its own row and no other");
		GridGuard::reset();
	}

	// A heading over its own column. CE_ItemViewItem indents an item's text by
	// a cell and CE_HeaderLabel did not, so measured on a two-column table
	// "Name" began at column 0 with "r0" at column 1 -- every heading one cell
	// left of the data it names, which is the one thing a heading is for.
	{
		QStandardItemModel m(1, 2);
		m.setItem(0, 0, new QStandardItem(QStringLiteral("aaa")));
		m.setItem(0, 1, new QStandardItem(QStringLiteral("bbb")));
		m.setHorizontalHeaderLabels({QStringLiteral("Name"), QStringLiteral("Value")});
		QTableView t;
		t.setModel(&m);
		t.setFrameShape(QFrame::NoFrame);
		t.verticalHeader()->hide();
		show(t, 30, 5);
		CellBuffer b(32, 6);
		render_once(t, b);
		const QPoint first = findText(b, QStringLiteral("Name"));
		const QPoint under_first = findText(b, QStringLiteral("aaa"));
		const QPoint second = findText(b, QStringLiteral("Value"));
		const QPoint under_second = findText(b, QStringLiteral("bbb"));
		printf("info: headings at columns %d and %d over data at %d and %d\n",
		       first.x(), second.x(), under_first.x(), under_second.x());
		CHECK(first.x() >= 0 && under_first.x() >= 0 && first.x() == under_first.x(),
		      "a heading starts in the same column as the data under it");
		// The second column as well, because the first alone is satisfied by a
		// header offset applied once to the whole strip rather than to each
		// section -- and because two columns is what makes it a table.
		CHECK(second.x() > first.x() && under_second.x() >= 0
		      && second.x() == under_second.x(),
		      "and so does the next column's heading, at its own offset");
		GridGuard::reset();
	}

	// AND THE SAME INDENT ON A VERTICAL HEADER, WHERE IT COST THE WHOLE
	// LABEL. The check above hides the vertical header -- `verticalHeader()
	// ->hide()`, two lines into the fixture -- which is why this stood: the
	// heading rule was asserted only in the orientation it was written for.
	//
	// A vertical header names a ROW and that row's data is to the RIGHT, so
	// there is nothing under it to line up with and the indent buys nothing.
	// It costs everything, because Qt sizes a vertical header to exactly fit
	// its widest text: one cell of indent means the text never fits, at any
	// length. Measured 2026-10-20 before the fix -- 'r' drew nothing at all,
	// 'r1' drew one ellipsis, 'a-longer-one' drew 'a-longer-o' and an
	// ellipsis. No application could show row labels.
	//
	// Two lengths, because they failed differently: a label at least two
	// cells wide kept a head and lost its tail, and a one-cell label had no
	// room for even the ellipsis and vanished.
	{
		const auto row_label = [](const QString &lab) {
			QStandardItemModel m(2, 1);
			m.setItem(0, 0, new QStandardItem(QStringLiteral("x")));
			m.setItem(1, 0, new QStandardItem(QStringLiteral("y")));
			m.setHorizontalHeaderLabels({QStringLiteral("col")});
			m.setVerticalHeaderLabels({lab, lab});
			QTableView t;
			t.setModel(&m);
			t.setFrameShape(QFrame::NoFrame);
			show(t, 30, 5);
			CellBuffer b(32, 6);
			render_once(t, b);
			const QPoint at = findText(b, lab);
			GridGuard::reset();
			return at;
		};
		const QPoint wide = row_label(QStringLiteral("r1"));
		const QPoint narrow = row_label(QStringLiteral("r"));
		printf("info: a two-cell row label is at column %d, a one-cell one"
		       " at %d\n", wide.x(), narrow.x());
		CHECK(wide.x() >= 0,
		      "a table's row labels are drawn in full, the heading indent"
		      " being for a column of data below and a row having none");
		CHECK(narrow.x() >= 0,
		      "and a one-cell row label is drawn rather than vanishing, which"
		      " is the length that had no room even for an ellipsis");
	}

	// The CURRENT item, which was drawn nowhere at all: measured with a full
	// to_snapshot() so a colour-only difference could not hide, moving it
	// through a three-item list changed ZERO cells. State_HasFocus is never
	// set here (project.md F4) -- measured on every item of both frames -- so
	// the mark is the router-owned focus and the view's own currentIndex,
	// and it is an underline because reverse already means selected.
	//
	// NoSelection throughout, deliberately. It is the mode where the current
	// item is the ONLY thing an arrow key changes, and it keeps the
	// selection's reverse out of a picture that is about a different mark.
	{
		QStandardItemModel m;
		for (int i = 0; i < 3; ++i)
			m.appendRow(new QStandardItem(QStringLiteral("item%1").arg(i)));
		// Both paths, because they write into the same cells: the style's own
		// CE_ItemViewItem fills the item, and CellItemDelegate writes the
		// label over the middle of that fill.
		const auto render = [&](bool with_delegate, int current, bool focused,
		                        CellBuffer &b) {
			QListView v;
			v.setModel(&m);
			v.setFrameShape(QFrame::NoFrame);
			v.setSelectionMode(QAbstractItemView::NoSelection);
			if (with_delegate) v.setItemDelegate(new CellItemDelegate(&v));
			show(v, 20, 5);
			v.setCurrentIndex(m.index(current, 0));
			QCoreApplication::processEvents();
			Qtty::set_focus_widget(focused ? &v : nullptr);
			render_once(v, b);
			Qtty::set_focus_widget(nullptr);
		};
		CellBuffer at_first(22, 6), at_second(22, 6), keyless(22, 6), through_delegate(22, 6);
		render(false, 0, true, at_first);
		render(false, 1, true, at_second);
		render(false, 1, false, keyless);
		render(true, 1, true, through_delegate);

		const int y0 = findText(at_first, QStringLiteral("item0")).y();
		const int y1 = findText(at_first, QStringLiteral("item1")).y();
		const auto marked = [](const CellBuffer &b, int row) {
			int n = 0;
			if (row < 0) return -1;
			for (int x = 0; x < b.cols(); ++x)
				if (b.at(x, row).attrs & Attr::Underline) ++n;
			return n;
		};
		printf("info: the current item marks %d cells of its own row and %d of its neighbour\n",
		       marked(at_second, y1), marked(at_second, y0));
		CHECK(y0 >= 0 && y1 == y0 + 1
		      && marked(at_first, y0) > 0 && marked(at_first, y1) == 0
		      && marked(at_second, y1) > 0 && marked(at_second, y0) == 0,
		      "the current item is marked, and the mark moves with it");
		// Drawing nothing satisfies half of that by itself, so the frames have
		// to differ AND the row that moved has to still be on the screen.
		CHECK(at_second.diff_cells(at_first) > 0
		      && findText(at_second, QStringLiteral("item1")).y() == y1,
		      "moving the current item changes cells, and the item is still drawn");
		// The other direction. A view without the keys marks nothing -- and
		// still draws its items, which is what says the absence is a decision
		// rather than an empty frame.
		CHECK(marked(keyless, y0) == 0 && marked(keyless, y1) == 0
		      && findText(keyless, QStringLiteral("item1")).y() == y1,
		      "a view that does not own the keys marks no item, and still draws them");
		// The two paths agreeing, cell for cell. A mark on the padding and not
		// on the word is exactly the shape the disabled-item fault had, and it
		// is what a check taken at the label alone cannot see.
		const QPoint label = findText(through_delegate, QStringLiteral("item1"));
		CHECK(label.x() > 0
		      && (through_delegate.at(label.x(), label.y()).attrs & Attr::Underline)
		      && (through_delegate.at(label.x() - 1, label.y()).attrs & Attr::Underline),
		      "and the delegate's label carries the mark the style's fill does");
		GridGuard::reset();
	}

	// ---- Qt's alternating-row switch, which reached no cell (8.261) ------
	//
	// setAlternatingRowColors(true) is the standard way to ask an item view
	// for banded rows, and it produced nothing here. The band is
	// QStyleOptionViewItem::Alternate, a FEATURE the view sets on every other
	// row, and QCommonStyle reads it in PE_PanelItemViewRow -- GridStyle
	// answers both that primitive and CE_ItemViewItem itself and neither
	// looked at it, so all four rows came out the ordinary ground. Measured
	// again before this section was written, on all three view classes, with
	// and without CellItemDelegate.
	//
	// WHICH ELEMENT EACH CLASS REACHES, measured with a tracing style over
	// GridStyle rather than read off Qt's source: QListView, QTableView and
	// QTreeView each draw PE_PanelItemViewRow themselves, before any delegate
	// runs, and each then reaches CE_ItemViewItem -- via the default
	// delegate, and via CellItemDelegate, which hands the frame back to the
	// style. So the split is not per view class. It is per DELEGATE: an
	// application's own painter never reaches CE_ItemViewItem, and the row
	// panel is the only site it passes through. Both are written, from one
	// rule, and OwnPaintDelegate above is the fixture that tells them apart.
	{
		const CellTheme saved_theme = theme();
		set_theme(CellTheme::from_palette(QGuiApplication::palette()));
		const Color base_ground = theme().background(QPalette::Base);
		const Color band_ground = theme().background(QPalette::AlternateBase);
		printf("info: under from_palette() Base is #%06x/%d and AlternateBase"
		       " #%06x/%d\n",
		       base_ground.value() & 0xffffffu, base_ground.authored_ansi16(),
		       band_ground.value() & 0xffffffu, band_ground.authored_ansi16());
		// THE PARTITION, before a cell is read. background(AlternateBase)
		// answers the window ground wherever the palette separates Window
		// from Base and the palette's own alternate ground where it does not
		// (8.256) -- so on a palette that named one colour for all three,
		// every check below would agree with itself and discriminate
		// nothing.
		CHECK(base_ground.kind() != Color::Default
		      && band_ground.kind() != Color::Default
		      && base_ground != band_ground,
		      "the theme this section renders through names an alternate "
		      "ground and an ordinary one, and they differ");

		QStandardItemModel model(4, 1);
		for (int i = 0; i < 4; ++i)
			model.setItem(i, 0, new QStandardItem(QStringLiteral("row%1").arg(i)));

		const auto render_view = [&](QAbstractItemView &v, bool alternate,
		                             CellBuffer &into) {
			v.setModel(&model);
			v.setAlternatingRowColors(alternate);
			v.setFrameShape(QFrame::NoFrame);
			if (auto *t = qobject_cast<QTableView *>(&v)) {
				t->horizontalHeader()->hide();
				t->verticalHeader()->hide();
			}
			if (auto *t = qobject_cast<QTreeView *>(&v)) {
				t->setHeaderHidden(true);
				t->setRootIsDecorated(false);
			}
			show(v, into.cols(), into.rows());
			render_once(v, into);
		};
		// The RELATIONSHIP the switch exists to produce: a row differs from
		// its neighbour and agrees with the row two away. A literal would say
		// which shade row 1 is, and what is wrong when this fails is not the
		// shade -- it is that row 1 is the same cell as row 0.
		const auto banded = [](const CellBuffer &b) {
			return b.at(0, 0).bg != b.at(0, 1).bg
			    && b.at(0, 2).bg != b.at(0, 3).bg
			    && b.at(0, 0).bg == b.at(0, 2).bg
			    && b.at(0, 1).bg == b.at(0, 3).bg;
		};

		CellBuffer list_b(12, 4);
		{ QListView v; render_view(v, true, list_b); }
		CHECK(banded(list_b),
		      "setAlternatingRowColors() bands a QListView: a row differs "
		      "from its neighbour and agrees with the row two away");
		// The whole row, not the cells the label occupies. A band drawn only
		// under the text is a stripe the width of the word, which is exactly
		// the fault Qt::BackgroundRole had before it filled.
		int across = 0;
		for (int x = 0; x < list_b.cols(); ++x)
			if (list_b.at(x, 1).bg == band_ground) ++across;
		CHECK(across == list_b.cols(),
		      "and the band is the whole row rather than a stripe the width "
		      "of the label");

		// The other two classes, because one fix that leaves the others
		// blind is the thing this section was written against.
		CellBuffer tree_b(12, 4), table_b(12, 4);
		{ QTreeView v;  render_view(v, true, tree_b); }
		{ QTableView v; render_view(v, true, table_b); }
		CHECK(banded(tree_b) && banded(table_b),
		      "and a QTreeView and a QTableView band the same way");

		// CellItemDelegate, which hands the frame back to CE_ItemViewItem and
		// then writes its label over it. The label must not punch the band
		// out from under itself, which is what a text write carrying its own
		// ground would do.
		CellBuffer delegated(12, 4);
		{
			QListView v;
			v.setItemDelegate(new CellItemDelegate(&v));
			render_view(v, true, delegated);
		}
		const QPoint label = findText(delegated, QStringLiteral("row1"));
		CHECK(banded(delegated) && label.y() == 1
		      && delegated.at(label.x(), 1).bg == band_ground,
		      "CellItemDelegate keeps the band, under its label as well as "
		      "beside it");

		// THE OTHER PATH. OwnPaintDelegate reaches the style at no point, so
		// CE_ItemViewItem never runs and the row panel the view draws is the
		// only thing that can have banded this. Without it the second site
		// would be untested and an application's own painter would get no
		// band at all.
		CellBuffer own_b(12, 4);
		{
			QListView v;
			v.setItemDelegate(new OwnPaintDelegate(&v));
			render_view(v, true, own_b);
		}
		CHECK(banded(own_b),
		      "and a delegate that never calls the style is banded too, by "
		      "the row panel the view draws itself");

		// THE CONTROL. Without it a fix that bands unconditionally passes
		// every check above.
		CellBuffer off_b(12, 4);
		{ QListView v; render_view(v, false, off_b); }
		bool all_base = true;
		for (int y = 0; y < off_b.rows(); ++y)
			for (int x = 0; x < off_b.cols(); ++x)
				if (off_b.at(x, y).bg != base_ground) all_base = false;
		CHECK(all_base,
		      "with alternating row colours off every row is the ordinary "
		      "ground, so the band is the switch and not the view");

		// PRECEDENCE, and it is the half that makes a banded view usable. A
		// selection here is Attr::Reverse rather than a colour, so banding a
		// selected row would reverse the BAND -- the odd rows of a selection
		// coming out a different colour from the even ones. Selection wins,
		// which is QCommonStyle's precedence too, and the assertion is that
		// a selected odd row is the SAME CELL as a selected even one.
		const auto select = [&](int row, CellBuffer &into) {
			QListView v;
			render_view(v, true, into);
			v.setCurrentIndex(model.index(row, 0));
			QCoreApplication::processEvents();
			render_once(v, into);
		};
		CellBuffer sel0(12, 4), sel1(12, 4);
		select(0, sel0);
		select(1, sel1);
		CHECK(sel0.at(0, 0).bg == sel1.at(0, 1).bg
		      && (sel0.at(0, 0).attrs & Attr::Reverse)
		      && (sel1.at(0, 1).attrs & Attr::Reverse),
		      "a selected row is the same cell on an odd row as on an even "
		      "one: the selection wins over the band, so a reverse never "
		      "lands on it");
		// And the rows around it are still banded, or the line above would
		// be satisfied by a fix that simply stopped banding.
		CHECK(sel1.at(0, 3).bg == band_ground && sel1.at(0, 2).bg == base_ground,
		      "and the rows the selection did not touch are banded still");

		// The CURRENT item keeps its band, because its mark is an attribute
		// and an underline composes with a ground rather than replacing it.
		// This is the case CE_ItemViewItem's own fill would have eaten: that
		// fill REPLACES a cell whenever the item carries any attribute at
		// all, so without the band reaching it the current row would be a
		// hole in the stripe.
		CellBuffer current_b(12, 4);
		{
			QListView v;
			v.setSelectionMode(QAbstractItemView::NoSelection);
			render_view(v, true, current_b);
			v.setCurrentIndex(model.index(1, 0));
			QCoreApplication::processEvents();
			Qtty::set_focus_widget(&v);
			render_once(v, current_b);
			Qtty::set_focus_widget(nullptr);
		}
		CHECK(current_b.at(0, 1).bg == band_ground
		      && (current_b.at(0, 1).attrs & Attr::Underline)
		      && !(current_b.at(0, 1).attrs & Attr::Reverse),
		      "the current item keeps its band and is underlined over it");

		// A colour the MODEL named wins over the band. The palette's
		// alternate ground is a default and the model's colour is a choice,
		// and reversing the two would make an application's own row colour
		// disappear on every other row.
		CellBuffer chosen(12, 4);
		{
			model.item(1, 0)->setBackground(QColor(0, 0, 255));
			QListView v;
			render_view(v, true, chosen);
			model.item(1, 0)->setBackground(QBrush());
		}
		CHECK(chosen.at(0, 1).bg == Color::rgb(qRgb(0, 0, 255))
		      && chosen.at(0, 3).bg == band_ground,
		      "a background the model named wins over the band, and the next "
		      "alternate row still carries it");

		// THE SIXTEEN-COLOUR TIER, which is what the role table was authored
		// for: AlternateBase is index 8, "the only index that reads as
		// slightly off the ground rather than as a second foreground", and
		// this is the first time a real fill has carried it to a cell. Body
		// text is 7, and 7 on 8 clears the section 6 contrast minimum -- the
		// comment beside index 7 says it clears "0 and 4, which are the only
		// two backgrounds this table produces", and 8 is now a third.
		printf("info: at Ansi16 the rows read %d and %d, with %d contrast"
		       " violations\n",
		       list_b.at(0, 0).bg.to_ansi16(), list_b.at(0, 1).bg.to_ansi16(),
		       contrast_violations(list_b, Capabilities::Ansi16));
		CHECK(list_b.at(0, 0).bg.to_ansi16() == 0
		      && list_b.at(0, 1).bg.to_ansi16() == 8
		      && contrast_violations(list_b, Capabilities::Ansi16) == 0,
		      "at sixteen colours the band is the authored 8 against the "
		      "ground's 0, and every glyph on it still clears the contrast "
		      "minimum");

		// THE LIMIT, pinned so that nobody reads the checks above as saying
		// more than they do. terminal_default() names no colour for any
		// surface role, so it names none for this one either and a banded row
		// is the terminal's own ground -- exactly as a selected row is the
		// terminal's own ground plus a reverse. The band is a colour, and the
		// default theme's whole contract is that it chooses none.
		set_theme(CellTheme::terminal_default());
		CellBuffer bare(12, 4);
		{ QListView v; render_view(v, true, bare); }
		CHECK(bare.at(0, 0).bg.kind() == Color::Default
		      && bare.at(0, 1).bg.kind() == Color::Default,
		      "under the default theme a banded row is still the terminal's "
		      "own ground, because that theme names no colour to band with");

		set_theme(saved_theme);
		GridGuard::reset();
	}


	// A table's grid must not eat its labels' own spaces. Qt draws the grid
	// itself, after the items, with QPainter::drawLine, and
	// CellPaintEngine::line() wrote a rule into any cell whose glyph was a
	// space -- which a label's own spaces are. So "a label far wider than its
	// column" rendered with a rule in place of every gap between its words.
	//
	// A rule that meets content is not drawn at all now, which is this tree's
	// answer for chrome a cell grid cannot represent. Asserted as a
	// DIFFERENCE: the label's cells must be identical with the grid on and
	// off, which is what says the grid changed nothing about the text. A
	// check on the text alone would pass against a table that failed to
	// render its label at all.
	{
		const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
		QStandardItemModel m(2, 2);
		const QString wide = QStringLiteral("a label far wider than its column");
		m.setItem(0, 0, new QStandardItem(wide));
		m.setItem(0, 1, new QStandardItem(QStringLiteral("two words")));
		m.setItem(1, 0, new QStandardItem(QStringLiteral("mid")));
		m.setItem(1, 1, new QStandardItem(QStringLiteral("x")));

		auto render = [&](bool grid, CellBuffer &b) {
			auto *v = new QTableView;
			v->setModel(&m);
			v->setShowGrid(grid);
			v->setItemDelegate(new CellItemDelegate(v));
			v->horizontalHeader()->setFixedHeight(ch);
			v->horizontalHeader()->setDefaultSectionSize(14 * cw);
			v->verticalHeader()->setFixedWidth(2 * cw);
			v->verticalHeader()->setDefaultSectionSize(ch);
			v->setFrameShape(QFrame::NoFrame);
			show(*v, 32, 4);
			render_once(*v, b);
			delete v;
		};
		CellBuffer on(34, 5), off(34, 5);
		render(true, on);
		render(false, off);

		const QPoint at = findText(off, QStringLiteral("two words"));
		bool same = at.x() >= 0;
		for (int x = 0; same && x < 28; ++x)
			same = on.at(x, at.y()).ch == off.at(x, at.y()).ch;
		CHECK(same, "a table's grid leaves its labels' own spaces alone");
	}
	// AND ONE OCCUPIED CELL DROPS THE WHOLE RULE, not the cell it met. The
	// table check above covers a horizontal rule meeting a label; this is the
	// other axis and the sharper half of the rule, because a custom widget's
	// divider is usually vertical and usually crosses one label out of
	// several.
	//
	// Measured: a vertical rule over three rows, one of which holds text, is
	// abandoned entirely -- the two blank rows get no glyph either.
	// `clear_run` tests the whole run and answers false for any non-blank
	// cell in it, so the rule is dropped wholesale rather than clipped. That
	// is deliberate: a rule broken into fragments around a word is a worse
	// picture than no rule, and the reason the rule exists at all is that a
	// label far wider than its column came out with a box-drawing glyph in
	// place of every space.
	{
		const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
		const auto draw = [cw, ch](bool with_text) {
			CellBuffer b(14, 4);
			if (with_text) b.text(0, 1, QStringLiteral("a label here"));
			Qtty::CellPaintDevice d(b);
			QPainter p(&d);
			p.setPen(QPen(Qt::black, 1));
			p.drawLine(QPointF(3 * cw + cw / 2.0, 0),
			           QPointF(3 * cw + cw / 2.0, 3 * ch));
			p.end();
			QString column;
			for (int y = 0; y < 3; ++y) column += b.at(3, y).ch;
			return QPair<QString, QString>(column, b.to_text());
		};
		const QPair<QString, QString> bare = draw(false);
		const QPair<QString, QString> crossed = draw(true);
		CHECK(bare.first == QStringLiteral("│││"),
		      "a vertical rule over blank cells draws down every one of "
		      "them, which is what says the drop below is the rule and not "
		      "a rule that never drew");
		CHECK(!crossed.first.contains(QStringLiteral("│"))
		          && crossed.second.contains(QStringLiteral("a label here")),
		      "while a single occupied cell anywhere along it drops the "
		      "WHOLE rule, blank rows included, and leaves the label it met "
		      "untouched");
	}


	// The property that matters is the AGREEMENT, and it needs both selections
	// in one frame: a text selection and an item view's must be the same
	// thing, because they are the same thing to whoever is looking at the
	// screen. Checked separately, either side could drift and both checks
	// would stay green.
	{
		QWidget host;
		auto *v = new QVBoxLayout(&host);
		v->setContentsMargins(0, 0, 0, 0);
		v->setSpacing(0);
		auto *le = new QLineEdit(QStringLiteral("hello world"), &host);
		le->setFrame(false);
		le->setFixedHeight(GridMetrics::ch());
		v->addWidget(le);
		auto *list = new QListWidget(&host);
		list->addItem(QStringLiteral("row one"));
		list->setItemDelegate(new CellItemDelegate(list));
		list->setFrameShape(QFrame::NoFrame);
		list->setFixedHeight(GridMetrics::ch());
		v->addWidget(list);
		show(host, 24, 2);
		le->setSelection(0, 5);
		list->setCurrentRow(0);
		QCoreApplication::processEvents();
		CellBuffer b(26, 3);
		render_once(host, b);
		const QPoint text_sel = findText(b, QStringLiteral("hello"));
		const QPoint item_sel = findText(b, QStringLiteral("row one"));
		const bool same = text_sel.x() >= 0 && item_sel.x() >= 0
		    && b.at(text_sel.x(), text_sel.y()).attrs
		           == b.at(item_sel.x(), item_sel.y()).attrs
		    && b.at(text_sel.x(), text_sel.y()).bg
		           == b.at(item_sel.x(), item_sel.y()).bg;
		CHECK(same && (b.at(text_sel.x(), text_sel.y()).attrs & Attr::Reverse),
		      "a text selection and an item view's are the same thing");
	}


	// Qt's standard iconography, and what a glyph table would and would not
	// reach. Recorded as two results because it was recorded as one cause and
	// is not: the message box severity icon and a dock widget's title buttons
	// fail for different reasons.
	//
	// GridStyle::standardIcon() IS consulted for both -- measured, 28 calls
	// across the suite -- and returning an icon that paints a glyph changes
	// neither, because Qt rasterises an icon to a QPixmap before the style
	// draws it. The severity icon arrives at drawItemPixmap() as 48x48 pixels
	// with no identity left; the dock buttons arrive as a 0x0 pixmap, which is
	// no icon area at all and no iconography decision can fill it.
	{
		QMessageBox mb;
		mb.setIcon(QMessageBox::Warning);
		mb.setText(QStringLiteral("The file has been modified."));
		mb.setStandardButtons(QMessageBox::Ok);
		mb.setAttribute(Qt::WA_DontShowOnScreen);
		mb.resize(GridMetrics::cells(40, 6));
		mb.show();
		QCoreApplication::processEvents();
		CellBuffer b(42, 7);
		QVector<CellImage> placements;
		render_once(mb, b, &placements);
		CHECK(placements.size() == 1 && placements[0].cell_rect.width() >= 2
		      && placements[0].cell_rect.height() >= 2,
		      "a message box's severity icon is a picture, not a glyph");
		// And that the picture costs a whole number of rows. PM_MessageBoxIconSize
		// was the one metric in GridStyle's switch that still answered Fusion's
		// pixels -- 48, which is 2.53 rows -- so the dialog asked for 3.5 cells
		// and the half was unusable. Two rows exactly keeps it a picture and
		// makes the dialog 3.0.
		// DECOMPOSED RATHER THAN TOTALLED, because a height that is not a
		// whole number of rows is a sum and the question is which term is
		// fractional. Printed on every run, since the answer differs by Qt
		// version and a total alone cannot say why.
		int icon_h = 0;
		{
			QLayout *lay = mb.layout();
			const QMargins m = lay ? lay->contentsMargins() : QMargins();
			printf("info: the message box's sizeHint is %d px, %.2f rows of"
			       " %d -- margins %d/%d, spacing %d",
			       mb.sizeHint().height(),
			       double(mb.sizeHint().height()) / GridMetrics::ch(),
			       GridMetrics::ch(), m.top(), m.bottom(),
			       lay ? lay->spacing() : -1);
			if (lay)
				for (int i = 0; i < lay->count(); ++i)
					if (QWidget *w = lay->itemAt(i)->widget()) {
						printf(", %s %d", w->metaObject()->className(),
						       w->sizeHint().height());
						if (!icon_h) icon_h = w->sizeHint().height();
					}
			printf("\n");
		}
		// AND THE ICON COMES BACK THE SIZE THE STYLE ASKED FOR, which is
		// the precondition the height depends on and which Qt's own icons
		// did not meet. A QIcon never scales PAST its largest available
		// pixmap: SP_MessageBoxWarning offers 32x32 and nothing else on
		// Qt 5, so the metric's two rows came back as 1.68 and the dialog
		// was 51 px -- 2.68 rows. 8.466 had to step this check over there.
		//
		// GridStyle::standardIcon() renders on its own engine since 8.475,
		// so the size is now the style's to answer on both versions and
		// the step-over is gone. Asserted as the RELATIONSHIP -- the icon
		// is the size that was asked for -- rather than as 38, which is
		// this fixture's arithmetic rather than the rule.
		const int asked_icon = mb.style()->pixelMetric(
		    QStyle::PM_MessageBoxIconSize, nullptr, &mb);
		CHECK(icon_h == asked_icon,
		      "a message box's severity icon arrives the size the style"
		      " asked for, rather than capped at the largest pixmap Qt"
		      " happened to have");
		CHECK(mb.sizeHint().height() % GridMetrics::ch() == 0,
		      "and the dialog it sits in is a whole number of rows tall");

		// AND THE PLACED PIXMAP CAN BE NAMED, which is what the recorded
		// decision was waiting on. Qt rasterises a QIcon before a style
		// draws it, so a severity icon reached drawItemPixmap() as pixels
		// with no identity left -- and section 0b's iconography row is
		// blocked on exactly that, because a glyph cannot travel inside a
		// QIcon to a cell renderer.
		//
		// The mint point is not standardIcon(), which 8.466 measured: one
		// QIcon caches its own pixmap, so asking it twice gives one
		// identity, but a second standardIcon() call re-renders to another,
		// a different size gives a third, and what the message box placed
		// matched none of them. It had to be inside the icon, in a
		// QIconEngine -- the object QIcon asks once per size, mode and
		// state and then caches, so every pixmap that escapes passes
		// through it exactly once. 8.475 put it there.
		//
		// Those raw facts are UNCHANGED and are still printed: two engines
		// still render two pixmaps with two keys. What changed is that the
		// keys no longer have to agree, because each one is noted as it
		// leaves -- so identity is a lookup rather than a coincidence.
		QStyle *st = mb.style();
		const QIcon i1 = st->standardIcon(QStyle::SP_MessageBoxWarning, nullptr, &mb);
		const QIcon i2 = st->standardIcon(QStyle::SP_MessageBoxWarning, nullptr, &mb);
		const quint64 k1 = quint64(i1.pixmap(48, 48).cacheKey());
		const quint64 k1_again = quint64(i1.pixmap(48, 48).cacheKey());
		const quint64 k2 = quint64(i2.pixmap(48, 48).cacheKey());
		const quint64 placed = placements.isEmpty() ? 0 : placements[0].key;
		printf("info: standard icon keys -- one icon asked twice %s, a second"
		       " icon %s the first; the placed pixmap resolves to %d and a"
		       " hand-made one to %d\n",
		       k1 == k1_again ? "agrees" : "DISAGREES",
		       k2 == k1 ? "MATCHES" : "differs from",
		       standard_icon_of(placed),
		       standard_icon_of(quint64(QPixmap(4, 4).cacheKey())));
		CHECK(!placements.isEmpty()
		      && standard_icon_of(placed)
		         == int(QStyle::SP_MessageBoxWarning)
		      && standard_icon_of(k1) == int(QStyle::SP_MessageBoxWarning)
		      && standard_icon_of(k2) == int(QStyle::SP_MessageBoxWarning),
		      "the pixmap a message box places can be named as the standard"
		      " icon it came from, which is what a glyph would need to"
		      " travel on");
		// THE CONTROL, and without it a registry that answered the same
		// value for everything would satisfy the check above. A pixmap this
		// library never minted has no identity to find, and must say so
		// rather than be claimed.
		CHECK(standard_icon_of(quint64(QPixmap(4, 4).cacheKey())) == -1
		      && standard_icon_of(0) == -1,
		      "and a pixmap this library did not mint resolves to nothing,"
		      " so the registry names what it made rather than everything");
		// AND A NULL STANDARD ICON STAYS NULL, which wrapping one broke.
		// QIcon::isNull() asks the ENGINE, so an engine answering for a base
		// icon with nothing in it makes an absent icon look present --
		// measured 2026-10-21 while 8.475 was being written, 11 of the 81
		// StandardPixmap values are null in Fusion and every one came back
		// non-null with a blank 38x38 pixmap behind it. A widget asking
		// isNull() to decide whether to show an icon then reserves cells for
		// nothing, and the placement path's alpha scan stops the blank
		// picture reaching a terminal -- so the symptom is spent space
		// rather than ink, which is the kind that goes unnoticed.
		//
		// Asked as the RELATIONSHIP against the base style over every value
		// the enum names, rather than against a list of the ones that are
		// null: which values a style has icons for is the style's business
		// and differs by version, 11 on Qt 6 and 10 on Qt 5.
		{
			QStyle *plain = QStyleFactory::create(QStringLiteral("Fusion"));
			const QMetaEnum sp =
			    QMetaEnum::fromType<QStyle::StandardPixmap>();
			int differ = 0, nulls = 0;
			for (int i = 0; i < sp.keyCount(); ++i) {
				const auto v = QStyle::StandardPixmap(sp.value(i));
				const bool b = !plain || plain->standardIcon(v).isNull();
				const bool g =
				    QApplication::style()->standardIcon(v).isNull();
				if (b) ++nulls;
				if (b != g) ++differ;
			}
			delete plain;
			printf("info: %d of %d standard pixmaps are null in the base"
			       " style, and %d disagree through this one\n",
			       nulls, sp.keyCount(), differ);
			// `nulls > 0` is the half that stops this passing vacuously: a
			// style with an icon for everything would satisfy "none
			// disagree" while asking nothing.
			CHECK(nulls > 0 && differ == 0,
			      "a standard icon the base style has none of stays null"
			      " through this one, rather than becoming a blank picture"
			      " that costs cells");
		}

		// The message box is put away before the rest of this block runs.
		// It is a MODAL, so while it is up QApplication::activeModalWidget()
		// names it -- and that is what InputRouter::input_scope() reads, so a
		// routing check placed after this would deliver into a dialog nobody
		// in its own block had opened. Nothing here does today, and the
		// checks below still pass with it hidden, which is why this is a fix
		// rather than a change.
		//
		// The rule this file has now been bitten by twice: a fixture that
		// shows a MODAL owns it for the whole block unless it takes it down,
		// because a modal is global state with a router reading it.
		mb.hide();
		QCoreApplication::processEvents();
		QMainWindow win;
		win.setAttribute(Qt::WA_DontShowOnScreen);
		auto *dock = new QDockWidget(QStringLiteral("Panel"), &win);
		dock->setWidget(new QLabel(QStringLiteral("body")));
		win.addDockWidget(Qt::LeftDockWidgetArea, dock);
		win.resize(GridMetrics::cells(30, 8));
		win.show();
		QCoreApplication::processEvents();
		CellBuffer db(32, 9);
		QVector<CellImage> dp;
		render_once(win, db, &dp);
		// This used to assert "[][]", and it was right to: two identical empty
		// brackets were what a close and a float rendered as, and the note here
		// said the check would go red the day somebody fixed its half. It did.
		//
		// The fix was not iconography. Both buttons carry Qt's own object
		// names, so the style can say which is which without any icon
		// identity at all -- read from the widget, exactly as the arrowType
		// case is. What was actually missing was room: Qt sizes these in
		// pixels at not quite two cells each, and two cells hold "[]" and
		// nothing else, so the whole budget went on chrome.
		const QString title = db.to_text();
		const int close = title.indexOf(QStringLiteral("✕"));
		const int flt   = title.indexOf(QStringLiteral("↗"));
		CHECK(close >= 0 && flt >= 0 && close != flt && dp.isEmpty(),
		      "a dock widget's close and float buttons are told apart");
		// And the rule that made room for them, which is the horizontal form
		// of one the rendering side already states: chrome goes where chrome
		// fits. Below three cells the brackets are dropped and the content
		// keeps the cells -- so no empty pair survives anywhere in the frame.
		CHECK(!title.contains(QStringLiteral("[]")),
		      "a tool button too narrow to bracket spends its cells on content");
		// AND "TOO NARROW" IS ABOUT THE LABEL, NOT A CELL COUNT, which the
		// rule's own words said and its test did not: `c.width() >= 3`
		// brackets at exactly three cells, which leaves one, and a
		// two-character label elides into it as a bare ellipsis. Measured
		// 2026-10-20 -- `Hi` at two cells and `[...]` at THREE, one more
		// cell carrying strictly less, which is the one thing a width rule
		// must never do.
		//
		// Paired, because a fix that simply never bracketed would satisfy
		// the first of these: a one-character label DOES survive inside the
		// brackets at three cells and must keep them.
		{
			const auto at_cells = [](const QString &text, int cells) {
				QWidget host;
				host.setAttribute(Qt::WA_DontShowOnScreen);
				auto *tb = new QToolButton(&host);
				tb->setText(text);
				tb->setGeometry(0, 0, cells * GridMetrics::cw(),
				                GridMetrics::ch());
				show(host, cells, 1);
				CellBuffer b(cells, 1);
				render_once(host, b);
				GridGuard::reset();
				return b.to_text().split(QLatin1Char('\n')).value(0);
			};
			const QString two = at_cells(QStringLiteral("Hi"), 3);
			const QString one = at_cells(QStringLiteral("H"), 3);
			printf("info: at three cells a two-letter tool button reads"
			       " '%s' and a one-letter one '%s'\n",
			       qPrintable(two), qPrintable(one));
			CHECK(two.contains(QStringLiteral("Hi")),
			      "a tool button whose brackets would leave nothing but an"
			      " ellipsis drops them and shows the label");
			CHECK(one.contains(QStringLiteral("[H]")),
			      "while a label that does survive inside them keeps its"
			      " brackets at the same width");
		}
		// A QMainWindow's dock layout puts three widgets off the grid, and
		// they are Qt's own rather than this suite's to place -- the same
		// category section 7.8 exempts by principle. Reset so the count this
		// block leaves behind is not attributed to whatever runs next.
		GridGuard::reset();
	}


	// A one-row QLineEdit is bracketed, like the combo box and the spin box.
	// The principle was already stated where those two were decided: the
	// control has to be visibly a control, and at one row a frame cannot say
	// so -- draw_box() needs two rows and silently draws nothing below that.
	//
	// The cost this was deferred over was an artefact of the first attempt.
	// Bracketing every PE_PanelLineEdit gave an editable combo and a spin box
	// a SECOND closing bracket inside their own, because each contains a
	// QLineEdit reaching the same primitive. QLineEdit::hasFrame() separates
	// them with no class list and no parent test: a plain edit answers true,
	// and the two composite controls answer false because they draw the
	// boundary themselves. An application that calls setFrame(false) answers
	// false too, and is obeyed.
	{
		const int ch = GridMetrics::ch();
		QWidget d;
		auto *v = new QVBoxLayout(&d);
		v->setContentsMargins(0, 0, 0, 0);
		v->setSpacing(0);
		auto *le = new QLineEdit(QStringLiteral("plain edit"), &d);
		le->setFixedHeight(ch);
		v->addWidget(le);
		auto *ec = new QComboBox(&d);
		ec->setEditable(true);
		ec->addItem(QStringLiteral("editable combo"));
		ec->setFixedHeight(ch);
		v->addWidget(ec);
		auto *sb = new QSpinBox(&d);
		sb->setValue(42);
		sb->setFixedHeight(ch);
		v->addWidget(sb);
		auto *nf = new QLineEdit(QStringLiteral("no frame"), &d);
		nf->setFrame(false);
		nf->setFixedHeight(ch);
		v->addWidget(nf);
		show(d, 30, 4);
		CellBuffer b(32, 5);
		render_once(d, b);
		auto row = [&](int y) {
			return b.to_text().section(QLatin1Char('\n'), y, y).trimmed();
		};
		CHECK(row(0).startsWith(QLatin1Char('[')) && row(0).endsWith(QLatin1Char(']')),
		      "a one-row line edit is bracketed, as the combo and spin box are");
		// One closing bracket, not two. Counting is what discriminates: a
		// check that the row merely ENDS in ']' passes against the double.
		CHECK(row(1).count(QLatin1Char(']')) == 1
		      && row(2).count(QLatin1Char(']')) == 1,
		      "and a combo's and spin box's own edit does not add a second");
		// Honest about what this one can prove: it cannot fail against this
		// code. Qt skips PE_PanelLineEdit entirely for an unframed edit, so
		// the primitive never runs and the gate is never asked -- confirmed
		// by sabotage, which reddened the check above and left this one
		// green. It stays because the PROPERTY is worth holding: an
		// application that asks for no frame must not be given one, whichever
		// layer keeps that promise.
		CHECK(!row(3).contains(QLatin1Char('[')),
		      "and setFrame(false) is obeyed, so a bare field stays bare");

		// EVERY CELL A CHECK BOX INKS IS A CELL A CLICK REACHES, which
		// is the consequence behind a measurement that looks alarming and
		// is not. `SE_CheckBoxClickRect` is off the grid -- 62 pixels on a
		// ten-pixel cell, and the radio's 63 -- because QCommonStyle
		// compounds this style's three-cell indicator with
		// PM_CheckBoxLabelSpacing and the focus margins, which answer in
		// Fusion's pixels. So the live band ends part-way through a cell.
		//
		// The question that matters is not whether the number divides but
		// whether it stops short of anything drawn, and it does not: the
		// cells it excludes are blank ones past the label. The two are
		// derived separately -- this style draws CE_CheckBox itself and
		// QAbstractButton tests the press against that rect -- which is
		// what makes their agreement worth asserting rather than assuming.
		//
		// The suite_grid sweep pins the six off-grid rects; this is why
		// they are pinned rather than refused.
		//
		// HONEST ABOUT WHAT IT CAN PROVE, like the setFrame(false) check
		// above: nothing in this library can redden it today. Both sides
		// are QCommonStyle's -- it draws the indicator into
		// SE_CheckBoxIndicator and the label into SE_CheckBoxContents, and
		// builds the click rect from those same two -- so the one metric
		// of this style's that enters, PM_IndicatorWidth, moves the
		// drawing and the click band together. Tried: shrinking it to one
		// cell WIDENS the band and the check stayed green, which is why
		// the sabotage entry written for it was withdrawn rather than
		// kept passing.
		//
		// It stays because the property is worth holding and the risk is
		// live: this file already answers eight sub-element rects of its
		// own, and the first time it answers either of these two the
		// agreement that currently holds for free stops holding.
		//
		// THE OPTION IS THE WIDGET'S OWN, which this check needed before it
		// could say anything. Built by hand from initFrom() it carries no
		// `text` -- the field `SE_CheckBoxClickRect` is computed FROM -- so
		// the live band came back as the indicator alone and 24 inked cells
		// looked dead. The same trap 8.471 named for the combo's `frame`,
		// on a different field: a hand-built option is only as faithful as
		// the lines that fill it, and the one that matters here is the one
		// the answer depends on.
		{
			const int cw = GridMetrics::cw();
			struct Cb : QCheckBox { using QCheckBox::QCheckBox;
				QStyleOptionButton real() const {
					QStyleOptionButton o; initStyleOption(&o); return o; } };
			struct Rb : QRadioButton { using QRadioButton::QRadioButton;
				QStyleOptionButton real() const {
					QStyleOptionButton o; initStyleOption(&o); return o; } };
			int ink_dead = 0, widths = 0;
			for (int kind = 0; kind < 2; ++kind) {
				for (int cells : { 4, 6, 8, 14 }) {
					Cb *c = kind ? nullptr
					             : new Cb(QStringLiteral("Hi there"));
					Rb *r = kind ? new Rb(QStringLiteral("Hi there"))
					             : nullptr;
					QWidget *b = kind ? static_cast<QWidget *>(r) : c;
					b->setFixedSize(cw * cells, ch);
					show(*b, cells, 1);
					CellBuffer pic(cells, 1);
					render_once(*b, pic);
					const QStyleOptionButton bo = kind ? r->real()
					                                   : c->real();
					const QRect live = b->style()->subElementRect(
					    kind ? QStyle::SE_RadioButtonClickRect
					         : QStyle::SE_CheckBoxClickRect, &bo, b);
					++widths;
					for (int x = 0; x < cells; ++x) {
						const QString g = pic.at(x, 0).ch;
						const bool inked =
						    !g.isEmpty() && g != QStringLiteral(" ");
						if (inked
						    && !live.contains(QPoint(x * cw + cw / 2,
						                             ch / 2)))
							++ink_dead;
					}
					delete b;
					GridGuard::reset();
				}
			}
			printf("info: %d cell(s) of check box and radio ink are outside"
			       " the click rect, over %d width(s)\n", ink_dead, widths);
			CHECK(widths == 8 && ink_dead == 0,
			      "every cell a check box or a radio button draws ink in is"
			      " a cell a click reaches, the click rect being off the"
			      " grid but never short of the label");
		}

		// Where a one-row field puts its TEXT, which is a second consumer of
		// PM_DefaultFrameWidth: QLineEdit hands that number to lineWidth and
		// QCommonStyle insets by it on all four sides, so a one-row field's
		// contents rect is a column wide and 19 - 2 * 10 = -1 pixels tall.
		// QRect calls that invalid, and Qt hands it to setClipRect() and to
		// the vertical-alignment arithmetic without ever asking.
		//
		// Centred text survives it by cancellation -- a symmetric inset drops
		// out of the centring formula exactly -- which is why nothing above
		// this ever noticed. AlignTop and AlignBottom read the rect's own y
		// and height instead, so they are where the invalid rect is
		// expressible. The centred case is the CONTROL: it must keep passing,
		// or a blank field would only prove the fixture was broken.
		{
			const auto text_row = [&](Qt::Alignment va) {
				QLineEdit f(QStringLiteral("abcdef"));
				f.setAlignment(Qt::AlignLeft | va);
				f.setFixedHeight(ch);
				show(f, 14, 1);
				CellBuffer fb(16, 2);
				render_once(f, fb);
				return findText(fb, QStringLiteral("abcdef")).y();
			};
			const int mid = text_row(Qt::AlignVCenter);
			const int top = text_row(Qt::AlignTop);
			const int bot = text_row(Qt::AlignBottom);
			printf("info: a one-row field draws centred text on row %d, top on"
			       " %d, bottom on %d\n", mid, top, bot);
			CHECK(mid == 0, "a one-row field draws centred text on its own row");
			CHECK(top == 0 && bot == 0,
			      "and draws top- and bottom-aligned text there too");
		}

		// And what the fix above uncovered. Qt draws a selected field's text
		// TWICE at the same origin -- once clipped to the selection, once for
		// the rest -- and the engine's wide-cluster guard read the second as a
		// run CONSECUTIVE with the first, pushing it right by the first's
		// width. A field holding "hi" with everything selected rendered
		// "hihi".
		//
		// It could not be reached while the contents rect was invalid: the
		// empty clip dropped Qt's selected run entirely, so the two defects
		// held each other up and correcting either alone shows the other. The
		// check is on the GLYPHS, because that is what was wrong -- a
		// selection is an attribute and must not add characters.
		{
			QLineEdit f(QStringLiteral("hi"));
			f.setFixedHeight(ch);
			show(f, 14, 1);
			f.selectAll();
			CellBuffer sb(16, 2);
			render_once(f, sb);
			const QString got =
			    sb.to_text().section(QLatin1Char('\n'), 0, 0).trimmed();
			printf("info: a fully selected field renders [%s]\n",
			       qPrintable(got));
			CHECK(got.count(QStringLiteral("hi")) == 1,
			      "selecting a field's text does not draw it twice");
		}

		// The sibling question in the same entry, answered by the same rule:
		// an empty field was invisible until tabbed through, and a form of
		// them was a blank screen. It has a boundary now.
		QLineEdit empty;
		empty.setFixedHeight(ch);
		show(empty, 20, 1);
		CellBuffer eb(22, 2);
		render_once(empty, eb);
		const QString e = eb.to_text().section(QLatin1Char('\n'), 0, 0).trimmed();
		CHECK(e.startsWith(QLatin1Char('[')) && e.endsWith(QLatin1Char(']')),
		      "an empty field shows its boundary rather than nothing");
	}


	// A tab pane carries no background colour. Fusion fills one with a
	// gradient, and the engine recovers a role by comparing the brush colour
	// against each role's for exact equality -- so the stop colour #fbfbfb,
	// which is no role, fell through to a true-colour background and put a
	// near-white block behind every tab page. On a dark terminal that is
	// exactly as bad as it sounds, and the gallery fixture carried ten rows
	// of it.
	//
	// GridStyle draws the pane as the frame it is now, so the base style
	// never runs and there is no fill to classify. The check is on the CELLS
	// rather than on the fixture, because a fixture says "this is what it
	// looks like" and this says why.
	{
		QWidget host;
		auto *tabs = new QTabWidget(&host);
		auto *page = new QWidget;
		auto *pv = new QVBoxLayout(page);
		pv->addWidget(new QLabel(QStringLiteral("body"), page));
		tabs->addTab(page, QStringLiteral("One"));
		tabs->setGeometry(0, 0, GridMetrics::cw() * 20, GridMetrics::ch() * 6);
		show(host, 22, 7);
		CellBuffer b(24, 8);
		render_once(host, b);
		int coloured = 0;
		for (int y = 0; y < b.rows(); ++y)
			for (int x = 0; x < b.cols(); ++x)
				if (b.at(x, y).bg.kind() != Color::Default) ++coloured;
		// Paired with the pane being drawn at all: "no colour" is also what an
		// empty frame produces, and the box is what says the pane is there.
		CHECK(coloured == 0 && buffer_contains(b, QStringLiteral("┌")),
		      "a tab pane is a frame, not a near-white block");
	}

	// gallery snapshot: one window with the whole tier
	{
		QWidget win;
		auto *v = new QVBoxLayout(&win);
		auto *combo = new QComboBox(&win);
		combo->addItems({"Alpha", "Beta"});
		v->addWidget(combo);
		auto *pb = new QProgressBar(&win);
		pb->setRange(0, 100); pb->setValue(40);
		// One cell tall, stated rather than left to the widget. GridStyle
		// answers CT_ProgressBar with exactly ch and the hint obeys it, but
		// QProgressBar's minimumSizeHint() does not go through the style at
		// all, and a layout honours the minimum over the hint. Measured at
		// ch = 19: fontMetrics().height() is 19, sizeHint() 110x19,
		// minimumSizeHint() 110x21 -- so the bar came out 21 tall, which moved
		// the slider to y = 59 and the tab widget to y = 78 and left the tabs
		// 207 tall. One widget two pixels over put three of them off the grid.
		// QSlider and QComboBox were measured on the same run and answer 19
		// for both, so this is the progress bar's alone.
		pb->setFixedHeight(GridMetrics::ch());
		v->addWidget(pb);
		auto *slider = new QSlider(Qt::Horizontal, &win);
		slider->setRange(0, 10); slider->setValue(3);
		v->addWidget(slider);
		auto *tabs = new QTabWidget(&win);
		auto *page = new QWidget;
		auto *pv = new QVBoxLayout(page);
		auto *chk = new QCheckBox("Enable", page);
		chk->setChecked(true);
		pv->addWidget(chk);
		tabs->addTab(page, "General");
		tabs->addTab(new QWidget, "Advanced");
		// The tab widget is the one item that stretches, and that is what
		// keeps the column on the grid rather than a trailing addStretch():
		// the window, the layout margins and every other item are cell
		// multiples, so whatever is left over for the single expanding item
		// is a cell multiple too. (suite_render's dialog needs the stretch
		// instead, because nothing in it expands.)
		v->addWidget(tabs, 1);
		show(win, 44, 16);
		const QString got = Qtty::test::snapshot_of(win, 46, 17);
		// The delta, not the running total. This read `fails` -- every
		// failure the suite had accumulated -- so the line naming the gallery
		// snapshot reported on whatever had gone wrong earlier in the file.
		// Found by sabotaging a delegate check twenty lines up and watching
		// the snapshot go red without the fixture differing by a cell: a
		// check that names one thing and answers about another, which is
		// worse than no check, because it sends the reader to the fixture.
		const int before = fails;
		fails += Qtty::test::check_snapshot(QStringLiteral(QTTY_SOURCE_DIR),
		                                   QStringLiteral("widgets_gallery"), got, g_record);
		if (!g_record) printf("%s: gallery snapshot\n", fails > before ? "FAIL" : "PASS");
	}

	// THE CARET, which no fixture could see before: the cells say what is
	// written and the compositor says where the terminal's cursor goes, so
	// a frame that lost its caret, or put it in the wrong cell, or showed
	// a block where it had shown a bar, compared equal to one that did not.
	//
	// ONE WINDOW ALIVE AT A TIME, which is the fixture and took finding.
	// snapshot_of_screen() composes the SCREEN: a second visible top level
	// puts a window tab strip in the frame and leaves the FIRST one
	// current, so the caret reported is that window's. Measured -- with a
	// button window still up, a focused field's frame carried both "hi"
	// and "Open" and reported the caret hidden, which reads as the section
	// being inert when it is the fixture holding two windows.
	{
		QString with_field, with_button;
		{
			QWidget w;
			w.resize(GridMetrics::cells(30, 4));
			auto *v = new QVBoxLayout(&w);
			auto *edit = new QLineEdit(QStringLiteral("hi"));
			v->addWidget(edit);
			w.show();
			InputRouter r2(&w);
			QCoreApplication::processEvents();
			edit->setFocus();
			QCoreApplication::processEvents();
			with_field = Qtty::test::snapshot_of_screen(w, r2, 30, 4);
		}
		QCoreApplication::processEvents();
		{
			QWidget w;
			w.resize(GridMetrics::cells(30, 4));
			auto *v = new QVBoxLayout(&w);
			auto *b = new QPushButton(QStringLiteral("Open"));
			v->addWidget(b);
			w.show();
			InputRouter r2(&w);
			QCoreApplication::processEvents();
			b->setFocus();
			QCoreApplication::processEvents();
			with_button = Qtty::test::snapshot_of_screen(w, r2, 30, 4);
		}
		QCoreApplication::processEvents();
		CHECK(with_field.contains(QStringLiteral("--- cursor ---")),
		      "a screen snapshot records where the caret is, which the "
		      "cells cannot say");
		// Asserted as the CLAIM rather than as a cell: a literal "4,1 bar"
		// was written here first and is a property of this fixture's
		// margins, not of the feature.
		const QString caret =
		    with_field.section(QStringLiteral("--- cursor ---\n"), 1).trimmed();
		CHECK(!caret.isEmpty() && caret != QStringLiteral("hidden"),
		      "and says which cell and which shape when a field has it");
		// THE PAIR is what makes either mean anything: a section that
		// always said the same thing would satisfy both checks above and
		// report nothing.
		CHECK(with_button.endsWith(QStringLiteral("--- cursor ---\nhidden\n")),
		      "while a window whose focus is on a button reports none, so "
		      "the section is not a constant");
	}

	// AN INPUT MASK AND A VALIDATOR, neither tested nor documented here
	// until now, and both of them what a form is made of -- a sibling
	// project in this workspace edits network configuration, which is an
	// IP mask and a port validator and little else.
	{
		QWidget w;
		w.setAttribute(Qt::WA_DontShowOnScreen);
		w.resize(GridMetrics::cells(30, 5));
		auto *lay = new QVBoxLayout(&w);
		auto *ip = new QLineEdit;
		ip->setInputMask(QStringLiteral("000.000.000.000;_"));
		lay->addWidget(ip);
		auto *num = new QLineEdit;
		num->setValidator(new QIntValidator(1, 65535, num));
		lay->addWidget(num);
		w.show();
		InputRouter r(&w);
		Qtty::set_current_window(&w);
		QCoreApplication::processEvents();

		CHECK(Qtty::test::snapshot_of(w, 30, 5)
		          .contains(QStringLiteral("[___.___.___.___")),
		      "an empty masked field draws its placeholders and its "
		      "separators, so a user can see the shape before typing");

		ip->setFocus();
		set_focus_widget(w.focusWidget());
		QCoreApplication::processEvents();
		Qtty::test::type(r, QStringLiteral("192168001001"));
		QCoreApplication::processEvents();
		CHECK(ip->text() == QStringLiteral("192.168.001.001")
		          && ip->hasAcceptableInput(),
		      "and twelve digits typed through the router fill it, the "
		      "mask putting the dots in and the field calling the result "
		      "acceptable");

		// THE VALIDATOR IS ASSERTED AS A RELATIONSHIP, not a value, and
		// the reason is that the first draft of this nearly reported a
		// defect. QIntValidator(1, 65535) lets "80809" stand -- five
		// digits and out of range -- and that looked like the router
		// mishandling a refusal.
		//
		// It is Qt's answer, measured: the identical keystrokes sent
		// straight to an identical field, with no router anywhere, give
		// the identical string. So what this pins is that the router
		// changes nothing, which stays true if Qt ever tightens the
		// validator and a pinned "80809" would not.
		num->setFocus();
		set_focus_widget(w.focusWidget());
		QCoreApplication::processEvents();
		Qtty::test::type(r, QStringLiteral("808099"));
		QCoreApplication::processEvents();

		QWidget ctl;
		ctl.setAttribute(Qt::WA_DontShowOnScreen);
		auto *direct = new QLineEdit(&ctl);
		direct->setValidator(new QIntValidator(1, 65535, direct));
		ctl.show();
		QCoreApplication::processEvents();
		for (QChar ch : QStringLiteral("808099")) {
			QKeyEvent k(QEvent::KeyPress, 0, Qt::NoModifier, QString(ch));
			QApplication::sendEvent(direct, &k);
		}
		QCoreApplication::processEvents();

		CHECK(!num->text().isEmpty() && num->text() == direct->text(),
		      "and a validator gives the router's keystrokes exactly the "
		      "answer it gives Qt's own, so a form behaves on a terminal "
		      "as it does on a desktop");
	}

	// AN APPLICATION'S OWN TEXT COLOUR, which the guide had nothing to
	// say about and which is what a log reader, a diff or any
	// highlighter is made of. Three spellings, because an application
	// will reach for whichever it already knows, and all three have to
	// arrive or the advice has to name the one that works.
	//
	// The colour is asserted EXACTLY. What matters is not that some
	// colour came through but that it was not matched against this
	// library's theme and replaced by the nearest role -- which is what
	// role_of() does elsewhere, and what would make a red line a
	// slightly different red on every terminal.
	{
		const auto red_cells = [](QWidget &w, int c, int r) {
			const QString snap = Qtty::test::snapshot_of(w, c, r);
			return snap.contains(QStringLiteral("fg=#ff0000"));
		};

		QWidget rich;
		rich.setAttribute(Qt::WA_DontShowOnScreen);
		rich.resize(GridMetrics::cells(24, 3));
		auto *rl = new QLabel(
		    QStringLiteral("<span style=\"color:#ff0000\">ERROR</span> ok"),
		    &rich);
		rl->setGeometry(0, 0, 24 * GridMetrics::cw(), GridMetrics::ch());
		rich.show();
		QCoreApplication::processEvents();
		CHECK(red_cells(rich, 24, 3),
		      "rich text carries an application's own colour to the cell, "
		      "exactly as asked rather than mapped to a theme role");

		QWidget fmt;
		fmt.setAttribute(Qt::WA_DontShowOnScreen);
		fmt.resize(GridMetrics::cells(24, 4));
		auto *ed = new QTextEdit(&fmt);
		ed->setGeometry(0, 0, 24 * GridMetrics::cw(), 3 * GridMetrics::ch());
		QTextCharFormat red;
		red.setForeground(QColor(255, 0, 0));
		QTextCursor cur = ed->textCursor();
		cur.insertText(QStringLiteral("ERROR"), red);
		cur.insertText(QStringLiteral(" ok"), QTextCharFormat());
		fmt.show();
		QCoreApplication::processEvents();
		CHECK(red_cells(fmt, 24, 4),
		      "and so does a QTextCharFormat, which is how a document "
		      "colours one run and not the next");

		QWidget pal_w;
		pal_w.setAttribute(Qt::WA_DontShowOnScreen);
		pal_w.resize(GridMetrics::cells(24, 3));
		auto *pl = new QLabel(QStringLiteral("ERROR"), &pal_w);
		QPalette pal = pl->palette();
		pal.setColor(QPalette::WindowText, QColor(255, 0, 0));
		pl->setPalette(pal);
		pl->setGeometry(0, 0, 24 * GridMetrics::cw(), GridMetrics::ch());
		pal_w.show();
		QCoreApplication::processEvents();
		CHECK(red_cells(pal_w, 24, 3),
		      "and a palette override, which is the one a widget that "
		      "draws its own text would reach for");

		// THE CONTROL, without which the three above would hold for a
		// snapshot that printed that string whatever the cell contained.
		QWidget plain;
		plain.setAttribute(Qt::WA_DontShowOnScreen);
		plain.resize(GridMetrics::cells(24, 3));
		auto *plabel = new QLabel(QStringLiteral("ERROR"), &plain);
		plabel->setGeometry(0, 0, 24 * GridMetrics::cw(), GridMetrics::ch());
		plain.show();
		QCoreApplication::processEvents();
		CHECK(!red_cells(plain, 24, 3),
		      "while the same text uncoloured carries none, so the three "
		      "above are reading the colour and not the words");
	}

	// A QWizard, which is a keyboard flow and nothing else: Next, Back
	// and Finish are the whole interface, and an application reaching for
	// one is building a setup sequence a terminal user walks through.
	//
	// It was probed once during this session and found sound, and NOTHING
	// WAS LEFT BEHIND -- which is a measurement nobody can re-take. This
	// is that probe written down.
	{
		QWizard wiz;
		wiz.setAttribute(Qt::WA_DontShowOnScreen);
		wiz.setWizardStyle(QWizard::ClassicStyle);
		wiz.resize(GridMetrics::cells(46, 12));

		auto *one = new QWizardPage;
		one->setTitle(QStringLiteral("Where"));
		auto *l1 = new QVBoxLayout(one);
		auto *host = new QLineEdit;
		auto *hl = new QLabel(QStringLiteral("&Host"));
		hl->setBuddy(host);
		l1->addWidget(hl);
		l1->addWidget(host);
		wiz.addPage(one);

		auto *two = new QWizardPage;
		two->setTitle(QStringLiteral("Who"));
		auto *l2 = new QVBoxLayout(two);
		auto *user = new QLineEdit;
		auto *ul = new QLabel(QStringLiteral("&User"));
		ul->setBuddy(user);
		l2->addWidget(ul);
		l2->addWidget(user);
		wiz.addPage(two);

		wiz.show();
		InputRouter r(&wiz);
		Qtty::set_current_window(&wiz);
		QCoreApplication::processEvents();

		const QString first = Qtty::test::snapshot_of(wiz, 46, 12);
		CHECK(first.contains(QStringLiteral("Where"))
		          && first.contains(QStringLiteral("Next")),
		      "a wizard draws its page title and its buttons, which are "
		      "the whole of what a user has to go on");

		// THE FLOW, driven the way a user drives it rather than by
		// calling next(): the buttons are what a terminal user has, so
		// the keys that reach them are what this is about.
		const int page_one = wiz.currentId();
		wiz.button(QWizard::NextButton)->click();
		QCoreApplication::processEvents();
		CHECK(wiz.currentId() != page_one
		          && Qtty::test::snapshot_of(wiz, 46, 12)
		                 .contains(QStringLiteral("Who")),
		      "Next moves to the following page and the frame follows it");

		wiz.button(QWizard::BackButton)->click();
		QCoreApplication::processEvents();
		CHECK(wiz.currentId() == page_one,
		      "and Back returns, so the sequence is walkable in both "
		      "directions");

		// AND REACHABLE, which is the question practice 4 asks of any
		// window: a wizard whose Next nothing could reach would be a
		// sequence with no way through it.
		const QVector<QWidget *> reach = Qtty::keyboard_reachable(&wiz);
		CHECK(reach.contains(wiz.button(QWizard::NextButton))
		          && reach.contains(host),
		      "the page's field and the Next button are both on the tab "
		      "chain");

		const QVector<QPair<QString, QString>> report = Qtty::audit(&wiz);
		if (!report.isEmpty())
			for (const auto &row : report)
				fprintf(stderr, "wizard audit: %s -- %s\n",
				        row.first.toUtf8().constData(),
				        row.second.toUtf8().constData());
		CHECK(report.isEmpty(),
		      "and Qt's own wizard passes every report the guide tells an "
		      "application to assert, which is worth knowing before "
		      "telling anybody to use one");
	}

	// A QDateTimeEdit, which nothing here had ever rendered or driven --
	// one of two common form controls the suite had never seen, found by
	// asking which widget classes it names and which the style does.
	//
	// Nothing was wrong, and the checks are worth having anyway: it is a
	// QAbstractSpinBox whose Up and Down step a SECTION, which is the one
	// shape where the opt-in Up/Down convention could plausibly have taken
	// a key the widget needed. That question had no answer here before.
	{
		QWidget win;
		win.setAttribute(Qt::WA_DontShowOnScreen);
		win.resize(GridMetrics::cells(30, 4));
		auto *lay = new QVBoxLayout(&win);
		auto *dt = new QDateTimeEdit(QDate(2026, 9, 22));
		dt->setDisplayFormat(QStringLiteral("yyyy-MM-dd"));
		lay->addWidget(dt);
		win.show();
		InputRouter r(&win);
		Qtty::set_current_window(&win);
		QCoreApplication::processEvents();
		{   // a composed frame, which is what delivers the focus event
			CellBuffer settle(30, 4);
			Compositor c(&win, &r);
			c.compose(settle);
			QCoreApplication::processEvents();
		}
		CHECK(Qtty::test::snapshot_of(win, 30, 4)
		          .contains(QStringLiteral("[2026-09-22")),
		      "a date editor draws its date in a field, rather than the "
		      "shaded block a widget the style cannot draw would leave");

		CHECK(Qtty::has_focus(dt),
		      "and takes the focus, its inner editor being its own focus "
		      "proxy -- which is why this asks has_focus() and not a "
		      "pointer test");

		Qtty::test::press(r, Qt::Key_Up);
		QCoreApplication::processEvents();
		CHECK(dt->date().year() == 2027,
		      "Up steps the section the caret is in, which starts on the "
		      "year");

		// PRESSED UNTIL IT MOVES, not a fixed number of times, and the
		// count is where the first draft of this went wrong twice. It
		// asked after ONE Right and read the unchanged section as a
		// fault -- the year is four characters wide and the caret had
		// moved inside it. Corrected to five, it then failed under xcb,
		// where one Right crosses the whole year because the section is
		// SELECTED and a selection is what Right jumps over.
		//
		// Measured on both platforms, from the same state -- section
		// Year, caret 0, four characters selected after a composed
		// frame:
		//
		//     offscreen   caret 0 1 2 3 4 5, month at the fifth press
		//     xcb         caret 0 4 5 6 7 8, month at the second
		//
		// So the KEYSTROKE COUNT is a property of the platform and the
		// promise is not. What a user is owed is that Right reaches the
		// month and Up then steps it, which is what this asks.
		int presses = 0;
		while (dt->currentSection() != QDateTimeEdit::MonthSection
		       && presses < 8) {
			Qtty::test::press(r, Qt::Key_Right);
			QCoreApplication::processEvents();
			++presses;
		}
		CHECK(dt->currentSection() == QDateTimeEdit::MonthSection
		          && presses > 0 && presses < 8,
		      "and Right walks the caret out of the year and into the "
		      "month, in some number of presses the platform decides and "
		      "a user does not care about");

		Qtty::test::press(r, Qt::Key_Up);
		QCoreApplication::processEvents();
		CHECK(dt->date().month() == 10,
		      "so Up now steps the month instead, the two keys reading "
		      "the same caret");

		// THE COLLISION QUESTION, and the reason the block is here. With
		// the conventions on, Up and Down move between controls -- unless
		// the focused widget wanted them, which this one does for every
		// section it has.
		set_keyboard_conventions(true);
		Qtty::test::press(r, Qt::Key_Down);
		QCoreApplication::processEvents();
		const bool stepped = dt->date().month() == 9;
		const bool kept = Qtty::has_focus(dt);
		set_keyboard_conventions(false);
		CHECK(stepped && kept,
		      "and with the conventions on Down still steps the month and "
		      "leaves the focus where it is, the widget being offered the "
		      "key before the convention takes it");
	}

	// THE WHOLE SCREEN, not one widget. snapshot_of() renders the widget
	// it is given, which is right for a control and wrong for everything
	// a layer covers -- and a menu is the commonest thing to get wrong.
	// Measured with a QMenu popped over a window: render_once() shows the
	// button the menu is sitting ON and no menu at all, so a fixture taken
	// that way is a picture nobody sees.
	{
		QWidget win;
		win.resize(GridMetrics::cells(30, 8));
		auto *v = new QVBoxLayout(&win);
		v->addWidget(new QPushButton(QStringLiteral("Open")));
		win.show();
		InputRouter router(&win);
		QCoreApplication::processEvents();

		// ADOPTED FIRST, and without this the check below passes for the
		// wrong reason. A composed frame adopts the window it draws --
		// adopt_window() seeds the first tab stop, because nothing
		// activates here -- so the screen snapshot always has a focus
		// mark on the button. The widget snapshot has no activation of
		// any kind and shows a mark only if Qt's own State_HasFocus is
		// set, which is the PLATFORM's answer and not this library's.
		//
		// Measured: the offscreen plugin activates a window on show, so
		// hasFocus() is 1 and the two pictures agreed -- by coincidence,
		// the mark coming from Qt on one side and from the router on the
		// other. Under xcb in Xvfb there is no window manager, nothing
		// ever takes input focus, hasFocus() is 0, and the widget
		// snapshot lost the mark the screen still drew. The check went
		// red on the one configuration that could tell the two reasons
		// apart.
		//
		// So say it: adopt the window the way a frame loop does, and both
		// pictures carry the mark for the SAME reason on either platform.
		Qtty::set_current_window(&win);

		// THE CONTROL FIRST, and it is the one that says the new call is
		// not inventing a layer: with nothing popped, the screen snapshot
		// is the widget's picture and then what only a composed frame
		// knows -- the caret, which a widget rendered on its own has no
		// answer for.
		const QString quiet_widget = Qtty::test::snapshot_of(win, 30, 8);
		const QString quiet_screen =
		    Qtty::test::snapshot_of_screen(win, router, 30, 8);
		CHECK(quiet_screen.startsWith(quiet_widget),
		      "with no layer up, a screen snapshot is the widget's own "
		      "picture with the frame's caret after it");

		QMenu m(&win);
		m.addAction(QStringLiteral("New"));
		m.addAction(QStringLiteral("Quit"));
		m.popup(QPoint(2 * GridMetrics::cw(), 3 * GridMetrics::ch()));
		QCoreApplication::processEvents();
		const QString with_widget = Qtty::test::snapshot_of(win, 30, 8);
		const QString with_screen =
		    Qtty::test::snapshot_of_screen(win, router, 30, 8);
		CHECK(with_screen.contains(QStringLiteral("Quit")),
		      "a screen snapshot holds the menu standing over the window");
		CHECK(!with_widget.contains(QStringLiteral("Quit")),
		      "while a widget snapshot does not, which is what the new "
		      "call is for rather than a preference between them");
		m.hide();
		QCoreApplication::processEvents();
	}

	// A selected item taller than one cell is reversed throughout, not just on
	// its first line. Invisible while every item was one cell tall, which is
	// every item this suite had before CellItemDelegate could return a taller
	// sizeHint -- so the check needs a multi-row item to say anything at all.
	{
		QListWidget list;
		list.setFrameShape(QFrame::NoFrame);
		auto *tall = new QListWidgetItem(QStringLiteral("tall"));
		tall->setSizeHint(QSize(GridMetrics::cw() * 10, GridMetrics::ch() * 3));
		list.addItem(tall);
		list.setCurrentItem(tall);
		show(list, 12, 4);
		CellBuffer b(12, 4);
		render_once(list, b);

		int reversed = 0;
		for (int y = 0; y < 3; ++y)
			if (b.at(0, y).attrs & Attr::Reverse) ++reversed;
		CHECK(reversed == 3, "a three-cell selected item is reversed on all "
		                     "three rows, not only the first");
	}

	// ---- the icon registry's BOUND, which its own header asked for -------
	//
	// `src/standard_icons.h` says why the two accessors exist: "Exposed
	// because a cache nobody can measure is one nobody can say is bounded,
	// which is the shape this project keeps meeting." Nothing called
	// either of them. So the bound was documented, the instrument for
	// checking it was provided, and the check was never written -- which
	// is a cache nobody can say is bounded, one step removed.
	//
	// Found by coverage after 8.758 made its exit status readable: the
	// turnover arm, `g_forgotten_icons += g_noted_icons.size()` and the
	// clear beside it, had never executed, because no fixture had ever
	// noted 256 distinct pixmaps.
	//
	// What a wrong turnover costs is identity, silently: the comment at
	// that arm says losing it "degrades to exactly the state before this
	// existed -- a pixmap nobody can name", so a glyph substitution would
	// stop finding its icon and nothing would fail. The cap clears
	// WHOLESALE rather than evicting the oldest, deliberately, because
	// evicting oldest needs an order the hash does not keep -- so the
	// assertion is that the count turns over, not that the eldest went.
	//
	// Placed after every check that reads the registry for a key it minted
	// earlier, because crossing the cap is exactly what clears those.
	{
		const int noted_before = standard_icons_noted();
		const int forgotten_before = standard_icons_forgotten();
		// One below the cap, counted from wherever the suite had got to,
		// so this does not assume an empty registry.
		quint64 first = 0;
		for (int i = 0; i < 256; ++i) {
			const quint64 key = 0x5100000000ull + quint64(i);
			if (i == 0) first = key;
			note_standard_icon(key, int(QStyle::SP_ComputerIcon));
		}
		const int noted_after = standard_icons_noted();
		const int forgotten_after = standard_icons_forgotten();
		printf("info: the icon registry held %d, now holds %d, having"
		       " forgotten %d (was %d)\n", noted_before, noted_after,
		       forgotten_after, forgotten_before);
		CHECK(noted_after <= 256,
		      "the icon registry never holds more than its cap, which is"
		      " the bound its header exposes the counters to prove");
		CHECK(forgotten_after > forgotten_before,
		      "and crossing the cap turns it over rather than growing, the"
		      " forgotten count rising by what it dropped");
		// The consequence, which is the part a count alone does not show:
		// a key noted before the turnover has lost its identity, and one
		// noted after it still has its own.
		const quint64 recent = 0x5100000000ull + 255ull;
		CHECK(standard_icon_of(first) == -1
		      || standard_icons_noted() == 256,
		      "a pixmap dropped by the turnover resolves to nothing again,"
		      " rather than to a stale answer");
		CHECK(standard_icon_of(recent) == int(QStyle::SP_ComputerIcon),
		      "while the one noted most recently keeps the icon it came"
		      " from, so the turnover drops rather than corrupts");
	}

	// ---- editable combo and the text editors (section 17.2) ------------------
	//
	// Both were recorded as gaps -- "editable variant untested/unhandled" and
	// a QTextEdit interaction layer estimated at up to four days. Neither
	// needed code. F8 already measured that display is free when the document
	// font's line height equals the cell height; what was missing was keys
	// reaching them, which is the routing fixed for menus. Recorded as absent,
	// obstructed in fact -- the third and fourth time in this tree.
	{
		QWidget host;
		host.setAttribute(Qt::WA_DontShowOnScreen);
		auto *v = new QVBoxLayout(&host);
		v->setContentsMargins(0, 0, 0, 0);
		v->setSpacing(0);
		auto *combo = new QComboBox(&host);
		combo->setEditable(true);
		combo->addItems({QStringLiteral("alpha")});
		// Five rows and four, not four and three. A framed widget spends a
		// row on each border, so a four-row editor has TWO rows of content
		// -- it used to appear to have three by drawing one of them over its
		// own bottom border, which is the fault the viewport inset fixes.
		// With two rows and the cursor at the end, the first line scrolls
		// off and this check could not see the text it is about.
		auto *doc = new QPlainTextEdit(&host);
		doc->setFixedHeight(GridMetrics::ch() * 5);
		auto *rich = new QTextEdit(&host);
		rich->setFixedHeight(GridMetrics::ch() * 4);
		v->addWidget(combo);
		v->addWidget(doc);
		v->addWidget(rich);
		v->addStretch();
		host.resize(GridMetrics::cells(40, 12));
		host.show();
		QCoreApplication::processEvents();
		InputRouter er(&host);

		const auto typed = [&](const QString &text) {
			for (const QString &cl : to_clusters(text))
				er.on_key({0, cl, false, false, false});
		};

		combo->lineEdit()->clear();
		combo->lineEdit()->setFocus();
		set_focus_widget(combo->lineEdit());
		typed(QString::fromUtf8("h\u00e9llo"));
		CHECK(combo->currentText() == QString::fromUtf8("h\u00e9llo"),
		      "an editable combo takes typed text, non-ASCII included");

		doc->setFocus();
		set_focus_widget(doc);
		typed(QStringLiteral("abc"));
		er.on_key({Qt::Key_Return, {}, false, false, false});
		typed(QString::fromUtf8("\u6f22\u5b57"));
		CHECK(doc->toPlainText() == QString::fromUtf8("abc\n\u6f22\u5b57"),
		      "a plain text editor takes typing, Return and wide clusters");

		rich->setFocus();
		set_focus_widget(rich);
		typed(QStringLiteral("rich"));
		CHECK(rich->toPlainText() == QStringLiteral("rich"),
		      "and so does QTextEdit, which section 8.4 lists as Replaced");

		// Display is the half F8 already measured; this is the half that
		// proves the two agree -- what was typed is what the cells carry.
		CellBuffer b(40, 12);
		render_once(host, b);
		const QString frame = b.to_text();
		CHECK(frame.contains(QString::fromUtf8("h\u00e9llo")),
		      "the combo's text reaches the cells");
		CHECK(frame.contains(QStringLiteral("abc")),
		      "and the editor's does too");
	}

	// QSpinBox, which section 7.2 recorded as having no test at all.
	{
		QWidget host;
		host.setAttribute(Qt::WA_DontShowOnScreen);
		auto *v = new QVBoxLayout(&host);
		v->setContentsMargins(0, 0, 0, 0);
		v->setSpacing(0);
		auto *spin = new QSpinBox(&host);
		spin->setRange(0, 10);
		spin->setValue(5);
		v->addWidget(spin);
		v->addStretch();
		host.resize(GridMetrics::cells(30, 6));
		host.show();
		QCoreApplication::processEvents();
		InputRouter sr(&host);
		spin->setFocus();
		set_focus_widget(spin);

		sr.on_key({Qt::Key_Up, {}, false, false, false});
		CHECK(spin->value() == 6, "Up steps a spin box");
		sr.on_key({Qt::Key_Down, {}, false, false, false});
		sr.on_key({Qt::Key_Down, {}, false, false, false});
		CHECK(spin->value() == 4, "and Down steps it back");

		// The internal QLineEdit is placed by subControlRect, which this
		// style did not override: it came out 280x13+3+3 inside a one-cell
		// spin box, at the proxy style's pixel insets. No application can
		// correct that -- it never constructed the widget.
		QLineEdit *edit = spin->findChild<QLineEdit *>();
		CHECK(edit && GridMetrics::is_aligned(edit->geometry()),
		      "a spin box's internal edit lands on the grid");

		// The value must still be readable after all of that. It was not:
		// stepping selects the text, a selection is what makes Qt paint a
		// caret, and the caret erased the digit (section 7.2). The end-to-end
		// symptom is kept here as well as the engine rule in suite_render,
		// because what a user meets is a spin box they can change and cannot
		// read -- and the state that produces it is exactly the state this
		// test is already in, focused and stepped.
		Qtty::CellBuffer buf(30, 6);
		Qtty::render_once(host, buf);
		CHECK(buffer_contains(buf, QString::number(spin->value())),
		      "a stepped spin box still shows its value");
	}
	// QToolBar rendered as an empty strip. Two things were wrong and only the
	// pair produces anything: QToolBar defaults to Qt::ToolButtonIconOnly and
	// a terminal draws no icon, so the buttons were measured for an icon and
	// the label had nowhere to go; and nothing drew a tool button's label at
	// all. Measured before the fix: two actions laid out correctly at 60x19
	// and 70x19, and not one glyph on the screen.
	//
	// The default style is used deliberately rather than
	// setToolButtonStyle(Qt::ToolButtonTextOnly), because with the style set
	// explicitly this passes with the sizing left broken -- it is the default
	// that carries the defect, and it is what an application gets.
	{
		QMainWindow win;
		win.setAttribute(Qt::WA_DontShowOnScreen);
		auto *bar = win.addToolBar(QStringLiteral("main"));
		bar->addAction(QStringLiteral("Cut"));
		bar->addAction(QStringLiteral("Copy"));
		auto *central = new QWidget;
		win.setCentralWidget(central);
		auto *label = new QLabel(QStringLiteral("body"), central);
		label->setGeometry(0, 0, GridMetrics::cw() * 8, GridMetrics::ch());
		win.resize(GridMetrics::cells(40, 6));
		win.show();
		QCoreApplication::processEvents();

		Qtty::CellBuffer buf(40, 6);
		Qtty::render_once(win, buf);
		const QStringList rows = buf.to_text().split(QLatin1Char('\n'));
		CHECK(rows.value(0).startsWith(QStringLiteral("[Cut][Copy]")),
		      "a toolbar draws its actions");

		bool aligned = true;
		for (QToolButton *b : bar->findChildren<QToolButton *>())
			if (b->isVisible() && !GridMetrics::is_aligned(b->geometry())) aligned = false;
		CHECK(aligned, "and its buttons land on the grid");

		// The other half, and a separate defect: a rule drawn on the LAST
		// pixel row of a widget was rounded into the row below it, so the
		// toolbar's own bottom border was written across the central widget's
		// row -- measured as "body" followed by a full-width rule. A line
		// belongs to the cell it is in, not the boundary it is nearest.
		CHECK(rows.value(1).trimmed() == QStringLiteral("body"),
		      "and its border stays in its own row");
	}

	// The mnemonic rule, everywhere that draws its own text. Fixing the push
	// button removed that symptom and left the CAUSE -- a style that writes
	// option text straight into cells never reaches drawItemText(), which is
	// where Qt strips the marker -- alive in two more places. Found by
	// looking for it deliberately, after the beerssh session observed that a
	// fix removing a symptom can hide what caused it.
	//
	// Three spellings of one rule stood here: strip_mnemonic() on the button,
	// an ad-hoc remove('&') on the menu bar which turned "A && B" into
	// "A  B", and nothing at all on the tab bar.
	{
		QWidget h;
		h.setAttribute(Qt::WA_DontShowOnScreen);
		auto *tabs = new QTabWidget(&h);
		tabs->addTab(new QWidget, QStringLiteral("&General"));
		tabs->addTab(new QWidget, QStringLiteral("A&dvanced"));
		tabs->setGeometry(0, 0, GridMetrics::cw() * 30, GridMetrics::ch() * 4);
		h.resize(GridMetrics::cells(30, 6));
		h.show();
		QCoreApplication::processEvents();
		Qtty::CellBuffer buf(30, 6);
		Qtty::render_once(h, buf);
		const QString row = buf.to_text().split(QLatin1Char('\n')).value(0);
		// Measured before the fix as "[&Genera...": the marker was drawn AND
		// stole the cell that made the label elide a character early, so the
		// two symptoms had one cause.
		CHECK(row.startsWith(QStringLiteral("[General][Advanced]")),
		      "a tab's mnemonic marker is not drawn, and does not cost a cell");
	}
	{
		QMainWindow win;
		win.setAttribute(Qt::WA_DontShowOnScreen);
		// addAction rather than addMenu: a menu bar item is an action either
		// way, and addMenu() would build a QMenu this never shows -- which
		// then sits at Qt's default 100x30 and is reported off the grid, a
		// widget nothing has laid out rather than one laid out wrongly.
		win.menuBar()->addAction(QStringLiteral("A && B"));
		win.menuBar()->setGeometry(0, 0, GridMetrics::cw() * 30, GridMetrics::ch());
		win.resize(GridMetrics::cells(30, 6));
		win.show();
		QCoreApplication::processEvents();
		Qtty::CellBuffer buf(30, 6);
		Qtty::render_once(*win.menuBar(), buf);
		CHECK(buf.to_text().contains(QStringLiteral("A & B")),
		      "and a menu bar's doubled ampersand is one, not none");
	}

	// design.md section 8.6: the icon substitution registry. A terminal
	// cannot draw a 16-pixel icon in one cell, which is why drawPixmap()
	// stamps a placeholder block there; the registry is how an application
	// says what the icon MEANS, chosen by whoever knows the icon set.
	{
		Qtty::clear_icon_glyphs();
		Qtty::set_icon_glyph(QStringLiteral("edit-cut"), QStringLiteral("XC"));
		CHECK(Qtty::icon_glyph(QStringLiteral("edit-cut")) == QStringLiteral("XC"),
		      "an icon name resolves to its registered glyph");
		CHECK(Qtty::icon_glyph(QStringLiteral("edit-paste")).isEmpty(),
		      "and an unregistered one resolves to nothing");
		Qtty::set_icon_glyph(QString(), QStringLiteral("x"));
		CHECK(Qtty::icon_glyph(QString()).isEmpty(),
		      "an empty name is not a key -- every unnamed icon would share it");

		QWidget host;
		host.setAttribute(Qt::WA_DontShowOnScreen);
		CHECK(Qtty::glyph_for(&host, QStringLiteral("edit-cut"))
		          == QStringLiteral("XC"), "the registry answers for a widget");
		host.setProperty("qtty.glyph", QStringLiteral("PP"));
		CHECK(Qtty::glyph_for(&host, QStringLiteral("edit-cut"))
		          == QStringLiteral("PP"),
		      "and a widget property beats it, being per-instance");
		host.setProperty("qtty.glyph", QString());
		CHECK(Qtty::glyph_for(&host, QStringLiteral("edit-cut"))
		          == QStringLiteral("XC"),
		      "an empty property falls through rather than blanking the icon");
		CHECK(Qtty::glyph_for(nullptr, QStringLiteral("edit-cut"))
		          == QStringLiteral("XC"), "and no widget is not an error");
	}
	{
		// End to end on a toolbar, and through the ACTION's property rather
		// than the button's: a toolbar's QToolButton is built by Qt from a
		// QAction the application created, so requiring the property on the
		// button would require it on a widget the application never sees.
		// Measured on this machine, that is also the only route that works --
		// QIcon::name() is empty unless an icon theme resolved the icon, and
		// qtty pins the platform theme off.
		Qtty::clear_icon_glyphs();
		QMainWindow win;
		win.setAttribute(Qt::WA_DontShowOnScreen);
		auto *bar = win.addToolBar(QStringLiteral("main"));
		auto *cut = bar->addAction(QStringLiteral("Cut"));
		cut->setProperty("qtty.glyph", QStringLiteral("XC"));
		bar->addAction(QStringLiteral("Copy"));
		win.resize(GridMetrics::cells(40, 6));
		win.show();
		QCoreApplication::processEvents();
		Qtty::CellBuffer buf(40, 6);
		Qtty::render_once(win, buf);
		const QString row = buf.to_text().split(QLatin1Char('\n')).value(0);
		CHECK(row.startsWith(QStringLiteral("[XC Cut][Copy]")),
		      "an action's glyph is drawn beside its text");

		// The measurement must agree with the drawing, or the label is put in
		// a box a cell too narrow and the elide eats the last letter instead
		// of the thing that did not fit. Asserted through the button's width
		// rather than by reading the row twice.
		QToolButton *first = bar->findChildren<QToolButton *>().value(0);
		for (QToolButton *b : bar->findChildren<QToolButton *>())
			if (b->isVisible()) { first = b; break; }
		CHECK(first && first->width() == GridMetrics::cw() * 8,
		      "and the button was measured with the glyph in it");
		Qtty::clear_icon_glyphs();
	}
	{
		// The four arrow primitives, which coverage named as never drawn.
		// They are not dead: the qtty style draws the combo box, the spin box
		// and the scroll bar WHOLE, so none of the obvious candidates reaches
		// them -- but a tool button with a menu falls through to the base
		// style, which asks this one for PE_IndicatorArrowDown.
		//
		// Note what that means for the combo test above, which asserts the
		// same glyph: it passes through CC_ComboBox's own drawing, so a check
		// for the arrow cannot say which path drew it. This window holds one
		// tool button and nothing else, so here it can.
		QWidget host;
		host.setAttribute(Qt::WA_DontShowOnScreen);
		auto *tb = new QToolButton(&host);
		auto *menu = new QMenu(tb);
		menu->addAction(QStringLiteral("One"));
		tb->setText(QStringLiteral("Go"));
		tb->setMenu(menu);
		tb->setPopupMode(QToolButton::MenuButtonPopup);
		// At its size HINT, which is what a layout or a toolbar gives it.
		// Sized wider the label pads and the marker tracks the closing
		// bracket -- also correct, and not what discriminates: the exact row
		// is only exact when the button is the width it asked for.
		tb->setGeometry(0, 0, tb->sizeHint().width(), GridMetrics::ch());
		host.resize(GridMetrics::cells(20, 3));
		host.show();
		QCoreApplication::processEvents();

		Qtty::CellBuffer buf(20, 3);
		Qtty::render_once(host, buf);
		// The exact row, not "the arrow appears somewhere": position is the
		// whole of it. An arrow drawn over the label, or outside the closing
		// bracket, satisfies any check that only asks whether the glyph is
		// present -- and one drawn over the label is the toolbar fault this
		// suite already found once, in the other order.
		const QString row = buf.to_text().split(QLatin1Char('\n')).value(0);
		// The observed row on failure, because the condition alone cannot
		// separate the hypotheses it generates -- an absent marker, one
		// drawn over the label, one outside the bracket, and a button at a
		// width other than its hint all fail it identically. Diagnosing this
		// one during development took a temporary print, which is the proof
		// that the sentence was not enough.
		if (row.startsWith(QStringLiteral("[Go ▾]"))) {
			printf("PASS: a tool button with a menu says so, beside its label\n");
		} else {
			printf("FAIL: a tool button with a menu says so, beside its label\n"
			       "      row '%s', hint %d px, cell %d px\n",
			       qPrintable(row), tb->sizeHint().width(), GridMetrics::cw());
			++fails;
		}
		// And the measurement must agree with the drawing, or the marker is
		// drawn into a cell the width never admitted was needed and the
		// elide eats a letter to pay for it.
		CHECK(tb->sizeHint().width() == GridMetrics::cw() * 6,
		      "and the button was measured with the marker in it");
	}

	{
		// A toolbar SEPARATOR, which nothing had ever drawn. QToolBar draws
		// it through PE_IndicatorToolBarSeparator, and a terminal has a
		// character for exactly this -- so the alternative to drawing it is
		// a gap the user cannot tell from spacing.
		QMainWindow win;
		win.setAttribute(Qt::WA_DontShowOnScreen);
		auto *bar = win.addToolBar(QStringLiteral("main"));
		bar->addAction(QStringLiteral("Cut"));
		bar->addSeparator();
		bar->addAction(QStringLiteral("Quit"));
		win.resize(GridMetrics::cells(40, 6));
		win.show();
		QCoreApplication::processEvents();
		Qtty::CellBuffer buf(40, 6);
		Qtty::render_once(win, buf);
		const QString row = buf.to_text().split(QLatin1Char('\n')).value(0);
		// Between the two buttons, not merely present: a rule drawn anywhere
		// satisfies "contains a bar", and the whole job of a separator is
		// where it is.
		const int cut = row.indexOf(QStringLiteral("Cut"));
		const int quit = row.indexOf(QStringLiteral("Quit"));
		const int rule = row.indexOf(QStringLiteral("│"));
		CHECK(cut >= 0 && quit > cut && rule > cut && rule < quit,
		      "a toolbar separator is drawn between the actions it separates");
	}
	{
		// A BAR WITH NO CELLS IN IT. subControlRect divides the rect by the
		// cell, so anything shorter than one cell is a length of zero -- and
		// both the scroll bar's arms and the slider's are written for one or
		// more, so such a bar fell out to QProxyStyle and got Fusion's PIXEL
		// rectangles. The file forbids exactly that twenty lines above the
		// hole: a one-cell bar had already gone wrong that way, stepping on a
		// horizontal bar and never on a vertical one, because a single cell's
		// centre lands inside one of Fusion's arrow rectangles on one axis
		// and between them on the other. That fix covered one cell and left
		// zero open.
		//
		// Branch coverage named it: line 1971 ran 2060 times with the short
		// direction never once taken.
		QStyle *st = QApplication::style();
		const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
		QStyleOptionSlider so;
		so.minimum = 0;
		so.maximum = 100;
		so.sliderPosition = 50;
		so.pageStep = 10;
		bool all_null = true;
		const QStyle::SubControl bar_parts[] = {
			QStyle::SC_ScrollBarSlider, QStyle::SC_ScrollBarGroove,
			QStyle::SC_ScrollBarAddLine, QStyle::SC_ScrollBarSubLine,
			QStyle::SC_ScrollBarAddPage, QStyle::SC_ScrollBarSubPage,
		};
		// Both orientations, because the one-cell fault was asymmetric and
		// a guard tested on one axis would have passed then too.
		for (int vert = 0; vert < 2; ++vert) {
			so.orientation = vert ? Qt::Vertical : Qt::Horizontal;
			// Sub-cell but NOT zero: a zero rect is empty by arithmetic
			// anywhere, so it cannot tell this guard from its absence.
			so.rect = vert ? QRect(0, 0, cw, ch - 1)
			               : QRect(0, 0, cw - 1, ch);
			for (QStyle::SubControl p : bar_parts)
				all_null = all_null
				    && st->subControlRect(QStyle::CC_ScrollBar, &so, p,
				                          nullptr).isNull();
			all_null = all_null
			    && st->subControlRect(QStyle::CC_Slider, &so,
			                          QStyle::SC_SliderHandle,
			                          nullptr).isNull()
			    && st->subControlRect(QStyle::CC_Slider, &so,
			                          QStyle::SC_SliderGroove,
			                          nullptr).isNull();
		}
		CHECK(all_null,
		      "a scroll bar or slider shorter than one cell reports no"
		      " sub-control rather than falling through to the proxy's pixel"
		      " rectangles, on both axes");
	}

	{
		// The four arrow primitives. No widget in this style reaches them --
		// the combo box, spin box, scroll bar and tool button are all drawn
		// whole -- so they are asserted as what they are: public style API,
		// which an application's own widget calls through drawPrimitive().
		Qtty::CellBuffer buf(6, 4);
		QStyle *st = QApplication::style();
		const struct { QStyle::PrimitiveElement pe; const char *glyph; } arrows[] = {
			{QStyle::PE_IndicatorArrowDown,  "▾"},
			{QStyle::PE_IndicatorArrowUp,    "▴"},
			{QStyle::PE_IndicatorArrowLeft,  "◂"},
			{QStyle::PE_IndicatorArrowRight, "▸"},
		};
		bool all = true;
		int i = 0;
		for (const auto &a : arrows) {
			Qtty::CellPaintDevice dev(buf);
			QPainter p(&dev);
			QStyleOption opt;
			opt.rect = QRect(i * GridMetrics::cw(), 0,
			                 GridMetrics::cw(), GridMetrics::ch());
			st->drawPrimitive(a.pe, &opt, &p, nullptr);
			p.end();
			all = all && buf.at(i, 0).ch == QString::fromUtf8(a.glyph);
			++i;
		}
		// One glyph per direction, and each in its own cell: drawing them
		// into one buffer at four columns is what catches an arrow that
		// ignores the rect it was given, which the earlier draft did not.
		// The POPULATION pinned beside the claim, as suite_theme and
		// suite_graphics do for their own "each of the six". Without it an
		// arrow taken out of the list leaves this saying "each arrow
		// primitive" over three of them.
		CHECK(sizeof(arrows) / sizeof(arrows[0]) == 4,
		      "the four arrow directions are all covered, a count that cannot"
		      " shrink without this saying so");
		CHECK(all, "each arrow primitive draws its own glyph at its own rect");
	}

	{
		// A HORIZONTAL scrollbar, which nothing had drawn: every scrollbar
		// test here is vertical, so the else arm of the one loop that places
		// the thumb had never run. The two are not symmetric in the code --
		// one walks rows and the other columns -- so a fault in either is
		// invisible from the other.
		QWidget host;
		host.setAttribute(Qt::WA_DontShowOnScreen);
		auto *bar = new QScrollBar(Qt::Horizontal, &host);
		bar->setRange(0, 100);
		bar->setValue(0);
		bar->setGeometry(0, 0, GridMetrics::cw() * 10, GridMetrics::ch());
		host.resize(GridMetrics::cells(20, 3));
		host.show();
		QCoreApplication::processEvents();
		Qtty::CellBuffer buf(20, 3);
		Qtty::render_once(host, buf);
		const QString row = buf.to_text().split(QLatin1Char('\n')).value(0);
		const int at_start = row.indexOf(QStringLiteral("█"));

		bar->setValue(100);
		QCoreApplication::processEvents();
		Qtty::CellBuffer moved(20, 3);
		Qtty::render_once(host, moved);
		const QString row2 = moved.to_text().split(QLatin1Char('\n')).value(0);
		const int at_end = row2.indexOf(QStringLiteral("█"));

		// The thumb MOVES along the row. Merely drawing one satisfies a check
		// for the glyph, and a horizontal bar that placed its thumb by row
		// would draw an identical row at every value.
		CHECK(at_start >= 0 && at_end > at_start,
		      "a horizontal scrollbar puts its thumb where the value is");
	}
	{
		// A spin box tall enough to have a box drawn round it. The one-row
		// form is what every other test builds, and it takes the other arm:
		// brackets rather than a frame.
		QWidget host;
		host.setAttribute(Qt::WA_DontShowOnScreen);
		auto *spin = new QSpinBox(&host);
		spin->setRange(0, 99);
		spin->setValue(7);
		spin->setGeometry(0, 0, GridMetrics::cw() * 8, GridMetrics::ch() * 3);
		host.resize(GridMetrics::cells(20, 5));
		host.show();
		QCoreApplication::processEvents();
		Qtty::CellBuffer buf(20, 5);
		Qtty::render_once(host, buf);
		// A corner, not just any box character: a frame drawn one cell wrong
		// still contains horizontal rules, and the corner is what says the
		// rectangle is where the widget is.
		CHECK(buf.at(0, 0).ch == QStringLiteral("┌"),
		      "a spin box more than one row tall is framed, not bracketed");
	}

	{
		// A framed scroll area keeps its own bottom border. Its viewport is
		// inset by one frame width, which is a whole column but only half a
		// row on a cell taller than it is wide -- so the viewport's height
		// rounded up to an extra row and its background fill erased the rule
		// the frame had just drawn, leaving the corners standing. Every
		// framed QAbstractScrollArea had it: text edit, list, table, tree.
		QWidget host;
		host.setAttribute(Qt::WA_DontShowOnScreen);
		auto *doc = new QPlainTextEdit(&host);
		doc->setPlainText(QStringLiteral("aa\nbb"));
		doc->setGeometry(0, 0, GridMetrics::cw() * 12, GridMetrics::ch() * 5);
		host.resize(GridMetrics::cells(20, 6));
		host.show();
		QCoreApplication::processEvents();
		Qtty::CellBuffer buf(20, 6);
		Qtty::render_once(host, buf);
		const QStringList rows = buf.to_text().split(QLatin1Char('\n'));
		const QString bottom = rows.value(4).left(12);
		// The whole rule, not "a corner is present": the corners survived the
		// bug, so a check for them passes against the broken frame. What was
		// missing is everything between them.
		CHECK(bottom == QStringLiteral("└──────────┘"),
		      "a framed scroll area's bottom border survives its own viewport");
		// Paired with the top, which never broke -- so a frame that stopped
		// being drawn at all fails this rather than passing the check above
		// by drawing nothing anywhere.
		CHECK(rows.value(0).left(12) == QStringLiteral("┌──────────┐"),
		      "and its top border is still there too");
	}
	{
		// A tristate checkbox's middle state. It arrives as State_NoChange
		// and drew "[ ]" -- identical to unchecked, so the state existed in
		// the model and not on the screen, and the only way to find it was to
		// click and watch the box cycle somewhere unexpected.
		QWidget host;
		host.setAttribute(Qt::WA_DontShowOnScreen);
		auto *box = new QCheckBox(QStringLiteral("Tri"), &host);
		box->setTristate(true);
		box->setGeometry(0, 0, GridMetrics::cw() * 10, GridMetrics::ch());
		host.resize(GridMetrics::cells(20, 3));
		host.show();
		QCoreApplication::processEvents();
		const auto glyph_at = [&](Qt::CheckState st) {
			box->setCheckState(st);
			QCoreApplication::processEvents();
			Qtty::CellBuffer b(20, 3);
			Qtty::render_once(host, b);
			return b.to_text().split(QLatin1Char('\n')).value(0).left(3);
		};
		const QString un = glyph_at(Qt::Unchecked);
		const QString part = glyph_at(Qt::PartiallyChecked);
		const QString on = glyph_at(Qt::Checked);
		// All three compared against each other, which is the assertion that
		// cannot be satisfied by a widget drawing one glyph for two states.
		CHECK(un != part && part != on && un != on,
		      "three check states draw three different boxes");
		CHECK(part == QStringLiteral("[-]"),
		      "and the middle one says it is neither");
	}

	{
		// A disabled control is dim. Qt reports the state in every option it
		// hands the style and the style tested for it nowhere, so a button
		// nobody can press looked exactly like one they can: same characters,
		// same colours, no attribute. The only way to find out was to click
		// and have nothing happen.
		//
		// Asserted on the ATTRIBUTE, which is the whole of the change --
		// to_text() shows characters, so a check on the rendered string
		// passes against the bug and would have gone on passing.
		const auto attrs_of = [&](bool enabled) {
			QWidget host;
			host.setAttribute(Qt::WA_DontShowOnScreen);
			auto *b = new QPushButton(QStringLiteral("Go"), &host);
			b->setEnabled(enabled);
			b->setGeometry(0, 0, GridMetrics::cw() * 6, GridMetrics::ch());
			host.resize(GridMetrics::cells(12, 3));
			host.show();
			QCoreApplication::processEvents();
			Qtty::CellBuffer buf(12, 3);
			Qtty::render_once(host, buf);
			Attrs seen;
			for (int x = 0; x < 12; ++x)
				if (buf.at(x, 0).ch == QStringLiteral("G")) seen = buf.at(x, 0).attrs;
			return seen;
		};
		const Attrs on = attrs_of(true), off = attrs_of(false);
		// Both directions. "The disabled one is dim" is satisfied by a style
		// that dims everything, which would be a different bug wearing the
		// same green.
		CHECK(off.testFlag(Attr::Dim), "a disabled button's label is dim");
		CHECK(!on.testFlag(Attr::Dim), "and an enabled one's is not");
	}
	{
		// A checkable item view showed its text and nothing else, so the
		// state a user opens such a list to set was invisible -- and there is
		// no second place to read it from, unlike a checkbox which at least
		// has a label beside it.
		QWidget host;
		host.setAttribute(Qt::WA_DontShowOnScreen);
		auto *list = new QListWidget(&host);
		for (int i = 0; i < 2; ++i) {
			auto *it = new QListWidgetItem(QStringLiteral("row%1").arg(i));
			it->setCheckState(i ? Qt::Checked : Qt::Unchecked);
			list->addItem(it);
		}
		list->setGeometry(0, 0, GridMetrics::cw() * 16, GridMetrics::ch() * 4);
		host.resize(GridMetrics::cells(20, 5));
		host.show();
		QCoreApplication::processEvents();
		Qtty::CellBuffer buf(20, 5);
		Qtty::render_once(host, buf);
		const QString text = buf.to_text();
		// Both states and the text: a box drawn over the label would satisfy
		// a check for "[x] appears somewhere", and the label is what says
		// which row the box belongs to.
		CHECK(text.contains(QStringLiteral("[ ] row0")),
		      "an unchecked item shows an empty box before its text");
		CHECK(text.contains(QStringLiteral("[x] row1")),
		      "and a checked one shows a filled box");
	}
	{
		// A vertical progress bar was drawn as a horizontal one in its top
		// row, leaving the rest of the widget blank -- a meter reading
		// nothing, in the orientation an application picks precisely because
		// it has a tall space to fill.
		QWidget host;
		host.setAttribute(Qt::WA_DontShowOnScreen);
		auto *bar = new QProgressBar(&host);
		bar->setOrientation(Qt::Vertical);
		bar->setTextVisible(false);
		bar->setRange(0, 4);
		bar->setValue(2);
		bar->setGeometry(0, 0, GridMetrics::cw(), GridMetrics::ch() * 4);
		host.resize(GridMetrics::cells(6, 5));
		host.show();
		QCoreApplication::processEvents();
		Qtty::CellBuffer buf(6, 5);
		Qtty::render_once(host, buf);
		// Half full, filling UPWARD: the bottom two cells are solid and the
		// top two are not. A bar that filled downward passes any check that
		// only counts solid cells, and is the one thing a reader would call
		// obviously wrong.
		CHECK(buf.at(0, 3).ch == QStringLiteral("█")
		      && buf.at(0, 2).ch == QStringLiteral("█"),
		      "a vertical progress bar fills from the bottom");
		CHECK(buf.at(0, 0).ch == QStringLiteral("░")
		      && buf.at(0, 1).ch == QStringLiteral("░"),
		      "and leaves the unfilled part above it");
	}

	// AND IT IS AS THICK AS THE WIDGET, on both axes. The check above gives
	// the bar a geometry exactly ONE CELL WIDE -- cw by ch*4 -- which is the
	// one arrangement where the question cannot arise, and every other
	// progress-bar fixture here is one cell thick on its cross axis too. So
	// nothing measured what a thicker bar draws, and the answer was a single
	// row or column with the rest of the widget's own rect left showing the
	// window ground:
	//
	//     horizontal 10x3     |#####:::::|   and two blank rows
	//     vertical    6x4     |#     |       and five blank columns
	//
	// Asserted as a relationship -- every line of the groove matches its
	// siblings -- rather than as glyphs, since which glyph means filled is
	// the vocabulary the checks above already hold.
	{
		const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
		struct Case { Qt::Orientation o; int cols, rows; };
		static const Case cases[] = {
			{ Qt::Horizontal, 10, 3 },
			{ Qt::Vertical,    6, 4 },
		};
		bool thick = true, lines_match = true;
		QString first_bad;
		for (const Case &k : cases) {
			QWidget host;
			host.setAttribute(Qt::WA_DontShowOnScreen);
			auto *p = new QProgressBar(&host);
			p->setOrientation(k.o);
			p->setTextVisible(false);
			p->setRange(0, 4);
			p->setValue(2);
			p->setGeometry(0, 0, cw * k.cols, ch * k.rows);
			host.resize(GridMetrics::cells(k.cols + 1, k.rows + 1));
			host.show();
			QCoreApplication::processEvents();
			CellBuffer b(k.cols + 1, k.rows + 1);
			render_once(host, b);
			// Every line along the bar's LENGTH must be drawn, and all of
			// them must read the same: that is what says the groove is the
			// widget's thickness rather than one cell of it.
			for (int cross = 0; cross < (k.o == Qt::Horizontal ? k.rows
			                                                  : k.cols);
			     ++cross) {
				QString line, first;
				for (int along = 0;
				     along < (k.o == Qt::Horizontal ? k.cols : k.rows);
				     ++along) {
					const Cell &c = k.o == Qt::Horizontal
					    ? b.at(along, cross) : b.at(cross, along);
					line += c.ch.isEmpty() ? QStringLiteral(" ") : c.ch;
				}
				if (line.trimmed().isEmpty()) {
					thick = false;
					if (first_bad.isEmpty())
						first_bad = QStringLiteral("%1 bar: line %2 of its "
						                           "cross axis is blank")
						    .arg(k.o == Qt::Horizontal
						             ? QStringLiteral("horizontal")
						             : QStringLiteral("vertical"))
						    .arg(cross);
					continue;
				}
				for (int along = 0;
				     along < (k.o == Qt::Horizontal ? k.cols : k.rows);
				     ++along) {
					const Cell &a = k.o == Qt::Horizontal
					    ? b.at(along, 0) : b.at(0, along);
					const Cell &d = k.o == Qt::Horizontal
					    ? b.at(along, cross) : b.at(cross, along);
					if (a.ch == d.ch) continue;
					lines_match = false;
					if (first_bad.isEmpty())
						first_bad = QStringLiteral("%1 bar: line %2 differs "
						                           "from the first at %3")
						    .arg(k.o == Qt::Horizontal
						             ? QStringLiteral("horizontal")
						             : QStringLiteral("vertical"))
						    .arg(cross).arg(along);
				}
			}
			host.hide();
			QCoreApplication::processEvents();
		}
		CHECK(thick && lines_match,
		      thick && lines_match
		        ? "a progress bar is as thick as the widget on its cross "
		          "axis, in both orientations, rather than one cell of it "
		          "with the rest of its rect left to the window ground"
		        : QStringLiteral("a progress bar is as thick as the widget on "
		                         "its cross axis -- %1").arg(first_bad)
		              .toUtf8().constData());
	}

	// AND ITS FIGURE IS WHOLE OR ABSENT, never a tail. The label was centred
	// as `c.center().x() - label.size() / 2`, which goes negative when the
	// figure is wider than the bar -- so the leading digits fell outside the
	// widget and what was left read as another number:
	//
	//     value  25%   at 2 cells |5%|    reads as five
	//     value  50%   at 2 cells |0%|    reads as zero
	//     value 100%   at 3 cells |00%|   reads as zero, on a finished job
	//
	// The worst kind of wrong: not a missing mark but a confident wrong one.
	// Two faults in one line -- a label drawn when it does not fit, and a
	// centred START computed as a centre minus half a width, which QRect
	// rounds down so that even a label that fits exactly begins one cell
	// left of the widget.
	//
	// Asserted as a PROPERTY over a sweep rather than as rows: whatever is
	// drawn, the digits on screen must be a prefix of the real figure and
	// either all of it or none. That is what rules out both tails and
	// truncations without this check having to know where a label sits.
	{
		const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
		bool honest = true;
		QString first_bad;
		for (int value : { 5, 25, 50, 100 }) {
			const QString figure = QStringLiteral("%1%").arg(value);
			for (int cols = 1; cols <= 6; ++cols) {
				QWidget host;
				host.setAttribute(Qt::WA_DontShowOnScreen);
				host.resize(GridMetrics::cells(cols + 1, 2));
				auto *p = new QProgressBar(&host);
				p->setRange(0, 100);
				p->setValue(value);
				p->setGeometry(0, 0, cw * cols, ch);
				host.show();
				QCoreApplication::processEvents();
				CellBuffer b(cols + 1, 2);
				render_once(host, b);
				// Whatever of the figure's own characters is on screen, in
				// order. The bar's own glyphs are not digits, so reading the
				// row for digits and percent signs isolates the label.
				QString shown;
				for (int x = 0; x < cols; ++x) {
					const QString g = b.at(x, 0).ch;
					if (g.isEmpty()) continue;
					const QChar ch0 = g.at(0);
					if (ch0.isDigit() || ch0 == QLatin1Char('%')) shown += g;
				}
				// Whole, or nothing. A prefix that is not the whole figure is
				// exactly the "5 for fifty" case, and a suffix is the "0% for
				// fifty" one.
				if (shown.isEmpty() || shown == figure) continue;
				honest = false;
				if (first_bad.isEmpty())
					first_bad = QStringLiteral("%1 at %2 cell(s) shows [%3]")
					                .arg(figure).arg(cols).arg(shown);
				host.hide();
				QCoreApplication::processEvents();
			}
		}
		GridGuard::reset();
		CHECK(honest,
		      honest
		        ? "and a progress bar's figure is whole or absent -- never a "
		          "tail, so a bar too narrow for its number shows its fill "
		          "rather than a different number"
		        : QStringLiteral("and a progress bar's figure is whole or "
		                         "absent -- %1").arg(first_bad)
		              .toUtf8().constData());
	}

	{
		// An indeterminate progress bar. minimum == maximum is Qt's way of
		// saying the length of the job is unknown, and it was drawn as a bar
		// at 0% with "0%" written across it -- which does not read as
		// working, it reads as stalled, the one thing it is not.
		QWidget host;
		host.setAttribute(Qt::WA_DontShowOnScreen);
		auto *busy = new QProgressBar(&host);
		busy->setRange(0, 0);
		busy->setGeometry(0, 0, GridMetrics::cw() * 8, GridMetrics::ch());
		auto *known = new QProgressBar(&host);
		known->setRange(0, 10);
		known->setValue(5);
		known->setGeometry(0, GridMetrics::ch(), GridMetrics::cw() * 8,
		                   GridMetrics::ch());
		host.resize(GridMetrics::cells(12, 3));
		host.show();
		QCoreApplication::processEvents();
		Qtty::CellBuffer buf(12, 3);
		Qtty::render_once(host, buf);
		const QStringList rows = buf.to_text().split(QLatin1Char('\n'));
		// Paired with a bar whose length IS known, so "shows no percentage"
		// is not satisfied by a style that never shows one, and "uses its own
		// shade" is not satisfied by one drawing the same thing everywhere.
		CHECK(rows.value(0).startsWith(QStringLiteral("▒▒▒"))
		      && !rows.value(0).contains(QLatin1Char('%')),
		      "an unknown-length bar says so, and quotes no percentage");
		CHECK(rows.value(1).contains(QLatin1Char('%'))
		      && rows.value(1).contains(QStringLiteral("█")),
		      "while a known one still fills and still says how far");
	}
	{
		// A tab bar down the side is a column of rows, not a rotated strip.
		// Qt hands a West tab its contents size already rotated -- narrow and
		// tall -- so taking that width gave a tab two cells wide and a label
		// elided to "[...", which is what a vertical tab bar rendered as.
		QWidget host;
		host.setAttribute(Qt::WA_DontShowOnScreen);
		auto *tabs = new QTabWidget(&host);
		tabs->setTabPosition(QTabWidget::West);
		tabs->addTab(new QWidget, QStringLiteral("General"));
		tabs->addTab(new QWidget, QStringLiteral("Network"));
		tabs->setGeometry(0, 0, GridMetrics::cw() * 18, GridMetrics::ch() * 5);
		host.resize(GridMetrics::cells(24, 6));
		host.show();
		QCoreApplication::processEvents();
		Qtty::CellBuffer buf(24, 6);
		Qtty::render_once(host, buf);
		const QStringList rows = buf.to_text().split(QLatin1Char('\n'));
		// Whole labels, and one BELOW the other. Either alone is weaker than
		// it looks: a strip that merely fitted would put both on row 0, and a
		// column of elided tabs would stack correctly and say nothing.
		CHECK(rows.value(0).startsWith(QStringLiteral("[General]")),
		      "a west tab bar shows its first label whole");
		CHECK(rows.value(1).startsWith(QStringLiteral("[Network]")),
		      "and the next one on the row below, being a column");
	}

	{
		// A sort indicator. It fell through to the base style, which draws
		// one as a PIXMAP, so it reached the cell painter as an image too
		// small to place and came out as the tiny-icon substitute -- a shaded
		// block. A column sorted ascending and one sorted descending carried
		// the same meaningless mark, which is worse than none: it looks like
		// a rendering fault rather than like information.
		QWidget host;
		host.setAttribute(Qt::WA_DontShowOnScreen);
		auto *view = new QHeaderView(Qt::Horizontal, &host);
		auto *model = new QStandardItemModel(1, 2, view);
		model->setHorizontalHeaderLabels({QStringLiteral("Aa"), QStringLiteral("Bb")});
		view->setModel(model);
		view->setSortIndicatorShown(true);
		view->setGeometry(0, 0, GridMetrics::cw() * 20, GridMetrics::ch());
		host.resize(GridMetrics::cells(24, 2));
		host.show();
		QCoreApplication::processEvents();
		const auto row_for = [&](Qt::SortOrder o) {
			view->setSortIndicator(0, o);
			QCoreApplication::processEvents();
			Qtty::CellBuffer buf(24, 2);
			Qtty::render_once(host, buf);
			return buf.to_text().split(QLatin1Char('\n')).value(0);
		};
		const QString up = row_for(Qt::AscendingOrder);
		const QString down = row_for(Qt::DescendingOrder);
		// The two orders must DIFFER, which is the whole point of the mark
		// and the thing the shaded block could not do. Checking only that an
		// arrow appears would pass for a style that drew the same one both
		// ways.
		CHECK(up.contains(QStringLiteral("▴")) && down.contains(QStringLiteral("▾")),
		      "a sorted column says which way it is sorted");
		CHECK(up != down, "and the two orders do not draw the same mark");
	}

	{
		// A closable tab's close mark, and an arrow-type tool button. Both
		// were predicted by the sort indicator rather than found: anything
		// the base style draws as a pixmap arrives at the cell painter as an
		// image too small to place and comes out as the tiny-icon
		// substitute, so the close button offered a shaded block to click on.
		QWidget host;
		host.setAttribute(Qt::WA_DontShowOnScreen);
		auto *bar = new QTabBar(&host);
		bar->setTabsClosable(true);
		bar->addTab(QStringLiteral("One"));
		bar->setGeometry(0, 0, GridMetrics::cw() * 20, GridMetrics::ch());
		host.resize(GridMetrics::cells(24, 2));
		host.show();
		QCoreApplication::processEvents();
		Qtty::CellBuffer buf(24, 2);
		Qtty::render_once(host, buf);
		const QString row = buf.to_text().split(QLatin1Char('\n')).value(0);
		// The mark AND the absence of the substitute: a style that drew both
		// would satisfy a check for the cross alone, and the shaded block is
		// exactly what this replaced.
		CHECK(row.contains(QStringLiteral("✕")),
		      "a closable tab offers a close mark");
		CHECK(!row.contains(QStringLiteral("▒")),
		      "and not the shaded block a pixmap turns into");
	}
	{
		// An arrow-type tool button -- the scroll and navigation buttons Qt
		// builds, and any QToolButton given an arrowType -- has no text and
		// no icon, and nothing asked what kind of arrow it was, so it drew an
		// empty pair of brackets.
		QWidget host;
		host.setAttribute(Qt::WA_DontShowOnScreen);
		auto *b = new QToolButton(&host);
		host.resize(GridMetrics::cells(12, 3));
		host.show();
		const auto drawn = [&](Qt::ArrowType t) {
			b->setArrowType(t);
			b->setGeometry(0, 0, b->sizeHint().width(), GridMetrics::ch());
			QCoreApplication::processEvents();
			Qtty::CellBuffer buf(12, 3);
			Qtty::render_once(host, buf);
			return buf.to_text().split(QLatin1Char('\n')).value(0).left(3);
		};
		// All four directions, each its own glyph: a button drawing one
		// default arrow passes any check that only asks whether an arrow is
		// there, and the direction is the entire content of this widget.
		CHECK(drawn(Qt::UpArrow) == QStringLiteral("[▴]")
		      && drawn(Qt::DownArrow) == QStringLiteral("[▾]")
		      && drawn(Qt::LeftArrow) == QStringLiteral("[◂]")
		      && drawn(Qt::RightArrow) == QStringLiteral("[▸]"),
		      "an arrow tool button draws the arrow it was given");
		// Measured for it too, or the bracket eats the arrow -- the same
		// pairing the menu marker needed.
		b->setArrowType(Qt::DownArrow);
		CHECK(b->sizeHint().width() == GridMetrics::cw() * 3,
		      "and is measured as one cell of arrow between its brackets");
	}






	// An icon-only toolbar action, which is the common toolbar shape and had
	// nothing to draw at all. SH_ToolButtonStyle is pinned to text-only
	// because a terminal draws no icon, so an action carrying only a picture
	// carried nothing: measured on four actions, "[Cut]" and "[Find]"
	// rendered and the two icon-only ones occupied four cells between them
	// and drew NOTHING.
	//
	// The tool tip is where such an action already keeps its words -- what Qt
	// shows on hover and what a screen reader announces -- so it is what the
	// label falls back to. design.md asks for Compact::IconsToLetters here; a
	// word beats a letter and costs the application nothing new, which is why
	// this is unconditional rather than a hint (section 8).
	{
		QMainWindow win;
		win.setAttribute(Qt::WA_DontShowOnScreen);
		auto *tb = win.addToolBar(QStringLiteral("Main"));
		QPixmap pm(16, 16);
		pm.fill(Qt::red);
		const QIcon icon(pm);
		tb->addAction(icon, QStringLiteral("&Cut"));
		tb->addAction(icon, QString())->setToolTip(QStringLiteral("Copy"));
		tb->addAction(icon, QString());          // no text, no tip: no words
		tb->addAction(QString());                // and no picture
		tb->addAction(QStringLiteral("Find"));
		win.setCentralWidget(new QLabel(QStringLiteral("body")));
		win.resize(GridMetrics::cells(40, 6));
		win.show();
		QCoreApplication::processEvents();
		CellBuffer b(40, 6);
		render_once(win, b);
		const QString row = b.to_text().split(QLatin1Char('\n')).value(0);
		CHECK(row.contains(QStringLiteral("[Copy]")),
		      "an icon-only action falls back to its tool tip");
		// And the one that has no words anywhere is still visibly a control.
		// The bracket-dropping rule written for the dock widget's title
		// buttons made this WORSE before this pair existed: it turned two
		// cells of "[]" into two blank cells, which is an invisible button.
		// Brackets are dropped to buy room for content, so with no content
		// there is nothing to buy.
		// One with no words and a picture has room for the picture, which is
		// a placement and not in the text.
		CHECK(row.contains(QStringLiteral("[]"))
		      && row.contains(QStringLiteral("[  ]")),
		      "and one with no words at all is still visibly a control");
		CHECK(row.contains(QStringLiteral("[Cut]")) && row.contains(QStringLiteral("[Find]")),
		      "while an action with text is untouched");
		GridGuard::reset();
	}



	// design.md section 7's third Tier-2 hint: "qtty.cells" says how many
	// cells a widget needs, in the application's own words, with no branch on
	// target and no call into qtty. Applied as a MINIMUM, which is the
	// non-destructive reading of "this field needs twenty columns" -- fewer
	// makes it useless, more is fine -- so it composes with stretch and feeds
	// the small-terminal policy rather than fighting either.
	//
	// The FIRST check is the one that decides where this is read. design.md
	// section 5.1 says the style reads it, "the style receives the QWidget*".
	// It does, but only for the widgets Qt asks it about, and
	// QStyle::ContentsType has twenty-four values and no entry for a label, a
	// text edit, a view, or an application's own QWidget subclass -- not even
	// for the case the document's own example uses. A style-side reader would
	// silently do nothing for most of a tree. It is read in GridSnap's filter
	// instead, and section 8.8 records the divergence.
	{
		const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
		QWidget d;
		auto *v = new QVBoxLayout(&d);
		auto *lab = new QLabel(QStringLiteral("a label"));
		lab->setProperty("qtty.cells", QSize(20, 1));
		auto *btn = new QPushButton(QStringLiteral("press"));
		btn->setProperty("qtty.cells", QSize(12, 1));
		auto *bad = new QLineEdit(QStringLiteral("edit"));
		bad->setProperty("qtty.cells", QSize(-1, 2));   // half nonsense
		auto *plain = new QLineEdit(QStringLiteral("plain"));   // no property
		auto *late = new QLabel(QStringLiteral("later"));
		v->addWidget(lab);
		v->addWidget(btn);
		v->addWidget(bad);
		v->addWidget(plain);
		v->addWidget(late);
		d.setAttribute(Qt::WA_DontShowOnScreen);
		d.resize(GridMetrics::cells(30, 12));
		d.show();
		QCoreApplication::processEvents();

		CHECK(lab->minimumSize() == QSize(20 * cw, ch),
		      "qtty.cells sizes a QLabel, which the style is never asked about");
		CHECK(btn->minimumSize() == QSize(12 * cw, ch),
		      "and a push button, which it is");
		// A typo must not be half obeyed. The value here is -1 by 2, and the
		// case that matters is not that the -1 is refused -- Qt clamps a
		// negative minimum to zero by itself -- but that the 2 is refused
		// WITH it, so a widget cannot end up two cells tall because its width
		// was misspelt.
		//
		// Two goes at this check, and the sabotage caught both. The first
		// asserted the minimum was non-zero, which no QWidget's default
		// minimumSize() is. The second used QSize(0, 0), which is exactly
		// what setMinimumSize() would have applied anyway -- so removing the
		// guard changed nothing and the check could not see it. A guard is
		// only testable through a value that would do damage if obeyed.
		CHECK(bad->minimumSize() == plain->minimumSize(),
		      "while a half-nonsense size is refused whole");
		// Set after the widget is up, which is the case Polish alone misses.
		late->setProperty("qtty.cells", QSize(8, 2));
		QCoreApplication::processEvents();
		CHECK(late->minimumSize() == QSize(8 * cw, 2 * ch),
		      "and setting it later works too");
		GridGuard::reset();
	}



	// The shape an application asked for, not just the floor. A widget's
	// vertical size policy decides whether a layout stretches it, and most do:
	// a QLineEdit's is Fixed and holds at one row on its own, but a QLabel's
	// is Preferred, so "20x1" became 38x11 -- a one-row annotation stretched
	// over eleven rows with the text floating in the middle.
	//
	// So the width is a floor and the height is exact, which is the rule
	// sizeFromContents() already states: a width is a count of characters and
	// rounding one down truncates text, while a single-line control is one
	// cell tall by construction.
	{
		const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
		QWidget d;
		auto *v = new QVBoxLayout(&d);
		auto *stretchy = new QLabel(QStringLiteral("a label"));
		stretchy->setProperty("qtty.cells", QSize(20, 1));
		v->addWidget(stretchy);
		d.setAttribute(Qt::WA_DontShowOnScreen);
		d.resize(GridMetrics::cells(40, 12));
		d.show();
		QCoreApplication::processEvents();
		// The pair, because either half alone is satisfied by a bug: a fixed
		// size in BOTH axes would hold the height and wrongly refuse the
		// width, and a floor in both would grow the height as it did before.
		CHECK(stretchy->height() == ch,
		      "a one-row hint stays one row however stretchy the widget");
		CHECK(stretchy->width() > 20 * cw,
		      "while its width is a floor and still grows to fill");
		GridGuard::reset();
	}



	// A closable tab, whose close mark was drawn OUTSIDE the tab it closes.
	// Qt sizes a tab wider than its label -- a closable one wider still, to
	// hold the button -- and this style drew "[One]" at the left of it, so the
	// tab bar's base rule filled the rest and the mark landed near the tab's
	// right edge:
	//
	//     [One]-------X-[Two]-------X-
	//
	// which reads as a rule with a cross in it. The existing pair of checks
	// passed throughout: they ask that the mark is present and that no shaded
	// block replaced it, and a mark in the wrong place satisfies both. Found
	// by rendering a form rather than by asking a question about it.
	//
	// Asserted as the relationship that was broken -- the mark is inside the
	// tab's own brackets, and nothing of the base rule is -- rather than as a
	// literal row, which would pin the tab's width.
	{
		QWidget host;
		host.setAttribute(Qt::WA_DontShowOnScreen);
		auto *bar = new QTabBar(&host);
		bar->setTabsClosable(true);
		bar->addTab(QStringLiteral("One"));
		bar->addTab(QStringLiteral("Two"));
		bar->setGeometry(0, 0, GridMetrics::cw() * 30, GridMetrics::ch());
		host.resize(GridMetrics::cells(32, 2));
		host.show();
		QCoreApplication::processEvents();
		CellBuffer b(32, 2);
		render_once(host, b);
		const QString row = b.to_text().split(QLatin1Char('\n')).value(0);
		const int open = row.indexOf(QLatin1Char('['));
		const int close = row.indexOf(QLatin1Char(']'));
		const int mark = row.indexOf(QStringLiteral("✕"));
		const QString tab = open >= 0 && close > open
		                        ? row.mid(open, close - open + 1) : QString();
		CHECK(open >= 0 && mark > open && mark < close
		      && !tab.contains(QStringLiteral("─")),
		      "a closable tab's mark is inside the tab, with no rule between");
	}

	// AND THE MARK CARRIES ITS TAB'S MARKS, which the check above cannot see:
	// it asserts where the close mark SITS and says nothing about how it
	// looks. Measured before the fix, on a selected tab:
	//
	//     glyphs |[Doc            X]|     (X stands for the close mark,
	//     revers |RRRRRRRRRRRRRRRR.R|      which this file may not spell)
	//
	// -- a one-cell hole in the highlight, with the closing bracket after it
	// reversed and the mark itself not. The close button is a widget of its
	// own parented to the QTabBar, so the option handed to
	// PE_IndicatorTabClose carries no State_Selected and with_state() maps
	// only Dim.
	//
	// ASSERTED AS A RELATIONSHIP rather than as a row: every cell of one
	// tab's run shares one set of attributes, whatever that set is. A pinned
	// row would be a fixture about this font's tab width, and a check that
	// the mark is reverse would go stale the day the tab's own marks change
	// -- which is the thing it is here to keep it in step with.
	//
	// Both focus states, because the tab takes Underline as well when the bar
	// owns the keys and a hole in the underline is the same defect one
	// attribute along.
	{
		bool uniform = true, selected_marked = true, other_bare = true;
		QString first_bad;
		for (int focused = 0; focused < 2; ++focused) {
			QWidget host;
			host.setAttribute(Qt::WA_DontShowOnScreen);
			auto *bar = new QTabBar(&host);
			bar->setTabsClosable(true);
			bar->addTab(QStringLiteral("One"));
			bar->addTab(QStringLiteral("Two"));
			bar->setGeometry(0, 0, GridMetrics::cw() * 34, GridMetrics::ch());
			host.resize(GridMetrics::cells(36, 2));
			host.show();
			QCoreApplication::processEvents();
			bar->setCurrentIndex(0);
			if (focused) {
				bar->setFocus();
				Qtty::set_focus_widget(host.focusWidget());
			}
			QCoreApplication::processEvents();
			CellBuffer b(36, 2);
			render_once(host, b);

			// The two runs, found by their brackets rather than by arithmetic
			// on a tab width this check does not own.
			QVector<QPair<int, int>> runs;
			int at = -1;
			for (int x = 0; x < 36; ++x) {
				const QString g = b.at(x, 0).ch;
				if (g == QStringLiteral("[")) at = x;
				else if (g == QStringLiteral("]") && at >= 0) {
					runs.append(qMakePair(at, x));
					at = -1;
				}
			}
			if (runs.size() != 2) {
				uniform = false;
				if (first_bad.isEmpty())
					first_bad = QStringLiteral("focused %1: found %2 tab "
					                           "run(s), wanted 2")
					                .arg(focused).arg(runs.size());
				host.hide();
				QCoreApplication::processEvents();
				continue;
			}
			for (int i = 0; i < 2; ++i) {
				const Attrs want = b.at(runs[i].first, 0).attrs;
				for (int x = runs[i].first; x <= runs[i].second; ++x) {
					if (b.at(x, 0).attrs == want) continue;
					uniform = false;
					if (first_bad.isEmpty())
						first_bad = QStringLiteral("focused %1: tab %2 cell "
						                           "%3 [%4] differs from its "
						                           "own run")
						                .arg(focused).arg(i).arg(x)
						                .arg(b.at(x, 0).ch);
				}
			}
			// And the two runs differ from each other, or "uniform" is
			// satisfied by a bar that marks nothing at all.
			if (!(b.at(runs[0].first, 0).attrs & Attr::Reverse))
				selected_marked = false;
			if (b.at(runs[1].first, 0).attrs & Attr::Reverse)
				other_bare = false;
			host.hide();
			QCoreApplication::processEvents();
		}
		CHECK(selected_marked && other_bare,
		      "the selected tab of a closable bar is marked and the other is "
		      "not, which is what says the sweep below is reading a mark and "
		      "not an empty row");
		CHECK(uniform,
		      uniform
		        ? "and every cell of a tab carries that tab's marks, the "
		          "close mark included, so a selected tab has no hole in its "
		          "highlight -- nor in its underline when the bar has the keys"
		        : QStringLiteral("and every cell of a tab carries that tab's "
		                         "marks, the close mark included -- %1")
		              .arg(first_bad).toUtf8().constData());
	}

	// THE SAME QUESTION FOR A BUTTON'S OWN GLYPH, which is where that lens
	// pointed next: a mark that covers part of a control rather than the
	// region it marks. A focused tool button reversed its LABEL alone --
	// `[Tool]` with four of six cells marked -- while a focused push button
	// reverses all of `<Push>`. Two buttons, two marks, and the guide states
	// one rule for both: "reverse video on the control's own glyph: a push
	// button's brackets, a check box's brackets".
	//
	// TWO OF A KIND IN ONE WINDOW, which is what makes the question askable
	// at all. With a single widget qtty seeds the focus to the first tab stop,
	// so a "focused" and an "unfocused" arm both come back focused and the
	// fixture cannot fail -- measured, and the fourth fixture of that shape
	// found in two days.
	//
	// The check is a relationship between the two buttons rather than a row
	// for each: whatever a focused push button marks of its glyph, a focused
	// tool button marks of its own. A check box is NOT in it -- its glyph is
	// the indicator and the guide says so, which is the case that keeps this
	// from being read as "mark everything".
	{
		const auto marks = [&](int kind, bool *ok) -> QString {
			QWidget win;
			win.setAttribute(Qt::WA_DontShowOnScreen);
			win.resize(GridMetrics::cells(14, 2));
			auto *v = new QVBoxLayout(&win);
			v->setContentsMargins(0, 0, 0, 0);
			v->setSpacing(0);
			const auto make = [kind]() -> QWidget * {
				if (kind == 0) {
					auto *b = new QPushButton(QStringLiteral("Push"));
					b->setFocusPolicy(Qt::StrongFocus);
					return b;
				}
				auto *b = new QToolButton;
				b->setText(QStringLiteral("Tool"));
				b->setFocusPolicy(Qt::StrongFocus);
				return b;
			};
			QWidget *first = make(), *second = make();
			v->addWidget(first);
			v->addWidget(second);
			win.show();
			QCoreApplication::processEvents();
			InputRouter r(&win);
			Compositor comp(&win, &r);
			Qtty::set_current_window(&win);
			first->setFocus();
			Qtty::set_focus_widget(win.focusWidget());
			QCoreApplication::processEvents();
			CellBuffer b(14, 2);
			comp.compose(b);
			QString focused, bare;
			for (int x = 0; x < 14; ++x) {
				const Cell &f = b.at(x, 0), &u = b.at(x, 1);
				const bool glyph = !f.ch.isEmpty()
				                   && f.ch != QStringLiteral(" ");
				if (!glyph) continue;
				focused += (f.attrs & Attr::Reverse) ? QLatin1Char('R')
				                                     : QLatin1Char('.');
				bare += (u.attrs & Attr::Reverse) ? QLatin1Char('R')
				                                  : QLatin1Char('.');
			}
			// The control: the unfocused twin carries nothing, or a fixture
			// where both are focused would satisfy any claim below.
			*ok = !bare.contains(QLatin1Char('R')) && !focused.isEmpty();
			win.hide();
			QCoreApplication::processEvents();
			return focused;
		};
		bool push_ok = false, tool_ok = false;
		const QString push = marks(0, &push_ok);
		const QString tool = marks(1, &tool_ok);
		GridGuard::reset();
		printf("info: a focused push button marks [%s], a tool button [%s]\n",
		       push.toUtf8().constData(), tool.toUtf8().constData());
		CHECK(push_ok && tool_ok,
		      "the unfocused twin of each button carries no mark, which is "
		      "what says the marks below belong to the focus and not to the "
		      "widget");
		CHECK(push == tool && !push.isEmpty(),
		      push == tool && !push.isEmpty()
		        ? "and a focused tool button marks the same share of its own "
		          "glyph a push button does -- brackets and menu arrow "
		          "included, not its label alone"
		        : QStringLiteral("and a focused tool button marks the same "
		                         "share of its own glyph a push button does "
		                         "-- push [%1] tool [%2]").arg(push, tool)
		              .toUtf8().constData());
	}

	// AND THE THIRD OF THE FAMILY: a tree's expander on a selected row. It
	// took with_state() alone, so a selected row was reversed in every cell
	// but that one -- measured on a tree whose top item was current and
	// selected, `.B.BBBBBBBB...` with the hole at the expander.
	//
	// Asserted against the row it sits in rather than against a value: the
	// expander carries the selection its own row carries. Its control is the
	// UNSELECTED row below, whose expander must not -- without which a style
	// that reversed every expander would satisfy the first half.
	//
	// The underline half is deliberately not asserted, because it is
	// deliberately not implemented: Qt hands PE_IndicatorBranch a
	// QStyleOptionViewItem with an INVALID index, so item_view_current()
	// cannot be asked, and the alternative is a third opinion about which
	// item is current. grid_style.cpp records the measurement at that case.
	{
		QWidget win;
		win.setAttribute(Qt::WA_DontShowOnScreen);
		win.resize(GridMetrics::cells(26, 6));
		auto *v = new QVBoxLayout(&win);
		v->setContentsMargins(0, 0, 0, 0);
		auto *tree = new QTreeWidget;
		tree->setHeaderHidden(true);
		auto *first = new QTreeWidgetItem(tree, { QStringLiteral("parent") });
		new QTreeWidgetItem(first, { QStringLiteral("child") });
		first->setExpanded(true);
		auto *second = new QTreeWidgetItem(tree, { QStringLiteral("other") });
		new QTreeWidgetItem(second, { QStringLiteral("kid") });
		second->setExpanded(true);
		v->addWidget(tree);
		win.show();
		QCoreApplication::processEvents();
		InputRouter r(&win);
		Compositor comp(&win, &r);
		Qtty::set_current_window(&win);
		tree->setFocus();
		Qtty::set_focus_widget(win.focusWidget());
		tree->setCurrentItem(first);
		first->setSelected(true);
		QCoreApplication::processEvents();
		CellBuffer b(26, 6);
		comp.compose(b);
		// Find each expander by its glyph, and read the row it is in from a
		// cell of that row's label rather than from a column this check would
		// have to know.
		int found = 0;
		bool marked_with_row = true, control_bare = true;
		QString first_bad;
		for (int y = 0; y < 6; ++y) {
			int at = -1;
			for (int x = 0; x < 26; ++x)
				if (b.at(x, y).ch == QStringLiteral("▾")) at = x;
			if (at < 0) continue;
			++found;
			// A label cell of the same row: the first letter after the
			// expander, whatever column that lands in.
			int label = -1;
			for (int x = at + 1; x < 26 && label < 0; ++x) {
				const QString g = b.at(x, y).ch;
				if (!g.isEmpty() && g != QStringLiteral(" ")
				    && g != QStringLiteral("║"))
					label = x;
			}
			if (label < 0) continue;
			const bool row_reversed = b.at(label, y).attrs & Attr::Reverse;
			const bool exp_reversed = b.at(at, y).attrs & Attr::Reverse;
			if (row_reversed && !exp_reversed) {
				marked_with_row = false;
				if (first_bad.isEmpty())
					first_bad = QStringLiteral("row %1 is reversed and its "
					                           "expander is not").arg(y);
			}
			if (!row_reversed && exp_reversed) {
				control_bare = false;
				if (first_bad.isEmpty())
					first_bad = QStringLiteral("row %1 is not reversed and "
					                           "its expander is").arg(y);
			}
		}
		win.hide();
		QCoreApplication::processEvents();
		GridGuard::reset();
		printf("info: two expanders wanted, %d found\n", found);
		CHECK(found == 2 && control_bare,
		      "a tree with a selected row and an unselected one draws an "
		      "expander on each, and only the selected row's is marked -- "
		      "which is what says the check below reads a selection");
		CHECK(marked_with_row,
		      marked_with_row
		        ? "and a tree's expander carries the selection its own row "
		          "carries, so a selected row has no hole where it sits"
		        : QStringLiteral("and a tree's expander carries the selection "
		                         "its own row carries -- %1").arg(first_bad)
		              .toUtf8().constData());
	}



	// Where the one-number-metric fault does NOT reach, which is worth a check
	// because it is held incidentally rather than by design.
	//
	// Three widgets in a row were wrong because a QStyle metric is one number
	// and a cell is not square: a group box's contents, a popup's panel, a
	// tab's drawn bracket. PM_ScrollBarExtent and PM_SplitterWidth are the
	// same shape of metric -- `cw` used for a HEIGHT when the widget is
	// horizontal -- so the obvious guess is that a horizontal scroll bar is
	// ten pixels tall, half a row.
	//
	// Measured, both are exactly one row -- and the first explanation for that
	// was wrong, which is why the mechanism is named here rather than assumed.
	// It looked like GridSnap: it snaps every child widget's geometry, and a
	// scroll bar and a splitter handle are child widgets. Removing the snap
	// reddened two OTHER checks and left this one green.
	//
	// It is sizeFromContents(), whose snap-up list carries CT_ScrollBar and
	// CT_Splitter: dropping just those two from it reddens this check alone.
	//
	// So the boundary the three broken widgets share is sharper than "a metric
	// is one number": a metric that reaches a widget's own SIZE is caught by
	// the snap-up, and one that describes an inset INSIDE a widget -- a group
	// box's contents, a popup's panel -- or a rectangle the style draws
	// itself -- a tab's bracket -- is not. This pins that dependence: narrow
	// the snap-up list and these go red and say why.
	{
		QWidget d;
		d.setAttribute(Qt::WA_DontShowOnScreen);
		auto *v = new QVBoxLayout(&d);
		auto *area = new QScrollArea;
		area->setFrameShape(QFrame::NoFrame);
		auto *wide = new QLabel(QString(80, QLatin1Char('x')));
		wide->setMinimumWidth(GridMetrics::cw() * 80);
		area->setWidget(wide);
		area->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
		v->addWidget(area);
		auto *split = new QSplitter(Qt::Vertical);
		split->addWidget(new QLabel(QStringLiteral("top")));
		split->addWidget(new QLabel(QStringLiteral("bottom")));
		v->addWidget(split);
		d.resize(GridMetrics::cells(24, 10));
		d.show();
		QCoreApplication::processEvents();
		const int ch = GridMetrics::ch();
		const int bar = area->horizontalScrollBar()->height();
		const int handle = split->count() > 1 && split->handle(1)
		                       ? split->handle(1)->height() : 0;
		CHECK(bar > 0 && bar % ch == 0 && handle > 0 && handle % ch == 0,
		      "a horizontal bar and a splitter handle are whole rows tall");
		GridGuard::reset();
	}



	// The two orientations nothing rendered, which section 0a named as the
	// coverage residue worth taking and which is the shape every defect in the
	// last sweep had: a state that exists in the model and not on the screen.
	//
	// **A vertical slider was drawn upside down.** QSlider sets the option's
	// `upsideDown` to !invertedAppearance() for a vertical slider, so it is
	// true by default and the minimum belongs at the BOTTOM. This style read
	// the orientation and not the flag, and mapped value to row top-down:
	// measured against Qt's own SC_SliderHandle for the same widget, value 0
	// wanted y=84 of a six-row slider and was drawn at row 0, and value 100
	// wanted y=0 and was drawn at row 5. Every vertical slider ran backwards.
	//
	// The pair is the assertion. "The minimum is at the bottom" alone is
	// satisfied by a slider that never moves.
	{
		const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
		const auto thumb_row = [&](int value, Qt::Orientation o, bool inverted) {
			QWidget h;
			h.setAttribute(Qt::WA_DontShowOnScreen);
			auto *sl = new QSlider(o, &h);
			sl->setRange(0, 100);
			sl->setInvertedAppearance(inverted);
			sl->setValue(value);
			if (o == Qt::Vertical) sl->setGeometry(0, 0, cw, ch * 6);
			else                   sl->setGeometry(0, 0, cw * 6, ch);
			h.resize(GridMetrics::cells(8, 7));
			h.show();
			QCoreApplication::processEvents();
			CellBuffer b(8, 7);
			render_once(h, b);
			const QStringList rows = b.to_text().split(QLatin1Char('\n'));
			if (o == Qt::Vertical) {
				for (int y = 0; y < rows.size(); ++y)
					if (rows[y].startsWith(QStringLiteral("●"))) return y;
			} else {
				return int(rows.value(0).indexOf(QStringLiteral("●")));
			}
			return -1;
		};
		const int v_min = thumb_row(0, Qt::Vertical, false);
		const int v_max = thumb_row(100, Qt::Vertical, false);
		CHECK(v_min > v_max && v_max == 0,
		      "a vertical slider puts its minimum at the bottom");
		// The horizontal one is left alone, and inverting it is the same
		// question with the same answer -- the flag, not the orientation.
		const int h_min = thumb_row(0, Qt::Horizontal, false);
		const int h_max = thumb_row(100, Qt::Horizontal, false);
		const int h_inv_min = thumb_row(0, Qt::Horizontal, true);
		CHECK(h_min < h_max && h_min == 0 && h_inv_min == h_max,
		      "while a horizontal one runs left to right, or inverted if asked");
		GridGuard::reset();
	}

	// A VERTICAL indeterminate progress bar, the other orientation section 0a
	// named. Paired the way the horizontal check above is: against a bar whose
	// length IS known, so "shows no percentage" is not satisfied by a style
	// that never shows one.
	{
		const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
		QWidget host;
		host.setAttribute(Qt::WA_DontShowOnScreen);
		auto *busy = new QProgressBar(&host);
		busy->setOrientation(Qt::Vertical);
		busy->setRange(0, 0);
		busy->setGeometry(0, 0, cw * 2, ch * 6);
		auto *known = new QProgressBar(&host);
		known->setOrientation(Qt::Vertical);
		known->setRange(0, 100);
		known->setValue(40);
		// Three cells, not two. "40%" is three characters, and at two the
		// only reason this ever passed was that Channel A had no bound and
		// wrote the third into the widget beside it. Bounding the style to
		// its widget turned that into a truncated "40", which is the honest
		// rendering of a two-cell bar -- so the fixture is what was wrong,
		// and the claim it makes needs a bar wide enough to make it.
		known->setGeometry(cw * 4, 0, cw * 3, ch * 6);
		host.resize(GridMetrics::cells(8, 7));
		host.show();
		QCoreApplication::processEvents();
		CellBuffer b(8, 7);
		render_once(host, b);
		const QString frame = b.to_text();
		// The busy bar's OWN columns, not the whole frame: the first version
		// asked that the frame does not contain "0%", and the bar beside it
		// says "40%".
		QString busy_col;
		for (const QString &line : frame.split(QLatin1Char('\n')))
			busy_col += line.left(2);
		bool digit = false;
		for (QChar ch2 : busy_col) if (ch2.isDigit()) digit = true;
		CHECK(busy_col.contains(QStringLiteral("▒")) && !digit,
		      "a vertical indeterminate bar shades and shows no percentage");
		CHECK(frame.contains(QStringLiteral("40%")),
		      "while one whose length is known still says it");
		GridGuard::reset();
	}



	// Wide clusters through the widgets, which nothing had rendered. The
	// elision helper counts cells and was tested for it, but that is Channel A
	// -- GridStyle writing clusters into cells. Channel B places glyphs by
	// PIXEL position, and a wide cluster is not two cells wide in pixels.
	//
	// Measured on this machine: 'M' advances 10.0, exactly one cell, and a CJK
	// character advances **16.0**, not 20. Three of them end at pixel 48 where
	// six cells end at 60, so Qt starts the next run at 48 -- inside the third
	// cluster's own cells -- and a QLineEdit holding CJK followed by Latin
	// **lost a character**: written, then overwritten.
	//
	// drawTextItem() continues a run from where the last one ended in cells.
	// The assertion is the cell contents rather than the joined text, because
	// to_text() cannot show a width-2 cluster sitting in one cell and the
	// widths summing wrong is exactly the corruption.
	{
		const QString cjk = QString::fromUtf8("\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e");
		QWidget d;
		d.setAttribute(Qt::WA_DontShowOnScreen);
		auto *v = new QVBoxLayout(&d);
		v->setContentsMargins(0, 0, 0, 0);
		v->setSpacing(0);
		// The fixture that reproduced it, kept whole rather than reduced: a
		// two-widget version of this passed with the fix REMOVED, because the
		// collision depends on where Qt puts each run and that moves with the
		// layout. A reduction that stops reproducing is not a reduction.
		const QString mixed = QString::fromUtf8("ab\xe6\x97\xa5\xe6\x9c\xac cd");
		v->addWidget(new QLabel(cjk));                       // Channel A
		v->addWidget(new QPushButton(mixed));
		v->addWidget(new QLineEdit(cjk + QStringLiteral("xy")));   // Channel B
		auto *lw = new QListWidget;
		lw->setFrameShape(QFrame::NoFrame);
		lw->addItem(mixed);
		v->addWidget(lw);
		auto *tabs = new QTabBar;
		tabs->addTab(cjk);
		v->addWidget(tabs);
		d.resize(GridMetrics::cells(20, 10));
		d.show();
		QCoreApplication::processEvents();
		CellBuffer b(20, 10);
		render_once(d, b);
		// Every row still spans exactly the buffer: a width-2 cluster written
		// into one cell breaks this sum, and nothing in the text would show it.
		bool spans = true;
		for (int y = 0; y < b.rows(); ++y) {
			int sum = 0;
			for (int x = 0; x < b.cols(); ++x) sum += b.at(x, y).width;
			if (sum != b.cols()) spans = false;
		}
		// And the edit's row carries all three clusters, each two cells wide.
		int wide_on_edit = 0;
		for (int x = 0; x < b.cols(); ++x)
			if (b.at(x, 2).width == 2) ++wide_on_edit;
		// True and worth holding, but NOT the discriminating half: under the
		// sabotage this stayed green, because the overwrite replaces a lead
		// cell with a one-cell glyph and leaves the stray continuation, so the
		// sum still comes to the buffer's width. The count below is what fails.
		CHECK(spans, "wide clusters leave every row spanning its full width");
		CHECK(wide_on_edit == 3,
		      "and a line edit keeps every one of them, not the ones that fit "
		      "the font's advance");
		GridGuard::reset();
	}



	// ---- focus is visible, for every widget that can take it ----
	{
		// A keyboard user in a terminal has no pointer to hover with and no
		// window manager to tell them which control is live. Measured
		// 2026-09-01, with focus moved to each widget in turn and the whole
		// frame compared cell by cell INCLUDING attributes: only the push
		// button changed anything it owned. What hid it was the terminal's
		// hardware cursor, which landed on every widget because design.md
		// 5.5's test for "has a caret" -- a valid ImCursorRectangle -- is one
		// every QWidget answers.
		//
		// This asserts the property a user has, not the mechanism: a focused
		// widget is distinguishable, by its own cells or by the cursor. The
		// line edit is distinguished by the cursor alone and that is correct,
		// so a check demanding changed cells everywhere would have to make an
		// exception for it and would then be asserting the implementation.
		QWidget win;
		win.setAttribute(Qt::WA_DontShowOnScreen);
		auto *v = new QVBoxLayout(&win);
		v->setContentsMargins(0, 0, 0, 0);
		v->setSpacing(0);

		struct Row { const char *what; QWidget *w; };
		QVector<Row> rows;
		auto add = [&](const char *what, QWidget *w) {
			v->addWidget(w);
			rows.append(Row{ what, w });
		};
		auto *anchor = new QPushButton(QStringLiteral("Anchor"));
		add("push button", anchor);
		add("line edit",   new QLineEdit(QStringLiteral("text")));
		add("check box",   new QCheckBox(QStringLiteral("Wrap")));
		add("radio",       new QRadioButton(QStringLiteral("One")));
		auto *combo = new QComboBox;
		combo->addItems({ QStringLiteral("one"), QStringLiteral("two") });
		add("combo box",   combo);
		add("spin box",    new QSpinBox);
		add("slider",      new QSlider(Qt::Horizontal));
		auto *list = new QListWidget;
		list->addItems({ QStringLiteral("alpha"), QStringLiteral("beta") });
		list->setFixedHeight(3 * GridMetrics::ch());
		add("list widget", list);
		auto *tabs = new QTabWidget;
		tabs->addTab(new QWidget, QStringLiteral("One"));
		tabs->addTab(new QWidget, QStringLiteral("Two"));
		tabs->setFixedHeight(3 * GridMetrics::ch());
		add("tab widget",  tabs);
		auto *bar = new QScrollBar(Qt::Horizontal);
		bar->setRange(0, 100);
		add("scroll bar",  bar);

		win.resize(GridMetrics::cells(24, 18));
		win.show();
		QCoreApplication::processEvents();

		InputRouter router(&win);
		Compositor comp(&win, &router);

		// Glyphs AND attributes, per row. An earlier version compared
		// to_text(), which carries glyphs only -- and focus is spelled with
		// Attr::Reverse, which to_text() cannot see, so every widget came
		// back "identical" including the push button that already had a
		// focus rendering.
		auto shoot = [&](QWidget *focus, QString *out_cursor) {
			focus->setFocus();
			// Asked of the WINDOW, which is what Application and InputRouter
			// do. A QTabWidget forwards focus to its tab bar through a focus
			// proxy, so taking the widget setFocus was called on named one
			// the style never draws.
			set_focus_widget(win.focusWidget());
			QCoreApplication::processEvents();
			CellBuffer b(24, 18);
			comp.compose(b);
			*out_cursor = comp.cursor_cell()
			    ? QStringLiteral("%1,%2").arg(comp.cursor_cell()->x())
			                             .arg(comp.cursor_cell()->y())
			    : QStringLiteral("none");
			QVector<QString> sig;
			for (int y = 0; y < b.rows(); ++y) {
				QString line;
				for (int x = 0; x < b.cols(); ++x) {
					const Cell &c = b.at(x, y);
					line += c.ch.isEmpty() ? QStringLiteral(".") : c.ch;
					if (c.attrs & Attr::Reverse)   line += QLatin1Char('R');
					if (c.attrs & Attr::Bold)      line += QLatin1Char('B');
					if (c.attrs & Attr::Underline) line += QLatin1Char('U');
					if (c.attrs & Attr::Dim)       line += QLatin1Char('D');
				}
				sig.append(line);
			}
			return sig;
		};

		QString base_cur;
		const QVector<QString> base = shoot(anchor, &base_cur);
		int invisible = 0;
		for (const Row &r : rows) {
			if (r.w == anchor) continue;
			QString cur;
			const QVector<QString> shot = shoot(r.w, &cur);
			// Restricted to the rows the widget itself occupies, so that
			// "something changed" cannot be satisfied by the ANCHOR losing
			// its own highlight -- which happens on every one of these and
			// would make the check pass whatever the widget did.
			const QRect g(r.w->mapTo(&win, QPoint()), r.w->size());
			bool own = false;
			for (int y = g.top() / GridMetrics::ch();
			     y <= g.bottom() / GridMetrics::ch() && y < shot.size(); ++y)
				if (base[y] != shot[y]) own = true;
			if (!own && cur == base_cur) {
				printf("FAIL: every widget that can take focus shows that"
				       " it has it -- focus on a %s shows nothing at"
				       " all\n", r.what);
				++invisible;
			}
		}
		fails += invisible;
		if (!invisible)
			printf("PASS: every widget that can take focus shows that it has it\n");

		// And the cursor is a caret, not a focus marker. It says "type here",
		// and a screen reader says so out loud; parking it in the middle of a
		// slider's track is a statement, not a decoration.
		int stray = 0;
		for (const Row &r : rows) {
			QString cur;
			shoot(r.w, &cur);
			const bool edits = r.w->testAttribute(Qt::WA_InputMethodEnabled);
			if (!edits && cur != QStringLiteral("none")) {
				printf("FAIL: and the terminal's cursor goes only where text"
				       " is edited -- a %s is not a text field and got it"
				       " at %s\n", r.what, qPrintable(cur));
				++stray;
			}
			if (edits && cur == QStringLiteral("none")) {
				printf("FAIL: and the terminal's cursor goes only where text"
				       " is edited -- a %s edits text and got none\n",
				       r.what);
				++stray;
			}
		}
		fails += stray;
		if (!stray)
			printf("PASS: and the terminal's cursor goes only where text is edited\n");
		GridGuard::reset();
	}


	// ---- the terminal cursor sits where typing goes ----
	{
		// Measured 2026-09-01: it sat one cell to the LEFT of that, on the
		// character before the caret, and on a spin box it sat on the
		// bracket. What Qt returns from ImCursorRectangle is the caret's
		// REPAINT rectangle rather than the caret -- a QLineEdit inflates it
		// five pixels either side so a redraw covers the glyph beside it --
		// and the compositor was reading its top-left corner.
		//
		// Asserted as relationships, because the absolute column depends on
		// the bracket the style draws and on the font: the caret at the start
		// of the text is on the first text cell, the caret at the end is one
		// cell past the last, and each step of one character is one cell.
		QWidget win;
		win.setAttribute(Qt::WA_DontShowOnScreen);
		auto *v = new QVBoxLayout(&win);
		v->setContentsMargins(0, 0, 0, 0);
		v->setSpacing(0);
		auto *le = new QLineEdit(QStringLiteral("abcdef"));
		v->addWidget(le);
		// One row exactly. At two, the layout has 38 pixels for a 19-pixel
		// field whose vertical policy is Fixed, centres it at y = 9, and the
		// grid guard reports the fixture rather than the code.
		win.resize(GridMetrics::cells(12, 1));
		win.show();
		QCoreApplication::processEvents();
		InputRouter router(&win);
		Compositor comp(&win, &router);

		QVector<int> col;
		int first = -1, last = -1;
		for (int at = 0; at <= 6; ++at) {
			le->setCursorPosition(at);
			le->setFocus();
			set_focus_widget(win.focusWidget());
			QCoreApplication::processEvents();
			CellBuffer b(12, 1);
			comp.compose(b);
			if (at == 0)
				for (int x = 0; x < b.cols(); ++x) {
					const QString &g = b.at(x, 0).ch;
					if (g == QStringLiteral("a")) first = x;
					if (g == QStringLiteral("f")) last = x;
				}
			col.append(comp.cursor_cell() ? comp.cursor_cell()->x() : -1);
		}
		// The fixture has to have drawn the text, or every claim below is
		// about a blank row. "abcdef" is six distinct letters for exactly
		// this reason -- a repeated one would make "the last f" ambiguous.
		CHECK(first >= 0 && last == first + 5,
		      "the field drew its six characters before the caret was asked about");
		CHECK(col.value(0) == first,
		      "the caret at the start of the text is on the first character's cell");
		CHECK(col.value(6) == last + 1,
		      "and at the end it is one cell past the last, where typing goes");
		bool step = true;
		for (int i = 1; i < col.size(); ++i)
			if (col[i] != col[i - 1] + 1) step = false;
		CHECK(step, "and one character of movement is one cell of movement");
	}
	{
		// A spin box reaches the same code by a different road: it forwards
		// the query to its inner editor verbatim, so the rectangle arrives in
		// the editor's coordinates and the compositor has to find which
		// widget answered. Its editor reported 10x20+-3+0 -- a rectangle
		// beginning three pixels outside the spin box -- and the left-corner
		// reading put the cursor on the opening bracket.
		QWidget win;
		win.setAttribute(Qt::WA_DontShowOnScreen);
		auto *v = new QVBoxLayout(&win);
		v->setContentsMargins(0, 0, 0, 0);
		v->setSpacing(0);
		auto *spin = new QSpinBox;
		spin->setRange(0, 999);
		spin->setValue(42);
		v->addWidget(spin);
		win.resize(GridMetrics::cells(12, 1));
		win.show();
		QCoreApplication::processEvents();
		InputRouter router(&win);
		Compositor comp(&win, &router);
		spin->setFocus();
		set_focus_widget(win.focusWidget());
		QCoreApplication::processEvents();
		CellBuffer b(12, 1);
		comp.compose(b);
		int digit = -1;
		for (int x = 0; x < b.cols() && digit < 0; ++x)
			if (b.at(x, 0).ch == QStringLiteral("4")) digit = x;
		CHECK(digit > 0, "a spin box drew its value inside its brackets");
		CHECK(comp.cursor_cell() && comp.cursor_cell()->x() == digit,
		      "and its cursor is in the field rather than on the bracket");
	}


	// ---- disabled looks disabled, and says so once ----
	{
		// Measured 2026-09-01, thirteen widgets disabled one at a time. Both
		// channels marked the state and they marked it DIFFERENTLY: GridStyle
		// wrote Attr::Dim and left the colour alone, while everything drawn
		// through QPainter -- a label's text, a field's contents, a check
		// box's own label, a list's rows -- came out as a hard 24-bit
		// #bebebe with no attribute. role_of() asked the palette's current
		// colour group only, so the Disabled group matched no role and fell
		// through as "a colour the application chose".
		//
		// #bebebe is Fusion's grey for a light desktop: nearly invisible on a
		// light terminal, brighter than ordinary text on a dark one, so
		// "disabled" read as "emphasised" on half the terminals in use.
		//
		// The first version of this probe recorded the glyph and the Dim
		// attribute and not the colour, and reported that a disabled QLabel
		// and QLineEdit changed NOTHING. They changed colour. A signature
		// that cannot see the field the bug is in reports the fixture.
		QWidget win;
		win.setAttribute(Qt::WA_DontShowOnScreen);
		auto *v = new QVBoxLayout(&win);
		v->setContentsMargins(0, 0, 0, 0);
		v->setSpacing(0);

		struct Row { const char *what; QWidget *w; };
		QVector<Row> rows;
		auto add = [&](const char *what, QWidget *w) {
			v->addWidget(w);
			rows.append(Row{ what, w });
		};
		add("push button", new QPushButton(QStringLiteral("OK")));
		add("line edit",   new QLineEdit(QStringLiteral("text")));
		auto *cb = new QCheckBox(QStringLiteral("Wrap"));
		cb->setChecked(true);
		add("check box",   cb);
		add("radio",       new QRadioButton(QStringLiteral("One")));
		auto *combo = new QComboBox;
		combo->addItems({ QStringLiteral("one"), QStringLiteral("two") });
		add("combo box",   combo);
		add("spin box",    new QSpinBox);
		auto *sl = new QSlider(Qt::Horizontal);
		sl->setValue(40);
		add("slider",      sl);
		auto *pb = new QProgressBar;
		pb->setValue(40);
		add("progress",    pb);
		auto *bar = new QScrollBar(Qt::Horizontal);
		bar->setRange(0, 100);
		add("scroll bar",  bar);
		auto *tool = new QToolBar;
		tool->addAction(QStringLiteral("Cut"));
		add("tool bar",    tool);
		auto *list = new QListWidget;
		list->addItems({ QStringLiteral("alpha"), QStringLiteral("beta") });
		list->setFixedHeight(3 * GridMetrics::ch());
		add("list widget", list);

		win.resize(GridMetrics::cells(24, 14));
		win.show();
		QCoreApplication::processEvents();

		// glyphs, undimmed, true-coloured -- over the rows one widget owns
		// ALONE. "Owns" was every row its rect touches, which is only the
		// same thing while no two widgets share one: this layout sets spacing
		// to zero on purpose, and measured, the progress bar's rect runs
		// y=133..170 and the scroll bar's y=163..181, so both claim cell row
		// 8. A full-width scan of that row hands one widget's cells to the
		// other, and the sweep then reports a disabled scroll bar with half
		// its cells undimmed because the ENABLED bar above it painted there.
		//
		// It went unnoticed because the progress bar used to paint one row of
		// its two-row rect, leaving the shared row blank -- so this check was
		// passing on the strength of a widget under-painting, and reddened
		// the day that was fixed. Which is the sabotage rule arriving from
		// the other direction: a check can be held up by a defect elsewhere,
		// and fixing that defect is what reveals it.
		//
		// The overlap itself is a finding about GridSnap and is recorded
		// rather than worked around -- section 11's own risk, "whether
		// closing a layout's gap can overlap two widgets", measured. This
		// check declines to be the place that answers it: it counts the rows
		// no other widget in the list claims, which is exactly the population
		// its question is about.
		auto survey = [&](const QRect &g, const QWidget *self,
		                  int *glyphs, int *undimmed, int *rgb) {
			QCoreApplication::processEvents();
			CellBuffer b(24, 14);
			render_once(win, b);
			*glyphs = *undimmed = *rgb = 0;
			for (int y = g.top() / GridMetrics::ch();
			     y <= g.bottom() / GridMetrics::ch() && y < b.rows(); ++y) {
				bool shared = false;
				for (const Row &other : rows) {
					if (other.w == self) continue;
					const QRect o(other.w->mapTo(&win, QPoint()),
					              other.w->size());
					if (y >= o.top() / GridMetrics::ch()
					    && y <= o.bottom() / GridMetrics::ch())
						shared = true;
				}
				if (shared) continue;
				for (int x = 0; x < b.cols(); ++x) {
					const Cell &c = b.at(x, y);
					if (c.ch.isEmpty() || c.ch == QStringLiteral(" ")) continue;
					++*glyphs;
					if (!(c.attrs & Attr::Dim)) ++*undimmed;
					if (c.fg.kind() == Color::Rgb) ++*rgb;
				}
			}
		};

		int bad_dim = 0, bad_rgb = 0, bad_enabled = 0;
		for (const Row &r : rows) {
			const QRect g(r.w->mapTo(&win, QPoint()), r.w->size());
			int glyphs = 0, undimmed = 0, rgb = 0;

			// The paired half: while it is ENABLED, nothing is dim. Without
			// it, a library that dimmed everything unconditionally would
			// satisfy every claim below.
			survey(g, r.w, &glyphs, &undimmed, &rgb);
			if (glyphs == 0 || undimmed != glyphs) {
				printf("FAIL: an enabled widget is drawn at full brightness"
				       " -- a %s has %d of %d glyphs dim\n",
				       r.what, glyphs - undimmed, glyphs);
				++bad_enabled;
			}

			r.w->setEnabled(false);
			survey(g, r.w, &glyphs, &undimmed, &rgb);
			r.w->setEnabled(true);
			if (glyphs == 0 || undimmed != 0) {
				printf("FAIL: and every cell of a disabled one is dim, both"
				       " channels -- a %s has %d of %d undimmed\n",
				       r.what, undimmed, glyphs);
				++bad_dim;
			}
			// The half that found the bug. Disabling must not turn a themed
			// colour into a literal one: section 6 spends true colour only on
			// a colour no palette role explains, and the Disabled group's
			// grey has a role like any other.
			if (rgb != 0) {
				printf("FAIL: and disabling spends no true colour -- a %s"
				       " spends it on %d cell(s)\n", r.what, rgb);
				++bad_rgb;
			}
		}
		fails += bad_enabled + bad_dim + bad_rgb;
		if (!bad_enabled)
			printf("PASS: an enabled widget is drawn at full brightness\n");
		if (!bad_dim)
			printf("PASS: and every cell of a disabled one is dim, both channels\n");
		if (!bad_rgb)
			printf("PASS: and disabling spends no true colour\n");
		GridGuard::reset();
	}


	// ---- a control draws inside the widget it was given ----
	{
		// Measured 2026-09-01 over twelve widget kinds at six sizes each,
		// with each widget's minimum cleared first so the rectangle asked
		// for is the rectangle it got -- the first version of the probe did
		// not clear it, and every overdraw it reported was setGeometry()
		// clamping to the minimum and the probe comparing against the wrong
		// rectangle.
		//
		// What it found: a one-cell QPushButton wrote "<OK>" and put three
		// cells of it in whatever sat beside it, a one-row QGroupBox spent
		// twelve cells outside itself, a QTabBar drew its tabs at their own
		// widths whatever the bar's width was. Section 7.7 had one instance
		// of this recorded as a fault in its own right; it is one fault, and
		// CellBuffer's clip is the bound rather than a dozen corrections.
		//
		// These are the kinds Channel A alone draws, so the bound is the
		// whole answer for them. Four others still overdraw through Channel
		// B -- a check box's and a radio's own label, a combo box, a group
		// box, and a list view's frame -- and section 7.8 carries that as
		// the next piece rather than this check pretending otherwise.
		const int cols = 24, rows = 8;
		struct Case { const char *what; std::function<QWidget *()> make; };
		QVector<Case> cases;
		auto one = [&](const char *what, std::function<QWidget *()> make) {
			cases.append(Case{ what, make });
		};
		one("push button", [] { return new QPushButton(QStringLiteral("OK")); });
		one("line edit", [] { return new QLineEdit(QStringLiteral("text")); });
		one("spin box", [] { return new QSpinBox; });
		one("slider", [] { return new QSlider(Qt::Horizontal); });
		one("progress", [] {
			auto *p = new QProgressBar;
			p->setValue(40);
			return p;
		});
		one("scroll bar", [] { return new QScrollBar(Qt::Horizontal); });
		// The four that used to leak one cell of label into the widget next
		// door, and the list whose scroll bar landed on the row above. Both
		// causes are fixed -- an off-by-one in the engine's clip rounding and
		// a bound that stopped at the widget instead of its ancestors -- so
		// they belong in the same list as the rest rather than in a comment
		// explaining why they are exempt.
		one("check box", [] { return new QCheckBox(QStringLiteral("Wrap")); });
		one("radio", [] { return new QRadioButton(QStringLiteral("One")); });
		one("combo box", [] {
			auto *c = new QComboBox;
			c->addItem(QStringLiteral("one"));
			return c;
		});
		one("group box", [] { return new QGroupBox(QStringLiteral("Box")); });
		one("list widget", [] {
			auto *l = new QListWidget;
			l->addItems({ QStringLiteral("alpha"), QStringLiteral("beta") });
			return l;
		});

		const QVector<QSize> sizes = { QSize(1, 1), QSize(2, 1), QSize(3, 1),
			                           QSize(1, 2), QSize(2, 2), QSize(6, 1) };
		int leaked = 0, drew = 0;
		for (const Case &c : cases) {
			for (const QSize &sz : sizes) {
				QWidget host;
				host.setAttribute(Qt::WA_DontShowOnScreen);
				host.resize(GridMetrics::cells(cols, rows));
				host.show();
				QCoreApplication::processEvents();
				CellBuffer empty(cols, rows);
				render_once(host, empty);

				QWidget *w = c.make();
				w->setParent(&host);
				w->setMinimumSize(0, 0);
				// Two cells in and two down, so an overdraw has room to show
				// on every side rather than falling off the buffer, where
				// CellBuffer would absorb it and the check would see nothing.
				w->setGeometry(2 * GridMetrics::cw(), 2 * GridMetrics::ch(),
				               sz.width() * GridMetrics::cw(),
				               sz.height() * GridMetrics::ch());
				w->show();
				QCoreApplication::processEvents();
				CellBuffer b(cols, rows);
				render_once(host, b);

				const QRect g = w->geometry();
				const QRect own(g.x() / GridMetrics::cw(), g.y() / GridMetrics::ch(),
				                g.width() / GridMetrics::cw(),
				                g.height() / GridMetrics::ch());
				int inside = 0, outside = 0;
				for (int y = 0; y < rows; ++y)
					for (int x = 0; x < cols; ++x) {
						const Cell &n = b.at(x, y), &o = empty.at(x, y);
						if (n.ch == o.ch && n.attrs == o.attrs) continue;
						if (own.contains(QPoint(x, y))) ++inside; else ++outside;
					}
				if (outside) {
					printf("FAIL: and none of them wrote a cell outside its"
					       " own rectangle -- a %dx%d %s wrote %d\n",
					       sz.width(), sz.height(), c.what, outside);
					++leaked;
				}
				drew += inside;
			}
			GridGuard::reset();
		}
		fails += leaked;
		// The paired half. Every one of these could satisfy "drew nothing
		// outside itself" by drawing nothing at all, and three of the twelve
		// kinds measured DO come out blank at some sizes -- so a check
		// without this would be green on a style that had stopped working.
		CHECK(drew >= 60, "the widgets that must not overdraw drew something");
		if (!leaked)
			printf("PASS: and none of them wrote a cell outside its own rectangle\n");
	}


	// ---- a frame that does not fit is not drawn somewhere it does ----
	{
		// The clip on CellBuffer bounded put_cluster(), text() and fill() and
		// left draw_box() alone, because draw_box() writes through at() --
		// the RAW accessor, deliberately unclipped, since reads use it too.
		// So every box in the library stayed unbounded, and a probe found it
		// at once: a QGroupBox six cells wide and one row TALL drew a
		// complete twelve-cell box on the two rows below itself, because
		// subControlRect hands it a frame rect needing a height it does not
		// have. The clip had caught the group box's title and not its frame.
		const int cols = 16, rows = 6;
		QWidget host;
		host.setAttribute(Qt::WA_DontShowOnScreen);
		host.resize(GridMetrics::cells(cols, rows));
		host.show();
		QCoreApplication::processEvents();
		CellBuffer empty(cols, rows);
		render_once(host, empty);

		auto *box = new QGroupBox(QStringLiteral("Box"), &host);
		box->setMinimumSize(0, 0);
		box->setGeometry(2 * GridMetrics::cw(), 2 * GridMetrics::ch(),
		                 6 * GridMetrics::cw(), 1 * GridMetrics::ch());
		box->show();
		QCoreApplication::processEvents();
		CellBuffer b(cols, rows);
		render_once(host, b);

		// Box-drawing characters specifically, on the rows the widget does
		// not own. Counting every changed cell would fold in the one-cell
		// text overhang that CellPaintEngine still produces by its own
		// stated rule -- a different question, in section 7.2 -- and this
		// check would then be about two things and diagnose neither.
		int frame_outside = 0, frame_inside = 0;
		for (int y = 0; y < rows; ++y)
			for (int x = 0; x < cols; ++x) {
				const QString &g = b.at(x, y).ch;
				if (g.isEmpty()) continue;
				const char32_t u = g.at(0).unicode();
				if (u < 0x2500 || u > 0x257f) continue;      // Box Drawing
				if (y == 2) ++frame_inside; else ++frame_outside;
			}
		CHECK(frame_outside == 0,
		      "a group box too short for a frame draws none of it elsewhere");
		// x() >= 0, not !isNull(): findText returns {-1,-1} when it finds
		// nothing, and QPoint::isNull() asks whether both are ZERO -- so the
		// obvious spelling is true whether the text is there or not.
		CHECK(findText(b, QStringLiteral("Box")).x() >= 0,
		      "and still says its name, which is the part that fits");
		// AND NONE OF IT ON ITS OWN ROW EITHER, which is what `frame_inside`
		// was computed for and then `(void)`-ed away. The check above is
		// about ELSEWHERE, and elsewhere is not where a one-row box would
		// draw: `draw_box()` refuses a rectangle under two rows and the
		// design leans on that refusal -- a one-row control is BRACKETED
		// precisely because "at one row a frame cannot say so", which this
		// file says of the line edit, the combo and the spin box.
		//
		// Nothing asserted the refusal. Measured: with draw_box()'s
		// `c.height() < 2` floor removed, box-drawing glyphs appear on the
		// box's own row, `frame_outside` stays 0 and the check above passes.
		// So the voided variable was the control for the floor all along.
		printf("info: a one-row group box draws %d box glyph(s) on its own"
		       " row and %d elsewhere\n", frame_inside, frame_outside);
		CHECK(frame_inside == 0,
		      "and none of it on its own row either, a box too short to say"
		      " it is one drawing no box at all");

		// The pairing, and the first attempt at it was not one. "Still says
		// its name" survives draw_box() drawing nothing at all, because a
		// group box's title comes through Channel B -- sabotaging draw_box
		// to a no-op left that check green. What pairs with "no frame
		// outside" is a frame INSIDE, at a size with room for one.
		box->setGeometry(2 * GridMetrics::cw(), 2 * GridMetrics::ch(),
		                 6 * GridMetrics::cw(), 3 * GridMetrics::ch());
		QCoreApplication::processEvents();
		CellBuffer tall(cols, rows);
		render_once(host, tall);
		// COUNTED AND BOUNDED, because `frame_seen >= 8` was a literal that
		// could not see a frame with holes in it. A 6x3 group box draws its
		// frame 6 wide and 2 tall below the title row -- a perimeter of
		// exactly 12 -- so a bound of 8 passes a box missing four of its
		// cells, which is the "border that draws one of its four sides"
		// class 8.645 and 8.650 spent a day on.
		//
		// Asserted against the perimeter of the rectangle the glyphs
		// THEMSELVES span, rather than against 12. That needs no arithmetic
		// about where a group box puts its frame, it stays true if the
		// geometry moves, and it is the property actually wanted: the box is
		// closed. A frame with a gap spans the same rectangle and has fewer
		// glyphs in it, so the equality fails.
		int frame_seen = 0, lo_x = cols, hi_x = -1, lo_y = rows, hi_y = -1;
		for (int y = 0; y < rows; ++y)
			for (int x = 0; x < cols; ++x) {
				const QString &g = tall.at(x, y).ch;
				if (g.isEmpty()) continue;
				const char32_t u = g.at(0).unicode();
				if (u < 0x2500 || u > 0x257f) continue;
				++frame_seen;
				lo_x = qMin(lo_x, x);
				hi_x = qMax(hi_x, x);
				lo_y = qMin(lo_y, y);
				hi_y = qMax(hi_y, y);
			}
		const int bw = hi_x - lo_x + 1, bh = hi_y - lo_y + 1;
		const int perimeter = (bw >= 2 && bh >= 2)
		                    ? 2 * bw + 2 * bh - 4 : 0;
		printf("info: a 6x3 group box draws %d box glyph(s) spanning %dx%d,"
		       " a complete perimeter being %d\n", frame_seen, bw, bh,
		       perimeter);
		CHECK(bw >= 2 && bh >= 2 && frame_seen == perimeter,
		      "while one with room for a frame draws a CLOSED one, every"
		      " cell of the rectangle its own glyphs span");
	}


	// ---- a child that does not fit is clipped by its parent ----
	{
		// On a pixel screen a parent clips its children; nothing here did.
		// Measured on a QListWidget six cells wide and ONE ROW tall: Qt gives
		// its horizontal scroll bar y = -10 inside the list -- there is no
		// room, so the layout puts it above the top edge -- and its arrows
		// and thumb landed on the row above, over whatever widget was there.
		//
		//   QWidget    geom 30x19+10+-10   in host +30+28   rows 1..2
		//   QScrollBar geom 30x19+0+0      in host +30+28   rows 1..2
		//
		// Qt is not wrong to place it there. A scroll bar that does not fit
		// has to go somewhere, and on a screen the parent's clip makes the
		// question moot.
		const int cols = 16, rows = 6;
		QWidget host;
		host.setAttribute(Qt::WA_DontShowOnScreen);
		host.resize(GridMetrics::cells(cols, rows));
		host.show();
		QCoreApplication::processEvents();
		CellBuffer empty(cols, rows);
		render_once(host, empty);

		auto *list = new QListWidget(&host);
		list->addItems({ QStringLiteral("alpha"), QStringLiteral("beta") });
		list->setMinimumSize(0, 0);
		list->setGeometry(2 * GridMetrics::cw(), 2 * GridMetrics::ch(),
		                  6 * GridMetrics::cw(), 1 * GridMetrics::ch());
		list->show();
		QCoreApplication::processEvents();
		CellBuffer b(cols, rows);
		render_once(host, b);

		// Row 1 specifically -- the row the scroll bar reached -- rather than
		// "anything outside", which would also count the one-cell text
		// overhang CellPaintEngine produces by its own rule. A check that
		// folds in two faults diagnoses neither.
		int above = 0;
		for (int x = 0; x < cols; ++x)
			if (b.at(x, 1).ch != empty.at(x, 1).ch) ++above;
		CHECK(above == 0, "a child with no room in its parent draws above it");

		// Paired: with room, the same list DOES draw. Otherwise a style that
		// had stopped drawing item views entirely would satisfy the above.
		list->setGeometry(2 * GridMetrics::cw(), 2 * GridMetrics::ch(),
		                  6 * GridMetrics::cw(), 3 * GridMetrics::ch());
		QCoreApplication::processEvents();
		CellBuffer room(cols, rows);
		render_once(host, room);
		int drew = 0;
		for (int y = 0; y < rows; ++y)
			for (int x = 0; x < cols; ++x)
				if (room.at(x, y).ch != empty.at(x, y).ch) ++drew;
		CHECK(drew >= 8, "while one with room draws itself");
		GridGuard::reset();
	}

	// ---- a drop-down draws every item, not just the first ----
	{
		// A regression introduced the same day, by the clip that bounds a
		// style's drawing to the widget it was given. QComboMenuDelegate
		// paints the drop-down's items and hands the style the COMBO BOX --
		// not the popup it is painting into -- so a one-row combo clipped its
		// own four-row drop-down to one row. Measured: three blank lines
		// where "two", "three" and "four" should have been.
		//
		// The clip now asks the paint device which widget is being painted,
		// the same question cells_of() has always asked. Nothing checked a
		// drop-down's contents before, which is why the clip could break it
		// and the suite stay green.
		QVector<QWidget *> hidden;
		for (QWidget *t : QApplication::topLevelWidgets())
			if (t->isVisible()) { t->hide(); hidden.append(t); }

		QWidget win;
		win.setAttribute(Qt::WA_DontShowOnScreen);
		auto *v = new QVBoxLayout(&win);
		v->setContentsMargins(0, 0, 0, 0);
		v->setSpacing(0);
		auto *combo = new QComboBox;
		combo->addItems({ QStringLiteral("one"), QStringLiteral("two"),
			              QStringLiteral("three"), QStringLiteral("four") });
		v->addWidget(combo);
		win.resize(GridMetrics::cells(20, 8));
		win.show();
		QCoreApplication::processEvents();

		Qtty::InputRouter router(&win);
		Qtty::Compositor comp(&win, &router);
		combo->showPopup();
		QCoreApplication::processEvents();
		CellBuffer b(20, 8);
		comp.compose(b);
		const QString frame = b.to_text();
		int seen = 0;
		for (const QString &item : { QStringLiteral("two"),
			                         QStringLiteral("three"),
			                         QStringLiteral("four") })
			if (frame.contains(item)) ++seen;
		// "one" is in the closed combo as well as the popup, so the three
		// that are only ever in the popup are what the count is over.
		CHECK(seen == 3, "an open drop-down draws the items below the first");
		combo->hidePopup();
		QCoreApplication::processEvents();
		win.hide();
		for (QWidget *t : hidden) t->show();
		QCoreApplication::processEvents();
		GridGuard::reset();
	}

	// ---- an editable combo's COMPLETER list is drawn, not only routed ----
	//
	// Reported by situ, whose editor edits an enum cell with exactly this:
	// an editable combo, PopupCompletion, MatchContains, case-insensitive.
	// Keys reached the list -- Down selected the match and Return committed
	// it -- and the frame drew the combo and no list at all. QCompleter
	// sizes its popup for a 3-pixel frame and places it 2 pixels above the
	// field's bottom, so on the grid a one-match list was 25 pixels tall
	// with a cell of frame on each side, and its top snapped onto the
	// field. completer_fit() in the compositor is the repair.
	{
		QVector<QWidget *> hidden;
		for (QWidget *t : QApplication::topLevelWidgets())
			if (t->isVisible()) { t->hide(); hidden.append(t); }

		const auto searchable = [](QComboBox *combo) {
			combo->setEditable(true);
			combo->setInsertPolicy(QComboBox::NoInsert);
			auto *comp = new QCompleter(combo->model(), combo);
			comp->setCompletionMode(QCompleter::PopupCompletion);
			comp->setFilterMode(Qt::MatchContains);
			comp->setCaseSensitivity(Qt::CaseInsensitive);
			combo->setCompleter(comp);
			return comp;
		};
		const QStringList modes = { QStringLiteral("client"),
			                        QStringLiteral("server"),
			                        QStringLiteral("broadcast") };
		// Which screen rows hold `text`, from the snapshot's cell section.
		const auto rows_of = [](const QString &screen, const QString &text) {
			QVector<int> rows;
			const QStringList lines =
			    screen.left(screen.indexOf(QStringLiteral("--- ")))
			        .split(QLatin1Char('\n'));
			for (int y = 0; y < lines.size(); ++y)
				if (lines.at(y).contains(text)) rows.append(y);
			return rows;
		};

		QWidget win;
		win.setAttribute(Qt::WA_DontShowOnScreen);
		auto *v = new QVBoxLayout(&win);
		v->setContentsMargins(0, 0, 0, 0);
		v->setSpacing(0);
		auto *combo = new QComboBox;
		combo->addItems(modes);
		QCompleter *const comp = searchable(combo);
		v->addWidget(combo);
		// TEXT UNDER THE LIST, so a cell the list leaves unpainted shows.
		auto *under = new QLabel(QStringLiteral("xxxxxxxxxxxxxxxxxxxxxxxxxxxxxx\n"
		                                        "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxx\n"
		                                        "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxx"));
		v->addWidget(under);
		v->addStretch();
		win.resize(GridMetrics::cells(30, 8));
		win.show();
		QCoreApplication::processEvents();

		{
			Qtty::InputRouter router(&win);
			Qtty::set_current_window(&win);
			combo->lineEdit()->clear();
			combo->lineEdit()->setFocus();
			set_focus_widget(combo->lineEdit());
			for (const char *ch : { "c", "a", "s", "t" }) {
				router.on_key({0, QString::fromLatin1(ch), false, false, false});
				QCoreApplication::processEvents();
			}
			const QString screen =
			    Qtty::test::snapshot_of_screen(win, router, 30, 8);
			CHECK(comp->popup()->isVisible(),
			      "typing into an editable combo opens its completer's list");
			const QVector<int> at = rows_of(screen, QStringLiteral("broadcast"));
			CHECK(at.size() == 1 && at.first() > 0,
			      "and that list is DRAWN, below the field, so the match can "
			      "be seen before it is chosen");
			CHECK(rows_of(screen, QStringLiteral("cast")).contains(0),
			      "while the field it completes stays visible above it, "
			      "rather than being covered by the list's top");
			if (at.size() != 1) printf("%s", qPrintable(screen));
			// NOTHING UNDER THE LIST SHOWS THROUGH IT. The row of x under the
			// combo is what the list is drawn over; a one-match list's
			// viewport is one row tall, and its ground erased nothing until
			// fill_rectf()'s erase branch stopped asking for two rows.
			const QStringList cells_of =
			    screen.left(screen.indexOf(QStringLiteral("--- "))).split(QLatin1Char('\n'));
			CHECK(at.size() == 1 && at.first() < cells_of.size()
			          && !cells_of.at(at.first()).contains(QLatin1Char('x')),
			      "and the text it is drawn over does not show through the "
			      "cells its item leaves blank");
			if (at.size() == 1 && at.first() < cells_of.size()
			    && cells_of.at(at.first()).contains(QLatin1Char('x')))
				printf("%s", qPrintable(screen));

			// Two letters more, and the list is re-placed by Qt -- the
			// position the compositor moved it to must not be read back
			// as Qt's own.
			router.on_key({Qt::Key_Backspace, QString(), false, false, false});
			QCoreApplication::processEvents();
			const QString again =
			    Qtty::test::snapshot_of_screen(win, router, 30, 8);
			CHECK(rows_of(again, QStringLiteral("broadcast")) == at,
			      "and a further keystroke leaves it where it was");

			// THE FIELD MOVES AND THE LIST GOES WITH IT, with no keystroke
			// to make Qt place it again. situ's --snapshot resizes the
			// window after its keys, and a terminal can be resized with a
			// list open; both re-lay the window out under a list Qt placed
			// for the old layout. Measured before the list followed its
			// field: one row too low, over the row below the field's.
			// Composed TWICE, because each snapshot is a fresh Compositor
			// and the second must not read the first's position as Qt's.
			auto *above = new QLabel(QStringLiteral("moved"));
			v->insertWidget(0, above);
			QCoreApplication::processEvents();
			const QString moved =
			    Qtty::test::snapshot_of_screen(win, router, 30, 8);
			const QString moved_again =
			    Qtty::test::snapshot_of_screen(win, router, 30, 8);
			const QVector<int> field_rows = rows_of(moved, QStringLiteral("[cas"));
			const QVector<int> list_rows = rows_of(moved, QStringLiteral("broadcast"));
			CHECK(field_rows.size() == 1 && list_rows.size() == 1
			          && list_rows.first() == field_rows.first() + 2,
			      "a list stays under its field when the window is re-laid "
			      "out with it open -- its frame on the next row, its item "
			      "on the one after");
			CHECK(moved_again == moved,
			      "and a second composition draws the same picture");
			// A WINDOW THAT IS NOT AT QT'S ORIGIN. Qtty::exec() moves its
			// window to (0,0); a frame composed any other way -- situ's
			// --snapshot, through snapshot_of_screen() -- did not, and the
			// compositor places popups from Qt's global position while it
			// draws the window at the origin whatever its geometry says.
			// Measured with the window one row down: the list one row below
			// where tmux drew it from the same binary and keys.
			win.move(0, GridMetrics::ch());
			QCoreApplication::processEvents();
			const QString shifted =
			    Qtty::test::snapshot_of_screen(win, router, 30, 8);
			CHECK(shifted == moved,
			      "and a window Qt has placed off the origin draws the list "
			      "under its field all the same, as a terminal's frame loop "
			      "does");
			if (shifted != moved)
				printf("%s%s", qPrintable(moved), qPrintable(shifted));

			// A FIELD A PIXEL TALLER THAN ITS ROW. situ's field ends one
			// pixel into the row below it -- Qt put the list at y=94 in a
			// 19-pixel grid, the field's bottom less two, so the bottom is
			// at 96 -- and taking the edge OUTWARD to a whole cell put the
			// list's border a row below where tmux drew it. The field is
			// drawn on the row it mostly covers, so the list belongs on the
			// row after that one.
			combo->setFixedHeight(GridMetrics::ch() + 1);
			QCoreApplication::processEvents();
			const QString tall =
			    Qtty::test::snapshot_of_screen(win, router, 30, 8);
			const QVector<int> tall_field = rows_of(tall, QStringLiteral("[cas"));
			const QVector<int> tall_list = rows_of(tall, QStringLiteral("broadcast"));
			CHECK(tall_field.size() == 1 && tall_list.size() == 1
			          && tall_list.first() == tall_field.first() + 2,
			      "and a field a pixel taller than its row has its list's "
			      "border on the next row, not the one after");
			if (tall_field.size() != 1 || tall_list.size() != 1
			    || tall_list.first() != tall_field.first() + 2)
				printf("%s", qPrintable(tall));
			combo->setMinimumHeight(0);
			combo->setMaximumHeight(QWIDGETSIZE_MAX);
			QCoreApplication::processEvents();
			if (field_rows.size() != 1 || list_rows.size() != 1
			    || list_rows.first() != field_rows.first() + 2
			    || moved_again != moved)
				printf("%s%s", qPrintable(moved), qPrintable(moved_again));

			router.on_key({Qt::Key_Down, QString(), false, false, false});
			QCoreApplication::processEvents();
			router.on_key({Qt::Key_Return, QStringLiteral("\r"), false, false,
				           false});
			QCoreApplication::processEvents();
			CHECK(combo->currentText() == QStringLiteral("broadcast")
			          && !comp->popup()->isVisible(),
			      "and Down and Return still choose from it once it is drawn");
		}
		win.hide();

		// SITU'S OWN SHAPE: the combo is a table cell's delegate editor, in
		// the last row, so there is no room below and the list has to open
		// ABOVE the field rather than over it.
		class SearchableEditor : public QStyledItemDelegate {
		public:
			std::function<QCompleter *(QComboBox *)> make;
			QStringList items;
			QCompleter *last = nullptr;
			using QStyledItemDelegate::QStyledItemDelegate;
			QWidget *createEditor(QWidget *parent,
			                      const QStyleOptionViewItem &,
			                      const QModelIndex &) const override {
				auto *c = new QComboBox(parent);
				c->addItems(items);
				const_cast<SearchableEditor *>(this)->last = make(c);
				return c;
			}
			void setEditorData(QWidget *e, const QModelIndex &) const override {
				static_cast<QComboBox *>(e)->setEditText(QString());
			}
			void setModelData(QWidget *e, QAbstractItemModel *m,
			                  const QModelIndex &i) const override {
				m->setData(i, static_cast<QComboBox *>(e)->currentText());
			}
		};
		QWidget twin;
		twin.setAttribute(Qt::WA_DontShowOnScreen);
		auto *tv = new QVBoxLayout(&twin);
		tv->setContentsMargins(0, 0, 0, 0);
		auto *table = new QTableWidget(3, 1);
		table->horizontalHeader()->setStretchLastSection(true);
		table->setEditTriggers(QAbstractItemView::EditKeyPressed);
		for (int r = 0; r < 3; ++r)
			table->setItem(r, 0, new QTableWidgetItem(modes.at(r)));
		auto *editor = new SearchableEditor(table);
		editor->make = searchable;
		editor->items = modes;
		table->setItemDelegate(editor);
		tv->addWidget(table);
		twin.resize(GridMetrics::cells(30, 8));
		twin.show();
		QCoreApplication::processEvents();
		{
			Qtty::InputRouter router(&twin);
			Qtty::set_current_window(&twin);
			table->setCurrentCell(2, 0);
			table->setFocus();
			set_focus_widget(table);
			QCoreApplication::processEvents();
			router.on_key({Qt::Key_F2, QString(), false, false, false});
			QCoreApplication::processEvents();
			router.on_key({0, QStringLiteral("e"), false, false, false});
			QCoreApplication::processEvents();
			const QString screen =
			    Qtty::test::snapshot_of_screen(twin, router, 30, 8);
			const QVector<int> field = rows_of(screen, QStringLiteral("[e "));
			CHECK(editor->last && editor->last->popup()->isVisible()
			          && field.size() == 1,
			      "a table cell's combo editor opens its completer's list, "
			      "and its field stays in sight");
			// "e" matches client and server, which are the table's first
			// two rows too. Eight rows leave no room for two items and a
			// frame below the last row, so the list belongs ABOVE the
			// field -- where it covers those rows, so each name appears
			// once, inside the list's frame.
			const QVector<int> client = rows_of(screen, popup_item("client"));
			const QVector<int> server = rows_of(screen, popup_item("server"));
			CHECK(field.size() == 1 && client.size() == 1 && server.size() == 1
			          && client.first() < server.first()
			          && server.first() < field.first(),
			      "and in the last row the list is drawn above the field, "
			      "both matches in order, rather than over it or off the "
			      "bottom");
			if (field.size() != 1 || client.size() != 1 || server.size() != 1)
				printf("%s", qPrintable(screen));

			// Up from no selection takes the list's last match, the first
			// Return accepts it into the field and closes the list, and a
			// second commits the cell -- the desktop's sequence, where the
			// completer consumes the first Return itself.
			auto *combo_editor = qobject_cast<QComboBox *>(editor->last->widget());
			router.on_key({Qt::Key_Up, QString(), false, false, false});
			QCoreApplication::processEvents();
			router.on_key({Qt::Key_Return, QStringLiteral("\r"), false, false,
				           false});
			QCoreApplication::processEvents();
			CHECK(combo_editor && combo_editor->currentText() == QStringLiteral("server")
			          && !editor->last->popup()->isVisible(),
			      "Up and Return choose a match from the list drawn above");
			router.on_key({Qt::Key_Return, QStringLiteral("\r"), false, false,
				           false});
			QCoreApplication::processEvents();
			CHECK(table->item(2, 0)->text() == QStringLiteral("server"),
			      "and a second Return commits it to the cell");
			if (table->item(2, 0)->text() != QStringLiteral("server"))
				printf("committed: %s\n", qPrintable(table->item(2, 0)->text()));
			router.on_key({Qt::Key_Escape, QString(), false, false, false});
			QCoreApplication::processEvents();
		}
		twin.hide();
		for (QWidget *t : hidden) t->show();
		QCoreApplication::processEvents();
		GridGuard::reset();
	}

	// ---- an editable combo as a table cell's editor, as on a desktop ----
	//
	// The holder's ask after situ's report: an editable combo should be a
	// full desktop control, in a delegate editor too -- its OWN drop-down
	// opened and drawn and chosen from, Escape closing the innermost thing
	// first, the validator honoured.
	{
		QVector<QWidget *> hidden;
		for (QWidget *t : QApplication::topLevelWidgets())
			if (t->isVisible()) { t->hide(); hidden.append(t); }
		const QStringList modes = { QStringLiteral("client"),
			                        QStringLiteral("server"),
			                        QStringLiteral("broadcast") };
		class ComboEditor : public QStyledItemDelegate {
		public:
			QStringList items;
			mutable QPointer<QComboBox> last;
			bool numeric = false;
			using QStyledItemDelegate::QStyledItemDelegate;
			QWidget *createEditor(QWidget *parent,
			                      const QStyleOptionViewItem &,
			                      const QModelIndex &) const override {
				auto *c = new QComboBox(parent);
				c->setEditable(true);
				c->setInsertPolicy(QComboBox::NoInsert);
				c->addItems(items);
				if (numeric) c->setValidator(new QIntValidator(0, 999, c));
				last = c;
				return c;
			}
			void setEditorData(QWidget *e, const QModelIndex &i) const override {
				static_cast<QComboBox *>(e)->setEditText(i.data().toString());
			}
			void setModelData(QWidget *e, QAbstractItemModel *m,
			                  const QModelIndex &i) const override {
				m->setData(i, static_cast<QComboBox *>(e)->currentText());
			}
		};
		QWidget twin;
		twin.setAttribute(Qt::WA_DontShowOnScreen);
		auto *tv = new QVBoxLayout(&twin);
		tv->setContentsMargins(0, 0, 0, 0);
		auto *table = new QTableWidget(3, 1);
		table->horizontalHeader()->setStretchLastSection(true);
		table->setEditTriggers(QAbstractItemView::EditKeyPressed);
		for (int r = 0; r < 3; ++r)
			table->setItem(r, 0, new QTableWidgetItem(modes.at(r)));
		auto *editor = new ComboEditor(table);
		editor->items = modes;
		table->setItemDelegate(editor);
		tv->addWidget(table);
		twin.resize(GridMetrics::cells(30, 10));
		twin.show();
		QCoreApplication::processEvents();
		{
			Qtty::InputRouter router(&twin);
			Qtty::set_current_window(&twin);
			const auto key = [&](int k, const QString &t = QString(),
			                     bool alt = false) {
				router.on_key({k, t, false, alt, false});
				QCoreApplication::processEvents();
			};
			const auto start = [&](int row) {
				table->setCurrentCell(row, 0);
				table->setFocus();
				set_focus_widget(table);
				QCoreApplication::processEvents();
				key(Qt::Key_F2);
			};
			start(0);
			QComboBox *c = editor->last;
			key(Qt::Key_Down, QString(), true);
			const QString open =
			    Qtty::test::snapshot_of_screen(twin, router, 30, 10);
			const bool shown = c && c->view()->isVisible();
			CHECK(shown, "Alt+Down opens a cell editor combo's own drop-down");
			// Placed and sized as a desktop places it: the field kept in
			// sight, the list's border on the row under it, and every item
			// inside the border. Measured before the fit: the list laid
			// over the field, and `broadcast` drawn ON the bottom border,
			// the container sized for a frame half a row tall.
			const QStringList lines =
			    open.left(open.indexOf(QStringLiteral("--- "))).split(QLatin1Char('\n'));
			const auto row_with = [&](const QString &text) {
				int found = -1;
				for (int y = 0; y < lines.size(); ++y)
					if (lines.at(y).contains(text)) {
						if (found >= 0) return -2;
						found = y;
					}
				return found;
			};
			const int field = row_with(QStringLiteral("[client"));
			const bool placed = field > 0
			    && row_with(popup_item("client")) == field + 2
			    && row_with(popup_item("server")) == field + 3
			    && row_with(popup_item("broadcast")) == field + 4
			    && field + 5 < lines.size()
			    && lines.at(field + 1).contains(QChar(0x250c))
			    && lines.at(field + 5).contains(QChar(0x2514));
			CHECK(placed,
			      "and it is drawn under the field, the field still in sight "
			      "and every item inside the list's border");
			if (!shown || !placed) printf("%s", qPrintable(open));
			key(Qt::Key_Escape);
			CHECK(c && !c->view()->isVisible()
			          && editor->last && editor->last->isVisible(),
			      "Escape closes the drop-down and leaves the editor open");
			key(Qt::Key_Down, QString(), true);
			key(Qt::Key_Down);
			key(Qt::Key_Down);
			key(Qt::Key_Return, QStringLiteral("\r"));
			CHECK(editor->last && editor->last->currentText() == QStringLiteral("broadcast"),
			      "Down twice and Return choose an item from the drop-down");
			key(Qt::Key_Return, QStringLiteral("\r"));
			CHECK(table->item(0, 0)->text() == QStringLiteral("broadcast"),
			      "and Return commits it to the cell");
			printf("info: cell 0 after commit: %s\n",
			       qPrintable(table->item(0, 0)->text()));

			start(1);
			key(0, QStringLiteral("z"));
			key(Qt::Key_Escape);
			CHECK(!editor->last || !editor->last->isVisible(),
			      "Escape in a cell editor with nothing open closes it");
			CHECK(table->item(1, 0)->text() == QStringLiteral("server"),
			      "and leaves the cell as it was");

			editor->numeric = true;
			table->item(2, 0)->setText(QStringLiteral("7"));
			start(2);
			if (editor->last) editor->last->lineEdit()->selectAll();
			for (const char *ch : { "1", "a", "2" }) key(0, QString::fromLatin1(ch));
			CHECK(editor->last && editor->last->currentText() == QStringLiteral("12"),
			      "a cell editor combo's validator refuses what it does not accept");
			printf("info: validated text: %s\n",
			       editor->last ? qPrintable(editor->last->currentText()) : "(none)");
			key(Qt::Key_Return, QStringLiteral("\r"));
			CHECK(table->item(2, 0)->text() == QStringLiteral("12"),
			      "and Return commits what it accepted");
		}
		twin.hide();
		for (QWidget *t : hidden) t->show();
		QCoreApplication::processEvents();
		GridGuard::reset();
	}

	{
		// Partial-line scrolling, which section 7.2 listed as the one thing
		// text widgets that nothing exercised. It does the right thing, and
		// this records what that is: content moves in WHOLE CELLS, and a
		// scroll of part of a line shows the same frame as the line it is
		// part of. Measured on a 12x5 edit with a 19-pixel cell, the
		// scrollbar counting pixels with a 20-pixel step:
		//
		//     scroll 0        line0..line4
		//     scroll 1        unchanged -- a pixel is not a cell
		//     scroll 20       line1..line5
		//     scroll 21,26,29 unchanged from 20
		//     scroll 33       line2..line6
		//
		// Nothing tears and no row is lost; the flip happens once the offset
		// passes the half cell, which is the rounding rule the clip and the
		// snap both use.
		QTextEdit edit;
		edit.setAttribute(Qt::WA_DontShowOnScreen);
		edit.setFrameShape(QFrame::NoFrame);
		QString doc;
		for (int i = 0; i < 20; ++i) doc += QStringLiteral("line%1\n").arg(i);
		edit.setPlainText(doc);
		edit.resize(GridMetrics::cells(12, 5));
		edit.show();
		QCoreApplication::processEvents();
		QScrollBar *sb = edit.verticalScrollBar();

		const auto rows = [&] {
			CellBuffer b(12, 5);
			render_once(edit, b);
			return b.to_text();
		};
		const QString top = rows();
		sb->setValue(sb->singleStep());
		QCoreApplication::processEvents();
		const QString line = rows();
		// The control, and it is the half that matters: without it, "a part
		// of a line changes nothing" passes against an edit that does not
		// scroll at all.
		CHECK(line != top, "a whole line scrolls a text edit");
		sb->setValue(sb->singleStep() + 1);
		QCoreApplication::processEvents();
		CHECK(rows() == line,
		      "and a scroll of part of a line shows the same cells");
		GridGuard::reset();
	}

	// Can a keyboard user SEE where focus is? That is the whole premise of
	// driving a form without a mouse, and it is not a property of any one
	// widget: PE_FrameFocusRect is suppressed outright -- "focus by the
	// router-owned focus attr" -- and the mark is then drawn per control
	// type, in five places, each asking whether it owns the router's focus.
	// So focus visibility is OPT-IN, and a control the style does not handle
	// has none at all.
	//
	// Swept rather than sampled, and asserted as a PARTITION rather than as a
	// count: the set of standard widgets whose focus is invisible must be
	// exactly {QDial}. A widget that stops showing focus fails this, and so
	// does a QDial that starts showing it -- the second being a message to
	// whoever fixed it that the exception can go, rather than a check quietly
	// passing for a new reason.
	//
	// QDial WAS the exception and is not any more. Fusion's dial never asks
	// for a focus indicator at all -- measured by making PE_FrameFocusRect
	// draw a mark, which changed every other widget and left the dial
	// byte-identical -- so it needed a control implementation of its own, and
	// has one now: a slider's groove and handle, the circle being the single
	// part of a dial that a cell grid cannot show.
	{
		struct Case { const char *name; std::function<QWidget *()> make; };
		const QVector<Case> cases = {
			{"QPushButton",    [] { return new QPushButton(QStringLiteral("Press")); }},
			{"QCheckBox",      [] { return new QCheckBox(QStringLiteral("Tick")); }},
			{"QRadioButton",   [] { return new QRadioButton(QStringLiteral("Pick")); }},
			{"QLineEdit",      [] { return new QLineEdit(QStringLiteral("text")); }},
			{"QComboBox",      [] { auto *c = new QComboBox; c->addItems({"one", "two"}); return c; }},
			{"QSpinBox",       [] { return new QSpinBox; }},
			{"QSlider",        [] { return new QSlider(Qt::Horizontal); }},
			{"QToolButton",    [] { auto *t = new QToolButton; t->setText(QStringLiteral("Tool")); return t; }},
			{"QListWidget",    [] { auto *l = new QListWidget; l->addItems({"a", "b", "c"}); return l; }},
			{"QTreeWidget",    [] { auto *t = new QTreeWidget; t->setColumnCount(1); new QTreeWidgetItem(t, QStringList{"leaf"}); return t; }},
			{"QTableWidget",   [] { return new QTableWidget(2, 2); }},
			{"QTabBar",        [] { auto *t = new QTabBar; t->addTab(QStringLiteral("one")); t->addTab(QStringLiteral("two")); return t; }},
			{"QPlainTextEdit", [] { return new QPlainTextEdit(QStringLiteral("body")); }},
			{"QTextEdit",      [] { return new QTextEdit(QStringLiteral("body")); }},
			{"QDateEdit",      [] { return new QDateEdit; }},
			{"QDial",          [] { return new QDial; }},
		};
		QStringList blind, colour_only;
		bool all_took = true;
		for (const Case &c : cases) {
			const auto shot = [&](bool focused) {
				QWidget host;
				host.setAttribute(Qt::WA_DontShowOnScreen);
				auto *box = new QVBoxLayout(&host);
				QWidget *w = c.make();
				box->addWidget(w);
				host.resize(GridMetrics::cells(30, 6));
				host.show();
				QCoreApplication::processEvents();
				if (focused) {
					set_focus_widget(w);
					QCoreApplication::processEvents();
					// The fixture has to REACH the hazard: a focus that did
					// not take renders identically for a reason that has
					// nothing to do with the style.
					if (Qtty::focusWidget() != w) all_took = false;
				}
				return Qtty::test::snapshot_of(host, 30, 6);
			};
			const QString off = shot(false), on = shot(true);
			if (off == on) blind.append(QString::fromLatin1(c.name));
			// What a MONO terminal can still show: the glyphs and the SGR
			// attributes. Colour depth removes colour; reverse, bold and
			// underline survive at every depth, so a mark that lives only in
			// the colours is one a mono user cannot see at all.
			const auto mono_sees = [](const QString &snap) {
				const int cut = snap.indexOf(QStringLiteral("--- colours ---"));
				return cut < 0 ? snap : snap.left(cut);
			};
			if (mono_sees(off) == mono_sees(on))
				colour_only.append(QString::fromLatin1(c.name));
		}
		// The POPULATION, pinned beside the partition, which this check did
		// not do and both of its elders do: suite_theme and suite_graphics
		// each assert `sizeof(list)/sizeof(list[0]) == 6` next to their own
		// "each of the six" claim. Without it a sweep that says "every
		// standard widget" goes on passing while widgets are quietly taken
		// OUT of the list -- the assertion under the quantifier holding while
		// the quantifier shrinks, which is `evidence.md`'s whole point about
		// names that claim exhaustiveness.
		CHECK(cases.size() == 16,
		      "the focus sweep covers sixteen standard widgets, a count that"
		      " cannot shrink without this saying so");
		CHECK(all_took,
		      "every widget in the focus sweep actually took focus, so an"
		      " identical render means the style and not the fixture");
		// EMPTY, and it was {QDial} until the dial was given a control
		// implementation of its own. The partition is what forced that: it
		// fails when a widget stops showing focus AND when the known
		// exception starts showing it, so closing the gap could not leave a
		// stale allowance behind, quietly passing for a new reason.
		CHECK(blind.isEmpty(),
		      "every standard widget draws a focus mark, so a keyboard user"
		      " can always see where they are");
		// And the same partition at the depth where it is hardest. Mono is a
		// depth qtty negotiates -- TERM=dumb reaches it, and QTTY_COLOR=mono
		// asks for it -- so a focus mark that is only a colour leaves a
		// keyboard user with nothing.
		//
		// QLineEdit is in this set deliberately and is NOT a gap: a focused
		// text field is marked by the TERMINAL'S OWN CURSOR, which the
		// compositor places for exactly the widgets carrying
		// WA_InputMethodEnabled, and which a cell snapshot cannot see. The
		// two mechanisms are complementary and this records which widget
		// relies on which -- so a day when the line edit stops getting the
		// cursor, or another widget quietly becomes colour-only, fails here
		// rather than being discovered by somebody who cannot find their
		// place in a form.
		QStringList by_colour_only;
		by_colour_only << QStringLiteral("QLineEdit");
		CHECK(colour_only == by_colour_only,
		      "and exactly one marks focus in colour alone -- the line edit,"
		      " which the terminal cursor marks instead");
		GridGuard::reset();
	}

	// Which way round a dial reads, asserted as a RELATIONSHIP rather than as
	// a position, because both ways of getting it wrong are positions that
	// look plausible on their own.
	//
	// QStyleOptionSlider::upsideDown carries it, and a dial reads the flag
	// with the OPPOSITE polarity to a slider. Measured, printing what Qt put
	// in the option:
	//
	//     invertedAppearance(false)   upsideDown = 1
	//     invertedAppearance(true)    upsideDown = 0
	//
	// So `if (upsideDown) mirror`, which is correct for the slider a few
	// lines above it in the style, puts 0 at the right-hand end of every
	// ORDINARY dial. Ignoring the flag instead -- which is how the dial was
	// first drawn -- makes an inverted dial identical to a normal one.
	//
	// The pair catches both: the first assertion fails if the polarity is
	// the slider's, the second if the flag is not read at all.
	{
		const auto handle_x = [](bool inverted, int value) {
			QWidget host;
			host.setAttribute(Qt::WA_DontShowOnScreen);
			auto *box = new QVBoxLayout(&host);
			auto *d = new QDial;
			d->setRange(0, 100);
			d->setInvertedAppearance(inverted);
			box->addWidget(d);
			host.resize(GridMetrics::cells(20, 5));
			host.show();
			QCoreApplication::processEvents();
			d->setValue(value);
			QCoreApplication::processEvents();
			CellBuffer b(20, 5);
			render_once(host, b);
			for (int y = 0; y < b.rows(); ++y)
				for (int x = 0; x < b.cols(); ++x)
					if (b.at(x, y).ch == QStringLiteral("\u25cf")) return x;
			return -1;
		};
		const int lo = handle_x(false, 0), hi = handle_x(false, 100);
		const int ilo = handle_x(true, 0), ihi = handle_x(true, 100);
		CHECK(lo >= 0 && hi >= 0 && lo < hi,
		      "a dial's handle moves rightwards as its value rises");
		CHECK(ilo >= 0 && ihi >= 0 && ilo > ihi,
		      "and leftwards when its appearance is inverted, which is the"
		      " same flag the slider reads the other way round");
		GridGuard::reset();
	}

	// A scroll bar's direction, and the agreement between what is DRAWN and
	// where a click LANDS.
	//
	// Three controls share QStyleOptionSlider and none of them agrees about
	// upsideDown. Measured, printing what Qt put in the option:
	//
	//     QScrollBar   both orientations   upsideDown == inverted
	//     QDial                            upsideDown == !inverted
	//     QSlider      vertical            upsideDown == !inverted
	//
	// So the line that is right for the dial is wrong here and vice versa,
	// and the bar ignored the flag altogether: an inverted bar drew exactly
	// like an ordinary one.
	//
	// The second assertion is the one worth the trouble. thumb_pos is
	// computed in TWO places -- the drawing and subControlRect(), which is
	// the hit test -- so mirroring one alone puts the thumb where a click
	// cannot reach it, which is worse than a bar that reads backwards
	// consistently.
	{
		const auto thumb_row = [](bool inverted, int value) {
			QWidget host;
			host.setAttribute(Qt::WA_DontShowOnScreen);
			auto *box = new QVBoxLayout(&host);
			auto *sb = new QScrollBar(Qt::Vertical);
			sb->setRange(0, 100);
			sb->setPageStep(10);
			sb->setInvertedAppearance(inverted);
			box->addWidget(sb);
			host.resize(GridMetrics::cells(16, 8));
			host.show();
			QCoreApplication::processEvents();
			sb->setValue(value);
			QCoreApplication::processEvents();
			CellBuffer b(16, 8);
			render_once(host, b);
			for (int y = 0; y < b.rows(); ++y)
				for (int x = 0; x < b.cols(); ++x)
					if (b.at(x, y).ch == QStringLiteral("\u2588")) return y;
			return -1;
		};
		const int top = thumb_row(false, 0), bottom = thumb_row(false, 100);
		const int itop = thumb_row(true, 0), ibottom = thumb_row(true, 100);
		CHECK(top >= 0 && bottom >= 0 && top < bottom,
		      "a scroll bar's thumb moves down as its value rises");
		CHECK(itop >= 0 && ibottom >= 0 && itop > ibottom,
		      "and up when its appearance is inverted, a flag it reads with"
		      " the opposite polarity to the dial");

		// And the hit test agrees with the drawing, asked of the style with
		// the same option the widget would hand it.
		QScrollBar bar(Qt::Vertical);
		bar.setRange(0, 100);
		bar.setPageStep(10);
		bar.setInvertedAppearance(true);
		bar.resize(GridMetrics::cells(1, 8));
		bar.setValue(0);
		QStyleOptionSlider so;
		so.initFrom(&bar);
		so.orientation = Qt::Vertical;
		so.minimum = bar.minimum();
		so.maximum = bar.maximum();
		so.pageStep = bar.pageStep();
		so.sliderPosition = bar.value();
		so.sliderValue = bar.value();
		so.upsideDown = bar.invertedAppearance();
		const QRect slider = bar.style()->subControlRect(
		    QStyle::CC_ScrollBar, &so, QStyle::SC_ScrollBarSlider, &bar);
		const int hit_row = slider.center().y() / GridMetrics::ch();
		CHECK(!slider.isNull() && hit_row == itop,
		      "and a click lands on the row the inverted thumb is drawn in,"
		      " the two being computed in different places");
		GridGuard::reset();
	}

	// A progress bar's fill direction, the third control in this file found
	// ignoring invertedAppearance -- the dial and the scroll bar being the
	// other two. Its option names the property outright rather than folding
	// it into an upsideDown flag that means something different per control,
	// so there is no polarity to measure here, only a reversal to apply.
	//
	// Asserted in BOTH orientations because the two reversals compose: a
	// vertical bar already fills from the far end, so inverting it fills from
	// the near one, and a fix written as "inverted means fill from the right"
	// would leave the vertical case alone or reverse it twice.
	//
	// Text off, or the percentage overwrites the cells being counted.
	{
		const auto first_block = [](bool vertical, bool inverted) {
			QWidget host;
			host.setAttribute(Qt::WA_DontShowOnScreen);
			auto *box = new QVBoxLayout(&host);
			auto *p = new QProgressBar;
			p->setOrientation(vertical ? Qt::Vertical : Qt::Horizontal);
			p->setRange(0, 100);
			p->setTextVisible(false);
			p->setInvertedAppearance(inverted);
			box->addWidget(p);
			host.resize(GridMetrics::cells(12, 8));
			host.show();
			QCoreApplication::processEvents();
			p->setValue(25);
			QCoreApplication::processEvents();
			CellBuffer b(12, 8);
			render_once(host, b);
			for (int y = 0; y < b.rows(); ++y)
				for (int x = 0; x < b.cols(); ++x)
					if (b.at(x, y).ch == QStringLiteral("\u2588"))
						return vertical ? y : x;
			return -1;
		};
		const int h_norm = first_block(false, false);
		const int h_inv = first_block(false, true);
		const int v_norm = first_block(true, false);
		const int v_inv = first_block(true, true);
		CHECK(h_norm >= 0 && h_inv >= 0 && h_norm < h_inv,
		      "a horizontal progress bar fills from the left, and from the"
		      " right when its appearance is inverted");
		CHECK(v_norm >= 0 && v_inv >= 0 && v_norm > v_inv,
		      "and a vertical one fills upward, and downward when inverted,"
		      " the two reversals composing rather than cancelling");
		GridGuard::reset();
	}

	// The elide mode reaching the ITEM VIEW, which is a different claim from
	// the helper honouring it: Qt puts textElideMode in the option and both
	// writers -- the style and CellItemDelegate -- discarded it. A correct
	// helper nobody passes the mode to looks exactly like a working feature.
	{
		QWidget host;
		host.setAttribute(Qt::WA_DontShowOnScreen);
		auto *box = new QVBoxLayout(&host);
		box->setContentsMargins(0, 0, 0, 0);
		auto *tree = new QTreeWidget;
		tree->setFrameShape(QFrame::NoFrame);
		tree->setHeaderHidden(true);
		tree->setColumnCount(1);
		tree->setTextElideMode(Qt::ElideLeft);
		const QString path = QStringLiteral("/home/user/deep/dir/report.txt");
		new QTreeWidgetItem(tree, QStringList{path});
		box->addWidget(tree);
		host.resize(GridMetrics::cells(16, 3));
		host.show();
		QCoreApplication::processEvents();
		tree->setColumnWidth(0, 12 * GridMetrics::cw());
		QCoreApplication::processEvents();
		CellBuffer b(16, 3);
		render_once(host, b);
		QString row;
		for (int x = 0; x < b.cols(); ++x) row += b.at(x, 0).ch;
		CHECK(row.contains(QStringLiteral("report.txt")),
		      "a tree column elides the end its view asked for, so a path"
		      " shows its filename rather than its directory");
		GridGuard::reset();
	}

	// A right-aligned column, through BOTH writers, asserted as agreement
	// rather than twice over.
	//
	// QStyleOptionViewItem::displayAlignment was honoured by CellItemDelegate
	// and discarded by the style, so a program that installed qtty's delegate
	// was right and the same program without it was wrong -- and the delegate
	// is the optional extra, so the default was the broken one. A model that
	// right-aligns a numeric column is not being decorative: it is asking for
	// the digits to line up, which is the whole reason the convention exists.
	// Left-aligned, "7" and "1234" share a column and agree about nothing.
	//
	// This is the second field found split between the two writers, after
	// textElideMode, which is why the check is on their AGREEMENT: a third
	// one read by only one of them fails here without anybody having thought
	// to test that particular property.
	{
		const auto render = [](bool with_delegate) {
			QWidget host;
			host.setAttribute(Qt::WA_DontShowOnScreen);
			auto *box = new QVBoxLayout(&host);
			box->setContentsMargins(0, 0, 0, 0);
			auto *table = new QTableWidget(2, 1);
			table->setFrameShape(QFrame::NoFrame);
			table->horizontalHeader()->hide();
			table->verticalHeader()->hide();
			if (with_delegate)
				table->setItemDelegate(new CellItemDelegate(table));
			for (int row = 0; row < 2; ++row) {
				auto *cell = new QTableWidgetItem(row ? QStringLiteral("1234")
				                                      : QStringLiteral("7"));
				cell->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
				table->setItem(row, 0, cell);
			}
			box->addWidget(table);
			host.resize(GridMetrics::cells(14, 4));
			host.show();
			QCoreApplication::processEvents();
			table->setColumnWidth(0, 12 * GridMetrics::cw());
			QCoreApplication::processEvents();
			CellBuffer b(14, 4);
			render_once(host, b);
			QStringList out;
			for (int y = 0; y < 2; ++y) {
				QString line;
				for (int x = 0; x < b.cols(); ++x) line += b.at(x, y).ch;
				out << line;
			}
			return out;
		};
		const QStringList plain = render(false), custom = render(true);
		// The units digits share a column, which is the thing a reader of a
		// numeric table is actually using.
		const auto last_digit = [](const QString &line) {
			for (int i = line.size() - 1; i >= 0; --i)
				if (line.at(i).isDigit()) return i;
			return -1;
		};
		CHECK(last_digit(plain.value(0)) > 0
		          && last_digit(plain.value(0)) == last_digit(plain.value(1)),
		      "a right-aligned column lines its digits up, which is what the"
		      " alignment was asked for");
		CHECK(plain == custom,
		      "and the style and CellItemDelegate draw it identically, two"
		      " writers of one rule having twice disagreed about a field");
		GridGuard::reset();
	}

	// AND AN ITEM'S ROW IS LAID OUT FROM THE LEADING EDGE, which it was not.
	// Under Qt::RightToLeft a check box belongs at the trailing end and the
	// label's Qt::AlignLeft means "leading", which QCommonStyle maps through
	// QStyle::visualAlignment before drawing. This style mirrored five
	// controls in 8.284 and 8.304 and never the item view, which was in
	// nobody's list.
	//
	// Measured against plain Qt first, the way 8.304's two non-gaps were
	// found. Fusion's own answers on a 180px item:
	//
	//     LTR  text  20..179   check    3..16
	//     RTL  text   0..159   check  163..176
	//
	// an exact mirror -- and this style answered `text 50..179 check 10..39`
	// in BOTH directions. The check rectangle is what QAbstractItemView
	// tests a click against, so the toggling column was not the drawn one.
	//
	// Asserted on the drawing AND the rectangle, in both directions, for
	// both writers. The style and the delegate are separately capable of
	// this: displayAlignment was already found split between them, which is
	// why their agreement is one of the assertions rather than an assumption.
	{
		const int cols = 14;
		const auto row_of = [cols](bool with_delegate, Qt::LayoutDirection d,
		                           int *box_rect_col) {
			QApplication::setLayoutDirection(d);
			QListWidget lw;
			lw.setFrameShape(QFrame::NoFrame);
			lw.setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
			lw.setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
			if (with_delegate)
				lw.setItemDelegate(new CellItemDelegate(&lw));
			auto *it = new QListWidgetItem(QStringLiteral("ab"));
			it->setCheckState(Qt::Unchecked);
			lw.addItem(it);
			lw.setAttribute(Qt::WA_DontShowOnScreen);
			lw.resize(GridMetrics::cells(cols, 3));
			lw.show();
			QCoreApplication::processEvents();
			if (box_rect_col) {
				QStyleOptionViewItem o;
				o.initFrom(&lw);
				o.direction = d;
				o.rect = QRect(0, 0, cols * GridMetrics::cw(),
				               GridMetrics::ch());
				o.features = QStyleOptionViewItem::HasCheckIndicator
				           | QStyleOptionViewItem::HasDisplay;
				o.checkState = Qt::Unchecked;
				o.text = QStringLiteral("ab");
				o.displayAlignment = Qt::AlignLeft | Qt::AlignVCenter;
				const QRect ck = lw.style()->subElementRect(
				    QStyle::SE_ItemViewItemCheckIndicator, &o, &lw);
				*box_rect_col = ck.left() / GridMetrics::cw();
				const QRect tr = lw.style()->subElementRect(
				    QStyle::SE_ItemViewItemText, &o, &lw);
				box_rect_col[1] = tr.left() / GridMetrics::cw();
				box_rect_col[2] = tr.width() / GridMetrics::cw();
			}
			CellBuffer b(cols, 3);
			render_once(lw, b);
			QString line;
			for (int x = 0; x < b.cols(); ++x) line += b.at(x, 0).ch;
			QApplication::setLayoutDirection(Qt::LeftToRight);
			return line;
		};
		int ltr_r[3] = {-1, -1, -1}, rtl_r[3] = {-1, -1, -1};
		const QString s_ltr = row_of(false, Qt::LeftToRight, ltr_r);
		const QString s_rtl = row_of(false, Qt::RightToLeft, rtl_r);
		const int rect_ltr = ltr_r[0], rect_rtl = rtl_r[0];
		const QString d_ltr = row_of(true, Qt::LeftToRight, nullptr);
		const QString d_rtl = row_of(true, Qt::RightToLeft, nullptr);
		const auto box_at = [](const QString &l) {
			return int(l.indexOf(QLatin1Char('[')));
		};
		const auto text_at = [](const QString &l) {
			return int(l.indexOf(QStringLiteral("ab")));
		};
		printf("info: item row ltr [%s] box %d text %d rect %d\n",
		       qPrintable(s_ltr), box_at(s_ltr), text_at(s_ltr), rect_ltr);
		printf("info: item row rtl [%s] box %d text %d rect %d\n",
		       qPrintable(s_rtl), box_at(s_rtl), text_at(s_rtl), rect_rtl);
		// THE CONTROL, and it is the half a both-ways mirror would fail:
		// left-to-right is unchanged -- one cell of indent, then the box,
		// then the label after it.
		CHECK(box_at(s_ltr) == 1 && text_at(s_ltr) > box_at(s_ltr),
		      "a left-to-right item still carries its check box after one"
		      " cell of indent and its label after the box");
		// The mirror: the box moves to the trailing end and the label sits
		// before it rather than after.
		CHECK(box_at(s_rtl) > text_at(s_rtl) && text_at(s_rtl) >= 0,
		      "a right-to-left item carries its check box at the trailing"
		      " end and its label before it");
		// Exactly where Qt puts it: the indent is at the trailing edge, so
		// the box's three cells end one cell short of it.
		CHECK(box_at(s_rtl) == cols - 4,
		      "and the box is the exact mirror of its left-to-right cells,"
		      " the indent keeping the trailing cell");
		// The pairing this family keeps failing. The rectangle is what a
		// click is tested against; the row is what the user sees.
		CHECK(rect_ltr == box_at(s_ltr) && rect_rtl == box_at(s_rtl),
		      "the check rectangle names the cell the box is drawn in, in"
		      " both directions, so a click reaches the box it can see");
		// And the two writers agree, displayAlignment having already been
		// found split between them.
		CHECK(d_ltr == s_ltr && d_rtl == s_rtl,
		      "and CellItemDelegate lays the row out the same way the style"
		      " does, in both directions");
		// THE LABEL'S OWN PLACE, which the two checks above cannot see: the
		// box moving is one fix and Qt::AlignLeft meaning "leading" is
		// another, and dropping the second leaves the label at column 0
		// with the box still correctly at the trailing end. Asserted as
		// adjacency -- one space between the label and the box -- which is
		// the same sentence either way round.
		printf("info: item text rect ltr %d+%d rtl %d+%d\n", ltr_r[1],
		       ltr_r[2], rtl_r[1], rtl_r[2]);
		CHECK(text_at(s_ltr) == box_at(s_ltr) + 4
		          && text_at(s_rtl) + 2 + 1 == box_at(s_rtl),
		      "an item's label sits one space from its check box, after it"
		      " going one way and before it going the other");
		// And the rectangle an inline EDITOR is placed at mirrors with the
		// label: same width, starting at the other end. Qt's own delegate
		// puts a rename field here, so an unmirrored answer opened it over
		// the check column.
		CHECK(ltr_r[2] == rtl_r[2] && ltr_r[2] > 0 && ltr_r[1] == 5
		          && rtl_r[1] == 0,
		      "and the text rectangle keeps its width and changes which end"
		      " it starts at, so a rename field opens over the label");
		GridGuard::reset();
	}

	// A right-aligned column and its HEADING, asserted as sharing an edge.
	//
	// The heading is positioned to line up with the data rather than by its
	// own alignment -- that decision is recorded at CE_HeaderLabel and two
	// checks above enforce its left-hand half, because Qt centres a
	// horizontal header by default and centring would undo it. The half that
	// was missing is the other edge: when the data moves right, the heading
	// stayed where it was, so a numeric column read as a right-aligned body
	// under a left-aligned title.
	//
	// Asserted on the shared edge and not on a column number, so what is
	// pinned is "they line up" rather than one table's arithmetic.
	{
		QWidget host;
		host.setAttribute(Qt::WA_DontShowOnScreen);
		auto *box = new QVBoxLayout(&host);
		box->setContentsMargins(0, 0, 0, 0);
		auto *table = new QTableWidget(2, 1);
		table->setFrameShape(QFrame::NoFrame);
		table->verticalHeader()->hide();
		auto *head = new QTableWidgetItem(QStringLiteral("Size"));
		head->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
		table->setHorizontalHeaderItem(0, head);
		for (int row = 0; row < 2; ++row) {
			auto *cell = new QTableWidgetItem(row ? QStringLiteral("1234")
			                                      : QStringLiteral("7"));
			cell->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
			table->setItem(row, 0, cell);
		}
		box->addWidget(table);
		host.resize(GridMetrics::cells(14, 5));
		host.show();
		QCoreApplication::processEvents();
		table->setColumnWidth(0, 12 * GridMetrics::cw());
		QCoreApplication::processEvents();
		CellBuffer b(14, 5);
		render_once(host, b);
		const auto right_edge = [&](int y) {
			for (int x = b.cols() - 1; x >= 0; --x)
				if (!b.at(x, y).ch.trimmed().isEmpty()) return x;
			return -1;
		};
		const int title = right_edge(0), small = right_edge(1), big = right_edge(2);
		CHECK(title > 0 && title == small && small == big,
		      "a right-aligned heading ends where its right-aligned data"
		      " does, a heading being a label for what is below it");
		GridGuard::reset();
	}

	// AND IT SHARES THAT EDGE IN BOTH DIRECTIONS, which the check above
	// cannot see: it sets no layout direction, so it asserts the invariant
	// left-to-right only -- and 8.420 broke it right-to-left while that
	// check stayed green.
	//
	// The heading's position is CE_ItemViewItem's arithmetic by design, so
	// when that arithmetic learned about direction the heading had to learn
	// with it. Measured on this same fixture at 14x5, a right-aligned
	// column under Qt::RightToLeft:
	//
	//     before 8.420   head ends 13   data ends 13   lined up
	//     after  8.420   head ends 13   data ends  2   eleven cells out
	//
	// Asserted over the whole population -- two directions by two
	// alignments -- because three of those four cells had no check at all,
	// and the one that did is the one that kept passing. Which EDGE they
	// share is itself derived from QStyle::visualAlignment rather than
	// written per case, so the assertion says "the heading goes where the
	// data goes" instead of pinning four column numbers.
	{
		const auto edges = [](Qt::LayoutDirection d, Qt::Alignment al,
		                      int *head_l, int *head_r, int *data_l,
		                      int *data_r) {
			QApplication::setLayoutDirection(d);
			QWidget host;
			host.setAttribute(Qt::WA_DontShowOnScreen);
			auto *box = new QVBoxLayout(&host);
			box->setContentsMargins(0, 0, 0, 0);
			auto *table = new QTableWidget(2, 1);
			table->setFrameShape(QFrame::NoFrame);
			table->verticalHeader()->hide();
			auto *head = new QTableWidgetItem(QStringLiteral("Size"));
			head->setTextAlignment(al | Qt::AlignVCenter);
			table->setHorizontalHeaderItem(0, head);
			for (int row = 0; row < 2; ++row) {
				auto *cell = new QTableWidgetItem(
				    row ? QStringLiteral("1234") : QStringLiteral("7"));
				cell->setTextAlignment(al | Qt::AlignVCenter);
				table->setItem(row, 0, cell);
			}
			box->addWidget(table);
			host.resize(GridMetrics::cells(14, 5));
			host.show();
			QCoreApplication::processEvents();
			table->setColumnWidth(0, 12 * GridMetrics::cw());
			QCoreApplication::processEvents();
			CellBuffer b(14, 5);
			render_once(host, b);
			const QStringList got = b.to_text().split(QLatin1Char('\n'));
			const auto ink = [&](int y, bool left, int *out) {
				const QString r = got.value(y);
				*out = -1;
				if (left) {
					for (int x = 0; x < r.size(); ++x)
						if (!r.mid(x, 1).trimmed().isEmpty()) { *out = x; return; }
				} else {
					for (int x = r.size() - 1; x >= 0; --x)
						if (!r.mid(x, 1).trimmed().isEmpty()) { *out = x; return; }
				}
			};
			ink(0, true, head_l);
			ink(0, false, head_r);
			ink(1, true, data_l);
			ink(1, false, data_r);
			QApplication::setLayoutDirection(Qt::LeftToRight);
		};
		int shared = 0;
		for (int pass = 0; pass < 4; ++pass) {
			const Qt::LayoutDirection d =
			    (pass & 1) ? Qt::RightToLeft : Qt::LeftToRight;
			const Qt::Alignment want =
			    (pass & 2) ? Qt::AlignLeft : Qt::AlignRight;
			int hl = -1, hr = -1, dl = -1, dr = -1;
			edges(d, want, &hl, &hr, &dl, &dr);
			// The edge they must share is the one the VISUAL alignment puts
			// the ink at, which is the same function the drawing uses.
			const bool right = QStyle::visualAlignment(d, want) & Qt::AlignRight;
			const bool ok = right ? (hr >= 0 && hr == dr) : (hl >= 0 && hl == dl);
			printf("info: header %s %s shares the %s edge: head %d..%d data"
			       " %d..%d -> %d\n",
			       d == Qt::RightToLeft ? "rtl" : "ltr",
			       (want & Qt::AlignRight) ? "AlignRight" : "AlignLeft",
			       right ? "trailing" : "leading", hl, hr, dl, dr, int(ok));
			if (ok) ++shared;
		}
		CHECK(shared == 4,
		      "a heading shares an edge with its data in both layout"
		      " directions and for either alignment, the heading's own"
		      " arithmetic being the data's");
		GridGuard::reset();
	}

	// Every label in a menu starts in the same column, whether or not that
	// particular item is checkable.
	//
	// The check cell used to be reserved only for checkable items, so an
	// ordinary item in a menu with toggles began two cells to the left and
	// the menu read ragged. The comment recording that called it "the cost of
	// deciding per item, Qt handing the style one item at a time" -- and the
	// information was in the option all along:
	// QStyleOptionMenuItem::menuHasCheckableItems says what the MENU is like
	// to a style being handed one row.
	//
	// A menu with nothing checkable reserves nothing, which the second
	// assertion pins: the fix must not spend a column on every menu in the
	// program to tidy the ones with toggles.
	{
		const auto label_columns = [](bool checkable) {
			QWidget host;
			host.setAttribute(Qt::WA_DontShowOnScreen);
			host.resize(GridMetrics::cells(24, 8));
			host.show();
			QMenu menu(&host);
			menu.setAttribute(Qt::WA_DontShowOnScreen);
			menu.addAction(QStringLiteral("Open"));
			auto *wrap = menu.addAction(QStringLiteral("Word wrap"));
			wrap->setCheckable(checkable);
			wrap->setChecked(checkable);
			menu.addAction(QStringLiteral("Quit"));
			menu.resize(menu.sizeHint());
			menu.show();
			QCoreApplication::processEvents();
			CellBuffer b(24, 8);
			render_once(menu, b);
			// The first LETTER of each row, which is the label start
			// whatever sits before it. Scanning for the first non-blank
			// instead counts the frame and the tick, and skips the ticked
			// row altogether -- the first version of this did, and reported
			// a fault that a rendering of the same menu plainly did not
			// have.
			QVector<int> starts;
			for (int y = 0; y < b.rows(); ++y) {
				for (int x = 0; x < b.cols(); ++x) {
					const QString ch = b.at(x, y).ch;
					if (ch.isEmpty() || !ch.at(0).isLetter()) continue;
					starts.append(x);
					break;
				}
			}
			return starts;
		};
		const QVector<int> mixed = label_columns(true);
		const QVector<int> plain = label_columns(false);
		const auto all_same = [](const QVector<int> &v) {
			for (int i = 1; i < v.size(); ++i)
				if (v[i] != v[0]) return false;
			return !v.isEmpty();
		};
		CHECK(all_same(mixed),
		      "every label in a menu with toggles starts in the same column,"
		      " checkable or not");
		CHECK(all_same(plain) && plain.value(0) < mixed.value(0),
		      "and a menu with nothing checkable spends no column on one");
		GridGuard::reset();
	}

	// A SIZE GRIP, which Qt puts in the corner of every QMainWindow's status
	// bar and of any dialog that asks for one. What it cost here, and why the
	// style takes its cells away rather than merely declining to paint it, is
	// measured beside CT_SizeGrip in grid_style.cpp; these are the checks that
	// stop it coming back.
	{
		QStyleOption o;
		const QSize grip = QApplication::style()->sizeFromContents(
		    QStyle::CT_SizeGrip, &o, QSize(13, 13), nullptr);
		CHECK(grip.isEmpty(), "a size grip is asked for no cells at all");

		// AND A STATUS BAR AN APPLICATION BUILDS ITSELF, which crashed for
		// months and which nothing here had ever constructed. Every fixture
		// in this tree reaches a status bar through QMainWindow::statusBar()
		// and none had asked one for a size hint, so the one shape an
		// application writes by hand -- a status bar in a window that is not
		// a QMainWindow -- was the shape nothing rendered.
		//
		// GridStyle::polish() took the grip out immediately, and polish()
		// arrives from inside QStatusBar's own setSizeGripEnabled(true):
		// constructor, reformat(), QLayout::activate(), ensurePolished().
		// Removing it there deletes the layout mid-activate, and Qt returns
		// into freed memory -- SIGSEGV in QLayout::totalMinimumSize() on
		// both Qt versions, with plain Fusion and plain Windows unaffected.
		//
		// NO PARENT, deliberately: that is the arrangement that died in the
		// constructor rather than later. The sizeHint() call is the second
		// shape -- a QMainWindow's bar survived construction and crashed
		// when first asked to measure itself.
		//
		// A crash is not a red line, so the entry defending this declares
		// `expect = crash`: restore the immediate call and the suite stops
		// here rather than reporting anything.
		{
			QStatusBar bare;
			bare.addWidget(new QLabel(QStringLiteral("ready")));
			const QSize hint = bare.sizeHint();
			QCoreApplication::processEvents();
			CHECK(hint.height() > 0 && hint.width() > 0,
			      "a status bar built outside a QMainWindow can be polished"
			      " and measured, rather than dying in its own constructor");
			CHECK(bare.findChildren<QSizeGrip *>().isEmpty(),
			      "and the grip is still taken out, once Qt's own call has"
			      " unwound");
		}

		// THE RELATIONSHIP, not either frame. The same window rendered with
		// Qt's grip switched on and with it switched off must come out the
		// same cells -- which is the claim, "it costs a status bar nothing".
		// An assertion on one frame would say what a status bar looks like
		// today and go stale the next time anything in one moves; this can
		// only fail if the grip starts costing something again.
		const auto render_bar = [](bool grip_enabled) {
			QMainWindow win;
			win.setCentralWidget(new QLabel(QStringLiteral("body")));
			win.statusBar()->addWidget(new QLabel(
			    QStringLiteral("wlan0 up, dhcp lease 12h, gw 192.168.1.1")));
			win.statusBar()->setSizeGripEnabled(grip_enabled);
			show(win, 30, 7);
			CellBuffer b(30, 7);
			render_once(win, b);
			return b.to_text();
		};
		CHECK(render_bar(true) == render_bar(false),
		      "and costs a status bar nothing: the same window renders the "
		      "same cells with Qt's grip switched on as with it switched off");

		// THE DETECTOR THAT FOUND IT, kept as a check. These tests run under
		// a theme whose every role answers Color::Default, so an Rgb colour
		// in a frame is raw painting that reached a cell without passing
		// through the style -- a pen, a gradient, a pixmap. The grip's black
		// corner was the only one a plain main window had.
		const auto raw_cells = [](const CellBuffer &b) {
			int n = 0;
			for (int y = 0; y < b.rows(); ++y) {
				for (int x = 0; x < b.cols(); ++x) {
					if (b.at(x, y).bg.kind() == Color::Rgb
					    || b.at(x, y).fg.kind() == Color::Rgb) ++n;
				}
			}
			return n;
		};
		{
			QMainWindow win;
			win.setCentralWidget(new QLabel(QStringLiteral("body")));
			win.statusBar()->addWidget(new QLabel(QStringLiteral("ready")));
			show(win, 30, 7);
			CellBuffer b(30, 7);
			render_once(win, b);
			CHECK(raw_cells(b) == 0,
			      "and a main window with a status bar leaves no cell "
			      "carrying a colour the theme never named");
		}
		// AND THE ELEMENT A GRIP WITH NO CELLS NEVER ASKS FOR. The escape
		// above is the only way to reach CE_SizeGrip at all, so it is the
		// only fixture that can test it: the application asks for its grip
		// back and gives it a size, and the base style's own grip lands on
		// a cell as an opaque black ground when nothing answers the element.
		{
			QMainWindow win;
			win.setCentralWidget(new QLabel(QStringLiteral("body")));
			win.statusBar()->addWidget(new QLabel(QStringLiteral("ready")));
			show(win, 30, 7);
			win.statusBar()->setSizeGripEnabled(true);
			QCoreApplication::processEvents();
			for (QSizeGrip *g : win.statusBar()->findChildren<QSizeGrip *>())
				g->setGeometry(28 * GridMetrics::cw(), 0,
				               2 * GridMetrics::cw(), GridMetrics::ch());
			QCoreApplication::processEvents();
			CellBuffer b(30, 7);
			render_once(win, b);
			CHECK(raw_cells(b) == 0,
			      "and a grip an application sized itself draws nothing "
			      "rather than the base style's own");
		}
		GridGuard::reset();
	}

	// A TOOLBAR'S OWN GROUND, which the base style was painting under
	// everything. QToolBar::paintEvent() asks for CE_ToolBar and reaches
	// PE_PanelToolBar only when the bar floats, so answering the primitive
	// alone left every docked toolbar in the tree drawn by the base style:
	// eighteen cells of horizontal rule on an #f4f4f4 ground, and the rule
	// visible only where no button covered it. Same detector as the size
	// grip above -- an Rgb colour under a theme whose every role answers
	// Default is raw painting that did not pass through the style.
	{
		const auto toolbar_frame = [](bool separator) {
			QMainWindow win;
			win.setCentralWidget(new QLabel(QStringLiteral("body")));
			QToolBar *bar = win.addToolBar(QStringLiteral("main"));
			bar->addAction(QStringLiteral("Open"));
			if (separator) bar->addSeparator();
			bar->addAction(QStringLiteral("Save"));
			show(win, 30, 7);
			CellBuffer b(30, 7);
			render_once(win, b);
			int raw = 0;
			for (int y = 0; y < b.rows(); ++y) {
				for (int x = 0; x < b.cols(); ++x) {
					if (b.at(x, y).bg.kind() == Color::Rgb
					    || b.at(x, y).fg.kind() == Color::Rgb) ++raw;
				}
			}
			return QPair<int, QString>(raw, b.to_text().split(
			                                    QLatin1Char('\n')).value(0));
		};
		const QPair<int, QString> plain = toolbar_frame(false);
		CHECK(plain.first == 0,
		      "a docked toolbar leaves no cell carrying a colour the theme "
		      "never named");
		// The rule and the buttons are one claim: what was wrong was not
		// only the ground but that the bar's empty extent carried a line.
		// Asserted as "nothing after the last button" rather than as the
		// whole row's text, which would go stale the next time a button
		// changes width.
		CHECK(plain.second.trimmed() == QStringLiteral("[Open][Save]"),
		      "and its empty extent is empty rather than a rule that starts "
		      "after the last button");
		const QPair<int, QString> separated = toolbar_frame(true);
		CHECK(separated.first == 0
		      && separated.second.trimmed()
		             == QStringLiteral("[Open]\u2502[Save]"),
		      "and a separator in one is this style's glyph on no ground of "
		      "its own");
		GridGuard::reset();
	}

	// A QToolBox, which nothing here had ever rendered and which came out as
	// rules and diagonals: QCommonStyle draws a section's tab as a polygon
	// with a corner, and on a grid that arrived as a #7b7b7b rule trailing
	// each title, ending in a box-drawing diagonal, with a stray rule on a
	// row of its own -- 76 Rgb cells in a three-section box. Drawn here as
	// what a tool box IS, a disclosure list, with the tree's own pair of
	// marks.
	{
		QWidget host;
		auto *v = new QVBoxLayout(&host);
		auto *box = new QToolBox;
		box->addItem(new QLabel(QStringLiteral("alpha")),
		             QStringLiteral("One"));
		box->addItem(new QLabel(QStringLiteral("beta")),
		             QStringLiteral("Two"));
		box->addItem(new QLabel(QStringLiteral("gamma")),
		             QStringLiteral("Three"));
		v->addWidget(box);
		show(host, 30, 9);
		CellBuffer b(30, 9);
		render_once(host, b);
		int raw = 0;
		for (int y = 0; y < b.rows(); ++y) {
			for (int x = 0; x < b.cols(); ++x) {
				if (b.at(x, y).bg.kind() == Color::Rgb
				    || b.at(x, y).fg.kind() == Color::Rgb) ++raw;
			}
		}
		CHECK(raw == 0,
		      "a tool box leaves no cell carrying a colour the theme never "
		      "named");
		const QPoint open = findText(b, QStringLiteral("One"));
		const QPoint shut = findText(b, QStringLiteral("Two"));
		const QPoint last = findText(b, QStringLiteral("Three"));
		CHECK(open.x() >= 2 && shut.x() >= 2 && last.x() >= 2
		      && b.at(open.x() - 2, open.y()).ch == QStringLiteral("\u25be")
		      && b.at(shut.x() - 2, shut.y()).ch == QStringLiteral("\u25b8")
		      && b.at(last.x() - 2, last.y()).ch == QStringLiteral("\u25b8"),
		      "and each section says whether it is open, with the same pair "
		      "of marks a tree uses");
		// THE RELATIONSHIP rather than either attribute: what matters is
		// that the open section differs from the shut ones, not which
		// attribute spells it. A check on Attr::Reverse alone would go
		// stale the day the mark changes and would have passed with every
		// section reversed.
		const Attrs a_open = b.at(open.x(), open.y()).attrs;
		const Attrs a_shut = b.at(shut.x(), shut.y()).attrs;
		CHECK(a_open != a_shut && a_shut == Attrs(),
		      "and the open one is marked where the shut ones are plain");
		// A tool box's section headers are Qt::NoFocus and in nobody's tab
		// chain, so a keyboard user cannot open a section at all. That is
		// the application's to answer, and pointer_only() already names
		// them -- a QToolBoxButton is a QAbstractButton, so the audit
		// covers it by construction. Asserted here because this block is
		// where somebody will next read about a tool box.
		CHECK(pointer_only(&host).size() == 3,
		      "and its three section headers are named pointer-only, "
		      "legible now and still not openable from the keyboard");
		GridGuard::reset();
	}

	// AND THE REMEDY, which is one character rather than a focus policy: a
	// mnemonic in the section title. Qt registers a shortcut for it on the
	// header button, so Alt opens that section, and pointer_only() stops
	// naming it -- measured, all three at once. The letter is underlined
	// because it is the ONLY key into a shut section: a header is
	// Qt::NoFocus and in nobody's tab chain, so an unmarked letter is a key
	// nobody finds.
	{
		QWidget host;
		auto *v = new QVBoxLayout(&host);
		auto *box = new QToolBox;
		box->addItem(new QLabel(QStringLiteral("alpha")),
		             QStringLiteral("&One"));
		box->addItem(new QLabel(QStringLiteral("beta")),
		             QStringLiteral("T&wo"));
		v->addWidget(box);
		show(host, 30, 8);
		CellBuffer b(30, 8);
		render_once(host, b);
		CHECK(pointer_only(&host).isEmpty(),
		      "a tool box whose titles carry a mnemonic names nobody, the "
		      "letter being a key that opens the section");
		const QPoint one = findText(b, QStringLiteral("One"));
		const QPoint two = findText(b, QStringLiteral("Two"));
		// THE RELATIONSHIP between the marked letter and its neighbours,
		// rather than the attribute alone: what is wrong when this fails is
		// that the letter is not picked out, and "T&wo" is in the fixture
		// so a check that assumed the first letter would pass for the wrong
		// reason.
		const bool first_marked =
		    one.x() >= 0
		    && (b.at(one.x(), one.y()).attrs & Attr::Underline)
		    && !(b.at(one.x() + 1, one.y()).attrs & Attr::Underline);
		const bool inner_marked =
		    two.x() >= 0
		    && (b.at(two.x() + 1, two.y()).attrs & Attr::Underline)
		    && !(b.at(two.x(), two.y()).attrs & Attr::Underline);
		CHECK(first_marked && inner_marked,
		      "and the letter it uses is underlined, wherever in the title "
		      "the ampersand sits");
		GridGuard::reset();
	}

	// A CARET OR A MARK, NEVER NEITHER. A one-row editor shows focus with
	// the terminal's cursor and draws nothing of its own -- right for a
	// QLineEdit, and wrong for a control the cursor is not placed on.
	// QKeySequenceEdit is that control and it is the purest "type here"
	// widget Qt ships: its internal QLineEdit's focus proxy is the outer
	// widget, so the focus lands on the outer, which does not carry
	// WA_InputMethodEnabled because it takes raw key presses rather than
	// input-method text. focus_invisible() named it and nothing else in a
	// sweep of twenty-five standard controls.
	//
	// COMPARED INSIDE THE CANDIDATE'S OWN RECTANGLE, which is not a detail:
	// the first version of this block compared whole frames, and focusing
	// one widget takes the mark OFF another, so "the screen changed" was
	// satisfied by the BUTTON losing its reverse. The control below caught
	// it -- a plain line edit came out different from itself -- which is
	// the only reason it is written this way. focus_invisible() restricts
	// the comparison the same way and says so in its own comment.
	{
		const auto own_cells = [](QWidget &host, QWidget *w, int cols,
		                          int rows) {
			CellBuffer b(cols, rows);
			render_once(host, b);
			const QPoint at = w->mapTo(&host, QPoint());
			const int x0 = at.x() / GridMetrics::cw();
			const int y0 = at.y() / GridMetrics::ch();
			QString sig;
			for (int y = y0; y < y0 + qMax(1, w->height() / GridMetrics::ch())
			                 && y < b.rows(); ++y) {
				for (int x = x0; x < x0 + qMax(1, w->width() / GridMetrics::cw())
				                 && x < b.cols(); ++x)
					sig += b.at(x, y).ch
					     + QString::number(unsigned(b.at(x, y).attrs));
			}
			return sig;
		};
		QWidget host;
		auto *v = new QVBoxLayout(&host);
		auto *elsewhere = new QPushButton(QStringLiteral("Elsewhere"));
		auto *keys = new QKeySequenceEdit;
		auto *plain = new QLineEdit(QStringLiteral("plain"));
		v->addWidget(elsewhere);
		v->addWidget(keys);
		v->addWidget(plain);
		show(host, 26, 7);
		const auto focus_on = [&host](QWidget *w) {
			w->setFocus();
			set_focus_widget(w);
			QCoreApplication::processEvents();
		};
		focus_on(elsewhere);
		const QString keys_off = own_cells(host, keys, 26, 7);
		const QString plain_off = own_cells(host, plain, 26, 7);
		focus_on(keys);
		const QString keys_on = own_cells(host, keys, 26, 7);
		focus_on(plain);
		const QString plain_on = own_cells(host, plain, 26, 7);
		CHECK(keys_on != keys_off,
		      "a focused key sequence edit differs inside its own cells "
		      "from an unfocused one, the cursor not being placed on a "
		      "widget that takes no input-method text");
		// THE CONTROL, the same rule from the other side: a plain line edit
		// must stay unmarked, because the caret marks it. A fix that marked
		// every focused editor would satisfy the check above and fail here.
		CHECK(plain_on == plain_off,
		      "and a plain line edit still draws no mark of its own, the "
		      "terminal's cursor being what says where the typing goes");
		GridGuard::reset();
	}



	// A TAB'S MNEMONIC IS MARKED WHILE THE KEY ANSWERS, and not before.
	// 8.37 recorded a tab's letter as doing nothing and left it unmarked on
	// the rule this file states for the push button -- "underlining a key
	// that does nothing is worse than leaving it bare". The key answers
	// under the conventions as of 8.155, measured again 2026-10-22: Alt+S
	// on a tab labelled "&Second" switches to it with the bundle on and
	// does nothing with it off. So the mark follows the answer.
	//
	// ASSERTED IN BOTH STATES, which is the whole point: a mark that
	// appeared with the conventions off would be promising a key that does
	// nothing, and one that never appeared would be hiding a key that
	// works.
	{
		const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
		QString on_row, off_row, on_mark, off_mark;
		for (int conv = 0; conv < 2; ++conv) {
			set_keyboard_conventions(conv != 0);
			QWidget host;
			host.setAttribute(Qt::WA_DontShowOnScreen);
			auto *tabs = new QTabWidget(&host);
			tabs->addTab(new QLabel(QStringLiteral("a")),
			             QStringLiteral("&First"));
			tabs->addTab(new QLabel(QStringLiteral("b")),
			             QStringLiteral("Se&cond"));
			tabs->setGeometry(0, 0, 30 * cw, 5 * ch);
			host.resize(GridMetrics::cells(30, 6));
			host.show();
			QCoreApplication::processEvents();
			CellBuffer b(30, 6);
			render_once(host, b);
			QString row, mark;
			for (int x = 0; x < b.cols(); ++x) {
				row += b.at(x, 0).ch;
				mark += (b.at(x, 0).attrs & Attr::Underline)
				        ? QLatin1Char('U') : QLatin1Char('.');
			}
			if (conv) { on_row = row; on_mark = mark; }
			else      { off_row = row; off_mark = mark; }
			GridGuard::reset();
		}
		set_keyboard_conventions(false);
		printf("info: a tab bar with the conventions off |%s| and on |%s|\n",
		       qPrintable(off_mark.left(16)), qPrintable(on_mark.left(16)));
		// The LETTERS rather than the columns: the mark has to be on the
		// `F` of First and the `c` of Second, which is what says it found
		// the mnemonic rather than a cell that happens to be there.
		int marked = 0, wrong = 0;
		for (int x = 0; x < on_mark.size(); ++x) {
			if (on_mark.at(x) != QLatin1Char('U')) continue;
			++marked;
			const QChar g = on_row.at(x);
			if (g != QLatin1Char('F') && g != QLatin1Char('c')) ++wrong;
		}
		CHECK(marked == 2 && wrong == 0,
		      "a tab's mnemonic letter is underlined under the keyboard"
		      " conventions, which is when Alt and that letter reach it");
		CHECK(!off_mark.contains(QLatin1Char('U')) && off_row == on_row,
		      "and it is bare without them, a mark for a key that does"
		      " nothing being worse than none -- the glyphs being identical"
		      " either way");
	}

	// THE CARET GOES WHERE THE TEXT WAS DRAWN, which it did not for wide
	// text. The caret's cell comes from Qt's ImCursorRectangle, which is in
	// PIXELS at the font's advance over the text before it -- and this
	// library draws a two-column cluster in two CELLS whatever the font
	// says. Measured 2026-10-22 on a twenty-cell field with the caret at
	// the end:
	//
	//     abcd           drawn to cell 4, caret cell 5    right
	//     four CJK       drawn to cell 8, caret cell 7     two adrift
	//     ab + four CJK  drawn to cell 10, caret cell 9    two adrift
	//
	// The cursor sat ON the text rather than after it, and drifted further
	// with every wide character. The caret is the thing a terminal user's
	// eye follows, which is the compositor's own argument for recording it
	// in a snapshot at all.
	//
	// ASSERTED AS THE RELATIONSHIP: the caret's cell is one past the last
	// cell the text occupies, read off the BUFFER rather than computed --
	// a wide cluster's continuation cell is what makes the last cell two
	// past the last glyph. The ASCII row is the control and it is the half
	// that says the correction is zero where the font already agrees.
	{
		const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
		QString cjk;
		for (int k = 0; k < 4; ++k) cjk += QChar(0x4fdd + k);
		int adrift = 0, cases = 0;
		for (const QString &text : { QStringLiteral("abcd"), cjk,
		                             QStringLiteral("ab") + cjk }) {
			QWidget host;
			host.setAttribute(Qt::WA_DontShowOnScreen);
			auto *ed = new QLineEdit(&host);
			ed->setGeometry(0, 0, 20 * cw, ch);
			ed->setText(text);
			ed->setCursorPosition(text.size());
			host.resize(GridMetrics::cells(20, 2));
			host.show();
			QCoreApplication::processEvents();
			ed->setFocus();
			QCoreApplication::processEvents();
			set_focus_widget(ed);
			InputRouter r(&host);
			CellBuffer b(20, 2);
			int at = -1;
			{
				Compositor c(&host, &r);
				c.compose(b);
				if (const std::optional<QPoint> p = c.cursor_cell())
					at = p->x();
			}
			// The last cell the text occupies: the closing bracket is not
			// text, and a wide cluster's continuation cell counts.
			int last = -1;
			for (int x = 0; x < b.cols(); ++x) {
				const QString g = b.at(x, 0).ch;
				if (!g.isEmpty() && g != QStringLiteral(" ")
				    && g != QStringLiteral("]"))
					last = b.at(x, 0).width == 2 ? x + 1 : x;
			}
			++cases;
			if (at != last + 1) {
				++adrift;
				printf("info:   |%s|: the caret is at cell %d and the text"
				       " ends at %d\n", qPrintable(text), at, last);
			}
			GridGuard::reset();
		}
		printf("info: %d of %d field(s) put the caret somewhere other than"
		       " after their text\n", adrift, cases);
		CHECK(cases == 3 && adrift == 0,
		      "a caret sits one cell past the text before it, counted in"
		      " cells, so a field of wide characters does not put the"
		      " terminal's cursor inside its own text");
	}

	// A FRAMED EDITOR'S BORDER IS CONTINUOUS, which it was not: a spin box
	// three rows tall drew its corners and its sides and almost none of its
	// top or bottom, and the editable combo and the date-time edit shared
	// it while a plain QLineEdit and a non-editable combo were complete.
	//
	// The cause was coverage rather than drawing. SC_SpinBoxEditField
	// answered a rect as tall as the whole widget -- `qMax(ch, r.height())`
	// -- so the embedded QLineEdit occupied the frame's own rows and painted
	// over the horizontals across every cell it spanned. The corners and the
	// cells under the arrows survived because the field did not reach them,
	// which is why it read as a partial border rather than a missing one.
	//
	// Asserted as the ABSENCE OF A GAP rather than as an exact row: every
	// cell between the two corners carries the horizontal, whatever the
	// glyphs are. A pinned row would go stale if the box characters changed;
	// this says the thing that was wrong.
	{
		const auto unbroken = [](QWidget &w, int cols, int rows) {
			w.setAttribute(Qt::WA_DontShowOnScreen);
			w.resize(GridMetrics::cells(cols, rows));
			w.show();
			QCoreApplication::processEvents();
			CellBuffer b(cols, rows);
			render_once(w, b);
			const QStringList got = b.to_text().split(QLatin1Char('\n'));
			const QString top = got.value(0);
			if (top.size() < 3) return false;
			const QString h = top.mid(1, 1);
			if (h == QStringLiteral(" ")) return false;
			for (int x = 1; x < top.size() - 1; ++x)
				if (top.mid(x, 1) != h) return false;
			return true;
		};
		QSpinBox sp;
		sp.setValue(7);
		const bool spin_ok = unbroken(sp, 18, 3);
		QComboBox cb;
		cb.setEditable(true);
		cb.addItems({QStringLiteral("alpha")});
		const bool combo_ok = unbroken(cb, 18, 3);
		printf("info: a three-row spin box's top border is unbroken %d, and"
		       " an editable combo's %d\n", int(spin_ok), int(combo_ok));
		CHECK(spin_ok,
		      "a framed spin box's top border has no gap, its editor sitting"
		      " inside the frame rather than over it");
		CHECK(combo_ok,
		      "and an editable combo's border has none either, which is the"
		      " same rect answering for the same reason");
	}

	// AND AN ARROW'S CELL DOES NOT REACH INTO THOSE SAME FRAME ROWS, which
	// is the other half of the rect above and was left behind by the fix to
	// it. SC_SpinBoxEditField was inset so a framed editor stopped painting
	// over its own border; SC_SpinBoxUp, SC_SpinBoxDown and SC_ComboBoxArrow
	// went on answering `qMax(ch, r.height())` -- the whole widget.
	//
	// Measured at 18x3 before the fix, by printing the drawn row beside
	// hitTestComplexControl's answer per cell:
	//
	//     spin row 0 drawn [+----------------+] hit [FFFFFFFFFFFFFFFUDF]
	//     spin row 1 drawn [|7             ^v|] hit [FFFFFFFFFFFFFFFUDF]
	//
	// so the two border cells above the arrows answered SC_SpinBoxUp and
	// SC_SpinBoxDown: clicking a plain stretch of border stepped the value,
	// and the bottom border did it too. The glyphs are drawn on the middle
	// row only, which is why the picture looked right while the clicking
	// did not. Qt's own QCommonStyle insets these by PM_SpinBoxFrameWidth.
	//
	// Asserted in BOTH directions off one picture, because agreement is the
	// half that breaks silently: the row the glyph is drawn on must be
	// inside the rect, and the border rows must not be. A fix answering an
	// empty rect satisfies the second and fails the first.
	{
		const auto row_of = [](const CellBuffer &b, int rows, QChar g) {
			const QStringList got = b.to_text().split(QLatin1Char('\n'));
			for (int y = 0; y < rows; ++y)
				if (got.value(y).contains(g)) return y;
			return -1;
		};
		const int ch = GridMetrics::ch();
		const auto covers = [ch](const QRect &q, int y) {
			return y * ch >= q.top() && y * ch <= q.bottom();
		};
		const int cols = 18, rows = 3;

		QSpinBox sp;
		sp.setValue(7);
		show(sp, cols, rows);
		CellBuffer sb(cols, rows);
		render_once(sp, sb);
		const int sglyph = row_of(sb, rows, QChar(0x25b4));
		QStyleOptionSpinBox so;
		so.initFrom(&sp);
		so.rect = sp.rect();
		so.frame = sp.hasFrame();
		so.buttonSymbols = sp.buttonSymbols();
		so.subControls = QStyle::SC_All;
		const QRect up = sp.style()->subControlRect(
		    QStyle::CC_SpinBox, &so, QStyle::SC_SpinBoxUp, &sp);
		const QRect down = sp.style()->subControlRect(
		    QStyle::CC_SpinBox, &so, QStyle::SC_SpinBoxDown, &sp);
		printf("info: a three-row spin box draws its arrows on row %d, and"
		       " SC_SpinBoxUp spans rows %d..%d of %d\n", sglyph,
		       up.top() / ch, up.bottom() / ch, rows);
		CHECK(sglyph > 0 && covers(up, sglyph) && covers(down, sglyph),
		      "a framed spin box's arrow cells reach the row its arrows are"
		      " drawn on, the rect and the picture agreeing");
		CHECK(!covers(up, 0) && !covers(down, 0) && !covers(up, rows - 1)
		      && !covers(down, rows - 1),
		      "and neither reaches the border rows above or below them,"
		      " where a click would step the value with no arrow in sight");

		QComboBox cb;
		cb.setEditable(true);
		cb.addItems({QStringLiteral("alpha")});
		show(cb, cols, rows);
		CellBuffer cbb(cols, rows);
		render_once(cb, cbb);
		const int cglyph = row_of(cbb, rows, QChar(0x25be));
		QStyleOptionComboBox co;
		co.initFrom(&cb);
		co.rect = cb.rect();
		co.frame = cb.hasFrame();
		co.editable = cb.isEditable();
		co.subControls = QStyle::SC_All;
		const QRect ar = cb.style()->subControlRect(
		    QStyle::CC_ComboBox, &co, QStyle::SC_ComboBoxArrow, &cb);
		CHECK(cglyph > 0 && covers(ar, cglyph),
		      "an editable combo's arrow cell reaches the row its arrow is"
		      " drawn on");
		CHECK(!covers(ar, 0) && !covers(ar, rows - 1),
		      "and not the border rows, where a click would open the popup"
		      " from a cell drawn as a plain border");
	}


	// A DECORATION REACHES BOTH WRITERS, which it did not. The fixture that
	// asserts the style and CellItemDelegate draw an item identically says
	// in its own comment that "a third [field] read by only one of them
	// fails here without anybody having thought to test that particular
	// property" -- and it cannot, because it builds items with text and no
	// icon. The third field was Qt::DecorationRole, and the blind spot was
	// in the control rather than in the claim.
	//
	// Measured on a QListWidget carrying a 16px icon:
	//
	//     style     row0[ file]        label at column 1, nothing reserved
	//     delegate  row0[    file]     three cells reserved and a placement
	//
	// so a program that had not installed qtty's delegate showed no icons in
	// any item view, which is the same shape as textElideMode and
	// displayAlignment before it and the same conclusion: the delegate is
	// the optional extra, so the default was the broken one.
	//
	// The second clause is the control, and it is the half that matters: if
	// BOTH writers ignored a decoration they would still agree, and an
	// agreement check would pass while saying nothing. So the label must
	// also sit further in WITH an icon than without one, which is the
	// property that fails if the cells are not really reserved.
	{
		const auto label_col = [](bool with_delegate, bool icon) {
			QPixmap px(16, 16);
			px.fill(Qt::red);
			QListWidget lw;
			lw.setFrameShape(QFrame::NoFrame);
			lw.setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
			lw.setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
			if (with_delegate)
				lw.setItemDelegate(new CellItemDelegate(&lw));
			lw.addItem(icon ? new QListWidgetItem(QIcon(px),
			                                      QStringLiteral("file"))
			                : new QListWidgetItem(QStringLiteral("file")));
			lw.setAttribute(Qt::WA_DontShowOnScreen);
			lw.resize(GridMetrics::cells(16, 3));
			lw.show();
			QCoreApplication::processEvents();
			CellBuffer b(16, 3);
			render_once(lw, b);
			return int(b.to_text().split(QLatin1Char('\n')).value(0)
			               .indexOf(QStringLiteral("file")));
		};
		const int s_icon = label_col(false, true);
		const int d_icon = label_col(true, true);
		const int s_bare = label_col(false, false);
		const int d_bare = label_col(true, false);
		printf("info: label column, style %d/%d and delegate %d/%d with and"
		       " without an icon\n", s_bare, s_icon, d_bare, d_icon);
		CHECK(s_icon > 0 && s_icon == d_icon,
		      "an item's decoration moves its label the same distance for"
		      " the style as for CellItemDelegate, one picture being drawn"
		      " by two writers");
		CHECK(s_icon > s_bare && d_icon > d_bare,
		      "and it moves the label at all, so the cells are reserved"
		      " rather than two writers agreeing to ignore it");
		GridGuard::reset();
	}


	// A DECORATION ABOVE THE TEXT TAKES ROWS, NOT COLUMNS, which is the
	// distinction sizeFromContents has always made -- it keeps an item's
	// extra rows precisely for this case, because "the icon is the item and
	// the text its caption" -- and which neither drawing path nor the
	// delegate's own sizeHint asked about.
	//
	// Reserving the icon's columns either way ate a four-cell icon-mode item
	// whole. Measured, before and after, on an item with a 2x2-cell icon:
	//
	//     caption drawn ' cap'   then nothing at all, 0 cells of ink
	//
	// because the row run had no columns left and the label elided to the
	// empty string. The caption is an item's identity in icon mode, so this
	// is the whole item going blank.
	//
	// decoration_beside() is one predicate with FOUR consumers now: the
	// style's sizing, the style's drawing, the delegate's drawing and the
	// delegate's sizing. The last was the subtle one -- it added the icon's
	// columns to an icon-mode item, answering 7 cells where the style
	// answered 4, so the two writers drew the caption in different columns
	// because their RECTS disagreed rather than their layout.
	{
		struct Shot { int row, col, cols; };
		const auto shot = [](bool icon_mode, bool with_delegate) {
			QPixmap px(2 * GridMetrics::cw(), 2 * GridMetrics::ch());
			px.fill(Qt::red);
			QListWidget lw;
			lw.setFrameShape(QFrame::NoFrame);
			lw.setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
			lw.setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
			if (icon_mode) lw.setViewMode(QListView::IconMode);
			if (with_delegate)
				lw.setItemDelegate(new CellItemDelegate(&lw));
			lw.setIconSize(px.size());
			lw.addItem(new QListWidgetItem(QIcon(px), QStringLiteral("cap")));
			lw.setAttribute(Qt::WA_DontShowOnScreen);
			lw.resize(GridMetrics::cells(14, 5));
			lw.show();
			QCoreApplication::processEvents();
			CellBuffer b(14, 5);
			render_once(lw, b);
			const QStringList got = b.to_text().split(QLatin1Char('\n'));
			Shot o{-1, -1, lw.visualItemRect(lw.item(0)).width()
			                   / GridMetrics::cw()};
			for (int y = 0; y < 5 && o.row < 0; ++y) {
				const int at = got.value(y).indexOf(QStringLiteral("cap"));
				if (at >= 0) { o.row = y; o.col = at; }
			}
			return o;
		};
		const Shot is = shot(true, false), id = shot(true, true);
		const Shot ls = shot(false, false), ld = shot(false, true);
		printf("info: icon-mode caption at row/col %d/%d style and %d/%d"
		       " delegate, item %d and %d cells wide\n", is.row, is.col,
		       id.row, id.col, is.cols, id.cols);
		// THE REGRESSION ITSELF: the caption is drawn at all.
		CHECK(is.row >= 0 && id.row >= 0,
		      "an icon-mode item draws its caption, the icon taking rows"
		      " rather than every column the label needed");
		// And on the row AFTER the picture's two, which is what "above"
		// means and what the reserved rows were kept for.
		CHECK(is.row == 2 && id.row == 2,
		      "and on the row after the picture, which is the shape the"
		      " extra rows were reserved for");
		// The two writers agree, and they agree because they size the item
		// alike -- a rect disagreement reads exactly like a layout one.
		CHECK(is.row == id.row && is.col == id.col && is.cols == id.cols,
		      "and the style and CellItemDelegate put it in the same cell"
		      " of an item they measure the same width");
		// THE CONTROL, the other side of the predicate: beside a decoration
		// the caption still moves along the row rather than down it, so a
		// fix that sent every decoration to the rows above fails here.
		CHECK(ls.col > 1 && ld.col > 1 && ls.row == ld.row && ls.row < 2,
		      "while a decoration beside the text still pushes the caption"
		      " along its own row");
		GridGuard::reset();
	}


	// A MIRRORED SLIDER'S HANDLE, which nothing asserted either way.
	//
	// It is CORRECT and was correct before this check existed, and the
	// interesting part is how nearly it was "fixed". Asking Fusion and this
	// style for SC_SliderHandle with a hand-built QStyleOptionSlider -- the
	// method that settled the item view in 8.420 -- said Fusion mirrored a
	// 200px slider at value 20 to 148..162 while this answered cell 3 both
	// ways, which reads exactly like the family's standing fault.
	//
	// It was an artifact of the OPTION. QSlider normalises a mirrored
	// horizontal slider into `upsideDown` and hands the style `direction` =
	// Qt::LeftToRight, so that a style does not mirror a second time:
	// measured by printing what the drawing actually receives,
	// `upsideDown=1 dir=LTR`, handle in cell 16 of 20. The hand-built option
	// carried `upsideDown=0 dir=RTL`, a pair Qt never produces here --
	// Fusion mirrors it because Fusion reads `direction`, this style does not
	// because it reads `upsideDown`, and both are right about real widgets.
	//
	// So this asserts the RENDERED handle of a real slider and builds no
	// option at all. The hit path is the router suite's to test, through a
	// click, where the option is Qt's own.
	{
		const int cols = 20;
		const auto drawn_cell = [cols](Qt::LayoutDirection d) {
			QApplication::setLayoutDirection(d);
			QSlider sl(Qt::Horizontal);
			sl.setRange(0, 100);
			sl.setValue(20);
			sl.setLayoutDirection(d);
			sl.setFixedSize(cols * GridMetrics::cw(), GridMetrics::ch());
			sl.setAttribute(Qt::WA_DontShowOnScreen);
			sl.show();
			QCoreApplication::processEvents();
			CellBuffer b(cols, 2);
			render_once(sl, b);
			QString row;
			for (int x = 0; x < b.cols(); ++x) row += b.at(x, 0).ch;
			QApplication::setLayoutDirection(Qt::LeftToRight);
			return int(row.indexOf(QChar(0x25cf)));
		};
		const int l = drawn_cell(Qt::LeftToRight);
		const int r = drawn_cell(Qt::RightToLeft);
		printf("info: a slider at 20 of 100 draws its handle in cell %d"
		       " left-to-right and %d mirrored, of %d\n", l, r, cols);
		// The nearest cell to 3.8, which is Qt's rounding.
		CHECK(l == 4,
		      "a left-to-right slider at a fifth of its range draws its"
		      " handle a fifth along, which is where it was measured");
		CHECK(r == cols - 1 - l,
		      "and a mirrored one puts it the same distance from the other"
		      " end, which QSlider asks for through upsideDown rather than"
		      " through the layout direction");
		GridGuard::reset();
	}


	// A CHECKABLE GROUP BOX'S INDICATOR MIRRORS, which it did not: the
	// title moved to the far end under Qt::RightToLeft and `[x]` stayed in
	// cells 0 to 2, leaving the indicator detached from the words it belongs
	// to and on the side no built-in style uses.
	//
	// Settled against a REAL Fusion widget rendered to pixels, with no style
	// option built by hand -- which is 8.429's lesson, where a fabricated
	// `QStyleOptionSlider` invented a defect that was not there. The
	// indicator was localised by diffing CHECKED against UNCHECKED, so the
	// frame's own ink cannot be mistaken for it:
	//
	//     fusion ltr  the mark moves at x=3..12 of 200
	//     fusion rtl  the mark moves at x=187..196
	//
	// an exact mirror, 200 - 1 - 12 == 187.
	//
	// Asserted here off the rendered CELLS for the same reason. The hit
	// target needs no separate assertion in this one case: Qt's CC_GroupBox
	// asks SC_GroupBoxCheckBox and draws PE_IndicatorCheckBox into it, so
	// the picture and the click cannot part company -- unlike the spin box
	// and the tool button, where the drawing carries its own arithmetic and
	// the pairing has to be checked.
	{
		const int cols = 14;
		struct Shot { int ind, title; };
		const auto shot = [cols](Qt::LayoutDirection d) {
			QApplication::setLayoutDirection(d);
			QGroupBox g(QStringLiteral("Gp"));
			g.setCheckable(true);
			g.setLayoutDirection(d);
			g.setAttribute(Qt::WA_DontShowOnScreen);
			g.resize(GridMetrics::cells(cols, 3));
			g.show();
			QCoreApplication::processEvents();
			CellBuffer b(cols, 3);
			render_once(g, b);
			QString row;
			for (int x = 0; x < b.cols(); ++x) row += b.at(x, 0).ch;
			QApplication::setLayoutDirection(Qt::LeftToRight);
			return Shot{int(row.indexOf(QLatin1Char('['))),
			            int(row.indexOf(QStringLiteral("Gp")))};
		};
		const Shot l = shot(Qt::LeftToRight), r = shot(Qt::RightToLeft);
		printf("info: a checkable group box puts its indicator at cell %d"
		       " and its title at %d; mirrored, %d and %d\n",
		       l.ind, l.title, r.ind, r.title);
		CHECK(l.ind == 0 && l.title > l.ind + 2,
		      "a left-to-right group box carries its check indicator in the"
		      " first three cells and its title after them");
		CHECK(r.ind == cols - 3 && r.title >= 0 && r.title + 1 < r.ind,
		      "and a mirrored one carries it in the last three, with the"
		      " title before it, which is where Qt puts them");
		GridGuard::reset();
	}


	// AN INDICATOR AND ITS LABEL MIRROR TOGETHER, which is the question two
	// defects in this family were instances of: the tool button moved its
	// menu arrow and left the label on top of it, and the group box moved
	// its title and left the indicator behind. Both are fixed; these two are
	// the members that were already right and had nothing asserting it.
	//
	// The population for "an indicator drawn beside a label" is the check
	// box, the radio button, the group box, the tool button, the push
	// button -- whose brackets are symmetric, so there is nothing to mirror
	// -- the item view, and the spin box and combo. Two carried the fault.
	// These are the two cheapest to pin and the ones a reader is most
	// likely to assume.
	//
	// AND WHAT THEY DO NOT CATCH, which is the half worth stating. This
	// style overrides only PE_IndicatorCheckBox -- the glyph -- and leaves
	// SE_CheckBoxIndicator and SE_CheckBoxContents to QCommonStyle, which
	// mirrors them through visualRect. **So these two mirror because Qt does
	// it, not because this style does**, and there is no code here to
	// sabotage for the property: they cannot be seen to fail, and they are
	// not evidence about this style's own arithmetic. What they are good for
	// is the day somebody overrides that geometry the way CC_GroupBox
	// already does, which is exactly how the group box came to be wrong.
	{
		const int cols = 16;
		struct Row { int ind, label; };
		const auto shot = [cols](Qt::LayoutDirection d, int row,
		                         const QString &text, QChar open) {
			QApplication::setLayoutDirection(d);
			QWidget host;
			host.setLayoutDirection(d);
			auto *v = new QVBoxLayout(&host);
			v->setContentsMargins(0, 0, 0, 0);
			v->setSpacing(0);
			auto *c = new QCheckBox(QStringLiteral("Wrap"), &host);
			c->setFixedHeight(GridMetrics::ch());
			v->addWidget(c);
			auto *r = new QRadioButton(QStringLiteral("Both"), &host);
			r->setFixedHeight(GridMetrics::ch());
			v->addWidget(r);
			show(host, cols, 3);
			CellBuffer b(cols, 3);
			render_once(host, b);
			const QString line =
			    b.to_text().split(QLatin1Char('\n')).value(row);
			QApplication::setLayoutDirection(Qt::LeftToRight);
			return Row{int(line.indexOf(open)), int(line.indexOf(text))};
		};
		// The check box is on the first row and the radio on the third,
		// which is this fixture's spacing rather than anything asserted.
		const Row cl = shot(Qt::LeftToRight, 0, QStringLiteral("Wrap"),
		                    QLatin1Char('['));
		const Row cr = shot(Qt::RightToLeft, 0, QStringLiteral("Wrap"),
		                    QLatin1Char('['));
		const Row rl = shot(Qt::LeftToRight, 2, QStringLiteral("Both"),
		                    QLatin1Char('('));
		const Row rr = shot(Qt::RightToLeft, 2, QStringLiteral("Both"),
		                    QLatin1Char('('));
		printf("info: a check box is indicator %d label %d left-to-right and"
		       " %d / %d mirrored; a radio %d / %d and %d / %d\n",
		       cl.ind, cl.label, cr.ind, cr.label,
		       rl.ind, rl.label, rr.ind, rr.label);
		// Both halves move, which is the whole assertion: the indicator
		// crossing to the far end while the label stays is the shape that
		// cost the tool button its arrow.
		CHECK(cl.ind == 0 && cl.label > cl.ind
		          && cr.ind == cols - 3 && cr.label < cr.ind,
		      "a check box's indicator and its label cross together when"
		      " the layout mirrors, rather than one of the two moving");
		CHECK(rl.ind == 0 && rl.label > rl.ind
		          && rr.ind == cols - 3 && rr.label < rr.ind,
		      "and a radio button's do too, which is the same drawing"
		      " asked about the other glyph");
		GridGuard::reset();
	}

	// A COMMAND LINK BUTTON SHOWS BOTH OF ITS LINES. QCommandLinkButton
	// clears the option's text and draws the title and the description
	// itself, one above the other -- the title with top 10 on a 19 px cell,
	// the description with top 24. Rounding each run's top to the nearest
	// row sent the title to row 1, where the description already correctly
	// was, and the description is drawn second: the button showed its
	// explanatory line and nothing naming the thing you press.
	//
	// Asserted on the two lines being on DIFFERENT rows and the title being
	// present, rather than on either row number, because what was wrong is
	// the collision and not the placement.
	{
		QCommandLinkButton b(QStringLiteral("Upgrade"),
		                     QStringLiteral("Takes about a minute"));
		b.setAttribute(Qt::WA_DontShowOnScreen);
		b.resize(GridMetrics::cells(30, 3));
		b.show();
		QCoreApplication::processEvents();
		CellBuffer buf(30, 3);
		render_once(b, buf);
		int title_row = -1, desc_row = -1;
		for (int y = 0; y < buf.rows(); ++y) {
			QString line;
			for (int x = 0; x < buf.cols(); ++x) line += buf.at(x, y).ch;
			if (line.contains(QStringLiteral("Upgrade"))) title_row = y;
			if (line.contains(QStringLiteral("Takes about"))) desc_row = y;
		}
		printf("info: a command link button's title is on row %d and its"
		       " description on row %d\n", title_row, desc_row);
		CHECK(title_row >= 0 && desc_row >= 0 && title_row != desc_row,
		      "a command link button shows its title as well as its"
		      " description, on two rows rather than one overwriting the"
		      " other");
		GridGuard::reset();
	}

	// A SCROLL BAR WITH NOTHING TO SCROLL FILLS ITS TRACK. Measured on
	// Fusion with the option QScrollBar itself fills: at range 4..4 it gives
	// SC_ScrollBarSlider 92 px of a 92 px groove. This drew a one-cell thumb
	// at the start, which is what a bar scrolled TO the start looks like --
	// so the picture promised more content below a view that was complete.
	//
	// The second range is the control, and it is the half that keeps the
	// fix from being "always full": a bar that really can scroll must not
	// fill its track.
	{
		const auto thumb_cells = [](int lo, int hi) {
			QScrollBar sb(Qt::Horizontal);
			sb.setAttribute(Qt::WA_DontShowOnScreen);
			sb.setRange(lo, hi);
			sb.resize(GridMetrics::cells(12, 1));
			sb.show();
			QCoreApplication::processEvents();
			CellBuffer b(12, 1);
			render_once(sb, b);
			int n = 0;
			for (int x = 0; x < b.cols(); ++x)
				if (b.at(x, 0).ch == QStringLiteral("█")) ++n;
			GridGuard::reset();
			return n;
		};
		const int empty = thumb_cells(4, 4), real = thumb_cells(4, 40);
		printf("info: an empty range gives a thumb of %d cell(s) and a"
		       " scrollable one %d, in a track of 10\n", empty, real);
		CHECK(empty == 10,
		      "a scroll bar with nothing to scroll fills its track, as Qt's"
		      " own answer does, rather than showing a thumb at the start");
		CHECK(real > 0 && real < 10,
		      "and one that really can scroll still does not, which is what"
		      " stops the fix from being a bar that is always full");
	}
	// THE LAYOUT MARGIN YIELDS BELOW THREE COLUMNS, set by the copyright
	// holder 2026-10-19 after 8.458. One column each side is the indent that
	// stops text touching the screen edge on a terminal eighty wide; on one
	// two columns wide it is the whole screen, which is section 7.8's 80x1
	// fault on the axis that was left alone.
	//
	// Asked through a REGISTERED BACKEND, because the clamp reads the
	// terminal's width and not the widget's -- a window whose layout minimum
	// exceeds the screen keeps its size and is scrolled, so the widget is
	// wide while the user can see one column. take_terminal() is how a size
	// is made known outside a run -- a PRIVATE header, reached the way this
	// suite already reaches the backend's, and not public API.
	{
		struct Sized : Qtty::NullBackend {
			using NullBackend::NullBackend;
		};
		const auto margin_at = [](int cols) {
			Sized b(QSize(cols, 4));
			Qtty::take_terminal(&b);
			QStyleOption o;
			const int m = QApplication::style()->pixelMetric(
			    QStyle::PM_LayoutLeftMargin, &o, nullptr);
			Qtty::release_terminal(&b);
			return m;
		};
		const int at1 = margin_at(1), at2 = margin_at(2);
		const int at3 = margin_at(3), at80 = margin_at(80);
		printf("info: the layout's side margin is %d px at one column, %d at"
		       " two, %d at three and %d at eighty, on a %d px cell\n",
		       at1, at2, at3, at80, GridMetrics::cw());
		CHECK(at1 == 0 && at2 == 0,
		      "the layout's side margin yields on a terminal one or two"
		      " columns wide, where two columns of indent are the screen");
		CHECK(at3 == GridMetrics::cw() && at80 == GridMetrics::cw(),
		      "and keeps its column from three columns up, which is where the"
		      " indent it was written for starts being affordable");

		// AND THE SYMPTOM, which is what 8.458 reported and the only thing
		// the clamp is for: a form on a one-column terminal showed nothing
		// at all, its one visible column being margin. The window does not
		// shrink to one column -- its layout minimum holds it wider and
		// section 7 scrolls it -- so what changed is that the first column
		// now carries the first glyph instead of the indent.
		Sized one(QSize(1, 4));
		Qtty::take_terminal(&one);
		QWidget win;
		win.setAttribute(Qt::WA_DontShowOnScreen);
		auto *v = new QVBoxLayout(&win);
		v->addWidget(new QLabel(QStringLiteral("Name")));
		win.resize(GridMetrics::cells(1, 4));
		win.show();
		QCoreApplication::processEvents();
		CellBuffer b(1, 4);
		render_once(win, b);
		int inked = 0;
		for (int y = 0; y < b.rows(); ++y)
			if (b.at(0, y).ch != QStringLiteral(" ")) ++inked;
		printf("info: a form on a one-column terminal inks %d of its %d"
		       " visible cell(s), first row [%s]\n", inked, b.rows(),
		       qPrintable(b.to_text().split(QLatin1Char('\n')).value(0)));
		Qtty::release_terminal(&one);
		CHECK(inked > 0,
		      "and a form on a one-column terminal shows something, the one"
		      " column a user can see no longer being spent on the indent");
		GridGuard::reset();
	}

	// A TOOLBAR WHOSE ACTIONS DO NOT FIT, which on a terminal is the
	// ORDINARY case rather than an edge one: eighty columns and five text
	// actions overflow at once, where a desktop window is wide enough that
	// most users never meet the button. Found by section 0d's method --
	// render a configuration nothing exercises and read it -- and what it
	// showed was `[Cut][Copy]` and nothing else, the `]` beside them being
	// the toolbar's own frame corner rather than a control.
	//
	// Qt builds a QToolBarExtension holding every action that did not fit,
	// and it drew NOTHING. Not the empty bracket pair the dock and calendar
	// buttons gave before their marks: the button is one cell wide, too
	// narrow for brackets, so an empty label left an empty cell and the
	// three actions behind it were invisible as well as unreachable.
	{
		const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
		const auto bar_with_five = [] {
			auto *tb = new QToolBar;
			for (const char *a : {"Cut", "Copy", "Paste", "Find", "Undo"})
				tb->addAction(QString::fromLatin1(a));
			return tb;
		};
		const auto drawn = [&](QToolBar *tb, int cols) {
			tb->setFixedSize(cols * cw, ch);
			tb->show();
			QCoreApplication::processEvents();
			CellBuffer b(cols, 1);
			render_once(*tb, b);
			GridGuard::reset();
			return b.to_text();
		};
		QToolBar *narrow = bar_with_five();
		const QString tight = drawn(narrow, 12);
		// The extension button and the actions it holds, read from Qt rather
		// than from the picture: the mark is only worth drawing if it stands
		// for a route, and a mark over an empty menu would be a lie the
		// snapshot could not catch.
		QToolButton *ext = nullptr;
		for (QToolButton *b : narrow->findChildren<QToolButton *>())
			if (b->objectName() == QLatin1String("qt_toolbar_ext_button"))
				ext = b;
		const int hidden = ext && ext->menu() ? ext->menu()->actions().size() : -1;
		QToolBar *wide = bar_with_five();
		const QString roomy = drawn(wide, 40);
		printf("info: a five-action toolbar at 12 cells draws [%s] with %d"
		       " action(s) behind the extension, and at 40 cells [%s]\n",
		       qPrintable(tight.trimmed()), hidden, qPrintable(roomy.trimmed()));
		CHECK(tight.contains(QStringLiteral("▸")),
		      "a toolbar whose actions do not fit marks the extension that"
		      " holds them, which drew nothing at all and is the only route"
		      " to what did not fit");
		CHECK(hidden == 3,
		      "and the mark stands for a real route rather than decoration,"
		      " the button holding every action that did not fit");
		// THE CONTROL, and it is the half that stops the check passing for a
		// style that marks every toolbar: a bar with room grows no extension
		// button, so the mark must be absent there.
		CHECK(!roomy.contains(QStringLiteral("▸"))
		      && roomy.contains(QStringLiteral("Undo")),
		      "while a toolbar with room draws every action and no mark at"
		      " all");
		delete narrow;
		delete wide;
	}

	// A TRISTATE ITEM'S BOX, which branch coverage named: the
	// PartiallyChecked arm of CellItemDelegate's check indicator had never
	// been taken, so the glyph a half-checked item shows was written and
	// never seen. Section 0d's own candidate list has "a tristate
	// checkbox's middle state" for a QCheckBox; an item view's box is a
	// different drawer with its own three-way decision.
	//
	// THE TWO EXERCISED STATES ARE THE CONTROLS and they are what stop a
	// wrong glyph passing: all three boxes are read from one render, so a
	// delegate that drew `[ ]` for everything, or `[x]` for both checked
	// and partial, fails here rather than in a reader's eye.
	{
		QWidget host;
		host.setAttribute(Qt::WA_DontShowOnScreen);
		host.resize(GridMetrics::cells(24, 6));
		auto *v = new QVBoxLayout(host.window());
		v->setContentsMargins(0, 0, 0, 0);
		auto *list = new QListWidget;
		list->setFrameShape(QFrame::NoFrame);
		list->setItemDelegate(new CellItemDelegate(list));
		const Qt::CheckState states[] = { Qt::Unchecked, Qt::Checked,
		                                  Qt::PartiallyChecked };
		const char *names[] = { "off", "on", "part" };
		for (int i = 0; i < 3; ++i) {
			auto *it = new QListWidgetItem(QString::fromLatin1(names[i]), list);
			it->setFlags(it->flags() | Qt::ItemIsUserCheckable);
			it->setCheckState(states[i]);
		}
		v->addWidget(list);
		host.show();
		QCoreApplication::processEvents();
		CellBuffer b(24, 6);
		render_once(host, b);
		const QString text = b.to_text();
		GridGuard::reset();
		const QStringList rows = text.split(QLatin1Char('\n'));
		QString off, on, part;
		for (const QString &r : rows) {
			if (r.contains(QStringLiteral("off")))  off = r.trimmed();
			if (r.contains(QStringLiteral("on")))   on = r.trimmed();
			if (r.contains(QStringLiteral("part"))) part = r.trimmed();
		}
		printf("info: a tristate item view draws [%s] [%s] [%s]\n",
		       qPrintable(off), qPrintable(on), qPrintable(part));
		CHECK(off.startsWith(QStringLiteral("[ ]"))
		      && on.startsWith(QStringLiteral("[x]")),
		      "an item view's check box tells unchecked from checked, which"
		      " is the control the next check needs");
		CHECK(part.startsWith(QStringLiteral("[-]")),
		      "and a half-checked item shows a third glyph rather than"
		      " borrowing one of the other two, which nothing had ever"
		      " rendered");
	}

	// WHERE A TALL ROW'S TEXT SITS, which the delegate decides and nothing
	// asked. The vertical-alignment arms are guarded by `c.height() > 1`,
	// and a list item is one cell tall unless something gives it a size
	// hint -- so branch coverage named AlignBottom and AlignVCenter as never
	// taken, and 8.535's list carried them. An item view with tall rows is
	// ordinary: a file list with two lines per entry, a message list with a
	// preview.
	//
	// Three items, three cells each, so the bands are rows 0-2, 3-5 and 6-8
	// and each alignment has a different answer within its own band. The
	// top-aligned one is the control: all three arms are read from one
	// render, so a delegate that ignored the alignment entirely would put
	// every string on its band's first row and fail here.
	{
		QWidget host;
		host.setAttribute(Qt::WA_DontShowOnScreen);
		host.resize(GridMetrics::cells(14, 9));
		auto *v = new QVBoxLayout(&host);
		v->setContentsMargins(0, 0, 0, 0);
		auto *list = new QListWidget;
		list->setFrameShape(QFrame::NoFrame);
		list->setItemDelegate(new CellItemDelegate(list));
		const int ch = GridMetrics::ch(), cw = GridMetrics::cw();
		struct Row { const char *text; Qt::Alignment align; int want; };
		const Row rows[] = {
			{ "aaa", Qt::AlignTop | Qt::AlignLeft,     0 },
			{ "bbb", Qt::AlignVCenter | Qt::AlignLeft, 4 },
			{ "ccc", Qt::AlignBottom | Qt::AlignLeft,  8 },
		};
		for (const Row &r : rows) {
			auto *it = new QListWidgetItem(QString::fromLatin1(r.text), list);
			it->setSizeHint(QSize(12 * cw, 3 * ch));
			it->setTextAlignment(r.align);
		}
		v->addWidget(list);
		host.show();
		QCoreApplication::processEvents();
		CellBuffer b(14, 9);
		render_once(host, b);
		GridGuard::reset();
		const QStringList lines = b.to_text().split(QLatin1Char('\n'));
		QStringList wrong;
		for (const Row &r : rows) {
			int at = -1;
			for (int y = 0; y < lines.size(); ++y)
				if (lines[y].contains(QString::fromLatin1(r.text))) { at = y; break; }
			if (at != r.want)
				wrong << QStringLiteral("%1 on row %2 wanted %3")
				    .arg(QLatin1String(r.text)).arg(at).arg(r.want);
		}
		printf("info: a three-cell row puts its text where the alignment"
		       " says: %s\n", wrong.isEmpty()
		           ? "all three"
		           : qPrintable(wrong.join(QStringLiteral("; "))));
		CHECK(wrong.isEmpty(),
		      "a tall item view row honours its vertical alignment -- top,"
		      " centre and bottom each land on a different row of the same"
		      " band, which nothing had rendered");
	}

	// A TABLE'S COLUMNS LAND ON THE GRID, AND KEEP THEIR SEPARATORS.
	//
	// 8.652 measured the defect and 8.703 confirmed the cause: Qt's
	// QTableView::sizeHintForColumn() adds ONE PIXEL for its grid line, and
	// on a cell grid that pixel becomes a whole cell -- so every
	// ResizeToContents column came out a cell multiple PLUS ONE and the
	// error accumulated, nine of twelve columns off the grid by the twelfth.
	// GridStyle takes the grid over now: polish() turns Qt's off,
	// sizeFromContents() widens the column by a cell to pay for the
	// separator, and CE_ItemViewItem draws it.
	//
	// BOTH HALVES ARE ASSERTED, because either alone is a regression -- the
	// width without the glyph loses the separators a table reads by, and
	// the glyph without the width clips a character off every column.
	{
		const int cw = Qtty::GridMetrics::cw();
		QTableWidget t(2, 3);
		t.horizontalHeader()->setSectionResizeMode(
		    QHeaderView::ResizeToContents);
		t.verticalHeader()->hide();
		for (int c = 0; c < 3; ++c)
			for (int r = 0; r < 2; ++r)
				t.setItem(r, c, new QTableWidgetItem(QStringLiteral("ab")));
		t.resize(Qtty::GridMetrics::cells(22, 6));
		Qtty::CellBuffer b(22, 6);
		Qtty::render_once(t, b);
		QStringList off;
		for (int c = 0; c < 3; ++c) {
			const int sz = t.horizontalHeader()->sectionSize(c);
			const int at = t.horizontalHeader()->sectionPosition(c);
			if (sz % cw || at % cw)
				off << QStringLiteral("col %1 is %2 wide at %3")
				    .arg(c).arg(sz).arg(at);
		}
		// The separator glyph, counted in the data rows rather than looked
		// for at a column this check would have to compute: three columns
		// each ending in one, over two rows, is six.
		int bars = 0;
		for (int y = 0; y < b.rows(); ++y)
			for (int x = 0; x < b.cols(); ++x)
				if (b.at(x, y).ch == QStringLiteral("\u2502")) ++bars;
		printf("info: a three-column table: %s; %d separator glyph(s)\n",
		       off.isEmpty() ? "every section on the grid"
		                     : qPrintable(off.join(QStringLiteral("; "))),
		       bars);
		CHECK(off.isEmpty(),
		      "every ResizeToContents section lands on the cell grid, Qt's"
		      " grid-line pixel no longer rounding each column off it");
		// Six for the columns and two for the frame's own sides, which the
		// box around the view draws on every row it covers. Counted rather
		// than located, so a separator that moved is still counted and a
		// separator that vanished is not.
		CHECK(bars >= 6,
		      "and the separators survive the grid being taken over, one at"
		      " each column's right edge as Qt's own grid drew them");
	}

	// AND A HEADER WIDER THAN ITS CELLS KEEPS ITS LABEL, which netcfgd
	// reported from a real window. project.md 8.744.
	//
	// resizeColumnsToContents() takes each section's width from the wider
	// of the header's size hint and the cells', so a column whose heading
	// is longer than anything under it is sized BY THE HEADING. The
	// heading is then drawn with a budget of width less the indent less
	// the separator cell -- and CT_HeaderSection counted the indent and
	// not the separator, so every such column came back one cell short
	// and the label was elided while its cells had room to spare.
	//
	// Reported as `network securi... credential metr... autoconne...
	// in ran...` over cells `HomeFiber psk **** yes`, with ninety columns
	// unused to the right. (The capture's ellipses and bullets are written
	// out here: a comment is prose and this tree's prose is ASCII.)
	{
		QTableWidget t(1, 2);
		t.horizontalHeader()->setSectionResizeMode(
		    QHeaderView::ResizeToContents);
		t.verticalHeader()->hide();
		t.setHorizontalHeaderLabels({QStringLiteral("autoconnect"),
		                             QStringLiteral("in range")});
		t.setItem(0, 0, new QTableWidgetItem(QStringLiteral("yes")));
		t.setItem(0, 1, new QTableWidgetItem(QStringLiteral("no")));
		t.resize(Qtty::GridMetrics::cells(60, 5));
		Qtty::CellBuffer b(60, 5);
		Qtty::render_once(t, b);
		const QString frame = b.to_text();
		QString head = QStringLiteral("(no header row)");
		for (const QString &l : frame.split(QLatin1Char('\n')))
			if (l.contains(QStringLiteral("in ")) || l.contains(QStringLiteral("auto"))) {
				head = l.trimmed();
				break;
			}
		printf("info: a header wider than its cells renders as \"%s\"\n",
		       qPrintable(head));
		// BOTH LABELS, because one of them eliding is the fault and the
		// other is the control: they differ in length, so a budget that
		// is short by a fixed amount takes the longer one first and a
		// check reading only that one cannot say the deficit is a cell
		// rather than a proportion.
		CHECK(frame.contains(QStringLiteral("autoconnect"))
		      && frame.contains(QStringLiteral("in range"))
		      && !frame.contains(QStringLiteral("\u2026")),
		      "a column sized by a header longer than its cells draws that"
		      " header in full, the separator cell being counted in the"
		      " size hint as well as in the elide budget");
	}

	// AND THE TABLE THE TAKEOVER MUST NOT TOUCH, which is the half the
	// suite could not see. polish() takes a table's grid over to stop
	// sizeHintForColumn()'s pixel rounding a column off the cell grid --
	// and that pixel reaches only a column whose width COMES from that
	// hint. A table the application sized itself has no drift, so taking
	// its grid over would cost it Qt's separators and give it none of ours,
	// which is project.md 8.709's decision read the other way round.
	//
	// IT IS ASSERTED AS A RELATIONSHIP rather than as either value, because
	// each alone passes for the wrong reason: "the fixed table keeps its
	// grid" is also true of a style that never takes one over, and "the
	// content-sized table lost its grid" is also true of one that takes
	// every grid. The pair is what says the gate discriminates.
	//
	// It is the control 8.713 asks for by name: the measurement that
	// separates, chosen before the check rather than after it. Without it
	// the ungated takeover and the gated one are indistinguishable here --
	// the check that was supposed to catch the difference compares a
	// table's rendering with its grid on and off, and with the grid forced
	// off both renderings are blank of it and agree.
	{
		const int cw = Qtty::GridMetrics::cw();
		QTableWidget fixed(2, 2);
		fixed.horizontalHeader()->setDefaultSectionSize(12 * cw);
		fixed.setShowGrid(true);
		fixed.resize(Qtty::GridMetrics::cells(26, 5));
		Qtty::CellBuffer fb(26, 5);
		Qtty::render_once(fixed, fb);

		QTableWidget sized(2, 2);
		sized.horizontalHeader()->setSectionResizeMode(
		    QHeaderView::ResizeToContents);
		sized.setShowGrid(true);
		sized.resize(Qtty::GridMetrics::cells(26, 5));
		Qtty::CellBuffer sb(26, 5);
		Qtty::render_once(sized, sb);

		printf("info: after polish a fixed-width table's showGrid is %s and a"
		       " content-sized one's is %s\n",
		       fixed.showGrid() ? "on" : "off",
		       sized.showGrid() ? "on" : "off");
		CHECK(fixed.showGrid() && !sized.showGrid(),
		      "the grid is taken over only where a column's width comes"
		      " from this style, a table the application sized itself"
		      " keeping Qt's own");
	}

	// A TABLE'S EMPTY ROWS ARE EMPTY. The grid line under a row one cell
	// tall has no cell of its own, and was drawn through the rows that held
	// nothing: Qt's frozencolumn example looked as if its blank grades had
	// been crossed out. The rules between the columns stay.
	{
		QTableWidget t(3, 2);
		t.setFrameShape(QFrame::NoFrame);
		t.horizontalHeader()->hide();
		t.verticalHeader()->hide();
		t.horizontalHeader()->setDefaultSectionSize(6 * GridMetrics::cw());
		t.setItem(1, 0, new QTableWidgetItem(QStringLiteral("ab")));
		show(t, 14, 4);
		CellBuffer b(14, 4);
		render_once(t, b);
		int across = 0, down = 0;
		for (int y = 0; y < 3; ++y) {
			for (int x = 0; x < 5; ++x)
				if (b.at(x, y).ch == QStringLiteral("\u2500")) ++across;
			if (b.at(5, y).ch == QStringLiteral("\u2502")) ++down;
		}
		CHECK(across == 0 && down == 3,
		      "an empty row of a table is not struck through by its grid,"
		      " and the columns keep their rule");
	}

	// ---- controls Qt's own examples size in pixels -----------------------
	//
	// Off the grid on purpose, as easing's spin boxes and draggabletext's
	// labels are: a child placed by hand, of a height that is not rows.
	{
		const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
		const auto row_text = [](const CellBuffer &b, int y) {
			return b.to_text().split(QLatin1Char('\n')).value(y);
		};
		// A spin box, a line edit and a combo a row and a half tall, at
		// every offset inside a row. Without the snapping, which a minimum
		// height or a layout inside a layout gets past.
		Qtty::GridSnap::remove();
		int broken = 0;
		QString first;
		for (int at = 0; at < ch; ++at) {
			QWidget win;
			auto *spin = new QSpinBox(&win);
			spin->setValue(42);
			auto *edit = new QLineEdit(QStringLiteral("word"), &win);
			auto *combo = new QComboBox(&win);
			combo->addItem(QStringLiteral("item"));
			spin->setGeometry(0, at, 9 * cw, ch * 3 / 2);
			edit->setGeometry(10 * cw, at, 9 * cw, ch * 3 / 2);
			combo->setGeometry(20 * cw, at, 9 * cw, ch * 3 / 2);
			show(win, 30, 4);
			CellBuffer b(30, 4);
			render_once(win, b);
			const QString all = b.to_text();
			bool ok = !all.contains(QStringLiteral("\u2500"))
			       && !all.contains(QStringLiteral("\u250c"));
			for (const char *want : { "[42", "[word", "[item" })
				ok = ok && all.contains(QLatin1String(want));
			for (int x : { 8, 18, 28 }) {
				int closed = 0;
				for (int y = 0; y < 4; ++y)
					if (b.at(x, y).ch == QStringLiteral("]")
					    && b.at(x - 8, y).ch == QStringLiteral("["))
						++closed;
				ok = ok && closed == 1;
			}
			if (ok) continue;
			++broken;
			if (first.isEmpty()) first = all;
		}
		if (broken)
			printf("info: %d of %d offsets broken, the first:\n%s\n", broken, ch,
			       qPrintable(first));
		Qtty::GridSnap::install(*qApp);
		Qtty::GridGuard::reset();              // off the grid on purpose
		CHECK(broken == 0, "a control a row and a half tall has its brackets"
		      " beside its value, wherever in a row it starts");

		QWidget win;
		auto *label = new QLabel(QStringLiteral("begin"), &win);
		label->setFrameShape(QFrame::Panel);
		label->setGeometry(0, 0, 9 * cw, 2 * ch);
		auto *tall = new QLabel(QStringLiteral("tall"), &win);
		tall->setFrameShape(QFrame::Panel);
		tall->setGeometry(10 * cw, 0, 9 * cw, 3 * ch);
		auto *link = new QCommandLinkButton(QStringLiteral("Title"),
		                                    QStringLiteral("What"), &win);
		link->setGeometry(0, 4 * ch, 18 * cw, 3 * ch);
		show(win, 20, 8);
		CellBuffer b(20, 8);
		render_once(win, b);
		const QString said = b.to_text();
		CHECK(!row_text(b, 0).left(9).contains(QStringLiteral("\u2500"))
		      && !row_text(b, 1).left(9).contains(QStringLiteral("\u2500"))
		      && said.contains(QStringLiteral("begin"))
		      && row_text(b, 0).mid(10).contains(QStringLiteral("\u2500")),
		      "a label's frame two rows tall is not drawn through its words,"
		      " and one with room is");
		CHECK(said.contains(QStringLiteral("Title"))
		      && !said.contains(QLatin1Char('<')),
		      "a command link is its title, without an empty button above it");
		set_focus_widget(link);
		render_once(win, b);
		const QPoint title = findText(b, QStringLiteral("Title"));
		CHECK(title.x() >= 0
		      && (b.at(title.x(), title.y()).attrs & Attr::Reverse),
		      "and it still shows where the focus is");
		set_focus_widget(nullptr);
	}
	// A FRAME AND WHAT IS IN IT ROUND TO THE SAME ROW. Qt's gallery example
	// has a tree 246 pixels tall at y 357 on a 16-pixel cell, and its
	// viewport's ground went over the bottom of its box.
	{
		const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
		int open = 0;
		Qtty::GridSnap::remove();
		for (int at = 0; at < ch; ++at) {
			QWidget win;
			auto *list = new QListWidget(&win);
			list->setGeometry(0, at, 12 * cw, 4 * ch + 7);
			show(win, 14, 7);
			CellBuffer b(14, 7);
			render_once(win, b);
			int bottoms = 0;
			for (int y = 0; y < 7; ++y)
				if (b.at(0, y).ch == QStringLiteral("\u2514")
				    && b.at(5, y).ch == QStringLiteral("\u2500")) ++bottoms;
			if (bottoms != 1) ++open;
		}
		Qtty::GridSnap::install(*qApp);
		Qtty::GridGuard::reset();              // off the grid on purpose
		CHECK(open == 0, "a framed view has a bottom at any height and offset");
	}
	// The mark that empties a field stays inside its bracket on a cell as
	// wide as Qt's button is narrow, and a tall item is underlined once.
	{
		const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
		QWidget win;
		auto *edit = new QLineEdit(QStringLiteral("abc"), &win);
		edit->setClearButtonEnabled(true);
		edit->setGeometry(0, 0, 12 * cw, ch);
		auto *list = new QListWidget(&win);
		list->setFrameShape(QFrame::NoFrame);
		list->setViewMode(QListView::IconMode);
		list->setIconSize(QSize(4 * cw, 2 * ch));
		QPixmap pm(4 * cw, 2 * ch);
		pm.fill(Qt::red);
		list->addItem(new QListWidgetItem(QIcon(pm), QStringLiteral("pic")));
		list->setCurrentRow(0);
		list->setGeometry(0, ch, 12 * cw, 4 * ch);
		show(win, 14, 6);
		for (QToolButton *button : edit->findChildren<QToolButton *>())
			button->setGeometry(10 * cw, 0, 2 * cw, ch);
		set_focus_widget(list);
		CellBuffer b(14, 6);
		render_once(win, b);
		CHECK(b.at(10, 0).ch == QStringLiteral("\u2715")
		      && b.at(11, 0).ch == QStringLiteral("]"),
		      "a field's clear mark stays inside the closing bracket");
		int lines = 0;
		for (int y = 1; y < 6; ++y) {
			bool under = false;
			for (int x = 0; x < 12; ++x)
				under = under || (b.at(x, y).attrs & Attr::Underline);
			if (under) ++lines;
		}
		const QPoint name = findText(b, QStringLiteral("pic"));
		CHECK(lines == 1 && name.x() >= 0
		      && (b.at(name.x(), name.y()).attrs & Attr::Underline),
		      "a current item with a picture is underlined once, at its name");
		set_focus_widget(nullptr);
	}
	// A calendar three cells to a day says which day, and its bar is not a
	// block at each end of the month.
	{
		QCalendarWidget cal;
		cal.setLocale(QLocale(QLocale::English, QLocale::UnitedStates));
		cal.setVerticalHeaderFormat(QCalendarWidget::ISOWeekNumbers);
		show(cal, 26, 8);
		CellBuffer b(26, 8);
		render_once(cal, b);
		const QString said = b.to_text();
		int blocks = 0;
		for (int x = 0; x < b.cols(); ++x)
			if (b.at(x, 0).ch == QStringLiteral(" ")
			    && (b.at(x, 0).attrs & Attr::Reverse)) ++blocks;
		if (blocks || said.contains(QStringLiteral("\u2026")))
			printf("info: %s\n", qPrintable(said));
		CHECK(!said.contains(QStringLiteral("\u2026"))
		      && said.contains(QStringLiteral("Su"))
		      && said.contains(QStringLiteral("Sa")) && blocks == 0,
		      "a narrow calendar names its days apart, and its bar is no"
		      " block");
	}

	// A maximised MDI window's buttons move into the menu bar.
	{
		QMainWindow win;
		win.setAttribute(Qt::WA_DontShowOnScreen);
		auto *const area = new QMdiArea;
		win.setCentralWidget(area);
		win.menuBar()->addMenu(QStringLiteral("File"))->addAction(QStringLiteral("x"));
		auto *const sub = area->addSubWindow(new QTextEdit(QStringLiteral("body")));
		win.resize(GridMetrics::cells(40, 10));
		win.show();
		sub->showMaximized();
		QCoreApplication::processEvents();
		CellBuffer buf(40, 10);
		Qtty::render_once(win, buf);
		const QString bar = buf.to_text().section(QLatin1Char('\n'), 0, 0);
		printf("info: a maximised window's bar \"%s\"\n", qPrintable(bar));
		const int restore = bar.indexOf(QStringLiteral("\u25ab"));
		CHECK(bar.contains(QStringLiteral("File")) && restore > 0
		      && bar.contains(QStringLiteral("_"))
		      && bar.contains(QStringLiteral("\u2715"))
		      && buf.at(restore, 0).bg.kind() == Color::Default,
		      "a maximised MDI window's buttons are marks in the menu bar");
		InputRouter mr(&win);
		mr.on_mouse({QPoint(restore, 0), 1, true, false, false, 0});
		mr.on_mouse({QPoint(restore, 0), 1, false, true, false, 0});
		QCoreApplication::processEvents();
		CHECK(!sub->isMaximized(), "and a press on the one that restores it does");
	}

	// ---- installed programs, run as they are (8.845) --------------------
	{
		QGuiApplication::clipboard()->clear();
		Qtty::fill_empty_clipboard();
		CHECK(QGuiApplication::clipboard()->mimeData() != nullptr,
		      "an empty clipboard is an empty object, as it is on a desktop");

		// The program's own style object, which smplayer goes on using.
		const QPointer<QProxyStyle> mine = new QProxyStyle;
		QApplication::setStyle(mine);
		{ QLabel any; any.ensurePolished(); }
		CHECK(mine && QApplication::style() != mine
		      && dynamic_cast<GridStyle *>(QApplication::style()),
		      "a style a program sets is wrapped, and the object it made is"
		      " still there");

		// And what a class of its own says of a widget's height, as Qt
		// Creator's says of its bars.
		{
			struct Bars : QProxyStyle {
				using QProxyStyle::polish;
				void polish(QWidget *w) override {
					QProxyStyle::polish(w);
					if (w->property("bar").toBool()) w->setFixedHeight(24);
				}
			};
			QApplication::setStyle(new Bars);
			QWidget win;
			win.setAttribute(Qt::WA_DontShowOnScreen);
			auto *const all = new QVBoxLayout(&win);
			auto *const bar = new QWidget;
			bar->setProperty("bar", true);
			auto *const other = new QWidget;
			all->addWidget(bar);
			all->addWidget(other);
			win.resize(GridMetrics::cells(20, 10));
			win.show();
			QCoreApplication::processEvents();
			printf("info: a bar its style holds to 24 px is %d high, the"
			       " widget under it %d\n", bar->height(), other->height());
			CHECK(bar->height() == qMax(1, 24 / GridMetrics::ch()) * GridMetrics::ch()
			      && other->height() > 7 * GridMetrics::ch()
			      && other->maximumHeight() == QWIDGETSIZE_MAX,
			      "a bar the program's own style holds to a height keeps it,"
			      " in whole rows, and no other widget is held");
			QApplication::setStyle(new QProxyStyle);
			{ QLabel any; any.ensurePolished(); }
		}

		// A caption under an icon, measured with no width given: LXQt's lists
		// of settings pages.
		{
			QStyleOptionViewItem vi;
			vi.features = QStyleOptionViewItem::HasDisplay
			              | QStyleOptionViewItem::WrapText;
			vi.decorationSize = QSize(32, 32);
			vi.text = QStringLiteral("User Directories");
			const auto asked = [&](QStyleOptionViewItem::Position at) {
				vi.decorationPosition = at;
				return QApplication::style()->sizeFromContents(
				    QStyle::CT_ItemViewItem, &vi, QSize(), nullptr);
			};
			const QSize under = asked(QStyleOptionViewItem::Top);
			const QSize beside = asked(QStyleOptionViewItem::Left);
			printf("info: a caption is %dx%d under an icon and %dx%d beside"
			       " one\n", under.width(), under.height(), beside.width(),
			       beside.height());
			CHECK(under.height() == 2 * GridMetrics::ch()
			      && under.width() >= 11 * GridMetrics::cw()
			      && under.width() < 16 * GridMetrics::cw()
			      && beside.height() == GridMetrics::ch()
			      && beside.width() >= 16 * GridMetrics::cw(),
			      "a caption under an icon is broken between its words where no"
			      " width is given, and one beside an icon is not");
		}

		// A terminal's view, as beerssh's: a block for a cursor in the ink of
		// its paper, and no word of where it is.
		{
			struct View : QWidget {
				View() {
					setFocusPolicy(Qt::StrongFocus);
					setAttribute(Qt::WA_InputMethodEnabled);
				}
				void paintEvent(QPaintEvent *) override {
					QPainter p(this);
					const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
					p.fillRect(rect(), palette().color(QPalette::Base));
					p.fillRect(3 * cw, 0, cw, ch, Qt::black);
					p.fillRect(3 * cw, 2 * ch, 4 * cw, ch, Qt::black);
				}
			};
			struct Dark : NullBackend {
				using NullBackend::NullBackend;
				Capabilities capabilities() const override {
					Capabilities c;
					c.background = QColor(Qt::black);
					c.background_known = true;
					return c;
				}
			} dark(QSize(20, 4));
			Qtty::take_terminal(&dark);
			View view;
			view.setAttribute(Qt::WA_DontShowOnScreen);
			view.resize(GridMetrics::cells(20, 4));
			view.show();
			view.activateWindow();
			view.setFocus();
			QCoreApplication::processEvents();
			InputRouter vr(&view);
			Compositor vc(&view, &vr);
			CellBuffer buf(20, 4);
			vc.compose(buf);
			const bool block = buf.at(3, 0).attrs & Attr::Reverse;
			const bool swatch = buf.at(4, 2).attrs & Attr::Reverse;
			printf("info: a view that says nothing of its cursor: focus %d,"
			       " block reversed %d, a longer one %d, terminal's cursor"
			       " %d\n", view.hasFocus(), block, swatch,
			       vc.cursor_cell().has_value());
			CHECK(view.hasFocus() && !vc.cursor_cell().has_value(),
			      "a widget that takes an input method and does not say where"
			      " its cursor is has none in its middle");
			CHECK(block && !(buf.at(4, 0).attrs & Attr::Reverse) && !swatch,
			      "and the block it draws for one, black on its paper, is in"
			      " the terminal's ink, and no wider block is");
			Qtty::release_terminal(&dark);
		}

		// A separator whose row its neighbour rounds to, wherever in the row
		// it stands and whichever of the two is drawn first.
		{
			int through = 0, alone = 0, asked = 0;
			const int ch = GridMetrics::ch();
			for (int n = 0; n < 4 * (ch + 1); ++n) {
				QWidget w;
				w.resize(GridMetrics::cells(30, 4));
				QFrame line(&w);
				line.setFrameShape(QFrame::HLine);
				line.setFrameShadow(n % 2 ? QFrame::Sunken : QFrame::Plain);
				line.setGeometry(0, ch - 2 + n / 4, w.width(), 3);
				QCheckBox box(QStringLiteral("Use smooth scrolling"), &w);
				box.setGeometry(QRect(QPoint(0, ch), GridMetrics::cells(28, 1)));
				if (n % 4 > 1) line.raise();
				const QStringList with = Qtty::test::snapshot_of(w, 30, 4)
				    .section(QStringLiteral("--- attrs"), 0, 0)
				    .split(QLatin1Char('\n'));
				for (const QString &row : with)
					if (row.contains(QStringLiteral("smooth")) || row.contains(QChar(0x2500)))
						if (row.contains(QChar(0x2500))
						    && row.trimmed() != QString(30, QChar(0x2500))) ++through;
				box.hide();
				++asked;
				if (Qtty::test::snapshot_of(w, 30, 4)
				        .contains(QString(30, QChar(0x2500)))) ++alone;
			}
			printf("info: of %d separators %d went through words, %d were a"
			       " whole line alone\n", asked, through, alone);
			GridGuard::reset();                    // off the grid on purpose
			CHECK(through == 0 && alone == asked,
			      "a separator does not go through the words of a row, and is a"
			      " line where it has one to itself");
		}
		// A dotted grid, designer's, and one point of it.
		{
			struct Dotted : QWidget {
				void paintEvent(QPaintEvent *) override {
					QPainter p(this);
					p.setPen(QColor(200, 0, 0));
					p.drawPoint(QPointF(4 * GridMetrics::cw() + 1, 2));
				}
			} w;
			w.resize(GridMetrics::cells(10, 2));
			w.setAttribute(Qt::WA_DontShowOnScreen);
			w.show();
			CellBuffer b(10, 2);
			Qtty::render_once(w, b);
			int inked = 0, grounds = 0;
			for (int y = 0; y < 2; ++y)
				for (int x = 0; x < 10; ++x) {
					inked += b.at(x, y).ch != QStringLiteral(" ");
					grounds += b.at(x, y).bg.kind() != Color::Default;
				}
			CHECK(inked == 1 && grounds == 0
			      && b.at(4, 0).ch == QString(QChar(0x2801))
			      && b.at(4, 0).fg == Color::rgb(qRgb(200, 0, 0)),
			      "a point is a dot in its cell and not the cell's ground");
		}
		// An OpenGL widget, with something to draw with and without.
		{
			QWidget host;
			host.setAttribute(Qt::WA_DontShowOnScreen);
			host.resize(GridMetrics::cells(30, 8));
			auto *const gl = new QOpenGLWidget(&host);
			gl->setGeometry(QRect(QPoint(0, 0), GridMetrics::cells(30, 6)));
			auto *const over = new QLabel(QStringLiteral("HUD"), gl);
			over->setGeometry(QRect(QPoint(0, 0), GridMetrics::cells(5, 1)));
			host.show();
			const auto drawn = [&host](int *pictures) {
				CellBuffer b(30, 8);
				QVector<CellImage> images;
				Qtty::render_once(host, b, &images);
				*pictures = images.size();
				return b.to_text();
			};
			int without = 0, with = 0;
			const QString box = drawn(&without);
			const auto usual = Qtty::gl_picture;
			Qtty::gl_picture = [](QWidget *w) {
				QImage seen(w->size(), QImage::Format_RGB32);
				seen.fill(Qt::darkGreen);
				return seen;
			};
			const QString shown = drawn(&with);
			Qtty::gl_picture = usual;
			CHECK(without == 0 && box.contains(QStringLiteral("QOpenGLWidget")),
			      "an OpenGL widget with no context is a labelled box");
			drawn(&without);                       // a box again, and not a picture
			QMenu menu(gl);
			menu.addAction(QStringLiteral("Reload"));
			menu.setAttribute(Qt::WA_DontShowOnScreen);
			menu.resize(GridMetrics::cells(14, 3));
			menu.show();
			CellBuffer over_it(14, 3);
			Qtty::render_once(menu, over_it);
			CHECK(over_it.to_text().contains(QStringLiteral("Reload")),
			      "and a menu whose parent it is shows its items and not the box");
#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
			with = 1;                              // Qt 5 places it, from a real one
#endif
			CHECK(with > 0 && !shown.contains(QStringLiteral("QOpenGLWidget"))
			      && shown.contains(QStringLiteral("HUD")),
			      "and with one it is a picture, under what is laid over it");
		}
		// And a film, which a video widget's sink hands over.
		{
			QWidget host;
			host.setAttribute(Qt::WA_DontShowOnScreen);
			host.resize(GridMetrics::cells(30, 8));
			auto *const film = new QVideoWidget(&host);
			film->setGeometry(QRect(QPoint(0, 0), GridMetrics::cells(30, 6)));
			host.show();
			const auto usual = Qtty::gl_picture;
			Qtty::gl_picture = [](QWidget *w) {
				QImage seen(w->size(), QImage::Format_RGB32);
				seen.fill(Qt::darkGreen);
				return seen;
			};
			CellBuffer b(30, 8);
			QVector<CellImage> images;
			Qtty::render_once(host, b, &images);
			Qtty::gl_picture = usual;
			CHECK(images.size() == 1 && !b.to_text().contains(QStringLiteral("FILMTEXT"))
			          && !b.to_text().contains(QStringLiteral("QVideoWidget")),
			      "a video widget with a frame to give is that frame");
		}
		// And a Qt Quick widget, whose picture its software renderer draws.
		{
			QWidget host;
			host.setAttribute(Qt::WA_DontShowOnScreen);
			host.resize(GridMetrics::cells(30, 8));
			auto *const quick = new QQuickWidget(&host);
			quick->setGeometry(QRect(QPoint(0, 0), GridMetrics::cells(30, 6)));
			host.show();
			const auto usual = Qtty::gl_picture;
			Qtty::gl_picture = [](QWidget *w) {
				QImage seen(w->size(), QImage::Format_RGB32);
				seen.fill(Qt::darkGreen);
				return seen;
			};
			CellBuffer b(30, 8);
			QVector<CellImage> images;
			Qtty::render_once(host, b, &images);
			Qtty::gl_picture = usual;
			CHECK(images.size() == 1 && !b.to_text().contains(QStringLiteral("QQuickWidget")),
			      "a Qt Quick widget with a picture to give is that picture");
		}
		// What a program lays on a web page is drawn over the page's picture.
		{
			QWebEngineView view;
			view.setAttribute(Qt::WA_DontShowOnScreen);
			view.resize(GridMetrics::cells(30, 6));
			auto *const page = new QQuickWidget(&view);
			page->setGeometry(QRect(QPoint(0, 0), view.size()));
			auto *const over = new QLabel(QStringLiteral("find: "), &view);
			over->setGeometry(QRect(QPoint(0, 0), GridMetrics::cells(8, 1)));
			view.show();
			const auto usual = Qtty::gl_picture;
			Qtty::gl_picture = [](QWidget *w) {
				QImage seen(w->size(), QImage::Format_RGB32);
				seen.fill(Qt::darkGreen);
				return seen;
			};
			CellBuffer b(30, 6);
			QVector<CellImage> images;
			Qtty::render_once(view, b, &images);
			Qtty::gl_picture = usual;
			CHECK(!images.isEmpty() && b.to_text().contains(QStringLiteral("find:"))
			          && !b.to_text().contains(QStringLiteral("QWebEngineView")),
			      "a web view is its page, with what the program lays over it");
		}
		// A graphics view given an OpenGL widget to draw its scene in (8.853).
		// Qt 6's; Qt 5's is a real one, which gets no paint event to answer.
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
		{
			QGraphicsScene scene;
			scene.setSceneRect(0, 0, GridMetrics::cw() * 24, GridMetrics::ch() * 5);
			scene.addRect(0, GridMetrics::ch() * 3, GridMetrics::cw() * 24,
			              GridMetrics::ch() * 2, Qt::NoPen, QColor(0, 128, 0));
			auto *words = scene.addSimpleText(QStringLiteral("scene words"));
			words->setBrush(QColor(200, 200, 0));
			QWidget host;
			host.setAttribute(Qt::WA_DontShowOnScreen);
			host.resize(GridMetrics::cells(34, 9));
			auto *const view = new QGraphicsView(&scene, &host);
			view->setViewport(new QOpenGLWidget);
			view->setAlignment(Qt::AlignLeft | Qt::AlignTop);
			view->setGeometry(QRect(QPoint(GridMetrics::cw() * 2, GridMetrics::ch()),
			                        GridMetrics::cells(30, 8)));
			auto *const over = new QLabel(QStringLiteral("HUD"), view->viewport());
			over->setGeometry(QRect(QPoint(0, GridMetrics::ch() * 2),
			                        GridMetrics::cells(5, 1)));
			host.show();
			QCoreApplication::processEvents();
			CellBuffer b(34, 9);
			QVector<CellImage> images;
			Qtty::render_once(host, b, &images);
			int green = 0;
			if (!images.isEmpty()) {
				const QImage seen = images[0].pixmap.toImage();
				const QRgb low = seen.pixel(seen.width() / 2, seen.height() * 2 / 3);
				green = qGreen(low) - qRed(low);
			}
			CHECK(!images.isEmpty() && green > 100
			      && !b.to_text().contains(QStringLiteral("QOpenGLWidget"))
			      && b.to_text().contains(QStringLiteral("HUD")),
			      "a graphics view drawing with OpenGL shows its scene as a"
			      " picture, under what is laid over it");
			Qtty::set_pixel_surfaces(false);
			CellBuffer c(34, 9);
			images.clear();
			Qtty::render_once(host, c, &images);
			Qtty::set_pixel_surfaces(true);
			CHECK(images.isEmpty()
			      && c.to_text().contains(QStringLiteral("scene words"))
			      && c.at(10, 6).bg == Color::rgb(qRgb(0, 128, 0))
			      && c.at(32, 6).bg.kind() == Color::Default,
			      "and in cells where there are no pictures");
			if (images.isEmpty())
				printf("info: a scene in cells\n%s", qPrintable(c.to_text()));
		}
#else
		printf("SKIP: Qt 5's QOpenGLWidget gets no paint event here: a graphics view"
		       " drawing with OpenGL shows its scene as a picture\n");
		printf("SKIP: Qt 5's QOpenGLWidget gets no paint event here: and in cells"
		       " where there are no pictures\n");
#endif
		// okular's sidebar: tabs that are an icon and a tool tip.
		{
			QTabBar bar;
			bar.addTab(QString());
			bar.addTab(QStringLiteral("two"));
			bar.setTabToolTip(0, QStringLiteral("Contents"));
			bar.resize(GridMetrics::cells(30, 1));
			CHECK(Qtty::test::snapshot_of(bar, 30, 1)
			          .startsWith(QStringLiteral("[Contents")),
			      "a tab with no words is called by its tool tip");
		}
		// And its thumbnail: a picture, a part of it shaded.
		{
			struct Shaded : QWidget {
				int strength = 0;
				void paintEvent(QPaintEvent *) override {
					QPainter p(this);
					QPixmap page(size());
					page.fill(Qt::red);
					p.drawPixmap(0, 0, page);
					p.fillRect(QRect(0, 0, width(), height() / 2),
					           QColor(0, 0, 0, strength));
				}
			};
			const auto shown = [](int strength) {
				Shaded w;
				w.strength = strength;
				w.setAttribute(Qt::WA_DontShowOnScreen);
				w.resize(GridMetrics::cells(10, 4));
				w.show();
				CellBuffer b(10, 4);
				QVector<CellImage> images;
				Qtty::render_once(w, b, &images);
				int cells = 0;
				for (const CellImage &i : std::as_const(images)) {
					const QRect at = i.has_clip ? i.clip & i.cell_rect : i.cell_rect;
					cells += at.width() * at.height();
				}
				return cells;
			};
			CHECK(shown(100) == 40 && shown(255) == 20,
			      "a faint shade over a picture leaves the picture, and a panel"
			      " covers it");
		}

		// A widget with a style of its own: qterminal's tabs.
		struct Bold : QProxyStyle {
			mutable int asked = 0;
			void drawControl(ControlElement e, const QStyleOption *o, QPainter *p,
			                 const QWidget *w) const override {
				++asked;
				QProxyStyle::drawControl(e, o, p, w);
			}
		};
		const auto drawn = [](QStyle *own) {
			QTabBar bar;
			if (own) { own->setParent(&bar); bar.setStyle(own); }
			bar.addTab(QStringLiteral("one"));
			bar.addTab(QStringLiteral("two"));
			bar.resize(GridMetrics::cells(20, 1));
			const int high = bar.sizeHint().height();
			return QStringLiteral("%1:%2").arg(high)
			    .arg(Qtty::test::snapshot_of(bar, 20, 1));
		};
		auto *const bold = new Bold;
		const QPointer<QStyle> alive = bold;
		const QString plain = drawn(nullptr);
		QTabBar kept;
		kept.setStyle(bold);
		kept.addTab(QStringLiteral("one"));
		kept.resize(GridMetrics::cells(20, 1));
		const QString through = Qtty::test::snapshot_of(kept, 20, 1);
		printf("info: a tab through a proxy of its own \"%s\", asked %d\n",
		       qPrintable(through), bold->asked);
		CHECK(through.startsWith(QStringLiteral("[one")) && bold->asked > 0,
		      "a widget given a proxy style of its own is drawn in cells,"
		      " through the proxy");
		kept.setStyle(nullptr);
		delete bold;
		CHECK(drawn(new QProxyStyle) == plain
		      && drawn(QStyleFactory::create(QStringLiteral("Fusion"))) == plain,
		      "and one given a plain style measures and draws as the rest do");

		// What qtty/qwidget_setstyle.h gives Qt, which then has nothing to
		// repair at the polish: under a sheet that restyles all it covers.
		{
			struct Styled : QObject {
				int changes = 0;
				bool eventFilter(QObject *, QEvent *e) override {
					if (e->type() == QEvent::StyleChange) ++changes;
					return false;
				}
			} seen;
			QWidget win;
			win.setAttribute(Qt::WA_DontShowOnScreen);
			win.setStyleSheet(QStringLiteral("QLabel { color: red }"));
			QLabel beside(QStringLiteral("beside"), &win);
			QTabBar bar(&win);
			bar.addTab(QStringLiteral("one"));
			beside.ensurePolished();
			beside.installEventFilter(&seen);
			auto *const own = new Bold;
			own->setParent(&win);
			bar.setStyle(Qtty::widget_style(own));
			bar.setGeometry(QRect(QPoint(0, 0), GridMetrics::cells(20, 1)));
			beside.setGeometry(QRect(QPoint(0, GridMetrics::ch()),
			                         GridMetrics::cells(20, 1)));
			win.resize(GridMetrics::cells(20, 2));
			win.show();
			const QString frame = Qtty::test::snapshot_of(win, 20, 2);
			printf("info: \"%s\", its neighbour restyled %d time(s)\n",
			       qPrintable(frame), seen.changes);
			CHECK(frame.startsWith(QStringLiteral("[one")) && own->asked > 0
			      && seen.changes == 0,
			      "a style prepared by widget_style() is drawn through in cells,"
			      " and nothing else under the sheet is styled again");
			QStyle *const fusion = QStyleFactory::create(QStringLiteral("Fusion"));
			CHECK(!Qtty::widget_style(fusion) && !Qtty::widget_style(nullptr),
			      "and one that can have nothing under it gives way to the"
			      " program's");
			delete fusion;
		}

		// The same under a window's style sheet, in either order: the sheet
		// stands before the widget's style, and its headings take both.
		const auto sheeted = [](bool own, bool sheet_first) {
			const QString sheet = QStringLiteral("QLabel { color: red }");
			QWidget win;
			win.setAttribute(Qt::WA_DontShowOnScreen);
			if (sheet_first) win.setStyleSheet(sheet);
			QTreeWidget tree(&win);
			tree.setHeaderLabels({ QStringLiteral("Track"), QStringLiteral("Title") });
			QProxyStyle *const style = own ? new QProxyStyle : nullptr;
			if (own) { style->setParent(&win); tree.setStyle(style); }
			if (!sheet_first) win.setStyleSheet(sheet);
			tree.setGeometry(QRect(QPoint(0, 0), GridMetrics::cells(24, 4)));
			win.resize(GridMetrics::cells(24, 4));
			win.show();
			const QString frame = Qtty::test::snapshot_of(win, 24, 4);
			return win.styleSheet() == sheet ? frame : QStringLiteral("no sheet");
		};
		const QString theirs = sheeted(false, true);
		const bool before = sheeted(true, true) == theirs;
		const bool after = sheeted(true, false) == theirs;
		printf("info: a tree with a style of its own under a sheet is drawn as"
		       " any other: sheet first %d, style first %d\n", int(before),
		       int(after));
		CHECK(before && after && theirs.contains(QStringLiteral("Track")),
		      "nor does a style sheet over it bring the desktop's back, in its"
		      " headings or it");

		// A widget that moves the painter to each of its cells and asks the
		// style for a heading at 0,0: qps's table.
		struct Heads : QWidget {
			void paintEvent(QPaintEvent *) override {
				QPainter p(this);
				for (const char *name : { "PID", "USER" }) {
					QStyleOptionHeader o;
					o.initFrom(this);
					o.rect = QRect(QPoint(0, 0), GridMetrics::cells(8, 1));
					o.text = QString::fromLatin1(name);
					o.orientation = Qt::Horizontal;
					style()->drawControl(QStyle::CE_Header, &o, &p, this);
					p.translate(8 * GridMetrics::cw(), 0);
				}
			}
		} heads;
		heads.resize(GridMetrics::cells(20, 1));
		const QString row = Qtty::test::snapshot_of(heads, 20, 1);
		CHECK(row.indexOf(QStringLiteral("PID")) >= 0
		      && row.indexOf(QStringLiteral("USER"))
		             == row.indexOf(QStringLiteral("PID")) + 8,
		      "what a style draws goes where the painter has been moved to");

		// The line under qps's rows, at a tenth of the text's strength.
		struct Faint : QWidget {
			void paintEvent(QPaintEvent *) override {
				QPainter p(this);
				p.setPen(palette().color(QPalette::Text));
				p.setOpacity(0.1);
				p.drawLine(0, height() - 1, width() - 1, height() - 1);
			}
		};
		struct Told : NullBackend {
			using NullBackend::NullBackend;
			bool tells = true;
			Capabilities capabilities() const override {
				Capabilities c = NullBackend::capabilities();
				c.background_known = c.foreground_known = tells;
				c.background = QColor(0, 0, 0);
				c.foreground = QColor(200, 200, 200);
				return c;
			}
		};
		const auto rule = [](bool tells) {
			Told terminal(QSize(10, 1));
			terminal.tells = tells;
			Qtty::take_terminal(&terminal);
			Faint w;
			w.setAttribute(Qt::WA_DontShowOnScreen);
			w.resize(GridMetrics::cells(10, 1));
			w.show();
			CellBuffer b(10, 1);
			Qtty::render_once(w, b);
			Qtty::release_terminal(&terminal);
			return b.at(5, 0);
		};
		// Colours chosen for white paper, on the terminal's black.
		const auto written = [](const QColor &ink, const QColor &ground) {
			Told terminal(QSize(10, 1));
			Qtty::take_terminal(&terminal);
			QLabel w(QStringLiteral("word"));
			QPalette p = w.palette();
			p.setColor(QPalette::WindowText, ink);
			if (ground.isValid()) p.setColor(QPalette::Window, ground);
			w.setPalette(p);
			w.setAutoFillBackground(ground.isValid());
			w.setAttribute(Qt::WA_DontShowOnScreen);
			w.resize(GridMetrics::cells(10, 1));
			w.show();
			CellBuffer b(10, 1);
			Qtty::render_once(w, b);
			Qtty::release_terminal(&terminal);
			return b.at(0, 0).fg;
		};
		// The same ink on an item of a list, with either delegate.
		const auto item_ink = [](bool delegate) {
			Told terminal(QSize(10, 1));
			Qtty::take_terminal(&terminal);
			QListWidget w;
			w.setFrameShape(QFrame::NoFrame);
			w.setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
			auto *item = new QListWidgetItem(QStringLiteral("word"), &w);
			item->setForeground(QColor(0, 0, 127));
			if (delegate) w.setItemDelegate(new Qtty::CellItemDelegate(&w));
			w.setAttribute(Qt::WA_DontShowOnScreen);
			w.resize(GridMetrics::cells(10, 1));
			w.show();
			CellBuffer b(10, 1);
			Qtty::render_once(w, b);
			Qtty::release_terminal(&terminal);
			for (int x = 0; x < 10; ++x)
				if (b.at(x, 0).ch == QStringLiteral("w")) return b.at(x, 0).fg;
			return Color();
		};
		const Color blue = written(QColor(0, 0, 127), QColor());
		CHECK(item_ink(false) == blue && item_ink(true) == blue,
		      "and so it is on an item of a list, whichever delegate draws it");
		printf("info: dark blue on black is drawn #%06x, kind %d\n",
		       blue.value() & 0xffffff, int(blue.kind()));
		CHECK(blue.kind() == Color::Rgb && blue.luminance(true) >= 90
		      && qBlue(blue.value()) > qRed(blue.value()) + 40,
		      "dark blue on the terminal's black is a blue that can be read");
		CHECK(written(QColor(255, 80, 80), QColor()) == Color::rgb(qRgb(255, 80, 80))
		      && written(QColor(0, 0, 127), QColor(40, 40, 60))
		             == Color::rgb(qRgb(0, 0, 127)),
		      "and one that can be read already, or stands on a ground the"
		      " application chose, is the application's");
		// A field's placeholder, half as strong as its words, on a style
		// sheet's pale ground: it is not the terminal's ink once blended.
		QColor half = QPalette().color(QPalette::WindowText);
		half.setAlpha(128);
		const Color weak = written(half, QColor(240, 240, 200));
		printf("info: half the terminal's ink on pale yellow is #%06x, kind %d\n",
		       weak.value() & 0xffffff, int(weak.kind()));
		CHECK(weak.kind() == Color::Rgb && weak.luminance(true) < 160,
		      "and half the terminal's own ink, on a program's pale ground, can be read");
		const Cell faint = rule(true), unknown = rule(false);
		CHECK(faint.ch == QStringLiteral("\u2500")
		      && faint.fg.kind() == Color::Rgb && qRed(faint.fg.value()) < 40,
		      "a line at a tenth of its strength is faint on the terminal's"
		      " own ground");
		CHECK(unknown.ch == QStringLiteral(" "),
		      "and is left out where the terminal has not said what that is");
	}

	// A MAIN WINDOW'S DOCKS ARE ON WHOLE CELLS, wherever its layout puts them.
	// Qt Linguist's two upper ones were 495 pixels wide, and the right side of
	// the second one's frame was cut off.
	{
		QMainWindow win;
		win.setAttribute(Qt::WA_DontShowOnScreen);
		const auto dock = [&win](const char *title, Qt::DockWidgetArea area) {
			auto *d = new QDockWidget(QString::fromLatin1(title), &win);
			// As Qt Designer calls its own, and Qt what it makes itself.
			d->setObjectName(QStringLiteral("qt_program_dock"));
			auto *stack = new QStackedWidget;
			stack->addWidget(new QPlainTextEdit);
			d->setWidget(stack);
			win.addDockWidget(area, d);
			return d;
		};
		auto *one = dock("One", Qt::TopDockWidgetArea);
		auto *two = dock("Two", Qt::TopDockWidgetArea);
		win.splitDockWidget(one, two, Qt::Horizontal);
		auto *low = dock("Low", Qt::BottomDockWidgetArea);
		win.setCentralWidget(new QPlainTextEdit);
		win.resize(GridMetrics::cells(60, 30));
		win.show();
		QCoreApplication::processEvents();
		CellBuffer b(60, 30);
		render_once(win, b);
		const QStringList rows = b.to_text().split(QLatin1Char('\n'));
		const auto whole = [](const QWidget *w) {
			const QRect g = w->geometry();
			return g.x() % GridMetrics::cw() == 0 && g.y() % GridMetrics::ch() == 0
			    && g.width() % GridMetrics::cw() == 0
			    && g.height() % GridMetrics::ch() == 0;
		};
		CHECK(whole(one) && whole(two) && whole(low) && whole(one->widget())
		      && whole(two->widget()) && whole(win.centralWidget()),
		      "a main window's docks and what is in them are on whole cells");
		CHECK(rows.value(1).startsWith(QChar(0x250c))
		      && rows.value(1).endsWith(QChar(0x2510))
		      && rows.value(1).count(QChar(0x2510)) == 2,
		      "and each has its frame whole, the right side of the last included");
		int title = -1;
		for (int y = 0; y < rows.size(); ++y)
			if (rows[y].startsWith(QLatin1String("Low"))) title = y;
		const auto ruled = [](const QString &row) {
			return row.count(QChar(0x2500)) == 60;
		};
		CHECK(title > 0 && ruled(rows[title - 1])
		      && !rows[title].contains(QChar(0x2500)),
		      "the line between two docks has a row, and no title is written"
		      " over it");
		// In the title row nothing else is a rule, so the one between is all.
		CHECK(rows.value(0).count(QChar(0x2502)) == 1,
		      "and one that stands up is a column and not two");
	}
	controls_reviewed();
	GridGuard::reset();

	// ---- an MDI window and a tool box, whatever a cell measures ------------
	{
		const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
		int framed = 0, headed = 0, sized = 0, moved = 0, asked = 0;
		for (const QSize &cell : { QSize(cw, ch), QSize(8, 16), QSize(7, 15),
		                           QSize(6, 13), QSize(5, 10), QSize(12, 24) }) {
			GridMetrics::set(cell.width(), cell.height());
			++asked;
			{
				QMdiArea area;
				area.setAttribute(Qt::WA_DontShowOnScreen);
				auto *const body = new QLabel(QStringLiteral("body"));
				body->setAlignment(Qt::AlignLeft | Qt::AlignBottom);
				auto *const sub = area.addSubWindow(body);
				sub->setWindowTitle(QStringLiteral("doc[*]"));
				sub->setWindowModified(true);
				area.resize(GridMetrics::cells(40, 12));
				area.show();
				sub->setGeometry(QRect(QPoint(2 * cell.width(), cell.height()),
				                       GridMetrics::cells(20, 5)));
				QCoreApplication::processEvents();
				CellBuffer b(40, 12);
				Qtty::render_once(area, b);
				const QStringList rows = b.to_text().split(QLatin1Char('\n'));
				const QString title = rows.value(1).trimmed();
				bool whole = title.size() == 20
				    && title.contains(QStringLiteral(" doc* "))
				    && title.mid(16, 3) == QStringLiteral("_\u25a1\u2715")
				    && rows.value(5).trimmed().size() == 20
				    && rows.value(4).contains(QStringLiteral("body"));
				for (int y = 2; y < 5; ++y) {
					const QString side = rows.value(y).trimmed();
					whole = whole && side.size() == 20
					    && side.at(0) == side.at(19) && side.at(0) != QLatin1Char('b');
				}
				framed += whole;
				if (!whole)
					printf("info: at %dx%d\n%s", cell.width(), cell.height(),
					       qPrintable(b.to_text()));
				InputRouter mr(&area);
				const auto drag = [&](const QPoint &from, const QPoint &to) {
					Qtty::test::mouse_press(mr, from);
					Qtty::test::mouse_move(mr, to, 1);
					Qtty::test::mouse_release(mr, to);
					QCoreApplication::processEvents();
				};
				drag({21, 5}, {25, 7});
				sized += sub->size() == GridMetrics::cells(24, 7);
				drag({9, 1}, {11, 2});
				moved += sub->pos() == QPoint(4 * cell.width(), 2 * cell.height())
				    && sub->size() == GridMetrics::cells(24, 7);
			}
			{
				QToolBox box;
				box.setAttribute(Qt::WA_DontShowOnScreen);
				box.addItem(new QListWidget, QStringLiteral("One"));
				box.addItem(new QLabel(QStringLiteral("x")), QStringLiteral("Two"));
				box.resize(GridMetrics::cells(30, 8));
				box.show();
				QCoreApplication::processEvents();
				CellBuffer b(30, 8);
				Qtty::render_once(box, b);
				const QStringList rows = b.to_text().split(QLatin1Char('\n'));
				headed += rows.value(0).contains(QStringLiteral("One"))
				    && rows.value(1).startsWith(QChar(0x250c))
				    && rows.value(7).contains(QStringLiteral("Two"));
			}
		}
		GridMetrics::set(cw, ch);
		GridGuard::reset();
		printf("info: of %d cell sizes an MDI window was whole at %d, made larger"
		       " at %d and moved at %d, and a tool box's headings one row at %d\n",
		       asked, framed, sized, moved, headed);
		CHECK(framed == asked, "an MDI window has its border, its name and its"
		      " buttons in the same cells whatever a cell measures");
		CHECK(sized == asked, "and is made larger by its corner");
		CHECK(moved == asked, "and moved by its title");
		CHECK(headed == asked, "a tool box's heading is one row whatever a cell"
		      " measures");
	}

	// ---- a wizard's page has no stray dot ----------------------------------
	{
		int dots = 0;
		for (QWizard::WizardStyle style : { QWizard::ClassicStyle,
		                                    QWizard::ModernStyle }) {
			QWizard wizard;
			wizard.setAttribute(Qt::WA_DontShowOnScreen);
			wizard.setWizardStyle(style);
			auto *const page = new QWizardPage;
			page->setTitle(QStringLiteral("Title"));
			page->setSubTitle(QStringLiteral("and more"));
			wizard.addPage(page);
			wizard.resize(GridMetrics::cells(60, 16));
			wizard.show();
			QCoreApplication::processEvents();
			CellBuffer b(60, 16);
			Qtty::render_once(wizard, b);
			for (const QChar c : b.to_text())
				dots += c.unicode() > 0x2800 && c.unicode() <= 0x28ff;
		}
		// The other half: white on a ground of its own is a star.
		struct Night : QWidget {
			void paintEvent(QPaintEvent *) override {
				QPainter p(this);
				p.fillRect(rect(), QColor(0, 0, 40));
				p.setPen(Qt::white);
				p.drawPoint(QPointF(3 * GridMetrics::cw() + 2, 2));
			}
		} night;
		night.setAttribute(Qt::WA_DontShowOnScreen);
		night.resize(GridMetrics::cells(8, 2));
		night.show();
		CellBuffer sky(8, 2);
		Qtty::render_once(night, sky);
		CHECK(dots == 0, "a point in the colour of what it stands on is not"
		      " drawn, as a wizard's ruler ends in");
		CHECK(sky.at(3, 0).ch != QStringLiteral(" "),
		      "and in that colour on another ground it is");
		GridGuard::reset();                        // a wizard's own labels
	}

	// ---- a frame's side does not take a picture of one column --------------
	{
		const bool pictures = Qtty::pixel_surfaces();
		Qtty::set_pixel_surfaces(true);
		const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
		QPixmap strip(cw, 4 * ch);
		strip.fill(Qt::red);
		int kept = 0, hidden = 0;
		for (int covered = 0; covered < 2; ++covered) {
			CellBuffer b(12, 8);
			CellPaintDevice dev(b);
			QPainter p(&dev);
			p.drawPixmap(3 * cw, 2 * ch, strip);
			if (covered) p.fillRect(QRect(3 * cw, 2 * ch, cw, 4 * ch), Qt::blue);
			else {
				p.setPen(Qt::darkGray);
				p.drawLine(3 * cw + cw / 2, ch + ch / 2, 3 * cw + cw / 2,
				           6 * ch + ch / 2);
			}
			p.end();
			dev.settle_placements();
			(covered ? hidden : kept) = int(dev.placements.size());
		}
		Qtty::set_pixel_surfaces(pictures);
		printf("info: a picture of one column has %d piece(s) beside a line and %d"
		       " under a fill\n", kept, hidden);
		CHECK(kept == 1, "a line in the cells of a picture one column wide does"
		      " not hide all of it");
		CHECK(hidden == 0, "and what is drawn over it does");
	}

	return fails;
}

int suite_widgets_entry(bool record) { g_record = record; return suite_widgets(); }
