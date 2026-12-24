// qtty/unmodified.h -- what of Qt's works on a terminal only where the program
// lets qtty define it, all of it at once: drags, the tray icon and its
// messages, the bell, text drawn by its glyphs, the size of the screen, the
// fixed font, and what Qt says about the focus, the active window and what is
// held down.
//
// Include it in ONE source file of the program, the one with main() say, and
// change no call anywhere. Each of them may be included by itself
// instead, and says what it defines and when it does nothing.
#pragma once
#include "qtty/qapplication_beep.h"
#include "qtty/qapplication_state.h"
#include "qtty/qdrag_exec.h"
#include "qtty/qfontdatabase_systemfont.h"
#include "qtty/qscreen_geometry.h"
#include "qtty/qwidget_setstyle.h"
#include "qtty/qpainter_drawglyphrun.h"
#include "qtty/qsystemtrayicon_show.h"
