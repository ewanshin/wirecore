#pragma once

// The server logger: one logger singleton for the whole process, reached through a macro.
//
//     server_log.info("[link ", self, "] peer ", sid, " up");
//
// The executable (a server, a test) starts it from main() with server_log.start({level, "<module>", folder})
// and calls server_log.stop() before main() returns. Until it is started, everything logged is dropped.
//
// 서버 로거. 프로세스 전체에 로거 싱글턴 하나, 매크로로 접근한다.
//
//     server_log.info("[link ", self, "] peer ", sid, " up");
//
// 실행 파일(서버, 테스트)이 main()에서 server_log.start({level, "<module>", folder})로 시작하고 main()이
// 돌아오기 전에 server_log.stop()을 부른다. 시작 전에 로그한 것은 모두 버려진다.

#include "wirecore/logging/logger.h"

namespace wirecore
{

class server_logger
{
public:
    static logging::logger& instance()
    {
        static logging::logger logger;
        return logger;
    }
};

} // namespace wirecore

#define server_log ::wirecore::server_logger::instance()
