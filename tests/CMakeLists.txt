# wire_test.proto mirrors the chat messages that the documented byte examples use. Only wire_test needs it.
# wire_test.proto는 문서의 바이트 예시가 쓰는 채팅 메시지를 그대로 옮긴 것이다. wire_test만 쓴다.
set(_gen_dir ${CMAKE_CURRENT_BINARY_DIR}/gen)
file(MAKE_DIRECTORY ${_gen_dir})
add_custom_command(
  OUTPUT ${_gen_dir}/wire_test.pb.cc ${_gen_dir}/wire_test.pb.h
  COMMAND protobuf::protoc
          --cpp_out=${_gen_dir}
          -I ${CMAKE_CURRENT_SOURCE_DIR}
          ${CMAKE_CURRENT_SOURCE_DIR}/wire_test.proto
  DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/wire_test.proto protobuf::protoc
  COMMENT "protoc wire_test.proto"
  VERBATIM)
# Compiled into wire_test itself, as wire_test.vcxproj does.
# wire_test.vcxproj처럼 wire_test에 바로 컴파일한다.
add_executable(wire_test wire_test.cpp ${_gen_dir}/wire_test.pb.cc)
target_include_directories(wire_test SYSTEM PRIVATE ${_gen_dir})
target_link_libraries(wire_test PRIVATE wirecore_common wirecore_lpn wirecore_testing)
add_test(NAME wire_test COMMAND wire_test)

add_executable(link_test link_test.cpp)
target_link_libraries(link_test PRIVATE wirecore_link wirecore_testing)
add_test(NAME link_test COMMAND link_test)

add_executable(backend_test backend_test.cpp)
target_link_libraries(backend_test PRIVATE wirecore_backend wirecore_echo wirecore_testing)
add_test(NAME backend_test COMMAND backend_test)

add_executable(gateway_test gateway_test.cpp)
target_link_libraries(gateway_test PRIVATE wirecore_gateway wirecore_backend wirecore_echo wirecore_testing)
add_test(NAME gateway_test COMMAND gateway_test)

# The Visual Studio solution (wirecore.sln) is maintained by hand next to these CMake
# targets. This test fails when a vcxproj and its CMake target list different sources.
#
# Visual Studio 솔루션(wirecore.sln)은 CMake 타깃과 나란히 손으로 관리한다.
# vcxproj와 CMake 타깃의 소스 목록이 다르면 이 테스트가 실패한다.
set(_vs_sync_manifest "")
foreach(_pair IN ITEMS
    "wirecore_logging=wirecore/logging/wirecore_logging.vcxproj"
    "wirecore_link=wirecore/link/wirecore_link.vcxproj"
    "wirecore_app=wirecore/app/wirecore_app.vcxproj"
    "wirecore_backend=wirecore/backend/wirecore_backend.vcxproj"
    "wirecore_echo=wirecore/echo/wirecore_echo.vcxproj"
    "wirecore_gateway=wirecore/gateway/wirecore_gateway.vcxproj"
    "EchoServer=EchoServer/EchoServer.vcxproj"
    "GatewayServer=GatewayServer/GatewayServer.vcxproj"
    "wire_test=tests/wire_test.vcxproj"
    "link_test=tests/link_test.vcxproj"
    "backend_test=tests/backend_test.vcxproj"
    "gateway_test=tests/gateway_test.vcxproj")
  string(REPLACE "=" ";" _parts "${_pair}")
  list(GET _parts 0 _tgt)
  list(GET _parts 1 _proj)
  get_target_property(_srcs ${_tgt} SOURCES)
  # A vcxproj names a generated file through $(WirecoreGenDir).
  # vcxproj는 생성 파일을 $(WirecoreGenDir)로 가리킨다.
  string(REPLACE "${_gen_dir}/" "$(WirecoreGenDir)" _srcs "${_srcs}")
  string(APPEND _vs_sync_manifest
    "list(APPEND VS_SYNC_TARGETS ${_tgt})\n"
    "set(VS_SYNC_PROJECT_${_tgt} \"${_proj}\")\n"
    "set(VS_SYNC_SOURCES_${_tgt} \"${_srcs}\")\n")
endforeach()

# wirecore_proto compiles generated code, so its source lists cannot match. Compare the .proto lists
# instead: CMake's WIRECORE_PROTO_FILES against the vcxproj's <CustomBuild> items.
#
# wirecore_proto는 생성 코드를 컴파일하므로 소스 목록이 같을 수 없다. 대신 .proto 목록을 비교한다:
# CMake의 WIRECORE_PROTO_FILES와 vcxproj의 <CustomBuild> 항목.
get_target_property(_protos wirecore_proto WIRECORE_PROTO_FILES)
string(APPEND _vs_sync_manifest
  "list(APPEND VS_SYNC_TARGETS wirecore_proto)\n"
  "set(VS_SYNC_PROJECT_wirecore_proto \"wirecore/proto/wirecore_proto.vcxproj\")\n"
  "set(VS_SYNC_SOURCES_wirecore_proto \"${_protos}\")\n"
  "set(VS_SYNC_TAG_wirecore_proto \"CustomBuild\")\n")

file(WRITE ${CMAKE_BINARY_DIR}/vs_sync_manifest.cmake "${_vs_sync_manifest}")

add_test(NAME check_vs_sync
  COMMAND ${CMAKE_COMMAND}
    -DMANIFEST=${CMAKE_BINARY_DIR}/vs_sync_manifest.cmake
    -DROOT=${CMAKE_SOURCE_DIR}
    -P ${CMAKE_CURRENT_SOURCE_DIR}/check_vs_sync.cmake)
