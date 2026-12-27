#include "wirecore/backend/backend_app.h"

#include <exception>
#include <iostream>
#include <system_error>
#include <utility>
#include <vector>

#include "wirecore/common/error_text.h"
#include "wirecore/logging/server_log.h"
#include "wirecore/lpn/sid.h"
#include "wirecore/lpn/wire.h"

namespace wirecore
{

namespace
{

const lpn::sid DEFAULT_SID{0, 0, 11, 1};

std::string usage(const std::string& name, const std::string& usage_keys)
{
    return "usage: " + name +
           " [--ip <address>] [--sid d.i.t.id] --config <file.json>\n"
           "  --ip      IPv4 address the link listens on (default 0.0.0.0 = every interface)\n"
           "  --sid     this server's identity, domain.idc.type.id (default 0.0.11.1)\n"
           "  --config  environment file: log {level, dir, console},\n"
           "            link {ping_interval_ms, dead_after_ms, sndhwm, io_threads},\n"
           "            bind_port (required), session_timeout_ms, threads\n" +
           usage_keys;
}

// Applies the defaults, then each given value when it is valid. Every problem is reported at once.
// 기본값을 적용한 뒤 주어진 값이 유효하면 덮어쓴다. 문제는 모두 한 번에 알린다.
backend_config make_config(const std::string& name, const command_line& cli, const backend_file& file)
{
    backend_config c;
    c.config_path = cli.config_path;
    c.log.module_name = name;
    c.link.role = link_role::router;
    c.link.self = DEFAULT_SID;

    std::vector<std::string> problems = file.problems;

    const std::string ip = checked_ip(cli.ip, problems);
    apply_sid(cli.sid, c.link.self, problems);

    if (file.bind_port < 1 || file.bind_port > 65535)
    {
        problems.push_back("bind_port: required, 1..65535, got " + std::to_string(file.bind_port));
    }
    c.link.bind_endpoint = "tcp://" + ip + ":" + std::to_string(file.bind_port);
    if (file.session_timeout_ms != 0)
    {
        c.session_timeout = std::chrono::milliseconds(file.session_timeout_ms);
    }
    if (file.threads > backend_server::MAX_SHARDS)
    {
        problems.push_back("threads: must be 1.." + std::to_string(backend_server::MAX_SHARDS) + ", got " +
                           std::to_string(file.threads));
    }
    else if (file.threads != 0)
    {
        c.threads = file.threads;
    }

    if (file.shard_hash == "identity")
    {
        c.hash = shard_hash::identity;
    }
    else if (file.shard_hash && *file.shard_hash != "mixed")
    {
        problems.push_back("shard_hash: expected mixed|identity, got '" + *file.shard_hash + "'");
    }

    apply_link_section(file.link, c.link, problems);
    apply_log_section(file.log, c.log, problems);
    throw_if_problems(problems);
    return c;
}

std::string describe(const backend_config& c)
{
    return "sid=" + c.link.self.to_string() + " bind=" + c.link.bind_endpoint +
           " threads=" + std::to_string(c.threads) + " session_timeout=" + std::to_string(c.session_timeout.count()) +
           "ms ping_interval=" + std::to_string(c.link.ping_interval.count()) +
           "ms dead_after=" + std::to_string(c.link.dead_after.count()) + "ms sndhwm=" + std::to_string(c.link.sndhwm) +
           " io_threads=" + std::to_string(c.link.io_threads) + " config=" + c.config_path;
}

// what() of a system_error carries the OS message in the user's language, so log the code instead.
// system_error의 what()에는 사용자 언어의 OS 메시지가 실리므로 대신 코드를 로그한다.
std::string describe(const std::exception& e)
{
    if (const auto* system = dynamic_cast<const std::system_error*>(&e))
    {
        // Qualified, because the overloads of this unnamed namespace hide it.
        // 이 이름 없는 네임스페이스의 오버로드가 가리므로 한정한다.
        return wirecore::describe(system->code());
    }
    return e.what();
}

} // namespace

backend_app::backend_app(std::string name, file_loader load_file, service_factory make_service, std::string usage_keys)
    : name_(std::move(name)),
      usage_keys_(std::move(usage_keys)),
      load_file_(std::move(load_file)),
      make_service_(std::move(make_service))
{}

backend_app::~backend_app()
{
    exit_instance();
}

bool backend_app::pre_init_instance(int argc, char* const argv[])
{
    // The logger is what is being configured, so these failures go to the console.
    // 지금 설정하는 것이 로거이므로 이 실패들은 콘솔로 간다.
    try
    {
        const command_line cli = parse_command_line(argc, argv);
        backend_file file;
        if (!cli.config_path.empty())
        {
            file = load_file_(cli.config_path);
        }
        config_ = make_config(name_, cli, file);
    }
    catch (const config_error& e)
    {
        std::cerr << "[" << name_ << "] " << e.what() << '\n' << usage(name_, usage_keys_);
        return false;
    }
    if (!server_log.start(config_.log))
    {
        std::cerr << "[" << name_ << "] cannot start the logger" << std::endl;
        return false;
    }
    configured_ = true;
    server_log.info("configuration: ", describe(config_));
    // A gateway sends KEEPALIVE once per client heartbeat, so a shorter timeout can end sessions that are alive.
    // gateway는 클라이언트 하트비트마다 KEEPALIVE를 한 번 보낸다. 그래서 더 짧은 timeout은 살아 있는 세션을
    // 끝낼 수 있다.
    if (config_.session_timeout < 2 * lpn::HEARTBEAT_INTERVAL)
    {
        server_log.warn("session_timeout ", config_.session_timeout.count(), "ms is under twice the client heartbeat (",
                        lpn::HEARTBEAT_INTERVAL.count(), "ms): sessions of live clients may time out");
    }
    return true;
}

bool backend_app::init_instance()
{
    try
    {
        server_ = std::make_unique<backend_server>(
            backend_server_options{config_.threads, config_.session_timeout, config_.hash},
            [this](std::size_t shard_index)
            {
                return make_service_(shard_index, config_);
            });
        hub_ = std::make_unique<link_hub>(config_.link, server_->handler());
        hub_->init_instance();
        server_->init_instance(*hub_);
    }
    catch (const std::exception& e)
    {
        server_log.fatal("init_instance failed: ", describe(e));
        return false;
    }
    server_log.info("link bound on port ", hub_->bound_port());
    return true;
}

bool backend_app::start()
{
    try
    {
        // Before the threads, so that "started" means a signal stops the server cleanly. The shards come before the
        // link thread, so they run when the first gateway comes up.
        //
        // 스레드보다 먼저 건다. 그래야 "started"부터는 시그널이 서버를 깨끗이 멈춘다. 샤드는 link 스레드보다 먼저다.
        // 그래서 첫 gateway가 올라올 때 샤드가 돌고 있다.
        signal_.install();
        server_->start();
        hub_->start();
    }
    catch (const std::exception& e)
    {
        server_log.fatal("start failed: ", describe(e));
        server_->stop();
        signal_.reset();
        return false;
    }
    started_ = true;
    server_log.info("started");
    return true;
}

void backend_app::wait()
{
    signal_.wait();
}

void backend_app::stop()
{
    if (!started_)
    {
        return;
    }
    started_ = false;
    signal_.reset();
    // The shards first: their last batches go to the senders, and link_hub::stop() sends them.
    // 샤드가 먼저다. 마지막 묶음이 sender로 가고, link_hub::stop()이 그것을 보낸다.
    server_->stop();
    hub_->stop();
    server_->log_stats(); // the link thread is joined / link 스레드는 join되었다
    server_log.info("stopped");
}

// The hub goes before the server, since it holds the server's handler. The server, and with it every service, goes
// while the logger still runs.
//
// hub는 server의 handler를 쥐므로 server보다 먼저 사라진다. server와 그와 함께 모든 서비스는 로거가 아직 도는
// 동안 사라진다.
void backend_app::exit_instance()
{
    stop();
    if (hub_)
    {
        hub_->exit_instance();
    }
    hub_.reset();
    server_.reset();
    if (configured_)
    {
        configured_ = false;
        server_log.stop();
    }
}

} // namespace wirecore
