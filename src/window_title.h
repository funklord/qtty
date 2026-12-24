// src/window_title.h -- what a window is called, as a desktop would show it.
//
// INTERNAL. Not shipped in include/qtty/: it is what the terminal's own title,
// the strip of windows, a dialog's frame and an MDI window's border all name a
// window by. windowTitle() is what the application SET, and with the usual
// document window's "notes.txt[*]" that is not what anybody is shown.
#pragma once

#include <QString>
#include <QWidget>

namespace Qtty {

// REPRODUCES Qt's qt_setWindowTitle_helperHelper(), in
// qtbase/src/widgets/kernel/qwidget.cpp -- compare against that if Qt
// ever changes it. Reimplemented rather than linked, and linking was
// never on offer: Qt declares it `extern` at each use site inside
// qtbase and exports it from nothing. Measured on the library this
// tree builds against -- `nm -D --defined-only libQt6Widgets.so.6`
// finds no such symbol -- so a consumer that named it would not link.
//
// The rule, which is Qt's and is stranger than it looks: find each run
// of consecutive `[*]`; where the run length is ODD the LAST `[*]` in it
// is the placeholder, replaced by `*` when the window is modified and
// removed when it is not; afterwards `[*][*]` collapses to a literal
// `[*]`. So a doubled placeholder is how an application writes a title
// that really does contain the three characters.
//
// IT DOES NOT CONSULT QStyle::SH_TitleBar_ModifyNotification, and Qt
// does. That hint exists so a platform showing modification some other
// way can suppress the asterisk -- macOS puts a dot in the close button
// and does not want a second mark in the caption. A terminal title has
// no other way: there is no close button, no titlebar widget and no
// dot, so honouring a style that answered 0 would put the modified flag
// back where this found it, invisible. The hint also belongs to the
// APPLICATION's style, which an application may replace for its widget
// metrics, and a style chosen for how a scrollbar looks should not
// decide whether a terminal tab can show unsaved work.
//
// Measured here rather than assumed: under GridStyle -- a QProxyStyle
// over QFusionStyle -- the hint answers 1, so consulting it would change
// nothing today and no check could tell the two implementations apart.
// A branch nothing can distinguish is the vacuous pass this project
// spends its time hunting, so it is not written.
inline QString resolve_modified_marker(const QString &title, bool modified) {
	if (title.isEmpty()) return title;
	const QString mark = QStringLiteral("[*]");
	QString cap = title;
	int index = cap.indexOf(mark);
	while (index != -1) {
		index += 3;
		int run = 1;
		while (cap.indexOf(mark, index) == index) {
			++run;
			index += 3;
		}
		if (run % 2) {
			// lastIndexOf() searches BACKWARDS from its second
			// argument, so this is the final `[*]` of the run just
			// walked -- index is one past its closing bracket.
			const int last = cap.lastIndexOf(mark, index - 1);
			if (modified) cap.replace(last, 3, QStringLiteral("*"));
			else          cap.remove(last, 3);
		}
		index = cap.indexOf(mark, index);
	}
	cap.replace(QStringLiteral("[*][*]"), mark);
	return cap;
}

inline QString displayed_title(const QWidget *w) {
	return resolve_modified_marker(w->windowTitle(), w->isWindowModified());
}

} // namespace Qtty
