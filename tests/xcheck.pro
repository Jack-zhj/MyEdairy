QT += core
QT -= gui
TARGET = xcheck
TEMPLATE = app
CONFIG += c++11 console release
SOURCES += xcheck.cpp ../src/vault.cpp ../src/crypto.cpp
HEADERS += ../src/vault.h ../src/crypto.h
LIBS += -lbcrypt
