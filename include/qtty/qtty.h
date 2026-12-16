// qtty/qtty.h -- umbrella header.
// Contract (section 10.1): everything lives in namespace Qtty; no public macros;
// string identifiers are prefixed ("qtty.*", "org.qtty.*"). In GUI mode the
// library is inert unless setup()/exec() are called.
#pragma once
#include "color.h"
#include "cell.h"
#include "theme.h"
#include "backend.h"
#include "null_backend.h"
#include "grid.h"
#include "paint.h"
#include "graphics.h"
#include "overlay.h"
#include "runtime.h"
#include "application.h"
#include "testing.h"
#include "tray.h"
#include "drag.h"
#include "delegate.h"
#include "windows.h"
#include "raster_widget.h"
#include "keyboard.h"
#include "audio.h"
#include "notify.h"
#include "version.h"
