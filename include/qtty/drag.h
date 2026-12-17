// qtty/drag.h -- drag and drop, driven by qtty rather than by a platform.
//
// Qt splits drag and drop in two. The WIDGET half -- dragEnterEvent,
// dragMoveEvent, dropEvent, the mime data, the accepted actions -- is
// ordinary Qt code and works here untouched: measured, a hand-delivered
// QDragEnterEvent and QDropEvent reach a target and it reads the payload.
// The PLATFORM half is what carries the pointer around while the drag is up,
// and qtty's offscreen platform has none, so QDrag::exec() returns
// Qt::IgnoreAction in under a millisecond and no target ever hears anything.
//
// That leaves the pointer, and the pointer is qtty's: InputRouter already
// owns every mouse event in the program because there is no platform to own
// them. So the missing half is one this library can supply, and exec_drag()
// is it.
//
// An application calls exec_drag(drag, actions) where it would have called
// drag->exec(actions) -- or includes qtty/qdrag_exec.h in one of its sources
// and changes no call, which is also what makes the drags Qt's item views
// start by themselves work. QDrag::exec() is not virtual and returns before
// anything can be filtered, so a library that keeps to its own names can do
// no more than offer the two.
#pragma once
#include <QtGlobal>
#include <QPoint>

class QDrag;
class QObject;
class QWidget;
class QMimeData;

namespace Qtty {

// Runs a drag until the button is released or it is cancelled, delivering
// the enter, move, leave and drop events to whatever the pointer is over.
// Returns the action the target accepted, or Qt::IgnoreAction.
//
// `drag` is consumed exactly as QDrag::exec() consumes it: it is deleted
// when the drag finishes, so a caller must not touch it afterwards.
Qt::DropAction exec_drag(QDrag *drag,
                         Qt::DropActions supported = Qt::CopyAction,
                         Qt::DropAction preferred = Qt::IgnoreAction);

// True while exec_drag() is running. InputRouter asks, because a mouse move
// during a drag is a drag move and not a hover, and the release is a drop
// and not a click.
bool drag_active();

// The widget the running drag was started by, as QDrag::source() has it, and
// nullptr when there is none. QDropEvent::source() cannot say: Qt asks its own
// drag manager, which knows of no drag. qtty/qdrag_exec.h makes it answer.
QObject *drag_source();

// The router's side of it. Not application API: these are how the mouse
// reaches a drag, and they do nothing when no drag is up.
void drag_move_to(QWidget *under, const QPoint &local, const QPoint &screen);
void drag_drop_at(QWidget *under, const QPoint &local, const QPoint &screen);
void drag_cancel();

} // namespace Qtty
