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

// Many show their window from a timer, so exec() may come first. Waited for in
// Qt's own exec(), where quit() and exit() end the program as they would
// without this; the window is then run in a loop inside that one. A question
// asked before there is a window runs a loop of its own and is drawn by qtty,
// so only the outermost loop looks. Nor while the program is in the middle of
// something and calls processEvents(): run there, the window would never let it
// go on.
int run_when_shown(const char *name) {
	QTimer look;
	QObject::connect(&look, &QTimer::timeout, &look, [&look] {
		if (QThread::currentThread()->loopLevel() > 1 || Qtty::is_tui_active()
		    || !Qtty::loop_is_waiting())
			return;
		QWidget *const win = main_window();
		if (!win) return;
		look.stop();
		qCDebug(lc_run, "the window \"%s\" (%s) was shown after exec() and is the"
		        " one run in the terminal", qPrintable(win->windowTitle()),
		        win->metaObject()->className());
		QCoreApplication::exit(Qtty::exec(*qApp, *win));
	});
	look.start(50);
	const int code = qt<int()>(name)();
	qCDebug(lc_run, "the program left with %d", code);
	return code;
}

int run(const char *name) {
	static bool running = false;
	// The second is a program with no windows, whose exec() this is as well.
	if (running || !qobject_cast<QApplication *>(QCoreApplication::instance()))
		return qt<int()>(name)();
	running = true;
	int code = 0;
	if (QWidget *const win = main_window()) {
		qCDebug(lc_run, "the window \"%s\" (%s) is the one run in the terminal",
		        qPrintable(win->windowTitle()), win->metaObject()->className());
		code = Qtty::exec(*qApp, *win);
	} else {
		code = run_when_shown(name);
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
