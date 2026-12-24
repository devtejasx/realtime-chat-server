#pragma once

#include <crow/websocket.h>

#include <algorithm>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace rtc::testing {

// A WebSocket connection that records what it is sent instead of writing to a
// socket, so a test can assert on the frames a client would have received.
class RecordingConnection final : public crow::websocket::connection {
  public:
    void send_binary(std::string) override {}
    void send_text(std::string msg) override { frames_.push_back(nlohmann::json::parse(msg)); }
    void send_ping(std::string) override {}
    void send_pong(std::string) override {}
    void close(std::string const&) override {}
    std::string get_remote_ip() override { return "127.0.0.1"; }

    // Number of (protocol v1) frames received for an event type.
    [[nodiscard]] std::size_t count(std::string_view type) const {
        return static_cast<std::size_t>(std::count_if(
            frames_.begin(), frames_.end(), [&](const auto& f) { return f.at("type") == type; }));
    }

  private:
    std::vector<nlohmann::json> frames_;
};

}  // namespace rtc::testing
