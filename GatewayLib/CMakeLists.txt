# The gateway: client sessions, shards, the backend table and the link handler (docs/architecture.md, "GatewayLib").
# gateway: 클라이언트 세션, 샤드, 뒷단 표, link handler(docs/architecture.md, "GatewayLib").
add_library(GatewayLib STATIC backend_table.cpp gateway_app.cpp gateway_link.cpp gateway_server.cpp gateway_session.cpp
  gateway_shard.cpp)
target_include_directories(GatewayLib PUBLIC ${PROJECT_SOURCE_DIR})
target_link_libraries(GatewayLib PUBLIC netsys_common LogLib LinkLib AppLib PRIVATE netsys_options)
