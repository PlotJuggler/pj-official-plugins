/**
 * @file cansub_source_test.cpp
 * @brief CansubSource against the fake transport (common/websocket/testing), a fake REST API and an
 *  in-memory write host: the PHY settings put before each dial, a busy channel, the dialled URL and CA,
 *  raw and DBC-decoded topics (J1939 by PGN), device clocks within 5 s of the PC clock used as is and
 *  others anchored to host time, reconnection after a loss, a failed first connection, a channel taken
 *  over by a newer stream and streams on two channels, and the dialog's host check, bit-rate preselection
 *  from the device and config, and a held channel's bit rate left to the stream OK starts.
 *
 * The plugin translation unit is included so its anonymous-namespace classes are reachable.
 */

#include "../cansub_source.cpp"  // NOLINT(bugprone-suspicious-include)

#include <gtest/gtest.h>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <nlohmann/json.hpp>
#include <pj_websocket/testing/fake_websocket_client.hpp>
#include <string>
#include <test_support/bind_scoped_registry.hpp>
#include <test_support/recording_runtime_host.hpp>
#include <thread>
#include <vector>

#include "cansub_wire.hpp"

namespace {

/// The CANsub's REST API: answers each request at once and records it as "<method> <path>".
struct FakeRest {
  int status = 200;  ///< of every answer; 0: not reachable
  std::string version = R"("05.00")";
  std::string channel_state = "stopped";
  int put_status = 200;
  std::string phy = R"({"listen_only":false,"timing":{"brp":4,"seg1":63,"seg2":16,"sjw":16},)"
                    R"("timing_data":{"brp":4,"seg1":15,"seg2":4,"sjw":4}})";  // 250k/1M at 80 %
  std::vector<std::string> requests;
  std::string put_body;
  bool hold = false;  ///< answers wait until it is cleared, as a slow network
};

FakeRest& fakeRest() {
  static FakeRest rest;
  return rest;
}

}  // namespace

struct cansub::RestCall::State {
  RestResponse response;
};

cansub::RestCall::RestCall(const std::string& method, const std::string& url, const std::string& body)
    : state_(std::make_shared<State>()) {
  auto& rest = fakeRest();
  const std::string path = url.substr(url.find("/api/"));
  rest.requests.push_back(method + " " + path);
  if (method == "PUT") {
    rest.put_body = body;
  }
  const std::string answer = path == "/api/version"   ? rest.version
                             : path.ends_with("/phy") ? rest.phy
                                                      : R"({"state":")" + rest.channel_state + "\"}";
  state_->response = {method == "PUT" && rest.status == 200 ? rest.put_status : rest.status, answer};
}

cansub::RestCall::~RestCall() = default;

std::optional<cansub::RestResponse> cansub::RestCall::poll() {
  if (fakeRest().hold) {
    return std::nullopt;
  }
  return state_->response;
}

namespace {

using cansub_test::hdlc;
using cansub_test::Message;
using PJ::WebSocket::testing::FakeSocket;
using PJ::WebSocket::testing::fakeSockets;

/// One appended record: its time and its fields as numbers (text fields are skipped).
struct Record {
  std::int64_t timestamp_ns = 0;
  std::map<std::string, double> fields;
};

/// Records what the source writes: topic name -> records, in order.
class RecordingWriteHost {
 public:
  RecordingWriteHost() {
    vtable_.abi_version = PJ_PLUGIN_DATA_API_VERSION;
    vtable_.struct_size = sizeof(vtable_);
    vtable_.ensure_topic = &ensureTopic;
    vtable_.ensure_field = &ensureField;
    vtable_.append_record = &appendRecord;
  }

  [[nodiscard]] PJ_source_write_host_t raw() {
    return {this, &vtable_};
  }

  std::map<std::string, std::vector<Record>> topics;

