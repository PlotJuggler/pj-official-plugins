// IXWebSocket backend of RestCall (desktop builds).

#include <ixwebsocket/IXHttpClient.h>

#include <mutex>

#include "cansub_rest.hpp"
#include "cansub_root_ca.hpp"

namespace cansub {

struct RestCall::State {
  std::mutex mutex;
  std::optional<RestResponse> response;
  ix::HttpRequestArgsPtr args;
  // Last: destroyed first, its destructor cancels the request and joins the thread that runs the callback.
  ix::HttpClient client{true};
};

RestCall::RestCall(const std::string& method, const std::string& url, const std::string& body)
    : state_(std::make_shared<State>()) {
  ix::SocketTLSOptions tls;
  tls.caFile = kCansubRootCa;  // the PEM itself, as for the WebSocket
  state_->client.setTLSOptions(tls);
  state_->args = state_->client.createRequest(url, method);
  state_->args->body = body;
  state_->args->connectTimeout = 5;  // Windows resolves .local names in up to about 3 s
  state_->args->transferTimeout = 3;
  state_->args->compress = false;
  if (!body.empty()) {
    state_->args->extraHeaders["Content-Type"] = "application/json";
  }
  State* state = state_.get();
  state_->client.performRequest(state_->args, [state](const ix::HttpResponsePtr& response) {
    std::lock_guard<std::mutex> lock(state->mutex);
    const bool ok = response->errorCode == ix::HttpErrorCode::Ok;
    state->response = RestResponse{ok ? response->statusCode : 0, ok ? response->body : response->errorMsg};
  });
}

RestCall::~RestCall() {
  state_->args->cancel = true;
}

std::optional<RestResponse> RestCall::poll() {
  std::lock_guard<std::mutex> lock(state_->mutex);
  return state_->response;
}

}  // namespace cansub
