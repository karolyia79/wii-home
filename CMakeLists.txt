cmake_minimum_required(VERSION 3.16)
project(wii-home LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Brutalis meret- es RAM-sporolas: -Os + nem hasznalt kodreszek kigyomlalasa
add_compile_options(-Os -ffunction-sections -fdata-sections)
add_link_options(-Wl,--gc-sections)

include(FetchContent)

FetchContent_Declare(
    mongoose
    GIT_REPOSITORY https://github.com/cesanta/mongoose.git
    GIT_TAG        7.14
)
FetchContent_MakeAvailable(mongoose)

add_library(mongoose_lib STATIC ${mongoose_SOURCE_DIR}/mongoose.c)
target_include_directories(mongoose_lib PUBLIC ${mongoose_SOURCE_DIR})
target_compile_definitions(mongoose_lib PUBLIC MG_TLS=MG_TLS_BUILTIN)

FetchContent_Declare(
    lua
    URL https://www.lua.org/ftp/lua-5.4.7.tar.gz
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
FetchContent_MakeAvailable(lua)

file(GLOB LUA_SOURCES "${lua_SOURCE_DIR}/src/*.c")
list(FILTER LUA_SOURCES EXCLUDE REGEX ".*(lua|luac|onelua)\\.c$")

add_library(lua_lib STATIC ${LUA_SOURCES})
target_include_directories(lua_lib PUBLIC "${lua_SOURCE_DIR}/src")
target_link_libraries(lua_lib PUBLIC m)

add_executable(wii-home
    src/main.cpp
    src/sysinfo.cpp
    src/config.cpp
    src/engine.cpp
    src/mqtt_broker.cpp
    src/backup.cpp
    src/automations.cpp
    src/updater.cpp
)
target_link_libraries(wii-home PRIVATE mongoose_lib lua_lib)
