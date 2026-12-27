# Architecture

English | [한국어](architecture.ko.md)

What the code is and how it runs: the folders and build targets, each project, the client wire protocol
summary and what the tests check. The protocol itself is specified in `docs/protocol.md`; how to build and run
is in `docs/build.md`.

## Origin

- wirecore was imported from an earlier private project.
- That project started from strandwire (https://github.com/ewanshin/strandwire). The client wire protocol
  (`wirecore/lpn/`), the logger (`wirecore/logging/`) and `wire_test` come from there.
- strandwire is a reduced rewrite of zeliard/EasyGameServer (MIT). Its notice is in `NOTICE`.

## Overview

wirecore is the server code that applications share: a gateway that holds the client connections, backend servers
behind it, and the ZeroMQ link between them.

- Applications take it as a git submodule (`docs/build.md`, "Using wirecore as a submodule").
- wirecore has no client and no application server. `EchoServer` is the example backend.
- Log strings inside the sources are English.

- The library sources are in `wirecore/`. The include root is the repository root: `#include "wirecore/lpn/frame.h"`.
- Every name is in namespace `wirecore`, with `lpn`, `link`, `logging`, `console`, `utf8`, `os_limits`, `testing` and
  `config` (generated from the proto package) nested in it. This document leaves out the `wirecore::` prefix.

There are 13 projects (build targets with a vcxproj) and 3 header-only library targets without one. The root
`CMakeLists.txt` also defines three build-option targets without one: `wirecore_asio`, `wirecore_zmq` and
`wirecore_options`. Other folders and files:

- `wirecore/lpn/` - the client wire protocol implementation. Header-only. VS: the `wirecore\lpn` filter of
  `wire_test`.
- The headers in `wirecore/common/`:
  - `server_define.h` - a constant unrelated to the wire (`LISTEN_PORT`).
  - `utf8.h` - strict UTF-8 validation.
  - `error_text.h` - locale-independent English descriptions of `std::error_code`.
  - `console.h` - console UTF-8 I/O helpers (`utf8_args` for the two servers' argv) and the ESC key watcher.
    Included only from `main.cpp` files.
  - `os_limits.h` - limits the OS puts on a server (the listen queue cap, open files). Used by `gateway_server`.
  - `acceptor_options.h` - `set_listen_options`, the socket option of a listening acceptor: `SO_EXCLUSIVEADDRUSE`
    on Windows, `SO_REUSEADDR` elsewhere. Used by `gateway_server`.
  - Outside `third_party/`, `tests/` and `wirecore/testing/`, C++ platform branches are only in `console.h`,
    `os_limits.h`, `acceptor_options.h` and `wirecore/logging/logger.cpp` (the spdlog options for Windows console
    output).
- `wirecore.sln`, `wirecore.props`, `wirecore.config.props` - the hand-maintained VS solution and its
  shared property sheets.
- `tools/build_protobuf.ps1`, `tools/build_zmq.ps1` - install protobuf and libzmq for the VS solution into
  `third_party/_install/`.
- `.github/workflows/ci.yml` - GitHub Actions build and test on three OSes (`docs/build.md`, "GitHub Actions").
- `third_party/` - four git submodules.
  - `asio` - 1.38.2, headers in `third_party/asio/include/`.
  - `protobuf` - tag `v3.21.12`.
  - `spdlog` - tag `v1.17.0`, used header-only.
  - `libzmq` - tag `v4.3.5`, static. wirecore's CMake target for it is `wirecore_zmq`.
- `docs/protocol.md` - **the reference for the client protocol.**

## Projects

A folder `wirecore/<name>/` = the CMake target `wirecore_<name>` (alias `wirecore::<name>`) = the vcxproj
`wirecore_<name>`. An executable's folder, target and vcxproj share one name. The exception is `tests/`. In "Depends
on", a wirecore target is written by its folder name.

| Project | Kind | Folder | Depends on | Summary |
|---|---|---|---|---|
| `wirecore_common` | header-only | `wirecore/common/` | asio | Console, UTF-8, error text, OS limits, acceptor options, server constant |
| `wirecore_lpn` | header-only | `wirecore/lpn/` | common, protobuf | The client wire protocol |
| `wirecore_logging` | static lib | `wirecore/logging/` | spdlog | Wrapper around spdlog's asynchronous logger |
| `wirecore_link` | static lib | `wirecore/link/` | lpn, logging, libzmq | Server link: records, link thread, connection notices, PING/PONG, peer liveness |
| `wirecore_proto` | static lib | `wirecore/proto/` | protobuf | Server configuration schemas (`.proto`) and generated code |
| `wirecore_app` | static lib | `wirecore/app/` | lpn, logging, link, proto | What server processes share: command line, environment file, stop signal |
| `wirecore_backend` | static lib | `wirecore/backend/` | lpn, logging, link, proto, app | What backends share: session table, shards, process lifecycle |
| `wirecore_echo` | static lib | `wirecore/echo/` | backend, proto | The echo service, the example of a service |
| `wirecore_gateway` | static lib | `wirecore/gateway/` | lpn, logging, link, app | The gateway: client sessions, shards, tunnels, backend table, link handler, process lifecycle |
| `wirecore_testing` | header-only | `wirecore/testing/` | common | `test_support.h`, for test executables |
| `GatewayServer` | executable | `GatewayServer/` | gateway | The gateway process |
| `EchoServer` | executable | `EchoServer/` | echo | Backend that tests and measures the gateway: modes `echo`, `sink`, `multicast` |
| `wire_test` | test | `tests/` | lpn, testing (compiles `tests/wire_test.proto`) | Byte-level wire format test |
| `link_test` | test | `tests/` | link, testing | Server link test |
| `backend_test` | test | `tests/` | backend, echo, testing | Session table, shards, echo service and backend configuration test |
| `gateway_test` | test | `tests/` | gateway, backend, echo, testing | Gateway normal and failure paths against scripted backends; gateway configuration; one run against the real backend code |

### logging

`logging::logger`, a wrapper around spdlog's asynchronous logger.

- Pattern `[date time.ms][module][level][thread]message`, levels trace..fatal.
- Arguments are streamed, no format string: `server_log.info("[", name, "] closed: ", why)`.
- The file log is **optional and off by default.** No file when `configuration::folder_name` is empty.
  A server's `log.dir` key turns on a daily file.
- Only `logger.cpp` includes spdlog. Projects that log pay neither spdlog's include path nor its compile time.
- Uses its own thread pool instead of the global registry.
- On Windows it writes to the console with `WriteConsoleW`, so UTF-8 names display regardless of the code page.
  The option macros are at the top of `logger.cpp`.

Access goes through one singleton macro per module.
Server code (`wirecore_link` and the servers) uses `server_log` from `wirecore/logging/server_log.h`: one logger per
process. The macro expands to `::wirecore::server_logger::instance()`, so it works in any namespace.
An application may define its own macro the same way, for example a client's `client_log`.

**Lifetime rules:**

- `main()` calls `start({level, module name, folder})` and calls `stop()` before it returns.
  During static destruction spdlog's internal statics may already be gone.
- Logging before `start()` or after `stop()` is silently dropped.
- Call `start`/`stop` only before worker threads start and after they are joined.

### link

`link_hub`, the server link of one process. Bytes: `docs/protocol.md` section 17. The record layout (`record.h`) and
the link constants (`wire.h`) are in the same folder, in namespace `link`.

- One link thread per process. It owns the ROUTER, the DEALERs and the inproc PULL.
- The hub makes the ZeroMQ context and every socket. Each shard owns the inproc PUSH of its `link_sender`.
- Roles (`link_options::role`):
  - `router` - a backend. One ROUTER bound at `bind_endpoint`. It knows a gateway by its routing id.
  - `dealer` - a gateway. One DEALER per `peers` entry (sid, endpoint).
- The link thread waits in `zmq_poll` for a message, the next PING or the next death check.

| Socket | Options |
|---|---|
| DEALER | `ZMQ_ROUTING_ID` = own sid (8 bytes, big-endian), `ZMQ_IMMEDIATE=1`, `ZMQ_PROBE_ROUTER=1`, `ZMQ_SNDHWM` = `sndhwm` |
| ROUTER | `ZMQ_ROUTER_MANDATORY=1`, `ZMQ_ROUTER_HANDOVER=1`, `ZMQ_PROBE_ROUTER=1`, `ZMQ_SNDHWM` = `sndhwm` |
| inproc PULL, PUSH | HWM 0 (no limit): the link thread never blocks, so the queue drains |
| all | `ZMQ_LINGER` 1000 ms. Every send uses `ZMQ_DONTWAIT` |

`link_options` defaults: `ping_interval` 1000 ms, `dead_after` 5000 ms, `sndhwm` 10000 messages, `io_threads` 1.
`init_instance` rejects `sndhwm` 0, which ZeroMQ takes as no limit.
Each side's `dead_after` must exceed the other side's `ping_interval`: an idle peer is heard only through its PINGs.

Sending and receiving:

- A shard sends through its `link_sender`. `make_sender()` makes one per shard, after `init_instance()` and
  before `start()`.
- `link_sender::send(peer, generation, batch)` moves the batch to `inproc://link.<own sid>` without copying it: two
  frames, the head (peer sid, then generation, host byte order) and the batch. An empty batch is not sent.
- A peer's generation names its connection: 1 at its first up, one more at every up. `on_peer_up(sid, generation)`
  hands it out.
- Dropped on the link thread (debug log), and the shard learns of it through `on_peer_down`:
  - a batch for a peer that is not up;
  - a batch whose generation is not the peer's current one: it was made for an earlier connection.
- One wake reads at most 256 inproc batches (`READS_PER_WAKE`). After the reads, `link_coalescer` joins them per
  peer:
  - in arrival order, up to `link::MAX_BATCH_BYTES` per message;
  - a batch of `MAX_BATCH_BYTES` or more goes alone;
  - a lone batch goes in its own message without a copy. Several are copied into one new message.
- A joined message is still one batch on the wire, `[u32 len][record]...`. The receiver cannot tell.
- A malformed record drops the rest of its message, including batches joined after it. Only a sender bug can cause
  one.
- A refused send declares the peer dead. Its remaining groups in that drain are not sent.
- `link_handler` calls run on the link thread: `on_peer_up`, `on_peer_down`, `on_batch`, `on_tick` (every wake,
  at least every `ping_interval`).
- `on_batch` gets each message whole. It may hold several shard batches. Connection notices, PING and PONG never
  reach it.
- Inside a handler call, `send_now(peer, batch)` copies and sends at once, and `peer_alive(peer)` answers.

Liveness:

- `ZMQ_PROBE_ROUTER` makes ZeroMQ send an empty message, the connection notice, on every new connection. Both
  sides set it, so each side gets the other's.
- A connection notice brings a peer up: `on_peer_up`.
- A connection notice from a peer that is up is a new peer: `on_peer_down`, then `on_peer_up`. A restarted
  process and a short network drop look the same.
- Every `ping_interval` a PING goes to every peer that is up. A PING is answered with a PONG at once. A peer that
  is not up gets nothing.
- A peer is dead when:
  - nothing came from it for `dead_after` (every message counts);
  - a send to it is refused (`EAGAIN`, `EHOSTUNREACH`).
- The queue to a peer holds at most `sndhwm` messages. A message is at most `link::MAX_BATCH_BYTES` unless it holds
  one larger record alone. So the bound is about 10000 × 256 KiB ≈ 2.5 GiB per peer by default; there is no byte
  limit besides.
- A refused `send_now` returns false. `on_peer_down` follows when the current handler call returns.
- Every `on_peer_down` follows an `on_peer_up`, and every `on_peer_up` after the first follows the `on_peer_down` of
  the one before, across `stop` and `start` too.
- A dead backend, at a dealer: `on_peer_down`. Its DEALER is closed with linger 0, since its queue belongs to the
  old connection. A new DEALER makes a new connection, and both sides see a new peer.
- Handshake deadline, at a dealer: a backend with no connection notice within `dead_after` of its DEALER connecting
  (in `start`, or a reconnect) gets a new DEALER.
  - The first time it is logged at info, every retry after that at debug, so a backend that is not running does not
    flood the log.
- A dead gateway, at a router: `on_peer_down`. Nothing goes to it, PONG included. Its messages are dropped until
  its next connection notice. The gateway sees the silence and reconnects.
- A malformed message (`docs/protocol.md` 17.4), including `link::protocol_error` from `on_batch`, is logged
  (error, with the peer and the size) and the rest of it dropped. The peer's state does not change.
- Dropped with a log:
  - a batch from a peer that is not up (warn);
  - a PING or PONG from a peer that is not up (debug): a dead gateway keeps PINGing until it sees the silence;
  - any message from a routing id that is not 8 bytes (warn).
- Any other exception from a handler is a bug. It is not caught and ends the process.

Lifecycle:

| Method | Does |
|---|---|
| `init_instance` | Checks the options, makes the context and the inproc sockets, binds the ROUTER. Connects to no backend. `std::runtime_error` on failure |
| `start` | Connects the DEALERs, starts the link thread. Also after `stop`. A failure (e.g. a bad endpoint) throws `std::runtime_error` and leaves no connection |
| `stop` | Sends what the shards handed over before it, joins, then closes the DEALERs with their linger. The ROUTER stays. No handler call while it drains. The next `start` first reports `on_peer_down` for a peer declared dead during the drain (a refused send) and, at a dealer, for every peer that was up. Safe before `start` and twice |
| `exit_instance` | Calls `stop`, closes the remaining sockets (the ROUTER, senders' too) and the context. Safe twice. Senders are unusable after it |

Stats line:

`stop` logs one line (info) after the join. `<prefix>` is `[link <own sid>] `.

```
<prefix>stats wakes=W inproc_batches=I dropped_batches=D sent_messages=SM sent_bytes=SB received_messages=RM received_bytes=RB
```

| Key | Counts |
|---|---|
| `wakes` | Returns of `zmq_poll` |
| `inproc_batches` | Batches read from the inproc PULL |
| `dropped_batches` | Of those, the ones for a peer that is not up or made for an old generation |
| `sent_messages`, `sent_bytes` | Batch messages that a peer's socket accepted. One may hold several inproc batches. PING, PONG and connection notices are not counted |
| `received_messages`, `received_bytes` | Batch messages passed to `on_batch` |

- With no refused send, (`inproc_batches` − `dropped_batches`) / `sent_messages` is the average number of inproc
  batches in one message.
- A batch in a refused send, or left unsent behind one, is counted in `inproc_batches` but in neither
  `sent_messages` nor `dropped_batches`.
- The counts are cumulative since the hub was constructed. A restart does not reset them.
- `link_hub::stats()` returns them while the link thread is not running.

### proto

Static library of the `.proto` files and the protoc-generated code.

- Environment files of the servers: `echo_config.proto`, `gateway_config.proto`, and `base_config.proto` with the
  sections every server has (`log_config`, `link_config`). These never go on the wire.
- Their protobuf package is `wirecore.config` (C++ `wirecore::config`). So a JSON parse error that names a type says
  `wirecore.config.<message>`. The package does not change field names or JSON keys.
- Client messages belong to the application, in its own proto library. `wire_test` compiles its test copy,
  `tests/wire_test.proto`, by itself.

- Generated code is not committed. CMake puts it in `<build>/wirecore/proto/gen`, VS in `build\vs\gen`.
- Consumers write `#include "base_config.pb.h"`.
- For client messages, package and message names determine the msgid. **Renaming changes the wire contract.**
- `.proto` conventions for client messages (`docs/protocol.md` section 8):
  - proto2, lower snake_case, suffixes `_req`/`_res`/`_noti`.
  - The first field of a response is `required int32 error_code_ = 1`.
  - Error codes come in ranges of 100 per domain (1-99 system, 100- auth, 200- lobby ...).
- When adding a `.proto`, also update `WIRECORE_PROTO_FILES` in `wirecore/proto/CMakeLists.txt`,
  `CustomBuild`/`ClCompile` in `wirecore_proto.vcxproj`, and `.filters`.

### app

What every server process shares.

| File | Holds |
|---|---|
| `server_config.h` | `config_error`, `read_config_file` (protobuf JSON, unknown keys rejected), the command line (`--ip`, `--sid`, `--config`), the `log` and `link` sections of `base_config.proto`. Every problem is reported at once |
| `stop_signal.h` | `stop_signal`: installs the SIGINT/SIGTERM handler and blocks until one comes |

### backend

What the backend servers share. A backend has no client connections, only records from gateways.

| File | Holds |
|---|---|
| `backend_sessions.h` | `backend_sessions<T>`, the sessions keyed by (gateway sid, tunnel, ctx). One thread uses it |
| `shard_service.h` | `shard_service`, the application logic of one shard; `service_session`, `close_reason` |
| `backend_shard.h` | `backend_shard`: one thread's `io_context`, its sessions, its service, its batch per gateway |
| `backend_server.h` | `backend_server`: the shards, and the `link_handler` of the process's `link_hub` (role router) |
| `backend_app.h` | `backend_app`, the process: command line, environment file, logger, shards, link ROUTER, signal wait |

`backend_sessions`:

- `open` makes a session. The same key again is a new session.
- `find` returns the session and counts as hearing from it.
- `close` removes one. `take` removes one and returns its value.
- `take_gateway`, `take_expired(now)` and `take_all` remove sessions and return them with their keys.
- `drop_gateway` and `expire(now)` do the same and return the count and the keys.

Threads:

- `threads` shards (1..256), each one thread and one `io_context`.
- A session lives on shard `session_key_hash{}(key) % threads` for its whole life.
- `session_key_hash` is the splitmix64 finalizer, the same on every platform. The gateway hands out sequential ctx
  values round-robin over its backends, so an identity hash would leave shards unused.
- One link thread. It touches no session.

Link to shard (`backend_server`, on the link thread):

- `on_batch` splits a gateway batch by the shard of each key and holds the records per gateway and shard. It posts
  nothing.
- The held records go out as one post per gateway and shard that has any (`post_held`), when:
  - `on_tick` runs, at the end of every wake;
  - `on_peer_up` or `on_peer_down` is called, before its own posts.
- So a wake posts at most one batch per gateway per shard, at most gateways × shards posts, unless an up or down in
  that wake posts the held records early. Messages of several gateways may interleave in a wake; that does not add
  posts.
- A shard gets each gateway's records in their order.
- The link hub calls `on_tick` after the last `on_batch` of every wake, also in the wake that ends its loop. No
  record stays held while the link thread waits.
- A record with a tunnel id of 32 or more is ignored (warn). FAILED, CLOSE and MULTICAST are ignored too (debug).
- On `link::protocol_error` the records before the bad one stay held and are posted at the next trigger.
- `on_peer_up(sid, generation)` and `on_peer_down(sid)` are posted to every shard, behind that gateway's records
  already received. A shard handles a gateway's up before its first records.

Records at a shard:

| Record | With a session | Without |
|---|---|---|
| CONNECT | `on_close(replaced)`, then as without. A detached session: answers CONNECT, then `on_reattach` | Answers CONNECT, opens one, then `on_open` |
| DATA | `on_data` | Answers DISCONNECT |
| KEEPALIVE | Keeps it, no answer | Answers DISCONNECT |
| DISCONNECT | `on_close(disconnect)`; with a linger time, detaches it and calls `on_detach`. Nothing back | Nothing |

- A session silent for `session_timeout` gets a DISCONNECT record and `on_close(timeout)`.
- Each shard has a `steady_timer` that looks every `min(session_timeout / 4, 1 s, linger / 4)`, at least 1 ms. The
  `linger / 4` term applies only with a linger time.
- A gateway down: the records waiting for it are dropped, then every session of it gets `on_close(gateway_down)`.
  The shard logs `shard <i>: gateway <sid> down, dropped <n> sessions` (info) when there were any.
- A service calls `send_data`, `send_multicast` (ctxs ascending), `close_session` (CLOSE record) and
  `disconnect_session` (DISCONNECT record). The last two then call `on_close(closed_by_service)`.
- `session_count` counts live and detached sessions.
- `on_close` comes once per opened session, on its shard thread. The session has left the table, and its
  `service_session` is destroyed after the call.
- A shard parses a whole batch before it calls the service. A bad record drops the rest of the batch (error log).
- The shard catches no exception from a service callback, so one ends the process.

Linger (`backend_server_options::linger`, key `linger_ms`; 0 is off):

- It keeps what a service holds for a session, such as a login, while the client reopens its tunnel.
- A detached session keeps its `service_session`. It gets no `on_data`.

| With a detached session | The shard |
|---|---|
| CONNECT | Makes it live again, answers CONNECT, then `on_reattach` with the same `service_session` |
| DATA, KEEPALIVE | Answers DISCONNECT, as for an unknown key. It stays detached |
| The linger time ends | `on_close(linger_ended)` at the next sweep. No record |
| Its gateway goes down, or the server stops | `on_close(gateway_down)`. No record |
| `send_data` | Dropped |
| `close_session`, `disconnect_session` | `on_close(closed_by_service)`. No record |
| `session_timeout` | Does not apply: no KEEPALIVE comes for a closed tunnel |

- The shard does not filter `send_multicast` by ctx: the gateway ignores a recipient whose tunnel is closed. A service
  that must not send to a detached session drops it from its lists in `on_detach`.

Shard to gateway:

- A shard keeps one batch per gateway. A record for a gateway that is not up is dropped (debug).
- The batch goes at the shard's flush: one post behind the handlers already queued, like the gateway's `want_flush`.
- It goes at once before a record that would pass `link::MAX_BATCH_BYTES`. A larger record goes alone.
- Each batch carries the generation from the shard's last `on_gateway_up`. The link thread drops a batch made for a
  connection that has ended.

`backend_server`:

| Method | Does |
|---|---|
| constructor | Makes the shards and one service each. `std::invalid_argument` for `threads` 0 or above 256, a `session_timeout` of 0 or less, a negative `linger`, or a factory that returns nullptr |
| `init_instance(hub)` | One `make_sender` per shard |
| `start` | The expiry timers and the shard threads. Before `link_hub::start` |
| `stop` | Each shard gives every session `on_close(gateway_down)`, hands its batches over and stops. Then the shard threads are joined. Safe twice |
| `log_stats` | Writes the stats lines. Only after `stop` and `link_hub::stop` |

`backend_app`:

| Method | Does | Exit code on failure |
|---|---|---|
| `pre_init_instance` | Reads the command line and the file, starts the logger | 1 |
| `init_instance` | Makes the shards with their services and the hub, binds the ROUTER, one sender per shard | 2 |
| `start` | Installs the SIGINT/SIGTERM handler, starts the shard threads, then the link thread | 3 |
| `wait` | Blocks until SIGINT or SIGTERM | |
| `stop` | Steps 1-4 below | |
| `exit_instance` | Steps 5-7 below | |

Stop order:

1. Each shard closes its sessions with `on_close(gateway_down)` and hands its batches to its sender.
2. The shard threads are joined.
3. `link_hub::stop` sends what the shards handed over and joins the link thread. What the link thread posted to a
   stopped shard meanwhile never runs and goes with the `io_context`.
4. `backend_server::log_stats`. The link thread has been joined, so its counters can be read.
5. `link_hub::exit_instance`.
6. The `backend_server`, and with it every service, is destroyed.
7. The logger stops last, so a service's destructor can still log.

Stats lines (info), after the link hub's own (see "link"): one for the link thread, then one per shard.

```
[backend] link stats records_in=R shard_posts=P
[backend] shard N stats batches_in=.. records_in=.. flushes=.. batches_out=.. records_out=..
```

| Key | Counts |
|---|---|
| `link stats records_in` | Records `on_batch` routed to shards |
| `shard_posts` | `asio::post` calls of a record batch to a shard |
| `batches_in` | `on_link_batch` calls of the shard |
| shard `records_in` | Records of those batches |
| `flushes` | Flushes that sent at least one batch |
| `batches_out` | Batches handed to the `link_sender` |
| `records_out` | Records appended to outgoing batches, answers such as CONNECT included |

The counts are cumulative since construction.
`records_in` and `shard_posts` include posts to shards that have already stopped.
So at shutdown the link totals can exceed the shard sums.

An executable gives it a function that reads its `<server>_config` file (with `read_config_file` of `wirecore_app`) and
one that makes the `shard_service` of each shard from `(shard_index, backend_config)`.
The first one puts what is wrong in its own keys into `backend_file::problems`, so it is reported with the rest.
A server whose schema has a `linger_ms` key puts it into `backend_file::linger_ms`. The configuration line at startup
shows `linger=<ms>ms`.

### echo

The echo service (`wirecore/echo/`): the `shard_service` of `EchoServer`, and the example of a service. It is a target
of its own, so `wirecore_backend` includes no echo header.

| File | Holds |
|---|---|
| `echo_service.h` | `echo_service`; `echo_mode`; `echo_options`; `read_echo_options`; `read_shard_hash` |

`echo_service` does with each DATA what `mode` says. The other records are handled by the shards ("backend").

| `mode` | A DATA gets |
|---|---|
| `echo` | DATA with the same payload |
| `sink` | No answer |
| `multicast` | The payload to every session of the sender's group, the sender among them |

Multicast groups:

- Each shard has its own groups, so a group never crosses shards.
- A new session joins the last group while it has fewer than `group_size`, else it starts a new one.
- A closed session leaves its group. A place it leaves in an earlier group stays free.
- One DATA is one MULTICAST record for each (gateway, tunnel) in the group, ctxs ascending.

At stop each shard logs `echo: shard <i> data records received=<n>` (info): the DATA records that reached the service,
in every mode. A measurement adds these lines up.

`read_shard_hash` reads `shard_hash`, a key of `echo_config.proto` only. The loader of `EchoServer` puts its result in
`backend_file::shard_hash`.

### EchoServer

A backend for testing and measuring the gateway.
Usage: `EchoServer [--ip <address>] [--sid d.i.t.id] --config <file.json>`.

- The command line is the identity of the instance: `--ip` (IPv4, default `0.0.0.0`), `--sid` (default
  `0.0.11.1`), `--config`. Everything else is in the file; `EchoServer/echo_config.example.json` has every key.
- The link ROUTER binds `tcp://<ip>:<bind_port>`.
- What a DATA gets is set by `mode` ("echo").
- Ctrl+C, SIGINT and SIGTERM stop it with exit code 0.

| Key | Default | Range |
|---|---|---|
| `log.level` | `info` | trace, debug, info, warn, error, fatal, off |
| `log.dir` | empty: no file log | a folder |
| `log.console` | true | |
| `link.ping_interval_ms` | 1000 | 0 = default |
| `link.dead_after_ms` | 5000 | 0 = default; longer than `ping_interval_ms` |
| `link.sndhwm` | 10000 messages | 0 = default |
| `link.io_threads` | 1 | 1..64, 0 = default |
| `bind_port` | none, required | 1..65535 |
| `session_timeout_ms` | 15000 | 0 = default |
| `threads` | 1 shard | 1..256, 0 = default |
| `mode` | `echo` | echo, sink, multicast |
| `group_size` | 100 sessions | 1..65535, 0 = default |
| `shard_hash` | `mixed` | mixed, identity; identity is for measurement only |

`session_timeout_ms` is 3 times the client session timeout, since a gateway sends KEEPALIVE with each client
heartbeat (every 3 seconds).
It must exceed that heartbeat with a margin. `backend_app` warns at startup when it is under twice
`lpn::HEARTBEAT_INTERVAL` (6000 ms).

### gateway

The gateway as a library. Records: `docs/protocol.md` section 17.

| File | Holds |
|---|---|
| `gateway_app.h` | `gateway_app`, the process (see "GatewayServer"), and `load_gateway_config` |
| `gateway_server.h` | `gateway_options`, `gateway_server`: the shards, the client acceptor, one `link_hub` (role dealer) |
| `gateway_shard.h` | `gateway_shard`: one thread's `io_context`, its sessions, its copy of the backend table, its batch per backend |
| `gateway_session.h` | `gateway_session`: one client connection and its tunnel table |
| `backend_table.h` | `backend_table`: the configured backends, which are up, and the pick for a tunnel |
| `gateway_link.h` | `gateway_link`: the `link_handler`, on the link thread |

Threads:

- `threads` shards (1..256), each one thread and one `io_context`. A session lives on one shard. Shard 0 accepts and
  hands the sockets out round robin.
- One link thread. It touches no session.

ctx:

- `(shard index << 24) | slot`. The slot is a 24-bit counter per shard that starts at 1 and skips slots in use.
- A ctx comes back only after 16,777,215 more connections on that shard. `max_sessions` above that is rejected.

Client receive (`gateway_session::run`):

- One `async_read_some` takes whatever the socket has into the session's `lpn::frame_reader`.
- Every complete frame in it goes to `on_frame` in that one handler.
- So the frames of one client segment land in the same shard flush: one batch per backend, and their replies in one
  `writev`. With one frame per completion, the shard's flush would run between two frames of one segment.
- The buffer starts at 1 KiB per session (`frame_reader::INITIAL_CAPACITY`).
- A frame larger than the buffer grows it to exactly that frame. It shrinks back to 1 KiB once every buffered byte has
  been handed on.
- The length checks of `read_frame` (`MAX_FRAME_SIZE`, shorter than the header) run as soon as a length's 4 bytes are
  in, before the buffer grows.
- A frame that closes the session drops the rest of that read.
- `last_recv_` (the watchdog) is refreshed by every read that completes at least one frame. A partial frame does not
  refresh it, so a client that never completes a packet is closed after `session_timeout`.
- EOF with a partial frame left closes the session with `eof`.

Shard to backend:

- A session appends records to its shard's batch for that backend (`gateway_shard::to_backend`).
- At the shard's flush (the same post as the client writes) the shard calls `link_sender::send` once per backend
  that has records.
- A batch goes at once before a record that would take it past `link::MAX_BATCH_BYTES`.
- Every batch carries the generation of the backend's connection from the last `on_backend_up` the shard handled.
- On `on_backend_down` the shard drops the records still waiting for that backend. A batch it handed over before
  the down carries the old generation, so the link thread drops it when the backend is up again on a new connection.
  No batch made before a death reaches the backend's next connection.
- So after the gateway closes or fails a tunnel, no record from before that point reaches a backend connection that
  did not see the close. No backend session believes a client is connected when the gateway has already closed its
  tunnel.
- The backend shards stamp their batches to a gateway the same way ("backend", "Shard to gateway").

Backend to shard:

- `gateway_link::on_batch` splits a batch by `ctx >> 24` and posts one batch per shard.
- A MULTICAST becomes one MULTICAST per shard with that shard's ctxs. Its payload is copied once per shard.
- The shard encodes one LPN DATA frame per MULTICAST; its recipients share the buffer.
- On `link::protocol_error` the records before the bad one are still posted.

Backend choice (`backend_table::pick`). Each shard has its own copy, read without a lock.

- Anycast for the tunnel (id 0, type 0 or the tunnel id): round robin over the live backends of that type.
- Any other sid: that backend, if it is configured, up and of the tunnel's type.
- `on_peer_up` and `on_peer_down` are posted to every shard, behind that backend's batches already posted. A
  backend that is not up gets no new tunnel.
- On `on_peer_down` every shard closes the tunnels bound to that backend, with no record to it: `open` gets LPN
  DISCONNECT, `opening` gets LPN FAILED. The client's next CONNECT or DATA opens the tunnel again.
- `gateway_server::backends_up()` counts the backends up after those posts.

Tunnel table, one entry per tunnel: `closed`, `opening` (CONNECT record sent), `open` (the backend answered).

| From the client | Tunnel | The gateway |
|---|---|---|
| CONNECT | closed | `pick`. None: LPN FAILED. Else: CONNECT record, `opening` |
| CONNECT, anycast or the current backend | opening | Nothing: the LPN CONNECT comes with the backend's answer |
| CONNECT, anycast or the current backend | open | LPN CONNECT at once. Nothing to the backend |
| CONNECT, another backend | opening, open | `pick`. None: LPN FAILED, the tunnel stays. Else: DISCONNECT record to the old, CONNECT record to the new, `opening` |
| DATA, 1-3 byte payload | any | Closes the connection (`payload too short`) |
| DATA, empty payload | any | Nothing (liveness) |
| DATA | closed | Opens it like CONNECT, with the packet's sid; the DATA record follows in the same batch |
| DATA | opening, open | DATA record to the tunnel's backend. The packet's sid is not looked at |
| DISCONNECT, the backend's sid or an anycast | opening, open | DISCONNECT record, `closed`, LPN DISCONNECT |
| DISCONNECT, any other | any | Ignored (warn) |
| heartbeat | | Answered at once. A KEEPALIVE record to the backend of each `open` tunnel (not `opening`), in the next batch |

| From a backend | The gateway |
|---|---|
| CONNECT, the tunnel opening toward it | `open`, LPN CONNECT with the backend's sid |
| DATA, the tunnel opening or open toward it | LPN DATA with the backend's sid |
| MULTICAST | LPN DATA to every recipient whose tunnel is opening or open toward it |
| DISCONNECT | `closed`, LPN DISCONNECT. No record back |
| FAILED, the tunnel opening | `closed`, LPN FAILED with the backend's sid |
| FAILED, the tunnel open | Taken as DISCONNECT (warn) |
| CLOSE | The connection closes. DISCONNECT records go to the backends of the other opening or open tunnels, not to the sender |
| KEEPALIVE | Ignored (debug). It goes gateway to backend only |

- A record is ignored (debug) when its tunnel id is 32 or more, its ctx has no session, or its tunnel is not opening
  or open toward the backend that sent it.
- A backend's records from its old connection are posted ahead of its `on_backend_down`, those from a new one after
  its `on_backend_up`. The other direction is the generation's job ("Shard to backend").
- There is no generation per tunnel. A record from before a tunnel closed and opened again toward the same backend,
  on the same connection, is taken as the new tunnel's.
- In a MULTICAST each recipient is checked alone. The others still get it.
- A closing session (EOF, error, timeout, send queue overflow, shutdown) sends a DISCONNECT record for every
  opening or open tunnel.
- A backend session is one tunnel (`docs/protocol.md` 17.2). So what a service keeps in it, such as a login, ends when
  the tunnel closes, and a reopened tunnel is a new session. With a linger time ("backend") it ends when that time
  ends, and a tunnel reopened before then gets the same session back.
- Kept from strandwire's `session`: the send queue limits, writev batching, the `ENOBUFS` retry, the watchdog,
  the heartbeat reply.

`gateway_server`:

| Method | Does |
|---|---|
| constructor | Checks the options (`std::invalid_argument`), makes the shards and the hub. Opens nothing |
| `init_instance` | OS limits, bind and listen, then `link_hub::init_instance` and one `link_sender` per shard. No backend is connected to |
| `start` | `link_hub::start` (connects to the backends, the link thread), the shard threads, the accept loop. A failure stops what started |
| `stop` | Blocking, in this order: 1. the acceptor closes 2. each shard closes its sessions (DISCONNECT records) 3. each shard hands its batches to its sender 4. the shard threads are joined and each shard's stats line is logged 5. `link_hub::stop` sends what they handed over, joins and closes the DEALERs |
| `shard_stats` | One `gateway_shard_stats` per shard. Only after `stop` |
| `exit_instance` | `stop`, then `link_hub::exit_instance` and the listen socket, the reverse of `init_instance` |

- `stop` must not run on a shard thread or the link thread. The link runs during steps 1-4; batches it posts then
  find no session.
- `link.self` and `link.role` come from `sid` and dealer.

Stats lines (info), one per shard, at step 4 of `stop`, before the link hub's own (see "link"):

```
[gateway] shard N stats reads=.. frames_in=.. writes=.. frames_out=..
```

| Key | Counts |
|---|---|
| `reads` | Client `async_read_some` completions that brought bytes |
| `frames_in` | Client frames handed to `on_frame` |
| `writes` | Client `async_write` completions without an error |
| `frames_out` | Frames in those writes |

- `frames_in / reads` is the frames per client read. `frames_out / writes` is the frames per `writev`.
- The counts are cumulative since construction. Only the shard thread changes them.

### GatewayServer

The gateway process. Usage: `GatewayServer [--ip <address>] [--sid d.i.t.id] --config <file.json>`.

- `--ip` is the IPv4 address clients connect to (default `0.0.0.0`), `--sid` the gateway's identity (default
  `0.0.2.1`). Everything else is in the file; `GatewayServer/gateway_config.example.json` has every key.
- Ctrl+C, SIGINT and SIGTERM stop it with exit code 0.

| Key | Default | Range |
|---|---|---|
| `log.*`, `link.*` | as for `EchoServer` | as for `EchoServer` |
| `listen.port` | 10000 | 1..65535, 0 = default |
| `listen.threads` | 1 shard | 1..256, 0 = default |
| `listen.backlog` | 1024 | 0 = default; not above the OS limit |
| `listen.max_sessions` | 1000 | 1..16,777,215, 0 = default |
| `session_timeout_ms` | 5000 | 0 = default |
| `backends[].sid` | none, required | `domain.idc.type.id`; `type` 0..31, `id` not 0; no sid twice |
| `backends[].endpoint` | none, required | `tcp://<host>:<port>` |

`backends` needs at least one entry. A backend that is not running is not an error: the link keeps reconnecting.

`gateway_app`:

| Method | Does | Exit code on failure |
|---|---|---|
| `pre_init_instance` | Takes the command line and file (or a ready `gateway_app_config`), starts the logger | 1 |
| `init_instance` | Makes the `gateway_server`: bind and listen, the link's resources | 2 |
| `start` | Installs the SIGINT/SIGTERM handler, connects to the backends, starts the link thread, the shards and the accept loop | 3 |
| `wait` | Blocks until SIGINT or SIGTERM | |
| `stop` | `gateway_server::stop`: sessions close and their DISCONNECT records leave before the link stops | |
| `exit_instance` | Releases the server and the logger | |

The gateway connects to a backend only in `start`, after it holds its listen port. A backend hands a sid's route to
the newest connection, so a second instance with the same sid that cannot bind must not reach one. A second instance
on a port in use exits with code 2 on every OS.

### wire_test

Unit test that runs without a server. **Its expected byte strings are the wire contract.**
Run it first after touching `wirecore/lpn/`. Change the expected values only when the wire is changed on purpose.
No framework, just a `CHECK` macro (prints the location and exits with code 1 on failure).

Checks:

- Big-endian helpers.
- sid assembly/decomposition/text/parsing.
- Three published FNV-1a 32-bit test vectors.
- Full byte strings of three golden packets: NOOP heartbeat, LOBBY anycast CONNECT, DATA carrying `chat.login_req`.
  The `chat` messages come from `tests/wire_test.proto`.
- The 16 byte examples of `docs/protocol.md` section 11 and the 12 msgid values of section 8 (`test_documented_examples`).
- Decode rejection: short tunnel packet, tunnel id ≥ 32, shorter than the header.
- `read_frame` rejecting an oversized frame.
- Loopback round trip.
- `frame_reader`:
  - three frames in one read come out in order;
  - fed one byte at a time, each frame comes out exactly at its last byte;
  - a 5000-byte payload grows the buffer to exactly that frame on its header, decodes intact, and the buffer is back
    at `INITIAL_CAPACITY` after it, also when reads of 700 bytes end inside frames;
  - a length above `MAX_FRAME_SIZE` after a good frame throws without growing the buffer, and so does a length of 1.
- The five dispatcher results and the duplicate-registration exception.
- Fuzzing (`test_fuzz`), fixed seed so every platform runs the same inputs:
  - `decode_body` on 20,000 random bodies: each ends in a frame or `protocol_error`; a decoded frame encodes back to
    the same bytes.
  - `dispatch` on 20,000 mutated messages and noise: each ends in a `dispatch_result`, and all five occur.
- `utf8::is_valid`: UTF-8 Korean and 4-byte characters pass; CP949 bytes, truncated sequences, overlong forms and surrogates fail.

### link_test

Test of the server-to-server link: the message and record codec, the libzmq dependency, `link_coalescer` and
`link_hub`.

Codec and libzmq:

- The record examples of `docs/protocol.md` section 17.5, encoded byte for byte and decoded back. The controls
  without a body (CONNECT, DISCONNECT, FAILED, KEEPALIVE, CLOSE) are pinned too.
- Malformed lengths throw `link::protocol_error`. The records before the bad one are delivered first. A record with an unknown control (99, 32) is skipped and counted.
- A wrong control for `append_client`, or 0 or more than 65535 ctxs for `append_multicast`, throws
  `std::invalid_argument`.
- The routing id of sid `0.0.2.1`. A 5-byte id is not a sid.
- `classify_message`: empty is a connection notice, `00` PING, `01` PONG, 5 bytes or more a batch; `02`, `FF`
  and 2-4 bytes are malformed.
- `zmq_version` is 4.3.5.
- A 4-byte round trip between two `PAIR` sockets over `inproc://`.

`link_coalescer`:

| Test | Checks |
|---|---|
| `test_coalescer_joins_in_order` | 10, 20, 30 B for one peer: one group, items 0, 1, 2, 60 B. A second `take` is empty |
| `test_coalescer_splits_at_limit` | 100 KiB three times: 200 KiB (items 0, 1), then 100 KiB (item 2) |
| `test_coalescer_large_batch_alone` | 10 B, `MAX_BATCH_BYTES` + 1 B, 10 B: three groups, in that order |
| `test_coalescer_two_peers` | Items for peers 1, 2, 1, 2: peer 1's group (0, 2), then peer 2's (1, 3) |
| `test_coalescer_drop_peer` | `drop` of peer 1 removes its closed and open groups. Peer 2's stays |

`link_hub`, over `tcp://127.0.0.1`, with `ping_interval` 100 ms and `dead_after` 500 ms. Every wait is bounded.

| Test | Checks |
|---|---|
| `test_hub_connect` | A router and a dealer are both up within 2 s with each other's sid, from the connection notices, and stay up past `dead_after` |
| `test_hub_batch` | A batch through `link_sender` arrives whole, and so does one larger than `MAX_BATCH_BYTES`. The router's `send_now` echoes them back |
| `test_hub_restart` | A dealer restarted with the same sid: down once, then up, in under `dead_after` |
| `test_hub_silence` | A hand-driven DEALER that stays connected and says nothing: down after `dead_after`, not before |
| `test_hub_dead_gateway` | Against a hand-driven DEALER: the ROUTER's connection notice reaches it, PING and PONG flow. After silence the router sends it nothing and drops its PING and data. A new connection with the same routing id is up and its data arrives. Another new connection while up: down, then up, in under `dead_after` |
| `test_hub_malformed` | 2 and 4 bytes, a 1-byte `02`, a length past the end, two frames: each is dropped, the peer stays up and the next data arrives. A DEALER with a 5-byte routing id is ignored |
| `test_hub_overflow` | `sndhwm` 1 to a DEALER that never reads: `send_now` returns false and the peer goes down |
| `test_hub_dealer_reconnect` | Against a hand-driven ROUTER: the gateway's connection notice under its sid, up from the ROUTER's, PONG to a PING, its own PINGs. A notice while up: down, then up. Silence: down, a new connection, up |
| `test_hub_generation` | A router's first connection of a gateway is generation 1. A batch stamped 0 is dropped, one stamped 1 arrives. At a dealer a notice while up makes generation 2: a batch stamped 1 after it is dropped, the one stamped 2 behind it arrives |
| `test_link_stats_counts` | 50 batches and one with a stale generation, after `stop`: 51 `inproc_batches`, 1 `dropped_batches`, and the sender's `sent_messages` and `sent_bytes` equal the receiver's `received_*` |
| `test_link_coalesced_order` | 2000 batches of one DATA record each, the payload a u32 sequence number, queued while the dealer's link thread is held in `on_tick`: the router sees 0..1999 in order. `sent_messages` is under 200 and equals the router's `received_messages` |
| `test_hub_handshake_timeout` | A hand-driven ROUTER that sends no connection notice: within `dead_after` + 500 ms a second connection comes from the same routing id |
| `test_hub_lifecycle` | `stop`/`exit_instance` before `start` and twice. `start` after `stop` brings a peer up and reports its death. Bad options, `sndhwm` 0 among them, fail `init_instance` |
| `test_hub_connects_at_start` | A TCP listener as the backend: no connection after `init_instance`, one after `start` |
| `test_hub_failed_start_leaves_no_connection` | The second backend's endpoint is bad: `start` throws and no connection to the first stays |
| `test_hub_stop_closes_dealers` | `stop` closes the connection to a TCP listener. A dealer started again after `stop` reports up, down, then up with the next generation, in that order |
| `test_hub_refused_during_drain` | The link thread held in `on_tick` while `stop` queues its message, then 301 batches, the last to a backend whose ROUTER closed: the send is refused in the final drain and no handler call comes. The next `start` reports both downs before the new up |
| `test_hub_router_listens_until_exit` | A router's port accepts after `stop`, not after `exit_instance` |

`link_test --verbose` prints the server log at debug level. Without it the log is dropped, so the output stays
clean.

### backend_test

| Part | Checks |
|---|---|
| `backend_sessions` | open, find, close and size. The same key again is a new object. `expire` returns only the silent keys. `drop_gateway` removes one gateway's |
| `test_session_hash_spreads_strides` | No link. 100 keys, ctx `(s << 24) \| (offset + stride * i)` for stride 1, 2, 4, 8, every offset 1..stride and gateway shard bits s 0 and 1, `session_key_hash % threads` for 4 and 8 threads: every shard gets a key, none more than twice the mean |
| `test_session_hash_golden` | `session_key_hash` of gateway `0.0.2.1`, tunnel 11, ctx 7 is `0x58328AB88E797921`: the shards are the same on every platform |
| `test_shard_hash_identity` | Gateway `0.0.2.1`, tunnel 11, ctx 4·i for i in 0..99, 4 shards: `identity` is `std::hash` of the key word; where that returns its argument (libstdc++, libc++, not MSVC), all land on one shard. `mixed` gives every shard at least one |
| `test_shard_hash_matches_session_key_hash` | 1000 keys, 1, 4 and 7 shards: the `mixed` shard is `session_key_hash % shards` |
| `test_server_options` | `threads` 0 and 257, a factory that returns nullptr and a `linger` of -1 ms throw `std::invalid_argument`. 1 builds. 256 passes the range check without building the shards |
| `test_shard_connect_data_disconnect` | 2 shards. CONNECT gets one answer and one `on_open`. DATA reaches `on_data`, and the service's `send_data` reaches the gateway. DISCONNECT brings `on_close(disconnect)`. DATA after that gets DISCONNECT and no `on_data` |
| `test_shard_up_before_records` | A raw DEALER sends CONNECT and DATA in its first message after the connection notice: both answers arrive |
| `test_backend_posts_once_per_wake` | No running hub: the test calls the handler. 4 shards, 3 `on_batch` calls of one wake, each with a CONNECT for the same 8 sessions, 2 on each shard: `shard_posts` does not grow before `on_tick`, then grows by 4. Each shard has `batches_in` 1 and `records_in` 6 |
| `test_backend_deferred_posts_before_down` | No running hub. `on_batch` with CONNECT and DATA for one session, then `on_peer_down` without `on_tick`: the shard opens the session, handles the DATA, then closes it with `gateway_down` |
| `test_backend_deferred_protocol_error` | No running hub. A batch of CONNECT and DATA with 3 bytes cut short after them: `on_batch` throws `link::protocol_error` and posts nothing; `on_tick` posts the 2 records |
| `test_backend_deferred_two_gateways` | No running hub. 4 shards, `on_batch` from gateway A, then from gateway B, then `on_tick`: every session has the sid of the gateway its CONNECT came from, on the shard of its key |
| `test_backend_deferred_interleaved_gateways` | No running hub. 4 shards, `on_batch` from A, B, A, B, each with records for all 4 shards; the second message of each gateway has DATA for the sessions of its first and new CONNECTs. Before `on_tick` nothing is posted, after it `shard_posts` grows by 8. Every DATA reaches `on_data`, every session has its gateway's sid, A's sessions open on each shard in A's order, and each shard has `batches_in` 2 |
| `test_sessions_spread_over_shards` | 4 shards, 100 CONNECTs of one gateway and tunnel, ctx `offset + stride * i` for stride 1, 2 and 4 and every offset 1..stride, a new backend each: the `session_count` of the shards adds up to 100, on all 4 shards |
| `test_shard_timeout` | `session_timeout` 300 ms. KEEPALIVE every 100 ms for 1 s holds the session. Silence brings a DISCONNECT record and `on_close(timeout)` within 1 s |
| `test_shard_gateway_down` | A new DEALER with the same sid replaces one with 3 sessions: 3 `on_close(gateway_down)`, and DATA on the new connection gets DISCONNECT |
| `test_shard_replaced` | CONNECT twice for one key: 2 `on_open`, 1 `on_close(replaced)` |
| `test_linger_reattach` | Linger 200 ms (the `test_linger_*` below too, unless said). DISCONNECT detaches, CONNECT reattaches the same `service_session` with `on_reattach`; it stays live past the old deadline |
| `test_linger_ends_then_connect_is_new` | No CONNECT: `on_close(linger_ended)` and no record. A later CONNECT calls `on_open` |
| `test_linger_data_while_detached` | DATA and KEEPALIVE get DISCONNECT and no `on_data`; a later CONNECT still reattaches |
| `test_linger_outlives_session_timeout` | `session_timeout` 200 ms, linger 5 s: after 500 ms the detached session is still there |
| `test_linger_gateway_down` | Linger 5 s. A gateway down and a server stop each bring `on_close(gateway_down)` to a detached session, no record |
| `test_linger_send_and_close_while_detached` | Linger 5 s. From `on_detach`: `send_data` sends nothing, `close_session` and `disconnect_session` bring `on_close(closed_by_service)` and no record |
| `test_linger_zero_is_today` | Linger 0: DISCONNECT brings `on_close(disconnect)` at once |
| `test_linger_other_tunnel_independent` | Linger 5 s. Tunnels 11 and 13 of one ctx: DISCONNECT on 13 detaches only 13 |
| `test_service_close_and_disconnect` | A service's `close_session` sends CLOSE and `disconnect_session` sends DISCONNECT; each brings `on_close(closed_by_service)`, and a later DATA gets DISCONNECT |
| `test_service_multicast` | `send_multicast` to two ctxs is one MULTICAST record, ctxs ascending, payload intact. 65536 ctxs are two records in two batches: 65535 ctxs, then 1 |
| `test_stop_under_load` | 4 shards, 50 sessions, DATA every millisecond: `backend_server::stop` returns with exactly one `on_close(gateway_down)` per session, each on its shard thread. DATA the link thread posts to the stopped shards never reaches the service |
| `test_echo_mode_sink` | 2 shards, `mode` sink: 10 DATA get no answer. The log has one `data records received=` line per shard, adding up to 10 |
| `test_multicast_group` | 1 shard, `group_size` 3: a DATA is one MULTICAST to the sender's group. A new session does not fill a place in an earlier group. Another tunnel gets its own record. A replaced session rejoins |
| `test_multicast_two_gateways` | A group of 4 sessions of two gateways: one MULTICAST to each, its ctxs ascending |
| `test_echo_config_mode` | `mode` and `group_size`: defaults and ranges. A wrong `mode` and a wrong `group_size` are reported together with a missing `bind_port` |
| `test_read_shard_hash` | `read_shard_hash`: nothing for an absent key, `mixed` and `identity` accepted. A wrong value gives nothing and one problem |
| `test_echo_config_shard_hash` | `shard_hash`: `mixed` by default, `identity` accepted. A wrong value is reported together with a missing `bind_port` |
| `test_echo_mode_echo` (2 shards, over a real link) | CONNECT and DATA are answered. An unknown ctx gets DISCONNECT. A tunnel id of 32 and a CLOSE get nothing. One batch is answered in one batch, split past `MAX_BATCH_BYTES`. KEEPALIVE holds a session, silence ends it with DISCONNECT. A new gateway connection has no old sessions |
| `test_backend_stats_counts` | 4 shards, `mode` echo, 8 sessions with CONNECT and 10 DATA each: 88 `records_in` at the link thread and over the shards, `batches_in` adds up to `shard_posts`, 88 `records_out`. The log holds the stats lines with those values |
| `backend_app` | `pre_init_instance` rejects a missing or wrong `bind_port`, log level, link timing, `threads` 257, `--ip`, `--sid` and option. `linger_ms` 0 and 500 give a `linger` of 0 and 500 ms |
| `read_config_file` | Reads the JSON (`threads` too) from a UTF-8 path; rejects an unknown key and a missing file |

`backend_test --verbose` prints the server log at debug level.

### gateway_test

A real `gateway_server` on `127.0.0.1` with `port` 0, scripted backends and raw clients. The last tests drive
`gateway_app` and `load_gateway_config`, and the very last runs against `backend_app` with `echo_service`.

- A scripted backend is a ROUTER `link_hub` that records every record it receives and sends what the test tells it.
  `kill` closes its hub (every socket). `revive` starts a new hub with the same sid on the same port.
- A raw client writes LPN frames with an asio socket and reads them with a 2 s limit.
- Backends `0.0.11.1` (and `0.0.10.1`, `0.0.11.2`), `ping_interval` 100 ms, `dead_after` 500 ms. Every wait is
  bounded.

| Test | Checks |
|---|---|
| `test_backend_table` | Anycast goes round the live backends of the type. A named sid only if configured, up and of the type. Another type's anycast gets nothing |
| `test_options` | 256 threads pass. 257 threads, `max_sessions` above 16,777,215, role router, a backend sid with id 0 or type 32 throw |
| `test_connect_then_data` | CONNECT record, no answer before the backend's, LPN CONNECT with `0.0.11.1`. DATA both ways with the payload as it is |
| `test_first_data_opens_tunnel` | DATA on a closed tunnel: CONNECT then DATA in one batch. The backend's CONNECT reaches the client |
| `test_client_disconnect_tunnel` | DISCONNECT record and LPN DISCONNECT. The connection stays; the next DATA opens the tunnel again |
| `test_client_close_sends_disconnects` | A closed socket: DISCONNECT to both backends of its two tunnels |
| `test_no_backend_fails` | CONNECT to tunnel 9, which has no backend: LPN FAILED, no record |
| `test_short_payload_closes` | A 2-byte DATA payload closes the connection, no record |
| `test_gateway_several_frames_one_segment` | 8 DATA frames in one client write reach the backend in order, in one batch |
| `test_gateway_close_mid_read` | A 2-byte DATA payload and a valid DATA in one write: the connection closes, no record |
| `test_gateway_partial_frame_does_not_refresh_timeout` | `session_timeout` 300 ms: heartbeats every 100 ms keep the session for 600 ms. Then one byte of a frame every 50 ms, never completed: the connection closes 200-1000 ms after the last heartbeat, no record |
| `test_gateway_shard_counters` | A CONNECT, then 5 DATA in one write answered by one batch of 5 replies. After `stop`: `reads` 2, `frames_in` 6, `writes` 2, `frames_out` 6 |
| `test_multicast_across_shards` | 4 shards, 8 clients: one MULTICAST reaches each exactly once |
| `test_stale_ctx_is_ignored` | MULTICAST and DATA to a closed ctx, an unknown ctx and a closed tunnel: only the live recipient gets it. A new client still works |
| `test_rebind_same_backend` | CONNECT again, anycast and by sid: LPN CONNECT at once, no record |
| `test_stop_sends_disconnects` | `stop` with two clients on two shards: both DISCONNECT records reach the backend, both clients see the connection close |
| `test_heartbeat_sends_keepalive` | Tunnels 11 and 10 open: heartbeat reply, KEEPALIVE to both backends. An opening tunnel or no tunnel: reply only |
| `test_backend_disconnect` | Backend DISCONNECT: LPN DISCONNECT, no record back. The next DATA opens a new tunnel |
| `test_backend_failed` | FAILED on a tunnel opened by DATA: LPN FAILED, a late CONNECT is ignored. FAILED on an open tunnel: LPN DISCONNECT |
| `test_backend_close` | CLOSE on tunnel 11: the connection closes, tunnel 10's backend gets DISCONNECT, tunnel 11's gets nothing |
| `test_records_from_another_backend` | DATA, DISCONNECT, FAILED, CLOSE from a backend the tunnel is not bound to, and the bound backend's KEEPALIVE: nothing changes |
| `test_rebind_other_backend` | CONNECT naming `0.0.11.2`: DISCONNECT to `0.0.11.1`, CONNECT to `0.0.11.2`. The old backend's late CONNECT and DATA are ignored |
| `test_backend_dies` | `kill`: the open tunnel gets LPN DISCONNECT, the opening one LPN FAILED, within `dead_after` plus slack. A new CONNECT or DATA gets LPN FAILED. Tunnel 10 still works |
| `test_backend_restart_then_reopen` | `kill`, then `revive`: after `on_peer_up` the same client connection opens the tunnel again and DATA goes both ways |
| `test_stale_batch_after_reconnect` | A shard, `gateway_link` and hub driven by the test thread. The backend restarts while the shard has not handled the down and the up: a CONNECT and a large DATA handed over at once and a CONNECT left in the batch never reach the new connection. A CONNECT after the up does |
| `test_anycast_round_robin` | Two backends of tunnel 11, four anycast opens: two each. After one `kill`, new opens go to the other only |
| `test_init_does_not_connect` | A TCP listener as the backend: no connection after `init_instance`, one after `start` |
| `test_failed_start_leaves_no_connection` | `start` made to fail after the link and the shards started (`gateway_options::fail_start_for_test`): the backend's connection closes before `exit_instance` |
| `test_app_config` | A config file and `--ip`, `--sid` give the expected `gateway_options`. All bad values are named in one error: ranges, duplicate or malformed backend sid, malformed endpoint. No backends and an unknown key are errors |
| `test_app_bad_config_exit_code` | A missing config file: `pre_init_instance` fails (exit code 1) |
| `test_second_gateway_cannot_take_port` | A second `gateway_server` on the running one's port: `init_instance` fails with `address_in_use` or `access_denied`, the running one still opens a tunnel |
| `test_app_port_in_use_leaves_backends_alone` | A second app with the running gateway's sid on a port that is taken: `init_instance` fails (exit code 2) at the bind, nothing connects to its second backend endpoint, the running gateway's tunnel still carries DATA both ways |
| `test_app_stop_sends_disconnects` | `gateway_app::stop` with three clients: the backend has all three DISCONNECT records before it sees the gateway go |
| `test_real_backend` | Against `backend_app` with `echo_service` and `session_timeout_ms` 300 from its file (the shards see 300 ms): anycast CONNECT and DATA echo; heartbeats every 100 ms for 1 s keep the session through KEEPALIVE (DATA still echoes, still one `on_open`, no `on_close(timeout)`); silence brings LPN DISCONNECT, not sooner than 200 ms, with `on_close(timeout)` and no `on_close(disconnect)`; a client's LPN DISCONNECT and a client closing its socket each reach the backend as a DISCONNECT record (`on_close(disconnect)`) |

`gateway_test --verbose` prints the server log at debug level.

## Design

### Client wire protocol (`wirecore/lpn/`)

The protocol is specified once, in `docs/protocol.md`: packet layout (section 3), the `type_` and heartbeat
constants (4), tunnel packet behaviour (5), the server sid (6), msgid (7), the LOBBY messages with their
fields, server handling and msgid values (8), error codes (9), the flow (10) and byte examples (11). This
section only states what the code relies on.

- Every multi-byte integer is **big-endian** and assembled byte by byte. No struct memcpy.
- A packet is `[frame_len][type_][param_]` followed, for tunnel packets (`type_` 1-5), by `server_sid` and,
  for DATA, by `msgid` and the protobuf body. A heartbeat (`type_` 6) is 6 bytes.
  In code: `lpn::is_tunnel_packet(type)` / `frame::is_tunnel()`.
- A tunnel id ≥ 32 makes the decoder throw `protocol_error`, because a server indexes its tunnel table with it.
- **Tunnel id (`param_` of a tunnel packet, 0-31) = server type**: 2 GWS, 4 AUTH, 9 QUEST, 10 ITEM, 11 LOBBY,
  13 REGION, 14 AI.
- **`server_sid`**: 4 × 16 bits, text form `domain.idc.type.id`. `type` equals the tunnel id. `id` 0 is anycast.
- **msgid**: `fnv1a32` of the full name including the package, e.g. `"chat.login_req"`. Stock protoc; the name
  reported by the runtime is hashed at registration time, so there is no hand-maintained id table and a renamed
  message shows up immediately as "unknown msgid".
- **Flow**: TCP connect → CONNECT (LOBBY, anycast `0.0.11.0`) → server's CONNECT (`0.0.11.1`) →
  `login_req`/`login_res` → `join_room_req`/`join_room_res` → `chat_req` → `chat_res` + `chat_noti` to the room.
  The client sends NOOPREQ every 3 seconds.
  The server drops a connection after 5 seconds without any packet.

**All strings are UTF-8.** That is the rule for protobuf `string` fields.

- Under proto2, protobuf only logs an error and lets bad strings through, so a server validates with
  `utf8::is_valid` and rejects.
- The Windows console delivers input in the active code page (CP949 on Korean systems). A console client
  converts with these helpers:
  - `console::read_line` - `ReadConsoleW` → UTF-8 on a console, pass-through on a pipe.
  - `console::arg_to_utf8` - command-line arguments.
  - `console::init_utf8_output` - switches the console output code page to UTF-8 and restores it at exit.
- Switching the console **input** code page to UTF-8 is not used: older conhost delivers Korean as NUL.
- A new executable that handles human input or names uses the same helpers.

Client wire constants live only in `wirecore/lpn/wire.h` and the byte layout only in `wirecore/lpn/frame.h`. How to
change the wire or add a message is in "Change procedures" below.

The server-to-server link wire follows the same rule: its constants live only in `wirecore/link/wire.h` and its
byte layout only in `wirecore/link/record.h`, in namespace `wirecore::link`. The layout is in `docs/protocol.md`
section 17. Changing it needs the same change on every server, and new expected bytes in `link_test`.

Inside `namespace wirecore`, or under `using namespace wirecore`, the namespace `link` hides the POSIX function
`::link` or makes it ambiguous. Call the function as `::link(...)`.

### Files in `wirecore/lpn/`

| File | Responsibility |
|---|---|
| `wire.h` | Every wire constant, heartbeat period and timeout, `MAX_FRAME_SIZE` (1 MiB), big-endian `put_*`/`get_*` |
| `sid.h` | `lpn::sid` assembly/decomposition/text/parsing, anycast check |
| `frame.h` | `lpn::frame`, `make_tunnel`, `make_heartbeat`, `encode`, `decode_body`. Malformed frames throw `protocol_error` |
| `msgid.h` | `fnv1a32`, `msgid_of<M>()`, `encode_message` (msgid + body) |
| `frame_io.h` | asio coroutines `read_frame` (size check before allocation), `async_write_frame`, synchronous `write_frame`, `shared_buffer`. `frame_reader`, the gateway's receive buffer: `prepare`/`commit` around a read, then `next` for each complete frame (size check before the buffer grows) |
| `dispatcher.h` | `message_dispatcher<Ctx>`. Registering one function pointer deduces the message type and msgid from its signature. Results: `ok`/`too_short`/`unknown_msgid`/`parse_error`/`not_initialized` |

Implementation rules independent of the wire are in `docs/protocol.md` section 14: enforcing the maximum size,
logging unknown msgids, answering DATA on a closed tunnel with FAILED, and so on.

## Tests

Five are registered with CTest.

- `wire_test`, `link_test`, `backend_test`, `gateway_test` - executables; see "Projects".
- `check_vs_sync` - a CMake script (`tests/check_vs_sync.cmake`) that checks the vcxproj and CMake source lists
  match. Not visible in the VS solution.

```
ctest --preset windows-debug                                  # all
ctest --preset windows-debug -R wire_test --output-on-failure  # one
.\build\vs\Debug\bin\wire_test.exe                             # run the VS build directly
```

- Every test calls `wirecore::testing::init()` (`wirecore/testing/test_support.h`) on the first line of `main()`.
  A new test executable must do the same.
  - Turns off output buffering.
  - On Windows, CRT assertions, `abort` and access violations go to stderr **without a dialog**.
- Investigate intermittent failures by running the executable dozens of times and counting failures
  (a PowerShell `for` loop collecting `$LASTEXITCODE`).
- The automated tests do not cover concurrency or broadcast load. After changing a server's threading or send path,
  verify with the load-test client of an application that uses wirecore.

## Current state

Build and test results of the imported tree, at `c5020e7`:

| Platform | Builds | Result |
|---|---|---|
| Windows 11, MSVC | CMake `windows-debug`, `windows-release` | 0 compiler warnings, 5/5 CTest tests |
| Windows 11, MSVC | VS solution Debug, Release | 0 warnings, the four test executables exit 0 |
| Ubuntu 22.04 (WSL2), g++ 11.4 | `linux`, `linux-release` | 5/5, warnings only from protobuf |
| macOS 27.3 arm64, Apple clang 21 | `macos`, `macos-release` | 5/5 under the default `ulimit -n` 256, warnings only from libzmq and protobuf |

- The project's own code builds with zero warnings on every platform, the generated `wire_test.pb.cc` included.
- `linux`: two `'noreturn' function does return` from protobuf's header `generated_message_tctable_impl.h`.
- `linux-release`: two `-Wstringop-overflow` from protobuf's `message_lite.cc`.
- macOS: libzmq's `proxy.cpp` (`-Wmissing-braces`, `-Wmissing-field-initializers`) and protobuf's `strutil.cc`
  (`sprintf` deprecated); `macos` also has protobuf's `generated_message_tctable_impl.h`.
- `wire_test`, `link_test`, `backend_test` and `gateway_test` were each run 30 times in a row with no failure:
  `windows-debug`, `linux-release`.

Stage 1B cleaned up names, include paths and boundaries with no behaviour change. Its results, at `6e4ba17`:

- CMake `windows-debug`, `windows-release`, VS solution Release, `linux-release` and `macos-release`: 0 warnings outside
  `third_party/`.
- `wire_test`, `link_test`, `backend_test` and `gateway_test`: 30 runs each on `windows-release` and `linux-release`,
  0 failures.
- A consumer's benchmark script: throughput stayed within 3 % of `c5020e7`.
- `windows-release`, VS Release, the 30 runs and the benchmark ran at `4c5c89d`. `6e4ba17` differs from it only in
  CMake link lines.

## Change procedures

**Adding a message.** Client messages belong to the application. The msgid is automatic.

1. Define it in the application's `.proto`.
2. Register its handler with `message_dispatcher<Ctx>::regist`, for example
   `lobby_.regist(&client_session::on_xxx)` in a client's constructor.
3. If it is a LOBBY message of `docs/protocol.md` section 8, update that section (including the msgid value) and
   `tests/wire_test.proto`.

**Changing the wire** (`docs/protocol.md` section 15.3). Every server and client must change with it.

1. Edit `wire.h`/`frame.h`.
2. Confirm `wire_test` fails, then update its expected bytes.
3. Update the tables and section 11 examples of `docs/protocol.md`, and the wire protocol section of this
   document. `test_documented_examples` in `wire_test` checks the examples against the implementation.

Adding source files, `.proto` files and verifying a change: `docs/build.md`, "Change procedures".
