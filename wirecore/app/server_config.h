#pragma once

// What every server process does with its command line and environment file: the three options, the JSON file, and
// the sections that base_config.proto gives every server.
//
// 모든 서버 프로세스가 명령줄과 환경 파일로 하는 일: 옵션 셋, JSON 파일, 그리고 base_config.proto가 모든 서버에 주는
// 섹션.

#include <stdexcept>
#include <string>
#include <vector>

#include <google/protobuf/message.h>

#include "wirecore/link/link_hub.h"
#include "wirecore/logging/logger.h"
#include "wirecore/lpn/sid.h"
#include "base_config.pb.h"

namespace wirecore
{

// A configuration problem the operator has to fix. The message names the value and the reason.
// 운영자가 고쳐야 하는 설정 문제. 메시지는 값과 이유를 적는다.
struct config_error : std::runtime_error
{
    using std::runtime_error::runtime_error;
};

// Reads the JSON file into `out`, a <server>_config message. Throws config_error when the file cannot be opened
// or does not match the schema; an unknown key is an error.
//
// JSON 파일을 <server>_config 메시지인 `out`에 읽는다. 파일을 열 수 없거나 스키마에 맞지 않으면 config_error를
// 던진다. 모르는 키는 오류다.
void read_config_file(const std::string& path, google::protobuf::Message& out);

// --ip, --sid, --config as given; empty when absent.
// --ip, --sid, --config를 준 그대로. 없으면 빈 문자열.
struct command_line
{
    std::string ip;
    std::string sid;
    std::string config_path;
};

// Only those three options, all "--name value". Anything else throws config_error: it is a typo, not a request for
// a default. argv is UTF-8.
//
// 그 옵션 셋뿐이고 모두 "--name value" 꼴이다. 그 밖의 것은 config_error를 던진다. 오타이지 기본값 요청이 아니다.
// argv는 UTF-8이다.
command_line parse_command_line(int argc, char* const argv[]);

// The functions below add one line per bad value to `problems`, so that every problem is reported at once.
// throw_if_problems() throws them all as one config_error.
//
// 아래 함수들은 잘못된 값마다 `problems`에 한 줄을 더한다. 그래서 문제를 모두 한 번에 알린다.
// throw_if_problems()는 그것을 config_error 하나로 던진다.

// `ip` when given, else 0.0.0.0. IPv4 only: link_hub sets no ZMQ_IPV6.
// `ip`가 있으면 그것, 없으면 0.0.0.0. IPv4만 받는다. link_hub는 ZMQ_IPV6를 켜지 않는다.
std::string checked_ip(const std::string& ip, std::vector<std::string>& problems);
// Leaves `out` (the server's default) alone when `text` is empty.
// `text`가 비어 있으면 `out`(서버의 기본값)을 그대로 둔다.
void apply_sid(const std::string& text, lpn::sid& out, std::vector<std::string>& problems);
void apply_log_section(const wirecore::config::log_config& in, logging::configuration& out,
                       std::vector<std::string>& problems);
// Only the timing and queue fields of `out`; self, role and the endpoints are the server's.
// `out`의 시간과 큐 필드만 채운다. self, role, endpoint는 서버가 정한다.
void apply_link_section(const wirecore::config::link_config& in, link_options& out, std::vector<std::string>& problems);
void throw_if_problems(const std::vector<std::string>& problems);

} // namespace wirecore
