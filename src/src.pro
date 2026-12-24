# libqtty -- the static library. Everything else in the tree links this.
include(../qtty.pri)

TEMPLATE = lib
TARGET = qtty
CONFIG += staticlib
QT += widgets dbus
DESTDIR = $$QTTY_LIB_DIR

HEADERS += \
    ../include/qtty/qtty.h \
    ../include/qtty/version.h \
    ../include/qtty/color.h \
    ../include/qtty/cell.h \
    ../include/qtty/theme.h \
    ../include/qtty/backend.h \
    ../include/qtty/grid.h \
    ../include/qtty/paint.h \
    ../include/qtty/delegate.h \
    ../include/qtty/runtime.h \
    ../include/qtty/application.h \
    ../include/qtty/testing.h \
    ../include/qtty/graphics.h \
    ../include/qtty/overlay.h \
    ../include/qtty/tray.h \
    ../include/qtty/drag.h \
    ../include/qtty/qdrag_exec.h \
    ../include/qtty/qapplication_beep.h \
    ../include/qtty/qapplication_state.h \
    ../include/qtty/qwidget_setstyle.h \
    ../include/qtty/qpainter_drawglyphrun.h \
    ../include/qtty/unmodified.h \
    ../include/qtty/qsystemtrayicon_show.h \
    ../include/qtty/windows.h \
    ../include/qtty/raster_widget.h \
    ../include/qtty/keyboard.h \
    ../include/qtty/audio.h \
    ../include/qtty/notify.h \
    backend/ansi/key_codes.h \
    qt_compat.h \
    standard_icons.h \
    window_title.h \
    runtime/hover.h \
    runtime/input_state.h \
    runtime/stand_down.h \
    runtime/effects.h \
    core/bidi.h \
    core/wide_table.h \
    core/terminal_font.h \
    backend/ansi/ansi_backend.h \
    runtime/frame_request.h \
    render/placement_cut.h \
    backend/ansi/shared_pixels.h \
    backend/ansi/term_caps.h \
    backend/ansi/scroll_settle.h \
    backend/ansi/held_terminal.h \
    backend/ansi/held_output.h \
    graphics/kitty_diacritics.h \
    graphics/sixel_rows.h \
    render/content_hash.h \
    render/root_paint.h \

SOURCES += \
    core/bidi.cpp \
    core/cell_buffer.cpp \
    core/color.cpp \
    core/theme.cpp \
    grid/grid_style.cpp \
    render/glyph_run.cpp \
    render/cell_paint.cpp \
    widget/cell_item_delegate.cpp \
    widget/raster_widget.cpp \
    runtime/input_router.cpp \
    runtime/keyboard_state.cpp \
    runtime/effects.cpp \
    runtime/compositor.cpp \
    runtime/application.cpp \
    runtime/tray.cpp \
    runtime/drag.cpp \
    graphics/graphics.cpp \
    graphics/overlay.cpp \
    backend/ansi/held_output.cpp \
    backend/ansi/ansi_backend.cpp \
    backend/ansi/term_caps.cpp \
    backend/ansi/shared_pixels.cpp
