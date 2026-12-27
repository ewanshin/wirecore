#pragma once

// The life of a backend process: command line and environment file, logger, the shards (backend_server), the link
// ROUTER and the signal wait. An executable gives it two things: how to read its <server>_config file, and the
// shard_service of each shard.
//
//   command line   --ip <bind address>  --sid d.i.t.id  --config <file.json>
//   file           log {level, dir, console}  link {ping_interval_ms, dead_after_ms, sndhwm, io_threads}
//                  bind_port  session_timeout_ms  threads  (and whatever the server's schema adds)
//
//   pre_init_instance -> init_instance -> start -> wait -> stop -> exit_instance
//
// Stop order: the shards stop (each closes its sessions with on_close(gateway_down) and hands its batches over) and
// are joined; link_hub::stop() sends what they handed over and joins the link thread; link_hub::exit_instance();
// the backend_server and so the services are destroyed; the logger stops last, so a service's destructor can still
// log.
//
// Call every method from one thread.
//
// 뒷단 프로세스의 일생: 명령줄과 환경 파일, 로거, 샤드(backend_server), link ROUTER, 시그널 대기.
// 실행 파일은 두 가지를 준다. 자기 <server>_config 파일을 읽는 방법과, 샤드마다의 shard_service.
//
//   명령줄   --ip <bind address>  --sid d.i.t.id  --config <file.json>
//   파일     log {level, dir, console}  link {ping_interval_ms, dead_after_ms, sndhwm, io_threads}
//            bind_port  session_timeout_ms  threads  (그리고 서버의 스키마가 더하는 것)
//
// 정지 순서: 샤드가 멈추고(각각 세션을 on_close(gateway_down)로 닫고 묶음을 넘긴다) join된다. link_hub::stop()이
// 샤드가 넘긴 것을 보내고 link 스레드를 join한다. link_hub::exit_instance(). backend_server와 그래서 서비스가
// 파괴된다. 로거는 마지막에 멈춘다. 그래서 서비스의 소멸자도 로그를 쓸 수 있다.
//
// 모든 메서드는 스레드 하나에서 부른다.

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "wirecore/app/server_config.h"
#include "wirecore/app/stop_signal.h"
#include "wirecore/backend/backend_server.h"
#include "wirecore/backend/shard_service.h"
#include "wirecore/link/link_hub.h"
#include "wirecore/logging/logger.h"
#include "base_config.pb.h"

namespace wirecore
{

// The part of the file every backend has, as read. 0 and an absent field mean the default.
// 모든 뒷단이 가지는 파일 부분을 읽은 그대로 담는다. 0과 없는 필드는 기본값을 뜻한다.
struct backend_file
{
    wirecore::config::log_config log;
    wirecore::config::link_config link;
    std::uint32_t bind_port = 0; // no default / 기본값이 없다
    std::uint32_t session_timeout_ms = 0;
    std::uint32_t threads = 0; // shards, 1..256 / 샤드 수, 1..256
    // What the server's own loader found wrong in its keys; reported together with the rest.
    // 서버의 loader가 자기 키에서 찾은 문제. 나머지와 함께 알린다.
    std::vector<std::string> problems;
    // For measurement only; empty means mixed. A server whose schema has no such key leaves it empty.
    // 측정 전용이며 비어 있으면 mixed다. 스키마에 이 키가 없는 서버는 비워 둔다.
    std::optional<wirecore::shard_hash> shard_hash{};
    // 0 is off, not a default. A server whose schema has no linger_ms key leaves it 0.
    // 0은 기본값이 아니라 끈 것이다. 스키마에 linger_ms 키가 없는 서버는 0으로 둔다.
    std::uint32_t linger_ms = 0;
};

// The checked configuration.
// 검사를 마친 설정.
struct backend_config
{
    std::string config_path;
    logging::configuration log;
    link_options link; // role router, bound at tcp://<ip>:<bind_port> / role router, tcp://<ip>:<bind_port>에 bind
    // 3 times the client session timeout: a gateway sends KEEPALIVE every client heartbeat (3 s).
    // 클라이언트 세션 timeout의 3배. gateway는 클라이언트 하트비트(3초)마다 KEEPALIVE를 보낸다.
    std::chrono::milliseconds session_timeout{15000};
    std::size_t threads = 1; // shards, 1..backend_server::MAX_SHARDS / 샤드 수, 1..backend_server::MAX_SHARDS
    wirecore::shard_hash hash = wirecore::shard_hash::mixed; // for measurement only / 측정 전용
    std::chrono::milliseconds linger{0};                     // 0: off / 0은 끔
};

class backend_app
{
public:
    // Called only when --config is given. Throws config_error.
    // --config가 있을 때만 부른다. config_error를 던진다.
    using file_loader = std::function<backend_file(const std::string& path)>;
    // Makes the service of one shard, in init_instance, once per shard. Must not return nullptr.
    // init_instance에서 샤드마다 한 번, 샤드 하나의 서비스를 만든다. nullptr을 반환하면 안 된다.
    using service_factory =
        std::function<std::unique_ptr<shard_service>(std::size_t shard_index, const backend_config&)>;

