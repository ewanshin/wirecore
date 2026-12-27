# The echo service: the measuring backend's shard service and the example of a service (docs/architecture.md,
# "BackendLib").
# echo 서비스: 측정용 뒷단의 샤드 서비스이자 서비스의 예다(docs/architecture.md, "BackendLib").
add_library(wirecore_echo STATIC echo_service.cpp)
add_library(wirecore::echo ALIAS wirecore_echo)
target_include_directories(wirecore_echo PUBLIC ${PROJECT_SOURCE_DIR})
target_link_libraries(wirecore_echo PUBLIC wirecore_backend wirecore_proto PRIVATE wirecore_options)
