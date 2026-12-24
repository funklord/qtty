// keyboard_state.cpp -- Qtty::KeyboardState. qtty/keyboard.h says what and
// why; project.md 8.804 has the decisions.
#include "qtty/keyboard.h"
#include "qtty/application.h"
#include <QApplication>
#include <QElapsedTimer>
#include <QHash>
#include <QKeyEvent>
#include <QPointer>
#include <QTimer>
#include <QVariant>
#include <QWidget>

namespace Qtty {

struct KeyboardState::Private {
	QPointer<QWidget> widget;
	struct Held {
		quint32 scan = 0;
		qint64 until = 0;          // where releases are made up: when it lets go
	};
	QHash<int, Held> down;
	int first = 550, repeat = 150;
	QElapsedTimer clock;
	QTimer *timer = nullptr;
};

KeyboardState::KeyboardState(QWidget *widget)
    : QObject(widget), d(new Private) {
	d->widget = widget;
	d->clock.start();
	d->timer = new QTimer(this);
	d->timer->setSingleShot(true);
	connect(d->timer, &QTimer::timeout, this, &KeyboardState::expire);
	if (widget) {
		widget->setProperty("qtty.key_releases", true);
		widget->installEventFilter(this);
	}
}

KeyboardState::~KeyboardState() = default;

bool KeyboardState::is_down(int qt_key) const { return d->down.contains(qt_key); }

bool KeyboardState::is_down_at(quint32 scan) const {
	if (!scan) return false;
	for (const auto &h : d->down)
		if (h.scan == scan) return true;
	return false;
}

QList<int> KeyboardState::keys_down() const { return d->down.keys(); }

// The router's answer where it has given one -- it publishes it once a
// widget has asked -- and otherwise whether there is a terminal at all.
bool KeyboardState::releases_real() const {
	const QVariant v = qApp ? qApp->property("qtty.key_releases_active") : QVariant();
	if (v.isValid()) return v.toBool();
	return !is_tui_active();
}

void KeyboardState::set_hold(int first_ms, int repeat_ms) {
	d->first = qMax(0, first_ms);
	d->repeat = qMax(0, repeat_ms);
}
int KeyboardState::hold_first() const { return d->first; }
int KeyboardState::hold_repeat() const { return d->repeat; }

void KeyboardState::clear() {
	const auto down = d->down;
	d->down.clear();
	d->timer->stop();
	const QPointer<KeyboardState> self(this);
	for (auto it = down.cbegin(); self && it != down.cend(); ++it)
		emit released(it.key(), it.value().scan);
}

// The key a press names. A terminal's typed printable arrives as its text
// with no key code (qtty's section 5.5), and its release, where one comes,
// names the code -- so a key with none is known by its character, as Qt
// would have coded it.
static int key_of(const QKeyEvent *k) {
	if (k->key() != 0) return k->key();
	const QString t = k->text();
	if (t.isEmpty()) return 0;
	const QChar c = t.at(0);
	return c == QLatin1Char(' ') ? int(Qt::Key_Space) : int(c.toUpper().unicode());
}

void KeyboardState::expire() {
	const qint64 now = d->clock.elapsed();
	qint64 next = -1;
	QList<QPair<int, quint32>> gone;
	for (auto it = d->down.begin(); it != d->down.end();) {
		if (it->until && it->until <= now) {
			gone.append({it.key(), it->scan});
			it = d->down.erase(it);
			continue;
		}
		if (it->until && (next < 0 || it->until < next)) next = it->until;
		++it;
	}
	if (next >= 0) d->timer->start(int(next - now));
	// The answer to one may close the view, and this with it.
	const QPointer<KeyboardState> self(this);
	for (const auto &g : gone)
		if (self) emit released(g.first, g.second);
}

bool KeyboardState::eventFilter(QObject *o, QEvent *e) {
	if (o != d->widget) return false;
	// What hears of a key may delete the widget, and this with it.
	const QPointer<KeyboardState> self(this);
	switch (e->type()) {
	case QEvent::KeyPress: {
		const auto *k = static_cast<QKeyEvent *>(e);
		const int key = key_of(k);
		if (!key) break;
		const bool real = releases_real();
		auto it = d->down.find(key);
		if (it != d->down.end()) {
			// Already down: an autorepeat, or on a terminal with no
			// releases the next press of a key still being held.
			if (!real) {
				it->until = d->clock.elapsed() + d->repeat;
				expire();
			}
			break;
		}
		if (k->isAutoRepeat() && real) break;     // its release was lost
		Private::Held h;
		h.scan = k->nativeScanCode();
		if (!real) h.until = d->clock.elapsed() + d->first;
		d->down.insert(key, h);
		emit pressed(key, h.scan);
		if (self && !real) expire();
		break;
	}
	case QEvent::KeyRelease: {
		const auto *k = static_cast<QKeyEvent *>(e);
		// A desktop's autorepeat is a release and a press, both marked;
		// a terminal with no releases makes one up after every press.
		// Neither lets go of anything.
		if (k->isAutoRepeat() || !releases_real()) break;
		const int key = key_of(k);
		const auto it = d->down.find(key);
		if (it == d->down.end()) break;
		const quint32 scan = it->scan;
		d->down.erase(it);
		emit released(key, scan);
		break;
	}
	case QEvent::FocusOut:
	case QEvent::Hide:
		// The release of a key down now will go somewhere else.
		clear();
		break;
	default:
		break;
	}
	return !self;                          // no widget is left to deliver it to
}

} // namespace Qtty
