#include "wirecore/app/server_config.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string_view>

#include <asio.hpp>
#include <google/protobuf/util/json_util.h>

#include "wirecore/common/error_text.h"

namespace wirecore
{

namespace
{

constexpr const char* DEFAULT_IP = "0.0.0.0";
// more is a typo / 이보다 많으면 오타다
constexpr int MAX_IO_THREADS = 64;

} // namespace

void read_config_file(const std::string& path, google::protobuf::Message& out)
{
    // `path` is UTF-8; a narrow ifstream path would be read in the ANSI code page on Windows.
    // `path`는 UTF-8이다. narrow 경로의 ifstream은 Windows에서 ANSI 코드 페이지로 읽는다.
    std::ifstream in(std::filesystem::path(std::u8string(path.begin(), path.end())), std::ios::binary);
    if (!in)
    {
        throw config_error("config file '" + path + "' cannot be opened");
    }
    std::stringstream text;
    text << in.rdbuf();

    google::protobuf::util::JsonParseOptions options;
    // A misspelt key must fail loudly, not leave the default in place.
    // 잘못 쓴 키는 기본값을 남기지 말고 크게 실패해야 한다.
    options.ignore_unknown_fields = false;
    const auto status = google::protobuf::util::JsonStringToMessage(text.str(), &out, options);
    if (!status.ok())
    {
        throw config_error("config file '" + path + "': " + status.ToString());
    }
}

command_line parse_command_line(int argc, char* const argv[])
{
    command_line cli;
    for (int i = 1; i < argc; ++i)
    {
        const std::string_view option = argv[i];
        if (i + 1 >= argc)
        {
            throw config_error(std::string(option) + ": missing value");
        }
        const char* value = argv[++i];
        if (option == "--ip")
        {
            cli.ip = value;
        }
        else if (option == "--sid")
        {
            cli.sid = value;
        }
        else if (option == "--config")
        {
            cli.config_path = value;
        }
        else
        {
            throw config_error("unknown option '" + std::string(option) + "'");
        }
    }
    return cli;
}

std::string checked_ip(const std::string& ip, std::vector<std::string>& problems)
{
    std::string out = ip.empty() ? DEFAULT_IP : ip;
    asio::error_code ec;
    asio::ip::make_address_v4(out, ec);
    if (ec)
    {
        problems.push_back("ip: expected an IPv4 address, got '" + out + "' (" + describe(ec) + ")");
    }
    return out;
}

void apply_sid(const std::string& text, lpn::sid& out, std::vector<std::string>& problems)
{
    if (text.empty())
    {
        return;
    }
    const auto parsed = lpn::sid::parse(text);
    if (!parsed)
    {
        problems.push_back("sid: expected domain.idc.type.id (e.g. 0.0.11.1), got '" + text + "'");
        return;
    }
    out = *parsed;
}

void apply_log_section(const wirecore::config::log_config& in, logging::configuration& out,
                       std::vector<std::string>& problems)
{
    if (in.has_level())
    {
        // parse_level() returns the fallback for unknown text, so tell a real "off" apart by the text.
        // parse_level()은 모르는 텍스트에 대체값을 돌려주므로 진짜 "off"는 텍스트로 가린다.
        const logging::level lv = logging::parse_level(in.level(), logging::level::off);
        if (lv == logging::level::off && in.level() != "off")
        {
            problems.push_back("log.level: expected trace|debug|info|warn|error|fatal|off, got '" + in.level() + "'");
        }
        out.log_level = lv;
    }
    if (in.has_dir())
    {
        out.folder_name = in.dir();
    }
    if (in.has_console())
    {
        out.console = in.console();
    }
}

void apply_link_section(const wirecore::config::link_config& in, link_options& out, std::vector<std::string>& problems)
{
    if (in.ping_interval_ms() < 0 || in.dead_after_ms() < 0 || in.sndhwm() < 0 || in.io_threads() < 0)
    {
        problems.push_back("link: values must not be negative");
    }
    if (in.ping_interval_ms() > 0)
    {
        out.ping_interval = std::chrono::milliseconds(in.ping_interval_ms());
    }
    if (in.dead_after_ms() > 0)
    {
        out.dead_after = std::chrono::milliseconds(in.dead_after_ms());
    }
    if (in.sndhwm() > 0)
    {
        out.sndhwm = in.sndhwm();
    }
    if (in.io_threads() > MAX_IO_THREADS)
    {
        problems.push_back("link.io_threads: must be 1..64, got " + std::to_string(in.io_threads()));
    }
    else if (in.io_threads() > 0)
    {
        out.io_threads = in.io_threads();
    }
    if (out.dead_after <= out.ping_interval)
    {
        problems.push_back("link.dead_after_ms: must be longer than link.ping_interval_ms");
    }
}

void throw_if_problems(const std::vector<std::string>& problems)
{
    if (problems.empty())
    {
        return;
    }
    std::string message = "invalid configuration:";
    for (const std::string& p : problems)
    {
        message += "\n  " + p;
    }
    throw config_error(message);
}

} // namespace wirecore
