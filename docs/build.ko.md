# 빌드와 실행

[English](build.md) | 한국어

OS별로 CMake 또는 Visual Studio 솔루션으로 wirecore를 빌드하는 법, 서버와 테스트를 실행하는 법, 서브모듈로 쓰는 법.
타깃이 무엇인지는 `docs/architecture.ko.md`에 있다.

**두 빌드 체계를 모두 유지한다.** CMake 프리셋과 손으로 관리하는 Visual Studio 솔루션이다. 빌드에 영향을 주는
변경은 둘 다에 넣고 둘 다 검증한다.

## 빌드

요구 사항: CMake 3.21+, Ninja, C++20 컴파일러(Visual Studio 2022 (17.x) 이상의 MSVC, GCC 11+, Clang 14+).

CMake 최소 버전은 3.21로 고정한다. Ubuntu 22.04 LTS에 기본으로 들어 있는 CMake(3.22)로 빌드되게 하기 위해서다.
3.25 이후 기능(`add_subdirectory(... SYSTEM)`, 프리셋 스키마 4+)은 쓰지 않는다.

```
git submodule update --init
cmake --preset windows-debug       # or linux / macos
cmake --build --preset windows-debug
ctest --preset windows-debug
```

- 출력: `build/<preset>/bin/`.
- 이 프리셋들은 Debug로 빌드한다. Release는 `windows-release`, `linux-release`, `macos-release`다.
  성능은 이것으로 잰다.
- 테스트 하나만: `ctest --preset windows-debug -R wire_test --output-on-failure`.
- 첫 빌드는 protobuf, protoc, libzmq를 소스에서 컴파일한다. 몇 분이 더 걸린다.
- CMake 4에서 나오는 protobuf와 libzmq의 `cmake_minimum_required` deprecation 경고는 무해하다.
- CMake 4는 libzmq 4.3.5의 `cmake_minimum_required(2.8.12)`를 거부한다. `CMakeLists.txt`는 libzmq 하위
  디렉터리에만 `CMAKE_POLICY_VERSION_MINIMUM=3.5`를 설정하고, `tools\build_zmq.ps1`은 그 값을 CMake에 넘긴다.
  CMake 3.21-3.31에는 필요 없다.

### Windows (CMake)

Ninja 프리셋은 VS 개발자 환경이 필요하다. 일반 PowerShell에서:

```
cmd /c "call ""%ProgramFiles%\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"" >nul 2>&1 && cmake --preset windows-debug && cmake --build --preset windows-debug && ctest --preset windows-debug"
```

- 더 새 Visual Studio는 자기 폴더가 있다. 예: `...\Microsoft Visual Studio\18\Community\...`.
- git bash의 `cmd //c`로 부르면 조용히 실패한다. PowerShell을 쓴다.
- `windows-release`, wirecore `c5020e7`: `wire_test`, `link_test`, `backend_test`, `gateway_test`를 각각 30번 돌려 실패가
  0이었다.

### Linux (WSL2에서 검증)

WSL2 Ubuntu 22.04, 프리셋 `linux`와 `linux-release`. 결과: `docs/architecture.ko.md`, "현재 상태".

```
rsync -a --delete --exclude .git --exclude .vs --exclude build \
      --exclude third_party/_install --exclude third_party/_build /mnt/<drive>/<repo>/ ~/wirecore-linux/
cd ~/wirecore-linux && cmake --preset linux && cmake --build --preset linux && ctest --preset linux
```

- `/mnt/<drive>`(Windows 파일 시스템)에서 직접 빌드하면 매우 느리다. 먼저 WSL 홈으로 복사한다.
- `.vs`는 Visual Studio가 잠그고 있다. 복사에서 제외한다.
- 셸 스크립트는 모든 OS에서 LF로 체크아웃된다(`.gitattributes`). 그래서 복사본을 그대로 실행할 수 있다.
- PowerShell에서 WSL을 부르면 `$` 변수와 따옴표가 깨진다. 스크립트를 파일에 두고
  `wsl.exe -d Ubuntu -- bash /mnt/c/.../script.sh`로 실행한다.
- `sudo`는 비밀번호가 필요해 스크립트에서 쓸 수 없다. 패키지는 미리 직접 설치한다.
- WSL2 안의 서버는 Windows에서 `127.0.0.1:<port>`로 접속된다. 교차 접속 확인에 쓴다.

