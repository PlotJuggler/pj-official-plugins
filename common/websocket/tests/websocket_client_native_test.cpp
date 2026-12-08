/**
 * @file websocket_client_native_test.cpp
 * @brief The IXWebSocket backend honours the Client contract against a loopback server:
 *  start() returns at once, every outcome arrives as an owned event in the sink, and stop() is
 *  idempotent and drops whatever lands afterwards.
 */

#include <gtest/gtest.h>
#include <ixwebsocket/IXGetFreePort.h>
#include <ixwebsocket/IXNetSystem.h>
#include <ixwebsocket/IXSocketTLSOptions.h>
#include <ixwebsocket/IXWebSocketServer.h>

#include <chrono>
#include <csignal>
#include <filesystem>
#include <fstream>
#include <future>
#include <memory>
#include <optional>
#include <pj_websocket/websocket_client.hpp>
#include <sstream>
#include <string>
#include <thread>

#ifndef _WIN32
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace {

using PJ::WebSocket::Client;
using PJ::WebSocket::clientOptionsError;
using PJ::WebSocket::Event;
using PJ::WebSocket::EventQueue;
using PJ::WebSocket::firstExistingCaFile;
using EventType = Event::Type;
using Clock = std::chrono::steady_clock;

/// Drains `events` until an event satisfying `wanted` arrives, or gives up after five seconds.
template <typename Predicate>
std::optional<Event> waitFor(EventQueue& events, Predicate wanted) {
  const auto deadline = Clock::now() + std::chrono::seconds(5);
  while (Clock::now() < deadline) {
    for (auto& event : events.drain()) {
      if (wanted(event)) {
        return event;
      }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  return std::nullopt;
}

/// Echoes every frame back to its sender.
class EchoServer {
 public:
  EchoServer() : port_(ix::getFreePort()), server_(port_, "127.0.0.1") {
    server_.setOnClientMessageCallback(
        [](std::shared_ptr<ix::ConnectionState>, ix::WebSocket& client, const ix::WebSocketMessagePtr& message) {
          if (message->type == ix::WebSocketMessageType::Message) {
            client.send(message->str, message->binary);
          }
        });
    listening_ = server_.listen().first;
    if (listening_) {
      server_.start();
    }
  }
  ~EchoServer() {
    server_.stop();
  }
  EchoServer(const EchoServer&) = delete;
  EchoServer& operator=(const EchoServer&) = delete;

  [[nodiscard]] bool listening() const {
    return listening_;
  }
  [[nodiscard]] std::string url() const {
    return "ws://127.0.0.1:" + std::to_string(port_) + "/bridge";
  }

 private:
  int port_;
  ix::WebSocketServer server_;
  bool listening_ = false;
};

TEST(WebSocketClientNativeTest, EventsArriveThroughTheSinkAndStopDropsLateOnes) {
  ix::initNetSystem();
  EchoServer server;
  ASSERT_TRUE(server.listening());

  auto events = std::make_shared<EventQueue>();
  Client socket;
  const auto started = Clock::now();
  ASSERT_TRUE(socket.start(server.url(), events));
  EXPECT_LT(Clock::now() - started, std::chrono::seconds(1));

  ASSERT_TRUE(waitFor(*events, [](const Event& event) { return event.type == EventType::kOpen; }));
  EXPECT_TRUE(socket.isOpen());

  socket.sendText(R"({"command":"get_topics"})");
  const auto echo = waitFor(*events, [](const Event& event) { return event.type == EventType::kText; });
  ASSERT_TRUE(echo);
  EXPECT_EQ(echo->payload, R"({"command":"get_topics"})");

  socket.stop();
  socket.stop();
  EXPECT_FALSE(socket.isOpen());
  // Anything the transport delivers after stop() is discarded.
  events->push({EventType::kText, "late"});
  EXPECT_TRUE(events->drain().empty());
}

TEST(WebSocketClientNativeTest, RefusedConnectionArrivesAsAnEvent) {
  ix::initNetSystem();
  const std::string url = "ws://127.0.0.1:" + std::to_string(ix::getFreePort());

  auto events = std::make_shared<EventQueue>();
  Client socket;
  const auto started = Clock::now();
  ASSERT_TRUE(socket.start(url, events));
  EXPECT_LT(Clock::now() - started, std::chrono::seconds(1));

  const auto failure = waitFor(
      *events, [](const Event& event) { return event.type == EventType::kError || event.type == EventType::kClosed; });
  ASSERT_TRUE(failure);
  EXPECT_FALSE(socket.isOpen());
}

TEST(WebSocketClientNativeTest, TlsTrustsTheFirstCaBundleThatExists) {
  const std::filesystem::path dir = ::testing::TempDir();
  const std::string bundle = (dir / "pj_websocket_ca_bundle.pem").string();
  std::ofstream(bundle) << "test";
  const std::string missing = (dir / "pj_websocket_no_such_bundle.pem").string();

  EXPECT_EQ(firstExistingCaFile({missing, bundle}), bundle);
  EXPECT_EQ(firstExistingCaFile({missing}), "SYSTEM");  // IXWebSocket's own default
  std::filesystem::remove(bundle);
}

TEST(WebSocketClientNativeTest, StartRefusesACaThatIsNoPem) {
  // IXWebSocket would read it as a file path.
  auto events = std::make_shared<EventQueue>();
  Client socket;
  EXPECT_FALSE(socket.start("wss://localhost:1", events, {}, {.ca_pem = "/etc/ssl/cert.pem"}));
}

// clientOptionsError() runs on every backend, so it cannot call IXWebSocket; it must still accept
// exactly the ca_pem values IXWebSocket reads as in-memory PEM.
TEST(WebSocketClientNativeTest, ACaIsAcceptedExactlyWhenIxWebSocketReadsItAsPem) {
  for (const std::string ca :
       {"-----BEGIN CERTIFICATE-----\nMIIB\n-----END CERTIFICATE-----\n", "/etc/ssl/cert.pem", "BEGIN CERTIFICATE",
        "SYSTEM"}) {
    ix::SocketTLSOptions tls;
    tls.caFile = ca;
    EXPECT_EQ(clientOptionsError({.ca_pem = ca}).empty(), tls.isUsingInMemoryCAs()) << ca;
  }
}

#ifndef _WIN32
/// Test PKI in tests/data, valid until 2126: test_ca.pem is a private root CA, test_server.pem
/// (key test_server.key) the server certificate it signed, SAN IP 127.0.0.1 and DNS localhost.
/// Made with openssl (prime256v1 keys, -days 36500); no CA key is kept.
std::string testData(const std::string& name) {
  return std::string(PJ_WEBSOCKET_TEST_DATA_DIR) + "/" + name;
}

std::string readFile(const std::string& path) {
  std::ifstream file(path, std::ios::binary);
  std::ostringstream content;
  content << file.rdbuf();
  return content.str();
}

/// A wss:// server on 127.0.0.1 presenting test_server.pem, asking no client certificate, in a
/// child process killed before its connection closes. IXWebSocket 12.0.0 frees mbedTLS's
/// process-wide PSA state on every TLS close, so a server and a client closing at once in one
/// process corrupt the heap.
class TlsServer {
 public:
  TlsServer() : port_(ix::getFreePort()) {
    int ready[2];
    if (pipe(ready) != 0) {
      return;
    }
    pid_ = fork();
    if (pid_ == 0) {
      close(ready[0]);
      ix::WebSocketServer server(port_, "127.0.0.1");
      ix::SocketTLSOptions tls;
      tls.tls = true;
      tls.certFile = testData("test_server.pem");
      tls.keyFile = testData("test_server.key");
      tls.caFile = "NONE";
      server.setTLSOptions(tls);
      server.setOnClientMessageCallback(
          [](const std::shared_ptr<ix::ConnectionState>&, ix::WebSocket&, const ix::WebSocketMessagePtr&) {});
      const char listening = server.listen().first ? 1 : 0;
      if (listening != 0) {
        server.start();
      }
      (void)!write(ready[1], &listening, 1);
      for (;;) {
        pause();
      }
    }
    close(ready[1]);
    char listening = 0;
    listening_ = pid_ > 0 && read(ready[0], &listening, 1) == 1 && listening != 0;
    close(ready[0]);
  }
  ~TlsServer() {
    if (pid_ > 0) {
      kill(pid_, SIGKILL);
      waitpid(pid_, nullptr, 0);
    }
  }
  TlsServer(const TlsServer&) = delete;
  TlsServer& operator=(const TlsServer&) = delete;

  [[nodiscard]] bool listening() const {
    return listening_;
  }
  [[nodiscard]] std::string url(const std::string& scheme) const {
    return scheme + "://127.0.0.1:" + std::to_string(port_);
  }

 private:
  int port_;
  pid_t pid_ = -1;
  bool listening_ = false;
};

/// The first open, close or error of one connection with `ca_pem` to a fresh server, reached
/// through `scheme`.
std::optional<Event> firstOutcome(const std::string& scheme, std::string ca_pem) {
  TlsServer server;
  EXPECT_TRUE(server.listening());
  auto events = std::make_shared<EventQueue>();
  Client socket;
  EXPECT_TRUE(socket.start(server.url(scheme), events, {}, {.ca_pem = std::move(ca_pem)}));
  auto outcome = waitFor(*events, [](const Event& event) {
    return event.type == EventType::kOpen || event.type == EventType::kError || event.type == EventType::kClosed;
  });
  socket.stop();
  return outcome;
}
#endif

TEST(WebSocketClientNativeTest, ACustomRootCaVerifiesAServerItSigned) {
#ifdef _WIN32
  GTEST_SKIP() << "the TLS server runs in a forked process";
#else
  std::signal(SIGPIPE, SIG_IGN);  // mbedTLS writes without MSG_NOSIGNAL; a reset peer would kill the test
  ix::initNetSystem();
  const std::string ca_pem = readFile(testData("test_ca.pem"));

  // Any spelling of the scheme gets the CA: IXWebSocket opens TLS for "WSS://" too.
  for (const std::string scheme : {"wss", "WSS"}) {
    const auto trusted = firstOutcome(scheme, ca_pem);
    ASSERT_TRUE(trusted) << scheme;
    EXPECT_EQ(trusted->type, EventType::kOpen) << scheme << ": " << trusted->payload;
  }

  // Without it, the system store does not know the private root.
  const auto untrusted = firstOutcome("wss", "");
  ASSERT_TRUE(untrusted);
  EXPECT_NE(untrusted->type, EventType::kOpen);
#endif
}

/// The Sec-WebSocket-Protocol header of the upgrade request a Client sends when offering
/// `subprotocols`, as an in-process server sees it.
std::string offeredSubprotocols(std::vector<std::string> subprotocols) {
  ix::initNetSystem();
  const int port = ix::getFreePort();
  ix::WebSocketServer server(port, "127.0.0.1");
  std::promise<std::string> header;
  server.setOnClientMessageCallback(
      [&header](const std::shared_ptr<ix::ConnectionState>&, ix::WebSocket&, const ix::WebSocketMessagePtr& msg) {
        if (msg->type == ix::WebSocketMessageType::Open) {
          const auto it = msg->openInfo.headers.find("Sec-WebSocket-Protocol");
          header.set_value(it == msg->openInfo.headers.end() ? std::string() : it->second);
        }
      });
  if (!server.listen().first) {
    ADD_FAILURE() << "cannot listen on 127.0.0.1:" << port;
    return {};
  }
  server.start();

  auto events = std::make_shared<EventQueue>();
  Client socket;
  EXPECT_TRUE(socket.start("ws://127.0.0.1:" + std::to_string(port), events, std::move(subprotocols)));
  auto received = header.get_future();
  std::string result;
  if (received.wait_for(std::chrono::seconds(5)) == std::future_status::ready) {
    result = received.get();
  } else {
    ADD_FAILURE() << "the server never saw the upgrade request";
  }
  socket.stop();
  server.stop();
  std::erase(result, ' ');  // the list may be joined with or without a space
  return result;
}

// A Foxglove server picks from what the client offers: foxglove_bridge releases built on the
// Foxglove SDK accept only "foxglove.sdk.v1", the ones before it only "foxglove.websocket.v1".
TEST(WebSocketClientNativeTest, OffersTheSubprotocolsInOrder) {
  EXPECT_EQ(offeredSubprotocols({"foxglove.sdk.v1", "foxglove.websocket.v1"}), "foxglove.sdk.v1,foxglove.websocket.v1");
}

TEST(WebSocketClientNativeTest, OffersNoSubprotocolByDefault) {
  EXPECT_EQ(offeredSubprotocols({}), "");
}

}  // namespace
