#pragma once
// A ClientService server for the tests: it records what the client sends.

#include "client_service.grpc.pb.h"

#include <grpcpp/grpcpp.h>

#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

class FakeServer final : public acadia::stream::ClientService::Service {
public:
    explicit FakeServer(std::shared_ptr<grpc::ServerCredentials> creds =
                            grpc::InsecureServerCredentials())
        : creds_(std::move(creds)) {
        start();
    }
    ~FakeServer() override { stop(); }

    int port() const { return port_; }

    // (Re)start on the same port as before.
    void start() {
        grpc::ServerBuilder b;
        int bound = 0;
        b.AddListeningPort("127.0.0.1:" + std::to_string(port_),
                           creds_, &bound);
        b.RegisterService(this);
        server_ = b.BuildAndStart();
        port_ = bound;
    }

    // Drop every open stream and stop listening.
    void stop() {
        if (!server_) return;
        server_->Shutdown(std::chrono::system_clock::now());
        server_.reset();
    }

    void send(const acadia::stream::ServerMessage& msg) {
        std::lock_guard<std::mutex> lk(mtx_);
        if (stream_) stream_->Write(msg);
    }

    std::vector<acadia::stream::ClientMessage> received() {
        std::lock_guard<std::mutex> lk(mtx_);
        return received_;
    }

    // Waits until the received messages satisfy `done`.
    bool wait(const std::function<bool(const std::vector<acadia::stream::ClientMessage>&)>& done,
              std::chrono::milliseconds limit = std::chrono::seconds(10)) {
        std::unique_lock<std::mutex> lk(mtx_);
        return cv_.wait_for(lk, limit, [&] { return done(received_); });
    }

    void clear() {
        std::lock_guard<std::mutex> lk(mtx_);
        received_.clear();
    }

    grpc::Status Connect(grpc::ServerContext*,
                         grpc::ServerReaderWriter<acadia::stream::ServerMessage,
                                                  acadia::stream::ClientMessage>* stream) override {
        { std::lock_guard<std::mutex> lk(mtx_); stream_ = stream; }
        acadia::stream::ClientMessage msg;
        while (stream->Read(&msg)) {
            std::lock_guard<std::mutex> lk(mtx_);
            received_.push_back(msg);
            cv_.notify_all();
        }
        std::lock_guard<std::mutex> lk(mtx_);
        if (stream_ == stream) stream_ = nullptr;
        return grpc::Status::OK;
    }

private:
    std::shared_ptr<grpc::ServerCredentials> creds_;
    std::unique_ptr<grpc::Server> server_;
    int port_ = 0;
    std::mutex mtx_;
    std::condition_variable cv_;
    std::vector<acadia::stream::ClientMessage> received_;
    grpc::ServerReaderWriter<acadia::stream::ServerMessage,
                             acadia::stream::ClientMessage>* stream_ = nullptr;
};
