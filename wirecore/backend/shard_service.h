#pragma once

// What a backend server plugs into its shards: the application logic. backend_server makes one shard_service per
// shard and calls it only on that shard's thread, so a service needs no lock for its own state. The framework
// (backend_shard) handles the records itself and tells the service only that a session opened, sent DATA or closed.
//
// 뒷단 서버가 샤드에 끼우는 것: 응용 로직. backend_server는 샤드마다 shard_service 하나를 만들고 그 샤드의
// 스레드에서만 부른다. 그래서 서비스는 자기 상태에 락이 필요 없다. 레코드는 프레임워크(backend_shard)가 직접
// 처리하고, 서비스에는 세션이 열렸다, DATA를 보냈다, 닫혔다는 것만 알린다.

#include <memory>
#include <span>

#include "wirecore/backend/backend_sessions.h"

namespace wirecore
{

// What a service keeps per session. The shard owns it from on_open until on_close returns.
// 서비스가 세션마다 보관하는 것. 샤드가 on_open부터 on_close가 돌아올 때까지 가진다.
struct service_session
{
    virtual ~service_session() = default;
};

// Why a session closed.
// 세션이 닫힌 이유.
enum class close_reason
{
    disconnect,        // the gateway sent DISCONNECT / gateway가 DISCONNECT를 보냈다
    timeout,           // no record for session_timeout / session_timeout 동안 레코드가 없었다
    gateway_down,      // its gateway went down, or the server stops / 그 gateway가 내려갔거나 서버가 멈춘다
    closed_by_service, // close_session or disconnect_session / close_session이나 disconnect_session
    replaced,          // a CONNECT for the same key opened a new one / 같은 키의 CONNECT가 새 세션을 열었다
};

class backend_shard;

// The callbacks must not throw: an exception ends the process. It is not caught, since a callback cut short would
// leave the shard half updated.
//
// 콜백은 throw하면 안 된다. 예외는 프로세스를 끝낸다. 중간에 끊긴 콜백은 샤드를 반쯤 바뀐 상태로 남기므로 잡지
// 않는다.
class shard_service
{
public:
    virtual ~shard_service() = default;

    // CONNECT opened k; the framework has already queued the CONNECT answer. The result is kept with the session
    // (may be nullptr). If on_open closes k itself (close_session or disconnect_session), on_close comes with s
    // nullptr and the returned object is discarded.
    //
    // CONNECT가 k를 열었다. 프레임워크는 CONNECT 답을 이미 큐에 넣었다. 결과는 세션과 함께 보관한다(nullptr이어도
    // 된다). on_open이 k를 스스로 닫으면(close_session이나 disconnect_session) on_close는 s가 nullptr로 오고, 반환한
    // 객체는 버린다.
    virtual std::unique_ptr<service_session> on_open(backend_shard& shard, const session_key& k) = 0;

    // A DATA record for the open session k. s is what on_open returned. The payload is valid only during the call.
    // If on_data closes k (close_session or disconnect_session), s is destroyed then: do not touch it afterwards.
    //
    // 열린 세션 k의 DATA 레코드. s는 on_open이 반환한 것이다. 페이로드는 호출 동안만 유효하다.
    // on_data가 k를 닫으면(close_session이나 disconnect_session) s는 그때 파괴된다. 그 뒤에는 건드리지 않는다.
    virtual void on_data(backend_shard& shard, const session_key& k, service_session* s,
                         std::span<const char> payload) = 0;

    // k is gone. Called once per opened session, on its shard thread, before its data is destroyed.
    // k가 사라졌다. 열린 세션마다 한 번, 그 샤드 스레드에서, 그 데이터가 파괴되기 전에 부른다.
    virtual void on_close(backend_shard& shard, const session_key& k, service_session* s, close_reason why) = 0;
};

} // namespace wirecore
