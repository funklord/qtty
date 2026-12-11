include(../../qtty.pri)

TEMPLATE = app
TARGET = qtty-replay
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
# --ansi drives the real AnsiBackend, which lives inside the library rather
# than in a public header, so the source root is on the include path too.
INCLUDEPATH += $$QTTY_ROOT
DEPENDPATH += $$QTTY_ROOT
HEADERS += ../designer_file.h
SOURCES += main.cpp
