QT = core gui svg
CONFIG += console c++17
CONFIG -= app_bundle
TARGET = beam-bar-performance-test
CLIENT = $$clean_path($$PWD/../..)
isEmpty(BASELINE_DIR): error("Pass BASELINE_DIR containing renamed beambar sources from e068dbc9")
INCLUDEPATH += $$CLIENT/app $$BASELINE_DIR $$CLIENT/libs/windows/include/x64 $$CLIENT/libs/windows/include/x64/SDL2
SOURCES += bar_performance.cpp $$CLIENT/app/streaming/beambar.cpp $$BASELINE_DIR/baseline_beambar.cpp
LIBS += -L$$CLIENT/libs/windows/lib/x64 -lSDL2 -lSDL2_ttf
RESOURCES += ../overlay/overlay_test.qrc
QMAKE_CXXFLAGS += -utf-8
