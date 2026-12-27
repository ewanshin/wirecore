# Build and run

English | [한국어](build.ko.md)

How to build wirecore on each OS with CMake or the Visual Studio solution, how to run its servers and tests, and how
to use it as a submodule. What the targets are is in `docs/architecture.md`.

**Both build systems are maintained**, the CMake presets and the hand-maintained Visual Studio solution. Every change
that affects the build goes into both, and both are verified.

## Build

Requirements: CMake 3.21+, Ninja, a C++20 compiler (MSVC of Visual Studio 2022 (17.x) or later, GCC 11+, Clang 14+).

The CMake minimum is fixed at 3.21 so that Ubuntu 22.04 LTS's stock CMake (3.22) can build it.
Features from 3.25 on (`add_subdirectory(... SYSTEM)`, preset schema 4+) are not used.

```
git submodule update --init
cmake --preset windows-debug       # or linux / macos
cmake --build --preset windows-debug
ctest --preset windows-debug
```

- Output: `build/<preset>/bin/`.
- These presets build Debug. The Release ones are `windows-release`, `linux-release`, `macos-release`.
  Measure performance with those.
- Single test: `ctest --preset windows-debug -R wire_test --output-on-failure`.
- The first build compiles protobuf, protoc and libzmq from source: a few extra minutes.
- The protobuf and libzmq `cmake_minimum_required` deprecation warnings under CMake 4 are harmless.
- CMake 4 rejects the `cmake_minimum_required(2.8.12)` of libzmq 4.3.5. `CMakeLists.txt` sets
  `CMAKE_POLICY_VERSION_MINIMUM=3.5` for the libzmq subdirectory only; `tools\build_zmq.ps1` passes it to CMake.
  CMake 3.21-3.31 does not need it.

### Windows (CMake)

The Ninja preset needs the VS developer environment. From a plain PowerShell:

```
cmd /c "call ""%ProgramFiles%\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"" >nul 2>&1 && cmake --preset windows-debug && cmake --build --preset windows-debug && ctest --preset windows-debug"
```

- A newer Visual Studio has its own folder, e.g. `...\Microsoft Visual Studio\18\Community\...`.
- Calling it through git bash's `cmd //c` fails silently. Use PowerShell.
- `windows-release`, wirecore `c5020e7`: `wire_test`, `link_test`, `backend_test` and `gateway_test` were run 30 times
  each with 0 failures.

### Linux (verified on WSL2)

WSL2 Ubuntu 22.04, presets `linux` and `linux-release`. Results: `docs/architecture.md`, "Current state".

```
rsync -a --delete --exclude .git --exclude .vs --exclude build \
      --exclude third_party/_install --exclude third_party/_build /mnt/<drive>/<repo>/ ~/wirecore-linux/
cd ~/wirecore-linux && cmake --preset linux && cmake --build --preset linux && ctest --preset linux
```

- Building directly on `/mnt/<drive>` (the Windows file system) is very slow. Copy into the WSL home first.
- `.vs` is locked by Visual Studio; exclude it from the copy.
- Shell scripts are checked out with LF on every OS (`.gitattributes`), so the copy runs as is.
- Calling WSL from PowerShell mangles `$` variables and quotes. Put the script in a file and run
  `wsl.exe -d Ubuntu -- bash /mnt/c/.../script.sh`.
- `sudo` needs a password, so a script cannot use it. Install packages by hand beforehand.
- A server inside WSL2 is reachable from Windows at `127.0.0.1:<port>`. Use that for cross-connection checks.

### macOS (verified over SSH)

macOS arm64 with Apple clang, presets `macos` and `macos-release`. Results: `docs/architecture.md`, "Current state".

A Mac on the LAN (`<user>@<mac-host>`, key authentication). The script below uses a GitHub clone at `<repo>`.

```
tr -d '\r' < script.sh | ssh -o BatchMode=yes <user>@<mac-host> 'bash -s'
# inside script.sh:
cd <repo>
export PATH="/opt/homebrew/bin:$PATH"
git fetch origin && git reset --hard origin/master
git submodule update --init --depth 1
cmake --preset macos && cmake --build --preset macos && ctest --preset macos
```

