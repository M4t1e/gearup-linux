cmake_minimum_required(VERSION 3.20)
project(gearup-linux VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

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

enable_testing()
add_executable(gearup_tests tests/test_gearup.cpp)
target_link_libraries(gearup_tests PRIVATE gearup_core)
target_compile_options(gearup_tests PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME gearup_unit_and_relay_tests COMMAND gearup_tests)