 private:
  static RecordingWriteHost& self(void* ctx) {
    return *static_cast<RecordingWriteHost*>(ctx);
  }
  static bool ensureTopic(void* ctx, PJ_string_view_t name, PJ_topic_handle_t* out, PJ_error_t*) noexcept {
    auto& host = self(ctx);
    const std::string topic = toolbox_testing::toString(name);
    for (std::size_t i = 0; i < host.names_.size(); ++i) {
      if (host.names_[i] == topic) {
        *out = PJ_topic_handle_t{static_cast<std::uint32_t>(i)};
        return true;
      }
    }
    host.names_.push_back(topic);
    host.topics[topic];
    *out = PJ_topic_handle_t{static_cast<std::uint32_t>(host.names_.size() - 1)};
    return true;
  }
  static bool ensureField(
      void*, PJ_topic_handle_t topic, PJ_string_view_t, PJ_primitive_type_t, PJ_field_handle_t* out,
      PJ_error_t*) noexcept {
    *out = PJ_field_handle_t{topic, 0};
    return true;
  }
  static bool appendRecord(
      void* ctx, PJ_topic_handle_t topic, int64_t timestamp_ns, const PJ_named_field_value_t* fields, uint64_t count,
      PJ_error_t*) noexcept {
    auto& host = self(ctx);
    Record record{timestamp_ns, {}};
    for (uint64_t i = 0; i < count; ++i) {
      const auto& value = fields[i].value;
      double number = 0.0;
      if (value.type == PJ_PRIMITIVE_TYPE_FLOAT64) {
        number = value.data.as_float64;
      } else if (value.type == PJ_PRIMITIVE_TYPE_INT64) {
        number = static_cast<double>(value.data.as_int64);
      } else {
        continue;
      }
      record.fields[toolbox_testing::toString(fields[i].name)] = number;
    }
    host.topics[host.names_[topic.id]].push_back(std::move(record));
    return true;
  }

  PJ_source_write_host_vtable_t vtable_{};
  std::vector<std::string> names_;
};

CansubConnectionOptions testOptions() {
  return {.connect = std::chrono::milliseconds(200), .reconnect = std::chrono::milliseconds(20)};
}

/// One CansubSource bound to recording hosts.
struct SourceFixture {
  explicit SourceFixture(CansubConnectionOptions options = testOptions()) : runtime(true), source(options) {
    fakeSockets().clear();
    fakeRest() = {};
    registry.builder.registerService<PJ::sdk::SourceWriteHostService>(write.raw());
    registry.builder.registerService<PJ::sdk::DataSourceRuntimeHostService>(runtime.raw());
    EXPECT_TRUE(source.bind(registry.registry()));
    registry.close();
  }

  /// Configures, starts and opens the stream; returns its socket.
  FakeSocket& startOpen(nlohmann::json config) {
    EXPECT_TRUE(source.loadConfig(config.dump()));
    EXPECT_TRUE(source.start());
    EXPECT_EQ(fakeSockets().size(), 1U);
    auto& socket = *fakeSockets().back();
    socket.acceptConnection();
    EXPECT_TRUE(source.poll());
    return socket;
  }

