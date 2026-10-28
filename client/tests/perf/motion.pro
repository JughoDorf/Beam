QT = core gui widgets
CONFIG += console c++17
CONFIG -= app_bundle
TARGET = beam-network-motion
SOURCES += motion.cpp
win32:LIBS += -luser32
