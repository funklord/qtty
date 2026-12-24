// The platform half of drag and drop, supplied by qtty. See qtty/drag.h for
// why it has to be supplied at all.
#include "qtty/drag.h"

#include "qtty/application.h"
#include "qtty/grid.h"
#include <QAbstractItemView>
#include <QApplication>
#include <QDrag>
#include <QDragEnterEvent>
#include <QDragLeaveEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QEventLoop>
#include <QListView>
#include <QLoggingCategory>
#include <QMimeData>
#include <QPointer>
#include <QTreeView>
#include <QWidget>
#include <utility>

namespace Qtty {

namespace {

Q_LOGGING_CATEGORY(lc_drag, "qtty.input.drag", QtInfoMsg)

// One drag at a time, which is what a pointer can do. Kept in a file static
// rather than passed around because InputRouter has to reach it from a
// mouse event that knows nothing about the drag, and threading it through
// the router's signature would put drag and drop in the way of every click.
struct Live {
	// A QPointer, because THE NESTED LOOP RUNS THE APPLICATION AND THE
	// APPLICATION OWNS THIS QDrag.
	//
	// drag.h asks an application to call exec_drag(drag, actions) where it
	// would have called drag->exec(actions), so what arrives here is
	// whatever the application wrote for QDrag -- and the spelling in Qt's
	// own documentation is `new QDrag(this)` inside a mouse handler. That
	// makes the QDrag a CHILD OF THE SOURCE WIDGET, dying exactly when the
	// source widget does. exec_drag() then runs a nested event loop for as
	// long as the button is held, which is arbitrary application code, and
	// the sequence that kills the source from inside it is an ordinary
	// one: an item is dragged out of a panel, the drop handler takes it, and
	// the panel that is now empty closes itself -- or the dialog it was in is
	// dismissed. `delete panel` inside dropEvent() takes this QDrag with it.
	//
	// What the raw pointer cost is two things, and the second is the quiet
	// one. exec_drag() resumed after the loop at `drag->deleteLater()`,
	// which is a heap-use-after-free on the QDrag: the loud version, and the
	// one the sanitized suite aborts on. And `mime` below is the QMimeData
	// this QDrag OWNS and deletes, so every move delivered after the death
	// handed the target a payload that had been freed -- a target reads its
	// payload, that being what a target is for, and a QMimeData reallocated
	// where the old one stood answers text() with somebody else's string
	// while nothing crashes at all. That is the argument runtime.h makes
	// about win_ and grid_style.cpp makes about s_focus, met a third time.
	//
	// So a drag whose QDrag is gone is a drag that is OVER: drag_move_to()
	// and drag_drop_at() end it rather than merely refusing, because the
	// nested loop has nothing else left to quit it and a hang is worse than
	// either failure above -- it produces neither a PASS nor a FAIL.
	QPointer<QDrag> drag;
	// Valid exactly as long as `drag` is: QDrag::setMimeData() takes
	// ownership and ~QDrag deletes it, so the guard that ends a drag whose
	// QDrag has gone is what keeps this from being followed afterwards.
	const QMimeData *mime = nullptr;
	Qt::DropActions supported = Qt::IgnoreAction;
	Qt::DropAction preferred = Qt::IgnoreAction;   // what the source asked for
	Qt::DropAction accepted = Qt::IgnoreAction;    // what the target last took
	Qt::DropAction result = Qt::IgnoreAction;
	QPointer<QWidget> over;          // the widget the pointer is inside now
	bool over_accepts = false;       // and whether it took the last event
	QEventLoop *loop = nullptr;
	// Dropped or given up, and only its handlers are still running. The
	// pointer is nobody's then: a drop that asks "Move here, Copy here" does
	// it from a menu inside dropEvent(), and the menu's clicks went on being
	// moves of the drag, so that it could be answered by the keys alone.
	bool finished = false;
};

Live *g_live = nullptr;

// Whether this drag is still going on, after something that ran a handler of
// the application's. Compared before it is read: a handler may run a loop.
bool underway(const Live *live) { return g_live == live && !live->finished; }

// What a target is offered, by QPlatformDrag::defaultAction()'s rule: the keys
// held choose, Ctrl to copy, Shift to move and both or Alt to link, else it is
// what the source would rather have; and where the source does not allow that
// one, the first of copy, move and link that it does.
Qt::DropAction offered(const Live *live, Qt::KeyboardModifiers held) {
	Qt::DropAction action = live->preferred;
	const bool ctrl = held & Qt::ControlModifier, shift = held & Qt::ShiftModifier;
	if ((ctrl && shift) || (!ctrl && !shift && (held & Qt::AltModifier)))
		action = Qt::LinkAction;
	else if (ctrl)
		action = Qt::CopyAction;
	else if (shift)
		action = Qt::MoveAction;
	if (live->supported & action) return action;
	for (const Qt::DropAction other : {Qt::CopyAction, Qt::MoveAction, Qt::LinkAction})
		if (live->supported & other) return other;
	return Qt::IgnoreAction;
}

// An event that offers that. Its constructor asks Qt's platform for the action,
// which knows of no drag and says copy; what proposedAction() answers has no
// setter, and is open to a class made from it.
template <typename Event>
struct Offering : Event {
	template <typename... Rest>
	explicit Offering(Qt::DropAction action, Rest &&...rest)
	    : Event(std::forward<Rest>(rest)...) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
		this->m_defaultAction = this->m_dropAction = action;
#else
		this->default_action = this->drop_action = action;
#endif
	}
};

// The widget a drop should be offered to: the deepest one under the pointer
// that accepts drops. Qt walks up from the child on the desktop too -- a
// label inside a drop area is not itself a target, and the area is.
QWidget *drop_target(QWidget *under)
{
	for (QWidget *w = under; w; w = w->parentWidget())
		if (w->acceptDrops()) return w;
	return nullptr;
}

// WHERE A CELL POINTS BETWEEN TWO ROWS. A view puts a drop between two items
// when the pointer is in the few pixels along an item's edge, and the pointer
// here is a whole cell: in a list a row high it was always in the middle of
// an item, and no item could be put between two others.
//
// So a pointer on a row means beside it, on the far side from where the drag
// came: dragged down it goes after the row, up before it. In a tree that is
// in the branches, left of the item; on the item itself it means into it, as
// it does on a desktop. Not where a view replaces what it is dropped on.
QPoint between_rows(const QWidget *target, const QPoint &p) {
	const auto *view = qobject_cast<const QAbstractItemView *>(target->parentWidget());
	if (!view || view->viewport() != target || view->dragDropOverwriteMode())
		return p;
	const auto *tree = qobject_cast<const QTreeView *>(view);
	const auto *list = qobject_cast<const QListView *>(view);
	if (!tree && !(list && list->viewMode() == QListView::ListMode
	               && list->flow() == QListView::TopToBottom))
		return p;
	const QModelIndex at = view->indexAt(p);
	const QRect row = view->visualRect(at);
	if (!at.isValid() || row.height() >= 2 * GridMetrics::ch()) return p;
	const bool rtl = view->isRightToLeft();
	if (tree && (at.column() != 0 || (rtl ? p.x() <= row.right()
	                                      : p.x() >= row.left())))
		return p;
	const QModelIndex from = view->currentIndex();
	const bool down = view == g_live->drag->source() && from.isValid()
	    && view->visualRect(from).top() < row.top();
	// In the item's own columns: to Qt 5 a tree's indent is no part of it, and
	// what was dropped there went to the end of the tree.
	return QPoint(qBound(row.left(), p.x(), row.right()),
	              down ? row.bottom() : row.top());
}

} // namespace