- With a GitHub clone, **the commit under test must be pushed to origin first.**
  The script resets the clone to it; `build/` is gitignored, so remove only logs afterwards.
- To test a commit without pushing it: `git bundle create <file> --all`, copy the file to the Mac, clone it into a new
  folder, check out the branch, run `git submodule update --init --recursive`, then the three `cmake`/`ctest` commands.
  Delete the folder afterwards.
- The Mac may be off or asleep. If SSH times out, record the macOS check as pending.
- Long runs: start them with `nohup caffeinate -i <command> > /tmp/<log> 2>&1 < /dev/null &` and poll the log.
  The Mac stays awake and the run survives a dropped SSH connection.
- Non-interactive SSH shells have no Homebrew on PATH. Prepend `/opt/homebrew/bin` in the script.
- Send scripts as files through standard input. Strip CRs from files created on Windows.
- Run the tests under the SSH shell's default `ulimit -n` 256. They must pass there.
- If the Mac's firewall is on, a listening server pops a permission dialog. It must be answered at the Mac.

### Visual Studio solution (Windows, hand-maintained)

Day-to-day Windows development uses `wirecore.sln` at the root. It is maintained by hand, not generated by CMake.

- 13 projects: `wirecore_logging`, `wirecore_link`, `wirecore_proto`, `wirecore_app`, `wirecore_backend`,
  `wirecore_echo`, `wirecore_gateway`, `GatewayServer`, `EchoServer`, `wire_test`, `link_test`, `backend_test`,
  `gateway_test`.
- Visual Studio 2022 (17.x): configurations `Debug|x64` / `Release|x64`, toolset v143. The two scripts below use the
  CMake generator `Visual Studio 17 2022`.
