QT += core gui widgets network printsupport
TARGET = NotepadCpp
TEMPLATE = app
CONFIG += c++11 release
CONFIG -= debug
DEFINES += QT_DEPRECATED_WARNINGS

SOURCES += \
    src/main.cpp \
    src/crypto.cpp \
    src/vault.cpp \
    src/htmlstore.cpp \
    src/treemodel.cpp \
    src/theme.cpp \
    src/images.cpp \
    src/markdown.cpp \
    src/docimport.cpp \
    src/pdfimport.cpp \
    src/docexport.cpp \
    src/widgets.cpp \
    src/authdialog.cpp \
    src/mainwindow.cpp \
    src/mainwindow_editor.cpp \
    src/mainwindow_actions.cpp \
    src/mainwindow_tools.cpp

HEADERS += \
    src/crypto.h \
    src/vault.h \
    src/htmlstore.h \
    src/treemodel.h \
    src/theme.h \
    src/images.h \
    src/markdown.h \
    src/docimport.h \
    src/pdfimport.h \
    src/docexport.h \
    src/widgets.h \
    src/authdialog.h \
    src/mainwindow.h \
    src/version.h

RC_FILE = res/app.rc
LIBS += -lbcrypt -lz