### macOS (SSH로 검증)

Apple clang을 쓰는 macOS arm64, 프리셋 `macos`와 `macos-release`. 결과: `docs/architecture.ko.md`, "현재 상태".

LAN의 Mac(`<user>@<mac-host>`, 키 인증). 아래 스크립트는 `<repo>`의 GitHub 클론을 쓴다.

```
tr -d '\r' < script.sh | ssh -o BatchMode=yes <user>@<mac-host> 'bash -s'
# inside script.sh:
cd <repo>
export PATH="/opt/homebrew/bin:$PATH"
git fetch origin && git reset --hard origin/master
git submodule update --init --depth 1
cmake --preset macos && cmake --build --preset macos && ctest --preset macos
```

- GitHub 클론을 쓸 때는 **검증할 커밋을 먼저 origin에 push해야 한다.**
  스크립트가 클론을 그 커밋으로 맞춘다. `build/`는 gitignore되어 있으니 끝난 뒤에는 로그만 지운다.
- push하지 않고 커밋을 검증하려면: `git bundle create <file> --all`로 만든 파일을 Mac에 복사해 새 폴더에 클론하고,
  브랜치를 체크아웃하고 `git submodule update --init --recursive`를 한 뒤 `cmake`/`ctest` 명령 세 개를 실행한다.
  끝나면 폴더를 지운다.
- Mac은 꺼져 있거나 잠들어 있을 수 있다. SSH가 시간 초과되면 macOS 검사를 보류로 기록한다.
- 오래 걸리는 실행은 `nohup caffeinate -i <command> > /tmp/<log> 2>&1 < /dev/null &`로 시작하고 로그를 확인한다.
  Mac이 잠들지 않고, SSH 연결이 끊겨도 실행이 계속된다.
- 비대화형 SSH 셸에는 Homebrew가 PATH에 없다. 스크립트에서 `/opt/homebrew/bin`을 앞에 붙인다.
- 스크립트는 표준 입력으로 파일째 보낸다. Windows에서 만든 파일은 CR을 제거한다.
- 테스트는 SSH 셸의 기본값 `ulimit -n` 256에서 돌린다. 거기서 통과해야 한다.
- Mac의 방화벽이 켜져 있으면 listen하는 서버가 권한 대화상자를 띄운다. 그 대화상자는 Mac에서 응답해야 한다.

### Visual Studio 솔루션 (Windows, 손으로 관리)

일상적인 Windows 개발은 루트의 `wirecore.sln`으로 한다. CMake가 생성하지 않고 손으로 관리한다.

- 13개 프로젝트: `wirecore_logging`, `wirecore_link`, `wirecore_proto`, `wirecore_app`, `wirecore_backend`,
  `wirecore_echo`, `wirecore_gateway`, `GatewayServer`, `EchoServer`, `wire_test`, `link_test`, `backend_test`,
  `gateway_test`.
- Visual Studio 2022 (17.x): 구성 `Debug|x64` / `Release|x64`, 툴셋 v143. 아래 두 스크립트는 CMake generator
  `Visual Studio 17 2022`를 쓴다.