- The vcxproj files sit in their source folders. Output: `build\vs\<Configuration>\bin\`.

**On a new PC, install protobuf and libzmq once first.** Run a script again after changing its submodule version.

```
powershell -ExecutionPolicy Bypass -File tools\build_protobuf.ps1
powershell -ExecutionPolicy Bypass -File tools\build_zmq.ps1
& "$env:ProgramFiles\Microsoft Visual Studio\2022\Community\MSBuild\Current\Bin\MSBuild.exe" wirecore.sln /m /p:Configuration=Debug /p:Platform=x64
.\build\vs\Debug\bin\wire_test.exe
.\build\vs\Debug\bin\link_test.exe
.\build\vs\Debug\bin\backend_test.exe
.\build\vs\Debug\bin\gateway_test.exe
```

- The scripts use the `cmake` on PATH. If `cmake` is not on PATH, run it from "Developer PowerShell for VS 2022".
- While a built executable is running, linking that configuration fails with `LNK1104` or `LNK1201`. Stop it first.

protobuf:

- The solution does not build protobuf; it links the installed output.
- The script installs Debug and Release into `third_party\_install\protobuf\<Configuration>\`
  (`bin\protoc.exe`, `lib\libprotobuf(d).lib`, `include\`).
- Without the install, the `wirecore_proto` build fails with a message to run the script.
- The install folder and `third_party\_build\` are gitignored.

libzmq:

- Static only, built with the dynamic CRT (`/MD`, `/MDd`). The solution links the installed output.
- The script installs Debug and Release into `third_party\_install\libzmq\<Configuration>\`
  (`lib\libzmq.lib`, `include\`).
- Every executable links it. Without the install, its build fails with a message to run the script.
- A program that uses it defines `ZMQ_STATIC` and also links `ws2_32`, `rpcrt4` and `iphlpapi`.

Settings:

- Shared settings live in two props files. Keep the values equal to the root `CMakeLists.txt`.
  - `wirecore.config.props` - toolset, character set, debug runtime. Imported before `Microsoft.Cpp.props`.
  - `wirecore.props` - include paths, preprocessor definitions, C++20, `/W4 /utf-8`, output directories,
    protobuf and libzmq paths and linking.
- No compiler options in individual vcxproj files; edit the props.
  The one exception is generated code: `wirecore_proto.vcxproj` and `tests\wire_test.vcxproj` disable its warnings.
- protobuf and libzmq headers, the generated-code folder and `third_party\spdlog\include` are on `ExternalIncludePath`,
  excluded from `/W4` warnings.
- Paths are relative to the props file, not `$(SolutionDir)`, so a vcxproj builds on its own.
- The output root is `WirecoreOutRoot`, by default `build\vs\` next to the props file.
  - Set it (with a trailing backslash) before `wirecore.props` is imported to move `OutDir` and `IntDir`.
  - The protobuf and libzmq installs and the generated-code folder (`WirecoreGenDir`, `build\vs\gen\`) stay in wirecore.
- No precompiled headers.

References:

- spdlog is header-only, so there is no prebuild step. Only `wirecore\logging\logger.cpp` includes it.
- Executables that log reference `wirecore_logging` directly; executables that use `wirecore_proto` reference it
  directly.
- Executables that use `wirecore_link` reference `wirecore_link` and `wirecore_logging`. `wirecore_link` itself
  references nothing, so `wirecore_logging.lib` is linked once.
- Executables that use `wirecore_backend` reference `wirecore_backend`, `wirecore_app`, `wirecore_link`,
  `wirecore_logging` and `wirecore_proto`. Those that use the echo service also reference `wirecore_echo`.
- Executables that use `wirecore_gateway` reference `wirecore_gateway`, `wirecore_app`, `wirecore_link`,
  `wirecore_logging` and `wirecore_proto`.
- `wirecore_app`, `wirecore_backend`, `wirecore_echo` and `wirecore_gateway` reference `wirecore_proto` only for the
  build order, without linking it in.
- `wire_test` references `wirecore_proto` for the build order: both run protoc into `WirecoreGenDir`.

Adding or removing a source file touches three places (`CMakeLists.txt`, `.vcxproj`, `.vcxproj.filters`); the CTest
`check_vs_sync` fails on drift. The procedure is in "Change procedures" below.

### GitHub Actions

`.github/workflows/ci.yml` builds the three CMake presets and runs the five CTest tests.

| Job | Runner | Compiler | CMake |
|---|---|---|---|
| `windows-debug` | `windows-latest` | MSVC (the runner's latest VS) | latest |
| `linux` | `ubuntu-22.04` | g++ 11 | 3.21.x (the declared minimum) |
| `macos` | `macos-latest` | Apple clang | latest |

- CI runs on every push to `master`, on pull requests to `master` and by hand (`workflow_dispatch`).
- A push or pull request that changes only `*.md`, `LICENSE` or `NOTICE` does not start it (`paths-ignore`).
- Submodules are checked out recursively.
- Windows: vswhere finds Visual Studio and `vcvars64.bat` sets up the developer environment the Ninja preset needs.
- Linux and macOS keep compiler output in ccache between runs. protobuf is most of the build time.
- The VS solution is not built in CI.
- A `macos` job can be cancelled after waiting for a runner, with no steps run
  (`The job was not acquired by Runner of type hosted`). This is GitHub's macOS runner capacity, not the code.
  Rerun only that job: `gh run rerun <run-id> --failed`.

## Using wirecore as a submodule

An application adds wirecore under `third_party/wirecore` and builds its own projects on top of it.

```
git submodule add https://github.com/ewanshin/wirecore.git third_party/wirecore
git submodule update --init --recursive
```

- Clone the application with `--recursive`: wirecore's own submodules come with it.
- Move the submodule only to a wirecore commit whose CI is green.

CMake:

```
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
add_subdirectory(third_party/wirecore)
add_executable(MyServer main.cpp)
target_link_libraries(MyServer PRIVATE wirecore::gateway)
```

- The root `CMakeLists.txt` works as a top-level project and under `add_subdirectory`.
- It defines the targets of `docs/architecture.md`, "Projects", each library with a `wirecore::` alias.
- It also defines `wirecore_asio` (`wirecore::asio`), `wirecore_zmq` (`wirecore::zmq`) and `wirecore_options`.
- wirecore's tests are added only when it is the top-level project (`PROJECT_IS_TOP_LEVEL`).
- The application sets C++20 for its own targets. wirecore's targets do not pass it on.
- The wirecore targets put wirecore's root on the include path: `#include "wirecore/lpn/frame.h"`.
- The application uses wirecore's asio, protobuf, spdlog and libzmq: one copy of each.
- The application's client messages go in its own proto library. `wirecore_proto` holds the server configuration
  schemas.

