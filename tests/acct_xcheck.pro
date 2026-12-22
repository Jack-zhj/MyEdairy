QT += core
TARGET = acct_xcheck
TEMPLATE = app
CONFIG += c++11 console release
SOURCES += acct_xcheck.cpp ../src/crypto.cpp ../src/vault.cpp
HEADERS += ../src/crypto.h ../src/vault.h
LIBS += -lbcrypt
