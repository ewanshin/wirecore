# What every server process shares: command line, environment file, the log and link sections, the stop signal
# (docs/architecture.md, "AppLib").
# 모든 서버 프로세스가 공유하는 것: 명령줄, 환경 파일, log와 link 섹션, 정지 시그널(docs/architecture.md, "AppLib").
add_library(wirecore_app STATIC server_config.cpp stop_signal.cpp)
add_library(wirecore::app ALIAS wirecore_app)
target_include_directories(wirecore_app PUBLIC ${PROJECT_SOURCE_DIR})
target_link_libraries(wirecore_app PUBLIC wirecore_lpn wirecore_logging wirecore_link wirecore_proto
    PRIVATE wirecore_options)