- vcxproj 파일은 각 소스 폴더에 있다. 출력: `build\vs\<Configuration>\bin\`.

**새 PC에서는 먼저 protobuf와 libzmq를 한 번 설치한다.** 서브모듈 버전을 바꾼 뒤에는 해당 스크립트를 다시 실행한다.

```
powershell -ExecutionPolicy Bypass -File tools\build_protobuf.ps1
powershell -ExecutionPolicy Bypass -File tools\build_zmq.ps1
& "$env:ProgramFiles\Microsoft Visual Studio\2022\Community\MSBuild\Current\Bin\MSBuild.exe" wirecore.sln /m /p:Configuration=Debug /p:Platform=x64
.\build\vs\Debug\bin\wire_test.exe
.\build\vs\Debug\bin\link_test.exe
.\build\vs\Debug\bin\backend_test.exe
.\build\vs\Debug\bin\gateway_test.exe
```

- 두 스크립트는 PATH의 `cmake`를 쓴다. `cmake`가 PATH에 없으면 "Developer PowerShell for VS 2022"에서 실행한다.
- 빌드한 실행 파일이 떠 있으면 그 구성의 링크가 `LNK1104`나 `LNK1201`로 실패한다. 먼저 끝낸다.

protobuf:

- 솔루션은 protobuf를 빌드하지 않는다. 설치된 결과물을 링크한다.
- 스크립트는 Debug와 Release를 `third_party\_install\protobuf\<Configuration>\`에 설치한다
  (`bin\protoc.exe`, `lib\libprotobuf(d).lib`, `include\`).
- 설치본이 없으면 `wirecore_proto` 빌드가 스크립트를 실행하라는 메시지와 함께 실패한다.
- 설치 폴더와 `third_party\_build\`는 gitignore되어 있다.

libzmq:

- 정적 라이브러리만 동적 CRT(`/MD`, `/MDd`)로 빌드한다. 솔루션은 설치된 결과물을 링크한다.
- 스크립트는 Debug와 Release를 `third_party\_install\libzmq\<Configuration>\`에 설치한다
  (`lib\libzmq.lib`, `include\`).
- 모든 실행 파일이 링크한다. 설치본이 없으면 실행 파일 빌드가 스크립트를 실행하라는 메시지와 함께 실패한다.
- libzmq를 쓰는 프로그램은 `ZMQ_STATIC`을 정의하고 `ws2_32`, `rpcrt4`, `iphlpapi`도 링크한다.

설정:

- 공유 설정은 props 파일 두 개에 있다. 값은 루트 `CMakeLists.txt`와 같게 유지한다.
  - `wirecore.config.props` - 툴셋, 문자 집합, 디버그 런타임. `Microsoft.Cpp.props`보다 먼저 import된다.
  - `wirecore.props` - include 경로, 전처리기 정의, C++20, `/W4 /utf-8`, 출력 디렉터리,
    protobuf와 libzmq 경로와 링크.
- 개별 vcxproj에는 컴파일러 옵션을 두지 않는다. props를 고친다.
  유일한 예외는 생성 코드다: `wirecore_proto.vcxproj`와 `tests\wire_test.vcxproj`가 그 경고를 끈다.
- protobuf와 libzmq 헤더, 생성 코드 폴더, `third_party\spdlog\include`는 `ExternalIncludePath`에 있어
  `/W4` 경고에서 제외된다.
- 경로는 `$(SolutionDir)`가 아니라 props 파일 기준 상대 경로라서 vcxproj 하나만으로도 빌드된다.
- 출력 루트는 `WirecoreOutRoot`이고 기본값은 props 파일 옆의 `build\vs\`다.
  - `wirecore.props`를 import하기 전에 (끝에 \를 붙여) 설정하면 `OutDir`와 `IntDir`가 옮겨진다.
  - protobuf와 libzmq 설치본, 생성 코드 폴더(`WirecoreGenDir`, `build\vs\gen\`)는 wirecore 안에 남는다.
- 미리 컴파일된 헤더는 쓰지 않는다.

참조:

- spdlog는 header-only라서 사전 빌드 단계가 없다. `wirecore\logging\logger.cpp`만 include한다.
- 로그를 쓰는 실행 파일은 `wirecore_logging`을 직접 참조한다. `wirecore_proto`를 쓰는 실행 파일은 그것을 직접
  참조한다.
- `wirecore_link`를 쓰는 실행 파일은 `wirecore_link`와 `wirecore_logging`을 참조한다. `wirecore_link` 자신은 아무것도
  참조하지 않으므로 `wirecore_logging.lib`는 한 번만 링크된다.
- `wirecore_backend`를 쓰는 실행 파일은 `wirecore_backend`, `wirecore_app`, `wirecore_link`, `wirecore_logging`,
  `wirecore_proto`를 참조한다. echo 서비스를 쓰면 `wirecore_echo`도 참조한다.
- `wirecore_gateway`를 쓰는 실행 파일은 `wirecore_gateway`, `wirecore_app`, `wirecore_link`, `wirecore_logging`,
  `wirecore_proto`를 참조한다.
- `wirecore_app`, `wirecore_backend`, `wirecore_echo`, `wirecore_gateway`는 빌드 순서를 위해서만 `wirecore_proto`를
  참조하고 링크해 넣지 않는다.
- `wire_test`는 빌드 순서를 위해 `wirecore_proto`를 참조한다: 둘 다 `WirecoreGenDir`에 protoc를 돌린다.

소스 파일을 추가하거나 지우면 세 곳(`CMakeLists.txt`, `.vcxproj`, `.vcxproj.filters`)을 건드린다. 어긋나면 CTest
`check_vs_sync`가 실패한다. 절차는 아래 "변경 절차"에 있다.

### GitHub Actions

`.github/workflows/ci.yml`이 세 CMake 프리셋을 빌드하고 CTest 테스트 다섯을 돌린다.

| 잡 | 러너 | 컴파일러 | CMake |
|---|---|---|---|
| `windows-debug` | `windows-latest` | MSVC (러너의 최신 VS) | latest |
| `linux` | `ubuntu-22.04` | g++ 11 | 3.21.x (선언한 최소 버전) |
| `macos` | `macos-latest` | Apple clang | latest |

- CI는 `master`로의 모든 push, `master`로의 pull request, 수동 실행(`workflow_dispatch`)에서 돈다.
- `*.md`, `LICENSE`, `NOTICE`만 바뀐 push나 pull request는 실행하지 않는다(`paths-ignore`).
- 서브모듈은 재귀적으로 체크아웃한다.
- Windows: vswhere가 Visual Studio를 찾고 `vcvars64.bat`이 Ninja 프리셋에 필요한 개발자 환경을 잡는다.
- Linux와 macOS는 컴파일 결과를 ccache로 실행 사이에 보관한다. 빌드 시간의 대부분은 protobuf다.
- VS 솔루션은 CI에서 빌드하지 않는다.
- `macos` 잡은 러너를 기다리다 단계 하나 없이 취소될 수 있다
  (`The job was not acquired by Runner of type hosted`). GitHub의 macOS 러너 용량 문제이고 코드 문제가 아니다.
  그 잡만 다시 돌린다: `gh run rerun <run-id> --failed`.

## wirecore를 서브모듈로 쓰기

애플리케이션은 wirecore를 `third_party/wirecore`에 추가하고 그 위에 자기 프로젝트를 빌드한다.

```
git submodule add https://github.com/ewanshin/wirecore.git third_party/wirecore
git submodule update --init --recursive
```

- 애플리케이션은 `--recursive`로 클론한다. wirecore 자신의 서브모듈도 함께 온다.
- 서브모듈은 CI가 통과한 wirecore 커밋으로만 옮긴다.

CMake:

```
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
add_subdirectory(third_party/wirecore)
add_executable(MyServer main.cpp)
target_link_libraries(MyServer PRIVATE wirecore::gateway)
```

- 루트 `CMakeLists.txt`는 최상위 프로젝트로도, `add_subdirectory` 아래에서도 동작한다.
- `docs/architecture.ko.md`의 "프로젝트"에 있는 타깃을 정의한다. 라이브러리마다 `wirecore::` 별칭이 있다.
- `wirecore_asio`(`wirecore::asio`), `wirecore_zmq`(`wirecore::zmq`), `wirecore_options`도 정의한다.
- wirecore의 테스트는 최상위 프로젝트일 때만 추가된다(`PROJECT_IS_TOP_LEVEL`).
- 애플리케이션은 자기 타깃에 C++20을 설정한다. wirecore의 타깃은 그것을 넘겨주지 않는다.
- wirecore 타깃이 wirecore의 루트를 include 경로에 넣는다: `#include "wirecore/lpn/frame.h"`.
- 애플리케이션은 wirecore의 asio, protobuf, spdlog, libzmq를 쓴다: 각각 한 벌이다.
- 애플리케이션의 클라이언트 메시지는 자기 proto 라이브러리에 둔다. `wirecore_proto`는 서버 설정 스키마를
  담는다.

