QT = core
CONFIG += console c++17
CONFIG -= app_bundle
TARGET = beam-poll-wake-test
INCLUDEPATH += ../../app
SOURCES += poll_wake.cpp
HEADERS += ../../app/backend/beampollwake.h
QMAKE_CXXFLAGS += -utf-8
