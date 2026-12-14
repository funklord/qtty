# example/raster -- a RasterWidget showing an emulator-like screen, steered
# with KeyboardState; the same program on a desktop and on a terminal.
include(../../qtty.pri)

TEMPLATE = app
TARGET = raster
CONFIG += console
CONFIG -= app_bundle
QT += widgets
LIBS += -L$$QTTY_LIB_DIR -lqtty
PRE_TARGETDEPS += $$QTTY_LIB
SOURCES += main.cpp
