# 3.21 = CMakePresets.json version 3. Ubuntu 22.04 LTS ships 3.22, so nothing newer is used.
# 3.21은 CMakePresets.json 버전 3이다. Ubuntu 22.04 LTS가 3.22를 제공하므로 그보다 새 기능은 쓰지 않는다.
cmake_minimum_required(VERSION 3.21)
project(wirecore LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

if(NOT EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/third_party/asio/include/asio.hpp)
  message(FATAL_ERROR "asio submodule is missing. Run: git submodule update --init --recursive")
endif()

find_package(Threads REQUIRED)

add_library(wirecore_asio INTERFACE)
add_library(wirecore::asio ALIAS wirecore_asio)
target_include_directories(wirecore_asio INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/third_party/asio/include)
target_compile_definitions(wirecore_asio INTERFACE ASIO_STANDALONE ASIO_NO_DEPRECATED)
target_link_libraries(wirecore_asio INTERFACE Threads::Threads)
if(WIN32)
  target_compile_definitions(wirecore_asio INTERFACE _WIN32_WINNT=0x0A00 WIN32_LEAN_AND_MEAN NOMINMAX)
  target_link_libraries(wirecore_asio INTERFACE ws2_32 mswsock)
endif()

# protobuf 3.21.12 (last series without the Abseil dependency), full runtime, built from the
# submodule. The hand-maintained Visual Studio solution does not use this; it links the copy
# installed by tools/build_protobuf.ps1.
#
# protobuf 3.21.12(Abseil 의존이 없는 마지막 계열)의 전체 런타임을 서브모듈에서 빌드한다. 손으로 관리하는
# Visual Studio 솔루션은 이것을 쓰지 않고 tools/build_protobuf.ps1이 설치한 복사본을 링크한다.
if(NOT EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/third_party/protobuf/CMakeLists.txt)
  message(FATAL_ERROR "protobuf submodule is missing. Run: git submodule update --init --recursive")
endif()
set(protobuf_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(protobuf_WITH_ZLIB OFF CACHE BOOL "" FORCE)
set(protobuf_INSTALL OFF CACHE BOOL "" FORCE)
set(protobuf_BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(protobuf_MSVC_STATIC_RUNTIME OFF CACHE BOOL "" FORCE)
add_subdirectory(third_party/protobuf EXCLUDE_FROM_ALL)
# Treat protobuf's headers as system headers for everything that links it, so their warnings
# stay out of our /W4 and -Wall -Wextra builds. (add_subdirectory(... SYSTEM) would do this but
# needs CMake 3.25.)
#
# protobuf를 링크하는 모든 것에서 protobuf 헤더를 system 헤더로 다뤄, 그 경고가 /W4와 -Wall -Wextra 빌드에
# 나오지 않게 한다. (add_subdirectory(... SYSTEM)이 같은 일을 하지만 CMake 3.25가 필요하다.)
get_target_property(_protobuf_includes libprotobuf INTERFACE_INCLUDE_DIRECTORIES)
set_target_properties(libprotobuf PROPERTIES INTERFACE_SYSTEM_INCLUDE_DIRECTORIES "${_protobuf_includes}")

# libzmq 4.3.5, static only, built from the submodule. The Visual Studio solution links the copy
# installed by tools/build_zmq.ps1 instead; keep the options equal to that script.
#
# libzmq 4.3.5. 정적 라이브러리만 서브모듈에서 빌드한다. Visual Studio 솔루션은 대신
# tools/build_zmq.ps1이 설치한 복사본을 링크한다. 옵션은 그 스크립트와 같게 유지한다.
if(NOT EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/third_party/libzmq/CMakeLists.txt)
  message(FATAL_ERROR "libzmq submodule is missing. Run: git submodule update --init --recursive")
endif()
set(BUILD_SHARED OFF CACHE BOOL "" FORCE)
set(BUILD_STATIC ON CACHE BOOL "" FORCE)
set(BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(ZMQ_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(WITH_PERF_TOOL OFF CACHE BOOL "" FORCE)
set(WITH_DOCS OFF CACHE BOOL "" FORCE)
set(ENABLE_CURVE OFF CACHE BOOL "" FORCE)
set(WITH_LIBSODIUM OFF CACHE BOOL "" FORCE)
# libzmq turns drafts on by itself when the top source folder is a git work tree.
# 최상위 소스 폴더가 git 작업 트리면 libzmq는 draft를 스스로 켠다.
set(ENABLE_DRAFTS OFF CACHE BOOL "" FORCE)
set(ENABLE_PRECOMPILED OFF CACHE BOOL "" FORCE)
# Do not depend on libbsd only because this machine has it.
# 이 머신에 libbsd가 있다는 이유만으로 의존하지 않는다.
set(WITH_LIBBSD OFF CACHE BOOL "" FORCE)
# No CPack files and no clang-format targets from libzmq in our build tree.
# 우리 빌드 트리에 libzmq의 CPack 파일과 clang-format 타깃을 만들지 않는다.
set(ENABLE_CPACK OFF CACHE BOOL "" FORCE)
set(ENABLE_CLANG OFF CACHE BOOL "" FORCE)
# CMake 4 rejects libzmq's cmake_minimum_required(2.8.12) without this. Only for this subdirectory.
# CMake 4는 이 설정이 없으면 libzmq의 cmake_minimum_required(2.8.12)를 거부한다. 이 하위 디렉터리에만 적용한다.
if(CMAKE_VERSION VERSION_GREATER_EQUAL 4.0)
  set(CMAKE_POLICY_VERSION_MINIMUM 3.5)
endif()
add_subdirectory(third_party/libzmq EXCLUDE_FROM_ALL)
unset(CMAKE_POLICY_VERSION_MINIMUM)
# System headers, as for protobuf.
# protobuf처럼 system 헤더로 둔다.
get_target_property(_zmq_includes libzmq-static INTERFACE_INCLUDE_DIRECTORIES)
set_target_properties(libzmq-static PROPERTIES INTERFACE_SYSTEM_INCLUDE_DIRECTORIES "${_zmq_includes}")

add_library(wirecore_zmq INTERFACE)
add_library(wirecore::zmq ALIAS wirecore_zmq)
target_link_libraries(wirecore_zmq INTERFACE libzmq-static)
target_compile_definitions(wirecore_zmq INTERFACE ZMQ_STATIC)
if(WIN32)
  target_link_libraries(wirecore_zmq INTERFACE ws2_32 rpcrt4 iphlpapi)
endif()

add_library(wirecore_options INTERFACE)
if(MSVC)
  target_compile_options(wirecore_options INTERFACE /W4 /utf-8 /EHsc)
else()
  target_compile_options(wirecore_options INTERFACE -Wall -Wextra)
endif()

if(NOT EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/third_party/spdlog/include/spdlog/spdlog.h)
  message(FATAL_ERROR "spdlog submodule is missing. Run: git submodule update --init --recursive")
endif()

# One folder under wirecore/ is one target, wirecore_<folder>, with the alias wirecore::<folder>.
# wirecore/ 아래 폴더 하나가 타깃 하나다: wirecore_<폴더>, 별칭 wirecore::<폴더>.
add_subdirectory(wirecore/common)
add_subdirectory(wirecore/lpn)
add_subdirectory(wirecore/logging)
add_subdirectory(wirecore/link)
add_subdirectory(wirecore/proto)
add_subdirectory(wirecore/app)
add_subdirectory(wirecore/backend)
add_subdirectory(wirecore/echo)
add_subdirectory(wirecore/gateway)
add_subdirectory(wirecore/testing)
add_subdirectory(EchoServer)
add_subdirectory(GatewayServer)

# Tests belong to a standalone build only; a project that adds wirecore with add_subdirectory gets none.
# 테스트는 단독 빌드에만 있다. add_subdirectory로 wirecore를 추가하는 프로젝트에는 테스트가 없다.
if(PROJECT_IS_TOP_LEVEL)
  enable_testing()
  add_subdirectory(tests)
endif()
