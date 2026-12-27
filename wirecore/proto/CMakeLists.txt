# Static library holding the code generated from the .proto files in this folder.
# Generated sources live in the build tree and are never committed.
#
# 이 폴더의 .proto 파일에서 생성한 코드를 담는 정적 라이브러리다.
# 생성된 소스는 빌드 트리에 있고 커밋하지 않는다.
set(WIRECORE_PROTO_FILES
    base_config.proto
    echo_config.proto
    gateway_config.proto
)

set(_gen_dir ${CMAKE_CURRENT_BINARY_DIR}/gen)
file(MAKE_DIRECTORY ${_gen_dir})

set(_gen_sources "")
foreach(_proto IN LISTS WIRECORE_PROTO_FILES)
  get_filename_component(_name ${_proto} NAME_WE)
  set(_cc ${_gen_dir}/${_name}.pb.cc)
  set(_h ${_gen_dir}/${_name}.pb.h)
  add_custom_command(
    OUTPUT ${_cc} ${_h}
    COMMAND protobuf::protoc
            --cpp_out=${_gen_dir}
            -I ${CMAKE_CURRENT_SOURCE_DIR}
            ${CMAKE_CURRENT_SOURCE_DIR}/${_proto}
    DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/${_proto} ${CMAKE_CURRENT_SOURCE_DIR}/base_config.proto protobuf::protoc
    COMMENT "protoc ${_proto}"
    VERBATIM)
  list(APPEND _gen_sources ${_cc} ${_h})
endforeach()

add_library(wirecore_proto STATIC ${_gen_sources} ${WIRECORE_PROTO_FILES})
add_library(wirecore::proto ALIAS wirecore_proto)
# Include generated headers as "base_config.pb.h". SYSTEM keeps generated-code warnings out of /W4 consumers.
# 생성된 헤더는 "base_config.pb.h"처럼 include한다. SYSTEM은 생성 코드의 경고가 /W4 사용처에 나오지 않게 한다.
target_include_directories(wirecore_proto SYSTEM PUBLIC ${_gen_dir})
target_link_libraries(wirecore_proto PUBLIC protobuf::libprotobuf)
if(MSVC)
  target_compile_options(wirecore_proto PRIVATE /w /utf-8)
else()
  target_compile_options(wirecore_proto PRIVATE -w)
endif()

# Read by tests/CMakeLists.txt: check_vs_sync compares this list with wirecore_proto.vcxproj.
# tests/CMakeLists.txt가 읽는다: check_vs_sync가 이 목록을 wirecore_proto.vcxproj와 비교한다.
set_target_properties(wirecore_proto PROPERTIES WIRECORE_PROTO_FILES "${WIRECORE_PROTO_FILES}")
