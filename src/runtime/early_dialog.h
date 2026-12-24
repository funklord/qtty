// src/runtime/early_dialog.h -- dialogs run outside Qtty::exec().
//
// INTERNAL. application.cpp has what it is for; this is here for setup() and
// for the suite, which has no terminal to give a dialog.
#pragma once
#include <functional>
#include <memory>
#include "qtty/backend.h"

class QApplication;
class QWidget;

namespace Qtty {

// The terminal such a dialog gets, or none where it must not have one.
extern std::function<std::unique_ptr<ITerminalBackend>()> early_backend;

void install_early_dialogs(QApplication &app);

// And what else setup() makes of the offscreen platform: see there.
void fill_empty_clipboard();

// input_router.cpp's: a window that opens is drawn here and nowhere else.
void stamp_offscreen(QWidget *w);

// compositor.cpp's: a window that opens is next in the strip.
void window_opened(QWidget *w);

} // namespace Qtty
