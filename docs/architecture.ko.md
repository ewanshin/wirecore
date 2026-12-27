# 아키텍처

[English](architecture.md) | 한국어

코드가 무엇이고 어떻게 도는지: 폴더와 빌드 타깃, 각 프로젝트, 클라이언트 와이어 프로토콜 요약, 테스트가 확인하는
것. 프로토콜 자체는 `docs/protocol.ko.md`에 정의되어 있다. 빌드와 실행은 `docs/build.ko.md`에 있다.

## 출처

- wirecore는 이전의 비공개 프로젝트에서 가져왔다.
- 그 프로젝트는 strandwire(https://github.com/ewanshin/strandwire)에서 시작했다. 클라이언트 와이어 프로토콜
  (`wirecore/lpn/`), 로거(`wirecore/logging/`), `wire_test`는 거기서 왔다.
- strandwire는 zeliard/EasyGameServer(MIT)를 줄여 다시 쓴 것이다. 그 고지는 `NOTICE`에 있다.

## 개요

wirecore는 애플리케이션들이 공유하는 서버 코드다: 클라이언트 연결을 잡는 gateway, 그 뒤의 뒷단 서버, 둘 사이의
ZeroMQ link.

- 애플리케이션은 이것을 git 서브모듈로 가져간다(`docs/build.ko.md`, "wirecore를 서브모듈로 쓰기").
- wirecore에는 클라이언트도 애플리케이션 서버도 없다. `EchoServer`가 예시 뒷단이다.
- 소스 안의 로그 문자열은 영어다.

- 라이브러리 소스는 `wirecore/`에 있다. include 루트는 저장소 루트다: `#include "wirecore/lpn/frame.h"`.
- 모든 이름은 namespace `wirecore`에 있고, 그 안에 `lpn`, `link`, `logging`, `console`, `utf8`, `os_limits`,
  `testing`, `config`(proto 패키지에서 생성)가 있다. 이 문서는 `wirecore::` 접두어를 생략한다.

프로젝트(vcxproj가 있는 빌드 타깃)는 13개이고, vcxproj가 없는 header-only 라이브러리 타깃이 3개다. 루트
`CMakeLists.txt`는 vcxproj가 없는 빌드 옵션 타깃 세 개도 정의한다: `wirecore_asio`, `wirecore_zmq`,
`wirecore_options`. 그 밖의 폴더와 파일:

- `wirecore/lpn/` - 클라이언트 와이어 프로토콜 구현. header-only다. VS: `wire_test`의 `wirecore\lpn` 필터.
- `wirecore/common/`의 헤더:
  - `server_define.h` - 와이어와 무관한 상수(`LISTEN_PORT`).
  - `utf8.h` - 엄격한 UTF-8 검증.
  - `error_text.h` - 로케일과 무관한 `std::error_code`의 영어 설명.
  - `console.h` - 콘솔 UTF-8 입출력 헬퍼(두 서버의 argv를 위한 `utf8_args`)와 ESC 키 감시. `main.cpp` 파일에서만
    include한다.
  - `os_limits.h` - OS가 서버에 거는 한도(listen 큐 상한, 열린 파일 수). `gateway_server`가 쓴다.
  - `acceptor_options.h` - listen acceptor의 소켓 옵션을 켜는 `set_listen_options`. Windows에서는
    `SO_EXCLUSIVEADDRUSE`, 그 밖에서는 `SO_REUSEADDR`다. `gateway_server`가 쓴다.
  - `third_party/`, `tests/`, `wirecore/testing/` 밖에서 C++ 플랫폼 분기는 `console.h`, `os_limits.h`,
    `acceptor_options.h`, `wirecore/logging/logger.cpp`(Windows 콘솔 출력을 위한 spdlog 옵션)에만 있다.
- `wirecore.sln`, `wirecore.props`, `wirecore.config.props` - 손으로 관리하는 VS 솔루션과 공유 속성 시트.
- `tools/build_protobuf.ps1`, `tools/build_zmq.ps1` - VS 솔루션용 protobuf와 libzmq를
  `third_party/_install/`에 설치한다.
- `.github/workflows/ci.yml` - 세 OS에서 GitHub Actions 빌드와 테스트(`docs/build.ko.md`, "GitHub Actions").
- `third_party/` - git 서브모듈 넷.
  - `asio` - 1.38.2, 헤더는 `third_party/asio/include/`.
  - `protobuf` - 태그 `v3.21.12`.
  - `spdlog` - 태그 `v1.17.0`, header-only로 사용.
  - `libzmq` - 태그 `v4.3.5`, 정적. 이것의 wirecore CMake 타깃은 `wirecore_zmq`다.
- `docs/protocol.ko.md` - **클라이언트 프로토콜의 기준 문서.**

## 프로젝트

폴더 `wirecore/<name>/` = CMake 타깃 `wirecore_<name>`(별칭 `wirecore::<name>`) = vcxproj `wirecore_<name>`.
실행 파일은 폴더, 타깃, vcxproj의 이름이 같다. 예외는 `tests/`다. "의존" 열에서 wirecore 타깃은 폴더 이름으로 쓴다.

| 프로젝트 | 종류 | 폴더 | 의존 | 요약 |
|---|---|---|---|---|
| `wirecore_common` | header-only | `wirecore/common/` | asio | 콘솔, UTF-8, 에러 텍스트, OS 한도, acceptor 옵션, 서버 상수 |
| `wirecore_lpn` | header-only | `wirecore/lpn/` | common, protobuf | 클라이언트 와이어 프로토콜 |
| `wirecore_logging` | 정적 lib | `wirecore/logging/` | spdlog | spdlog 비동기 로거의 래퍼 |
| `wirecore_link` | 정적 lib | `wirecore/link/` | lpn, logging, libzmq | 서버 link: 레코드, link 스레드, 연결 알림, PING/PONG, 상대 생존 |
| `wirecore_proto` | 정적 lib | `wirecore/proto/` | protobuf | 서버 설정 스키마(`.proto`)와 생성 코드 |
| `wirecore_app` | 정적 lib | `wirecore/app/` | lpn, logging, link, proto | 서버 프로세스가 공유하는 것: 명령줄, 환경 파일, 정지 시그널 |
| `wirecore_backend` | 정적 lib | `wirecore/backend/` | lpn, logging, link, proto, app | 뒷단이 공유하는 것: 세션 표, 샤드, 프로세스 생명주기 |
| `wirecore_echo` | 정적 lib | `wirecore/echo/` | backend, proto | echo 서비스, 서비스의 예 |
| `wirecore_gateway` | 정적 lib | `wirecore/gateway/` | lpn, logging, link, app | gateway: 클라이언트 세션, 샤드, 터널, 뒷단 표, link handler, 프로세스 생명주기 |
| `wirecore_testing` | header-only | `wirecore/testing/` | common | 테스트 실행 파일용 `test_support.h` |
| `GatewayServer` | 실행 파일 | `GatewayServer/` | gateway | gateway 프로세스 |
| `EchoServer` | 실행 파일 | `EchoServer/` | echo | gateway를 시험하고 측정하는 뒷단: `echo`, `sink`, `multicast` mode |
| `wire_test` | 테스트 | `tests/` | lpn, testing (`tests/wire_test.proto`를 함께 컴파일) | 바이트 단위 와이어 형식 테스트 |
| `link_test` | 테스트 | `tests/` | link, testing | 서버 link 테스트 |
| `backend_test` | 테스트 | `tests/` | backend, echo, testing | 세션 표, 샤드, echo 서비스, 뒷단 설정 테스트 |
| `gateway_test` | 테스트 | `tests/` | gateway, backend, echo, testing | 대본대로 움직이는 뒷단을 상대로 한 gateway 정상 경로와 장애 경로, gateway 설정, 실제 뒷단 코드를 상대로 한 실행 하나 |

### logging

spdlog 비동기 로거의 래퍼 `logging::logger`.

- 패턴 `[date time.ms][module][level][thread]message`, 레벨 trace..fatal.
- 인자는 스트림으로 이어 붙인다. 형식 문자열이 없다: `server_log.info("[", name, "] closed: ", why)`.
- 파일 로그는 **선택이며 기본은 꺼짐.** `configuration::folder_name`이 비어 있으면 파일이 없다.
  서버의 `log.dir` 키가 일별 파일을 켠다.
- `logger.cpp`만 spdlog를 include한다. 로그를 쓰는 프로젝트는 spdlog의 include 경로도 컴파일 시간도 부담하지 않는다.
- 전역 레지스트리 대신 자기 스레드 풀을 쓴다.
- Windows에서는 `WriteConsoleW`로 콘솔에 쓰므로 코드 페이지와 관계없이 UTF-8 이름이 표시된다.
  옵션 매크로는 `logger.cpp` 맨 위에 있다.

접근은 모듈마다 싱글턴 매크로 하나로 한다.
서버 코드(`wirecore_link`와 서버들)는 `wirecore/logging/server_log.h`의 `server_log`를 쓴다. 프로세스마다 로거 하나다.
이 매크로는 `::wirecore::server_logger::instance()`로 펼쳐지므로 어느 namespace에서나 동작한다.
애플리케이션은 같은 방식으로 자기 매크로를 둘 수 있다. 예: 클라이언트의 `client_log`.

**수명 규칙:**

- `main()`이 `start({level, module name, folder})`를 부르고, 반환하기 전에 `stop()`을 부른다.
  정적 소멸 중에는 spdlog 내부 정적 객체가 이미 사라졌을 수 있다.
- `start()` 전이나 `stop()` 뒤의 로그는 조용히 버려진다.
- `start`/`stop`은 워커 스레드가 시작되기 전과 join된 뒤에만 부른다.

### link

프로세스 하나의 서버 link인 `link_hub`. 바이트: `docs/protocol.ko.md` 17절. 레코드 배치(`record.h`)와 link 상수
(`wire.h`)는 같은 폴더에 있고 namespace `link`다.

- 프로세스마다 link 스레드 하나. ROUTER, DEALER, inproc PULL을 가진다.
- hub가 ZeroMQ context와 모든 소켓을 만든다. `link_sender`의 inproc PUSH는 각 샤드가 가진다.
- 역할(`link_options::role`):
  - `router` - 뒷단. `bind_endpoint`에 bind한 ROUTER 하나. gateway를 routing id로 안다.
  - `dealer` - gateway. `peers` 항목(sid, endpoint)마다 DEALER 하나.
- link 스레드는 `zmq_poll`에서 메시지, 다음 PING, 다음 죽음 검사를 기다린다.

| 소켓 | 옵션 |
|---|---|
| DEALER | `ZMQ_ROUTING_ID` = 자기 sid(8바이트, big-endian), `ZMQ_IMMEDIATE=1`, `ZMQ_PROBE_ROUTER=1`, `ZMQ_SNDHWM` = `sndhwm` |
| ROUTER | `ZMQ_ROUTER_MANDATORY=1`, `ZMQ_ROUTER_HANDOVER=1`, `ZMQ_PROBE_ROUTER=1`, `ZMQ_SNDHWM` = `sndhwm` |
| inproc PULL, PUSH | HWM 0(한도 없음): link 스레드는 막히지 않으므로 큐는 비워진다 |
| 모두 | `ZMQ_LINGER` 1000 ms. 모든 송신은 `ZMQ_DONTWAIT`를 쓴다 |

`link_options` 기본값: `ping_interval` 1000 ms, `dead_after` 5000 ms, `sndhwm` 10000 메시지, `io_threads` 1.
`init_instance`는 ZeroMQ가 한도 없음으로 받는 `sndhwm` 0을 거부한다.
각 쪽의 `dead_after`는 상대 쪽의 `ping_interval`보다 길어야 한다. 한가한 상대의 소식은 PING으로만 온다.

송신과 수신:

- 샤드는 자기 `link_sender`로 보낸다. `make_sender()`가 `init_instance()` 뒤, `start()` 전에 샤드마다 하나씩
  만든다.
- `link_sender::send(peer, generation, batch)`는 묶음을 복사하지 않고 `inproc://link.<own sid>`로 옮긴다: 프레임
  둘, 머리(상대 sid, 그다음 generation, 호스트 바이트 순서)와 묶음. 빈 묶음은 보내지 않는다.
- 상대의 generation은 그 연결의 이름이다. 첫 up에서 1이고 up마다 하나씩 는다. `on_peer_up(sid, generation)`이
  알려 준다.
- link 스레드에서 버려지는 것(debug 로그). 샤드는 그것을 `on_peer_down`으로 안다:
  - 살아 있지 않은 상대에게 가는 묶음;
  - generation이 상대의 지금 것이 아닌 묶음: 앞선 연결을 위해 만든 것이다.
- 한 번 깰 때 inproc 묶음을 많아야 256개 읽는다(`READS_PER_WAKE`). 읽은 뒤 `link_coalescer`가 그것을 상대마다
  합친다:
  - 도착 순서대로, 메시지 하나에 `link::MAX_BATCH_BYTES`까지;
  - `MAX_BATCH_BYTES` 이상인 묶음은 혼자 간다;
  - 혼자인 묶음은 복사 없이 제 메시지로 간다. 여럿은 새 메시지 하나에 복사한다.
- 합친 메시지도 와이어에서는 묶음 하나, `[u32 len][record]...`다. 받는 쪽은 구별할 수 없다.
- 잘못된 레코드는 그 메시지의 나머지를 버리게 한다. 그 뒤에 합친 묶음도 함께 버린다. 보내는 쪽의 버그만 이를
  일으킨다.
- 거부된 송신은 상대를 죽었다고 선언한다. 그 비우기에서 그 상대의 남은 묶음은 보내지 않는다.
- `link_handler` 호출은 link 스레드에서 돈다: `on_peer_up`, `on_peer_down`, `on_batch`, `on_tick`(깰 때마다,
  적어도 `ping_interval`마다).
- `on_batch`는 메시지를 하나씩 통째로 받는다. 거기에는 샤드 묶음이 여럿 있을 수 있다. 연결 알림, PING, PONG은
  거기 오지 않는다.
- handler 호출 안에서 `send_now(peer, batch)`는 복사해 곧바로 보내고, `peer_alive(peer)`가 답한다.

생존:

- `ZMQ_PROBE_ROUTER`가 있으면 ZeroMQ는 새 연결마다 빈 메시지, 곧 연결 알림을 보낸다. 양쪽이 모두 켜므로
  각자 상대의 것을 받는다.
- 연결 알림이 상대를 살린다: `on_peer_up`.
- 살아 있는 상대의 연결 알림은 새 상대다: `on_peer_down` 다음 `on_peer_up`. 재시작한 프로세스와 짧은 네트워크
  끊김이 똑같이 보인다.
- `ping_interval`마다 살아 있는 모든 상대에게 PING이 간다. PING에는 곧바로 PONG으로 답한다. 살아 있지 않은
  상대에게는 아무것도 보내지 않는다.
- 상대가 죽은 것으로 보는 때:
  - `dead_after` 동안 아무것도 오지 않았다(모든 메시지가 센다);
  - 그 상대로의 송신이 거부되었다(`EAGAIN`, `EHOSTUNREACH`).
- 상대로 가는 큐에는 많아야 `sndhwm`개 메시지가 있다. 메시지는 그보다 큰 레코드 하나만 싣지 않으면
  `link::MAX_BATCH_BYTES` 이하다. 그래서 상한은 기본값으로 상대마다 약 10000 × 256 KiB ≈ 2.5 GiB다. 그 밖의 바이트
  한도는 없다.
- 거부된 `send_now`는 false를 돌려준다. `on_peer_down`은 지금의 handler 호출이 돌아온 뒤에 온다.
- 모든 `on_peer_down`은 `on_peer_up` 뒤에 오고, 첫 번째 뒤의 모든 `on_peer_up`은 앞선 것의 `on_peer_down` 뒤에
  온다. `stop`과 `start`를 사이에 두어도 그렇다.
- dealer에서 뒷단이 죽으면: `on_peer_down`. 그 DEALER는 linger 0으로 닫는다. 큐에 남은 것은 옛 연결의 것이기
  때문이다. 새 DEALER가 새 연결을 만들고, 양쪽이 새 상대로 본다.
- dealer의 handshake 기한: DEALER를 connect한 뒤(`start` 또는 재연결) `dead_after` 안에 연결 알림이 없는 뒷단에는
  새 DEALER를 연다.
  - 처음 한 번은 info, 그 뒤의 재시도는 debug로 로그한다. 돌지 않는 뒷단이 로그를 넘치게 하지 않는다.
- router에서 gateway가 죽으면: `on_peer_down`. PONG을 포함해 아무것도 보내지 않는다. 다음 연결 알림이 올
  때까지 그 메시지는 버려진다. gateway는 조용함을 보고 다시 연결한다.
- 잘못된 메시지(`docs/protocol.ko.md` 17.4)는 `on_batch`의 `link::protocol_error`를 포함해 로그를 남기고(error,
  상대와 크기) 나머지를 버린다. 상대의 상태는 바뀌지 않는다.
- 로그를 남기고 버리는 것:
  - 살아 있지 않은 상대의 묶음(warn);
  - 살아 있지 않은 상대의 PING이나 PONG(debug): 죽은 gateway는 조용함을 볼 때까지 PING을 계속한다;
  - 8바이트가 아닌 routing id에서 온 모든 메시지(warn).
- handler의 그 밖의 예외는 버그다. 잡지 않으며 프로세스가 끝난다.

생명주기:

| 메서드 | 하는 일 |
|---|---|
| `init_instance` | 옵션을 검사하고, context와 inproc 소켓을 만들고, ROUTER를 bind한다. 어떤 뒷단에도 connect하지 않는다. 실패하면 `std::runtime_error` |
| `start` | DEALER를 connect하고 link 스레드를 시작한다. `stop` 뒤에도 된다. 실패하면(예: 잘못된 endpoint) `std::runtime_error`를 던지고 연결을 남기지 않는다 |
| `stop` | 그 전에 샤드가 넘긴 것을 보내고 join한 뒤, DEALER를 linger를 두고 닫는다. ROUTER는 남는다. 비우는 동안 handler는 부르지 않는다. 다음 `start`는 먼저 비우는 동안 죽었다고 선언된 상대(거부된 송신)와, dealer에서는 살아 있던 모든 상대의 `on_peer_down`을 알린다. `start` 전에도, 두 번 불러도 안전하다 |
| `exit_instance` | `stop`을 부르고, 남은 소켓(ROUTER, sender의 것도)과 context를 닫는다. 두 번 불러도 안전하다. 그 뒤 sender는 쓸 수 없다 |

통계 줄:

`stop`은 join한 뒤 한 줄(info)을 로그한다. `<prefix>`는 `[link <own sid>] `다.

```
<prefix>stats wakes=W inproc_batches=I dropped_batches=D sent_messages=SM sent_bytes=SB received_messages=RM received_bytes=RB
```

| 키 | 세는 것 |
|---|---|
| `wakes` | `zmq_poll`이 돌아온 횟수 |
| `inproc_batches` | inproc PULL에서 읽은 묶음 |
| `dropped_batches` | 그중 살아 있지 않은 상대의 것이나 옛 generation용으로 만든 것 |
| `sent_messages`, `sent_bytes` | 상대의 소켓이 받아들인 묶음 메시지. 하나에 inproc 묶음이 여럿 있을 수 있다. PING, PONG, 연결 알림은 세지 않는다 |
| `received_messages`, `received_bytes` | `on_batch`에 넘긴 묶음 메시지 |

- 거부된 송신이 없으면 (`inproc_batches` − `dropped_batches`) / `sent_messages`가 메시지 하나에 든 inproc 묶음의
  평균 수다.
- 거부된 송신에 든 묶음과 그 때문에 보내지 않은 묶음은 `inproc_batches`에는 세지만 `sent_messages`에도
  `dropped_batches`에도 세지 않는다.
- 수는 hub가 생성된 뒤로 누적한다. 다시 시작해도 초기화하지 않는다.
- `link_hub::stats()`는 link 스레드가 돌지 않을 때 이것을 반환한다.

### proto

`.proto` 파일과 protoc 생성 코드의 정적 라이브러리.

- 서버의 환경 파일: `echo_config.proto`, `gateway_config.proto`, 그리고 모든 서버가 가지는 섹션(`log_config`,
  `link_config`)을 담은 `base_config.proto`. 이것들은 와이어에 실리지 않는다.
- 이것들의 protobuf 패키지는 `wirecore.config`(C++ `wirecore::config`)다. 그래서 타입 이름을 대는 JSON 파싱 에러는
  `wirecore.config.<message>`라고 한다. 패키지는 필드 이름과 JSON 키를 바꾸지 않는다.
- 클라이언트 메시지는 애플리케이션의 것이고 그 자신의 proto 라이브러리에 있다. `wire_test`는 테스트용 사본
  `tests/wire_test.proto`를 스스로 컴파일한다.

- 생성 코드는 커밋하지 않는다. CMake는 `<build>/wirecore/proto/gen`, VS는 `build\vs\gen`에 둔다.
- 사용하는 쪽은 `#include "base_config.pb.h"`라고 쓴다.
- 클라이언트 메시지는 패키지와 메시지 이름이 msgid를 결정한다. **이름을 바꾸면 와이어 계약이 바뀐다.**
- 클라이언트 메시지의 `.proto` 규약(`docs/protocol.ko.md` 8절):
  - proto2, 소문자 snake_case, 접미사 `_req`/`_res`/`_noti`.
  - 응답의 첫 필드는 `required int32 error_code_ = 1`.
  - 에러 코드는 도메인별로 100 단위 범위(1-99 시스템, 100- 인증, 200- 로비 ...).
- `.proto`를 추가하면 `wirecore/proto/CMakeLists.txt`의 `WIRECORE_PROTO_FILES`, `wirecore_proto.vcxproj`의
  `CustomBuild`/`ClCompile`, `.filters`도 고친다.

### app

모든 서버 프로세스가 공유하는 것.

| 파일 | 담는 것 |
|---|---|
| `server_config.h` | `config_error`, `read_config_file`(protobuf JSON, 모르는 키는 거부), 명령줄(`--ip`, `--sid`, `--config`), `base_config.proto`의 `log`와 `link` 섹션. 문제는 모두 한 번에 알린다 |
| `stop_signal.h` | `stop_signal`: SIGINT/SIGTERM handler를 걸고 올 때까지 블로킹한다 |

### backend

뒷단 서버들이 공유하는 것. 뒷단에는 클라이언트 연결이 없고 gateway에서 오는 레코드만 있다.

| 파일 | 담는 것 |
|---|---|
| `backend_sessions.h` | `backend_sessions<T>`, (gateway sid, tunnel, ctx)를 키로 하는 세션들. 스레드 하나가 쓴다 |
| `shard_service.h` | `shard_service`, 샤드 하나의 응용 로직. `service_session`, `close_reason` |
| `backend_shard.h` | `backend_shard`: 스레드 하나의 `io_context`, 그 세션, 그 서비스, gateway마다의 묶음 |
| `backend_server.h` | `backend_server`: 샤드들, 그리고 프로세스 `link_hub`(role router)의 `link_handler` |
| `backend_app.h` | `backend_app`, 프로세스: 명령줄, 환경 파일, 로거, 샤드, link ROUTER, 시그널 대기 |

`backend_sessions`:

- `open`은 세션을 만든다. 같은 키를 다시 열면 새 세션이다.
- `find`는 세션을 반환하고, 그 세션에게서 들은 것으로 센다.
- `close`는 하나를 지운다. `take`는 하나를 지우고 그 값을 반환한다.
- `take_gateway`, `take_expired(now)`, `take_all`은 세션을 지우고 키와 함께 반환한다.
- `drop_gateway`와 `expire(now)`는 같은 일을 하고 수와 키를 반환한다.

스레드:

- `threads`개의 샤드(1..256). 각각 스레드 하나와 `io_context` 하나.
- 세션은 평생 샤드 `session_key_hash{}(key) % threads`에 산다.
- `session_key_hash`는 splitmix64 finalizer이며 모든 플랫폼에서 같다. gateway는 차례로 늘어나는 ctx 값을 뒷단들에
  round-robin으로 나눠 주므로, 항등 해시라면 쓰이지 않는 샤드가 생긴다.
- link 스레드 하나. 세션은 만지지 않는다.

link에서 샤드로(`backend_server`, link 스레드에서):

- `on_batch`는 gateway 묶음을 키의 샤드별로 나눠 레코드를 gateway와 샤드마다 쥔다. post는 하지
  않는다.
- 쥔 레코드는 다음 때에 레코드가 있는 gateway와 샤드마다 post 하나로 나간다(`post_held`):
  - `on_tick`이 돌 때. 깰 때마다 그 끝이다;
  - `on_peer_up`이나 `on_peer_down`이 불릴 때. 자기 post보다 먼저다.
- 그래서 한 번 깬 동안 gateway마다, 샤드마다 묶음을 많아야 하나 post한다. post는 많아야 gateway 수 × 샤드 수다.
  단 그 깸에서 up이나 down이 쥔 레코드를 일찍 post하면 그렇지 않다. 한 번 깬 동안 여러 gateway의 메시지가 섞여
  와도 post는 늘지 않는다.
- 샤드는 각 gateway의 레코드를 그 순서대로 받는다.
- link hub는 깰 때마다 그 마지막 `on_batch` 뒤에 `on_tick`을 부른다. 루프를 끝내는 깸에서도 그렇다. link 스레드가
  기다리는 동안 쥔 레코드는 없다.
- tunnel id가 32 이상인 레코드는 무시한다(warn). FAILED, CLOSE, MULTICAST도 무시한다(debug).
- `link::protocol_error`가 나면 잘못된 레코드 앞의 레코드는 쥔 채로 남아 다음 계기에 post한다.
- `on_peer_up(sid, generation)`과 `on_peer_down(sid)`는 그 gateway에서 이미 받은 레코드 뒤에 모든 샤드로 post한다.
  샤드는 gateway의 up을 그 첫 레코드보다 먼저 처리한다.

샤드에서의 레코드:

| 레코드 | 세션이 있을 때 | 없을 때 |
|---|---|---|
| CONNECT | `on_close(replaced)`, 그다음 없을 때처럼. detach된 세션이면 CONNECT로 답하고, 그다음 `on_reattach` | CONNECT로 답하고, 하나를 열고, 그다음 `on_open` |
| DATA | `on_data` | DISCONNECT로 답한다 |
| KEEPALIVE | 유지한다. 답은 없다 | DISCONNECT로 답한다 |
| DISCONNECT | `on_close(disconnect)`. linger 시간이 있으면 detach하고 `on_detach`를 부른다. 답은 없다 | 아무것도 하지 않는다 |

- `session_timeout` 동안 조용한 세션은 DISCONNECT 레코드와 `on_close(timeout)`를 받는다.
- 샤드마다 `steady_timer`가 `min(session_timeout / 4, 1 s, linger / 4)`마다, 최소 1 ms 간격으로 살핀다.
  `linger / 4` 항은 linger 시간이 있을 때만 든다.
- gateway down: 그 gateway를 기다리던 레코드를 버리고, 그다음 그 gateway의 모든 세션이 `on_close(gateway_down)`를
  받는다. 세션이 있었으면 샤드는 `shard <i>: gateway <sid> down, dropped <n> sessions`(info)를 로그한다.
- 서비스는 `send_data`, `send_multicast`(ctx 오름차순), `close_session`(CLOSE 레코드),
  `disconnect_session`(DISCONNECT 레코드)을 부른다. 뒤의 둘은 그다음 `on_close(closed_by_service)`를 부른다.
- `session_count`는 살아 있는 세션과 detach된 세션을 센다.
- `on_close`는 열린 세션마다 한 번, 그 샤드 스레드에서 온다. 세션은 이미 표에서 빠졌고, 그 `service_session`은
  호출 뒤에 파괴된다.
- 샤드는 서비스를 부르기 전에 묶음 전체를 파싱한다. 잘못된 레코드는 묶음의 나머지를 버린다(error 로그).
- 샤드는 서비스 콜백의 예외를 잡지 않는다. 그래서 예외는 프로세스를 끝낸다.

Linger(`backend_server_options::linger`, 키 `linger_ms`. 0은 끔):

- 클라이언트가 터널을 다시 여는 동안, 서비스가 세션에 보관하는 것(로그인 등)을 유지한다.
- detach된 세션은 `service_session`을 유지한다. `on_data`는 받지 않는다.

| detach된 세션에 | 샤드 |
|---|---|
| CONNECT | 다시 살리고, CONNECT로 답하고, 같은 `service_session`으로 `on_reattach` |
| DATA, KEEPALIVE | 모르는 키처럼 DISCONNECT로 답한다. detach된 채로 남는다 |
| linger 시간이 끝남 | 다음 sweep에 `on_close(linger_ended)`. 레코드 없음 |
| 그 gateway가 내려가거나 server가 멈춤 | `on_close(gateway_down)`. 레코드 없음 |
| `send_data` | 버린다 |
| `close_session`, `disconnect_session` | `on_close(closed_by_service)`. 레코드 없음 |
| `session_timeout` | 적용하지 않는다. 닫힌 터널에는 KEEPALIVE가 오지 않는다 |

- 샤드는 `send_multicast`를 ctx별로 거르지 않는다. 터널이 닫힌 수신자는 gateway가 무시한다. detach된 세션에 보내면
  안 되는 서비스는 `on_detach`에서 자기 목록에서 뺀다.

샤드에서 gateway로:

- 샤드는 gateway마다 묶음 하나를 가진다. 살아 있지 않은 gateway로 가는 레코드는 버린다(debug).
- 묶음은 샤드의 flush에 간다. gateway의 `want_flush`처럼 이미 쌓인 핸들러들 뒤에 post 하나.
- `link::MAX_BATCH_BYTES`를 넘기게 할 레코드 앞에서는 바로 간다. 그보다 큰 레코드는 혼자 간다.
- 모든 묶음은 샤드의 마지막 `on_gateway_up`에서 온 generation을 단다. 끝난 연결을 위해 만든 묶음은 link 스레드가
  버린다.

`backend_server`:

| 메서드 | 하는 일 |
|---|---|
| 생성자 | 샤드와 샤드마다 서비스 하나를 만든다. `threads`가 0이거나 256보다 크거나, `session_timeout`이 0 이하이거나, `linger`가 음수이거나, 팩토리가 nullptr을 반환하면 `std::invalid_argument` |
| `init_instance(hub)` | 샤드마다 `make_sender` 한 번 |
| `start` | 만료 타이머와 샤드 스레드. `link_hub::start` 전에 |
| `stop` | 각 샤드가 모든 세션에 `on_close(gateway_down)`를 주고, 묶음을 넘기고, 멈춘다. 그다음 샤드 스레드를 join한다. 두 번 불러도 안전하다 |
| `log_stats` | 통계 줄을 쓴다. `stop`과 `link_hub::stop` 뒤에만 부른다 |

`backend_app`:

| 메서드 | 하는 일 | 실패 시 종료 코드 |
|---|---|---|
| `pre_init_instance` | 명령줄과 파일을 읽고 로거를 시작한다 | 1 |
| `init_instance` | 샤드와 그 서비스, hub를 만들고, ROUTER를 bind하고, 샤드마다 sender 하나 | 2 |
| `start` | SIGINT/SIGTERM handler를 걸고, 샤드 스레드를, 그다음 link 스레드를 시작한다 | 3 |
| `wait` | SIGINT나 SIGTERM까지 블로킹한다 | |
| `stop` | 아래 1-4단계 | |
| `exit_instance` | 아래 5-7단계 | |

정지 순서:

1. 각 샤드가 세션을 `on_close(gateway_down)`로 닫고 묶음을 sender에 넘긴다.
2. 샤드 스레드를 join한다.
3. `link_hub::stop`이 샤드가 넘긴 것을 보내고 link 스레드를 join한다. 그 사이에 link 스레드가 멈춘 샤드에 post한
   것은 실행되지 않고 `io_context`와 함께 사라진다.
4. `backend_server::log_stats`. link 스레드가 join되었으므로 그 카운터를 읽을 수 있다.
5. `link_hub::exit_instance`.
6. `backend_server`와 그와 함께 모든 서비스가 파괴된다.
7. 로거가 마지막에 멈춘다. 그래서 서비스의 소멸자도 로그를 쓸 수 있다.

통계 줄(info)은 link hub의 줄("link" 참고) 뒤에 나온다: link 스레드의 줄 하나, 이어서 샤드마다 하나.

```
[backend] link stats records_in=R shard_posts=P
[backend] shard N stats batches_in=.. records_in=.. flushes=.. batches_out=.. records_out=..
```

| 키 | 세는 것 |
|---|---|
| `link stats records_in` | `on_batch`가 샤드로 나눈 레코드 |
| `shard_posts` | 샤드로 레코드 묶음을 `asio::post`한 횟수 |
| `batches_in` | 샤드의 `on_link_batch` 호출 |
| shard `records_in` | 그 묶음들의 레코드 |
| `flushes` | 묶음을 하나 이상 보낸 flush |
| `batches_out` | `link_sender`에 넘긴 묶음 |
| `records_out` | 나가는 묶음에 덧붙인 레코드. CONNECT 같은 답도 포함한다 |

수는 생성된 뒤로 누적한다.
`records_in`과 `shard_posts`에는 이미 멈춘 샤드로 post한 것도 들어간다.
그래서 종료할 때는 link의 합계가 샤드 합보다 클 수 있다.

실행 파일은 자기 `<server>_config` 파일을 읽는 함수(`wirecore_app`의 `read_config_file`을 쓴다)와 `(shard_index,
backend_config)`에서 샤드마다의 `shard_service`를 만드는 함수를 준다.
앞의 함수는 자기 키의 문제를 `backend_file::problems`에 담아, 나머지 문제와 함께 알려지게 한다.
스키마에 `linger_ms` 키가 있는 서버는 그 값을 `backend_file::linger_ms`에 담는다. 시작할 때의 설정 줄에
`linger=<ms>ms`가 나온다.

### echo

echo 서비스(`wirecore/echo/`): `EchoServer`의 `shard_service`이자 서비스의 예다. 자기 타깃이므로
`wirecore_backend`는 echo 헤더를 include하지 않는다.

| 파일 | 담는 것 |
|---|---|
| `echo_service.h` | `echo_service`; `echo_mode`; `echo_options`; `read_echo_options`; `read_shard_hash` |

`echo_service`는 DATA마다 `mode`가 정한 일을 한다. 그 밖의 레코드는 샤드가 처리한다("backend").

| `mode` | DATA의 처리 |
|---|---|
| `echo` | 같은 페이로드의 DATA |
| `sink` | 답하지 않는다 |
| `multicast` | 보낸 쪽의 그룹(보낸 쪽 포함)의 모든 세션에게 그 페이로드 |

multicast 그룹:

- 샤드마다 자기 그룹이 있다. 그래서 그룹은 샤드를 넘지 않는다.
- 새 세션은 마지막 그룹이 `group_size` 미만이면 거기에 들어가고, 아니면 새 그룹을 만든다.
- 닫힌 세션은 그룹에서 빠진다. 앞선 그룹에 남긴 빈자리는 채우지 않는다.
- DATA 하나는 그룹의 (gateway, tunnel)마다 MULTICAST 레코드 하나이고, ctx는 오름차순이다.

멈출 때 샤드마다 `echo: shard <i> data records received=<n>`(info)을 로그한다. 모든 mode에서 서비스에 닿은 DATA 레코드
수다. 측정은 이 줄들을 더한다.

`read_shard_hash`는 `echo_config.proto`에만 있는 키인 `shard_hash`를 읽는다. `EchoServer`의 loader가 그 결과를
`backend_file::shard_hash`에 담는다.

### EchoServer

gateway를 시험하고 측정하는 데 쓰는 뒷단.
사용법: `EchoServer [--ip <address>] [--sid d.i.t.id] --config <file.json>`.

- 명령줄은 인스턴스의 정체다: `--ip`(IPv4, 기본 `0.0.0.0`), `--sid`(기본 `0.0.11.1`), `--config`. 나머지는 파일에
  있다. `EchoServer/echo_config.example.json`에 모든 키가 있다.
- link ROUTER는 `tcp://<ip>:<bind_port>`에 bind한다.
- DATA의 처리는 `mode`가 정한다("echo").
- Ctrl+C, SIGINT, SIGTERM이 종료 코드 0으로 멈춘다.

| 키 | 기본값 | 범위 |
|---|---|---|
| `log.level` | `info` | trace, debug, info, warn, error, fatal, off |
| `log.dir` | 비어 있음: 파일 로그 없음 | 폴더 |
| `log.console` | true | |
| `link.ping_interval_ms` | 1000 | 0 = 기본값 |
| `link.dead_after_ms` | 5000 | 0 = 기본값. `ping_interval_ms`보다 길어야 한다 |
| `link.sndhwm` | 10000 메시지 | 0 = 기본값 |
| `link.io_threads` | 1 | 1..64, 0 = 기본값 |
| `bind_port` | 없음, 필수 | 1..65535 |
| `session_timeout_ms` | 15000 | 0 = 기본값 |
| `threads` | 샤드 1개 | 1..256, 0 = 기본값 |
| `mode` | `echo` | echo, sink, multicast |
| `group_size` | 세션 100개 | 1..65535, 0 = 기본값 |
| `shard_hash` | `mixed` | mixed, identity. identity는 측정 전용이다 |

`session_timeout_ms`는 클라이언트 세션 timeout의 3배다. gateway가 클라이언트 하트비트(3초)마다 KEEPALIVE를 보내기
때문이다.
그 하트비트보다 여유 있게 길어야 한다. `backend_app`은 `lpn::HEARTBEAT_INTERVAL`의 두 배(6000 ms)보다 짧으면
시작할 때 경고한다.

### gateway

라이브러리로서의 gateway. 레코드: `docs/protocol.ko.md` 17절.

| 파일 | 담는 것 |
|---|---|
| `gateway_app.h` | `gateway_app`, 프로세스("GatewayServer" 참고)와 `load_gateway_config` |
| `gateway_server.h` | `gateway_options`, `gateway_server`: 샤드, 클라이언트 acceptor, `link_hub` 하나(role dealer) |
| `gateway_shard.h` | `gateway_shard`: 스레드 하나의 `io_context`, 그 세션들, 뒷단 표 사본, 뒷단마다의 묶음 |
| `gateway_session.h` | `gateway_session`: 클라이언트 연결 하나와 그 터널 표 |
| `backend_table.h` | `backend_table`: 설정된 뒷단, 그중 살아 있는 것, 터널의 뒷단 고르기 |
| `gateway_link.h` | `gateway_link`: `link_handler`. link 스레드에서 돈다 |

스레드:

- 샤드 `threads`개(1..256), 각각 스레드 하나와 `io_context` 하나. 세션은 샤드 하나에 산다. 샤드 0이 accept하고
  소켓을 round robin으로 나눠 준다.
- link 스레드 하나. 세션은 만지지 않는다.

ctx:

- `(shard index << 24) | slot`. slot은 샤드마다의 24비트 카운터다. 1에서 시작하고 쓰는 중인 slot은 건너뛴다.
- ctx는 그 샤드에 연결이 16,777,215개 더 온 뒤에야 다시 나온다. 그보다 큰 `max_sessions`는 거부한다.

클라이언트 수신(`gateway_session::run`):

- `async_read_some` 한 번이 소켓에 있는 것을 다 세션의 `lpn::frame_reader`로 가져온다.
- 그 안의 완성된 프레임은 모두 그 핸들러 하나에서 `on_frame`으로 간다.
- 그래서 클라이언트 세그먼트 하나의 프레임은 같은 샤드 flush에 들어간다: 뒷단마다 묶음 하나, 그 답장은 `writev`
  하나. 완료마다 프레임 하나를 읽으면 샤드의 flush가 한 세그먼트의 두 프레임 사이에서 돌게 된다.
- 버퍼는 세션마다 1 KiB에서 시작한다(`frame_reader::INITIAL_CAPACITY`).
- 버퍼보다 큰 프레임은 버퍼를 정확히 그 프레임 크기로 키운다. 버퍼의 모든 바이트를 넘기면 다시 1 KiB로
  줄어든다.
- `read_frame`의 길이 검사(`MAX_FRAME_SIZE`, 헤더보다 짧음)는 길이의 4바이트가 들어오는 즉시, 버퍼가 자라기 전에
  돈다.
- 세션을 닫는 프레임은 그 읽기의 나머지를 버린다.
- `last_recv_`(워치독)는 프레임을 하나 이상 완성한 읽기마다 갱신한다. 부분 프레임은 갱신하지 않는다. 그래서
  패킷을 끝내 완성하지 않는 클라이언트는 `session_timeout` 뒤에 닫힌다.
- 부분 프레임이 남은 채 EOF가 오면 세션을 `eof`로 닫는다.

샤드에서 뒷단으로:

- 세션은 자기 샤드의 그 뒷단 묶음에 레코드를 덧붙인다(`gateway_shard::to_backend`).
- 샤드의 flush(클라이언트 쓰기와 같은 post)에서 샤드는 레코드가 있는 뒷단마다 `link_sender::send`를 한 번
  부른다.
- `link::MAX_BATCH_BYTES`를 넘기게 할 레코드 앞에서는 묶음을 바로 보낸다.
- 모든 묶음은 샤드가 처리한 마지막 `on_backend_up`에서 온 그 뒷단 연결의 generation을 단다.
- `on_backend_down`에서 샤드는 그 뒷단을 아직 기다리는 레코드를 버린다. down 전에 넘긴 묶음은 옛 generation을
  달고 있어서, 뒷단이 새 연결로 다시 살아나면 link 스레드가 버린다. 죽기 전에 만든 묶음은 뒷단의 다음 연결에
  닿지 않는다.
- 그래서 gateway가 터널을 닫거나 실패시킨 뒤에는, 그 전의 레코드가 그 닫힘을 보지 못한 뒷단 연결에 닿지 않는다.
  gateway가 이미 터널을 닫았는데 클라이언트가 연결되어 있다고 믿는 뒷단 세션은 없다.
- 뒷단 샤드도 gateway로 가는 묶음에 같은 식으로 generation을 단다("backend", "샤드에서 gateway로").

뒷단에서 샤드로:

- `gateway_link::on_batch`는 묶음을 `ctx >> 24`로 나눠 샤드마다 묶음 하나를 post한다.
- MULTICAST는 샤드마다 그 샤드의 ctx를 담은 MULTICAST 하나가 된다. 페이로드는 샤드마다 한 번 복사한다.
- 샤드는 MULTICAST마다 LPN DATA 프레임 하나를 인코딩하고, 그 수신자들이 버퍼를 공유한다.
- `link::protocol_error`가 나도 잘못된 레코드 앞의 레코드는 post한다.

뒷단 고르기(`backend_table::pick`). 샤드마다 자기 사본을 가지고 락 없이 읽는다.

- 그 터널의 anycast(id 0, type 0이거나 터널 id): 그 type의 살아 있는 뒷단을 round robin으로.
- 그 밖의 sid: 그 뒷단. 설정에 있고, 살아 있고, 터널의 type일 때만.
- `on_peer_up`과 `on_peer_down`은 그 뒷단에서 이미 post한 묶음 뒤로 모든 샤드에 post한다. 살아 있지 않은
  뒷단에는 새 터널이 열리지 않는다.
- `on_peer_down`이면 모든 샤드가 그 뒷단에 바인딩된 터널을 그 뒷단에 레코드 없이 닫는다. `open`은 LPN
  DISCONNECT, `opening`은 LPN FAILED를 받는다. 클라이언트의 다음 CONNECT나 DATA가 터널을 다시 연다.
- `gateway_server::backends_up()`은 그 post 뒤에 살아 있는 뒷단을 센다.

터널 표, 터널마다 항목 하나: `closed`, `opening`(CONNECT 레코드를 보냄), `open`(뒷단이 답함).

| 클라이언트에서 | 터널 | gateway |
|---|---|---|
| CONNECT | closed | `pick`. 없으면 LPN FAILED. 있으면 CONNECT 레코드, `opening` |
| CONNECT, anycast이거나 지금의 뒷단 | opening | 아무것도 하지 않는다. LPN CONNECT는 뒷단의 답과 함께 간다 |
| CONNECT, anycast이거나 지금의 뒷단 | open | 바로 LPN CONNECT. 뒷단에는 아무것도 보내지 않는다 |
| CONNECT, 다른 뒷단 | opening, open | `pick`. 없으면 LPN FAILED, 터널은 그대로. 있으면 예전 뒷단에 DISCONNECT 레코드, 새 뒷단에 CONNECT 레코드, `opening` |
| DATA, 1-3바이트 페이로드 | 모두 | 연결을 닫는다(`payload too short`) |
| DATA, 빈 페이로드 | 모두 | 아무것도 하지 않는다(생존) |
| DATA | closed | 패킷의 sid로 CONNECT처럼 연다. DATA 레코드가 같은 묶음에서 뒤따른다 |
| DATA | opening, open | 터널의 뒷단으로 DATA 레코드. 패킷의 sid는 보지 않는다 |
| DISCONNECT, 뒷단의 sid이거나 anycast | opening, open | DISCONNECT 레코드, `closed`, LPN DISCONNECT |
| DISCONNECT, 그 밖 | 모두 | 무시한다(warn) |
| 하트비트 | | 바로 답한다. `open`인 터널(`opening`은 아님)마다 그 뒷단으로 KEEPALIVE 레코드, 다음 묶음에 |

| 뒷단에서 | gateway |
|---|---|
| CONNECT, 터널이 그 뒷단으로 열리는 중 | `open`, 뒷단의 sid로 LPN CONNECT |
| DATA, 터널이 그 뒷단으로 열리는 중이거나 열림 | 뒷단의 sid로 LPN DATA |
| MULTICAST | 터널이 그 뒷단으로 열리는 중이거나 열린 모든 수신자에게 LPN DATA |
| DISCONNECT | `closed`, LPN DISCONNECT. 레코드를 돌려보내지 않는다 |
| FAILED, 터널이 열리는 중 | `closed`, 뒷단의 sid로 LPN FAILED |
| FAILED, 터널이 열림 | DISCONNECT로 받는다(warn) |
| CLOSE | 연결을 닫는다. 열리는 중이거나 열린 다른 터널의 뒷단에 DISCONNECT 레코드를 보내고, 보낸 뒷단에는 보내지 않는다 |
| KEEPALIVE | 무시한다(debug). gateway에서 뒷단으로만 간다 |

- 터널 id가 32 이상이거나, ctx에 세션이 없거나, 터널이 보낸 뒷단으로 열리는 중이거나 열려 있지 않은 레코드는
  무시한다(debug).
- 뒷단의 옛 연결에서 온 레코드는 그 `on_backend_down` 앞에, 새 연결에서 온 것은 그 `on_backend_up` 뒤에 post된다.
  반대 방향은 generation이 맡는다("샤드에서 뒷단으로").
- 터널마다의 generation은 없다. 같은 연결에서 터널이 닫혔다가 같은 뒷단으로 다시 열리면, 닫히기 전의 레코드는 새
  터널의 것으로 받는다.
- MULTICAST는 수신자마다 따로 확인한다. 나머지는 그래도 받는다.
- 닫히는 세션(EOF, 오류, timeout, 송신 큐 초과, 종료)은 열리는 중이거나 열린 모든 터널에 DISCONNECT 레코드를
  보낸다.
- 뒷단 세션 하나는 터널 하나다(`docs/protocol.ko.md` 17.2). 그래서 서비스가 거기에 보관하는 것(로그인 등)은 터널이
  닫히면 끝나고, 다시 연 터널은 새 세션이다. linger 시간이 있으면("backend") 그 시간이 끝날 때 끝나고, 그 전에 다시
  연 터널은 같은 세션을 돌려받는다.
- strandwire의 `session`에서 그대로 둔 것: 송신 큐 한도, writev 묶음, `ENOBUFS` 재시도, 워치독, 하트비트 응답.

`gateway_server`:

| 메서드 | 하는 일 |
|---|---|
| 생성자 | 옵션을 검사하고(`std::invalid_argument`), 샤드와 hub를 만든다. 아무것도 열지 않는다 |
| `init_instance` | OS 한도, bind와 listen, 그다음 `link_hub::init_instance`와 샤드마다 `link_sender` 하나. 어떤 뒷단에도 connect하지 않는다 |
| `start` | `link_hub::start`(뒷단으로 connect, link 스레드), 샤드 스레드, accept 루프. 실패하면 시작한 것을 멈춘다 |
| `stop` | 블로킹이며 이 순서다: 1. acceptor를 닫는다 2. 각 샤드가 세션을 닫는다(DISCONNECT 레코드) 3. 각 샤드가 묶음을 sender에 넘긴다 4. 샤드 스레드를 join하고 샤드마다 통계 줄을 로그한다 5. `link_hub::stop`이 넘긴 것을 보내고, join하고, DEALER를 닫는다 |
| `shard_stats` | 샤드마다 `gateway_shard_stats` 하나. `stop` 뒤에만 |
| `exit_instance` | `stop`, 그다음 `init_instance`의 역순으로 `link_hub::exit_instance`와 listen 소켓 |

- `stop`은 샤드 스레드나 link 스레드에서 부르면 안 된다. 1-4단계 동안 link는 돈다. 그때 post된 묶음은 세션을
  찾지 못한다.
- `link.self`와 `link.role`은 `sid`와 dealer로 정한다.

통계 줄(info)은 `stop`의 4단계에서 샤드마다 하나씩, link hub의 줄("link" 참고) 앞에 나온다.

```
[gateway] shard N stats reads=.. frames_in=.. writes=.. frames_out=..
```

| 키 | 세는 것 |
|---|---|
| `reads` | 바이트를 가져온 클라이언트 `async_read_some` 완료 |
| `frames_in` | `on_frame`에 넘긴 클라이언트 프레임 |
| `writes` | 오류 없이 끝난 클라이언트 `async_write` 완료 |
| `frames_out` | 그 쓰기에 든 프레임 |

- `frames_in / reads`는 클라이언트 읽기 하나당 프레임 수다. `frames_out / writes`는 `writev` 하나당 프레임 수다.
- 수는 생성된 뒤로 누적한다. 샤드 스레드만 바꾼다.

### GatewayServer

gateway 프로세스. 사용법: `GatewayServer [--ip <address>] [--sid d.i.t.id] --config <file.json>`.

- `--ip`는 클라이언트가 접속하는 IPv4 주소(기본 `0.0.0.0`), `--sid`는 gateway의 정체(기본 `0.0.2.1`)다. 나머지는
  파일에 있다. `GatewayServer/gateway_config.example.json`에 모든 키가 있다.
- Ctrl+C, SIGINT, SIGTERM이 종료 코드 0으로 멈춘다.

| 키 | 기본값 | 범위 |
|---|---|---|
| `log.*`, `link.*` | `EchoServer`와 같음 | `EchoServer`와 같음 |
| `listen.port` | 10000 | 1..65535, 0 = 기본값 |
| `listen.threads` | 샤드 1개 | 1..256, 0 = 기본값 |
| `listen.backlog` | 1024 | 0 = 기본값. OS 한도 이하 |
| `listen.max_sessions` | 1000 | 1..16,777,215, 0 = 기본값 |
| `session_timeout_ms` | 5000 | 0 = 기본값 |
| `backends[].sid` | 없음, 필수 | `domain.idc.type.id`. `type`은 0..31, `id`는 0이 아님. 같은 sid는 두 번 쓰지 않는다 |
| `backends[].endpoint` | 없음, 필수 | `tcp://<host>:<port>` |

`backends`에는 항목이 하나 이상 있어야 한다. 뒷단이 떠 있지 않은 것은 오류가 아니다. link가 계속 다시 연결한다.

`gateway_app`:

| 메서드 | 하는 일 | 실패 시 종료 코드 |
|---|---|---|
| `pre_init_instance` | 명령줄과 파일(또는 만들어 둔 `gateway_app_config`)을 받고 로거를 시작한다 | 1 |
| `init_instance` | `gateway_server`를 만든다: bind와 listen, link의 자원 | 2 |
| `start` | SIGINT/SIGTERM handler를 걸고 뒷단에 connect한 뒤 link 스레드, 샤드, accept 루프를 시작한다 | 3 |
| `wait` | SIGINT나 SIGTERM까지 블로킹한다 | |
| `stop` | `gateway_server::stop`: 세션이 닫히고 그 DISCONNECT 레코드가 나간 뒤에 link가 멈춘다 | |
| `exit_instance` | 서버와 로거를 푼다 | |

gateway는 listen 포트를 쥔 뒤, `start`에서만 뒷단에 연결한다. 뒷단은 sid의 route를 가장 새 연결에 넘기므로, bind할
수 없는 sid가 같은 두 번째 인스턴스는 뒷단에 닿으면 안 된다. 사용 중인 포트에 띄운 두 번째 인스턴스는 어떤 OS에서도
종료 코드 2로 끝난다.

### wire_test

서버 없이 도는 단위 테스트. **기대 바이트열이 곧 와이어 계약이다.**
`wirecore/lpn/`을 건드린 뒤 가장 먼저 돌린다. 기대값은 와이어를 의도적으로 바꿀 때만 고친다.
프레임워크 없이 `CHECK` 매크로뿐이다(실패하면 위치를 출력하고 코드 1로 끝난다).

확인 항목:

- big-endian 헬퍼.
- sid 조립/분해/텍스트/파싱.
- 공개된 FNV-1a 32비트 테스트 벡터 셋.
- 골든 패킷 셋의 전체 바이트열: NOOP 하트비트, LOBBY anycast CONNECT, `chat.login_req`를 담은 DATA.
  `chat` 메시지는 `tests/wire_test.proto`에서 온다.
- `docs/protocol.ko.md` 11절의 바이트 예시 16개와 8절의 msgid 값 12개(`test_documented_examples`).
- 디코드 거부: 짧은 터널 패킷, 터널 id ≥ 32, 헤더보다 짧은 것.
- `read_frame`이 너무 큰 프레임을 거부하는 것.
- 루프백 왕복.
- `frame_reader`:
  - 읽기 한 번에 든 프레임 셋이 순서대로 나온다.
  - 한 바이트씩 넣으면 각 프레임은 정확히 마지막 바이트에서 나온다.
  - 5000바이트 페이로드는 헤더에서 버퍼를 정확히 그 프레임 크기로 키우고, 그대로 디코드되며, 그 뒤 버퍼는
    `INITIAL_CAPACITY`로 돌아온다. 700바이트 읽기가 프레임 안에서 끝나도 그렇다.
  - 좋은 프레임 뒤의 `MAX_FRAME_SIZE`보다 큰 길이는 버퍼를 키우지 않고 던진다. 길이 1도 던진다.
- 디스패처 결과 다섯 가지와 중복 등록 예외.
- 퍼징(`test_fuzz`). 시드가 고정이라 모든 플랫폼이 같은 입력을 돌린다:
  - 임의 본문 20,000개에 `decode_body`: 각각 프레임이나 `protocol_error`로 끝난다. 디코드된 프레임은 같은 바이트로
    다시 인코드된다.
  - 변형한 메시지와 잡음 20,000개에 `dispatch`: 각각 `dispatch_result`로 끝나고, 다섯 가지가 모두 나온다.
- `utf8::is_valid`: UTF-8 한국어와 4바이트 문자는 통과. CP949 바이트, 잘린 시퀀스, overlong 형식, 서로게이트는 실패.

### link_test

서버 간 link 테스트: 메시지와 레코드 codec, libzmq 의존성, `link_coalescer`, `link_hub`.

codec과 libzmq:

- `docs/protocol.ko.md` 17.5절의 레코드 예제를 바이트 단위로 인코딩하고 다시 디코드한다. 본문이 없는
  control(CONNECT, DISCONNECT, FAILED, KEEPALIVE, CLOSE)도 고정한다.
- 잘못된 길이는 `link::protocol_error`를 던진다. 잘못된 레코드 앞의 레코드는 먼저 전달된다. control을 모르는 레코드(99, 32)는 건너뛰고 센다.
- `append_client`에 틀린 control, `append_multicast`에 ctx 0개나 65535개 초과는 `std::invalid_argument`를 던진다.
- sid `0.0.2.1`의 routing id. 5바이트 id는 sid가 아니다.
- `classify_message`: 빈 메시지는 연결 알림, `00`은 PING, `01`은 PONG, 5바이트 이상은 묶음. `02`, `FF`, 2-4바이트는
  잘못된 메시지다.
- `zmq_version`이 4.3.5다.
- `inproc://`로 이은 `PAIR` 소켓 둘 사이의 4바이트 왕복.

`link_coalescer`:

| 테스트 | 확인하는 것 |
|---|---|
| `test_coalescer_joins_in_order` | 상대 하나에 10, 20, 30 B: 묶음 하나, 항목 0, 1, 2, 60 B. 두 번째 `take`는 비어 있다 |
| `test_coalescer_splits_at_limit` | 100 KiB 세 번: 200 KiB(항목 0, 1), 그다음 100 KiB(항목 2) |
| `test_coalescer_large_batch_alone` | 10 B, `MAX_BATCH_BYTES` + 1 B, 10 B: 묶음 셋, 이 순서로 |
| `test_coalescer_two_peers` | 상대 1, 2, 1, 2의 항목: 상대 1의 묶음(0, 2), 그다음 상대 2의 것(1, 3) |
| `test_coalescer_drop_peer` | 상대 1의 `drop`은 그 닫힌 묶음과 열린 묶음을 지운다. 상대 2의 것은 남는다 |

`link_hub`는 `tcp://127.0.0.1` 위에서 `ping_interval` 100 ms, `dead_after` 500 ms로 확인한다. 모든 대기에는 한도가
있다.

| 테스트 | 확인하는 것 |
|---|---|
| `test_hub_connect` | router와 dealer가 연결 알림으로 2초 안에 서로의 sid로 살아나고, `dead_after`가 지나도 살아 있다 |
| `test_hub_batch` | `link_sender`로 보낸 묶음이 통째로 도착하고, `MAX_BATCH_BYTES`보다 큰 묶음도 그렇다. router의 `send_now`가 되돌려 보낸다 |
| `test_hub_restart` | 같은 sid로 다시 시작한 dealer: `dead_after`보다 빨리, down 한 번 뒤 up |
| `test_hub_silence` | 연결한 채 아무 말도 하지 않는, 손으로 다루는 DEALER: `dead_after` 뒤에 down, 그 전에는 아니다 |
| `test_hub_dead_gateway` | 손으로 다루는 DEALER를 상대로: ROUTER의 연결 알림이 닿고, PING과 PONG이 오간다. 조용함 뒤에 router는 아무것도 보내지 않고 그 PING과 데이터를 버린다. 같은 routing id의 새 연결은 살아나고 데이터가 도착한다. 살아 있는 동안 또 새 연결: `dead_after`보다 빨리 down 뒤 up |
| `test_hub_malformed` | 2바이트와 4바이트, 1바이트 `02`, 끝을 넘는 길이, 프레임 둘: 각각 버려지고, 상대는 살아 있으며, 다음 데이터가 도착한다. routing id가 5바이트인 DEALER는 무시한다 |
| `test_hub_overflow` | 읽지 않는 DEALER에게 `sndhwm` 1: `send_now`가 false를 돌려주고 상대가 내려간다 |
| `test_hub_dealer_reconnect` | 손으로 다루는 ROUTER를 상대로: gateway의 sid로 온 연결 알림, ROUTER의 연결 알림으로 up, PING에 PONG, 스스로 하는 PING. 살아 있는 동안의 연결 알림: down 뒤 up. 조용함: down, 새 연결, up |
| `test_hub_generation` | router에서 gateway의 첫 연결은 generation 1이다. 0이 찍힌 묶음은 버려지고 1이 찍힌 묶음은 도착한다. dealer에서 살아 있는 동안의 연결 알림이 generation 2를 만든다: 그 뒤 1이 찍힌 묶음은 버려지고, 그 뒤의 2가 찍힌 묶음은 도착한다 |
| `test_link_stats_counts` | 묶음 50개와 낡은 generation의 묶음 하나, `stop` 뒤: `inproc_batches` 51, `dropped_batches` 1, 보낸 쪽의 `sent_messages`, `sent_bytes`가 받은 쪽의 `received_*`와 같다 |
| `test_link_coalesced_order` | DATA 레코드 하나씩 든 묶음 2000개. 페이로드는 u32 순번이다. dealer의 link 스레드를 `on_tick`에 잡아 둔 동안 넣는다: router는 0..1999를 순서대로 본다. `sent_messages`는 200보다 작고 router의 `received_messages`와 같다 |
| `test_hub_handshake_timeout` | 연결 알림을 보내지 않는 손으로 다루는 ROUTER: `dead_after` + 500 ms 안에 같은 routing id에서 두 번째 연결이 온다 |
| `test_hub_lifecycle` | `start` 전과 두 번의 `stop`/`exit_instance`. `stop` 뒤의 `start`도 상대를 살리고 그 죽음을 알린다. `sndhwm` 0을 비롯한 잘못된 옵션은 `init_instance`를 실패시킨다 |
| `test_hub_connects_at_start` | 뒷단 자리의 TCP listener: `init_instance` 뒤에는 연결이 없고 `start` 뒤에 하나 생긴다 |
| `test_hub_failed_start_leaves_no_connection` | 두 번째 뒷단의 endpoint가 틀렸다: `start`가 throw하고 첫 번째 뒷단으로의 연결이 남지 않는다 |
| `test_hub_stop_closes_dealers` | `stop`이 TCP listener로의 연결을 닫는다. `stop` 뒤에 다시 시작한 dealer는 up, down, 그리고 다음 generation의 up을 이 순서로 알린다 |
| `test_hub_refused_during_drain` | `stop`이 메시지를 넣는 동안 link 스레드를 `on_tick`에 잡아 두고, 그 뒤 묶음 301개를 넣는다. 마지막은 ROUTER가 닫힌 뒷단으로 간다: 마지막 비우기에서 송신이 거부되고 handler 호출은 없다. 다음 `start`는 새 up 전에 down 둘을 알린다 |
| `test_hub_router_listens_until_exit` | router의 포트는 `stop` 뒤에는 받고 `exit_instance` 뒤에는 받지 않는다 |

`link_test --verbose`는 서버 로그를 debug 수준으로 찍는다. 없으면 로그는 버려지므로 출력이 깨끗하다.

### backend_test

| 대상 | 확인하는 것 |
|---|---|
| `backend_sessions` | open, find, close, size. 같은 키를 다시 열면 새 객체다. `expire`는 조용한 키만 반환한다. `drop_gateway`는 gateway 하나의 것만 지운다 |
| `test_session_hash_spreads_strides` | link 없음. 키 100개, ctx `(s << 24) \| (offset + stride * i)`, stride 1, 2, 4, 8, 모든 offset 1..stride, gateway 샤드 비트 s 0과 1, 스레드 4개와 8개의 `session_key_hash % threads`: 모든 샤드가 키를 받고, 어떤 샤드도 평균의 두 배를 넘지 않는다 |
| `test_session_hash_golden` | gateway `0.0.2.1`, 터널 11, ctx 7의 `session_key_hash`는 `0x58328AB88E797921`이다: 샤드는 모든 플랫폼에서 같다 |
| `test_shard_hash_identity` | gateway `0.0.2.1`, 터널 11, ctx 4·i(i는 0..99), 샤드 4개: `identity`는 키 워드의 `std::hash`다. 그것이 인자를 그대로 돌려주는 곳(libstdc++, libc++. MSVC는 아니다)에서는 전부가 샤드 하나에 놓인다. `mixed`는 모든 샤드에 하나 이상 준다 |
| `test_shard_hash_matches_session_key_hash` | 키 1000개, 샤드 1, 4, 7개: `mixed`의 샤드는 `session_key_hash % shards`다 |
| `test_server_options` | `linger` -1 ms와 `threads` 0과 257, nullptr을 반환하는 팩토리는 `std::invalid_argument`를 던진다. 1은 만들어진다. 256은 샤드를 만들지 않고 범위 검사를 통과한다 |
| `test_shard_connect_data_disconnect` | 샤드 2개. CONNECT는 답 하나와 `on_open` 하나를 받는다. DATA는 `on_data`에 닿고, 서비스의 `send_data`가 gateway에 닿는다. DISCONNECT는 `on_close(disconnect)`를 가져온다. 그 뒤의 DATA는 DISCONNECT를 받고 `on_data`는 없다 |
| `test_shard_up_before_records` | 직접 다루는 DEALER가 연결 알림 다음의 첫 메시지에 CONNECT와 DATA를 보낸다: 답 둘이 모두 도착한다 |
| `test_backend_posts_once_per_wake` | 도는 hub 없이 테스트가 handler를 부른다. 샤드 4개, 한 번 깬 동안의 `on_batch` 3번, 각각 같은 세션 8개의 CONNECT를 담고 세션은 샤드마다 2개: `on_tick` 전에는 `shard_posts`가 늘지 않고, 그 뒤 4 는다. 샤드마다 `batches_in` 1, `records_in` 6 |
| `test_backend_deferred_posts_before_down` | 도는 hub 없음. 세션 하나의 CONNECT와 DATA로 `on_batch`, 그다음 `on_tick` 없이 `on_peer_down`: 샤드는 세션을 열고, DATA를 처리하고, 그다음 `gateway_down`으로 닫는다 |
| `test_backend_deferred_protocol_error` | 도는 hub 없음. CONNECT와 DATA 뒤에 잘린 3바이트가 붙은 묶음: `on_batch`는 `link::protocol_error`를 던지고 아무것도 post하지 않는다. `on_tick`이 레코드 2개를 post한다 |
| `test_backend_deferred_two_gateways` | 도는 hub 없음. 샤드 4개, gateway A의 `on_batch`, 그다음 gateway B의 것, 그다음 `on_tick`: 모든 세션은 자기 CONNECT가 온 gateway의 sid를 달고 자기 키의 샤드에 있다 |
| `test_backend_deferred_interleaved_gateways` | 도는 hub 없음. 샤드 4개, A, B, A, B 순서의 `on_batch`, 각각 샤드 4개 모두로 갈 레코드를 담는다. gateway마다 둘째 메시지는 첫 메시지의 세션에 DATA와 새 CONNECT를 담는다. `on_tick` 전에는 아무것도 post하지 않고, 그 뒤 `shard_posts`가 8 는다. 모든 DATA가 `on_data`에 닿고, 모든 세션은 자기 gateway의 sid를 달고, A의 세션은 샤드마다 A의 순서로 열리고, 샤드마다 `batches_in` 2 |
| `test_sessions_spread_over_shards` | 샤드 4개, 한 gateway와 한 터널의 CONNECT 100개, ctx `offset + stride * i`, stride 1, 2, 4와 모든 offset 1..stride, 매번 새 뒷단: 샤드들의 `session_count` 합이 100이고, 샤드 4개 모두에 있다 |
| `test_shard_timeout` | `session_timeout` 300 ms. 1초 동안 100 ms마다의 KEEPALIVE가 세션을 유지한다. 조용하면 1초 안에 DISCONNECT 레코드와 `on_close(timeout)`가 온다 |
| `test_shard_gateway_down` | 세션 3개를 연 DEALER를 같은 sid의 새 DEALER가 바꾼다: `on_close(gateway_down)` 3번, 새 연결의 DATA는 DISCONNECT를 받는다 |
| `test_shard_replaced` | 한 키에 CONNECT 두 번: `on_open` 2번, `on_close(replaced)` 1번 |
| `test_linger_reattach` | linger 200 ms(따로 적지 않으면 아래 `test_linger_*`도). DISCONNECT는 detach하고, CONNECT는 같은 `service_session`을 `on_reattach`로 다시 붙인다. 옛 마감이 지나도 살아 있다 |
| `test_linger_ends_then_connect_is_new` | CONNECT가 없으면 `on_close(linger_ended)`이고 레코드는 없다. 그 뒤의 CONNECT는 `on_open`을 부른다 |
| `test_linger_data_while_detached` | DATA와 KEEPALIVE는 DISCONNECT를 받고 `on_data`는 없다. 그 뒤의 CONNECT는 여전히 다시 붙인다 |
| `test_linger_outlives_session_timeout` | `session_timeout` 200 ms, linger 5 s: 500 ms 뒤에도 detach된 세션이 있다 |
| `test_linger_gateway_down` | linger 5 s. gateway down과 server stop은 각각 detach된 세션에 `on_close(gateway_down)`를 준다. 레코드 없음 |
| `test_linger_send_and_close_while_detached` | linger 5 s. `on_detach`에서: `send_data`는 아무것도 보내지 않고, `close_session`과 `disconnect_session`은 `on_close(closed_by_service)`를 부르며 레코드는 없다 |
| `test_linger_zero_is_today` | linger 0: DISCONNECT는 바로 `on_close(disconnect)` |
| `test_linger_other_tunnel_independent` | linger 5 s. ctx 하나의 터널 11과 13: 13의 DISCONNECT는 13만 detach한다 |
| `test_service_close_and_disconnect` | 서비스의 `close_session`은 CLOSE를, `disconnect_session`은 DISCONNECT를 보낸다. 둘 다 `on_close(closed_by_service)`를 가져오고, 그 뒤의 DATA는 DISCONNECT를 받는다 |
| `test_service_multicast` | ctx 둘에게 `send_multicast`하면 MULTICAST 레코드 하나이고, ctx는 오름차순, 페이로드는 그대로다. ctx 65536개는 두 묶음에 레코드 둘이다: ctx 65535개, 그다음 1개 |
| `test_stop_under_load` | 샤드 4개, 세션 50개, 1밀리초마다 DATA: `backend_server::stop`이 돌아오고, 세션마다 정확히 한 번의 `on_close(gateway_down)`가 각자의 샤드 스레드에서 온다. link 스레드가 멈춘 샤드에 post한 DATA는 서비스에 닿지 않는다 |
| `test_echo_mode_sink` | 샤드 2개, `mode` sink: DATA 10개에 답이 없다. 로그에 샤드마다 `data records received=` 줄이 하나씩 있고 합이 10이다 |
| `test_multicast_group` | 샤드 1개, `group_size` 3: DATA 하나는 보낸 쪽 그룹에 가는 MULTICAST 하나다. 새 세션은 앞선 그룹의 빈자리를 채우지 않는다. 다른 터널은 레코드를 따로 받는다. 바뀐(replaced) 세션은 다시 들어온다 |
| `test_multicast_two_gateways` | 두 gateway의 세션 4개로 된 그룹: gateway마다 MULTICAST 하나, ctx는 오름차순 |
| `test_echo_config_mode` | `mode`와 `group_size`: 기본값과 범위. 틀린 `mode`와 틀린 `group_size`는 없는 `bind_port`와 함께 알린다 |
| `test_read_shard_hash` | `read_shard_hash`: 키가 없으면 아무것도 없고, `mixed`와 `identity`는 받는다. 틀린 값은 아무것도 없이 문제 하나를 낸다 |
| `test_echo_config_shard_hash` | `shard_hash`: 기본은 `mixed`, `identity`는 받는다. 틀린 값은 없는 `bind_port`와 함께 알린다 |
| `test_echo_mode_echo` (샤드 2개, 실제 link 위) | CONNECT와 DATA에 답한다. 모르는 ctx는 DISCONNECT를 받는다. tunnel id 32와 CLOSE에는 답이 없다. 한 묶음에는 한 묶음으로 답하고 `MAX_BATCH_BYTES`를 넘으면 나눈다. KEEPALIVE는 세션을 유지하고, 조용하면 DISCONNECT로 끝난다. gateway의 새 연결에는 예전 세션이 없다 |
| `test_backend_stats_counts` | 샤드 4개, `mode` echo, 세션 8개가 각각 CONNECT와 DATA 10개: link 스레드와 샤드 합의 `records_in` 88, `batches_in`의 합이 `shard_posts`, `records_out` 88. 로그에 그 값의 통계 줄이 있다 |
| `backend_app` | `pre_init_instance`가 없거나 틀린 `bind_port`, 로그 레벨, link 시간, `threads` 257, `--ip`, `--sid`, 옵션을 거부한다. `linger_ms` 0과 500은 `linger` 0과 500 ms가 된다 |
| `read_config_file` | UTF-8 경로에서 JSON(`threads`도)을 읽는다. 모르는 키와 없는 파일을 거부한다 |

`backend_test --verbose`는 서버 로그를 debug 수준으로 찍는다.

### gateway_test

`127.0.0.1` 위의 `port` 0인 실제 `gateway_server`, 대본대로 움직이는 뒷단, 직접 다루는 클라이언트. 마지막 테스트들은
`gateway_app`과 `load_gateway_config`를 다루고, 맨 마지막 테스트는 `backend_app`과 `echo_service`를 상대로 돈다.

- 대본 뒷단은 받은 레코드를 모두 기록하고 테스트가 시키는 것을 보내는 ROUTER `link_hub`다.
  `kill`은 그 hub를 닫는다(모든 소켓). `revive`는 같은 sid, 같은 포트로 새 hub를 띄운다.
- 직접 다루는 클라이언트는 asio 소켓으로 LPN 프레임을 쓰고, 2초 한도로 읽는다.
- 뒷단 `0.0.11.1`(과 `0.0.10.1`, `0.0.11.2`), `ping_interval` 100 ms, `dead_after` 500 ms. 모든 대기에는 한도가
  있다.

| 테스트 | 확인하는 것 |
|---|---|
| `test_backend_table` | anycast는 그 type의 살아 있는 뒷단을 돌아가며 고른다. 지목한 sid는 설정에 있고, 살아 있고, 그 type일 때만. 다른 type의 anycast는 아무것도 얻지 못한다 |
| `test_options` | 스레드 256개는 통과. 스레드 257개, 16,777,215를 넘는 `max_sessions`, role router, id가 0이거나 type이 32인 뒷단 sid는 던진다 |
| `test_connect_then_data` | CONNECT 레코드, 뒷단의 답 전에는 답이 없음, `0.0.11.1`로 LPN CONNECT. 양방향 DATA는 페이로드가 그대로다 |
| `test_first_data_opens_tunnel` | 닫힌 터널의 DATA: CONNECT 다음 DATA가 한 묶음에. 뒷단의 CONNECT가 클라이언트에 닿는다 |
| `test_client_disconnect_tunnel` | DISCONNECT 레코드와 LPN DISCONNECT. 연결은 남고, 다음 DATA가 터널을 다시 연다 |
| `test_client_close_sends_disconnects` | 닫힌 소켓: 두 터널의 두 뒷단 모두에 DISCONNECT |
| `test_no_backend_fails` | 뒷단이 없는 터널 9로 CONNECT: LPN FAILED, 레코드 없음 |
| `test_short_payload_closes` | 2바이트 DATA 페이로드는 연결을 닫는다. 레코드 없음 |
| `test_gateway_several_frames_one_segment` | 클라이언트 쓰기 한 번에 든 DATA 프레임 8개가 순서대로, 묶음 하나로 뒷단에 닿는다 |
| `test_gateway_close_mid_read` | 쓰기 한 번에 2바이트 DATA 페이로드와 올바른 DATA: 연결이 닫히고 레코드는 없다 |
| `test_gateway_partial_frame_does_not_refresh_timeout` | `session_timeout` 300 ms: 100 ms마다의 하트비트가 세션을 600 ms 동안 살려 둔다. 그다음 50 ms마다 프레임의 한 바이트씩, 끝내 완성하지 않음: 마지막 하트비트에서 200-1000 ms 뒤에 연결이 닫히고 레코드는 없다 |
| `test_gateway_shard_counters` | CONNECT, 이어서 쓰기 한 번에 DATA 5개, 답장 5개가 든 묶음 하나로 답한다. `stop` 뒤: `reads` 2, `frames_in` 6, `writes` 2, `frames_out` 6 |
| `test_multicast_across_shards` | 샤드 4개, 클라이언트 8개: MULTICAST 하나가 각각에 정확히 한 번 닿는다 |
| `test_stale_ctx_is_ignored` | 닫힌 ctx, 모르는 ctx, 닫힌 터널로 가는 MULTICAST와 DATA: 살아 있는 수신자만 받는다. 새 클라이언트는 여전히 동작한다 |
| `test_rebind_same_backend` | anycast와 sid로 다시 CONNECT: 바로 LPN CONNECT, 레코드 없음 |
| `test_stop_sends_disconnects` | 두 샤드에 클라이언트 둘이 있을 때 `stop`: 두 DISCONNECT 레코드가 뒷단에 닿고, 두 클라이언트 모두 연결이 닫히는 것을 본다 |
| `test_heartbeat_sends_keepalive` | 터널 11과 10이 열림: 하트비트 답, 두 뒷단 모두에 KEEPALIVE. 열리는 중인 터널이나 터널 없음: 답만 |
| `test_backend_disconnect` | 뒷단 DISCONNECT: LPN DISCONNECT, 돌려보내는 레코드 없음. 다음 DATA가 새 터널을 연다 |
| `test_backend_failed` | DATA로 연 터널에 FAILED: LPN FAILED, 늦은 CONNECT는 무시. 열린 터널에 FAILED: LPN DISCONNECT |
| `test_backend_close` | 터널 11에 CLOSE: 연결이 닫히고, 터널 10의 뒷단은 DISCONNECT를 받고, 터널 11의 뒷단은 아무것도 받지 않는다 |
| `test_records_from_another_backend` | 터널이 바인딩되지 않은 뒷단의 DATA, DISCONNECT, FAILED, CLOSE와 바인딩된 뒷단의 KEEPALIVE: 아무것도 바뀌지 않는다 |
| `test_rebind_other_backend` | `0.0.11.2`를 지목한 CONNECT: `0.0.11.1`에 DISCONNECT, `0.0.11.2`에 CONNECT. 예전 뒷단의 늦은 CONNECT와 DATA는 무시 |
| `test_backend_dies` | `kill`: 열린 터널은 LPN DISCONNECT, 열리는 중인 터널은 LPN FAILED를 `dead_after`와 여유 안에 받는다. 새 CONNECT나 DATA는 LPN FAILED. 터널 10은 여전히 동작한다 |
| `test_backend_restart_then_reopen` | `kill` 다음 `revive`: `on_peer_up` 뒤 같은 클라이언트 연결이 터널을 다시 열고 DATA가 양방향으로 간다 |
| `test_stale_batch_after_reconnect` | 테스트 스레드가 돌리는 샤드, `gateway_link`, hub. 샤드가 down과 up을 처리하기 전에 뒷단이 재시작한다: 바로 넘긴 CONNECT와 큰 DATA, 묶음에 남은 CONNECT는 새 연결에 닿지 않는다. up 뒤의 CONNECT는 닿는다 |
| `test_anycast_round_robin` | 터널 11의 뒷단 둘, anycast 열기 넷: 둘씩. 하나를 `kill`하면 새 열기는 남은 하나로만 |
| `test_init_does_not_connect` | 뒷단 자리의 TCP listener: `init_instance` 뒤에는 연결이 없고 `start` 뒤에 하나 생긴다 |
| `test_failed_start_leaves_no_connection` | link와 샤드가 시작한 뒤에 `start`를 실패시킨다(`gateway_options::fail_start_for_test`): 뒷단의 연결은 `exit_instance` 전에 닫힌다 |
| `test_app_config` | 설정 파일과 `--ip`, `--sid`가 기대한 `gateway_options`가 된다. 잘못된 값은 오류 하나에 모두 적는다: 범위, 중복이거나 틀린 뒷단 sid, 틀린 endpoint. 뒷단이 없는 것과 모르는 키는 오류다 |
| `test_app_bad_config_exit_code` | 없는 설정 파일: `pre_init_instance`가 실패한다(종료 코드 1) |
| `test_second_gateway_cannot_take_port` | 돌고 있는 gateway의 포트에 두 번째 `gateway_server`: `init_instance`가 `address_in_use`나 `access_denied`로 실패하고, 돌고 있던 것은 여전히 터널을 연다 |
| `test_app_port_in_use_leaves_backends_alone` | 이미 잡힌 포트에, 돌고 있는 gateway와 sid가 같은 두 번째 app: `init_instance`가 bind에서 실패하고(종료 코드 2), 두 번째 뒷단 endpoint에는 아무것도 연결하지 않으며, 돌고 있는 gateway의 터널은 DATA를 계속 양방향으로 나른다 |
| `test_app_stop_sends_disconnects` | 클라이언트 셋이 있을 때 `gateway_app::stop`: 뒷단은 gateway가 사라진 것을 보기 전에 DISCONNECT 레코드 셋을 모두 받는다 |
| `test_real_backend` | 파일에서 `session_timeout_ms` 300을 받은 `backend_app`과 `echo_service`를 상대로(샤드가 300 ms를 받는다): 애니캐스트 CONNECT와 DATA echo. 1초 동안 100 ms마다의 하트비트가 KEEPALIVE로 세션을 유지한다(DATA가 여전히 돌아오고, `on_open`은 여전히 하나이며, `on_close(timeout)`이 없다). 조용함이 LPN DISCONNECT를 가져오고, 200 ms보다 이르지 않으며, `on_close(timeout)`이 있고 `on_close(disconnect)`는 없다. 클라이언트의 LPN DISCONNECT와 클라이언트가 소켓을 닫는 것은 각각 뒷단에 DISCONNECT 레코드로 닿는다(`on_close(disconnect)`) |

`gateway_test --verbose`는 서버 로그를 debug 수준으로 찍는다.

## 설계

### 클라이언트 와이어 프로토콜 (`wirecore/lpn/`)

프로토콜은 `docs/protocol.ko.md` 한 곳에 정의되어 있다: 패킷 배치(3절), `type_`와 하트비트 상수(4), 터널 패킷
동작(5), 서버 sid(6), msgid(7), 필드·서버 처리·msgid 값을 포함한 LOBBY 메시지(8), 에러 코드(9), 흐름(10), 바이트
예시(11). 이 절은 코드가 의존하는 것만 적는다.

- 모든 다중 바이트 정수는 **big-endian**이며 바이트 단위로 조립한다. struct memcpy는 없다.
- 패킷은 `[frame_len][type_][param_]` 뒤에, 터널 패킷(`type_` 1-5)이면 `server_sid`가, DATA면 `msgid`와 protobuf
  본문이 따른다. 하트비트(`type_` 6)는 6바이트다.
  코드에서는 `lpn::is_tunnel_packet(type)` / `frame::is_tunnel()`.
- 터널 id ≥ 32면 디코더가 `protocol_error`를 던진다. 서버가 그 값으로 터널 표를 인덱싱하기 때문이다.
- **터널 id(터널 패킷의 `param_`, 0-31) = 서버 타입**: 2 GWS, 4 AUTH, 9 QUEST, 10 ITEM, 11 LOBBY,
  13 REGION, 14 AI.
- **`server_sid`**: 16비트 × 4, 텍스트 형식 `domain.idc.type.id`. `type`은 터널 id와 같다. `id` 0은 anycast.
- **msgid**: 패키지를 포함한 전체 이름의 `fnv1a32`, 예: `"chat.login_req"`. 기본 protoc를 쓰며 런타임이 알려 주는
  이름을 등록 시점에 해시하므로 손으로 관리하는 id 표가 없고, 이름을 바꾼 메시지는 바로 "unknown msgid"로 드러난다.
- **흐름**: TCP 접속 → CONNECT(LOBBY, anycast `0.0.11.0`) → 서버의 CONNECT(`0.0.11.1`) →
  `login_req`/`login_res` → `join_room_req`/`join_room_res` → `chat_req` → `chat_res` + 방에 `chat_noti`.
  클라이언트는 3초마다 NOOPREQ를 보낸다.
  서버는 패킷이 5초간 없으면 연결을 끊는다.

**모든 문자열은 UTF-8이다.** protobuf `string` 필드의 규칙이다.

- proto2에서 protobuf는 잘못된 문자열을 오류 로그만 남기고 통과시키므로, 서버가 `utf8::is_valid`로 검증해 거부한다.
- Windows 콘솔은 입력을 현재 코드 페이지(한국어 시스템은 CP949)로 전달한다. 콘솔 클라이언트는 이 헬퍼로 변환한다:
  - `console::read_line` - 콘솔이면 `ReadConsoleW` → UTF-8, 파이프면 그대로 통과.
  - `console::arg_to_utf8` - 명령줄 인자.
  - `console::init_utf8_output` - 콘솔 출력 코드 페이지를 UTF-8로 바꾸고 종료 시 되돌린다.
- 콘솔 **입력** 코드 페이지를 UTF-8로 바꾸는 방법은 쓰지 않는다. 오래된 conhost가 한국어를 NUL로 전달한다.
- 사람 입력이나 이름을 다루는 새 실행 파일은 같은 헬퍼를 쓴다.

클라이언트 와이어 상수는 `wirecore/lpn/wire.h`에만, 바이트 배치는 `wirecore/lpn/frame.h`에만 있다. 와이어를 바꾸거나
메시지를 추가하는 법은 아래 "변경 절차"에 있다.

서버 간 link 와이어도 같은 규칙을 따른다: 상수는 `wirecore/link/wire.h`에만, 바이트 배치는 `wirecore/link/record.h`에만
두며, namespace는 `wirecore::link`다. 배치는 `docs/protocol.ko.md` 17절에 있다. 바꾸면 모든 서버가 함께 바뀌어야 하고
`link_test`의 기대 바이트를 고친다.

`namespace wirecore` 안이나 `using namespace wirecore` 아래에서는 namespace `link`가 POSIX 함수 `::link`를 가리거나 모호하게
만든다. 그 함수는 `::link(...)`로 부른다.

### `wirecore/lpn/`의 파일

| 파일 | 책임 |
|---|---|
| `wire.h` | 모든 와이어 상수, 하트비트 주기와 타임아웃, `MAX_FRAME_SIZE`(1 MiB), big-endian `put_*`/`get_*` |
| `sid.h` | `lpn::sid` 조립/분해/텍스트/파싱, anycast 판정 |
| `frame.h` | `lpn::frame`, `make_tunnel`, `make_heartbeat`, `encode`, `decode_body`. 깨진 프레임은 `protocol_error`를 던짐 |
| `msgid.h` | `fnv1a32`, `msgid_of<M>()`, `encode_message`(msgid + 본문) |
| `frame_io.h` | asio 코루틴 `read_frame`(할당 전 크기 검사), `async_write_frame`, 동기 `write_frame`, `shared_buffer`. gateway의 수신 버퍼 `frame_reader`: 읽기 앞뒤의 `prepare`/`commit`, 그다음 완성된 프레임마다 `next`(버퍼가 자라기 전 크기 검사) |
| `dispatcher.h` | `message_dispatcher<Ctx>`. 함수 포인터 하나를 등록하면 시그니처에서 메시지 타입과 msgid를 추론. 결과: `ok`/`too_short`/`unknown_msgid`/`parse_error`/`not_initialized` |

와이어와 무관한 구현 규칙은 `docs/protocol.ko.md` 14절에 있다: 최대 크기 강제, 모르는 msgid 로그, 닫힌 터널의
DATA에 FAILED로 응답 등.

## 테스트

CTest에 다섯이 등록되어 있다.

- `wire_test`, `link_test`, `backend_test`, `gateway_test` - 실행 파일. "프로젝트" 참고.
- `check_vs_sync` - vcxproj와 CMake의 소스 목록이 같은지 확인하는 CMake 스크립트(`tests/check_vs_sync.cmake`).
  VS 솔루션에는 보이지 않는다.

```
ctest --preset windows-debug                                  # all
ctest --preset windows-debug -R wire_test --output-on-failure  # one
.\build\vs\Debug\bin\wire_test.exe                             # run the VS build directly
```

- 모든 테스트는 `main()` 첫 줄에서 `wirecore::testing::init()`(`wirecore/testing/test_support.h`)을 부른다.
  새 테스트 실행 파일도 같이 해야 한다.
  - 출력 버퍼링을 끈다.
  - Windows에서 CRT 단언, `abort`, 접근 위반이 **대화상자 없이** stderr로 간다.
- 간헐적 실패는 실행 파일을 수십 번 돌리며 실패 횟수를 세어 조사한다
  (`$LASTEXITCODE`를 모으는 PowerShell `for` 루프).
- 자동 테스트는 동시성이나 브로드캐스트 부하를 덮지 않는다. 서버의 스레딩이나 송신 경로를 바꾼 뒤에는 wirecore를
  쓰는 애플리케이션의 부하 테스트 클라이언트로 확인한다.

## 현재 상태

가져온 트리의 빌드와 테스트 결과. `c5020e7`에서 얻었다:

| 플랫폼 | 빌드 | 결과 |
|---|---|---|
| Windows 11, MSVC | CMake `windows-debug`, `windows-release` | 컴파일러 경고 0, CTest 테스트 5/5 |
| Windows 11, MSVC | VS 솔루션 Debug, Release | 경고 0, 테스트 실행 파일 네 개의 종료 코드 0 |
| Ubuntu 22.04 (WSL2), g++ 11.4 | `linux`, `linux-release` | 5/5, 경고는 protobuf에서만 |
| macOS 27.3 arm64, Apple clang 21 | `macos`, `macos-release` | 기본값 `ulimit -n` 256에서 5/5, 경고는 libzmq와 protobuf에서만 |

- 프로젝트 자신의 코드는 생성된 `wire_test.pb.cc`를 포함해 모든 플랫폼에서 경고 0으로 빌드된다.
- `linux`: protobuf 헤더 `generated_message_tctable_impl.h`에서 나오는 `'noreturn' function does return` 두 개.
- `linux-release`: protobuf의 `message_lite.cc`에서 나오는 `-Wstringop-overflow` 두 개.
- macOS: libzmq의 `proxy.cpp`(`-Wmissing-braces`, `-Wmissing-field-initializers`)와 protobuf의 `strutil.cc`
  (`sprintf` deprecated). `macos`에는 protobuf의 `generated_message_tctable_impl.h`도 있다.
- `wire_test`, `link_test`, `backend_test`, `gateway_test`를 각각 30번 이어서 돌려 실패가 없었다: `windows-debug`,
  `linux-release`.

1B단계는 동작을 바꾸지 않고 이름, include 경로, 경계를 정리했다. `6e4ba17`에서의 결과:

- CMake `windows-debug`, `windows-release`, VS 솔루션 Release, `linux-release`, `macos-release`: `third_party/` 밖의
  경고 0.
- `wire_test`, `link_test`, `backend_test`, `gateway_test`: `windows-release`와 `linux-release`에서 각각 30번 돌려
  실패 0.
- 사용처의 벤치마크 스크립트: 처리량이 `c5020e7` 대비 3 % 안이었다.
- `windows-release`, VS Release, 30번 반복, 벤치마크는 `4c5c89d`에서 돌렸다. `6e4ba17`은 CMake 링크 줄만 다르다.

## 변경 절차

**메시지 추가.** 클라이언트 메시지는 애플리케이션의 것이다. msgid는 자동이다.

1. 애플리케이션의 `.proto`에 정의한다.
2. 핸들러를 `message_dispatcher<Ctx>::regist`로 등록한다. 예: 클라이언트 생성자의
   `lobby_.regist(&client_session::on_xxx)`.
3. `docs/protocol.ko.md` 8절의 LOBBY 메시지라면 그 절(msgid 값 포함)과 `tests/wire_test.proto`를 갱신한다.

**와이어 변경**(`docs/protocol.ko.md` 15.3절). 모든 서버와 클라이언트가 함께 바뀌어야 한다.

1. `wire.h`/`frame.h`를 고친다.
2. `wire_test`가 실패하는 것을 확인한 뒤 기대 바이트를 고친다.
3. `docs/protocol.ko.md`의 표와 11절 예시, 이 문서의 와이어 프로토콜 절을 고친다.
   `wire_test`의 `test_documented_examples`가 예시를 구현과 대조한다.

소스 파일 추가, `.proto` 추가, 변경 검증: `docs/build.ko.md`의 "변경 절차".
