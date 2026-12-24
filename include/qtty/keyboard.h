// qtty/keyboard.h -- which keys are down, on a desktop and on a terminal
// (project.md 8.804).
//
// A game's view, an emulator's pad, a jog control reads HELD keys: what is
// down now, when it went down, when it came up. Qt has no class for that --
// a program keeps its own set from keyPressEvent() and keyReleaseEvent() --
// and on a terminal the set is wrong, because most terminals report a key
// when it is pressed and never when it is let go.
//
// This keeps that set for a widget, and keeps it as well as the terminal
// allows:
//
//   real releases   a desktop; a terminal speaking the kitty keyboard
//                   protocol (kitty, foot, WezTerm, Ghostty, Windows
//                   Terminal 1.25 and others), which qtty asks for them --
//                   a key is down from its press to its release, its
//                   autorepeats changing nothing
//   no releases     any other terminal: a key is down from its press for
//                   hold_first() milliseconds, and each repeat the terminal
//                   sends keeps it down hold_repeat() longer, so a key held
//                   is down while the terminal's autorepeat runs and a tap
//                   is a short press
//
// and releases_real() says which, so a program that wants its own policy
// can have it.
//
// Keys are named as Qt names them, and also by PLACE: native_scan_code() is
// the X key code a desktop reports in QKeyEvent::nativeScanCode(), and on a
// terminal qtty takes it from the kitty protocol's base-layout key -- so
// WASD read by place is WASD on an AZERTY keyboard too, on both. 0 where the
// terminal did not say.
//
// In a desktop build nothing about the terminal is consulted and the
// releases are the desktop's own.
#pragma once
#include <QObject>
#include <QList>
#include <memory>

class QWidget;

namespace Qtty {

class KeyboardState : public QObject {
	Q_OBJECT

public:
	// Watches the keys `widget` receives, and asks for real releases on it
	// (the "qtty.key_releases" property, doc/keyboard-first.md).
	explicit KeyboardState(QWidget *widget);
	~KeyboardState() override;

	bool is_down(int qt_key) const;
	bool is_down_at(quint32 native_scan_code) const;
	QList<int> keys_down() const;

	// Whether a release now is a real one: true on a desktop, and on a
	// terminal that reports them.
	bool releases_real() const;

	// Where releases are not real. A terminal's autorepeat starts after
	// about half a second and repeats every 30 to 40 ms, so the defaults
	// hold a tap past the first repeat and a held key between repeats.
	void set_hold(int first_ms, int repeat_ms);
	int hold_first() const;
	int hold_repeat() const;

	// Every key let go now, each with its released().
	void clear();

Q_SIGNALS:
	void pressed(int qt_key, quint32 native_scan_code);
	void released(int qt_key, quint32 native_scan_code);

protected:
	bool eventFilter(QObject *, QEvent *) override;

private:
	struct Private;
	std::unique_ptr<Private> d;
	void expire();
};

} // namespace Qtty
