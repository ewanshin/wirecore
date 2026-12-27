#include "wirecore/app/stop_signal.h"

#include <csignal>

#include "wirecore/logging/server_log.h"

namespace wirecore
{

void stop_signal::install()
{
    signals_.emplace(io_, SIGINT, SIGTERM);
    signals_->async_wait(
        [](const asio::error_code& ec, int number)
        {
            if (!ec)
            {
                server_log.info("signal ", number, ": stopping");
            }
        });
}

void stop_signal::wait()
{
    // Returns when the one wait for a signal has completed: nothing else is queued on io_.
    // 시그널 대기 하나가 끝나면 돌아온다. io_에는 다른 일이 없다.
    io_.restart();
    io_.run();
}

void stop_signal::reset()
{
    signals_.reset();
}

} // namespace wirecore
