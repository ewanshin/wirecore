# Header-only helpers shared by the servers and the tests: console, UTF-8, error text, OS limits, acceptor options,
# server constants (server_define.h).
# The include root is the repository root: "wirecore/common/console.h".
#
# 서버와 테스트가 함께 쓰는 header-only 도우미다: 콘솔, UTF-8, 오류 문자열, OS 한도, acceptor 옵션,
# 서버 상수(server_define.h).
# include 루트는 저장소 루트다: "wirecore/common/console.h".
add_library(wirecore_common INTERFACE)
add_library(wirecore::common ALIAS wirecore_common)
target_include_directories(wirecore_common INTERFACE ${PROJECT_SOURCE_DIR})
target_link_libraries(wirecore_common INTERFACE wirecore_asio wirecore_options)
