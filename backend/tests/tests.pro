# Backend unit tests:  qmake6 && make && ./tst_backend
TEMPLATE = app
TARGET = tst_backend

CONFIG += testcase
include(../src/core.pri)
QT += testlib
SOURCES += tst_backend.cpp
DEFINES += FIXTURES=\\\"$$PWD/fixtures\\\"
