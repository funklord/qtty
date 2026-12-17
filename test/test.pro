# qtty-tests -- one binary aggregating every suite_*.cpp. `make test` at the
# top level builds and runs it; CONFIG testcase also wires it to qmake's own
# `make check`.
include(../qtty.pri)

TEMPLATE = app
TARGET = qtty-tests
CONFIG += console testcase
CONFIG -= app_bundle
QT += widgets
# -lutil for openpty(). The backend's startup query, its raw-mode setup and
# its SIGWINCH path all require stdin and stdout to be an actual terminal, so
# the suite makes one rather than leaving those paths uncovered.
LIBS += -L$$QTTY_LIB_DIR -lqtty -lutil
PRE_TARGETDEPS += $$QTTY_LIB

# The fixtures under test/snapshot/ are read from the source tree, which the
# binary cannot find on its own once the build moved out of it.
DEFINES += QTTY_SOURCE_DIR=\\\"$$QTTY_ROOT\\\"

# NullBackend is the section 9 harness backend and lives in src/ rather than
# in the public headers, the same way tool/replay reaches AnsiBackend.
INCLUDEPATH += $$QTTY_ROOT
DEPENDPATH += $$QTTY_ROOT

# THE PROJECT'S OWN EXAMPLE, built into the suite so that the reports
# doc/keyboard-first.md tells applications to assert empty are asserted on
# the application this project ships. It caught one the day it was wired:
# the chat list was named by focus_invisible(), because a custom delegate
# that paints its own rows draws no panel and the panel is where the focus
# mark lives. A guide whose own example fails it is a guide nobody has run.
INCLUDEPATH += $$QTTY_ROOT/example/chat
DEPENDPATH += $$QTTY_ROOT/example/chat
HEADERS += $$QTTY_ROOT/example/chat/chat.h

# One reader for the guide's markdown tables, shared by the suites that
# bind them. Listed here rather than left implicit because it is not
# beside a source that includes it by accident: three suites do, and a
# second copy would be a second chance for two gates to disagree about
# what a row is.
HEADERS += page_table.h logged.h out_of_reach.h

SOURCES += main.cpp \
           suite_cells.cpp \
           suite_theme.cpp \
           suite_render.cpp \
           suite_grid.cpp \
           suite_placements.cpp \
           suite_loops.cpp \
           suite_router.cpp \
           suite_widgets.cpp \
           suite_graphics.cpp \
           suite_runtime.cpp \
           suite_backend.cpp \
           suite_budget.cpp
