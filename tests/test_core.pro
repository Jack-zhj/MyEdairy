QT += core gui widgets
TARGET = test_core
TEMPLATE = app
CONFIG += c++11 console release

SOURCES += \
    test_core.cpp \
    ../src/crypto.cpp \
    ../src/vault.cpp \
    ../src/htmlstore.cpp \
    ../src/treemodel.cpp \
    ../src/theme.cpp \
    ../src/images.cpp \
    ../src/markdown.cpp

HEADERS += \
    ../src/crypto.h \
    ../src/vault.h \
    ../src/htmlstore.h \
    ../src/treemodel.h \
    ../src/theme.h \
    ../src/images.h \
    ../src/markdown.h

LIBS += -lbcrypt -lz