bool drag_active() { return g_live && !g_live->finished; }

void drag_move_to(QWidget *under, const QPoint &local, const QPoint &screen)
{
	if (!drag_active()) return;
	Live *const live = g_live;
	// THE QDrag DIED WHILE THE DRAG WAS UP, which is a state this function
	// can be entered in: the previous move ran the application's
	// dragMoveEvent, and that handler is allowed to destroy the widget the
	// QDrag is parented to. Nothing tells this file when that happens, so it
	// has to ask -- and `mime` is the QDrag's own property, so asking here
	// is what keeps the events below from carrying a freed payload.
	//
	// Ending the drag rather than returning, for the reason `drag` in Live
	// records: a bare return would leave the nested loop in exec_drag() with
	// nothing to quit it.
	if (!g_live->drag) { drag_cancel(); return; }
	// Weakly, and the place in it worked out now: every handler below may
	// delete either widget.
	const QPointer<QWidget> target = drop_target(under);
	const QPoint at = target ? under->mapTo(target.data(), local) : QPoint();
	Q_UNUSED(screen);

	// Left one widget for another: the old one is told the drag has gone
	// before the new one is told it has arrived. Qt's own order, and a
	// target that highlights on enter and clears on leave depends on it --
	// the other way round leaves two widgets both looking like the drop
	// site.
	if (target != g_live->over) {
		if (const QPointer<QWidget> left = live->over) {
			live->over = nullptr;
			QDragLeaveEvent leave;
			QApplication::sendEvent(left, &leave);
			// Which may have ended the drag, or deleted the QDrag and the
			// payload the next event would carry.
			if (!underway(live)) return;
			if (!live->drag) { drag_cancel(); return; }
		}
		g_live->over = target;
		g_live->over_accepts = false;
		if (target) {
			// UNDER->mapTo(TARGET), not target->mapFrom(under), and the
			// two are not interchangeable. Qt's contract for
			// mapFrom(parent, pos) is that `parent` is a parent of the
			// CALLER -- and drop_target() walks UP from `under`, so
			// `target` is an ANCESTOR of `under` and the old call had the
			// pair inverted.
			//
			// It was a no-op for as long as nothing exercised it: when the
			// widget under the pointer IS the target, mapFrom(self, p)
			// returns p. The first fixture to drop on a LABEL INSIDE a
			// drop area took the other branch, and that is the case
			// drop_target exists for -- its own comment says so.
			//
			// Measured on a child at (10,20) with a local (5,5), which is
			// (15,25) in the parent: mapTo gives (15,25) on both versions,
			// while the inverted mapFrom gives (3,3) on Qt 6 -- with Qt's
			// own warning, "parent must be in parent hierarchy" -- and
			// SEGFAULTS on Qt 5, walking off the end of a parent chain
			// that never contains `under`. So the bug was a wrong drag
			// coordinate on one arm and a crash on the other. 8.629.
			const QPoint p = between_rows(target, at);
			const Qt::KeyboardModifiers held = held_modifiers();
			Offering<QDragEnterEvent> enter(
			    offered(live, held), p, live->supported, live->mime,
			    Qt::LeftButton, held);
			QApplication::sendEvent(target, &enter);
			if (!underway(live)) return;
			g_live->over_accepts = enter.isAccepted();
			if (g_live->over_accepts) g_live->accepted = enter.dropAction();
		}
		return;
	}

	if (!target) return;
	// The same inversion as above, and the same fix: see there. 8.629.
	const QPoint p = between_rows(target, at);
	const Qt::KeyboardModifiers held = held_modifiers();
	Offering<QDragMoveEvent> move(offered(live, held), p, live->supported,
	                              live->mime, Qt::LeftButton, held);
	// Accepted already where the last event was, as Qt sends it: "handling
	// DragEnter should suffice for the application". It did not here, and a
	// target with no dragMoveEvent of its own -- Qt's draggabletext -- was
	// told of every move and never given the drop.
	if (g_live->over_accepts) {
		move.setDropAction(g_live->accepted);
		move.accept();
	}
	QApplication::sendEvent(target, &move);
	if (!underway(live)) return;
	g_live->over_accepts = move.isAccepted();
	if (g_live->over_accepts) g_live->accepted = move.dropAction();
}

