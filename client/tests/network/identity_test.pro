QT = core network
CONFIG += console c++17
CONFIG -= app_bundle
TARGET = beam-identity-test
CLIENT = $$clean_path($$PWD/../..)
INCLUDEPATH += $$CLIENT/app
SOURCES += identity_test.cpp $$CLIENT/app/backend/nvaddress.cpp
QMAKE_CXXFLAGS += -utf-8
