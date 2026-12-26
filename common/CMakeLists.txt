# Header-only code shared by the servers and the tests.
# common/lpn/ includes protobuf headers (msgid.h, dispatcher.h), hence the protobuf link.
#
# 서버와 테스트가 함께 쓰는 header-only 코드다.
# common/lpn/이 protobuf 헤더를 include하므로(msgid.h, dispatcher.h) protobuf를 링크한다.
add_library(netsys_common INTERFACE)
target_include_directories(netsys_common INTERFACE ${PROJECT_SOURCE_DIR})
target_link_libraries(netsys_common INTERFACE asio netsys_options protobuf::libprotobuf)
