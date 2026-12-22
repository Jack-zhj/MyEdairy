QT += core gui widgets printsupport
TARGET = test_doc
TEMPLATE = app
CONFIG += c++11 console release
SOURCES += test_doc.cpp ../src/docimport.cpp ../src/pdfimport.cpp ../src/docexport.cpp ../src/images.cpp ../src/htmlstore.cpp ../src/markdown.cpp ../src/crypto.cpp ../src/vault.cpp ../src/treemodel.cpp
HEADERS += ../src/docimport.h ../src/pdfimport.h ../src/docexport.h ../src/images.h ../src/htmlstore.h ../src/markdown.h ../src/crypto.h ../src/vault.h ../src/treemodel.h
LIBS += -lbcrypt -lz
