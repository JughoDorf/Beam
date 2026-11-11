QT = core gui network
CONFIG += console c++17
CONFIG -= app_bundle
TARGET = beam-feedback-worker-test
CLIENT = $$clean_path($$PWD/../..)
INCLUDEPATH += $$CLIENT/app $$CLIENT/moonlight-common-c/moonlight-common-c/src $$CLIENT/libs/windows/include $$CLIENT/libs/windows/include/x64 $$CLIENT/libs/windows/include/x64/SDL2
SOURCES += feedback_worker.cpp $$CLIENT/app/streaming/beamnetworkfeedback.cpp $$CLIENT/app/backend/nvaddress.cpp
HEADERS += $$CLIENT/app/backend/nvhttp.h
QMAKE_CXXFLAGS += -utf-8
BEAM_RUST_NETWORK_TARGET_DIR = $$(BEAM_RUST_NETWORK_TARGET_DIR)
!isEmpty(BEAM_RUST_NETWORK_TARGET_DIR): include(../../../common/rust-network/beam_netcore.pri)
