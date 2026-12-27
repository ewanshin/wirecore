# Header-only test support: test_support.h, which every test calls first in main().
#
# header-only 테스트 지원이다: 모든 테스트가 main()에서 먼저 부르는 test_support.h.
add_library(wirecore_testing INTERFACE)
add_library(wirecore::testing ALIAS wirecore_testing)
target_include_directories(wirecore_testing INTERFACE ${PROJECT_SOURCE_DIR})
