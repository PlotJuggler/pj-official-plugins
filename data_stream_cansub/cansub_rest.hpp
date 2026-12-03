#pragma once

// One request to the CANsub's REST API that never blocks the caller: the dialog runs on the browser's main thread
// and the source's poll may not wait either. Backends: cansub_rest_native.cpp (IXWebSocket's HTTP client, verified
// against the CANsub root CA) and cansub_rest_wasm.cpp (the browser's fetch(), verified against the browser's store).

#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace cansub {

/// GET /api/version answers a JSON string, e.g. "05.00" with the quotes.
inline bool apiVersionSupported(std::string_view body) {
  return body.find("\"05.00\"") != std::string_view::npos || body.find("\"05.01\"") != std::string_view::npos;
}

struct RestResponse {
  /// The HTTP status, or 0 when no response arrived (`body` then says why).
  int status = 0;
  std::string body;
};

class RestCall {
 public:
  /// Sends the request; `body`, when not empty, as JSON.
  RestCall(const std::string& method, const std::string& url, const std::string& body = {});
  /// Abandons a request still in flight.
  ~RestCall();
  RestCall(const RestCall&) = delete;
  RestCall& operator=(const RestCall&) = delete;

  /// The response, once it arrived.
  [[nodiscard]] std::optional<RestResponse> poll();

  struct State;

 private:
  std::shared_ptr<State> state_;
};

}  // namespace cansub
