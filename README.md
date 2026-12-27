# wirecore

English | [한국어](README.ko.md)

Shared C++20 server code on standalone asio and ZeroMQ. A TCP gateway holds the client connections and forwards
packets without reading them; backend servers behind it do the application work. Between servers there is one ZeroMQ
connection per server pair.

- Applications take wirecore as a git submodule and build their servers on it.
- wirecore has no client and no application server. `EchoServer` is the example backend that tests and measures the
  gateway.
- The client wire comes from strandwire (https://github.com/ewanshin/strandwire).

## Layers

Each layer is one concern. The folders that hold it today are on the right.

| Layer | What | Folders |
|---|---|---|
| L0 | Client wire, server link record codec, console and UTF-8 helpers, logger | `wirecore/lpn/`, `wirecore/link/` (`wire.h`, `record.h`), `wirecore/common/`, `wirecore/logging/` |
| L1 | Transport: client accept, shard runtime, client session I/O | Inside `wirecore/gateway/` (`gateway_server`, `gateway_shard`, `gateway_session`) |
| L2 | Process lifecycle and configuration: command line, environment file, stop signal, config schemas | `wirecore/app/`, `wirecore/proto/` |
| L3 | ZeroMQ server link and backend shards | `wirecore/link/`, `wirecore/backend/` |
| Gateway | Tunnels, backend table, link handler, the gateway process | `wirecore/gateway/`, `GatewayServer/` |

- A folder `wirecore/<name>/` is the target `wirecore_<name>`, with the alias `wirecore::<name>`.
- `wirecore_app` (L2) uses `wirecore_link` (L3), for the `link` settings.
- Headers are included from the repository root (`"wirecore/lpn/frame.h"`). Every name is in namespace `wirecore`.

Example and tests:

| Name | What it is |
|---|---|
| `EchoServer` | Backend that tests and measures the gateway: modes `echo`, `sink`, `multicast` |
| `wirecore/echo/` | The service of `EchoServer`, and the example of a service |
| `wire_test` | Byte-level test of the client wire |
| `link_test` | Server link test (record bytes, libzmq, `link_hub` between real sockets) |
| `backend_test` | Session table, shards, echo service and backend configuration test |
| `gateway_test` | Gateway normal and failure paths against scripted backends and raw clients; gateway configuration |

## Build

```
git submodule update --init
cmake --preset windows-debug    # or linux / macos
cmake --build --preset windows-debug
ctest --preset windows-debug
```

The Visual Studio solution is `wirecore.sln`. Both are described in `docs/build.md`.

## Use as a submodule

```
git submodule add https://github.com/ewanshin/wirecore.git third_party/wirecore
git submodule update --init --recursive
```

In the application's `CMakeLists.txt`, `add_subdirectory(third_party/wirecore)` and link the targets it needs.
CMake and Visual Studio details: `docs/build.md`, "Using wirecore as a submodule".

## Documents

| Document | Contents |
|---|---|
| `docs/architecture.md` | Origin, projects, client wire summary, tests, change procedures |
| `docs/build.md` | Building on each OS (CMake, Visual Studio solution, protobuf, libzmq), running the servers, use as a submodule |
| `docs/protocol.md` | Client protocol and server link: byte layout, messages, examples, design decisions, change guide |

Every document has a Korean mirror next to it (`*.ko.md`). Code comments are English followed by Korean.

## Dependencies

| Library | Version | License | How |
|---|---|---|---|
| asio (standalone) | 1.38.2 | BSL-1.0 | git submodule, header-only |
| protobuf | 3.21.12 | BSD-3-Clause | git submodule, built from source |
| spdlog | 1.17.0 | MIT | git submodule, header-only |
| libzmq | 4.3.5 | MPL-2.0 | git submodule, built from source, static |

## License

MIT License. See `LICENSE`. The origin, the EasyGameServer notice and the libzmq notice are in `NOTICE`.
