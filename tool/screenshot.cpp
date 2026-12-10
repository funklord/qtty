// tool/screenshot.cpp -- the README's two pictures: `make screenshots`.
//
//     screenshot window FILE.png      the dialog below, as Qt draws it
//     screenshot terminal FILE.svg    the same dialog, as qtty does
//
// ONE WIDGET TREE, built by one function that never asks which it is for,
// since that is the claim the pictures stand beside. The terminal one is the
// composed cells written out as text in an SVG, so it is sharp at any zoom,
// diffs as text, and needs no terminal to make.
//
// Compiled by the Makefile straight from this file, as the probes beside it
// are.
#include <qtty/qtty.h>
#include <QtWidgets>
#include <cstdio>

using namespace Qtty;

static QDialog *settings_dialog() {
	auto *dialog = new QDialog;
	dialog->setWindowTitle(QStringLiteral("Connection"));
	auto *all = new QVBoxLayout(dialog);
	auto *tabs = new QTabWidget;
	all->addWidget(tabs);

	auto *page = new QWidget;
	auto *rows = new QVBoxLayout(page);
	auto *form = new QFormLayout;
	rows->addLayout(form);
	auto *name = new QLineEdit(QStringLiteral("office"));
	form->addRow(QStringLiteral("&Name:"), name);
	auto *kind = new QComboBox;
	kind->addItems({ QStringLiteral("Wired"), QStringLiteral("Wireless") });
	form->addRow(QStringLiteral("&Type:"), kind);
	auto *mtu = new QSpinBox;
	mtu->setRange(576, 9000);
	mtu->setValue(1500);
	form->addRow(QStringLiteral("&MTU:"), mtu);
	auto *automatic = new QCheckBox(QStringLiteral("Connect &automatically"));
	automatic->setChecked(true);
	form->addRow(QString(), automatic);

	auto *table = new QTableWidget(3, 3);
	table->setHorizontalHeaderLabels({ QStringLiteral("Network"),
	                                   QStringLiteral("Gateway"),
	                                   QStringLiteral("Metric") });
	const char *const cells[3][3] = {
		{ "0.0.0.0/0", "192.0.2.1", "100" },
		{ "198.51.100.0/24", "192.0.2.7", "200" },
		{ "203.0.113.0/24", "192.0.2.9", "300" },
	};
	for (int r = 0; r < 3; ++r)
		for (int c = 0; c < 3; ++c)
			table->setItem(r, c, new QTableWidgetItem(
			    QString::fromLatin1(cells[r][c])));
	table->verticalHeader()->hide();
	table->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
	table->setSelectionBehavior(QAbstractItemView::SelectRows);
	table->selectRow(1);
	rows->addWidget(table);
	auto *signal = new QProgressBar;
	signal->setValue(72);
	rows->addWidget(signal);
	tabs->addTab(page, QStringLiteral("General"));
	tabs->addTab(new QWidget, QStringLiteral("Addresses"));
	tabs->addTab(new QWidget, QStringLiteral("Security"));

	auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok
	                                     | QDialogButtonBox::Cancel);
	all->addWidget(buttons);
	return dialog;
}

static bool save_window(QApplication &, const QString &path) {
	QScopedPointer<QDialog> dialog(settings_dialog());
	dialog->resize(440, 400);
	dialog->show();
	QCoreApplication::processEvents();
	return dialog->grab().save(path, "PNG");
}

// The cells as SVG. Every run of one style is one element placed at its own
// column and stretched to its own width, so a reader whose font is a little
// wider than the one measured here still sees straight edges.
static bool save_terminal(QApplication &app, const QString &path) {
	setup(app);
	constexpr int cols = 60, lines = 22;
	constexpr double w = 8.43, h = 16.3, pad = 14, size = 14;
	const QColor fg(0xd4, 0xd4, 0xd4), bg(0x1e, 0x1e, 0x1e);
	QScopedPointer<QDialog> dialog(settings_dialog());
	dialog->setAttribute(Qt::WA_DontShowOnScreen);
	dialog->resize(cols * GridMetrics::cw(), lines * GridMetrics::ch());
	dialog->show();
	QCoreApplication::processEvents();
	CellBuffer frame(cols, lines);
	render_once(*dialog, frame);

	const auto rgb = [](const Color &c, const QColor &unset) {
		return c.kind() == Color::Default   ? unset
		     : c.kind() == Color::Indexed ? QColor(xterm256_rgb(c.index()))
		                                  : QColor(c.value());
	};
	QString svg = QStringLiteral(
	    "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"%1\" height=\"%2\" "
	    "font-family=\"DejaVu Sans Mono, Menlo, Consolas, monospace\" "
	    "font-size=\"%3\">\n<title>The same dialog in a terminal</title>\n"
	    "<rect width=\"100%\" height=\"100%\" rx=\"6\" fill=\"%4\"/>\n")
	    .arg(qRound(cols * w + 2 * pad)).arg(qRound(lines * h + 2 * pad))
	    .arg(size).arg(bg.name());
	const auto style_of = [&](const Cell &c) {
		QColor f = rgb(c.fg, fg), b = rgb(c.bg, bg);
		if (c.attrs & Attr::Reverse) std::swap(f, b);
		QString more;
		if (c.attrs & Attr::Bold) more += QStringLiteral(" font-weight=\"bold\"");
		if (c.attrs & Attr::Dim) more += QStringLiteral(" opacity=\"0.6\"");
		if (c.attrs & Attr::Underline)
			more += QStringLiteral(" text-decoration=\"underline\"");
		return qMakePair(b.name(), QStringLiteral("fill=\"%1\"%2")
		                               .arg(f.name(), more));
	};
	const auto px = [](double v) { return QString::number(v, 'f', 1); };
	for (int y = 0; y < lines; ++y)
		for (int x = 0; x < cols; ) {
			const auto style = style_of(frame.at(x, y));
			int end = x;
			QString text;
			while (end < cols && style_of(frame.at(end, y)) == style) {
				if (frame.at(end, y).width) text += frame.at(end, y).ch;
				++end;
			}
			const QString at = px(pad + x * w), wide = px((end - x) * w);
			if (style.first != bg.name())
				svg += QStringLiteral("<rect x=\"%1\" y=\"%2\" width=\"%3\" "
				                      "height=\"%4\" fill=\"%5\"/>\n")
				           .arg(at, px(pad + y * h), wide, px(h), style.first);
			if (!text.trimmed().isEmpty())
				svg += QStringLiteral("<text x=\"%1\" y=\"%2\" textLength=\"%3\" "
				                      "%4 xml:space=\"preserve\">%5</text>\n")
				           .arg(at, px(pad + y * h + 13), wide, style.second,
				                text.toHtmlEscaped());
			x = end;
		}
	svg += QStringLiteral("</svg>\n");
	QSaveFile out(path);
	return out.open(QIODevice::WriteOnly) && out.write(svg.toUtf8()) > 0
	    && out.commit();
}

int main(int argc, char **argv) {
	if (argc != 3 || (qstrcmp(argv[1], "window") && qstrcmp(argv[1], "terminal"))) {
		fprintf(stderr, "usage: screenshot window FILE.png | terminal FILE.svg\n");
		return 2;
	}
	const bool terminal = !qstrcmp(argv[1], "terminal");
	const QString path = QString::fromLocal8Bit(argv[2]);
	if (terminal) prepare_environment();
	QApplication app(argc, argv);
	const bool ok = terminal ? save_terminal(app, path) : save_window(app, path);
	if (!ok) fprintf(stderr, "screenshot: could not write %s\n", argv[2]);
	return ok ? 0 : 1;
}
