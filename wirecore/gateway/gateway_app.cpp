#include "wirecore/gateway/gateway_app.h"

#include <charconv>
#include <chrono>
#include <cstdint>
#include <exception>
#include <iostream>
#include <set>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "wirecore/common/error_text.h"
#include "wirecore/logging/server_log.h"
#include "gateway_config.pb.h"

namespace wirecore
{

namespace
{

constexpr const char* NAME = "GatewayServer";

std::string usage()
{
    return "usage: GatewayServer [--ip <address>] [--sid d.i.t.id] --config <file.json>\n"
           "  --ip      IPv4 address clients connect to (default 0.0.0.0 = every interface)\n"
           "  --sid     this server's identity, domain.idc.type.id (default 0.0.2.1)\n"
           "  --config  environment file: log {level, dir, console},\n"
           "            link {ping_interval_ms, dead_after_ms, sndhwm, io_threads},\n"
           "            listen {port, threads, backlog, max_sessions}, session_timeout_ms,\n"
           "            backends [{sid, endpoint}] (at least one)\n";
}

// "tcp://<host>:<port>" with a host and a port of 1..65535. ZeroMQ resolves the host.
// host와 1..65535의 port가 있는 "tcp://<host>:<port>". host는 ZeroMQ가 해석한다.
bool is_tcp_endpoint(std::string_view endpoint)
{
    constexpr std::string_view SCHEME = "tcp://";
    if (!endpoint.starts_with(SCHEME) || endpoint.find(' ') != std::string_view::npos)
    {
        return false;
    }
    endpoint.remove_prefix(SCHEME.size());
    const std::size_t colon = endpoint.rfind(':');
    if (colon == std::string_view::npos || colon == 0)
    {
        return false;
    }
    const std::string_view port = endpoint.substr(colon + 1);
    std::uint32_t value = 0;
    const auto [end, ec] = std::from_chars(port.data(), port.data() + port.size(), value);
    return ec == std::errc{} && end == port.data() + port.size() && value >= 1 && value <= 65535;
}

void apply_listen_section(const wirecore::config::listen_config& in, gateway_options& out,
                          std::vector<std::string>& problems)
{
    if (in.port() > 65535)
    {
        problems.push_back("listen.port: must be 1..65535, got " + std::to_string(in.port()));
    }
    else if (in.port() != 0)
    {
        out.port = static_cast<std::uint16_t>(in.port());
    }
    if (in.threads() > gateway_shard::MAX_SHARDS)
    {
        problems.push_back("listen.threads: must be 1.." + std::to_string(gateway_shard::MAX_SHARDS) + ", got " +
                           std::to_string(in.threads()));
    }
    else if (in.threads() != 0)
    {
        out.threads = in.threads();
    }
    if (in.backlog() < 0)
    {
        problems.push_back("listen.backlog: must not be negative, got " + std::to_string(in.backlog()));
    }
    else if (in.backlog() > 0)
    {
        out.backlog = in.backlog();
    }
    if (in.max_sessions() > gateway_shard::CTX_SLOT_MASK)
    {
        problems.push_back("listen.max_sessions: must be 1.." + std::to_string(gateway_shard::CTX_SLOT_MASK) +
                           ", got " + std::to_string(in.max_sessions()));
    }
    else if (in.max_sessions() != 0)
    {
        out.max_sessions = in.max_sessions();
    }
}

// The same rules gateway_server applies to its peers, plus the endpoint and duplicates.
// gateway_server가 peer에 적용하는 규칙에 endpoint와 중복 검사를 더한다.
void apply_backends(const wirecore::config::gateway_config& file, gateway_options& out,
                    std::vector<std::string>& problems)
{
    if (file.backends().empty())
    {
        problems.push_back("backends: at least one is required (is --config given?)");
    }
    std::set<std::uint64_t> seen;
    for (int i = 0; i < file.backends_size(); ++i)
    {
        const wirecore::config::backend_config& b = file.backends(i);
        const std::string key = "backends[" + std::to_string(i) + "]";
        const auto sid = lpn::sid::parse(b.sid());
        if (!sid || sid->type >= lpn::TUNNEL_COUNT || sid->is_anycast())
        {
            problems.push_back(key + ".sid: expected domain.idc.type.id with a tunnel id as type and an id above 0, " +
                               "got '" + b.sid() + "'");
        }
        else if (!seen.insert(sid->value()).second)
        {
            problems.push_back(key + ".sid: " + sid->to_string() + " is listed twice");
        }
        if (!is_tcp_endpoint(b.endpoint()))
        {
            problems.push_back(key + ".endpoint: expected tcp://<host>:<port>, got '" + b.endpoint() + "'");
        }
        if (sid)
        {
            out.link.peers.push_back({*sid, b.endpoint()});
        }
    }
}

std::string describe(const gateway_app_config& c)
{
    const gateway_options& o = c.server;
    std::string out = "sid=" + o.sid.to_string() + " listen=" + o.ip + ":" + std::to_string(o.port) +
                      " threads=" + std::to_string(o.threads) + " backlog=" + std::to_string(o.backlog) +
                      " max_sessions=" + std::to_string(o.max_sessions) +
                      " session_timeout=" + std::to_string(o.session_timeout.count()) +
                      "ms ping_interval=" + std::to_string(o.link.ping_interval.count()) +
                      "ms dead_after=" + std::to_string(o.link.dead_after.count()) +
                      "ms sndhwm=" + std::to_string(o.link.sndhwm) +
                      " io_threads=" + std::to_string(o.link.io_threads) + " backends=";
    for (const link_peer& p : o.link.peers)
    {
        out += "[" + p.sid.to_string() + " " + p.endpoint + "]";
    }
    return out + " config=" + c.config_path;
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

gateway_app_config load_gateway_config(int argc, char* const argv[])
{
    const command_line cli = parse_command_line(argc, argv);
    wirecore::config::gateway_config file;
    if (!cli.config_path.empty())
    {
        read_config_file(cli.config_path, file);
    }

    gateway_app_config c;
    c.config_path = cli.config_path;
    c.log.module_name = NAME;

    std::vector<std::string> problems;
    c.server.ip = checked_ip(cli.ip, problems);
    apply_sid(cli.sid, c.server.sid, problems);
    apply_log_section(file.log(), c.log, problems);
    apply_link_section(file.link(), c.server.link, problems);
    apply_listen_section(file.listen(), c.server, problems);
    if (file.session_timeout_ms() != 0)
    {
        c.server.session_timeout = std::chrono::milliseconds(file.session_timeout_ms());
    }
    apply_backends(file, c.server, problems);
    throw_if_problems(problems);
    return c;
}

gateway_app::~gateway_app()
{
    exit_instance();
}

bool gateway_app::pre_init_instance(int argc, char* const argv[])
{
    // The logger is what is being configured, so these failures go to the console.
    // 지금 설정하는 것이 로거이므로 이 실패들은 콘솔로 간다.
    gateway_app_config config;
    try
    {
        config = load_gateway_config(argc, argv);
    }
    catch (const config_error& e)
    {
        std::cerr << "[" << NAME << "] " << e.what() << '\n' << usage();
        return false;
    }
    return pre_init_instance(std::move(config));
}

bool gateway_app::pre_init_instance(gateway_app_config config)
{
    config_ = std::move(config);
    if (!server_log.start(config_.log))
    {
        std::cerr << "[" << NAME << "] cannot start the logger" << std::endl;
        return false;
    }
    configured_ = true;
    server_log.info("configuration: ", describe(config_));
    return true;
}

bool gateway_app::init_instance()
{
    if (!configured_)
    {
        return false;
    }
    try
    {
        server_ = std::make_unique<gateway_server>(config_.server);
        server_->init_instance();
    }
    catch (const std::exception& e)
    {
        server_log.fatal("init_instance failed: ", describe(e));
        return false;
    }
    return true;
}

bool gateway_app::start()
{
    if (!server_)
    {
        return false;
    }
    try
    {
        // Before the server's threads, so that "started" means a signal stops the server cleanly.
        // 서버의 스레드보다 먼저 건다. 그래야 "started"부터는 시그널이 서버를 깨끗이 멈춘다.
        signal_.install();
        server_->start();
    }
    catch (const std::exception& e)
    {
        server_log.fatal("start failed: ", describe(e));
        signal_.reset();
        return false;
    }
    started_ = true;
    server_log.info("started");
    return true;
}

void gateway_app::wait()
{
    if (started_)
    {
        signal_.wait();
    }
}

void gateway_app::stop()
{
    if (!started_)
    {
        return;
    }
    started_ = false;
    signal_.reset();
    server_->stop();
    server_log.info("stopped");
}

void gateway_app::exit_instance()
{
    stop();
    if (server_)
    {
        server_->exit_instance();
        server_.reset();
    }
    if (configured_)
    {
        configured_ = false;
        server_log.stop();
    }
}

} // namespace wirecore
