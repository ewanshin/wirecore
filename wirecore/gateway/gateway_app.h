#pragma once

// The life of the gateway process: command line and environment file, logger, the gateway_server and the signal wait.
//
//   command line   --ip <client listen address>  --sid d.i.t.id  --config <file.json>
//   file           log {level, dir, console}  link {ping_interval_ms, dead_after_ms, sndhwm, io_threads}
//                  listen {port, threads, backlog, max_sessions}  session_timeout_ms  backends [{sid, endpoint}]
//
//   pre_init_instance -> init_instance -> start -> wait -> stop -> exit_instance
//
// Phases: config and logger in pre_init_instance, listen and the link's resources in init_instance, connect to the
// backends and serve in start. Call every method from one thread.
//
// gateway 프로세스의 일생: 명령줄과 환경 파일, 로거, gateway_server, 시그널 대기.
//
//   명령줄   --ip <client listen address>  --sid d.i.t.id  --config <file.json>
//   파일     log {level, dir, console}  link {ping_interval_ms, dead_after_ms, sndhwm, io_threads}
//            listen {port, threads, backlog, max_sessions}  session_timeout_ms  backends [{sid, endpoint}]
//
// 단계: config와 logger는 pre_init_instance에서, listen과 link의 자원은 init_instance에서, 뒷단으로의 connect와 serve는
// start에서 한다. 모든 메서드는 스레드 하나에서 부른다.

#include <memory>
#include <string>

#include "wirecore/app/server_config.h"
#include "wirecore/app/stop_signal.h"
#include "wirecore/gateway/gateway_server.h"

namespace wirecore
{

// The checked configuration. The command line's --ip and --sid are in `server`.
// 검사를 마친 설정. 명령줄의 --ip와 --sid는 `server`에 있다.
struct gateway_app_config
{
    std::string config_path;
    logging::configuration log;
    gateway_options server;
};

// Reads the command line and the file it names. argv is UTF-8. Throws config_error naming every problem.
// 명령줄과 거기서 지목한 파일을 읽는다. argv는 UTF-8이다. 문제를 모두 적은 config_error를 던진다.
gateway_app_config load_gateway_config(int argc, char* const argv[]);

class gateway_app
{
public:
    gateway_app() = default;
    ~gateway_app();

    gateway_app(const gateway_app&) = delete;
    gateway_app& operator=(const gateway_app&) = delete;

    // load_gateway_config(), then the overload below. On failure the reason is on std::cerr and the result is false.
    // load_gateway_config()를 한 뒤 아래 overload를 부른다. 실패하면 이유를 std::cerr에 쓰고 false를 반환한다.
    bool pre_init_instance(int argc, char* const argv[]);
    // Takes a configuration and starts the logger.
    // 설정을 받아 로거를 시작한다.
    bool pre_init_instance(gateway_app_config config);
    // Makes the server: bind and listen, and the link's resources. Nothing is accepted or connected yet.
    // 서버를 만든다. bind와 listen, link의 자원. 아직 accept하지도 connect하지도 않는다.
    bool init_instance();
    // Installs the SIGINT/SIGTERM handler and starts the server: it connects to the backends and serves.
    // SIGINT/SIGTERM handler를 걸고 서버를 시작한다. 뒷단에 connect하고 서비스한다.
    bool start();
    // Blocks until SIGINT or SIGTERM.
    // SIGINT나 SIGTERM이 올 때까지 블로킹한다.
    void wait();
    // Ends what start() began: gateway_server::stop(), which closes the sessions while the link still runs. Safe
    // without start() and twice.
    //
    // start()가 시작한 것을 끝낸다. gateway_server::stop()은 link가 아직 도는 동안 세션을 닫는다. start() 없이도, 두 번
    // 불러도 안전하다.
    void stop();
    // Releases the server and the logger. Calls stop() first. Safe twice.
    // 서버와 로거를 푼다. 먼저 stop()을 부른다. 두 번 불러도 안전하다.
    void exit_instance();

    // Null before init_instance() and after exit_instance().
    // init_instance() 전과 exit_instance() 뒤에는 null이다.
    const gateway_server* server() const
    {
        return server_.get();
    }

private:
    gateway_app_config config_;
    bool configured_ = false; // pre_init_instance succeeded / pre_init_instance가 성공했다
    std::unique_ptr<gateway_server> server_;
    stop_signal signal_;
    bool started_ = false;
};

} // namespace wirecore
