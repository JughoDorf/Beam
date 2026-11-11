cmake_minimum_required(VERSION 3.20)
project(BeamRustNetworkTests LANGUAGES CXX)

enable_testing()
include(../BeamRustNetwork.cmake)
set(REPOSITORY "${CMAKE_CURRENT_SOURCE_DIR}/../../..")

function(add_network_test name source)
    add_executable(${name} "${source}")
    target_compile_features(${name} PRIVATE cxx_std_20)
    target_include_directories(${name} PRIVATE "${REPOSITORY}" "${REPOSITORY}/server")
    beam_link_rust_network(${name})
    add_test(NAME ${name} COMMAND ${name})
endfunction()

add_network_test(rust-network-parity parity.cpp)
foreach(name IN ITEMS network_adaptation network_quality_guard network_resilience encoded_rate)
    add_network_test(${name} "${REPOSITORY}/server/tests/windows/${name}.cpp")
endforeach()
