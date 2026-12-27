#pragma once

// SIGINT and SIGTERM, the way every server process is told to stop. Ctrl+C sends SIGINT on every OS.
// Call every method from one thread.
//
// SIGINT와 SIGTERM. 모든 서버 프로세스가 멈추라는 말을 듣는 방법이다. Ctrl+C는 모든 OS에서 SIGINT를 보낸다.
// 모든 메서드는 스레드 하나에서 부른다.

#include <optional>

#include <asio.hpp>

namespace wirecore
{

class stop_signal
{
public:
    // From here on a signal is kept for wait(). Throws std::system_error.
    // 이때부터 온 시그널은 wait()가 받는다. std::system_error를 던진다.
    void install();
    // Blocks until SIGINT or SIGTERM. Call after install().
    // SIGINT나 SIGTERM이 올 때까지 블로킹한다. install() 뒤에 부른다.
    void wait();
    // Removes the handler. Safe without install() and twice.
    // handler를 뗀다. install() 없이도, 두 번 불러도 안전하다.
    void reset();

private:
    asio::io_context io_;
    std::optional<asio::signal_set> signals_;
};

} // namespace wirecore
