# The gateway: client sessions, shards, the backend table and the link handler (docs/architecture.md, "GatewayLib").
# gateway: 클라이언트 세션, 샤드, 뒷단 표, link handler(docs/architecture.md, "GatewayLib").
add_library(wirecore_gateway STATIC backend_table.cpp gateway_app.cpp gateway_link.cpp gateway_server.cpp
  gateway_session.cpp gateway_shard.cpp)
add_library(wirecore::gateway ALIAS wirecore_gateway)
target_include_directories(wirecore_gateway PUBLIC ${PROJECT_SOURCE_DIR})
target_link_libraries(wirecore_gateway PUBLIC wirecore_lpn wirecore_logging wirecore_link wirecore_app
  PRIVATE wirecore_options)
