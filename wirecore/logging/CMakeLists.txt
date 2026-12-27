# Logger wrapper around spdlog (header-only, compiled only inside logger.cpp).
# Users of wirecore_logging include "wirecore/logging/logger.h" and never see spdlog.
#
# spdlog을 감싼 로거다(spdlog은 header-only이고 logger.cpp 안에서만 컴파일한다).
# wirecore_logging 사용처는 "wirecore/logging/logger.h"를 include하고 spdlog을 보지 않는다.
add_library(wirecore_logging STATIC logger.cpp)
add_library(wirecore::logging ALIAS wirecore_logging)
target_include_directories(wirecore_logging PUBLIC ${PROJECT_SOURCE_DIR})
target_include_directories(wirecore_logging SYSTEM PRIVATE ${PROJECT_SOURCE_DIR}/third_party/spdlog/include)
target_link_libraries(wirecore_logging PUBLIC Threads::Threads PRIVATE wirecore_options)