Visual Studio:

- 애플리케이션의 `.sln`은 `third_party\wirecore\`의 wirecore `.vcxproj` 파일을 추가한다.
- 애플리케이션의 props는 공유 설정을 위해 `third_party\wirecore\wirecore.props`를 import한다.
- `tools\build_protobuf.ps1`과 `tools\build_zmq.ps1`은 `third_party\wirecore\`에서 실행한다. 두 솔루션 모두
  `third_party\wirecore\third_party\_install\`을 쓴다.
- "설치되지 않았다" 오류는 `tools\` 아래의 스크립트를 가리킨다. `wirecore.props`를 import하기 전에
  `WirecoreToolsHint`를 `third_party\wirecore\tools\`(끝에 \ 포함)로 정하면 맞는 폴더를 가리킨다.
- wirecore의 프로젝트는 `wirecore.props`만 import한다. 그 출력을 애플리케이션 옆으로 옮기려면 `WirecoreOutRoot`를
  전역 속성으로 넘기거나 그 위의 `Directory.Build.props`에 설정한다.

## 실행

두 서버는 저장소 루트에서 각자의 터미널로 띄운다. 예시 파일은 서로 맞는다: `EchoServer`는 19101에서 gateway를,
`GatewayServer`는 19100에서 클라이언트를 기다린다.

```
.\build\windows-debug\bin\EchoServer.exe --ip 127.0.0.1 --sid 0.0.11.1 --config EchoServer\echo_config.example.json
.\build\windows-debug\bin\GatewayServer.exe --ip 127.0.0.1 --sid 0.0.2.1 --config GatewayServer\gateway_config.example.json
```

Linux와 macOS에서는:

```
./build/linux/bin/EchoServer --ip 127.0.0.1 --sid 0.0.11.1 --config EchoServer/echo_config.example.json
./build/linux/bin/GatewayServer --ip 127.0.0.1 --sid 0.0.2.1 --config GatewayServer/gateway_config.example.json
```

- 서버는 Ctrl+C로 멈춘다. 키: `docs/architecture.ko.md`의 "EchoServer"와 "GatewayServer".
- `EchoServer` 예시 파일의 `mode`는 `echo`다. `sink`와 `multicast`는 그 키로 정한다(`docs/architecture.ko.md`의
  "EchoServer").
- wirecore에는 클라이언트가 없다. `docs/protocol.ko.md`의 와이어를 쓰는 클라이언트가 `GatewayServer`에 접속한다.
  예: strandwire의 `NetworkClient`나 `DummyClient`.
- `EchoServer`는 채팅 메시지를 처리하지 않는다. `echo` mode에서 LOBBY 터널을 연 클라이언트는 자기가 보낸
  `login_req`를 그대로 돌려받고 로그인하지 못한다.

## 변경 절차

**소스 파일 추가/삭제.** 세 곳을 고친다: 해당 `CMakeLists.txt`, `.vcxproj`, `.vcxproj.filters`.

- CTest `check_vs_sync`가 vcxproj의 `ClCompile` 목록과 CMake 타깃의 `SOURCES`를 비교해 어긋나면 실패한다.
- `wirecore_proto`는 `CustomBuild`의 `.proto` 목록을 비교한다.
- 새 프로젝트(타깃)는 `tests/CMakeLists.txt`의 검사 목록과 `.sln`에도 추가한다.
- 개별 vcxproj에 컴파일러 옵션을 두지 않는다. `wirecore.props` / `wirecore.config.props`를 고치고 값을 루트
  `CMakeLists.txt`와 같게 유지한다. 유일한 예외는 경고를 끄는 생성 코드(`wirecore_proto.vcxproj`,
  `tests\wire_test.vcxproj`)다.

**서버 설정 `.proto` 추가.** 서버마다 스키마 파일 하나, `wirecore/proto/<server>_config.proto`.

- `wirecore/proto/CMakeLists.txt`의 `WIRECORE_PROTO_FILES`, `wirecore_proto.vcxproj`의 `CustomBuild`/`ClCompile`,
  `.filters`에 추가한다.
- 모든 서버가 공유하는 섹션은 `base_config.proto`에 둔다.

**클라이언트 메시지 `.proto` 파일**은 애플리케이션의 것이다.

- 패키지와 메시지 이름이 msgid를 결정한다: **이름을 바꾸면 와이어 계약이 바뀐다.**
- 규약(`docs/protocol.ko.md` 8절): proto2, 소문자 snake_case, 접미사 `_req`/`_res`/`_noti`, 응답의 첫 필드는
  `required int32 error_code_ = 1`, 에러 코드는 도메인별 100 단위 범위.

**변경 검증.** Windows에서 CMake와 VS 솔루션으로, Linux(WSL2)에서 빌드하고 CTest 테스트를 돌린다. Mac이
켜져 있으면 macOS 검사도 돌린다("macOS").

메시지 추가와 와이어 변경: `docs/architecture.ko.md`의 "변경 절차".
