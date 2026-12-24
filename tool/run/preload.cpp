// tool/run/preload.cpp -- qtty under a program nobody rebuilt.
//
// A shared object for LD_PRELOAD, which `qtty-run` sets and tool/qt-programs
// builds for itself. It defines the QApplication constructor and exec(), which
// a program calls through the dynamic linker: the one is followed by
// Qtty::setup() and the other replaced by Qtty::exec(), the three calls an
// adopter writes in main(). The rest of what Qt leaves to its platform is
// qtty/unmodified.h.
#include <QtWidgets>
#include <dlfcn.h>
#include <qtty/application.h>
#include <qtty/unmodified.h>

Q_LOGGING_CATEGORY(lc_run, "qtty.run", QtInfoMsg)

namespace {

template <typename Function>
Function *qt(const char *name) {
	return reinterpret_cast<Function *>(dlsym(RTLD_NEXT, name));
}

// Not for its children: a browser or an editor it starts is no part of this.
// What else was to be preloaded stays.
void leave_preload() {
	Dl_info me;
	const QByteArray own = dladdr(reinterpret_cast<void *>(&leave_preload), &me)
	                       ? QByteArray(me.dli_fname) : QByteArray();
	QByteArrayList kept;
	const auto had = qgetenv("LD_PRELOAD").replace(' ', ':').split(':');
	for (const QByteArray &one : had)
		if (!one.isEmpty() && one != own) kept.append(one);
	if (kept.isEmpty()) qunsetenv("LD_PRELOAD");
	else qputenv("LD_PRELOAD", kept.join(':'));
}

void construct(const char *name, void *self, int &argc, char **argv, int flags) {
	Qtty::prepare_environment();
	leave_preload();
	qt<void(void *, int &, char **, int)>(name)(self, argc, argv, flags);
	Qtty::setup(*static_cast<QApplication *>(self));
	Qtty::fit_grid_to_terminal();
}

// The largest of the windows that are shown, which is the program's own among
// a splash screen's or a tool palette's.
QWidget *main_window() {
	QWidget *win = nullptr;
	const auto tops = QApplication::topLevelWidgets();
	for (QWidget *w : tops)
		if (w->isVisible() && w->windowType() != Qt::Popup
		    && w->windowType() != Qt::ToolTip
		    && w->windowType() != Qt::SplashScreen
		    && (!win || w->width() * w->height() > win->width() * win->height()))
			win = w;
	return win;
}

// Many show their window from a timer, so exec() may come first.
QWidget *wait_for_window(int *quit) {
	QEventLoop loop;
	QTimer look;
	bool found = false;
	QObject::connect(&look, &QTimer::timeout, &loop, [&] {
		if (main_window()) { found = true; loop.quit(); }
	});
	look.start(50);
	const int code = loop.exec();
	if (!found) { *quit = code; return nullptr; }
	return main_window();
}

int run(const char *name) {
	static bool running = false;
	if (running) return qt<int()>(name)();
	running = true;
	int code = 0;
	QWidget *win = main_window();
	if (!win) win = wait_for_window(&code);
	if (win) {
		qCDebug(lc_run, "the window \"%s\" (%s) is the one run in the terminal",
		        qPrintable(win->windowTitle()), win->metaObject()->className());
		code = Qtty::exec(*qApp, *win);
	} else {
		qCDebug(lc_run, "the program left with %d before it showed a window", code);
	}
	running = false;
	return code;
}

} // namespace

extern "C" {
// QApplication::QApplication(int &, char **, int), complete and as a base.
void _ZN12QApplicationC1ERiPPci(void *self, int &argc, char **argv, int flags) {
	construct("_ZN12QApplicationC1ERiPPci", self, argc, argv, flags);
}
void _ZN12QApplicationC2ERiPPci(void *self, int &argc, char **argv, int flags) {
	construct("_ZN12QApplicationC2ERiPPci", self, argc, argv, flags);
}
int _ZN12QApplication4execEv() { return run("_ZN12QApplication4execEv"); }
int _ZN15QGuiApplication4execEv() { return run("_ZN15QGuiApplication4execEv"); }
int _ZN16QCoreApplication4execEv() { return run("_ZN16QCoreApplication4execEv"); }
}