Visual Studio:

- The application's `.sln` adds wirecore's `.vcxproj` files from `third_party\wirecore\`.
- The application's props import `third_party\wirecore\wirecore.props` for the shared settings.
- Run `tools\build_protobuf.ps1` and `tools\build_zmq.ps1` from `third_party\wirecore\`. Both solutions use
  `third_party\wirecore\third_party\_install\`.
- The "not installed" errors name the scripts under `tools\`. Set `WirecoreToolsHint` to
  `third_party\wirecore\tools\` (with the trailing backslash) before `wirecore.props` is imported, so that they name the
  right folder.
- wirecore's projects import only `wirecore.props`. To move their output next to the application's, pass
  `WirecoreOutRoot` as a global property or set it in a `Directory.Build.props` above them.

## Run

Run the two servers from the repository root, each in its own terminal. The example files fit each other:
`EchoServer` listens for gateways on 19101, `GatewayServer` for clients on 19100.

```
.\build\windows-debug\bin\EchoServer.exe --ip 127.0.0.1 --sid 0.0.11.1 --config EchoServer\echo_config.example.json
.\build\windows-debug\bin\GatewayServer.exe --ip 127.0.0.1 --sid 0.0.2.1 --config GatewayServer\gateway_config.example.json
```

On Linux and macOS:

```
./build/linux/bin/EchoServer --ip 127.0.0.1 --sid 0.0.11.1 --config EchoServer/echo_config.example.json
./build/linux/bin/GatewayServer --ip 127.0.0.1 --sid 0.0.2.1 --config GatewayServer/gateway_config.example.json
```

- Ctrl+C stops a server. Keys: `docs/architecture.md`, "EchoServer" and "GatewayServer".
- The `EchoServer` example file has `mode` `echo`. `sink` and `multicast` are set by that key
  (`docs/architecture.md`, "EchoServer").
- wirecore has no client. A client of the wire in `docs/protocol.md` connects to `GatewayServer`, for example
  strandwire's `NetworkClient` or `DummyClient`.
- `EchoServer` does not speak the chat messages. In mode `echo` a client that opens the LOBBY tunnel gets its own
  `login_req` back and never logs in.

## Change procedures

**Adding or removing a source file.** Update three places: that `CMakeLists.txt`, the `.vcxproj`, and the
`.vcxproj.filters`.

- The CTest `check_vs_sync` compares the vcxproj `ClCompile` list with the CMake target's `SOURCES` and fails on drift.
- For `wirecore_proto` it compares the `CustomBuild` `.proto` list.
- A new project (target) must also be added to the check list in `tests/CMakeLists.txt` and to the `.sln`.
- No compiler options in individual vcxproj files; edit `wirecore.props` / `wirecore.config.props` and keep
  the values equal to the root `CMakeLists.txt`. The one exception is generated code (`wirecore_proto.vcxproj`,
  `tests\wire_test.vcxproj`), whose warnings are disabled.

**Adding a server configuration `.proto`.** One schema file per server, `wirecore/proto/<server>_config.proto`.

- Add it to `WIRECORE_PROTO_FILES` in `wirecore/proto/CMakeLists.txt`, to `CustomBuild`/`ClCompile` in
  `wirecore_proto.vcxproj`, and to `.filters`.
- A section that every server shares goes in `base_config.proto`.

**Client message `.proto` files** belong to the application.

- Package and message names determine the msgid: **renaming changes the wire contract.**
- Conventions (`docs/protocol.md` section 8): proto2, lower snake_case, suffixes `_req`/`_res`/`_noti`, the first
  field of a response is `required int32 error_code_ = 1`, error codes in ranges of 100 per domain.

**Verifying a change.** Build and run the CTest tests on Windows with CMake and with the VS solution, and
on Linux (WSL2). Run the macOS check when the Mac is reachable ("macOS").

Adding a message and changing the wire: `docs/architecture.md`, "Change procedures".
