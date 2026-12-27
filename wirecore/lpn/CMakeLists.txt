# The client wire protocol, header-only (docs/protocol.md).
# msgid.h and dispatcher.h include protobuf headers, hence the protobuf link.
#
# 클라이언트 와이어 프로토콜이다. header-only다(docs/protocol.md).
# msgid.h와 dispatcher.h가 protobuf 헤더를 include하므로 protobuf를 링크한다.
add_library(wirecore_lpn INTERFACE)
add_library(wirecore::lpn ALIAS wirecore_lpn)
target_link_libraries(wirecore_lpn INTERFACE wirecore_common protobuf::libprotobuf)
