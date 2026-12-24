// tool/run/plain.cpp -- a Qt program that has never heard of qtty, for
// tool/run/check to run under qtty-run. It opens its window from a timer, as
// many do, and leaves with 7 for its button and 3 for its window closed.
// With `leaves` it calls exit(5) before it has a window, `console` has no
// windows at all and leaves with 6, `asks` puts a question first, and `loads`
// shows how far it has come with something, calling processEvents() meanwhile.
#include <QtWidgets>
#include <cstdio>

int main(int argc, char **argv) {
	const QByteArray way(argc > 1 ? argv[1] : "");
	if (way == "console") {
		QCoreApplication app(argc, argv);
		QTimer::singleShot(50, &app, [] { QCoreApplication::exit(6); });
		return app.exec();
	}
	QApplication app(argc, argv);
	if (way == "leaves") {
		QTimer::singleShot(200, &app, [] { QCoreApplication::exit(5); });
		return app.exec();
	}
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
	QTimer::singleShot(100, &window, [&window, &way] {
		if (way == "loads") {
			QProgressDialog reads(QStringLiteral("reading"), QString(), 0, 20);
			reads.setWindowModality(Qt::ApplicationModal);
			reads.setMinimumDuration(0);
			for (int i = 0; i <= 20; ++i) {
				reads.setValue(i);
				QThread::msleep(20);
				QCoreApplication::processEvents();
			}
		}
		if (way != "asks") return window.show();
		QMessageBox asks(QMessageBox::Question, QStringLiteral("asks"),
		                 QStringLiteral("may it start"), QMessageBox::Yes);
		// Or Qt leaves for the last window closed, here as on a desktop.
		QApplication::setQuitOnLastWindowClosed(false);
		asks.exec();
		// Not at once: a reply from a network comes when it comes.
		QTimer::singleShot(400, &window, [&window] {
			window.show();
			QApplication::setQuitOnLastWindowClosed(true);
		});
	});
	return app.exec();
}
