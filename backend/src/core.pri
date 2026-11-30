# Sources shared by the backend binary and the tests.
QT = core network dbus
CONFIG += c++20 warn_on
CONFIG -= app_bundle
QMAKE_CXXFLAGS += -Wextra -Wno-unused-parameter
DEFINES += QT_NO_CAST_FROM_BYTEARRAY QT_NO_URL_CAST_FROM_STRING

INCLUDEPATH += $$PWD

HEADERS += \
    $$PWD/Common.h \
    $$PWD/Engine.h \
    $$PWD/Http.h \
    $$PWD/Model.h \
    $$PWD/Notifier.h \
    $$PWD/OAuth2.h \
    $$PWD/Paths.h \
    $$PWD/SecretStore.h \
    $$PWD/Store.h \
    $$PWD/providers/GoogleClient.h \
    $$PWD/providers/GoogleProvider.h \
    $$PWD/providers/Provider.h

SOURCES += \
    $$PWD/Engine.cpp \
    $$PWD/Http.cpp \
    $$PWD/Model.cpp \
    $$PWD/Notifier.cpp \
    $$PWD/OAuth2.cpp \
    $$PWD/Paths.cpp \
    $$PWD/SecretStore.cpp \
    $$PWD/Store.cpp \
    $$PWD/providers/GoogleProvider.cpp