QObject *drag_source() { return g_live && g_live->drag ? g_live->drag->source() : nullptr; }

void drag_drop_at(QWidget *under, const QPoint &local, const QPoint &screen)
{
	if (!drag_active()) return;
	Live *const live = g_live;
	// Where in the target, before the move: its handler may delete the child
	// the pointer is on, as one that lays its contents out again does.
	const QWidget *const aim = drop_target(under);
	const QPoint at = aim ? under->mapTo(aim, local) : QPoint();
	// The move first, so a target that has never seen this position decides
	// on it before being asked to take a drop there. Without it a drop
	// straight after a press -- a click that never moved -- reaches a widget
	// that was never offered the drag at all.
	drag_move_to(under, local, screen);

	// AND THE SAME QUESTION AFTER IT, because the move above ran the
	// application's dragMoveEvent -- the last handler of the application's
	// that runs before the drop -- and it can destroy the widget the QDrag
	// is parented to just as a drop handler can. A check at the TOP of this
	// function cannot see that: it has already run. This is the one that
	// keeps the QDropEvent below from carrying a QMimeData the QDrag freed
	// on its way out. See drag_move_to(), and `drag` in Live.
	if (!underway(live)) return;
	if (!live->drag) { drag_cancel(); return; }

	const QPointer<QWidget> target = live->over;
	live->over = nullptr;
	live->finished = true;
	if (target && live->over_accepts) {
		// The third site of the inversion above, in the DROP rather than the
		// move -- so a drop on a child of the drop area carried the wrong
		// point on Qt 6 and crashed on Qt 5 exactly as a move did. 8.629.
		// What it is offered now, as Qt sends a drop, and not what it took on
		// the way: a key pressed since is the user's last word.
		const Qt::KeyboardModifiers held = held_modifiers();
		const Qt::DropAction action = offered(live, held);
		qCDebug(lc_drag, "dropped on a %s, offering action %d of %d",
		        target->metaObject()->className(), int(action),
		        int(live->supported));
		Offering<QDropEvent> drop(action, QPointF(between_rows(target, at)),
		                          live->supported, live->mime,
		                          Qt::LeftButton, held);
		QApplication::sendEvent(target, &drop);
		live->result = drop.isAccepted() ? drop.dropAction()
		                                 : Qt::IgnoreAction;
	} else {
		// Released over nothing that wants it. The target still hears a
		// leave, because it heard an enter.
		//
		// ON QT 5 THIS SEND IS DISCARDED, and it is not this file's to fix.
		// Measured 2026-10-29 with no qtty in the picture: a
		// QDragLeaveEvent through QApplication::sendEvent() reaches neither
		// the widget nor its event filters on Qt 5, while the widget's own
		// event() handles it -- so QApplication::notify() drops it, and
		// QWidget::event() being protected leaves no public route for an
		// arbitrary widget. The call stays because it is correct and works
		// on Qt 6; what it costs an application on Qt 5 is in 8.630.
		if (target) {
			QDragLeaveEvent leave;
			QApplication::sendEvent(target, &leave);
		}
		live->result = Qt::IgnoreAction;
	}
	if (live->loop) live->loop->quit();
}

