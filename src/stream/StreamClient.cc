#include "stream/StreamClient.h"

#include "client_service.grpc.pb.h"
#include "client_service.pb.h"

#include <grpcpp/grpcpp.h>
#include <spdlog/spdlog.h>

#include <chrono>
#include <fstream>
#include <iterator>

namespace zion::client {

using namespace acadia::stream;

namespace {

// The contents of a certificate or key file; "" for no file.
bool read_pem(const std::string& path, std::string& pem) {
    if (path.empty()) return true;
    std::ifstream in(path, std::ios::binary);
    pem.assign(std::istreambuf_iterator<char>(in), {});
    if (!pem.empty()) return true;
    spdlog::error("stream: cannot read TLS file {}", path);
    return false;
}

}  // namespace

StreamClient::StreamClient(StreamClientConfig cfg, ServerMessageCb on_message)
    : cfg_(std::move(cfg)), on_message_(std::move(on_message)) {}

StreamClient::~StreamClient() {
    stop();
}

void StreamClient::start() {
    running_.store(true);
    thread_ = std::thread([this]{ stream_loop(); });
}

void StreamClient::stop() {
    {
        std::lock_guard<std::mutex> lk(stop_mtx_);
        running_.store(false);
        // A server that does not answer would keep Finish() and Read() waiting.
        // Results are in the spool and are sent again after the next start.
        if (ctx_) ctx_->TryCancel();
    }
    stop_cv_.notify_all();
    if (thread_.joinable()) thread_.join();
    connected_.store(false);
}

bool StreamClient::is_connected() const noexcept {
    return connected_.load();
}

bool StreamClient::send(ClientMessage msg) {
    std::lock_guard<std::mutex> lk(send_queue_mtx_);
    if (!connected_.load()) return false;
    send_queue_.push(std::move(msg));
    return true;
}

// ---------------------------------------------------------------------------
// Internal
// ---------------------------------------------------------------------------

void StreamClient::stream_loop() {
    std::chrono::seconds backoff{1};
    while (running_.load()) {
        const auto opened = std::chrono::steady_clock::now();
        run_stream();
        if (!running_.load()) break;
        // A session that held for a while was a real one: retry soon again.
        if (std::chrono::steady_clock::now() - opened > std::chrono::seconds(5))
            backoff = std::chrono::seconds(1);
        spdlog::warn("stream: disconnected, retry in {}s", backoff.count());
        {
            std::unique_lock<std::mutex> lk(stop_mtx_);
            if (stop_cv_.wait_for(lk, backoff, [this]{ return !running_.load(); })) break;
        }
        backoff = std::min(backoff * 2, cfg_.max_backoff);
    }
}

void StreamClient::run_stream() {
    const std::string target =
        cfg_.server_address + ":" + std::to_string(cfg_.server_port);

    std::shared_ptr<grpc::ChannelCredentials> creds;
    if (cfg_.tls_ca.empty() && cfg_.tls_cert.empty() && cfg_.tls_key.empty()) {
        creds = grpc::InsecureChannelCredentials();
    } else {
        // Read for every connection, so that new files are picked up.
        grpc::SslCredentialsOptions ssl;
        if (!read_pem(cfg_.tls_ca, ssl.pem_root_certs) ||
            !read_pem(cfg_.tls_cert, ssl.pem_cert_chain) ||
            !read_pem(cfg_.tls_key, ssl.pem_private_key)) {
            return;
        }
        creds = grpc::SslCredentials(ssl);
    }

    // With keepalive on, gRPC also has TCP drop a connection whose data is not
    // acknowledged within the timeout.  That, with the state reports, is what
    // finds a silent loss.  The pings themselves are 5 minutes apart: a server
    // with gRPC's default policy closes a stream that pings more often.
    grpc::ChannelArguments args;
    args.SetInt(GRPC_ARG_KEEPALIVE_TIME_MS, 5 * 60 * 1000);
    args.SetInt(GRPC_ARG_KEEPALIVE_TIMEOUT_MS, 10 * 1000);
    auto channel = grpc::CreateCustomChannel(target, creds, args);
    auto stub    = ClientService::NewStub(channel);

    // A call can be started on a channel that reaches nobody, so wait for the
    // server to answer first. Short waits keep stop() quick.
    for (auto state = channel->GetState(true); state != GRPC_CHANNEL_READY;
         state = channel->GetState(true)) {
        if (!running_.load()) return;
        if (state == GRPC_CHANNEL_TRANSIENT_FAILURE) {
            spdlog::warn("stream: cannot reach {}", target);
            return;
        }
        channel->WaitForStateChange(
            state, std::chrono::system_clock::now() + std::chrono::milliseconds(100));
    }

    grpc::ClientContext ctx;
    {
        std::lock_guard<std::mutex> lk(stop_mtx_);
        if (!running_.load()) return;
        ctx_ = &ctx;
    }
    // Declared after ctx, so it runs first: stop() never sees a dead context.
    struct Forget {
        StreamClient& c;
        ~Forget() { std::lock_guard<std::mutex> lk(c.stop_mtx_); c.ctx_ = nullptr; }
    } forget{*this};
    auto stream = stub->Connect(&ctx);

    if (!stream) {
        spdlog::error("stream: failed to open bidi stream to {}", target);
        return;
    }

    connected_.store(true);
    spdlog::info("stream: connected to {}", target);

    // Reader thread. The read side is the first to know that the server is gone.
    std::atomic<bool> read_ended{false};
    std::thread reader([&]{
        ServerMessage msg;
        while (stream->Read(&msg)) {
            try {
                on_message_(msg);
            } catch (const std::exception& e) {
                spdlog::error("stream: on_message exception: {}", e.what());
            }
        }
        read_ended.store(true);
    });

    if (on_connected_) {
        on_connected_([&](const ClientMessage& m) { return stream->Write(m); });
    }

    // Writer loop — drain send_queue at ~100 Hz
    while (running_.load() && !read_ended.load()) {
        std::vector<ClientMessage> batch;
        {
            std::lock_guard<std::mutex> lk(send_queue_mtx_);
            while (!send_queue_.empty()) {
                batch.push_back(std::move(send_queue_.front()));
                send_queue_.pop();
            }
        }
        for (auto& m : batch) {
            if (!stream->Write(m)) {
                spdlog::warn("stream: Write failed");
                goto done;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
done:
    {
        // What is still queued belongs to this stream. Results and logs are in
        // the spool and are sent again on the next one.
        std::lock_guard<std::mutex> lk(send_queue_mtx_);
        connected_.store(false);
        send_queue_ = {};
    }
    stream->WritesDone();
    reader.join();
    auto status = stream->Finish();
    if (!status.ok()) {
        spdlog::warn("stream: finished with error {}: {}",
                     static_cast<int>(status.error_code()),
                     status.error_message());
    }
}

} // namespace zion::client
