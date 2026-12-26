# What every server process shares: command line, environment file, the log and link sections, the stop signal
# (docs/architecture.md, "AppLib").
# 모든 서버 프로세스가 공유하는 것: 명령줄, 환경 파일, log와 link 섹션, 정지 시그널(docs/architecture.md, "AppLib").
add_library(AppLib STATIC server_config.cpp stop_signal.cpp)
target_include_directories(AppLib PUBLIC ${PROJECT_SOURCE_DIR})
target_link_libraries(AppLib PUBLIC netsys_common LogLib LinkLib ProtoLib PRIVATE netsys_options)
