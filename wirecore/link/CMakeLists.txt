# The server link: the link records and constants (record.h, wire.h), ZeroMQ sockets, the link thread, PING/PONG and
# peer liveness (docs/architecture.md, "LinkLib").
# 서버 link: link 레코드와 상수(record.h, wire.h), ZeroMQ 소켓, link 스레드, PING/PONG과 상대 생존
# (docs/architecture.md, "LinkLib").
add_library(wirecore_link STATIC link_coalescer.cpp link_hub.cpp link_sender.cpp)
add_library(wirecore::link ALIAS wirecore_link)
target_include_directories(wirecore_link PUBLIC ${PROJECT_SOURCE_DIR})
target_link_libraries(wirecore_link PUBLIC wirecore_lpn wirecore_logging wirecore_zmq PRIVATE wirecore_options)
