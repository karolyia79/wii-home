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

# Mongoose 7.14 + Mbed TLS 3.6 TLS 1.3 NewSessionTicket javitas mg_tls_send-ben
set(_MG_C "${mongoose_SOURCE_DIR}/mongoose.c")
file(READ "${_MG_C}" _MG_SRC)
set(_MG_OLD "long mg_tls_send(struct mg_connection *c, const void *buf, size_t len) {
  struct mg_tls *tls = (struct mg_tls *) c->tls;
  long n = mbedtls_ssl_write(&tls->ssl, (unsigned char *) buf, len);
  if (n == MBEDTLS_ERR_SSL_WANT_READ || n == MBEDTLS_ERR_SSL_WANT_WRITE)
    return MG_IO_WAIT;
  if (n <= 0) return MG_IO_ERR;
  return n;
}")
set(_MG_NEW "long mg_tls_send(struct mg_connection *c, const void *buf, size_t len) {
  struct mg_tls *tls = (struct mg_tls *) c->tls;
  long n = mbedtls_ssl_write(&tls->ssl, (unsigned char *) buf, len);
  if (n == MBEDTLS_ERR_SSL_WANT_READ || n == MBEDTLS_ERR_SSL_WANT_WRITE)
    return MG_IO_WAIT;
#if defined(MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET)
  if (n == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET) return MG_IO_WAIT;
#endif
  if (n < 0) {
    mg_error(c, \"TLS write: -0x%x\", (unsigned) -n);
    return MG_IO_ERR;
  }
  if (n <= 0) return MG_IO_ERR;
  return n;
}")
string(REPLACE "${_MG_OLD}" "${_MG_NEW}" _MG_PATCHED "${_MG_SRC}")
if(NOT _MG_PATCHED STREQUAL _MG_SRC)
    file(WRITE "${_MG_C}" "${_MG_PATCHED}")
    message(STATUS "Mongoose Mbed TLS NewSessionTicket patch alkalmazva")
endif()

add_library(mongoose_lib STATIC ${mongoose_SOURCE_DIR}/mongoose.c)
target_include_directories(mongoose_lib PUBLIC ${mongoose_SOURCE_DIR})
set(ENABLE_TESTING OFF CACHE BOOL "" FORCE)
set(ENABLE_PROGRAMS OFF CACHE BOOL "" FORCE)
set(MBEDTLS_FATAL_WARNINGS OFF CACHE BOOL "" FORCE)
set(GEN_FILES OFF CACHE BOOL "" FORCE)
set(USE_STATIC_MBEDTLS_LIBRARY ON CACHE BOOL "" FORCE)
set(USE_SHARED_MBEDTLS_LIBRARY OFF CACHE BOOL "" FORCE)

FetchContent_Declare(
    mbedtls
    URL https://github.com/Mbed-TLS/mbedtls/releases/download/v3.6.0/mbedtls-3.6.0.tar.bz2
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
FetchContent_MakeAvailable(mbedtls)

target_compile_definitions(mongoose_lib PUBLIC MG_TLS=MG_TLS_MBED)
target_link_libraries(mongoose_lib PUBLIC mbedtls mbedx509 mbedcrypto)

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
