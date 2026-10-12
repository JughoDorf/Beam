QT = core network
CONFIG += console c++17
CONFIG -= app_bundle
TEMPLATE = app
TARGET = easytier-client-policy
SOURCES += easytier.cpp ../../app/backend/beameasytier.cpp
HEADERS += ../../app/backend/beameasytier.h
win32:LIBS += -lbcrypt -ladvapi32 -lshell32 -lwinhttp -lws2_32
