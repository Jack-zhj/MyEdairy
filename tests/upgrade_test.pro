QT += core gui widgets printsupport
TARGET = upgrade_test
TEMPLATE = app
CONFIG += c++11 console release
CONFIG -= debug
SRC = ../src
SOURCES += upgrade_test.cpp \
    $$SRC/crypto.cpp $$SRC/vault.cpp $$SRC/htmlstore.cpp $$SRC/treemodel.cpp \
    $$SRC/theme.cpp $$SRC/images.cpp $$SRC/markdown.cpp $$SRC/docimport.cpp $$SRC/pdfimport.cpp $$SRC/docexport.cpp \
    $$SRC/widgets.cpp $$SRC/authdialog.cpp $$SRC/mainwindow.cpp \
    $$SRC/mainwindow_editor.cpp $$SRC/mainwindow_actions.cpp $$SRC/mainwindow_tools.cpp
HEADERS += ../src/crypto.h ../src/vault.h ../src/htmlstore.h ../src/treemodel.h \
    ../src/theme.h ../src/images.h ../src/markdown.h ../src/docimport.h ../src/pdfimport.h ../src/docexport.h \
    ../src/widgets.h ../src/authdialog.h ../src/mainwindow.h
LIBS += -lbcrypt -lz
