QT += core gui widgets printsupport
TARGET = test_formats
TEMPLATE = app
CONFIG += c++11 console release
CONFIG -= debug
SRC = ../src
SOURCES += test_formats.cpp \
    $$SRC/docimport.cpp $$SRC/pdfimport.cpp $$SRC/docexport.cpp \
    $$SRC/images.cpp $$SRC/htmlstore.cpp $$SRC/markdown.cpp \
    $$SRC/crypto.cpp $$SRC/vault.cpp $$SRC/treemodel.cpp
HEADERS += ../src/docimport.h ../src/pdfimport.h ../src/docexport.h \
    ../src/images.h ../src/htmlstore.h ../src/markdown.h \
    ../src/crypto.h ../src/vault.h ../src/treemodel.h
LIBS += -lbcrypt -lz
