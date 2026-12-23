#include "effects.h"
#include <QGraphicsEffect>
#include <QLoggingCategory>
#include <QWidget>

namespace Qtty {

namespace { Q_LOGGING_CATEGORY(lc_effects, "qtty.effects", QtInfoMsg) }

static bool adds_nothing(QGraphicsEffect *effect) {
	if (const auto *opacity = qobject_cast<QGraphicsOpacityEffect *>(effect))
		return opacity->opacity() > 0;
	return qobject_cast<QGraphicsDropShadowEffect *>(effect)
	    || qobject_cast<QGraphicsColorizeEffect *>(effect);
}

void quiet_effects(QWidget *window, EffectsOff &off) {
	const auto one = [&off](QWidget *widget) {
		QGraphicsEffect *const effect = widget->graphicsEffect();
		if (!effect) return;
		const bool nothing = adds_nothing(effect);
		if (nothing && effect->isEnabled()) {
			qCDebug(lc_effects, "%s on %s \"%s\" is off: it would make a"
			        " picture of the words", effect->metaObject()->className(),
			        widget->metaObject()->className(),
			        qUtf8Printable(widget->objectName()));
			if (!off.contains(effect)) off.append(effect);
			effect->setEnabled(false);
		} else if (!nothing && !effect->isEnabled() && off.contains(effect)) {
			qCDebug(lc_effects, "%s on %s \"%s\" is on again: it hides the"
			        " widget", effect->metaObject()->className(),
			        widget->metaObject()->className(),
			        qUtf8Printable(widget->objectName()));
			off.removeAll(effect);
			effect->setEnabled(true);
		}
	};
	one(window);
	for (QWidget *child : window->findChildren<QWidget *>()) one(child);
}

void restore_effects(EffectsOff &off) {
	for (const QPointer<QGraphicsEffect> &effect : off)
		if (effect) effect->setEnabled(true);
	off.clear();
}

} // namespace Qtty
