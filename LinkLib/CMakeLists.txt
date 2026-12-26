# The server link: ZeroMQ sockets, the link thread, PING/PONG and peer liveness (docs/architecture.md, "LinkLib").
# 서버 link: ZeroMQ 소켓, link 스레드, PING/PONG과 상대 생존(docs/architecture.md, "LinkLib").
add_library(LinkLib STATIC link_coalescer.cpp link_hub.cpp link_sender.cpp)
target_include_directories(LinkLib PUBLIC ${PROJECT_SOURCE_DIR})
target_link_libraries(LinkLib PUBLIC netsys_common LogLib zmq PRIVATE netsys_options)
