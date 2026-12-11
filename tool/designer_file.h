// tool/designer_file.h -- a person's own screen for the two tools that show one.
//
// design.md's Phase 3 starts with a screen somebody already has, and both
// installed tools could only be pointed at a sample of ours. A Designer file
// is the form in which a screen can be handed to a program that is not the
// application: no signals of its own, no data, and every widget and layout.
//
// Through Qt's QUiLoader, where the build has it: qtHaveModule(uitools) in
// the .pro files sets QTTY_UI_FILES. It ships in Qt's tools package rather
// than with Widgets, so a build without it says so instead of failing.
#pragma once
#include <QFile>
#include <QWidget>
#include <cstdio>
#ifdef QTTY_UI_FILES
#include <QUiLoader>
#endif

// The window `path` describes, not shown, or null with the reason printed as
// `tool`'s. A promoted class this program does not have comes back as the
// class it extends, which QUiLoader warns about by name.
inline QWidget *load_ui_file(const char *tool, const QString &path) {
	QFile file(path);
	if (!file.open(QIODevice::ReadOnly)) {
		fprintf(stderr, "%s: cannot read '%s': %s\n", tool, qPrintable(path),
		        qPrintable(file.errorString()));
		return nullptr;
	}
#ifdef QTTY_UI_FILES
	QUiLoader loader;
	QWidget *window = loader.load(&file);
	if (!window)
		fprintf(stderr, "%s: '%s' is not a Designer file: %s\n", tool,
		        qPrintable(path), qPrintable(loader.errorString()));
	return window;
#else
	fprintf(stderr, "%s: built without Qt UI Tools, so it cannot load '%s'\n",
	        tool, qPrintable(path));
	return nullptr;
#endif
}

// `60x20` as a size in cells, invalid when it is not one.
inline QSize size_in_cells(const QString &spec) {
	const QStringList parts = spec.toLower().split(QLatin1Char('x'));
	if (parts.size() != 2) return QSize();
	bool wide = false, tall = false;
	const QSize cells(parts.at(0).toInt(&wide), parts.at(1).toInt(&tall));
	return wide && tall && cells.width() > 0 && cells.height() > 0
	    && cells.width() <= 1000 && cells.height() <= 1000 ? cells : QSize();
}
