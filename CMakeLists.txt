cmake_minimum_required(VERSION 3.20)
project(tornado VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Threads REQUIRED)
find_package(CURL REQUIRED)
find_package(OpenSSL REQUIRED)
find_package(nlohmann_json REQUIRED)

add_executable(tornado
    src/main.cpp
    src/process_runner.cpp
    src/segmented_downloader.cpp
    src/job_manager.cpp
    src/server.cpp
)

target_include_directories(tornado PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party
)

target_compile_definitions(tornado PRIVATE
    CPPHTTPLIB_OPENSSL_SUPPORT
    CPPHTTPLIB_ZLIB_SUPPORT=0
)

target_compile_options(tornado PRIVATE
    -O3
    -Wall
    -Wextra
    -Wpedantic
)

target_link_libraries(tornado PRIVATE
    Threads::Threads
    CURL::libcurl
    OpenSSL::SSL
    OpenSSL::Crypto
    nlohmann_json::nlohmann_json
)