    // `name` is the module name of the log and of the console lines. `usage_keys` lists the keys the server's schema
    // adds, one line each ending in '\n'; the usage text prints them after the common keys.
    //
    // `name`은 로그의 모듈 이름이자 콘솔 줄의 이름이다. `usage_keys`는 서버의 스키마가 더하는 키를 한 줄에 하나씩,
    // 각 줄을 '\n'으로 끝내 적는다. usage 텍스트는 그것을 공통 키 다음에 찍는다.
    backend_app(std::string name, file_loader load_file, service_factory make_service, std::string usage_keys = {});
    ~backend_app();

    backend_app(const backend_app&) = delete;
    backend_app& operator=(const backend_app&) = delete;

    // Reads the command line and the file, and starts the logger. argv is UTF-8. On failure the reason is on
    // std::cerr and the result is false.
    //
    // 명령줄과 파일을 읽고 로거를 시작한다. argv는 UTF-8이다. 실패하면 이유를 std::cerr에 쓰고 false를 반환한다.
    bool pre_init_instance(int argc, char* const argv[]);
    // Makes the shards with their services and the hub with the shards as its handler, binds the ROUTER and gives
    // each shard its sender.
    //
    // 샤드와 그 서비스, 샤드를 handler로 하는 hub를 만들고, ROUTER를 bind하고, 샤드마다 sender를 준다.
    bool init_instance();
    // Installs the SIGINT/SIGTERM handler, starts the shard threads, then the link thread.
    // SIGINT/SIGTERM handler를 걸고, 샤드 스레드를 시작하고, 그다음 link 스레드를 시작한다.
    bool start();
    // Blocks until SIGINT or SIGTERM.
    // SIGINT나 SIGTERM이 올 때까지 블로킹한다.
    void wait();
    // Ends what start() began: the shards, then the link (the stop order above). Safe without it and twice.
    // start()가 시작한 것을 끝낸다. 샤드, 그다음 link(위의 정지 순서). start() 없이도, 두 번 불러도 안전하다.
    void stop();
    // Calls stop() first, then releases the hub, the shards with their services, and the logger. Safe twice.
    // 먼저 stop()을 부르고, hub, 샤드와 그 서비스, 로거를 푼다. 두 번 불러도 안전하다.
    void exit_instance();

    // What pre_init_instance checked; the defaults before it succeeds.
    // pre_init_instance가 검사한 것. 성공하기 전에는 기본값이다.
    const backend_config& config() const noexcept
    {
        return config_;
    }

    // The shards, from init_instance until exit_instance; nullptr outside that.
    // init_instance부터 exit_instance까지의 샤드. 그 밖에서는 nullptr.
    backend_server* server() noexcept
    {
        return server_.get();
    }

private:
    std::string name_;
    std::string usage_keys_;
    file_loader load_file_;
    service_factory make_service_;
    backend_config config_;
    bool configured_ = false; // pre_init_instance succeeded / pre_init_instance가 성공했다
    // The hub keeps a reference to the server's handler, so the server is made first and destroyed last.
    // hub가 server의 handler 참조를 쥐므로 server를 먼저 만들고 나중에 파괴한다.
    std::unique_ptr<backend_server> server_;
    std::unique_ptr<link_hub> hub_;
    stop_signal signal_;
    bool started_ = false;
};

} // namespace wirecore