  RecordingWriteHost write;
  toolbox_testing::RecordingRuntimeHost runtime;
  toolbox_testing::BindScopedRegistry registry;
  CansubSource source;
};

/// A synthetic J1939 DBC: one message, PGN 0xFEF1 from source 0x00, a 16-bit signal in bytes 1-2.
std::string writeTestDbc() {
  const auto path = std::filesystem::path(::testing::TempDir()) / "cansub_source_test.dbc";
  std::ofstream(path) << "VERSION \"1.0.0\"\n\nNS_ :\n\nBS_:\n\nBU_: ECU\n\n"
                         "BO_ 2566844672 VehicleData: 8 ECU\n"
                         " SG_ Speed : 8|16@1+ (0.5,0) [0|32767] \"km/h\" ECU\n";
  return path.string();
}

TEST(CansubSourceTest, PutsThePhySettingsBeforeDialling) {
  SourceFixture fixture;
  fixture.startOpen({{"host", "1c7cdf7e-eth.local"}, {"nominal_bitrate", 250000}, {"listen_only", true}});
  EXPECT_EQ(
      fakeRest().requests, (std::vector<std::string>{"GET /api/version", "GET /api/can/1", "PUT /api/can/1/phy"}));
  EXPECT_EQ(fakeRest().put_body, cansub::phyJson({250000, 1000000, 8000, true}));
  fixture.source.stop();
}

TEST(CansubSourceTest, ABusyChannelIsTriedAgainUntilFree) {
  SourceFixture fixture;
  fakeRest().channel_state = "started";
  ASSERT_TRUE(fixture.source.loadConfig(R"({"host":"1c7cdf7e-eth.local"})"));
  ASSERT_TRUE(fixture.source.start());
  EXPECT_TRUE(fixture.runtime.reported("CAN1 is in use by another client"));
  fakeRest().channel_state = "stopped";
  fakeRest().put_status = 500;  // a client took the channel in between
  std::this_thread::sleep_for(std::chrono::milliseconds(30));
  ASSERT_TRUE(fixture.source.poll());
  EXPECT_TRUE(fakeSockets().empty());
  fakeRest().put_status = 200;
  std::this_thread::sleep_for(std::chrono::milliseconds(30));
  ASSERT_TRUE(fixture.source.poll());
  EXPECT_EQ(fakeSockets().size(), 1U);
  EXPECT_EQ(fixture.runtime.countReported("in use"), 1);
  fixture.source.stop();
}

TEST(CansubSourceTest, RestFailuresStopTheStream) {
  const std::vector<std::pair<std::function<void(FakeRest&)>, std::string>> cases = {
      {[](FakeRest& rest) { rest.status = 0; }, "CANsub not reachable at 1c7cdf7e-eth.local"},
      {[](FakeRest& rest) { rest.status = 404; }, "CAN1 not found"},
      {[](FakeRest& rest) { rest.version = R"("04.00")"; }, R"(CANsub API "04.00" is not supported)"},
      {[](FakeRest& rest) { rest.put_status = 400; }, "refused the bit rate (HTTP 400)"},
  };
  for (const auto& [setup, message] : cases) {
    SourceFixture fixture;
    setup(fakeRest());
    ASSERT_TRUE(fixture.source.loadConfig(R"({"host":"1c7cdf7e-eth.local"})"));
    const auto started = fixture.source.start();
    ASSERT_FALSE(started) << message;
    EXPECT_NE(started.error().find(message), std::string::npos) << started.error();
    EXPECT_TRUE(fakeSockets().empty());
  }
}

TEST(CansubSourceTest, DialsTheChannelWithTheCansubRootCa) {
  SourceFixture fixture;
  ASSERT_TRUE(fixture.source.loadConfig(R"({"host":"1c7cdf7e-eth.local","channel":2})"));
  ASSERT_TRUE(fixture.source.start());
  ASSERT_EQ(fakeSockets().size(), 1U);
  EXPECT_EQ(fakeSockets().back()->url, "wss://1c7cdf7e-eth.local/api/can/2/ws");
  EXPECT_NE(fakeSockets().back()->options.ca_pem.find("-----BEGIN CERTIFICATE-----"), std::string::npos);
  fixture.source.stop();
}

TEST(CansubSourceTest, AnIpAddressIsRefused) {
  SourceFixture fixture;
  ASSERT_TRUE(fixture.source.loadConfig(R"({"host":"192.168.1.57"})"));
  const auto started = fixture.source.start();
  ASSERT_FALSE(started);
  EXPECT_NE(started.error().find("host name"), std::string::npos);
  EXPECT_TRUE(fakeSockets().empty());
}

TEST(CansubSourceTest, AnUnsetDeviceClockIsAnchoredToHostTimeKeepingTheSpacing) {
  SourceFixture fixture;
  auto& socket = fixture.startOpen({{"host", "1c7cdf7e-eth.local"}});
  const auto before =
      std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
  socket.deliverBinary(hdlc(Message{.timestamp_us = 10'000, .id = 0x123, .data = {0x11, 0x22}}));
  socket.deliverBinary(hdlc(Message{.timestamp_us = 12'500, .id = 0x123, .data = {0x33, 0x44}}));
  ASSERT_TRUE(fixture.source.poll());

  const auto& records = fixture.write.topics["CAN/ch1/0x123"];
  ASSERT_EQ(records.size(), 2U);
  EXPECT_EQ(records[0].fields.at("byte0"), 0x11);
  EXPECT_EQ(records[1].fields.at("byte1"), 0x44);
  EXPECT_EQ(records[1].timestamp_ns - records[0].timestamp_ns, 2'500'000);
  EXPECT_GE(records[0].timestamp_ns, before);
  EXPECT_LT(records[0].timestamp_ns - before, 10'000'000'000);
  fixture.source.stop();
}

std::int64_t nowNs() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::system_clock::now().time_since_epoch())
      .count();
}

/// Device time (us since the device's 2025-01-01 base) of a clock set to the PC clock plus `offset`.
std::uint64_t setClockUs(std::chrono::nanoseconds offset = {}) {
  return static_cast<std::uint64_t>((nowNs() + offset.count()) / 1000) - cansub_test::kTimeBaseUs;
}

TEST(CansubSourceTest, ASetDeviceClockIsUsedAsIs) {
  SourceFixture fixture;
  auto& socket = fixture.startOpen({{"host", "1c7cdf7e-eth.local"}});
  // Within webCAN's 5 s of the PC clock (e.g. PTP-synced): the device's time, not the PC's.
  const std::uint64_t device_us = setClockUs(std::chrono::seconds(-3));
  socket.deliverBinary(hdlc(Message{.timestamp_us = device_us, .id = 0x123, .data = {1}}));
  socket.deliverBinary(hdlc(Message{.timestamp_us = device_us + 2'500, .id = 0x123, .data = {2}}));
  ASSERT_TRUE(fixture.source.poll());

  const auto& records = fixture.write.topics["CAN/ch1/0x123"];
  ASSERT_EQ(records.size(), 2U);
  const auto absolute_ns = static_cast<std::int64_t>(cansub_test::kTimeBaseUs + device_us) * 1000;
  EXPECT_EQ(records[0].timestamp_ns, absolute_ns);
  EXPECT_EQ(records[1].timestamp_ns, absolute_ns + 2'500'000);
  fixture.source.stop();
}

TEST(CansubSourceTest, AClockMoreThan5sOffThePcClockIsAnchored) {
  SourceFixture fixture;
  auto& socket = fixture.startOpen({{"host", "1c7cdf7e-eth.local"}});
  const std::uint64_t device_us = setClockUs(std::chrono::seconds(30));
  socket.deliverBinary(hdlc(Message{.timestamp_us = device_us, .id = 0x123, .data = {1}}));
  socket.deliverBinary(hdlc(Message{.timestamp_us = device_us + 2'500, .id = 0x123, .data = {2}}));
  ASSERT_TRUE(fixture.source.poll());

  const auto& records = fixture.write.topics["CAN/ch1/0x123"];
  ASSERT_EQ(records.size(), 2U);
  EXPECT_LT(std::llabs(nowNs() - records[0].timestamp_ns), 2'000'000'000);
  EXPECT_EQ(records[1].timestamp_ns - records[0].timestamp_ns, 2'500'000);
  fixture.source.stop();
}

TEST(CansubSourceTest, AClockSetMidStreamIsUsedFromThenOn) {
  SourceFixture fixture;
  auto& socket = fixture.startOpen({{"host", "1c7cdf7e-eth.local"}});
  socket.deliverBinary(hdlc(Message{.timestamp_us = 5'000'000, .id = 0x10, .data = {1}}));
  const std::uint64_t device_us = setClockUs();  // PTP locked: the clock stepped to real time
  socket.deliverBinary(hdlc(Message{.timestamp_us = device_us, .id = 0x10, .data = {2}}));
  ASSERT_TRUE(fixture.source.poll());

  const auto& records = fixture.write.topics["CAN/ch1/0x10"];
  ASSERT_EQ(records.size(), 2U);
  EXPECT_LT(nowNs() - records[0].timestamp_ns, 10'000'000'000);
  EXPECT_EQ(records[1].timestamp_ns, static_cast<std::int64_t>(cansub_test::kTimeBaseUs + device_us) * 1000);
  fixture.source.stop();
}

TEST(CansubSourceTest, J1939FramesDecodeByPgnAndUndecodedIdsStayRaw) {
  SourceFixture fixture;
  auto& socket = fixture.startOpen(
      {{"host", "1c7cdf7e-eth.local"}, {"dbc", writeTestDbc()}, {"protocol", "j1939"}, {"raw_frames", true}});
  // Same PGN from source 0x21 at another priority; 100 km/h is raw 200 (0x00C8).
  socket.deliverBinary(
      hdlc(Message{.timestamp_us = 1, .id = 0x18FEF121, .extended = true, .data = {0, 0xC8, 0x00, 0, 0, 0, 0, 0}}));
  socket.deliverBinary(hdlc(Message{.timestamp_us = 2, .id = 0x7FF, .data = {9}}));
  ASSERT_TRUE(fixture.source.poll());

  const auto& decoded = fixture.write.topics["CAN/ch1/VehicleData/0x21"];
  ASSERT_EQ(decoded.size(), 1U);
  EXPECT_DOUBLE_EQ(decoded[0].fields.at("Speed"), 100.0);
  ASSERT_EQ(fixture.write.topics["CAN/ch1/0x7FF"].size(), 1U);
  fixture.source.stop();
}

TEST(CansubSourceTest, WithoutRawFramesOnlyDecodedTopicsAreWritten) {
  SourceFixture fixture;
  auto& socket = fixture.startOpen(
      {{"host", "1c7cdf7e-eth.local"}, {"dbc", writeTestDbc()}, {"protocol", "j1939"}, {"raw_frames", false}});
  socket.deliverBinary(hdlc(Message{.timestamp_us = 2, .id = 0x7FF, .data = {9}}));
  ASSERT_TRUE(fixture.source.poll());
  EXPECT_TRUE(fixture.write.topics.empty());
  fixture.source.stop();
}

TEST(CansubSourceTest, AMissingDbcStreamsRawFramesWithAWarning) {
  SourceFixture fixture;
  auto& socket =
      fixture.startOpen({{"host", "1c7cdf7e-eth.local"}, {"dbc", "no_such_file.dbc"}, {"raw_frames", false}});
  socket.deliverBinary(hdlc(Message{.timestamp_us = 2, .id = 0x10, .data = {1}}));
  ASSERT_TRUE(fixture.source.poll());
  EXPECT_TRUE(fixture.runtime.reported("streaming raw frames only"));
  EXPECT_EQ(fixture.write.topics["CAN/ch1/0x10"].size(), 1U);
  fixture.source.stop();
}

TEST(CansubSourceTest, ErrorFramesAreNotPlotted) {
  SourceFixture fixture;
  auto& socket = fixture.startOpen({{"host", "1c7cdf7e-eth.local"}});
  socket.deliverBinary(hdlc(cansub_test::encodeError(1, 1)));
  socket.deliverBinary(hdlc(cansub_test::encodeError(2, 1)));
  ASSERT_TRUE(fixture.source.poll());
  EXPECT_TRUE(fixture.write.topics.empty());
  fixture.source.stop();
}

TEST(CansubSourceTest, ALostStreamIsRedialledAndContinues) {
  SourceFixture fixture;
  auto& first = fixture.startOpen({{"host", "1c7cdf7e-eth.local"}});
  first.closeFromServer("gone");
  fakeRest().requests.clear();
  ASSERT_TRUE(fixture.source.poll());
  EXPECT_TRUE(fixture.runtime.reported("connection lost"));

  std::this_thread::sleep_for(std::chrono::milliseconds(30));
  ASSERT_TRUE(fixture.source.poll());
  ASSERT_EQ(fakeSockets().size(), 2U);
  auto& second = *fakeSockets().back();
  EXPECT_EQ(second.url, first.url);
  second.acceptConnection();
  second.deliverBinary(hdlc(Message{.timestamp_us = 1, .id = 0x55, .data = {1}}));
  ASSERT_TRUE(fixture.source.poll());
  EXPECT_EQ(fixture.write.topics["CAN/ch1/0x55"].size(), 1U);
  EXPECT_EQ(fakeRest().requests.back(), "PUT /api/can/1/phy");  // a restarted CANsub has lost it
  EXPECT_TRUE(fixture.runtime.reported("Reconnected to CANsub"));
  fixture.source.stop();
}

TEST(CansubSourceTest, AFailedFirstConnectionStopsTheStream) {
  SourceFixture fixture;
  ASSERT_TRUE(fixture.source.loadConfig(R"({"host":"1c7cdf7e-eth.local"})"));
  ASSERT_TRUE(fixture.source.start());
  fakeSockets().back()->closeFromServer("refused");
  const auto polled = fixture.source.poll();
  ASSERT_FALSE(polled);
  EXPECT_NE(polled.error().find("failed to connect to CANsub"), std::string::npos);
  fixture.source.stop();
}

TEST(CansubSourceTest, ANewStreamOnTheChannelTakesItOverOnceTheOldOneClosedIt) {
  SourceFixture old_stream;
  SourceFixture new_stream;
  auto& old_socket = old_stream.startOpen({{"host", "1c7cdf7e-eth.local"}});
  fakeRest().requests.clear();
  ASSERT_TRUE(new_stream.source.loadConfig(R"({"host":"1c7cdf7e-eth.local","nominal_bitrate":500000})"));
  ASSERT_TRUE(new_stream.source.start());
  ASSERT_TRUE(new_stream.source.poll());
  EXPECT_TRUE(fakeRest().requests.empty());  // the CANsub would refuse the PHY while the channel is open

  ASSERT_TRUE(old_stream.source.poll());
  EXPECT_TRUE(old_socket.stopped);
  EXPECT_TRUE(old_stream.runtime.reported("CAN1 was taken over by a new CANsub stream"));
  ASSERT_TRUE(new_stream.source.poll());
  EXPECT_TRUE(fakeRest().requests.empty());  // the CANsub needs a moment after a close
  std::this_thread::sleep_for(std::chrono::milliseconds(30));
  ASSERT_TRUE(new_stream.source.poll());
  EXPECT_EQ(fakeRest().requests.back(), "PUT /api/can/1/phy");
  EXPECT_EQ(fakeRest().put_body, cansub::phyJson({500000, 1000000, 8000}));
  ASSERT_EQ(fakeSockets().size(), 2U);
  fakeSockets().back()->acceptConnection();
  ASSERT_TRUE(new_stream.source.poll());
  EXPECT_FALSE(new_stream.runtime.reported("taken over"));
  old_stream.source.stop();
  new_stream.source.stop();
}

TEST(CansubSourceTest, StreamsOnTwoChannelsRunSideBySide) {
  SourceFixture can1;
  SourceFixture can2;
  ASSERT_TRUE(can1.source.loadConfig(R"({"host":"1c7cdf7e-eth.local","channel":1})"));
  ASSERT_TRUE(can2.source.loadConfig(R"({"host":"1c7cdf7e-eth.local","channel":2})"));
  ASSERT_TRUE(can1.source.start());
  ASSERT_TRUE(can2.source.start());
  ASSERT_EQ(fakeSockets().size(), 1U);  // one TLS handshake at a time
  fakeSockets().front()->acceptConnection();
  ASSERT_TRUE(can1.source.poll());
  ASSERT_TRUE(can2.source.poll());
  ASSERT_EQ(fakeSockets().size(), 2U);
  fakeSockets().back()->acceptConnection();
  for (const auto& socket : fakeSockets()) {
    socket->deliverBinary(hdlc(Message{.timestamp_us = 1, .id = 0x10, .data = {1}}));
  }
  ASSERT_TRUE(can1.source.poll());
  ASSERT_TRUE(can2.source.poll());
  EXPECT_EQ(can1.write.topics["CAN/ch1/0x10"].size(), 1U);
  EXPECT_EQ(can2.write.topics["CAN/ch2/0x10"].size(), 1U);
  EXPECT_FALSE(fakeSockets().front()->stopped);
  can1.source.stop();
  can2.source.stop();
}

TEST(CansubDialogTest, OkNeedsAHostName) {
  cansub::CansubDialog dialog;
  auto ok_enabled = [&dialog] {
    return nlohmann::json::parse(dialog.widget_data()).at("buttonBox").at("ok_enabled").get<bool>();
  };
  // The host hint is the .ui's static text: typing changes only whether OK is enabled.
  const auto hint_untouched = [&dialog] {
    return !nlohmann::json::parse(dialog.widget_data()).contains("labelStatus");
  };
  EXPECT_FALSE(ok_enabled());
  ASSERT_TRUE(dialog.onTextChanged("lineEditHost", " 1c7cdf7e-usb.local "));
  EXPECT_TRUE(ok_enabled());
  EXPECT_TRUE(hint_untouched());
  EXPECT_EQ(dialog.url(), "wss://1c7cdf7e-usb.local/api/can/1/ws");
  ASSERT_TRUE(dialog.onTextChanged("lineEditHost", "192.168.1.57"));
  EXPECT_FALSE(ok_enabled());
  EXPECT_TRUE(hint_untouched());
}

TEST(CansubDialogTest, PastedUrlBecomesHostName) {
  cansub::CansubDialog dialog;
  for (const char* typed :
       {"https://1c7cdf7e-eth.local/", " wss://1c7cdf7e-eth.local:443/api/can/1/ws ", "1c7cdf7e-eth.local.",
        "http://user@1c7cdf7e-eth.local?x#y"}) {
    ASSERT_TRUE(dialog.onTextChanged("lineEditHost", typed));
    EXPECT_EQ(dialog.host(), "1c7cdf7e-eth.local") << typed;
    EXPECT_EQ(dialog.url(), "wss://1c7cdf7e-eth.local/api/can/1/ws") << typed;
  }
}

TEST(CansubDialogTest, ConfigRoundTrips) {
  cansub::CansubDialog dialog;
  ASSERT_TRUE(dialog.onTextChanged("lineEditHost", "1c7cdf7e-eth.local"));
  ASSERT_TRUE(dialog.onIndexChanged("comboChannel", 1));
  ASSERT_TRUE(dialog.onFileSelected("buttonDbc", "/data/vehicle.dbc"));
  ASSERT_TRUE(dialog.onIndexChanged("comboProtocol", 2));
  ASSERT_TRUE(dialog.onToggled("checkRawFrames", false));

  cansub::CansubDialog loaded;
  ASSERT_TRUE(loaded.loadConfig(dialog.saveConfig()));
  EXPECT_EQ(loaded.url(), "wss://1c7cdf7e-eth.local/api/can/2/ws");
  EXPECT_EQ(loaded.dbcPath(), "/data/vehicle.dbc");
  EXPECT_EQ(loaded.protocol(), pj_can_dbc::CanProtocol::kNmea2000);
  EXPECT_FALSE(loaded.rawFrames());
  EXPECT_FALSE(loaded.loadConfig("[1]"));
}

/// Ticks the dialog until its device read completes.
void readDevice(cansub::CansubDialog& dialog) {
  for (int i = 0; i < 5 && !dialog.onTick(); ++i) {}
}

std::string phyStatus(cansub::CansubDialog& dialog) {
  return nlohmann::json::parse(dialog.widget_data()).at("labelPhy").dump();
}

TEST(CansubDialogTest, BitRateRoundTripsAndOldConfigsGetTheDefaults) {
  cansub::CansubDialog dialog;
  ASSERT_TRUE(dialog.loadConfig(R"({"host":"1c7cdf7e-eth.local"})"));
  EXPECT_EQ(dialog.phy(), cansub::PhySelection{});
  ASSERT_TRUE(dialog.onIndexChanged("comboNominal", 6));  // 250 kbit/s
  ASSERT_TRUE(dialog.onToggled("checkListenOnly", true));
  EXPECT_EQ(dialog.phy(), (cansub::PhySelection{250000, 1000000, 8000, true}));
  EXPECT_NE(
      nlohmann::json::parse(dialog.widget_data()).at("comboNominal").dump().find("250 kbit/s"), std::string::npos);

  cansub::CansubDialog loaded;
  ASSERT_TRUE(loaded.loadConfig(dialog.saveConfig()));
  EXPECT_EQ(loaded.phy(), dialog.phy());
}

TEST(CansubDialogTest, TheDeviceBitRateIsPreselectedUnlessPicked) {
  fakeRest() = {};
  cansub::CansubDialog dialog;
  ASSERT_TRUE(dialog.loadConfig(R"({"host":"1c7cdf7e-eth.local","channel":2})"));
  readDevice(dialog);
  EXPECT_EQ(fakeRest().requests, (std::vector<std::string>{"GET /api/version", "GET /api/can/2/phy"}));
  EXPECT_EQ(dialog.phy(), (cansub::PhySelection{250000, 1000000, 8000}));
  EXPECT_NE(phyStatus(dialog).find("Read from device: 250 kbit/s / 1 Mbit/s / 80.00%"), std::string::npos);

  ASSERT_TRUE(dialog.onIndexChanged("comboNominal", 7));  // 500 kbit/s
  ASSERT_TRUE(dialog.onIndexChanged("comboChannel", 0));
  readDevice(dialog);
  EXPECT_EQ(dialog.phy().nominal, 500000U);

  fakeRest().status = 0;
  dialog.onRejected();
  readDevice(dialog);
  EXPECT_EQ(dialog.phy().nominal, 500000U);
  EXPECT_NE(phyStatus(dialog).find("Device not reachable"), std::string::npos);
}

TEST(CansubDialogTest, AChangedBitRateIsPutAtOnceAndTheLatestWins) {
  fakeRest() = {};
  cansub::CansubDialog dialog;
  ASSERT_TRUE(dialog.loadConfig(R"({"host":"1c7cdf7e-eth.local"})"));
  readDevice(dialog);
  fakeRest().requests.clear();

  ASSERT_TRUE(dialog.onIndexChanged("comboNominal", 7));  // 500 kbit/s
  readDevice(dialog);
  EXPECT_EQ(fakeRest().requests, (std::vector<std::string>{"PUT /api/can/1/phy"}));
  EXPECT_EQ(fakeRest().put_body, cansub::phyJson({500000, 1000000, 8000}));
  EXPECT_NE(phyStatus(dialog).find("Applied to the device"), std::string::npos);

  // Changes made while a put is in flight go out together once it answered, the latest values only.
  fakeRest().hold = true;
  ASSERT_TRUE(dialog.onIndexChanged("comboNominal", 6));  // 250 kbit/s
  EXPECT_FALSE(dialog.onTick());
  ASSERT_TRUE(dialog.onIndexChanged("comboData", 1));  // 2 Mbit/s
  ASSERT_TRUE(dialog.onToggled("checkListenOnly", true));
  for (int i = 0; i < 3; ++i) {
    EXPECT_FALSE(dialog.onTick());
  }
  fakeRest().hold = false;
  readDevice(dialog);  // the first answer
  readDevice(dialog);  // the put of the latest values
  EXPECT_EQ(fakeRest().requests.size(), 3U);
  EXPECT_EQ(fakeRest().put_body, cansub::phyJson({250000, 2000000, 8000, true}));
  readDevice(dialog);
  EXPECT_EQ(fakeRest().requests.size(), 3U);  // nothing left to put
}

TEST(CansubDialogTest, APutRefusedSaysWhy) {
  fakeRest() = {};
  cansub::CansubDialog dialog;
  ASSERT_TRUE(dialog.loadConfig(R"({"host":"1c7cdf7e-eth.local","channel":2})"));
  readDevice(dialog);
  fakeRest().put_status = 500;  // another client streams the channel
  ASSERT_TRUE(dialog.onToggled("checkListenOnly", true));
  readDevice(dialog);
  EXPECT_NE(phyStatus(dialog).find("Not applied: CAN2 is in use by another client"), std::string::npos);
  fakeRest().status = 0;
  ASSERT_TRUE(dialog.onToggled("checkListenOnly", false));
  readDevice(dialog);
  EXPECT_NE(phyStatus(dialog).find("Not applied: device not reachable"), std::string::npos);
}

TEST(CansubDialogTest, TheBitRateOfAStreamingChannelIsLeftToTheStreamOkStarts) {
  SourceFixture fixture;
  fixture.startOpen({{"host", "1c7cdf7e-eth.local"}});
  cansub::CansubDialog dialog;
  ASSERT_TRUE(dialog.loadConfig(R"({"host":"1c7cdf7e-eth.local"})"));
  readDevice(dialog);
  fakeRest().requests.clear();
  EXPECT_NE(phyStatus(dialog).find("CAN1 is streaming: changes apply on OK"), std::string::npos);
  ASSERT_TRUE(dialog.onIndexChanged("comboNominal", 7));  // 500 kbit/s
  readDevice(dialog);
  EXPECT_TRUE(fakeRest().requests.empty());

  ASSERT_TRUE(dialog.onIndexChanged("comboChannel", 1));  // CAN2 is free: put at once
  readDevice(dialog);
  ASSERT_TRUE(dialog.onToggled("checkListenOnly", true));
  readDevice(dialog);
  EXPECT_EQ(fakeRest().requests.back(), "PUT /api/can/2/phy");
  EXPECT_EQ(phyStatus(dialog).find("is streaming"), std::string::npos);
  fixture.source.stop();
}

TEST(CansubDialogTest, TheDialogsChoicesStreamDecodedJ1939) {
  // The user's flow: the dialog's choices, saved on OK, are the stream's configuration.
  cansub::CansubDialog dialog;
  ASSERT_TRUE(dialog.onTextChanged("lineEditHost", "1c7cdf7e-eth.local"));
  ASSERT_TRUE(dialog.onIndexChanged("comboNominal", 6));  // 250 kbit/s
  ASSERT_TRUE(dialog.onFileSelected("buttonDbc", writeTestDbc()));
  ASSERT_TRUE(dialog.onIndexChanged("comboProtocol", 1));  // J1939
  ASSERT_TRUE(dialog.onToggled("checkRawFrames", false));
  dialog.onAccepted(dialog.saveConfig());

  SourceFixture fixture;
  auto& socket = fixture.startOpen(nlohmann::json::parse(dialog.saveConfig()));
  EXPECT_EQ(fakeRest().put_body, cansub::phyJson({250000, 1000000, 8000}));
  socket.deliverBinary(
      hdlc(Message{.timestamp_us = 1, .id = 0x0CFEF100, .extended = true, .data = {0, 0xC8, 0x00, 0, 0, 0, 0, 0}}));
  ASSERT_TRUE(fixture.source.poll());
  ASSERT_EQ(fixture.write.topics["CAN/ch1/VehicleData/0x00"].size(), 1U);
  EXPECT_DOUBLE_EQ(fixture.write.topics["CAN/ch1/VehicleData/0x00"][0].fields.at("Speed"), 100.0);
  fixture.source.stop();
}

}  // namespace
