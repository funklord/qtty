// Does setup() keep the application's own style as GridStyle's proxy base?
//
// design.md section 12 promises it does -- "an app's custom style is not lost,
// it becomes GridStyle's proxy base" -- and 0b carried the opposite as a
// flagged contradiction until the copyright holder settled it in the
// document's favour. 8.380 has the fix and the measurement.
//
// A binary of its own because the suite CANNOT hold this. setup() runs once
// per process and test/main.cpp has already called it, so no in-process check
// can exercise a style chosen BEFORE setup at all. Not shipped and in no
// .pro, the way tool/install-probe.cpp and tool/screen-probe.cpp are not: a
// binary only a gate uses does not belong in an install.
//
// IT CARRIES ITS OWN CONTROL, and the control is about discrimination rather
// than about firing. Asking for the style that is also the fallback proves
// nothing -- the base would read correct however the code behaved -- so this
// picks a key that is NOT the fallback and refuses to report anything when
// the Qt it is built against offers no such key.
#include <qtty/qtty.h>
#include <QtWidgets>
#include <cstdio>

int main(int argc, char **argv) {
	Qtty::prepare_environment();
	QApplication app(argc, argv);

	// The fallback setup() uses when it cannot rebuild what it found. A key
	// equal to it cannot discriminate, so it is not a candidate.
	const QString fallback = QStringLiteral("fusion");
	QString want;
	for (const QString &k : QStyleFactory::keys())
		if (k.toLower() != fallback) { want = k; break; }
	if (want.isEmpty()) {
		printf("style-probe: SKIPPED -- this Qt offers only %s, so a wrapped"
		       " base cannot be told from the fallback\n",
		       qPrintable(fallback));
		return 0;
	}

	QStyle *const chosen = QStyleFactory::create(want);
	if (!chosen) {
		fprintf(stderr, "style-probe: QStyleFactory lists %s and will not"
		        " create it, so nothing was measured\n", qPrintable(want));
		return 1;
	}
	app.setStyle(chosen);
	const QString before = app.style()->name();
	if (before.toLower() == fallback) {
		fprintf(stderr, "style-probe: asked for %s and got %s, which is the"
		        " fallback -- this cannot discriminate\n",
		        qPrintable(want), qPrintable(before));
		return 1;
	}

	Qtty::setup(app);

	auto *const proxy = qobject_cast<QProxyStyle *>(app.style());
	if (!proxy) {
		fprintf(stderr, "style-probe: setup() left a %s rather than a proxy,"
		        " so there is no base to read\n",
		        app.style() ? app.style()->metaObject()->className() : "null");
		return 1;
	}
	const QString base = proxy->baseStyle() ? proxy->baseStyle()->name()
	                                        : QString();
	printf("style-probe: chose %s before setup(); the proxy base is %s\n",
	       qPrintable(before), base.isEmpty() ? "none" : qPrintable(base));
	if (base != before) {
		fprintf(stderr, "style-probe: design.md section 12 says an"
		        " application's style becomes the proxy base, and %s was"
		        " replaced by %s\n", qPrintable(before),
		        base.isEmpty() ? "nothing" : qPrintable(base));
		return 1;
	}

	// AND ONE CHOSEN AFTER IT, before any widget: where an ordinary program
	// sets its style, and where Qt tells nobody that it did (8.827). Here
	// and not in the suite, whose process has had widgets since it began.
	// The metric is one the two styles answer differently, checked to be.
	const int cells = app.style()->pixelMetric(QStyle::PM_MenuBarItemSpacing);
	const auto still_ours = [&](const char *what) {
		const QMenuBar first;
		const int got = first.style()->pixelMetric(QStyle::PM_MenuBarItemSpacing,
		                                           nullptr, &first);
		if (got == cells) return true;
		fprintf(stderr, "style-probe: %s between setup() and the first widget,"
		        " and the widget's style answers %d where qtty's answers %d\n",
		        what, got, cells);
		return false;
	};
	QApplication::setStyle(QStringLiteral("Fusion"));
	if (app.style()->pixelMetric(QStyle::PM_MenuBarItemSpacing) == cells) {
		fprintf(stderr, "style-probe: Fusion answers what qtty answers, so"
		        " losing one for the other cannot be seen\n");
		return 1;
	}
	if (!still_ours("a style set")) return 1;
	QApplication::setStyle(QStringLiteral("Fusion"));
	app.setStyleSheet(QStringLiteral("QMenuBar { color: red }"));
	if (!still_ours("a style and a style sheet set")) return 1;
	if (app.styleSheet().isEmpty()) {
		fprintf(stderr, "style-probe: putting qtty's style back took the"
		        " application's style sheet away\n");
		return 1;
	}
	printf("style-probe: and a style or a sheet set after it, before any"
	       " widget, is wrapped too\n");
	return 0;
}
