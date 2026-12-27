# What the backend servers share: the session table, the shards and the process lifecycle
# (docs/architecture.md, "BackendLib"). The echo service is wirecore_echo.
# 뒷단 서버가 공유하는 것: 세션 표, 샤드, 프로세스 생명주기(docs/architecture.md, "BackendLib").
# echo 서비스는 wirecore_echo다.
add_library(wirecore_backend STATIC backend_app.cpp backend_server.cpp backend_sessions.cpp backend_shard.cpp)
add_library(wirecore::backend ALIAS wirecore_backend)
target_include_directories(wirecore_backend PUBLIC ${PROJECT_SOURCE_DIR})
target_link_libraries(wirecore_backend PUBLIC wirecore_lpn wirecore_logging wirecore_link wirecore_proto wirecore_app
    PRIVATE wirecore_options)
