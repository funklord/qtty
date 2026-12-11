include(../../qtty.pri)

TEMPLATE = app
TARGET = qtty-inspect
CONFIG += console
CONFIG -= app_bundle
QT += widgets
# For a person's own .ui file; in Qt's tools package, so it may be absent.
qtHaveModule(uitools) {
    QT += uitools
    DEFINES += QTTY_UI_FILES
}
LIBS += -L$$QTTY_LIB_DIR -lqtty
PRE_TARGETDEPS += $$QTTY_LIB
HEADERS += ../designer_file.h
SOURCES += main.cpp
