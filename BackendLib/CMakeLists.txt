# What the backend servers share: the session table, the shards, the echo service and the process lifecycle
# (docs/architecture.md, "BackendLib").
# 뒷단 서버가 공유하는 것: 세션 표, 샤드, echo 서비스, 프로세스 생명주기(docs/architecture.md, "BackendLib").
add_library(BackendLib STATIC backend_app.cpp backend_server.cpp backend_sessions.cpp backend_shard.cpp
    echo_service.cpp)
target_include_directories(BackendLib PUBLIC ${PROJECT_SOURCE_DIR})
target_link_libraries(BackendLib PUBLIC netsys_common LogLib LinkLib ProtoLib AppLib PRIVATE netsys_options)
