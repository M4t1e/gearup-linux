cmake_minimum_required(VERSION 3.20)
project(gearup-linux VERSION 0.2.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(BUILD_GUI "Build native Qt6 desktop GUI (gearup-linux-gui)" ON)

find_package(OpenSSL REQUIRED)
find_package(ZLIB REQUIRED)
find_package(CURL REQUIRED)

add_library(gearup_core STATIC
    src/json.cpp
    src/crypto.cpp
    src/proto.cpp
    src/http_oauth.cpp
    src/control_client.cpp
    src/relay_session.cpp
    src/tunnel_daemon.cpp
)

target_include_directories(gearup_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(gearup_core PUBLIC OpenSSL::Crypto ZLIB::ZLIB CURL::libcurl)
target_compile_options(gearup_core PRIVATE -Wall -Wextra -Wpedantic)

add_executable(gearup-linux src/main.cpp)
target_link_libraries(gearup-linux PRIVATE gearup_core)
target_compile_options(gearup-linux PRIVATE -Wall -Wextra -Wpedantic)

if(BUILD_GUI)
    find_package(Qt6 COMPONENTS Widgets Network Svg QUIET)
    if(Qt6Widgets_FOUND AND Qt6Network_FOUND)
        find_package(Qt6 REQUIRED COMPONENTS LinguistTools)
        set(CMAKE_AUTOMOC ON)
        set(CMAKE_AUTORCC ON)
        add_library(gearup_ui STATIC
            src/gui/game_activity.cpp
            src/gui/steam.cpp
            src/gui/layout.cpp
            src/gui/language.cpp
            src/gui/library.cpp
            src/gui/widgets.cpp
            src/gui/widgets.hpp
            src/gui/main_window.cpp
            src/gui/main_window.hpp
        )
        set(translation_file "${CMAKE_CURRENT_BINARY_DIR}/gearup_ru.qm")
        add_custom_command(OUTPUT "${translation_file}"
            COMMAND Qt6::lrelease "${CMAKE_CURRENT_SOURCE_DIR}/assets/gearup_ru.ts" -qm "${translation_file}"
            DEPENDS assets/gearup_ru.ts VERBATIM)
        qt_add_resources(gearup_ui translations
            PREFIX "/i18n" BASE "${CMAKE_CURRENT_BINARY_DIR}" FILES "${translation_file}")
        target_link_libraries(gearup_ui PUBLIC gearup_core Qt6::Widgets Qt6::Network)
        target_include_directories(gearup_ui PUBLIC src/gui)
        target_compile_options(gearup_ui PRIVATE -Wall -Wextra -Wpedantic)
        add_executable(gearup-linux-gui src/gui/main_gui.cpp assets/gui.qrc)
        target_link_libraries(gearup-linux-gui PRIVATE gearup_ui)
        if(Qt6Svg_FOUND)
            target_link_libraries(gearup-linux-gui PRIVATE Qt6::Svg)
        endif()
        target_compile_options(gearup-linux-gui PRIVATE -Wall -Wextra -Wpedantic)
        message(STATUS "Qt6 Widgets+Network found: building native Qt6 gearup-linux-gui")
    else()
        message(WARNING "Qt6::Widgets or Qt6::Network not found: skipping gearup-linux-gui (CLI gearup-linux will still be built)")
    endif()
endif()

enable_testing()
add_executable(gearup_tests tests/test_gearup.cpp)
target_link_libraries(gearup_tests PRIVATE gearup_core)
target_compile_options(gearup_tests PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME gearup_unit_and_relay_tests COMMAND gearup_tests)
add_test(NAME gearup_udp_instances
    COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/udp_instances.sh $<TARGET_FILE:gearup_tests>)
set_tests_properties(gearup_udp_instances PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 15)

if(TARGET gearup-linux-gui)
    find_package(Qt6Test QUIET)
    if(TARGET Qt6::Test)
        add_executable(gearup_gui_tests tests/test_gui.cpp assets/gui.qrc)
        target_link_libraries(gearup_gui_tests PRIVATE gearup_ui Qt6::Test)
        add_test(NAME gearup_gui_workflows COMMAND gearup_gui_tests)
        set_tests_properties(gearup_gui_workflows PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    endif()
    add_test(NAME gearup_gui_offscreen_smoke COMMAND gearup-linux-gui --smoke-test)
    set_tests_properties(gearup_gui_offscreen_smoke PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
endif()
