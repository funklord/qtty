// test/out_of_reach.h -- a widget qtty cannot draw, without its library.
//
// The classes design.md 8.4 gives up on are in Qt's other modules, which the
// suite does not link. qtty knows them by name, so one of that name will do:
// painting words it must not let through.
#pragma once
#include <QPainter>
#include <QWidget>

class QVideoWidget : public QWidget {
	Q_OBJECT
public:
	using QWidget::QWidget;
protected:
	void paintEvent(QPaintEvent *) override {
		QPainter(this).drawText(rect(), Qt::AlignTop, QStringLiteral("FILMTEXT"));
	}
};

class QOpenGLWidget : public QWidget {
	Q_OBJECT
public:
	using QWidget::QWidget;
};
