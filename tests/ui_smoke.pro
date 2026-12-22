QT += core gui widgets printsupport testlib
TARGET = ui_smoke
TEMPLATE = app
CONFIG += c++11 console release
CONFIG -= debug
SRC = ../src
SOURCES += ui_smoke.cpp \
    $$SRC/crypto.cpp $$SRC/vault.cpp $$SRC/htmlstore.cpp $$SRC/treemodel.cpp \
    $$SRC/theme.cpp $$SRC/images.cpp $$SRC/markdown.cpp $$SRC/docimport.cpp $$SRC/pdfimport.cpp $$SRC/docexport.cpp \
    $$SRC/widgets.cpp $$SRC/authdialog.cpp $$SRC/mainwindow.cpp \
    $$SRC/mainwindow_editor.cpp $$SRC/mainwindow_actions.cpp $$SRC/mainwindow_tools.cpp
HEADERS += ../src/crypto.h ../src/vault.h ../src/htmlstore.h ../src/treemodel.h \
    ../src/theme.h ../src/images.h ../src/markdown.h ../src/docimport.h ../src/pdfimport.h ../src/docexport.h \
    ../src/widgets.h ../src/authdialog.h ../src/mainwindow.h ../src/version.h
LIBS += -lbcrypt -lz
