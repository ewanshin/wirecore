#pragma once

// Socket options of a listening acceptor. The option that lets a server restart on its port differs
// per OS, so that platform branch lives in this header and not in the server library that calls it.
//
// listen acceptor의 소켓 옵션. 서버가 자기 포트에서 재시작하게 해 주는 옵션이 OS마다 달라서, 그 플랫폼 분기는
// 호출하는 서버 라이브러리가 아니라 이 헤더에 둔다.

#include <asio.hpp>

namespace wirecore
{

// Call after open() and before bind(). On every OS a bind to the same address and port another process
// listens on fails.
//
// Elsewhere than Windows, SO_REUSEADDR lets a server restart while old connections are in TIME_WAIT. On
// Windows SO_REUSEADDR would let a second process bind the busy port, so SO_EXCLUSIVEADDRUSE is set instead.
// With it, Microsoft's documentation allows a restart to wait while old connections are still active. That
// was not seen on Windows 11 loopback (stop then start, and kill then start, were checked).
//
// open() 다음, bind() 전에 부른다. 어떤 OS에서도 다른 프로세스가 listen 중인 것과 같은 주소와 포트에 bind하면
// 실패한다.
//
// Windows가 아니면 SO_REUSEADDR로, 옛 연결이 TIME_WAIT에 있어도 서버가 재시작할 수 있다. Windows의
// SO_REUSEADDR는 두 번째 프로세스가 사용 중인 포트에 bind하게 해 주므로, 대신 SO_EXCLUSIVEADDRUSE를 켠다.
// 이 옵션을 켜면, Microsoft 문서상으로는 옛 연결이 아직 살아 있는 동안 재시작이 기다려야 할 수 있다.
// Windows 11 loopback에서는 그런 일이 없었다(stop 후 start와 kill 후 start를 확인했다).
inline void set_listen_options(asio::ip::tcp::acceptor& acceptor)
{
#ifdef _WIN32
    acceptor.set_option(asio::detail::socket_option::boolean<SOL_SOCKET, SO_EXCLUSIVEADDRUSE>(true));
#else
    acceptor.set_option(asio::socket_base::reuse_address(true));
#endif
}

} // namespace wirecore
