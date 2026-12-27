# Header-only test support: test_support.h, which every test calls first in main().
# It includes <windows.h>, so it links wirecore_common, which brings the platform defines.
#
# header-only 테스트 지원이다: 모든 테스트가 main()에서 먼저 부르는 test_support.h.
# 이 헤더는 <windows.h>를 include하므로, 플랫폼 정의를 가져오는 wirecore_common을 링크한다.
add_library(wirecore_testing INTERFACE)
add_library(wirecore::testing ALIAS wirecore_testing)
target_include_directories(wirecore_testing INTERFACE ${PROJECT_SOURCE_DIR})
target_link_libraries(wirecore_testing INTERFACE wirecore_common)
