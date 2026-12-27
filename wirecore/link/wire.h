#pragma once

// Every constant of the server-to-server link wire lives in this file, and the byte layout lives in record.h.
// Nothing else in the repository may know a link wire value or an offset.
// Reference: docs/protocol.md section 17
// The namespace is wirecore::link. A global `link` would collide with the POSIX function of that name. Inside
// namespace wirecore, or under `using namespace wirecore`, the namespace hides POSIX ::link or makes it ambiguous, so
// call it as ::link(...).
//
// 서버 간 link 와이어의 모든 상수는 이 파일에, 바이트 배치는 record.h에 있다.
// 저장소의 다른 어느 곳도 link 와이어 값이나 오프셋을 알아서는 안 된다.
// 참조: docs/protocol.md 17절
// namespace는 wirecore::link다. 전역 `link`였다면 같은 이름의 POSIX 함수와 충돌한다. namespace wirecore 안이나
// `using namespace wirecore` 아래에서는 이 namespace가 POSIX ::link를 가리거나 모호하게 만들므로 ::link(...)로
// 부른다.

#include <chrono>
#include <cstddef>
#include <cstdint>

namespace wirecore::link
{

// What a record does. connect..keepalive have the values of lpn::packet_type; 5 (shift) is reserved.
// Unknown values are skipped by the receiver.
//
// 레코드가 하는 일. connect..keepalive는 lpn::packet_type과 같은 값이다. 5(shift)는 예약이다.
// 수신자는 모르는 값을 건너뛴다.
enum class control : std::uint8_t
{
    connect = 1,
    disconnect = 2,
    data = 3,
    failed = 4,
    keepalive = 6,
    multicast = 16,
    close = 17, // drop the whole client connection / 클라이언트 연결 전체를 끊는다
};

// A ZeroMQ message is known by its length: 0 bytes is a connection notice (ZMQ_PROBE_ROUTER), 1 byte is PING or
// PONG, and 5 bytes or more is a batch.
//
// ZeroMQ 메시지는 길이로 구분한다. 0바이트는 연결 알림(ZMQ_PROBE_ROUTER), 1바이트는 PING이나 PONG, 5바이트
// 이상은 묶음이다.
inline constexpr char PING_BYTE = 0x00;
inline constexpr char PONG_BYTE = 0x01;

// the length prefix of a record / 레코드의 길이 필드
inline constexpr std::size_t RECORD_LEN_SIZE = 4;
// the shortest batch: a length and a control / 가장 짧은 묶음: 길이와 control
inline constexpr std::size_t MIN_BATCH_MESSAGE_SIZE = RECORD_LEN_SIZE + 1;
// control, tunnel, ctx
inline constexpr std::size_t CLIENT_HEADER_SIZE = 6;
// control, tunnel, count
inline constexpr std::size_t MULTICAST_HEADER_SIZE = 4;
// ZMQ_ROUTING_ID of a gateway's DEALER: its sid / gateway DEALER의 ZMQ_ROUTING_ID: 그 sid
inline constexpr std::size_t ROUTING_ID_SIZE = 8;
// a sender closes a batch at this size / 송신자가 묶음을 마감하는 크기
inline constexpr std::size_t MAX_BATCH_BYTES = 256 * 1024;
// ctxs in one MULTICAST / MULTICAST 하나의 ctx 수
inline constexpr std::uint16_t MAX_MULTICAST = 65535;

// PING period of a server pair / 서버 쌍의 PING 주기
inline constexpr std::chrono::milliseconds PING_INTERVAL{1000};
// a silent peer is dead after this / 이 시간 동안 조용한 상대는 죽은 것이다
inline constexpr std::chrono::milliseconds PEER_DEAD_AFTER{5000};

} // namespace wirecore::link
