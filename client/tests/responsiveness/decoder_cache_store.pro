QT = core
CONFIG += console c++17
CONFIG -= app_bundle
TARGET = beam-decoder-cache-store-test
SOURCES += decoder_cache_store.cpp ../../app/streaming/beamdecodercachestore.cpp
HEADERS += ../../app/streaming/beamdecodercachestore.h ../../app/streaming/beamwindowpolicy.h
win32:LIBS += -ldxgi -lole32 -luuid
QMAKE_CXXFLAGS += -utf-8
