// Browser backend of RestCall (WebAssembly builds with pthreads): fetch() on the main runtime thread, whose event
// loop settles it; a polling worker never returns to its own. The answer reaches the caller through the mutex.

#include <emscripten/em_js.h>
#include <emscripten/proxying.h>
#include <emscripten/threading.h>

#include <cstdlib>
#include <mutex>

#include "cansub_rest.hpp"

EM_JS_DEPS(pj_cansub_rest, "$getWasmTableEntry,$stringToNewUTF8,$UTF8ToString");

using FetchDone = void (*)(void* context, int status, char* text);

EM_JS(void, pj_cansub_fetch, (const char* method, const char* url, const char* body, FetchDone done, void* context), {
  const text = UTF8ToString(body);
  const init = {method : UTF8ToString(method), signal : AbortSignal.timeout(5000)};
  if (text) {
    init.body = text;
    init.headers = {"Content-Type" : "application/json"};
  }
  fetch(UTF8ToString(url), init)
      .then(
          function(response) { return response.text().then(function(answer) { return [ response.status, answer ]; }); })
      .catch(function() { return [ 0, "" ]; })
      .then(function(result) { getWasmTableEntry(done)(context, result[0], stringToNewUTF8(result[1])); });
});

namespace cansub {

struct RestCall::State {
  std::mutex mutex;
  std::optional<RestResponse> response;
  std::string method, url, body;
};

namespace {

using StatePtr = std::shared_ptr<RestCall::State>;

void onFetched(void* context, int status, char* text) {
  const std::unique_ptr<StatePtr> state(static_cast<StatePtr*>(context));
  std::lock_guard<std::mutex> lock((*state)->mutex);
  // Browsers hide why a request failed (DNS, TLS, CORS, local network access).
  (*state)->response = RestResponse{
      status, status != 0 ? std::string(text)
                          : "the browser blocked the request: is the CANsub root certificate installed and local "
                            "network access allowed?"};
  std::free(text);
}

void startFetch(void* context) {
  const auto& state = **static_cast<StatePtr*>(context);
  pj_cansub_fetch(state.method.c_str(), state.url.c_str(), state.body.c_str(), &onFetched, context);
}

}  // namespace

RestCall::RestCall(const std::string& method, const std::string& url, const std::string& body)
    : state_(std::make_shared<State>()) {
  state_->method = method;
  state_->url = url;
  state_->body = body;
  auto* context = new StatePtr(state_);  // owned by onFetched
  if (!emscripten_proxy_async(
          emscripten_proxy_get_system_queue(), emscripten_main_runtime_thread_id(), startFetch, context)) {
    delete context;
    state_->response = RestResponse{0, "could not schedule the request on the browser main thread"};
  }
}

RestCall::~RestCall() = default;

std::optional<RestResponse> RestCall::poll() {
  std::lock_guard<std::mutex> lock(state_->mutex);
  return state_->response;
}

}  // namespace cansub
