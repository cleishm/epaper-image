// Panel viewer wire protocol, shared by the E1004 and EE05 firmwares
// (../../../../firmware-e1004, ../../../../firmware-ee05). Specified in
// ../../../../README.md. The host side is ../../../../send.py.
//
// Every device->host protocol message is a single line starting "@epi ".
// Anything else on the line (ROM boot output, panics, stray logs) is noise
// the host ignores.
//
// The firmware picks a transport (UART through a USB bridge, or the
// ESP32-S3's native USB-Serial-JTAG), installs it with epi::use(), and passes
// a per-panel frame handler to epi::serve(). serve() scans the input for a
// 4-byte magic, answers pings, reads the 12 header bytes that follow a
// frame magic "EPI<digit>" and calls the handler. The handler validates the
// header, reads the payload from an epi::payload_source (with idfxx's
// write_inks), finishes it and shows the frame.

#pragma once

#include <cstddef>
#include <cstdint>
#include <driver/uart.h>
#include <freertos/FreeRTOS.h>
#include <idfxx/byte_source>
#include <idfxx/error>
#include <span>

namespace epi {

// --- Protocol constants (keep in sync with send.py and README.md) ---
inline constexpr size_t CHUNK = 4096;
inline constexpr size_t RX_BUFFER = 16384;                        // >= CHUNK + margin
inline constexpr TickType_t HEADER_TIMEOUT = pdMS_TO_TICKS(1000); // rest of header after magic
inline constexpr TickType_t CHUNK_TIMEOUT = pdMS_TO_TICKS(3000);  // one chunk
inline constexpr TickType_t DRAIN_IDLE = pdMS_TO_TICKS(250);      // line quiet before resync

// Header after the 4-byte magic "EPI<kind>": u16 width, u16 height,
// u32 length, u32 CRC32 of the payload, all little-endian.
inline constexpr size_t HEADER_REST = 12;

struct header {
    char kind; // the magic's 4th byte: '1' (E1004 colour6), '2' (mono), '3' (grey4), ...
    uint16_t width;
    uint16_t height;
    uint32_t length;
    uint32_t crc;
};

// A byte stream to the host. read() returns the number of bytes read (up to
// n, at least 1) or 0 if none arrived within timeout.
class transport {
public:
    virtual ~transport() = default;
    virtual int read(uint8_t* dst, size_t n, TickType_t timeout) = 0;
    // Writes one complete line in a single driver call, so it is never split
    // by other output. Waits, for a bounded time, until it is sent.
    virtual void write_line(const char* data, size_t n) = 0;
    virtual void flush_input() = 0;
};

// UART (the console UART, through a USB-UART bridge). Installs the UART
// driver and routes stdio through it, so stray log lines are queued rather
// than interleaved mid-line.
class uart_transport final : public transport {
public:
    uart_transport(uart_port_t port, int baud, int tx_gpio, int rx_gpio);
    int read(uint8_t* dst, size_t n, TickType_t timeout) override;
    void write_line(const char* data, size_t n) override;
    void flush_input() override;

private:
    uart_port_t _port;
};

// The ESP32-S3's native USB-Serial-JTAG CDC port. Requires
// CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG (the console on this port, no
// secondary console). Installs the driver and routes stdio through it, so
// stray log lines go through the same TX ring buffer as protocol lines.
// The driver's RX ISR drops bytes when its ring buffer is full. The
// protocol's per-chunk acks keep at most one CHUNK in flight, well under
// RX_BUFFER. Writes time out (rather than block) when no host is reading.
class usj_transport final : public transport {
public:
    usj_transport();
    int read(uint8_t* dst, size_t n, TickType_t timeout) override;
    void write_line(const char* data, size_t n) override;
    void flush_input() override;
};

// Selects the transport for everything below. Call once, before serve().
void use(transport& t);

void send_line(const char* fmt, ...) __attribute__((format(printf, 1, 2)));

// Reads exactly n bytes, all within timeout of the call. False on timeout.
bool read_exact(uint8_t* dst, size_t n, TickType_t timeout);

// Discards input until the line has been quiet for DRAIN_IDLE, so the rest
// of an aborted transfer is not mistaken for a new header.
void drain_input();

// A frame's payload of h.length bytes, received as an idfxx::byte_source in
// CHUNK-byte chunks (the last one is the remainder). Construction replies
// "@epi ok 0". Each completed chunk replies "@epi ok <offset of next byte>",
// and nothing else is sent meanwhile. Reads go straight into the caller's
// buffer, never past the end of a chunk, and keep a running CRC32. A chunk
// that does not complete within CHUNK_TIMEOUT replies "@epi err timeout at
// offset <chunk start>" and fails the read (errc::timeout), as does every
// read after it. Once all h.length bytes have been read, reads return 0.
class payload_source {
public:
    explicit payload_source(const header& h);
    idfxx::result<size_t> try_read(std::span<uint8_t> buf);

    // Ends the transfer: reads and discards whatever of the payload is still
    // unread, then checks the CRC32 and replies "@epi crc ok" (true) or
    // "@epi err crc mismatch ..." (false). After a timeout, which has been
    // replied to already, returns false and replies nothing.
    bool finish();

private:
    uint32_t _length;
    uint32_t _want_crc;
    uint32_t _crc = 0;
    uint32_t _offset = 0;
    uint32_t _chunk_end;
    TickType_t _chunk_start;
    bool _failed = false;
};
static_assert(idfxx::byte_source<payload_source>);

// The per-panel frame handler: validate the header, receive the payload,
// show the frame. Returns after replying "@epi done ..." (true) or
// "@epi err ..." (false). On false, serve() then drains input.
using frame_handler = bool (*)(const header& h);

// Idle loop, never returns: sends "@epi ready", then scans the byte stream
// for a 4-byte magic, never assuming alignment. "EPI?" is a ping answered
// with "@epi ready". "EPI<digit>" starts a frame header, which is passed to
// on_frame. "@epi ready" is also sent on every return to idle.
[[noreturn]] void serve(frame_handler on_frame);

} // namespace epi
