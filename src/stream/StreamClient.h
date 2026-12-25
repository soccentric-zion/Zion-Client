#pragma once
// stream/StreamClient.h — bidirectional gRPC stream to the Zion Server.
//
// Lifecycle:
//   StreamClient is constructed with a channel + callbacks.
//   Call connect() to open the stream (blocks until connected or failed).
//   The stream runs on an internal thread.
//   Call send() to enqueue outbound messages.
//   Reconnect is automatic on error — exponential backoff up to 30 s.
//   Call stop() to shut down gracefully.

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <queue>
#include <string>
#include <thread>

// Forward declarations for generated proto types.
// The actual header is included in StreamClient.cc.
namespace grpc {
    class ClientContext;
}

namespace acadia { namespace stream {
    class ClientMessage;
    class ServerMessage;
}}  // namespace acadia::stream

namespace zion::client {

// Callback invoked on every incoming ServerMessage.
using ServerMessageCb = std::function<void(const acadia::stream::ServerMessage&)>;

// Writes one message on the new stream; false once the stream is gone.
using StreamWriteFn = std::function<bool(const acadia::stream::ClientMessage&)>;

// Called on every new stream. What it writes goes out before anything queued.
using ConnectedCb = std::function<void(const StreamWriteFn&)>;

struct StreamClientConfig {
    std::string server_address;
    uint16_t    server_port{50051};
    std::string tls_ca;    // PEM file paths; all empty = plaintext
    std::string tls_cert;
    std::string tls_key;
    std::chrono::seconds max_backoff{30};
};

class StreamClient {
public:
    explicit StreamClient(StreamClientConfig cfg, ServerMessageCb on_message);
    ~StreamClient();

    StreamClient(const StreamClient&)            = delete;
    StreamClient& operator=(const StreamClient&) = delete;

    // Set before start().
    void set_on_connected(ConnectedCb cb) { on_connected_ = std::move(cb); }

    // Start the stream thread. Non-blocking.
    void start();

    // Gracefully stop. Blocks until the stream thread exits.
    void stop();

    // Enqueue a message for sending.  Thread-safe.
    // Returns false if the stream is not connected.
    bool send(acadia::stream::ClientMessage msg);

    bool is_connected() const noexcept;

private:
    void stream_loop();
    void run_stream();

    StreamClientConfig         cfg_;
    ServerMessageCb            on_message_;
    ConnectedCb                on_connected_;
    std::atomic<bool>          running_{false};
    std::atomic<bool>          connected_{false};
    std::thread                thread_;

    std::mutex                 stop_mtx_;
    std::condition_variable    stop_cv_;       // ends the wait between two attempts
    grpc::ClientContext*       ctx_{nullptr};  // of the open call, cancelled by stop()

    std::mutex                             send_queue_mtx_;
    std::queue<acadia::stream::ClientMessage> send_queue_;
};

} // namespace zion::client
