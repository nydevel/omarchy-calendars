# The calendar backend: one command-line binary the bar widget runs.
#   qmake6 && make
TEMPLATE = app
TARGET = omarchy-calendars
include(src/core.pri)
SOURCES += src/main.cpp
