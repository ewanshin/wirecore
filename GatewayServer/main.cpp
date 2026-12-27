// GatewayServer: the gateway process. Clients connect to it; it forwards their packets to the backends over the
// server link without reading them.
// The process lifecycle is gateway_app (wirecore/gateway/gateway_app.h).
//
// Exit codes: 0 success, 1 configuration or logger, 2 init_instance (the link or the listen port), 3 start.
//
// GatewayServer: gateway 프로세스. 클라이언트가 여기에 연결한다. 패킷을 읽지 않고 서버 link로 뒷단에 넘긴다.
// 프로세스 생명주기는 gateway_app(wirecore/gateway/gateway_app.h)이다.
//
// 종료 코드: 0 성공, 1 설정이나 로거, 2 init_instance(link 또는 listen 포트), 3 start.

#include <iostream>

#include "wirecore/common/console.h"
#include "wirecore/gateway/gateway_app.h"

namespace
{

int exit_with(int code)
{
    std::cout << "[GatewayServer] exited with code " << code << std::endl;
    return code;
}

} // namespace

int main(int argc, char* argv[])
{
    wirecore::console::init_utf8_output();
    wirecore::console::utf8_args args(argc, argv);

    wirecore::gateway_app app;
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
