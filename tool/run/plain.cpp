// tool/run/plain.cpp -- a Qt program that has never heard of qtty, for
// tool/run/check to run under qtty-run. It opens its window from a timer, as
// many do, and leaves with 7 for its button and 3 for its window closed.
#include <QtWidgets>
#include <cstdio>

int main(int argc, char **argv) {
	QApplication app(argc, argv);
	QDialog window;
	window.setWindowTitle(QStringLiteral("plain"));
	QVBoxLayout column(&window);
	QLabel says(QStringLiteral("nobody rebuilt this"));
	QPushButton leave(QStringLiteral("Leave"));
	column.addWidget(&says);
	column.addWidget(&leave);
	QObject::connect(&leave, &QPushButton::clicked, [&says] {
		// What a child of the program would be given, and the file name.
		QFile seen(QString::fromLocal8Bit(qgetenv("PLAIN_REPORT")));
		if (seen.open(QIODevice::WriteOnly))
			seen.write("preload=" + qgetenv("LD_PRELOAD") + "\n");
		// As a library does, and as a child given these does.
		fputs("printed to stdout\n", stdout);
		fflush(stdout);
		fputs("printed to stderr\n", stderr);
		QCoreApplication::exit(7);
	});
	QObject::connect(&window, &QDialog::rejected, [] { QCoreApplication::exit(3); });
	QTimer::singleShot(100, &window, [&window] { window.show(); });
	return app.exec();
}
