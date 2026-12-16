// src/graphics/overlay.cpp -- Overlay registry + GUI twin (section 5.7).
#include "../runtime/frame_request.h"
#include "qtty/overlay.h"
#include <QLoggingCategory>
#include "qtty/grid.h"
#include "qtty/application.h"
#include <QtWidgets>
#include <algorithm>

// What an overlay was asked to do and could not.
namespace {
Q_LOGGING_CATEGORY(lc_overlay, "qtty.graphics.overlay", QtInfoMsg)
}

namespace Qtty {

static QVector<Overlay *> &registry() {
	static QVector<Overlay *> r;
	return r;
}

namespace {
class TwinWidget : public QWidget {           // GUI-mode rendering
public:
	QImage img;
	void paintEvent(QPaintEvent *) override {
		QPainter p(this);
		p.drawImage(rect(), img);
	}
};
} // namespace

Overlay::Overlay(QObject *parent) : QObject(parent) { registry().append(this); }

Overlay::~Overlay() {
	registry().removeAll(this);
	delete gui_twin_;
	request_frames();
}

// BOTH SETTERS DROP THE CACHE, which is belt and braces beside the key and
// deliberately so: cacheKey() is a property of a QImage's data, and an image
// mutated in place through a shared handle is the case a key alone would
// miss. Dropping it here costs one assignment on a call an application makes
// rarely. 8.598.
void Overlay::set_image(const QImage &rgba) {
	img_ = rgba;
	faded_ = QImage();
	sync_gui_twin();
}
// The sentinel for "the whole terminal" is a DEFAULT-CONSTRUCTED rect, not
// any empty one. It used to be QRectF::isNull(), which ignores position, so
// an application whose arithmetic produced 0x0 at (5,5) got a sheet over the
// entire terminal, while the same arithmetic producing 8x0 got silence --
// one pixel apart, and neither saying anything. Passing QRectF() still means
// the whole terminal, because that is how a caller resets it and is what the
// header has always documented.
//
// The empty-but-positioned case draws nothing, which is the honest reading,
// and says so once. qtty installs a message handler that keeps a warning off
// the drawn frame, so this is safe to emit from a library.
void Overlay::set_rect(const QRectF &cell_rect) {
	rect_ = cell_rect;
	whole_ = cell_rect == QRectF();
	if (!whole_ && cell_rect.isEmpty())
		qCWarning(lc_overlay, "qtty: overlay rect %gx%g at (%g,%g) is empty, so nothing "
		         "will be drawn", cell_rect.width(), cell_rect.height(),
		         cell_rect.x(), cell_rect.y());
	sync_gui_twin();
}
void Overlay::set_opacity(qreal o) {
	opacity_ = qBound(0.0, o, 1.0);
	// AND THIS IS WHAT KEEPS image()'s CACHE HONEST, said here because this
	// is where it is decided. The cache is also keyed on the opacity, which
	// reads over there as though the key were doing the work -- it is
	// belt-and-braces over this line, and 8.772 is the measurement: breaking
	// the key's opacity clause changes nothing observable, because this
	// clear has already happened. Nothing else writes opacity_.
	faded_ = QImage();
	sync_gui_twin();
}
// SYNCS, which it did not until 2026-10-28. 8.47 recorded that four of the
// five mutators call sync_gui_twin() and this one does not, and that it was
// "right not to, because the twin never reads z_" -- true while the twin
// ignored z, and the holder has since settled that it should not. Setting z
// is now the one mutator whose whole effect is an ordering, so it is the one
// that most needs the restack. 8.623.
void Overlay::set_z(int z) {
	if (z_ == z) return;              // no restack for a write that changes nothing
	z_ = z;
	sync_gui_twin();
}
void Overlay::show() { visible_ = true; sync_gui_twin(); }
void Overlay::hide() { visible_ = false; sync_gui_twin(); }

QImage Overlay::image() const {
	if (opacity_ >= 1.0) return img_;
	// Remembered rather than re-derived: see the members in overlay.h for
	// what this cost per frame. The key is the image's identity and the
	// opacity -- and the opacity half is a second line of defence rather
	// than the first, since set_opacity() clears this cache itself. Said
	// both ways round because a reader who removes one needs to know the
	// other exists: 8.598 added the cache, 8.772 measured which half holds
	// it up.
	if (!faded_.isNull() && faded_key_ == img_.cacheKey()
	    && faded_opacity_ == opacity_)
		return faded_;
	QImage out = img_.convertToFormat(QImage::Format_ARGB32_Premultiplied);
	QPainter p(&out);
	p.setCompositionMode(QPainter::CompositionMode_DestinationIn);
	p.fillRect(out.rect(), QColor(0, 0, 0, int(opacity_ * 255)));
	p.end();
	faded_ = out;
	faded_key_ = img_.cacheKey();
	faded_opacity_ = opacity_;
	return faded_;
}

QVector<Overlay *> Overlay::visible_overlays() {
	QVector<Overlay *> out;
	for (Overlay *o : registry())
		if (o->isVisible() && !o->image().isNull()) out.append(o);
	// STABLE, so equal z keeps registry order -- which is creation order,
	// and is what `cell.h` already says equal z means for a placement:
	// "equal z keeps the order the painter produced them in". std::sort
	// gives no such guarantee, which was invisible while the only consumer
	// was the compositor painting them bottom-to-top in one pass. The GUI
	// twin restack raises real windows, so an unspecified order among equal
	// z is a stack that may reshuffle on any sync for no reason the
	// application can see. 8.623.
	std::stable_sort(out.begin(), out.end(),
	                 [](Overlay *a, Overlay *b) { return a->z() < b->z(); });
	return out;
}

void Overlay::sync_gui_twin() {
	if (is_tui_active()) {                       // runtime composites in TUI mode
		request_frames();
		return;
	}
	if (!visible_ || img_.isNull()) {
		if (gui_twin_) gui_twin_->hide();
		return;
	}
	auto *tw = static_cast<TwinWidget *>(gui_twin_);
	if (!tw) {
		tw = new TwinWidget;
		// Named so GridGuard can let it past. It is a top-level widget qtty
		// builds for the GUI path and sizes in PIXELS deliberately -- the
		// grid does not govern it -- and the application never constructs it
		// and cannot size it, which is exactly the guard's own test for what
		// it must not report.
		tw->setObjectName(QStringLiteral("qtty_overlay_twin"));
		tw->setWindowFlags(Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint
		                   | Qt::Tool | Qt::WindowTransparentForInput);
		tw->setAttribute(Qt::WA_TranslucentBackground);
		gui_twin_ = tw;
	}
	tw->img = image();
	QWidget *base = QApplication::activeWindow();
	if (!base) {
		const auto tls = QApplication::topLevelWidgets();
		for (QWidget *w : tls) if (w->isVisible()) { base = w; break; }
	}
	if (base) {
		const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
		QRect target = whole_
		    ? base->geometry()
		    : QRect(base->geometry().topLeft()
		                + QPoint(int(rect_.x() * cw), int(rect_.y() * ch)),
		            QSize(int(rect_.width() * cw), int(rect_.height() * ch)));
		tw->setGeometry(target);
	}
	tw->show();
	// AFTER show(), because showing a window puts it on top of the stack:
	// restacking first and then showing would undo the ordering for the one
	// overlay that had just changed, which is every call that gets here.
	restack_gui_twins();
}

void Overlay::restack_gui_twins() {
	// Ascending z, so the highest z is raised LAST and ends up on top.
	// visible_overlays() is already in that order and is stable, so this is
	// deterministic for equal z rather than merely usually right.
	//
	// raise() and not lower(): the twins are WindowStaysOnTopHint Qt::Tool
	// windows, so the set being ordered is the set of twins plus whatever
	// else is on top, and raising each in turn leaves them in z order above
	// the application's own windows rather than interleaved with them.
	//
	// Measured on the offscreen platform this is a no-op and says so --
	// "This plugin does not support raise()" -- which is why the check that
	// defends it is in `make test-overlay-z` under Xvfb rather than in the
	// suite the gate runs. 8.622 has the method, 8.623 the result.
	for (Overlay *o : visible_overlays())
		if (o->gui_twin_) o->gui_twin_->raise();
}

} // namespace Qtty
