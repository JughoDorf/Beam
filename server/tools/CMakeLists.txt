cmake_minimum_required(VERSION 3.20)

project(sunshine_tools)

include_directories(${CMAKE_SOURCE_DIR})

add_executable(dxgi-info dxgi.cpp)
set_target_properties(dxgi-info PROPERTIES CXX_STANDARD 23)
target_link_libraries(dxgi-info
        ${CMAKE_THREAD_LIBS_INIT}
        dxgi
        ${PLATFORM_LIBRARIES})
target_compile_options(dxgi-info PRIVATE ${SUNSHINE_COMPILE_OPTIONS})

add_executable(audio-info audio.cpp utils.cpp)
set_target_properties(audio-info PROPERTIES CXX_STANDARD 23)
target_link_libraries(audio-info
        ${Boost_LIBRARIES}
        ${CMAKE_THREAD_LIBS_INIT}
        ksuser
        ${PLATFORM_LIBRARIES})
target_compile_options(audio-info PRIVATE ${SUNSHINE_COMPILE_OPTIONS})

if(BEAM_RUST_HOST_TARGET_DIR)
    set(service_binary "${BEAM_RUST_HOST_TARGET_DIR}/x86_64-pc-windows-gnu/release/beam-service.exe")
    add_custom_command(
            OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/beam-service.exe"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${service_binary}" "${CMAKE_CURRENT_BINARY_DIR}/beam-service.exe"
            DEPENDS "${service_binary}"
            VERBATIM)
    add_custom_target(sunshinesvc ALL DEPENDS "${CMAKE_CURRENT_BINARY_DIR}/beam-service.exe")
    install(PROGRAMS "${CMAKE_CURRENT_BINARY_DIR}/beam-service.exe" DESTINATION "tools" COMPONENT application)
else()
    add_executable(sunshinesvc sunshinesvc.cpp)
    set_target_properties(sunshinesvc PROPERTIES CXX_STANDARD 23 OUTPUT_NAME "beam-service")
    target_link_libraries(sunshinesvc
            ${CMAKE_THREAD_LIBS_INIT}
            wtsapi32
            ${PLATFORM_LIBRARIES})
    target_compile_options(sunshinesvc PRIVATE ${SUNSHINE_COMPILE_OPTIONS})
    install(TARGETS sunshinesvc RUNTIME DESTINATION "tools" COMPONENT application)
endif()
