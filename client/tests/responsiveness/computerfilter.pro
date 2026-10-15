QT = core gui testlib
CONFIG += console c++17
CONFIG -= app_bundle
TARGET = beam-computer-filter-test
SOURCES += computerfilter.cpp
HEADERS += ../../app/gui/beamcomputerfilter.h
QMAKE_CXXFLAGS += -utf-8