void drag_cancel()
{
	if (!drag_active()) return;
	Live *const live = g_live;
	live->finished = true;
	live->result = Qt::IgnoreAction;
	if (const QPointer<QWidget> left = live->over) {
		live->over = nullptr;
		QDragLeaveEvent leave;
		QApplication::sendEvent(left, &leave);
	}
	if (live->loop) live->loop->quit();
}

Qt::DropAction exec_drag(QDrag *drag, Qt::DropActions supported,
                         Qt::DropAction preferred)
{
	if (!drag) return Qt::IgnoreAction;
	// A second drag while one is running is not a thing a pointer can do,
	// and answering it with a nested event loop would be worse than
	// refusing. The QDrag is still consumed, so a caller's ownership rule is
	// the same either way.
	// One that is only finishing is not running: a dialog opened by a drop may
	// have a drag of its own.
	if (drag_active()) { drag->deleteLater(); return Qt::IgnoreAction; }
	Live *const outer = g_live;

	Live live;
	live.drag = drag;
	live.mime = drag->mimeData();
	live.supported = supported;
	// QDrag::exec()'s order where the source does not say, which is not the
	// order of offered() above: it would rather move.
	live.preferred = preferred;
	for (const Qt::DropAction action : {Qt::MoveAction, Qt::CopyAction, Qt::LinkAction})
		if (live.preferred == Qt::IgnoreAction && (supported & action))
			live.preferred = action;
	QEventLoop loop;
	live.loop = &loop;
	g_live = &live;

	// The nested loop is what makes exec_drag() a drop-in for QDrag::exec():
	// the caller is inside a mouse press handler and expects not to return
	// until the drag is over. Input keeps arriving, so InputRouter goes on
	// running and its moves reach drag_move_to() above.
	loop.exec();

	g_live = outer;
	// QDrag::exec() deletes the QDrag, and the header says so, so a caller
	// porting from it must not be left holding one -- but only if it is
	// still there to delete. The loop above ran the application, and the
	// application owns this object: see `drag` in Live, which is why that
	// member is a QPointer and why this reads it rather than the argument.
	if (live.drag) live.drag->deleteLater();
	return live.result;
}

} // namespace Qtty
