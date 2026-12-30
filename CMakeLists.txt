cmake_minimum_required(VERSION 3.24)

project(mediatap-live-suite VERSION 0.3.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTOUIC ON)
set(CMAKE_AUTORCC ON)

find_package(libobs REQUIRED)
find_package(obs-frontend-api REQUIRED)
find_package(Qt6 REQUIRED COMPONENTS Core Widgets)

add_library(mediatap-live-suite MODULE
    src/plugin-main.cpp
    src/plugin-support.hpp
    src/plugin-support.cpp
    src/dock-widget.hpp
    src/dock-widget.cpp
    src/modules/ai-clip-mixer.hpp
    src/modules/ai-clip-mixer.cpp
    src/modules/scene-playout.cpp
)

target_include_directories(mediatap-live-suite
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_link_libraries(mediatap-live-suite
    PRIVATE
        OBS::libobs
        OBS::obs-frontend-api
        Qt6::Core
        Qt6::Widgets
        $<$<BOOL:${WIN32}>:ole32>
        $<$<BOOL:${WIN32}>:shell32>
        $<$<BOOL:${WIN32}>:propsys>
)

target_compile_definitions(mediatap-live-suite
    PRIVATE
        PLUGIN_NAME="${PROJECT_NAME}"
        PLUGIN_VERSION="${PROJECT_VERSION}"
)

if(MSVC)
    target_compile_options(mediatap-live-suite PRIVATE /utf-8 /W4)
else()
    target_compile_options(mediatap-live-suite PRIVATE -Wall -Wextra)
endif()

set_target_properties(mediatap-live-suite PROPERTIES
    PREFIX ""
    OUTPUT_NAME "${PROJECT_NAME}"
)

# Copy data/ alongside the built plugin binary
add_custom_command(TARGET mediatap-live-suite POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        "${CMAKE_CURRENT_SOURCE_DIR}/data"
        "$<TARGET_FILE_DIR:mediatap-live-suite>/data"
    COMMENT "Copying plugin data/ directory to output folder"
)

# Install plugin binary and data directory
if(WIN32)
    install(TARGETS mediatap-live-suite
        RUNTIME DESTINATION "obs-plugins/64bit"
        LIBRARY DESTINATION "obs-plugins/64bit"
    )
    install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/data/"
        DESTINATION "data/obs-plugins/${PROJECT_NAME}"
    )
endif()

option(MEDIATAP_BUILD_SMOKE_TEST "Build the Windows OBS scene playout smoke test" OFF)
if(WIN32 AND MEDIATAP_BUILD_SMOKE_TEST)
    add_executable(mediatap-scene-smoke tests/scene-playout-smoke.cpp)
    target_link_libraries(mediatap-scene-smoke PRIVATE OBS::libobs OBS::obs-frontend-api Qt6::Core)
    target_compile_definitions(mediatap-scene-smoke PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    if(MSVC)
        target_compile_options(mediatap-scene-smoke PRIVATE /utf-8)
    endif()
endif()
