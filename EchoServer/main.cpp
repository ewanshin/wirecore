// EchoServer: the backend used to test and measure the gateway. Its mode (echo, sink, multicast) says what a DATA
// payload gets. The process lifecycle is backend_app (wirecore/backend/backend_app.h); this file reads
// echo_config.proto and makes the echo service of each shard.
//
// Exit codes: 0 success, 1 configuration or logger, 2 init_instance (the link port), 3 start.
//
// EchoServer: gateway를 시험하고 측정하는 데 쓰는 뒷단. mode(echo, sink, multicast)가 DATA 페이로드의 처리를
// 정한다. 프로세스 생명주기는 backend_app(wirecore/backend/backend_app.h)이다. 이 파일은 echo_config.proto를
// 읽고 샤드마다 echo 서비스를 만든다.
//
// 종료 코드: 0 성공, 1 설정이나 로거, 2 init_instance(link 포트), 3 start.

#include <cstddef>
#include <iostream>
#include <memory>
#include <string>

#include "wirecore/backend/backend_app.h"
#include "wirecore/common/console.h"
#include "wirecore/echo/echo_service.h"
#include "echo_config.pb.h"

namespace
{

// The keys every backend has go back to backend_app; mode and group_size go to `echo`.
// 모든 뒷단의 키는 backend_app에 돌려주고, mode와 group_size는 `echo`에 담는다.
wirecore::backend_file load_echo_file(const std::string& path, wirecore::echo_options& echo)
{
    wirecore::config::echo_config c;
    wirecore::read_config_file(path, c);
    wirecore::backend_file file{c.log(), c.link(), c.bind_port(), c.session_timeout_ms(), c.threads(), {}};
    if (c.has_shard_hash())
    {
        file.shard_hash = c.shard_hash();
    }
    echo = wirecore::read_echo_options(c, file.problems);
    return file;
}

int exit_with(int code)
{
    std::cout << "[EchoServer] exited with code " << code << std::endl;
    return code;
}

} // namespace

int main(int argc, char* argv[])
{
    wirecore::console::init_utf8_output();
    wirecore::console::utf8_args args(argc, argv);

    // Filled by the loader, before the services are made.
    // 서비스를 만들기 전에 loader가 채운다.
    wirecore::echo_options echo;
    wirecore::backend_app app(
        "EchoServer",
        [&echo](const std::string& path)
        {
            return load_echo_file(path, echo);
        },
        [&echo](std::size_t shard_index, const wirecore::backend_config&)
        {
            return std::make_unique<wirecore::echo_service>(echo.mode, echo.group_size, shard_index);
        },
        "            mode: what a DATA payload gets, echo (default), sink or multicast\n"
        "            group_size: sessions of one multicast group, 1..65535, default 100\n"
        "            shard_hash: mixed (default) or identity; identity is for measurement only\n");
    if (!app.pre_init_instance(args.argc(), args.argv()))
    {
        return exit_with(1);
    }
    if (!app.init_instance())
    {
        app.exit_instance();
        return exit_with(2);
    }
    if (!app.start())
    {
        app.exit_instance();
        return exit_with(3);
    }
    app.wait();
    app.stop();
    app.exit_instance();
    return exit_with(0);
}
