# wirecore

[English](README.md) | 한국어

standalone asio와 ZeroMQ 위의 공유 C++20 서버 코드. TCP gateway가 클라이언트 연결을 잡고 패킷을 열지 않고
전달하며, 애플리케이션 일은 그 뒤의 뒷단 서버가 한다. 서버 사이는 서버 쌍마다 ZeroMQ 연결 하나다.

- 애플리케이션은 wirecore를 git 서브모듈로 가져가 그 위에 자기 서버를 빌드한다.
- wirecore에는 클라이언트도 애플리케이션 서버도 없다. `EchoServer`는 gateway를 시험하고 측정하는 예시 뒷단이다.
- 클라이언트 와이어는 strandwire(https://github.com/ewanshin/strandwire)에서 왔다.

## 계층

계층마다 관심사 하나다. 지금 그것을 담은 타깃은 오른쪽에 있다.

| 계층 | 무엇인가 | 폴더 |
|---|---|---|
| L0 | 클라이언트 와이어, 서버 link 레코드 codec, 콘솔과 UTF-8 헬퍼, 로거 | `wirecore/lpn/`, `wirecore/link/`(`wire.h`, `record.h`), `wirecore/common/`, `wirecore/logging/` |
| L1 | 전송: 클라이언트 accept, 샤드 런타임, 클라이언트 세션 I/O | `wirecore/gateway/` 안(`gateway_server`, `gateway_shard`, `gateway_session`) |
| L2 | 프로세스 생명주기와 설정: 명령줄, 환경 파일, 정지 시그널, 설정 스키마 | `wirecore/app/`, `wirecore/proto/` |
| L3 | ZeroMQ 서버 link와 뒷단 샤드 | `wirecore/link/`, `wirecore/backend/` |
| Gateway | 터널, 뒷단 표, link handler, gateway 프로세스 | `wirecore/gateway/`, `GatewayServer/` |

- 폴더 `wirecore/<name>/`은 타깃 `wirecore_<name>`이고 별칭은 `wirecore::<name>`이다.
- `wirecore_app`(L2)은 `link` 설정 때문에 `wirecore_link`(L3)를 쓴다.
- 헤더는 저장소 루트 기준으로 include한다(`"wirecore/lpn/frame.h"`). 모든 이름은 namespace `wirecore`에 있다.

예시와 테스트:

| 이름 | 무엇인가 |
|---|---|
| `EchoServer` | gateway를 시험하고 측정하는 뒷단: `echo`, `sink`, `multicast` mode |
| `wirecore/echo/` | `EchoServer`의 서비스이자 서비스의 예 |
| `wire_test` | 클라이언트 와이어의 바이트 단위 테스트 |
| `link_test` | 서버 link 테스트(레코드 바이트, libzmq, 실제 소켓 사이의 `link_hub`) |
| `backend_test` | 세션 표, 샤드, echo 서비스, 뒷단 설정 테스트 |
| `gateway_test` | 대본 뒷단과 직접 다루는 클라이언트를 상대로 한 gateway 정상 경로와 장애 경로, gateway 설정 |

## 빌드

```
git submodule update --init
cmake --preset windows-debug    # or linux / macos
cmake --build --preset windows-debug
ctest --preset windows-debug
```

Visual Studio 솔루션은 `wirecore.sln`이다. 둘 다 `docs/build.ko.md`에 설명되어 있다.

## 서브모듈로 쓰기

```
git submodule add https://github.com/ewanshin/wirecore.git third_party/wirecore
git submodule update --init --recursive
```

애플리케이션의 `CMakeLists.txt`에서 `add_subdirectory(third_party/wirecore)`를 하고 필요한 타깃을 링크한다.
CMake와 Visual Studio의 자세한 내용: `docs/build.ko.md`, "wirecore를 서브모듈로 쓰기".

## 문서

| 문서 | 내용 |
|---|---|
| `docs/architecture.ko.md` | 출처, 프로젝트, 클라이언트 와이어 요약, 테스트, 변경 절차 |
| `docs/build.ko.md` | OS별 빌드(CMake, Visual Studio 솔루션, protobuf, libzmq), 서버 실행, 서브모듈로 쓰기 |
| `docs/protocol.ko.md` | 클라이언트 프로토콜과 서버 link: 바이트 배치, 메시지, 예시, 설계 결정, 변경 가이드 |

모든 문서 옆에는 한국어판(`*.ko.md`)이 있다. 코드 주석은 영어 뒤에 한국어가 따른다.

## 의존성

| 라이브러리 | 버전 | 라이선스 | 방식 |
|---|---|---|---|
| asio (standalone) | 1.38.2 | BSL-1.0 | git 서브모듈, header-only |
| protobuf | 3.21.12 | BSD-3-Clause | git 서브모듈, 소스에서 빌드 |
| spdlog | 1.17.0 | MIT | git 서브모듈, header-only |
| libzmq | 4.3.5 | MPL-2.0 | git 서브모듈, 소스에서 빌드, 정적 |

## 라이선스

MIT License. `LICENSE`를 본다. 출처, EasyGameServer 고지, libzmq 고지는 `NOTICE`에 있다.
