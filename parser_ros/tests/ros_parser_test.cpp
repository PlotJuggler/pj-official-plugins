#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <limits>
#include <nlohmann/json.hpp>
#include <numbers>
#include <rosx_introspection/contrib/nanocdr.hpp>
#include <rosx_introspection/ros_parser.hpp>
#include <rosx_introspection/serializer.hpp>
#include <string>
#include <tuple>
#include <type_traits>
#include <variant>
#include <vector>

#include "../../common/builtin_object_compat.hpp"
#include "../../data_stream_ros2/ros2_type_name.hpp"
#include "pj_base/builtin/builtin_object.hpp"
#include "pj_base/builtin/grid_map_codec.hpp"
#include "pj_base/sdk/service_traits.hpp"
#include "pj_base/sdk/testing/parser_write_recorder.hpp"
#include "pj_plugins/host/dialog_handle.hpp"
#include "pj_plugins/host/message_parser_library.hpp"
#include "pj_plugins/host/service_registry_builder.hpp"
#include "pj_plugins/sdk/message_parser_plugin_base.hpp"

#ifndef PJ_ROS_PARSER_PLUGIN_PATH
#error "PJ_ROS_PARSER_PLUGIN_PATH must be defined"
#endif

namespace {

struct RosParserFixture {
  PJ::MessageParserLibrary library;
  PJ::MessageParserHandle handle{static_cast<const PJ_message_parser_vtable_t*>(nullptr)};
  PJ::ServiceRegistryBuilder registry;
  PJ::sdk::testing::ParserWriteRecorder recorder;

  void setUp(const char* plugin_path = PJ_ROS_PARSER_PLUGIN_PATH) {
    auto lib = PJ::MessageParserLibrary::load(plugin_path);
    ASSERT_TRUE(lib) << lib.error();
    library = std::move(*lib);
    handle = library.createHandle();
    ASSERT_TRUE(handle.valid());
    registry.registerService<PJ::sdk::ParserWriteHostService>(recorder.makeHost());
    ASSERT_TRUE(handle.bind(registry.view()));
  }

  bool loadSchemaEncoding(std::string_view schema_encoding) {
    std::string config_json;
    if (!handle.saveConfig(config_json)) {
      return false;
    }
    auto cfg = nlohmann::json::parse(config_json, nullptr, false);
    if (cfg.is_discarded()) {
      cfg = nlohmann::json::object();
    }
    cfg["schema_encoding"] = schema_encoding;
    return handle.loadConfig(cfg.dump()).has_value();
  }

  bool bindSchemaRaw(std::string_view type_name, const std::string& definition) {
    const auto* data = reinterpret_cast<const uint8_t*>(definition.data());
    return handle.bindSchema(type_name, PJ::Span<const uint8_t>(data, definition.size())).has_value();
  }

  bool bindSchema(
      std::string_view type_name, const std::string& definition, std::string_view schema_encoding = "ros2msg") {
    return bindSchemaRaw(type_name, definition) && loadSchemaEncoding(schema_encoding);
  }

  bool parse(const std::vector<uint8_t>& payload, int64_t ts = 1000) {
    return handle.parse(ts, PJ::Span<const uint8_t>(payload.data(), payload.size())).has_value();
  }
};

// Builds a CDR-encoded buffer with NanoCDR_Serializer; the serialized fields must match the message definition.
std::vector<uint8_t> serializeCdr(const std::function<void(RosMsgParser::NanoCDR_Serializer&)>& fill) {
  RosMsgParser::NanoCDR_Serializer encoder;
  fill(encoder);
  return std::vector<uint8_t>(encoder.getBufferData(), encoder.getBufferData() + encoder.getBufferSize());
}

static const char* kSimpleScalarDef =
    "int32 status\n"
    "float64 temperature\n"
    "bool active\n";

static const char* kNestedDef =
    "Header header\n"
    "float64 value\n"
    "================\n"
    "MSG: pkg/Header\n"
    "Stamp stamp\n"
    "string frame_id\n"
    "================\n"
    "MSG: pkg/Stamp\n"
    "int32 sec\n"
    "uint32 nanosec\n";

static const char* kStringDef = "string data\n";

static const char* kArrayDef =
    "float64[3] position\n"
    "int32 count\n";

static const char* kVarArrayDef =
    "float64[] values\n"
    "int32 count\n";

static const char* kSimpleIdlDef = R"(
module pkg {
  struct SimpleIdl {
    long status;
    double temperature;
    boolean active;
  };
};
)";

TEST(RosParserTest, StreamedActionFeedbackSchema) {
  RosParserFixture f;
  f.setUp();
  // The streamer resolves typesupport with action/ but emits package/Type fields.
  const auto feedback =
      ros2_streamer::schemaTypeName(ros2_streamer::interfaceTypeName("pj_ros2_schema_probe::action", "Drive_Feedback"));
  const std::string schema =
      "unique_identifier_msgs/UUID goal_id\n" + feedback + " feedback\n================\nMSG: " + feedback +
      "\nfloat64 remaining\n================\nMSG: unique_identifier_msgs/UUID\nuint8[16] uuid\n";
  ASSERT_TRUE(f.bindSchema("pj_ros2_schema_probe/action/Drive_FeedbackMessage", schema));
  auto payload = serializeCdr([](RosMsgParser::NanoCDR_Serializer& enc) {
    for (int i = 0; i < 16; ++i) {
      enc.serialize(RosMsgParser::UINT8, RosMsgParser::Variant(static_cast<uint8_t>(0)));
    }
    enc.serialize(RosMsgParser::FLOAT64, RosMsgParser::Variant(42.5));
  });
  ASSERT_TRUE(f.parse(payload));
  ASSERT_EQ(f.recorder.rows().size(), 1u);
  const auto* remaining = f.recorder.findField(f.recorder.rows().front(), "/feedback/remaining");
  ASSERT_NE(remaining, nullptr);
  EXPECT_DOUBLE_EQ(remaining->numeric, 42.5);
}

TEST(RosParserTest, SimpleScalarMessage) {
  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.bindSchema("pkg/ScalarMsg", kSimpleScalarDef));

  auto payload = serializeCdr([](RosMsgParser::NanoCDR_Serializer& enc) {
    enc.serialize(RosMsgParser::INT32, RosMsgParser::Variant(static_cast<int32_t>(42)));
    enc.serialize(RosMsgParser::FLOAT64, RosMsgParser::Variant(23.5));
    enc.serialize(RosMsgParser::BOOL, RosMsgParser::Variant(static_cast<uint8_t>(1)));
  });

  ASSERT_TRUE(f.parse(payload));
  ASSERT_EQ(f.recorder.rows().size(), 1u);

  bool found_status = false;
  bool found_temp = false;
  bool found_active = false;
  for (const auto& field : f.recorder.rows()[0].fields) {
    if (field.name == "/status") {
      EXPECT_EQ(field.type, PJ::PrimitiveType::kInt32);
      EXPECT_DOUBLE_EQ(field.numeric, 42.0);
      found_status = true;
    } else if (field.name == "/temperature") {
      EXPECT_EQ(field.type, PJ::PrimitiveType::kFloat64);
      EXPECT_DOUBLE_EQ(field.numeric, 23.5);
      found_temp = true;
    } else if (field.name == "/active") {
      EXPECT_EQ(field.type, PJ::PrimitiveType::kBool);
      EXPECT_DOUBLE_EQ(field.numeric, 1.0);
      found_active = true;
    }
  }
  EXPECT_TRUE(found_status);
  EXPECT_TRUE(found_temp);
  EXPECT_TRUE(found_active);
}

TEST(RosParserTest, NestedMessage) {
  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.bindSchema("pkg/Nested", kNestedDef));

  auto payload = serializeCdr([](RosMsgParser::NanoCDR_Serializer& enc) {
    // header.stamp.sec (int32)
    enc.serialize(RosMsgParser::INT32, RosMsgParser::Variant(static_cast<int32_t>(1234)));
    // header.stamp.nanosec (uint32)
    enc.serialize(RosMsgParser::UINT32, RosMsgParser::Variant(static_cast<uint32_t>(567)));
    // header.frame_id (string)
    enc.serializeString("base_link");
    // value (float64)
    enc.serialize(RosMsgParser::FLOAT64, RosMsgParser::Variant(3.14));
  });

  ASSERT_TRUE(f.parse(payload));
  ASSERT_EQ(f.recorder.rows().size(), 1u);

  bool found_sec = false;
  bool found_nanosec = false;
  bool found_frame_id = false;
  bool found_value = false;
  for (const auto& field : f.recorder.rows()[0].fields) {
    if (field.name == "/header/stamp/sec") {
      EXPECT_DOUBLE_EQ(field.numeric, 1234.0);
      found_sec = true;
    } else if (field.name == "/header/stamp/nanosec") {
      EXPECT_DOUBLE_EQ(field.numeric, 567.0);
      found_nanosec = true;
    } else if (field.name == "/header/frame_id") {
      EXPECT_EQ(field.type, PJ::PrimitiveType::kString);
      EXPECT_EQ(field.string_value, "base_link");
      found_frame_id = true;
    } else if (field.name == "/value") {
      EXPECT_DOUBLE_EQ(field.numeric, 3.14);
      found_value = true;
    }
  }
  EXPECT_TRUE(found_sec);
  EXPECT_TRUE(found_nanosec);
  EXPECT_TRUE(found_frame_id);
  EXPECT_TRUE(found_value);
}

TEST(RosParserTest, StringField) {
  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.bindSchema("pkg/StringMsg", kStringDef));

  auto payload = serializeCdr([](RosMsgParser::NanoCDR_Serializer& enc) { enc.serializeString("hello world"); });

  ASSERT_TRUE(f.parse(payload));
  ASSERT_EQ(f.recorder.rows().size(), 1u);
  ASSERT_EQ(f.recorder.rows()[0].fields.size(), 1u);
  EXPECT_EQ(f.recorder.rows()[0].fields[0].name, "/data");
  EXPECT_EQ(f.recorder.rows()[0].fields[0].type, PJ::PrimitiveType::kString);
  EXPECT_EQ(f.recorder.rows()[0].fields[0].string_value, "hello world");
}

TEST(RosParserTest, StringSuffixStrippedToNumberWhenFlagOn) {
  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.bindSchema("pkg/StringMsg", kStringDef));
  ASSERT_TRUE(f.handle.loadConfig(R"({"remove_suffix_from_strings":true})"));

  auto payload = serializeCdr([](RosMsgParser::NanoCDR_Serializer& enc) { enc.serializeString("100ms"); });

  ASSERT_TRUE(f.parse(payload));
  ASSERT_EQ(f.recorder.rows().size(), 1u);
  ASSERT_EQ(f.recorder.rows()[0].fields.size(), 1u);
  EXPECT_EQ(f.recorder.rows()[0].fields[0].name, "/data");
  EXPECT_EQ(f.recorder.rows()[0].fields[0].type, PJ::PrimitiveType::kFloat64);
  EXPECT_DOUBLE_EQ(f.recorder.rows()[0].fields[0].numeric, 100.0);
}

TEST(RosParserTest, BooleanStringConvertedToNumberWhenFlagOn) {
  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.bindSchema("pkg/StringMsg", kStringDef));
  ASSERT_TRUE(f.handle.loadConfig(R"({"boolean_strings_to_number":true})"));

  // "True" → 1.0 (case-insensitive, length 4).
  auto payload_true = serializeCdr([](RosMsgParser::NanoCDR_Serializer& enc) { enc.serializeString("True"); });
  ASSERT_TRUE(f.parse(payload_true));
  ASSERT_FALSE(f.recorder.rows().empty());
  ASSERT_FALSE(f.recorder.rows().back().fields.empty());
  EXPECT_EQ(f.recorder.rows().back().fields[0].type, PJ::PrimitiveType::kFloat64);
  EXPECT_DOUBLE_EQ(f.recorder.rows().back().fields[0].numeric, 1.0);

  // "false" → 0.0.
  auto payload_false = serializeCdr([](RosMsgParser::NanoCDR_Serializer& enc) { enc.serializeString("false"); });
  ASSERT_TRUE(f.parse(payload_false));
  EXPECT_EQ(f.recorder.rows().back().fields[0].type, PJ::PrimitiveType::kFloat64);
  EXPECT_DOUBLE_EQ(f.recorder.rows().back().fields[0].numeric, 0.0);
}

TEST(RosParserTest, StringPassesThroughWhenFlagsOff) {
  // Sanity check that a non-numeric, non-boolean string still reaches the
  // recorder as a string when both toggles are off — and that the toggles
  // default to off.
  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.bindSchema("pkg/StringMsg", kStringDef));

  auto payload = serializeCdr([](RosMsgParser::NanoCDR_Serializer& enc) {
    enc.serializeString("100ms");  // would be parseable with suffix flag on
  });

  ASSERT_TRUE(f.parse(payload));
  ASSERT_EQ(f.recorder.rows().size(), 1u);
  ASSERT_EQ(f.recorder.rows()[0].fields.size(), 1u);
  EXPECT_EQ(f.recorder.rows()[0].fields[0].type, PJ::PrimitiveType::kString);
  EXPECT_EQ(f.recorder.rows()[0].fields[0].string_value, "100ms");
}

TEST(RosParserTest, Ros2TypeNameNormalization) {
  // "pkg/msg/Type" should be normalized to "pkg/Type" internally.
  // The parser should accept this and not throw.
  RosParserFixture f;
  f.setUp();

  const char* def = "int32 value\n";
  ASSERT_TRUE(f.bindSchema("pkg/msg/SimpleMsg", def));

  auto payload = serializeCdr([](RosMsgParser::NanoCDR_Serializer& enc) {
    enc.serialize(RosMsgParser::INT32, RosMsgParser::Variant(static_cast<int32_t>(99)));
  });

  ASSERT_TRUE(f.parse(payload));
  ASSERT_EQ(f.recorder.rows().size(), 1u);
  ASSERT_EQ(f.recorder.rows()[0].fields.size(), 1u);
  EXPECT_EQ(f.recorder.rows()[0].fields[0].name, "/value");
  EXPECT_DOUBLE_EQ(f.recorder.rows()[0].fields[0].numeric, 99.0);
}

TEST(RosParserTest, OmgIdlSchemaParsesCdrPayload) {
  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.bindSchema("pkg::SimpleIdl", kSimpleIdlDef, "omgidl"));

  auto payload = serializeCdr([](RosMsgParser::NanoCDR_Serializer& enc) {
    enc.serialize(RosMsgParser::INT32, RosMsgParser::Variant(static_cast<int32_t>(42)));
    enc.serialize(RosMsgParser::FLOAT64, RosMsgParser::Variant(23.5));
    enc.serialize(RosMsgParser::BOOL, RosMsgParser::Variant(static_cast<uint8_t>(1)));
  });

  ASSERT_TRUE(f.parse(payload));
  ASSERT_EQ(f.recorder.rows().size(), 1u);

  bool found_status = false;
  bool found_temp = false;
  bool found_active = false;
  for (const auto& field : f.recorder.rows()[0].fields) {
    if (field.name == "/status") {
      EXPECT_EQ(field.type, PJ::PrimitiveType::kInt32);
      EXPECT_DOUBLE_EQ(field.numeric, 42.0);
      found_status = true;
    } else if (field.name == "/temperature") {
      EXPECT_EQ(field.type, PJ::PrimitiveType::kFloat64);
      EXPECT_DOUBLE_EQ(field.numeric, 23.5);
      found_temp = true;
    } else if (field.name == "/active") {
      EXPECT_EQ(field.type, PJ::PrimitiveType::kBool);
      EXPECT_DOUBLE_EQ(field.numeric, 1.0);
      found_active = true;
    }
  }
  EXPECT_TRUE(found_status);
  EXPECT_TRUE(found_temp);
  EXPECT_TRUE(found_active);
}

// Schema and first message of the ROS 2 IDL MCAP attached to PlotJuggler issue #851.
TEST(RosParserTest, Ros2IdlSchemaParsesOriginalAckermannCdr) {
  std::ifstream schema_file(std::string(PJ_ROS_PARSER_TEST_DATA_DIR) + "/ros2idl_ackermann.idl");
  ASSERT_TRUE(schema_file.is_open());
  const std::string schema((std::istreambuf_iterator<char>(schema_file)), std::istreambuf_iterator<char>());
  std::ifstream message_file(std::string(PJ_ROS_PARSER_TEST_DATA_DIR) + "/ros2idl_ackermann.cdr", std::ios::binary);
  ASSERT_TRUE(message_file.is_open());
  const std::vector<uint8_t> payload((std::istreambuf_iterator<char>(message_file)), std::istreambuf_iterator<char>());

  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.bindSchema("autoware_auto_control_msgs/msg/AckermannLateralCommand", schema, "ros2idl"));
  ASSERT_TRUE(f.parse(payload));
  ASSERT_EQ(f.recorder.rows().size(), 1U);
  const auto& fields = f.recorder.rows()[0].fields;
  ASSERT_EQ(fields.size(), 4U);
  for (const auto& [name, value] : std::array<std::pair<const char*, double>, 4>{
           {{"/stamp/sec", 0.0},
            {"/stamp/nanosec", 0.0},
            {"/steering_tire_angle", 0.5},
            {"/steering_tire_rotation_rate", -0.5}}}) {
    const auto field = std::find_if(fields.begin(), fields.end(), [field_name = name](const auto& candidate) {
      return candidate.name == field_name;
    });
    ASSERT_NE(field, fields.end()) << name;
    EXPECT_DOUBLE_EQ(field->numeric, value) << name;
  }
}

TEST(RosParserTest, Ros2IdlIncludesConstantsBeforeUsingThem) {
  const std::string section = std::string(80, '=') + "\nIDL: ";
  const std::string schema = section +
                             "pkg/msg/Command\n#include \"pkg/msg/Constants.idl\"\n"
                             "module pkg { module msg { struct Command { double values[pkg::msg::COUNT]; }; }; };\n" +
                             section + "pkg/msg/Constants\nmodule pkg { module msg { const uint32 COUNT = 2; }; };\n" +
                             section + "unused/msg/Unrelated\n#include \"missing/msg/Unused.idl\"\n";
  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.bindSchema("pkg/msg/Command", schema, "ros2idl"));
  ASSERT_TRUE(f.parse(serializeCdr([](RosMsgParser::NanoCDR_Serializer& enc) {
    enc.serialize(RosMsgParser::FLOAT64, RosMsgParser::Variant(1.0));
    enc.serialize(RosMsgParser::FLOAT64, RosMsgParser::Variant(2.0));
  })));
  ASSERT_EQ(f.recorder.rows().size(), 1U);
  ASSERT_EQ(f.recorder.rows()[0].fields.size(), 2U);
  EXPECT_DOUBLE_EQ(f.recorder.rows()[0].fields[0].numeric, 1.0);
  EXPECT_DOUBLE_EQ(f.recorder.rows()[0].fields[1].numeric, 2.0);
}

TEST(RosParserTest, Ros2IdlRejectsMissingIncludesAndDuplicateFiles) {
  const std::string section = std::string(80, '=') + "\nIDL: ";
  const std::string root = "pkg/msg/Command\nmodule pkg { module msg { struct Command { int32 value; }; }; };\n";
  for (const auto& [schema, diagnostic] : std::array<std::pair<std::string, std::string>, 2>{
           {{section + "pkg/msg/Command\n#include <missing/msg/Type.idl>\n" + root.substr(root.find('\n') + 1),
             "missing ros2idl file: missing/msg/Type"},
            {section + root + section + root, "duplicate ros2idl file name: pkg/msg/Command"}}}) {
    RosParserFixture f;
    f.setUp();
    ASSERT_TRUE(f.bindSchemaRaw("pkg/msg/Command", schema));
    const auto status = f.handle.loadConfig(R"({"schema_encoding":"ros2idl"})");
    ASSERT_FALSE(status);
    EXPECT_NE(status.error().find(diagnostic), std::string::npos) << status.error();
  }
}

TEST(RosParserTest, ClassifiesRos2IdlSchemaWithoutLoadConfig) {
  const std::string type = "sensor_msgs/msg/PointCloud2";
  const std::string schema = std::string(80, '=') + "\nIDL: " + type +
                             "\nmodule sensor_msgs { module msg {"
                             " struct PointCloud2 { uint32 height; uint32 width; }; }; };\n";
  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.bindSchemaRaw(type, schema));
  const auto bytes = PJ::Span<const uint8_t>(reinterpret_cast<const uint8_t*>(schema.data()), schema.size());
  EXPECT_EQ(f.handle.classifySchema(type, bytes), PJ::sdk::BuiltinObjectType::kPointCloud);
}

// Advertise-time classification, bindSchema() with NO loadConfig(): the demand-subscription host
// classifies advertised topics through a throwaway handle via bindSchema() -> classifySchema(), and
// the schema encoding only travels later in parser_config_json. Per the SDK contract
// (message_parser_protocol.h) classify_schema must be correct right after bind_schema, so the parser
// infers the format from the inputs' shape and compiles eagerly.

TEST(RosParserTest, ClassifiesPointCloud2WithoutLoadConfig) {
  RosParserFixture f;
  f.setUp();

  // Classification is a catalog lookup by (normalized) type name; the field
  // list only has to compile, so a minimal definition is enough here.
  const std::string def = "uint32 height\nuint32 width\n";
  const PJ::Span<const uint8_t> def_span(reinterpret_cast<const uint8_t*>(def.data()), def.size());
  ASSERT_TRUE(f.bindSchemaRaw("sensor_msgs/msg/PointCloud2", def));
  EXPECT_EQ(f.handle.classifySchema("sensor_msgs/msg/PointCloud2", def_span), PJ::sdk::BuiltinObjectType::kPointCloud);
}

TEST(RosParserTest, ClassifiesOmgIdlSchemaWithoutLoadConfig) {
  RosParserFixture f;
  f.setUp();

  static const char* kPointCloud2IdlDef = R"(
module sensor_msgs {
  struct PointCloud2 {
    unsigned long height;
    unsigned long width;
  };
};
)";
  const std::string def(kPointCloud2IdlDef);
  const PJ::Span<const uint8_t> def_span(reinterpret_cast<const uint8_t*>(def.data()), def.size());
  ASSERT_TRUE(f.bindSchemaRaw("sensor_msgs::PointCloud2", def));
  EXPECT_EQ(f.handle.classifySchema("sensor_msgs::PointCloud2", def_span), PJ::sdk::BuiltinObjectType::kPointCloud);
}

TEST(RosParserTest, ParsesOmgIdlCdrWithoutLoadConfig) {
  RosParserFixture f;
  f.setUp();

  // The IDL format is inferred from the scoped name / `module` block, so the
  // eager compile at bind time must already produce a working parser.
  ASSERT_TRUE(f.bindSchemaRaw("pkg::SimpleIdl", kSimpleIdlDef));

  auto payload = serializeCdr([](RosMsgParser::NanoCDR_Serializer& enc) {
    enc.serialize(RosMsgParser::INT32, RosMsgParser::Variant(static_cast<int32_t>(42)));
    enc.serialize(RosMsgParser::FLOAT64, RosMsgParser::Variant(23.5));
    enc.serialize(RosMsgParser::BOOL, RosMsgParser::Variant(static_cast<uint8_t>(1)));
  });

  ASSERT_TRUE(f.parse(payload));
  ASSERT_EQ(f.recorder.rows().size(), 1u);
  bool found_temp = false;
  for (const auto& field : f.recorder.rows()[0].fields) {
    if (field.name == "/temperature") {
      EXPECT_DOUBLE_EQ(field.numeric, 23.5);
      found_temp = true;
    }
  }
  EXPECT_TRUE(found_temp);
}

TEST(RosParserTest, EagerInferenceSurvivesLaterLoadConfig) {
  // Advertise-time bind eagerly infers ROS_MSG and compiles the typed handler.
  // A later loadConfig() supplying the SAME encoding must not break it (the
  // format_changed path is a no-op, no half-compiled state), and parsing keeps
  // working before AND after the config arrives.
  RosParserFixture f;
  f.setUp();

  const std::string def = "int32 status\nfloat64 temperature\n";
  ASSERT_TRUE(f.bindSchemaRaw("pkg/msg/Simple", def));  // eager compile, no config yet
  ASSERT_TRUE(f.loadSchemaEncoding("ros2msg"));         // same format arrives later

  auto payload = serializeCdr([](RosMsgParser::NanoCDR_Serializer& enc) {
    enc.serialize(RosMsgParser::INT32, RosMsgParser::Variant(static_cast<int32_t>(7)));
    enc.serialize(RosMsgParser::FLOAT64, RosMsgParser::Variant(19.5));
  });
  ASSERT_TRUE(f.parse(payload));
  ASSERT_EQ(f.recorder.rows().size(), 1u);
  bool found_temp = false;
  for (const auto& field : f.recorder.rows()[0].fields) {
    if (field.name == "/temperature") {
      EXPECT_DOUBLE_EQ(field.numeric, 19.5);
      found_temp = true;
    }
  }
  EXPECT_TRUE(found_temp);
}

TEST(RosParserTest, EagerBindWithUncompilableSchemaStaysBoundOnGenericHandler) {
  // Both formats fail to compile at eager bind time; bindSchema must still
  // succeed on the generic handler (the compile error resurfaces at
  // loadConfig()/first parse, unchanged), and classification is kNone rather
  // than a crash. Mirrors the demand-subscription advertise-time contract.
  RosParserFixture f;
  f.setUp();

  const std::string bad_def = "this is not a valid ROS or IDL schema {{{ <<< ";
  const PJ::Span<const uint8_t> def_span(reinterpret_cast<const uint8_t*>(bad_def.data()), bad_def.size());
  ASSERT_TRUE(f.bindSchemaRaw("pkg/Garbage", bad_def));
  EXPECT_EQ(f.handle.classifySchema("pkg/Garbage", def_span), PJ::sdk::BuiltinObjectType::kNone);
}

TEST(RosParserTest, FixedSizeArray) {
  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.bindSchema("pkg/ArrayMsg", kArrayDef));

  auto payload = serializeCdr([](RosMsgParser::NanoCDR_Serializer& enc) {
    // position[3] - fixed-size array, no length prefix
    enc.serialize(RosMsgParser::FLOAT64, RosMsgParser::Variant(1.0));
    enc.serialize(RosMsgParser::FLOAT64, RosMsgParser::Variant(2.0));
    enc.serialize(RosMsgParser::FLOAT64, RosMsgParser::Variant(3.0));
    // count (int32)
    enc.serialize(RosMsgParser::INT32, RosMsgParser::Variant(static_cast<int32_t>(3)));
  });

  ASSERT_TRUE(f.parse(payload));
  ASSERT_EQ(f.recorder.rows().size(), 1u);
  ASSERT_GE(f.recorder.rows()[0].fields.size(), 4u);

  // Check array elements
  bool found_pos0 = false;
  bool found_pos1 = false;
  bool found_pos2 = false;
  bool found_count = false;
  for (const auto& field : f.recorder.rows()[0].fields) {
    if (field.name == "/position[0]") {
      EXPECT_DOUBLE_EQ(field.numeric, 1.0);
      found_pos0 = true;
    } else if (field.name == "/position[1]") {
      EXPECT_DOUBLE_EQ(field.numeric, 2.0);
      found_pos1 = true;
    } else if (field.name == "/position[2]") {
      EXPECT_DOUBLE_EQ(field.numeric, 3.0);
      found_pos2 = true;
    } else if (field.name == "/count") {
      EXPECT_DOUBLE_EQ(field.numeric, 3.0);
      found_count = true;
    }
  }
  EXPECT_TRUE(found_pos0);
  EXPECT_TRUE(found_pos1);
  EXPECT_TRUE(found_pos2);
  EXPECT_TRUE(found_count);
}

TEST(RosParserTest, VariableLengthArray) {
  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.bindSchema("pkg/VarArrayMsg", kVarArrayDef));

  auto payload = serializeCdr([](RosMsgParser::NanoCDR_Serializer& enc) {
    // Variable-length array: length prefix + elements
    enc.serializeUInt32(3);
    enc.serialize(RosMsgParser::FLOAT64, RosMsgParser::Variant(10.0));
    enc.serialize(RosMsgParser::FLOAT64, RosMsgParser::Variant(20.0));
    enc.serialize(RosMsgParser::FLOAT64, RosMsgParser::Variant(30.0));
    // count (int32)
    enc.serialize(RosMsgParser::INT32, RosMsgParser::Variant(static_cast<int32_t>(3)));
  });

  ASSERT_TRUE(f.parse(payload));
  ASSERT_EQ(f.recorder.rows().size(), 1u);
  ASSERT_GE(f.recorder.rows()[0].fields.size(), 4u);

  bool found_v0 = false;
  bool found_v1 = false;
  bool found_v2 = false;
  bool found_count = false;
  for (const auto& field : f.recorder.rows()[0].fields) {
    if (field.name == "/values[0]") {
      EXPECT_DOUBLE_EQ(field.numeric, 10.0);
      found_v0 = true;
    } else if (field.name == "/values[1]") {
      EXPECT_DOUBLE_EQ(field.numeric, 20.0);
      found_v1 = true;
    } else if (field.name == "/values[2]") {
      EXPECT_DOUBLE_EQ(field.numeric, 30.0);
      found_v2 = true;
    } else if (field.name == "/count") {
      EXPECT_DOUBLE_EQ(field.numeric, 3.0);
      found_count = true;
    }
  }
  EXPECT_TRUE(found_v0);
  EXPECT_TRUE(found_v1);
  EXPECT_TRUE(found_v2);
  EXPECT_TRUE(found_count);
}

TEST(RosParserTest, InvalidSchemaFails) {
  RosParserFixture f;
  f.setUp();
  // PJ4 supplies parser_config_json after bindSchema(), so schema validation
  // happens when loadConfig() compiles the stored definition.
  std::string bad_def = "unknown_type_xyz foo\n";
  ASSERT_TRUE(f.bindSchemaRaw("pkg/Bad", bad_def));
  EXPECT_FALSE(f.handle.loadConfig(R"({"schema_encoding":"ros2msg"})"));
}

TEST(RosParserTest, ParseWithoutSchemaFails) {
  RosParserFixture f;
  f.setUp();
  // No bindSchema called — should fail.
  std::vector<uint8_t> dummy = {0, 1, 2, 3};
  EXPECT_FALSE(f.parse(dummy));
}

TEST(RosParserTest, ManifestContainsEncoding) {
  RosParserFixture f;
  f.setUp();
  EXPECT_NE(f.handle.manifest().find("\"ros2msg\""), std::string::npos);
  EXPECT_NE(f.handle.manifest().find("\"ros1msg\""), std::string::npos);
  EXPECT_NE(f.handle.manifest().find("\"omgidl\""), std::string::npos);
  EXPECT_EQ(f.handle.manifest().find("\"cdr\""), std::string::npos);
}

TEST(RosParserTest, ExposesDialogVtable) {
  RosParserFixture f;
  f.setUp();

  auto vtable = f.library.resolveDialogVtable();
  ASSERT_TRUE(vtable) << vtable.error();

  PJ::DialogHandle dialog(*vtable);
  const auto ui = dialog.ui_content();
  EXPECT_EQ(ui.rfind("<?xml", 0), 0u);
  EXPECT_EQ(ui.find("comboBoxSerialization"), std::string::npos);
  EXPECT_NE(ui.find("spinBoxArraySize"), std::string::npos);
  EXPECT_NE(ui.find("checkBoxTimestamp"), std::string::npos);
  ASSERT_TRUE(dialog.load_config(
      R"({"max_array_size":200,"discard_large_arrays":true,"use_embedded_timestamp":true,"serialization":"ros1"})"));
  const auto cfg = nlohmann::json::parse(dialog.save_config());
  EXPECT_EQ(cfg["max_array_size"], 200);
  EXPECT_EQ(cfg["discard_large_arrays"], true);
  EXPECT_EQ(cfg["use_embedded_timestamp"], true);
  EXPECT_FALSE(cfg.contains("serialization"));
}

TEST(RosParserTest, TimestampPreserved) {
  RosParserFixture f;
  f.setUp();
  const char* def = "int32 value\n";
  ASSERT_TRUE(f.bindSchema("pkg/Ts", def));

  auto payload = serializeCdr([](RosMsgParser::NanoCDR_Serializer& enc) {
    enc.serialize(RosMsgParser::INT32, RosMsgParser::Variant(static_cast<int32_t>(1)));
  });

  ASSERT_TRUE(f.parse(payload, 99999));
  ASSERT_EQ(f.recorder.rows().size(), 1u);
  EXPECT_EQ(f.recorder.rows()[0].timestamp, 99999);
}

TEST(RosParserTest, NativeIntegerTypes) {
  // Verify that the parser emits native integer types, not just double.
  RosParserFixture f;
  f.setUp();

  const char* def =
      "int32 i32\n"
      "uint32 u32\n"
      "int64 i64\n"
      "uint64 u64\n"
      "int8 i8\n"
      "uint8 u8\n"
      "int16 i16\n"
      "uint16 u16\n"
      "float32 f32\n";
  ASSERT_TRUE(f.bindSchema("pkg/IntTypes", def));

  auto payload = serializeCdr([](RosMsgParser::NanoCDR_Serializer& enc) {
    enc.serialize(RosMsgParser::INT32, RosMsgParser::Variant(static_cast<int32_t>(-42)));
    enc.serialize(RosMsgParser::UINT32, RosMsgParser::Variant(static_cast<uint32_t>(100)));
    enc.serialize(RosMsgParser::INT64, RosMsgParser::Variant(static_cast<int64_t>(-9999)));
    enc.serialize(RosMsgParser::UINT64, RosMsgParser::Variant(static_cast<uint64_t>(12345)));
    enc.serialize(RosMsgParser::INT8, RosMsgParser::Variant(static_cast<int8_t>(-5)));
    enc.serialize(RosMsgParser::UINT8, RosMsgParser::Variant(static_cast<uint8_t>(200)));
    enc.serialize(RosMsgParser::INT16, RosMsgParser::Variant(static_cast<int16_t>(-300)));
    enc.serialize(RosMsgParser::UINT16, RosMsgParser::Variant(static_cast<uint16_t>(400)));
    enc.serialize(RosMsgParser::FLOAT32, RosMsgParser::Variant(static_cast<float>(1.5f)));
  });

  ASSERT_TRUE(f.parse(payload));
  ASSERT_EQ(f.recorder.rows().size(), 1u);

  for (const auto& field : f.recorder.rows()[0].fields) {
    if (field.name == "/i32") {
      EXPECT_EQ(field.type, PJ::PrimitiveType::kInt32);
      EXPECT_DOUBLE_EQ(field.numeric, -42.0);
    } else if (field.name == "/u32") {
      EXPECT_EQ(field.type, PJ::PrimitiveType::kUint32);
      EXPECT_DOUBLE_EQ(field.numeric, 100.0);
    } else if (field.name == "/i64") {
      EXPECT_EQ(field.type, PJ::PrimitiveType::kInt64);
      EXPECT_DOUBLE_EQ(field.numeric, -9999.0);
    } else if (field.name == "/u64") {
      EXPECT_EQ(field.type, PJ::PrimitiveType::kUint64);
      EXPECT_DOUBLE_EQ(field.numeric, 12345.0);
    } else if (field.name == "/i8") {
      EXPECT_EQ(field.type, PJ::PrimitiveType::kInt8);
    } else if (field.name == "/u8") {
      EXPECT_EQ(field.type, PJ::PrimitiveType::kUint8);
    } else if (field.name == "/i16") {
      EXPECT_EQ(field.type, PJ::PrimitiveType::kInt16);
    } else if (field.name == "/u16") {
      EXPECT_EQ(field.type, PJ::PrimitiveType::kUint16);
    } else if (field.name == "/f32") {
      EXPECT_EQ(field.type, PJ::PrimitiveType::kFloat32);
    }
  }
}

TEST(RosParserTest, ArrayClampingConfig) {
  RosParserFixture f;
  f.setUp();

  std::string cfg;
  ASSERT_TRUE(f.handle.saveConfig(cfg));
  EXPECT_NE(cfg.find("\"max_array_size\""), std::string::npos);
  EXPECT_NE(cfg.find("500"), std::string::npos);

  ASSERT_TRUE(f.handle.loadConfig(R"({"max_array_size":100})"));
  ASSERT_TRUE(f.handle.saveConfig(cfg));
  EXPECT_NE(cfg.find("100"), std::string::npos);

  // An empty config keeps the defaults rather than failing.
  ASSERT_TRUE(f.handle.loadConfig("{}"));
}

const PJ::sdk::testing::RecordedField* findField(const PJ::sdk::testing::RecordedRow& row, const std::string& name) {
  for (const auto& f : row.fields) {
    if (f.name == name) {
      return &f;
    }
  }
  return nullptr;
}

void serializeHeader(RosMsgParser::NanoCDR_Serializer& enc, int32_t sec, uint32_t nsec, const std::string& frame_id) {
  enc.serialize(RosMsgParser::INT32, RosMsgParser::Variant(sec));
  enc.serialize(RosMsgParser::UINT32, RosMsgParser::Variant(nsec));
  enc.serializeString(frame_id);
}

void serializeQuaternion(RosMsgParser::NanoCDR_Serializer& enc, double x, double y, double z, double w) {
  enc.serialize(RosMsgParser::FLOAT64, RosMsgParser::Variant(x));
  enc.serialize(RosMsgParser::FLOAT64, RosMsgParser::Variant(y));
  enc.serialize(RosMsgParser::FLOAT64, RosMsgParser::Variant(z));
  enc.serialize(RosMsgParser::FLOAT64, RosMsgParser::Variant(w));
}

void serializeVector3(RosMsgParser::NanoCDR_Serializer& enc, double x, double y, double z) {
  enc.serialize(RosMsgParser::FLOAT64, RosMsgParser::Variant(x));
  enc.serialize(RosMsgParser::FLOAT64, RosMsgParser::Variant(y));
  enc.serialize(RosMsgParser::FLOAT64, RosMsgParser::Variant(z));
}

static const char* kPoseDef =
    "Point position\n"
    "Quaternion orientation\n"
    "================\n"
    "MSG: geometry_msgs/Point\n"
    "float64 x\nfloat64 y\nfloat64 z\n"
    "================\n"
    "MSG: geometry_msgs/Quaternion\n"
    "float64 x\nfloat64 y\nfloat64 z\nfloat64 w\n";

static const char* kPoseStampedDef =
    "std_msgs/Header header\n"
    "geometry_msgs/Pose pose\n"
    "================\n"
    "MSG: std_msgs/Header\n"
    "builtin_interfaces/Time stamp\n"
    "string frame_id\n"
    "================\n"
    "MSG: builtin_interfaces/Time\n"
    "int32 sec\nuint32 nanosec\n"
    "================\n"
    "MSG: geometry_msgs/Pose\n"
    "geometry_msgs/Point position\n"
    "geometry_msgs/Quaternion orientation\n"
    "================\n"
    "MSG: geometry_msgs/Point\n"
    "float64 x\nfloat64 y\nfloat64 z\n"
    "================\n"
    "MSG: geometry_msgs/Quaternion\n"
    "float64 x\nfloat64 y\nfloat64 z\nfloat64 w\n";

static const char* kImuDef =
    "std_msgs/Header header\n"
    "geometry_msgs/Quaternion orientation\n"
    "float64[9] orientation_covariance\n"
    "geometry_msgs/Vector3 angular_velocity\n"
    "float64[9] angular_velocity_covariance\n"
    "geometry_msgs/Vector3 linear_acceleration\n"
    "float64[9] linear_acceleration_covariance\n"
    "================\n"
    "MSG: std_msgs/Header\n"
    "builtin_interfaces/Time stamp\nstring frame_id\n"
    "================\n"
    "MSG: builtin_interfaces/Time\n"
    "int32 sec\nuint32 nanosec\n"
    "================\n"
    "MSG: geometry_msgs/Quaternion\n"
    "float64 x\nfloat64 y\nfloat64 z\nfloat64 w\n"
    "================\n"
    "MSG: geometry_msgs/Vector3\n"
    "float64 x\nfloat64 y\nfloat64 z\n";

static const char* kEmptyDef = "";

static const char* kJointStateDef =
    "std_msgs/Header header\n"
    "string[] name\n"
    "float64[] position\n"
    "float64[] velocity\n"
    "float64[] effort\n"
    "================\n"
    "MSG: std_msgs/Header\n"
    "builtin_interfaces/Time stamp\nstring frame_id\n"
    "================\n"
    "MSG: builtin_interfaces/Time\n"
    "int32 sec\nuint32 nanosec\n";

// A ROS 2 .msg DiagnosticArray whose DiagnosticStatus declares `status_fields`.
static std::string diagnosticArrayDef(const std::string& status_fields) {
  return "std_msgs/Header header\n"
         "diagnostic_msgs/DiagnosticStatus[] status\n"
         "================\n"
         "MSG: std_msgs/Header\n"
         "builtin_interfaces/Time stamp\nstring frame_id\n"
         "================\n"
         "MSG: builtin_interfaces/Time\n"
         "int32 sec\nuint32 nanosec\n"
         "================\n"
         "MSG: diagnostic_msgs/DiagnosticStatus\n"
         "byte OK=0\nbyte WARN=1\nbyte ERROR=2\nbyte STALE=3\n" +
         status_fields +
         "================\n"
         "MSG: diagnostic_msgs/KeyValue\n"
         "string key\nstring value\n";
}

// Canonical field order (matches diagnostic_msgs/msg/DiagnosticStatus): the byte
// constants are NOT serialized, then `level` precedes `name` on the wire.
static const std::string kDiagnosticArrayDef = diagnosticArrayDef(
    "byte level\nstring name\nstring message\nstring hardware_id\ndiagnostic_msgs/KeyValue[] values\n");

static const char* kTFMessageDef =
    "geometry_msgs/TransformStamped[] transforms\n"
    "================\n"
    "MSG: geometry_msgs/TransformStamped\n"
    "std_msgs/Header header\nstring child_frame_id\n"
    "geometry_msgs/Transform transform\n"
    "================\n"
    "MSG: std_msgs/Header\n"
    "builtin_interfaces/Time stamp\nstring frame_id\n"
    "================\n"
    "MSG: builtin_interfaces/Time\n"
    "int32 sec\nuint32 nanosec\n"
    "================\n"
    "MSG: geometry_msgs/Transform\n"
    "geometry_msgs/Vector3 translation\n"
    "geometry_msgs/Quaternion rotation\n"
    "================\n"
    "MSG: geometry_msgs/Vector3\n"
    "float64 x\nfloat64 y\nfloat64 z\n"
    "================\n"
    "MSG: geometry_msgs/Quaternion\n"
    "float64 x\nfloat64 y\nfloat64 z\nfloat64 w\n";

TEST(RosParserTest, QuaternionRPY) {
  // Identity quaternion (0,0,0,1) → RPY all zeros.
  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.bindSchema("geometry_msgs/Pose", kPoseDef));

  auto payload = serializeCdr([](RosMsgParser::NanoCDR_Serializer& enc) {
    serializeVector3(enc, 1.0, 2.0, 3.0);          // position
    serializeQuaternion(enc, 0.0, 0.0, 0.0, 1.0);  // identity quaternion
  });

  ASSERT_TRUE(f.parse(payload));
  ASSERT_EQ(f.recorder.rows().size(), 1u);

  auto* roll = findField(f.recorder.rows()[0], "/orientation/roll");
  auto* pitch = findField(f.recorder.rows()[0], "/orientation/pitch");
  auto* yaw = findField(f.recorder.rows()[0], "/orientation/yaw");
  ASSERT_NE(roll, nullptr);
  ASSERT_NE(pitch, nullptr);
  ASSERT_NE(yaw, nullptr);
  EXPECT_NEAR(roll->numeric, 0.0, 1e-10);
  EXPECT_NEAR(pitch->numeric, 0.0, 1e-10);
  EXPECT_NEAR(yaw->numeric, 0.0, 1e-10);

  // Also check position fields.
  auto* px = findField(f.recorder.rows()[0], "/position/x");
  ASSERT_NE(px, nullptr);
  EXPECT_DOUBLE_EQ(px->numeric, 1.0);
}

TEST(RosParserTest, PoseWithRPY) {
  // 90-degree rotation around Z: quaternion (0, 0, sin(45°), cos(45°))
  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.bindSchema("geometry_msgs/Pose", kPoseDef));

  double angle = std::numbers::pi / 2.0;
  double qz = std::sin(angle / 2.0);
  double qw = std::cos(angle / 2.0);

  auto payload = serializeCdr([&](RosMsgParser::NanoCDR_Serializer& enc) {
    serializeVector3(enc, 10.0, 20.0, 30.0);
    serializeQuaternion(enc, 0.0, 0.0, qz, qw);
  });

  ASSERT_TRUE(f.parse(payload));
  auto* yaw = findField(f.recorder.rows()[0], "/orientation/yaw");
  ASSERT_NE(yaw, nullptr);
  EXPECT_NEAR(yaw->numeric, std::numbers::pi / 2.0, 1e-10);

  auto* roll = findField(f.recorder.rows()[0], "/orientation/roll");
  EXPECT_NEAR(roll->numeric, 0.0, 1e-10);

  // Check all 7 quaternion + RPY fields exist.
  EXPECT_NE(findField(f.recorder.rows()[0], "/orientation/x"), nullptr);
  EXPECT_NE(findField(f.recorder.rows()[0], "/orientation/y"), nullptr);
  EXPECT_NE(findField(f.recorder.rows()[0], "/orientation/z"), nullptr);
  EXPECT_NE(findField(f.recorder.rows()[0], "/orientation/w"), nullptr);
  EXPECT_NE(findField(f.recorder.rows()[0], "/orientation/pitch"), nullptr);
}

// A truncated message whose scalar (void) handler reads past the end must fail cleanly, not
// std::terminate: wrapVoidHandler(), unlike the object handlers, is the C-ABI-facing entry of the
// scalar route and must catch the CDR decode throw before it crosses the noexcept trampoline. Here
// geometry_msgs/Pose carries only position (3 doubles), so handlePose throws reading the orientation.
TEST(RosParserTest, TruncatedScalarMessageDoesNotTerminate) {
  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.bindSchema("geometry_msgs/Pose", kPoseDef));

  auto payload = serializeCdr([](RosMsgParser::NanoCDR_Serializer& enc) {
    serializeVector3(enc, 1.0, 2.0, 3.0);  // position only; orientation truncated away
  });

  EXPECT_FALSE(f.parse(payload)) << "truncated scalar message must fail cleanly, not terminate";
}

// A message the generic route cannot deserialize is a parse error, not an empty record. The bytes come
// from a real MCAP whose writer aligned the float64 to 4 instead of 8 (CDR alignment is counted after
// the 4-byte encapsulation header), so the read of `value` runs past the end.
TEST(RosParserTest, UndecodableGenericMessageIsAParseError) {
  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.bindSchema("pkg/StampedValue", "int32 sec\nuint32 nanosec\nstring frame_id\nfloat64 value\n"));

  const std::vector<uint8_t> misaligned = {0x00, 0x01, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                                           0x00, 0x07, 0x00, 0x00, 0x00, 's',  'e',  'n',  's',  'o',  'r',
                                           0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x34, 0x40};
  const auto status = f.handle.parse(1000, PJ::Span<const uint8_t>(misaligned.data(), misaligned.size()));
  ASSERT_FALSE(status.has_value());
  EXPECT_FALSE(status.error().empty());
  EXPECT_TRUE(f.recorder.rows().empty());
}

TEST(RosParserTest, ImuRPY) {
  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.bindSchema("sensor_msgs/Imu", kImuDef));

  auto payload = serializeCdr([](RosMsgParser::NanoCDR_Serializer& enc) {
    serializeHeader(enc, 100, 500000000, "imu_frame");
    serializeQuaternion(enc, 0.0, 0.0, 0.0, 1.0);  // identity
    // orientation_covariance: 9 doubles
    for (int i = 0; i < 9; i++) {
      enc.serialize(RosMsgParser::FLOAT64, RosMsgParser::Variant(static_cast<double>(i + 1)));
    }
    serializeVector3(enc, 0.1, 0.2, 0.3);  // angular_velocity
    for (int i = 0; i < 9; i++) {
      enc.serialize(RosMsgParser::FLOAT64, RosMsgParser::Variant(0.0));
    }
    serializeVector3(enc, 9.8, 0.0, 0.0);  // linear_acceleration
    for (int i = 0; i < 9; i++) {
      enc.serialize(RosMsgParser::FLOAT64, RosMsgParser::Variant(0.0));
    }
  });

  ASSERT_TRUE(f.parse(payload));
  ASSERT_EQ(f.recorder.rows().size(), 1u);

  // RPY from identity quaternion.
  auto* roll = findField(f.recorder.rows()[0], "/orientation/roll");
  ASSERT_NE(roll, nullptr);
  EXPECT_NEAR(roll->numeric, 0.0, 1e-10);

  // Header stamp.
  auto* stamp = findField(f.recorder.rows()[0], "/header/stamp");
  ASSERT_NE(stamp, nullptr);
  EXPECT_NEAR(stamp->numeric, 100.5, 1e-6);

  // Covariance upper-triangle: 3x3 → 6 entries.
  auto* cov00 = findField(f.recorder.rows()[0], "/orientation_covariance/[0;0]");
  ASSERT_NE(cov00, nullptr);
  EXPECT_DOUBLE_EQ(cov00->numeric, 1.0);

  auto* cov01 = findField(f.recorder.rows()[0], "/orientation_covariance/[0;1]");
  ASSERT_NE(cov01, nullptr);
  EXPECT_DOUBLE_EQ(cov01->numeric, 2.0);

  auto* cov22 = findField(f.recorder.rows()[0], "/orientation_covariance/[2;2]");
  ASSERT_NE(cov22, nullptr);
  EXPECT_DOUBLE_EQ(cov22->numeric, 9.0);

  // Angular velocity.
  auto* ang_x = findField(f.recorder.rows()[0], "/angular_velocity/x");
  ASSERT_NE(ang_x, nullptr);
  EXPECT_DOUBLE_EQ(ang_x->numeric, 0.1);

  // Linear acceleration.
  auto* lin_x = findField(f.recorder.rows()[0], "/linear_acceleration/x");
  ASSERT_NE(lin_x, nullptr);
  EXPECT_DOUBLE_EQ(lin_x->numeric, 9.8);
}

TEST(RosParserTest, EmbeddedTimestamp) {
  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.handle.loadConfig(R"({"use_embedded_timestamp":true})"));
  ASSERT_TRUE(f.bindSchema("geometry_msgs/PoseStamped", kPoseStampedDef));

  auto payload = serializeCdr([](RosMsgParser::NanoCDR_Serializer& enc) {
    serializeHeader(enc, 42, 500000000, "base");
    serializeVector3(enc, 1.0, 2.0, 3.0);
    serializeQuaternion(enc, 0.0, 0.0, 0.0, 1.0);
  });

  ASSERT_TRUE(f.parse(payload, /*host_ts=*/1000));
  ASSERT_EQ(f.recorder.rows().size(), 1u);
  // Embedded timestamp: 42 sec + 500000000 nsec = 42.5 sec = 42500000000 ns.
  EXPECT_EQ(f.recorder.rows()[0].timestamp, 42500000000LL);
}

TEST(RosParserTest, EmbeddedTimestampDisabled) {
  RosParserFixture f;
  f.setUp();
  // Default: use_embedded_timestamp = false.
  ASSERT_TRUE(f.bindSchema("geometry_msgs/PoseStamped", kPoseStampedDef));

  auto payload = serializeCdr([](RosMsgParser::NanoCDR_Serializer& enc) {
    serializeHeader(enc, 42, 500000000, "base");
    serializeVector3(enc, 1.0, 2.0, 3.0);
    serializeQuaternion(enc, 0.0, 0.0, 0.0, 1.0);
  });

  ASSERT_TRUE(f.parse(payload, /*host_ts=*/9999));
  EXPECT_EQ(f.recorder.rows()[0].timestamp, 9999);
}

TEST(RosParserTest, CovarianceUpperTriangle6x6) {
  // Imu's 3x3 covariance: 6 upper-triangle entries.
  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.bindSchema("sensor_msgs/Imu", kImuDef));

  auto payload = serializeCdr([](RosMsgParser::NanoCDR_Serializer& enc) {
    serializeHeader(enc, 0, 0, "");
    serializeQuaternion(enc, 0, 0, 0, 1);
    // orientation_covariance: 9 values row-major
    for (int i = 0; i < 9; i++) {
      enc.serialize(RosMsgParser::FLOAT64, RosMsgParser::Variant(static_cast<double>(i)));
    }
    serializeVector3(enc, 0, 0, 0);
    for (int i = 0; i < 9; i++) {
      enc.serialize(RosMsgParser::FLOAT64, RosMsgParser::Variant(0.0));
    }
    serializeVector3(enc, 0, 0, 0);
    for (int i = 0; i < 9; i++) {
      enc.serialize(RosMsgParser::FLOAT64, RosMsgParser::Variant(0.0));
    }
  });

  ASSERT_TRUE(f.parse(payload));
  // 3×3 upper triangle: [0;0]=0, [0;1]=1, [0;2]=2, [1;1]=4, [1;2]=5, [2;2]=8
  EXPECT_DOUBLE_EQ(findField(f.recorder.rows()[0], "/orientation_covariance/[0;0]")->numeric, 0.0);
  EXPECT_DOUBLE_EQ(findField(f.recorder.rows()[0], "/orientation_covariance/[0;1]")->numeric, 1.0);
  EXPECT_DOUBLE_EQ(findField(f.recorder.rows()[0], "/orientation_covariance/[0;2]")->numeric, 2.0);
  EXPECT_DOUBLE_EQ(findField(f.recorder.rows()[0], "/orientation_covariance/[1;1]")->numeric, 4.0);
  EXPECT_DOUBLE_EQ(findField(f.recorder.rows()[0], "/orientation_covariance/[1;2]")->numeric, 5.0);
  EXPECT_DOUBLE_EQ(findField(f.recorder.rows()[0], "/orientation_covariance/[2;2]")->numeric, 8.0);
  // Lower triangle entries should NOT be present.
  EXPECT_EQ(findField(f.recorder.rows()[0], "/orientation_covariance/[1;0]"), nullptr);
}

TEST(RosParserTest, Empty) {
  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.bindSchema("std_msgs/Empty", kEmptyDef));

  auto payload = serializeCdr([](RosMsgParser::NanoCDR_Serializer&) {
    // Empty message: zero bytes.
  });

  ASSERT_TRUE(f.parse(payload));
  ASSERT_EQ(f.recorder.rows().size(), 1u);
  ASSERT_EQ(f.recorder.rows()[0].fields.size(), 1u);
  EXPECT_EQ(f.recorder.rows()[0].fields[0].name, "/value");
  EXPECT_DOUBLE_EQ(f.recorder.rows()[0].fields[0].numeric, 0.0);
}

TEST(RosParserTest, JointState) {
  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.bindSchema("sensor_msgs/JointState", kJointStateDef));

  auto payload = serializeCdr([](RosMsgParser::NanoCDR_Serializer& enc) {
    serializeHeader(enc, 10, 0, "");
    // names: 3
    enc.serializeUInt32(3);
    enc.serializeString("shoulder");
    enc.serializeString("elbow");
    enc.serializeString("wrist");
    // positions: 3
    enc.serializeUInt32(3);
    enc.serialize(RosMsgParser::FLOAT64, RosMsgParser::Variant(1.0));
    enc.serialize(RosMsgParser::FLOAT64, RosMsgParser::Variant(2.0));
    enc.serialize(RosMsgParser::FLOAT64, RosMsgParser::Variant(3.0));
    // velocities: 3
    enc.serializeUInt32(3);
    enc.serialize(RosMsgParser::FLOAT64, RosMsgParser::Variant(0.1));
    enc.serialize(RosMsgParser::FLOAT64, RosMsgParser::Variant(0.2));
    enc.serialize(RosMsgParser::FLOAT64, RosMsgParser::Variant(0.3));
    // efforts: 3
    enc.serializeUInt32(3);
    enc.serialize(RosMsgParser::FLOAT64, RosMsgParser::Variant(10.0));
    enc.serialize(RosMsgParser::FLOAT64, RosMsgParser::Variant(20.0));
    enc.serialize(RosMsgParser::FLOAT64, RosMsgParser::Variant(30.0));
  });

  ASSERT_TRUE(f.parse(payload));
  ASSERT_EQ(f.recorder.rows().size(), 1u);

  EXPECT_DOUBLE_EQ(findField(f.recorder.rows()[0], "/shoulder/position")->numeric, 1.0);
  EXPECT_DOUBLE_EQ(findField(f.recorder.rows()[0], "/elbow/position")->numeric, 2.0);
  EXPECT_DOUBLE_EQ(findField(f.recorder.rows()[0], "/wrist/position")->numeric, 3.0);
  EXPECT_DOUBLE_EQ(findField(f.recorder.rows()[0], "/shoulder/velocity")->numeric, 0.1);
  EXPECT_DOUBLE_EQ(findField(f.recorder.rows()[0], "/wrist/effort")->numeric, 30.0);
}

TEST(RosParserTest, JointStatePartial) {
  // Names but no velocity/effort arrays.
  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.bindSchema("sensor_msgs/JointState", kJointStateDef));

  auto payload = serializeCdr([](RosMsgParser::NanoCDR_Serializer& enc) {
    serializeHeader(enc, 10, 0, "");
    enc.serializeUInt32(2);
    enc.serializeString("j1");
    enc.serializeString("j2");
    // positions: 2
    enc.serializeUInt32(2);
    enc.serialize(RosMsgParser::FLOAT64, RosMsgParser::Variant(1.0));
    enc.serialize(RosMsgParser::FLOAT64, RosMsgParser::Variant(2.0));
    // velocities: 0
    enc.serializeUInt32(0);
    // efforts: 0
    enc.serializeUInt32(0);
  });

  ASSERT_TRUE(f.parse(payload));
  EXPECT_DOUBLE_EQ(findField(f.recorder.rows()[0], "/j1/position")->numeric, 1.0);
  EXPECT_DOUBLE_EQ(findField(f.recorder.rows()[0], "/j2/position")->numeric, 2.0);
  // No velocity or effort fields.
  EXPECT_EQ(findField(f.recorder.rows()[0], "/j1/velocity"), nullptr);
  EXPECT_EQ(findField(f.recorder.rows()[0], "/j1/effort"), nullptr);
}

TEST(RosParserTest, JointStateWithCountBeyondPayloadIsRejected) {
  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.bindSchema("sensor_msgs/JointState", kJointStateDef));

  // A name count no payload of this size can hold: rejected as a decode error
  // before anything is sized from it.
  auto corrupt = serializeCdr([](RosMsgParser::NanoCDR_Serializer& enc) {
    serializeHeader(enc, 10, 0, "");
    enc.serializeUInt32(1u << 20);
    enc.serializeString("j1");
  });
  EXPECT_FALSE(f.parse(corrupt));
  EXPECT_TRUE(f.recorder.rows().empty());

  auto valid = serializeCdr([](RosMsgParser::NanoCDR_Serializer& enc) {
    serializeHeader(enc, 11, 0, "");
    enc.serializeUInt32(1);
    enc.serializeString("j1");
    enc.serializeUInt32(1);
    enc.serialize(RosMsgParser::FLOAT64, RosMsgParser::Variant(4.0));
    enc.serializeUInt32(0);
    enc.serializeUInt32(0);
  });
  ASSERT_TRUE(f.parse(valid));
  ASSERT_EQ(f.recorder.rows().size(), 1u);
  EXPECT_DOUBLE_EQ(findField(f.recorder.rows()[0], "/j1/position")->numeric, 4.0);
}

TEST(RosParserTest, DiagnosticArray) {
  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.bindSchema("diagnostic_msgs/DiagnosticArray", kDiagnosticArrayDef));

  auto payload = serializeCdr([](RosMsgParser::NanoCDR_Serializer& enc) {
    serializeHeader(enc, 1, 0, "");
    // 2 statuses
    enc.serializeUInt32(2);

    // Status 1: with hardware_id. Wire order is level, name, message, hardware_id.
    enc.serialize(RosMsgParser::BYTE, RosMsgParser::Variant(static_cast<uint8_t>(0)));  // level OK
    enc.serializeString("CPU Temperature");                                             // name
    enc.serializeString("OK");                                                          // message
    enc.serializeString("cpu0");                                                        // hardware_id
    // 1 key-value pair
    enc.serializeUInt32(1);
    enc.serializeString("temperature");
    enc.serializeString("65.5");

    // Status 2: no hardware_id
    enc.serialize(RosMsgParser::BYTE, RosMsgParser::Variant(static_cast<uint8_t>(1)));  // level WARN
    enc.serializeString("Battery");                                                     // name
    enc.serializeString("Low");                                                         // message
    enc.serializeString("");                                                            // hardware_id
    enc.serializeUInt32(1);
    enc.serializeString("voltage");
    enc.serializeString("11.2");
  });

  ASSERT_TRUE(f.parse(payload));
  ASSERT_EQ(f.recorder.rows().size(), 1u);

  // With hardware_id: /{hw_id}/{name}/{key}
  auto* temp = findField(f.recorder.rows()[0], "/cpu0/CPU Temperature/temperature");
  ASSERT_NE(temp, nullptr);
  EXPECT_DOUBLE_EQ(temp->numeric, 65.5);

  auto* level1 = findField(f.recorder.rows()[0], "/cpu0/CPU Temperature/level");
  ASSERT_NE(level1, nullptr);
  EXPECT_DOUBLE_EQ(level1->numeric, 0.0);

  // Without hardware_id: /{name}/{key}
  auto* voltage = findField(f.recorder.rows()[0], "/Battery/voltage");
  ASSERT_NE(voltage, nullptr);
  EXPECT_DOUBLE_EQ(voltage->numeric, 11.2);
}

// Waymo's MCAP converter declares DiagnosticStatus with `name` before `level` and
// serializes in that order. The fields are read in the order the schema declares.
TEST(RosParserTest, DiagnosticArrayFollowsTheSchemaFieldOrder) {
  const std::string name_first_def = diagnosticArrayDef(
      "string name\nbyte level\nstring message\nstring hardware_id\ndiagnostic_msgs/KeyValue[] values\n");
  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.bindSchema("diagnostic_msgs/msg/DiagnosticArray", name_first_def));

  auto payload = serializeCdr([](RosMsgParser::NanoCDR_Serializer& enc) {
    serializeHeader(enc, 1, 0, "");
    enc.serializeUInt32(1);
    enc.serializeString("Environmental Context");                                       // name
    enc.serialize(RosMsgParser::BYTE, RosMsgParser::Variant(static_cast<uint8_t>(2)));  // level ERROR
    enc.serializeString("OK");                                                          // message
    enc.serializeString("sensor");                                                      // hardware_id
    enc.serializeUInt32(1);
    enc.serializeString("rain");
    enc.serializeString("0.25");
  });

  ASSERT_TRUE(f.parse(payload));
  ASSERT_EQ(f.recorder.rows().size(), 1u);
  const auto& row = f.recorder.rows()[0];
  auto* level = findField(row, "/sensor/Environmental Context/level");
  ASSERT_NE(level, nullptr);
  EXPECT_DOUBLE_EQ(level->numeric, 2.0);
  auto* rain = findField(row, "/sensor/Environmental Context/rain");
  ASSERT_NE(rain, nullptr);
  EXPECT_DOUBLE_EQ(rain->numeric, 0.25);
}

// A DiagnosticStatus with a field the specialized reader does not know is decoded
// by the generic walker, which follows any schema, instead of desyncing.
TEST(RosParserTest, DiagnosticArrayWithAnUnknownStatusLayoutUsesTheGenericWalker) {
  const std::string extra_field_def = diagnosticArrayDef(
      "byte level\nstring name\nstring message\nstring hardware_id\nuint32 code\n"
      "diagnostic_msgs/KeyValue[] values\n");
  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.bindSchema("diagnostic_msgs/msg/DiagnosticArray", extra_field_def));

  auto payload = serializeCdr([](RosMsgParser::NanoCDR_Serializer& enc) {
    serializeHeader(enc, 1, 0, "");
    enc.serializeUInt32(1);
    enc.serialize(RosMsgParser::BYTE, RosMsgParser::Variant(static_cast<uint8_t>(1)));
    enc.serializeString("Battery");
    enc.serializeString("Low");
    enc.serializeString("");
    enc.serializeUInt32(42);  // code
    enc.serializeUInt32(0);   // no values
  });

  ASSERT_TRUE(f.parse(payload));
  ASSERT_EQ(f.recorder.rows().size(), 1u);
  const auto& row = f.recorder.rows()[0];
  EXPECT_EQ(findField(row, "/Battery/level"), nullptr) << "the specialized reader would misread this layout";
  auto* code = findField(row, "/status[0]/code");
  ASSERT_NE(code, nullptr);
  EXPECT_DOUBLE_EQ(code->numeric, 42.0);
}

// A fixed-size values array has no length prefix on the wire, so the
// specialized reader (which reads one) must not bind.
TEST(RosParserTest, DiagnosticArrayWithFixedSizeValuesUsesTheGenericWalker) {
  const std::string fixed_values_def = diagnosticArrayDef(
      "byte level\nstring name\nstring message\nstring hardware_id\ndiagnostic_msgs/KeyValue[1] values\n");
  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.bindSchema("diagnostic_msgs/msg/DiagnosticArray", fixed_values_def));

  auto payload = serializeCdr([](RosMsgParser::NanoCDR_Serializer& enc) {
    serializeHeader(enc, 1, 0, "");
    enc.serializeUInt32(1);
    enc.serialize(RosMsgParser::BYTE, RosMsgParser::Variant(static_cast<uint8_t>(1)));
    enc.serializeString("Battery");
    enc.serializeString("Low");
    enc.serializeString("");
    enc.serializeString("voltage");  // values[0], no count before it
    enc.serializeString("11.2");
  });

  ASSERT_TRUE(f.parse(payload));
  ASSERT_EQ(f.recorder.rows().size(), 1u);
  EXPECT_EQ(findField(f.recorder.rows()[0], "/Battery/level"), nullptr);
}

// The ros2idl form of the standard layout (octet level, constants in their own
// module) keeps the specialized reader.
TEST(RosParserTest, DiagnosticArrayIdlStandardLayoutStaysSpecialized) {
  const auto section = [](const std::string& name, const std::string& body) {
    return std::string(80, '=') + "\nIDL: " + name + "\n" + body;
  };
  const std::string idl =
      section(
          "diagnostic_msgs/msg/DiagnosticArray",
          "#include \"diagnostic_msgs/msg/DiagnosticStatus.idl\"\n#include \"std_msgs/msg/Header.idl\"\n"
          "module diagnostic_msgs {\n  module msg {\n    struct DiagnosticArray {\n"
          "      std_msgs::msg::Header header;\n"
          "      sequence<diagnostic_msgs::msg::DiagnosticStatus> status;\n    };\n  };\n};\n") +
      section(
          "diagnostic_msgs/msg/DiagnosticStatus",
          "#include \"diagnostic_msgs/msg/KeyValue.idl\"\n"
          "module diagnostic_msgs {\n  module msg {\n    module DiagnosticStatus_Constants {\n"
          "      const octet OK = 0;\n      const octet WARN = 1;\n    };\n    struct DiagnosticStatus {\n"
          "      octet level;\n      string name;\n      string message;\n      string hardware_id;\n"
          "      sequence<diagnostic_msgs::msg::KeyValue> values;\n    };\n  };\n};\n") +
      section(
          "diagnostic_msgs/msg/KeyValue",
          "module diagnostic_msgs {\n  module msg {\n    struct KeyValue {\n"
          "      string key;\n      string value;\n    };\n  };\n};\n") +
      section(
          "std_msgs/msg/Header",
          "#include \"builtin_interfaces/msg/Time.idl\"\n"
          "module std_msgs {\n  module msg {\n    struct Header {\n"
          "      builtin_interfaces::msg::Time stamp;\n      string frame_id;\n    };\n  };\n};\n") +
      section(
          "builtin_interfaces/msg/Time",
          "module builtin_interfaces {\n  module msg {\n    struct Time {\n"
          "      int32 sec;\n      uint32 nanosec;\n    };\n  };\n};\n");
  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.bindSchema("diagnostic_msgs/msg/DiagnosticArray", idl, "ros2idl"));

  auto payload = serializeCdr([](RosMsgParser::NanoCDR_Serializer& enc) {
    serializeHeader(enc, 1, 0, "");
    enc.serializeUInt32(1);
    enc.serialize(RosMsgParser::BYTE, RosMsgParser::Variant(static_cast<uint8_t>(2)));
    enc.serializeString("Battery");
    enc.serializeString("Low");
    enc.serializeString("hw");
    enc.serializeUInt32(1);
    enc.serializeString("voltage");
    enc.serializeString("11.2");
  });

  ASSERT_TRUE(f.parse(payload));
  ASSERT_EQ(f.recorder.rows().size(), 1u);
  auto* level = findField(f.recorder.rows()[0], "/hw/Battery/level");
  ASSERT_NE(level, nullptr) << "not decoded by the specialized reader";
  EXPECT_DOUBLE_EQ(level->numeric, 2.0);
}

TEST(RosParserTest, DiagnosticArrayRepeatedAndEmptyKeys) {
  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.bindSchema("diagnostic_msgs/DiagnosticArray", kDiagnosticArrayDef));

  auto payload = serializeCdr([](RosMsgParser::NanoCDR_Serializer& enc) {
    serializeHeader(enc, 1, 0, "");
    enc.serializeUInt32(1);
    enc.serialize(RosMsgParser::BYTE, RosMsgParser::Variant(static_cast<uint8_t>(0)));
    enc.serializeString("Network Status");
    enc.serializeString("OK");
    enc.serializeString("");
    enc.serializeUInt32(4);
    enc.serializeString("Interface Name");
    enc.serializeString("eth0");
    enc.serializeString("");  // padding entry
    enc.serializeString("");
    enc.serializeString("Interface Name");
    enc.serializeString("wlan0");
    enc.serializeString("MTU");
    enc.serializeString("1500");
  });

  ASSERT_TRUE(f.parse(payload));
  ASSERT_EQ(f.recorder.rows().size(), 1u);
  const auto& row = f.recorder.rows()[0];
  EXPECT_NE(findField(row, "/Network Status/Interface Name"), nullptr);
  EXPECT_NE(findField(row, "/Network Status/Interface Name[1]"), nullptr);
  EXPECT_EQ(findField(row, "/Network Status/"), nullptr);
  auto* mtu = findField(row, "/Network Status/MTU");
  ASSERT_NE(mtu, nullptr);
  EXPECT_DOUBLE_EQ(mtu->numeric, 1500.0);
}

TEST(RosParserTest, TFMessage) {
  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.bindSchema("tf2_msgs/TFMessage", kTFMessageDef));

  auto payload = serializeCdr([](RosMsgParser::NanoCDR_Serializer& enc) {
    // 2 transforms
    enc.serializeUInt32(2);

    // Transform 1: world → base_link
    serializeHeader(enc, 1, 0, "world");
    enc.serializeString("base_link");
    serializeVector3(enc, 1.0, 0.0, 0.0);          // translation
    serializeQuaternion(enc, 0.0, 0.0, 0.0, 1.0);  // rotation (identity)

    // Transform 2: base_link → sensor
    serializeHeader(enc, 1, 0, "base_link");
    enc.serializeString("sensor");
    serializeVector3(enc, 0.0, 0.5, 0.0);
    serializeQuaternion(enc, 0.0, 0.0, 0.0, 1.0);
  });

  ASSERT_TRUE(f.parse(payload));
  ASSERT_EQ(f.recorder.rows().size(), 1u);

  auto* tx = findField(f.recorder.rows()[0], "/world/base_link/translation/x");
  ASSERT_NE(tx, nullptr);
  EXPECT_DOUBLE_EQ(tx->numeric, 1.0);

  auto* ty = findField(f.recorder.rows()[0], "/base_link/sensor/translation/y");
  ASSERT_NE(ty, nullptr);
  EXPECT_DOUBLE_EQ(ty->numeric, 0.5);

  // RPY fields from identity quaternion.
  auto* roll = findField(f.recorder.rows()[0], "/world/base_link/rotation/roll");
  ASSERT_NE(roll, nullptr);
  EXPECT_NEAR(roll->numeric, 0.0, 1e-10);
}

TEST(RosParserTest, TFMessageProducesFrameTransformsObject) {
  RosParserFixture f;
  f.setUp();

  const std::string def(kTFMessageDef);
  const PJ::Span<const uint8_t> def_span(reinterpret_cast<const uint8_t*>(def.data()), def.size());

  ASSERT_TRUE(f.bindSchema("tf2_msgs/TFMessage", kTFMessageDef));

  // TF advertises the canonical-object route alongside its scalars, so it lands
  // in BOTH the datastore (the TFMessage scalar test above) and the objectstore.
  EXPECT_EQ(f.handle.classifySchema("tf2_msgs/TFMessage", def_span), PJ::sdk::BuiltinObjectType::kFrameTransforms);

  auto payload = serializeCdr([](RosMsgParser::NanoCDR_Serializer& enc) {
    enc.serializeUInt32(2);
    serializeHeader(enc, 1, 500, "world");  // stamp = 1 s + 500 ns
    enc.serializeString("base_link");
    serializeVector3(enc, 1.0, 2.0, 3.0);
    serializeQuaternion(enc, 0.0, 0.0, 0.0, 1.0);
    serializeHeader(enc, 2, 0, "base_link");  // stamp = 2 s
    enc.serializeString("sensor");
    serializeVector3(enc, 4.0, 5.0, 6.0);
    serializeQuaternion(enc, 0.0, 0.0, 0.707, 0.707);
  });

  // The object route is the in-process C++ path: the host calls parseObject on
  // the MessageParserPluginBase* directly (the C ABI vtable carries only the
  // scalar parse() slot). context() hands back that base pointer.
  auto* base = static_cast<PJ::MessageParserPluginBase*>(f.handle.context());
  ASSERT_NE(base, nullptr);

  const PJ::sdk::PayloadView view{PJ::Span<const uint8_t>(payload.data(), payload.size()), {}};
  auto rec = base->parseObject(1000, view);
  ASSERT_TRUE(rec.has_value());

  const auto* ft = pj_compat::getBuiltinObject<PJ::sdk::FrameTransforms>(rec->object);
  ASSERT_NE(ft, nullptr);
  ASSERT_EQ(ft->transforms.size(), 2u);

  // Both transforms carry a non-zero Header.stamp and the parser is in its default
  // mode (use_embedded_timestamp OFF), so each per-sample timestamp is overridden
  // onto the 1000 ns MCAP message clock the 3D scene scrubs on. The raw
  // Header.stamps (1'000'000'500, 2'000'000'000) are intentionally not used here —
  // a bag recorded across unsynchronized clocks would otherwise drift the TF buffer
  // out of sync with point clouds.
  EXPECT_EQ(ft->transforms[0].parent_frame_id, "world");
  EXPECT_EQ(ft->transforms[0].child_frame_id, "base_link");
  EXPECT_EQ(ft->transforms[0].timestamp_ns, 1000);
  EXPECT_DOUBLE_EQ(ft->transforms[0].translation.x, 1.0);
  EXPECT_DOUBLE_EQ(ft->transforms[0].translation.z, 3.0);
  EXPECT_DOUBLE_EQ(ft->transforms[0].rotation.w, 1.0);

  EXPECT_EQ(ft->transforms[1].parent_frame_id, "base_link");
  EXPECT_EQ(ft->transforms[1].child_frame_id, "sensor");
  EXPECT_EQ(ft->transforms[1].timestamp_ns, 1000);
  EXPECT_DOUBLE_EQ(ft->transforms[1].translation.y, 5.0);
  EXPECT_DOUBLE_EQ(ft->transforms[1].rotation.z, 0.707);
}

// A single /tf message can batch a static edge (unset, zero Header.stamp) with a
// dynamic one. The two are resolved independently, per transform: a zero stamp is
// preserved (a single sample that must hold for every query time), a non-zero stamp
// is overridden onto the message clock.
TEST(RosParserTest, TFMessageZeroStampStaysStaticNonZeroOverridden) {
  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.bindSchema("tf2_msgs/TFMessage", kTFMessageDef));

  auto payload = serializeCdr([](RosMsgParser::NanoCDR_Serializer& enc) {
    enc.serializeUInt32(2);
    serializeHeader(enc, 0, 0, "map");  // zero stamp -> static, kept as 0
    enc.serializeString("odom");
    serializeVector3(enc, 1.0, 2.0, 3.0);
    serializeQuaternion(enc, 0.0, 0.0, 0.0, 1.0);
    serializeHeader(enc, 3, 0, "odom");  // non-zero -> overridden to message time
    enc.serializeString("base_link");
    serializeVector3(enc, 4.0, 5.0, 6.0);
    serializeQuaternion(enc, 0.0, 0.0, 0.0, 1.0);
  });

  auto* base = static_cast<PJ::MessageParserPluginBase*>(f.handle.context());
  ASSERT_NE(base, nullptr);
  const PJ::sdk::PayloadView view{PJ::Span<const uint8_t>(payload.data(), payload.size()), {}};
  auto rec = base->parseObject(7777, view);
  ASSERT_TRUE(rec.has_value());

  const auto* ft = pj_compat::getBuiltinObject<PJ::sdk::FrameTransforms>(rec->object);
  ASSERT_NE(ft, nullptr);
  ASSERT_EQ(ft->transforms.size(), 2u);
  EXPECT_EQ(ft->transforms[0].timestamp_ns, 0);     // static: zero stamp preserved
  EXPECT_EQ(ft->transforms[1].timestamp_ns, 7777);  // dynamic: message time
}

// With "use embedded timestamp" ON the toggle wins: every transform keeps its raw
// Header.stamp, exactly as other message types honor the same option.
TEST(RosParserTest, TFMessageEmbeddedTimestampKeepsHeaderStamp) {
  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.bindSchema("tf2_msgs/TFMessage", kTFMessageDef));

  // Enable use_embedded_timestamp (schema_encoding falls back to ros2msg, matching
  // the bindSchema above) — same idiom as LaserScanRealCdrMessageFromBag.
  ASSERT_TRUE(f.handle.loadConfig(R"({"use_embedded_timestamp":true})").has_value());

  auto payload = serializeCdr([](RosMsgParser::NanoCDR_Serializer& enc) {
    enc.serializeUInt32(2);
    serializeHeader(enc, 1, 500, "world");  // stamp = 1 s + 500 ns
    enc.serializeString("base_link");
    serializeVector3(enc, 1.0, 2.0, 3.0);
    serializeQuaternion(enc, 0.0, 0.0, 0.0, 1.0);
    serializeHeader(enc, 2, 0, "base_link");  // stamp = 2 s
    enc.serializeString("sensor");
    serializeVector3(enc, 4.0, 5.0, 6.0);
    serializeQuaternion(enc, 0.0, 0.0, 0.0, 1.0);
  });

  auto* base = static_cast<PJ::MessageParserPluginBase*>(f.handle.context());
  ASSERT_NE(base, nullptr);
  const PJ::sdk::PayloadView view{PJ::Span<const uint8_t>(payload.data(), payload.size()), {}};
  auto rec = base->parseObject(1000, view);
  ASSERT_TRUE(rec.has_value());

  const auto* ft = pj_compat::getBuiltinObject<PJ::sdk::FrameTransforms>(rec->object);
  ASSERT_NE(ft, nullptr);
  ASSERT_EQ(ft->transforms.size(), 2u);
  EXPECT_EQ(ft->transforms[0].timestamp_ns, 1'000'000'500);  // header stamp preserved
  EXPECT_EQ(ft->transforms[1].timestamp_ns, 2'000'000'000);
}

TEST(RosParserTest, ClassifiesTFMessageWithoutLoadConfig) {
  RosParserFixture f;
  f.setUp();

  // The advertise-time shape end to end: real ROS 2 definition, "/msg/" type
  // name, and no loadConfig() before classification.
  const std::string def(kTFMessageDef);
  const PJ::Span<const uint8_t> def_span(reinterpret_cast<const uint8_t*>(def.data()), def.size());
  ASSERT_TRUE(f.bindSchemaRaw("tf2_msgs/msg/TFMessage", def));
  EXPECT_EQ(f.handle.classifySchema("tf2_msgs/msg/TFMessage", def_span), PJ::sdk::BuiltinObjectType::kFrameTransforms);
}

TEST(RosParserTest, TransformStampedProducesFrameTransformsObject) {
  static const char* kTransformStampedDef =
      "std_msgs/Header header\nstring child_frame_id\ngeometry_msgs/Transform transform\n"
      "================\nMSG: std_msgs/Header\nbuiltin_interfaces/Time stamp\nstring frame_id\n"
      "================\nMSG: builtin_interfaces/Time\nint32 sec\nuint32 nanosec\n"
      "================\nMSG: geometry_msgs/Transform\n"
      "geometry_msgs/Vector3 translation\ngeometry_msgs/Quaternion rotation\n"
      "================\nMSG: geometry_msgs/Vector3\nfloat64 x\nfloat64 y\nfloat64 z\n"
      "================\nMSG: geometry_msgs/Quaternion\nfloat64 x\nfloat64 y\nfloat64 z\nfloat64 w\n";

  RosParserFixture f;
  f.setUp();
  const std::string def(kTransformStampedDef);
  const PJ::Span<const uint8_t> def_span(reinterpret_cast<const uint8_t*>(def.data()), def.size());
  ASSERT_TRUE(f.bindSchema("geometry_msgs/TransformStamped", kTransformStampedDef));
  EXPECT_EQ(
      f.handle.classifySchema("geometry_msgs/TransformStamped", def_span),
      PJ::sdk::BuiltinObjectType::kFrameTransforms);

  auto payload = serializeCdr([](RosMsgParser::NanoCDR_Serializer& enc) {
    serializeHeader(enc, 5, 0, "odom");
    enc.serializeString("base_link");
    serializeVector3(enc, 1.0, 2.0, 3.0);
    serializeQuaternion(enc, 0.0, 0.0, 0.0, 1.0);
  });

  auto* base = static_cast<PJ::MessageParserPluginBase*>(f.handle.context());
  ASSERT_NE(base, nullptr);
  const PJ::sdk::PayloadView view{PJ::Span<const uint8_t>(payload.data(), payload.size()), {}};
  auto rec = base->parseObject(999, view);
  ASSERT_TRUE(rec.has_value());

  const auto* ft = pj_compat::getBuiltinObject<PJ::sdk::FrameTransforms>(rec->object);
  ASSERT_NE(ft, nullptr);
  ASSERT_EQ(ft->transforms.size(), 1u);
  EXPECT_EQ(ft->transforms[0].parent_frame_id, "odom");
  EXPECT_EQ(ft->transforms[0].child_frame_id, "base_link");
  // Non-zero Header.stamp (5 s), default mode: overridden onto the 999 ns message
  // clock (same resolution as /tf — parseTransformStampedObject shares the handler).
  EXPECT_EQ(ft->transforms[0].timestamp_ns, 999);
  EXPECT_DOUBLE_EQ(ft->transforms[0].translation.z, 3.0);
  EXPECT_DOUBLE_EQ(ft->transforms[0].rotation.w, 1.0);
}

TEST(RosParserTest, OccupancyGridProducesObject) {
  static const char* kOccupancyGridDef =
      "std_msgs/Header header\nnav_msgs/MapMetaData info\nint8[] data\n"
      "================\nMSG: std_msgs/Header\nbuiltin_interfaces/Time stamp\nstring frame_id\n"
      "================\nMSG: builtin_interfaces/Time\nint32 sec\nuint32 nanosec\n"
      "================\nMSG: nav_msgs/MapMetaData\n"
      "builtin_interfaces/Time map_load_time\nfloat32 resolution\nuint32 width\nuint32 height\n"
      "geometry_msgs/Pose origin\n"
      "================\nMSG: geometry_msgs/Pose\n"
      "geometry_msgs/Point position\ngeometry_msgs/Quaternion orientation\n"
      "================\nMSG: geometry_msgs/Point\nfloat64 x\nfloat64 y\nfloat64 z\n"
      "================\nMSG: geometry_msgs/Quaternion\nfloat64 x\nfloat64 y\nfloat64 z\nfloat64 w\n";

  RosParserFixture f;
  f.setUp();
  const std::string def(kOccupancyGridDef);
  const PJ::Span<const uint8_t> def_span(reinterpret_cast<const uint8_t*>(def.data()), def.size());
  ASSERT_TRUE(f.bindSchema("nav_msgs/OccupancyGrid", kOccupancyGridDef));
  EXPECT_EQ(f.handle.classifySchema("nav_msgs/OccupancyGrid", def_span), PJ::sdk::BuiltinObjectType::kOccupancyGrid);

  const std::vector<uint8_t> cells = {0, 50, 100, 0xFF /* -1 unknown */, 25, 75};
  auto payload = serializeCdr([&cells](RosMsgParser::NanoCDR_Serializer& enc) {
    serializeHeader(enc, 7, 0, "map");
    enc.serialize(RosMsgParser::INT32, RosMsgParser::Variant(static_cast<int32_t>(0)));     // map_load_time.sec
    enc.serialize(RosMsgParser::UINT32, RosMsgParser::Variant(static_cast<uint32_t>(0)));   // map_load_time.nanosec
    enc.serialize(RosMsgParser::FLOAT32, RosMsgParser::Variant(static_cast<float>(0.05)));  // resolution
    enc.serializeUInt32(3);                                                                 // width
    enc.serializeUInt32(2);                                                                 // height
    serializeVector3(enc, 1.0, 2.0, 0.0);                                                   // origin.position
    serializeQuaternion(enc, 0.0, 0.0, 0.0, 1.0);                                           // origin.orientation
    enc.serializeUInt32(static_cast<uint32_t>(cells.size()));
    for (uint8_t c : cells) {
      enc.serialize(RosMsgParser::INT8, RosMsgParser::Variant(static_cast<int8_t>(c)));
    }
  });

  auto* base = static_cast<PJ::MessageParserPluginBase*>(f.handle.context());
  ASSERT_NE(base, nullptr);
  const PJ::sdk::PayloadView view{PJ::Span<const uint8_t>(payload.data(), payload.size()), {}};
  auto rec = base->parseObject(1234, view);
  ASSERT_TRUE(rec.has_value());

  const auto* grid = pj_compat::getBuiltinObject<PJ::sdk::OccupancyGrid>(rec->object);
  ASSERT_NE(grid, nullptr);
  EXPECT_EQ(grid->frame_id, "map");
  EXPECT_EQ(grid->width, 3u);
  EXPECT_EQ(grid->height, 2u);
  EXPECT_NEAR(grid->resolution, 0.05, 1e-6);
  EXPECT_DOUBLE_EQ(grid->origin.position.x, 1.0);
  EXPECT_DOUBLE_EQ(grid->origin.position.y, 2.0);
  EXPECT_DOUBLE_EQ(grid->origin.orientation.w, 1.0);
  ASSERT_EQ(grid->data.size(), cells.size());
  for (size_t i = 0; i < cells.size(); ++i) {
    EXPECT_EQ(grid->data.data()[i], cells[i]);
  }
}

TEST(RosParserTest, CameraInfoProducesObject) {
  static const char* kCameraInfoDef =
      "std_msgs/Header header\nuint32 height\nuint32 width\nstring distortion_model\n"
      "float64[] d\nfloat64[9] k\nfloat64[9] r\nfloat64[12] p\n"
      "uint32 binning_x\nuint32 binning_y\nsensor_msgs/RegionOfInterest roi\n"
      "================\nMSG: std_msgs/Header\nbuiltin_interfaces/Time stamp\nstring frame_id\n"
      "================\nMSG: builtin_interfaces/Time\nint32 sec\nuint32 nanosec\n"
      "================\nMSG: sensor_msgs/RegionOfInterest\n"
      "uint32 x_offset\nuint32 y_offset\nuint32 height\nuint32 width\nbool do_rectify\n";

  RosParserFixture f;
  f.setUp();
  const std::string def(kCameraInfoDef);
  const PJ::Span<const uint8_t> def_span(reinterpret_cast<const uint8_t*>(def.data()), def.size());
  ASSERT_TRUE(f.bindSchema("sensor_msgs/CameraInfo", kCameraInfoDef));
  EXPECT_EQ(f.handle.classifySchema("sensor_msgs/CameraInfo", def_span), PJ::sdk::BuiltinObjectType::kCameraInfo);

  const std::vector<double> kD = {0.1, 0.2, 0.3, 0.4, 0.5};
  const std::vector<double> kK = {500.0, 0.0, 320.0, 0.0, 500.0, 240.0, 0.0, 0.0, 1.0};
  const std::vector<double> kR = {1, 0, 0, 0, 1, 0, 0, 0, 1};
  const std::vector<double> kP = {500.0, 0, 320.0, 0, 0, 500.0, 240.0, 0, 0, 0, 1.0, 0};

  // parseCameraInfo reads positionally and stops after P, so the payload need
  // only carry header..P (binning/roi are skipped by the single-message decode).
  auto payload = serializeCdr([&](RosMsgParser::NanoCDR_Serializer& enc) {
    serializeHeader(enc, 5, 0, "camera_optical");
    enc.serializeUInt32(480);  // height
    enc.serializeUInt32(640);  // width
    enc.serializeString("plumb_bob");
    enc.serializeUInt32(static_cast<uint32_t>(kD.size()));  // D is a float64[] sequence
    for (double d : kD) {
      enc.serialize(RosMsgParser::FLOAT64, RosMsgParser::Variant(d));
    }
    for (double k : kK) {  // K/R/P are fixed arrays — no count
      enc.serialize(RosMsgParser::FLOAT64, RosMsgParser::Variant(k));
    }
    for (double r : kR) {
      enc.serialize(RosMsgParser::FLOAT64, RosMsgParser::Variant(r));
    }
    for (double p : kP) {
      enc.serialize(RosMsgParser::FLOAT64, RosMsgParser::Variant(p));
    }
  });

  auto* base = static_cast<PJ::MessageParserPluginBase*>(f.handle.context());
  ASSERT_NE(base, nullptr);
  const PJ::sdk::PayloadView view{PJ::Span<const uint8_t>(payload.data(), payload.size()), {}};
  auto rec = base->parseObject(1234, view);
  ASSERT_TRUE(rec.has_value());

  const auto* ci = pj_compat::getBuiltinObject<PJ::sdk::CameraInfo>(rec->object);
  ASSERT_NE(ci, nullptr);
  EXPECT_EQ(ci->frame_id, "camera_optical");
  EXPECT_EQ(ci->width, 640u);
  EXPECT_EQ(ci->height, 480u);
  EXPECT_EQ(ci->distortion_model, "plumb_bob");
  ASSERT_EQ(ci->D.size(), 5u);
  EXPECT_DOUBLE_EQ(ci->D[0], 0.1);
  EXPECT_DOUBLE_EQ(ci->D[4], 0.5);
  EXPECT_DOUBLE_EQ(ci->K[0], 500.0);
  EXPECT_DOUBLE_EQ(ci->K[2], 320.0);  // cx
  EXPECT_DOUBLE_EQ(ci->R[0], 1.0);
  EXPECT_DOUBLE_EQ(ci->P[0], 500.0);
  EXPECT_DOUBLE_EQ(ci->P[5], 500.0);  // fy
}

// Full nested .msg definition for yolo_msgs/DetectionArray (mgonzs13/yolo_ros).
// Field order here must match what parseYoloDetectionArray reads positionally.
static const char* kYoloDetectionArrayDef =
    "std_msgs/Header header\nyolo_msgs/Detection[] detections\n"
    "================\nMSG: std_msgs/Header\nbuiltin_interfaces/Time stamp\nstring frame_id\n"
    "================\nMSG: builtin_interfaces/Time\nint32 sec\nuint32 nanosec\n"
    "================\nMSG: yolo_msgs/Detection\n"
    "int32 class_id\nstring class_name\nfloat64 score\nstring id\n"
    "yolo_msgs/BoundingBox2D bbox\nyolo_msgs/BoundingBox3D bbox3d\nyolo_msgs/Mask mask\n"
    "yolo_msgs/KeyPoint2DArray keypoints\nyolo_msgs/KeyPoint3DArray keypoints3d\n"
    "================\nMSG: yolo_msgs/BoundingBox2D\nyolo_msgs/Pose2D center\nyolo_msgs/Vector2 size\n"
    "================\nMSG: yolo_msgs/Pose2D\nyolo_msgs/Point2D position\nfloat64 theta\n"
    "================\nMSG: yolo_msgs/Point2D\nfloat64 x\nfloat64 y\n"
    "================\nMSG: yolo_msgs/Vector2\nfloat64 x\nfloat64 y\n"
    "================\nMSG: yolo_msgs/BoundingBox3D\ngeometry_msgs/Pose center\ngeometry_msgs/Vector3 size\nstring "
    "frame_id\n"
    "================\nMSG: geometry_msgs/Pose\ngeometry_msgs/Point position\ngeometry_msgs/Quaternion orientation\n"
    "================\nMSG: geometry_msgs/Point\nfloat64 x\nfloat64 y\nfloat64 z\n"
    "================\nMSG: geometry_msgs/Quaternion\nfloat64 x\nfloat64 y\nfloat64 z\nfloat64 w\n"
    "================\nMSG: geometry_msgs/Vector3\nfloat64 x\nfloat64 y\nfloat64 z\n"
    "================\nMSG: yolo_msgs/Mask\nint32 height\nint32 width\nyolo_msgs/Point2D[] data\n"
    "================\nMSG: yolo_msgs/KeyPoint2DArray\nyolo_msgs/KeyPoint2D[] data\n"
    "================\nMSG: yolo_msgs/KeyPoint2D\nint32 id\nyolo_msgs/Point2D point\nfloat64 score\n"
    "================\nMSG: yolo_msgs/KeyPoint3DArray\nyolo_msgs/KeyPoint3D[] data\nstring frame_id\n"
    "================\nMSG: yolo_msgs/KeyPoint3D\nint32 id\ngeometry_msgs/Point point\nfloat64 score\n";

namespace {

void serializeF64(RosMsgParser::NanoCDR_Serializer& enc, double v) {
  enc.serialize(RosMsgParser::FLOAT64, RosMsgParser::Variant(v));
}
void serializeI32(RosMsgParser::NanoCDR_Serializer& enc, int32_t v) {
  enc.serialize(RosMsgParser::INT32, RosMsgParser::Variant(v));
}

// Serializes one yolo_msgs/Detection exactly as parseYoloDetectionArray reads it.
struct YoloDet {
  int32_t class_id = 0;
  std::string class_name;
  double score = 0.0;
  double cx = 0.0, cy = 0.0, sx = 0.0, sy = 0.0;
  std::vector<std::pair<double, double>> mask;
  std::vector<std::pair<double, double>> keypoints2d;
};

void serializeYoloDetection(RosMsgParser::NanoCDR_Serializer& enc, const YoloDet& d) {
  serializeI32(enc, d.class_id);
  enc.serializeString(d.class_name);
  serializeF64(enc, d.score);
  enc.serializeString("");  // tracking id
  // bbox2d = Pose2D{Point2D{x,y}, theta} + Vector2{x,y}
  serializeF64(enc, d.cx);
  serializeF64(enc, d.cy);
  serializeF64(enc, 0.0);  // theta
  serializeF64(enc, d.sx);
  serializeF64(enc, d.sy);
  // bbox3d = Pose{Point(3)+Quaternion(4)} + Vector3(3) + frame_id
  for (int k = 0; k < 10; ++k) {
    serializeF64(enc, 0.0);
  }
  enc.serializeString("");  // bbox3d.frame_id
  // mask = int32 height + int32 width + Point2D[] data
  serializeI32(enc, 480);
  serializeI32(enc, 640);
  enc.serializeUInt32(static_cast<uint32_t>(d.mask.size()));
  for (const auto& p : d.mask) {
    serializeF64(enc, p.first);
    serializeF64(enc, p.second);
  }
  // keypoints2d = KeyPoint2D[] {int32 id, Point2D{x,y}, float64 score}
  enc.serializeUInt32(static_cast<uint32_t>(d.keypoints2d.size()));
  for (const auto& p : d.keypoints2d) {
    serializeI32(enc, 0);  // id
    serializeF64(enc, p.first);
    serializeF64(enc, p.second);
    serializeF64(enc, 0.5);  // score
  }
  // keypoints3d = KeyPoint3D[] (empty) + frame_id
  enc.serializeUInt32(0);
  enc.serializeString("");  // keypoints3d.frame_id
}

}  // namespace

TEST(RosParserTest, YoloDetectionArrayProducesImageAnnotations) {
  RosParserFixture f;
  f.setUp();
  const std::string def(kYoloDetectionArrayDef);
  const PJ::Span<const uint8_t> def_span(reinterpret_cast<const uint8_t*>(def.data()), def.size());
  ASSERT_TRUE(f.bindSchema("yolo_msgs/DetectionArray", kYoloDetectionArrayDef));
  EXPECT_EQ(
      f.handle.classifySchema("yolo_msgs/DetectionArray", def_span), PJ::sdk::BuiltinObjectType::kImageAnnotations);

  YoloDet det;
  det.class_id = 1;
  det.class_name = "person";
  det.score = 0.9;
  det.cx = 100.0;
  det.cy = 50.0;
  det.sx = 40.0;
  det.sy = 20.0;
  det.mask = {{10.0, 10.0}, {20.0, 10.0}, {15.0, 25.0}};
  det.keypoints2d = {{12.0, 13.0}, {14.0, 15.0}};

  auto payload = serializeCdr([&det](RosMsgParser::NanoCDR_Serializer& enc) {
    serializeHeader(enc, 7, 0, "camera_optical");
    enc.serializeUInt32(1);  // one detection
    serializeYoloDetection(enc, det);
  });

  auto* base = static_cast<PJ::MessageParserPluginBase*>(f.handle.context());
  ASSERT_NE(base, nullptr);
  const PJ::sdk::PayloadView view{PJ::Span<const uint8_t>(payload.data(), payload.size()), {}};
  auto rec = base->parseObject(1234, view);
  ASSERT_TRUE(rec.has_value());

  const auto* ann = pj_compat::getBuiltinObject<PJ::sdk::ImageAnnotations>(rec->object);
  ASSERT_NE(ann, nullptr);

  // The handler uses the Header.frame_id as the best-available image-topic hint.
  EXPECT_EQ(ann->image_topic, "camera_optical");

  // Box (LineLoop of 4 corners) + mask outline (LineLoop) = 2 PointsAnnotations.
  ASSERT_EQ(ann->points.size(), 2u);
  const auto& box = ann->points[0];
  EXPECT_EQ(box.topology, PJ::sdk::AnnotationTopology::kLineLoop);
  ASSERT_EQ(box.points.size(), 4u);
  EXPECT_DOUBLE_EQ(box.points[0].x, 80.0);   // cx - sx/2
  EXPECT_DOUBLE_EQ(box.points[0].y, 40.0);   // cy - sy/2
  EXPECT_DOUBLE_EQ(box.points[2].x, 120.0);  // cx + sx/2
  EXPECT_DOUBLE_EQ(box.points[2].y, 60.0);   // cy + sy/2

  const auto& mask = ann->points[1];
  EXPECT_EQ(mask.topology, PJ::sdk::AnnotationTopology::kLineLoop);
  ASSERT_EQ(mask.points.size(), 3u);
  EXPECT_DOUBLE_EQ(mask.points[0].x, 10.0);
  EXPECT_DOUBLE_EQ(mask.points[2].y, 25.0);

  // Label.
  ASSERT_EQ(ann->texts.size(), 1u);
  EXPECT_EQ(ann->texts[0].text, "person 0.90");
  EXPECT_DOUBLE_EQ(ann->texts[0].position.x, 80.0);

  // Two keypoints -> two filled circles.
  ASSERT_EQ(ann->circles.size(), 2u);
  EXPECT_DOUBLE_EQ(ann->circles[0].center.x, 12.0);
  EXPECT_DOUBLE_EQ(ann->circles[1].center.y, 15.0);
}

TEST(RosParserTest, YoloDetectionArrayBoxOnlyNoMaskNoKeypoints) {
  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.bindSchema("yolo_msgs/DetectionArray", kYoloDetectionArrayDef));

  YoloDet a;
  a.class_id = 0;
  a.class_name = "cat";
  a.score = 0.5;
  a.cx = 200.0;
  a.cy = 200.0;
  a.sx = 10.0;
  a.sy = 10.0;
  YoloDet b = a;
  b.class_name = "dog";

  auto payload = serializeCdr([&a, &b](RosMsgParser::NanoCDR_Serializer& enc) {
    serializeHeader(enc, 1, 0, "cam");
    enc.serializeUInt32(2);  // two detections
    serializeYoloDetection(enc, a);
    serializeYoloDetection(enc, b);
  });

  auto* base = static_cast<PJ::MessageParserPluginBase*>(f.handle.context());
  ASSERT_NE(base, nullptr);
  const PJ::sdk::PayloadView view{PJ::Span<const uint8_t>(payload.data(), payload.size()), {}};
  auto rec = base->parseObject(99, view);
  ASSERT_TRUE(rec.has_value());

  const auto* ann = pj_compat::getBuiltinObject<PJ::sdk::ImageAnnotations>(rec->object);
  ASSERT_NE(ann, nullptr);
  // Two detections, box only (no mask, no keypoints).
  EXPECT_EQ(ann->points.size(), 2u);
  EXPECT_EQ(ann->texts.size(), 2u);
  EXPECT_TRUE(ann->circles.empty());
  EXPECT_EQ(ann->texts[0].text, "cat 0.50");
  EXPECT_EQ(ann->texts[1].text, "dog 0.50");
}

// Scalar companion for the object-only YOLO entry. Without a parse_scalars, the
// host's eager-scalar ingest (parse() -> parseScalars) fails and aborts the push
// on any non-kPureLazy policy (e.g. live streams), silently dropping the overlay.
// The slim companion emits num_detections so the object ingests under any policy.
TEST(RosParserTest, YoloDetectionArrayScalarRouteEmitsNumDetections) {
  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.bindSchema("yolo_msgs/DetectionArray", kYoloDetectionArrayDef));

  YoloDet d;
  d.class_id = 1;
  d.class_name = "person";
  d.score = 0.9;
  d.cx = 100.0;
  d.cy = 50.0;
  d.sx = 40.0;
  d.sy = 20.0;
  auto payload = serializeCdr([&d](RosMsgParser::NanoCDR_Serializer& enc) {
    serializeHeader(enc, 7, 0, "camera_optical");
    enc.serializeUInt32(2);  // two detections
    serializeYoloDetection(enc, d);
    serializeYoloDetection(enc, d);
  });

  // parse() drives the scalar route; it would FAIL (push abort) without the
  // companion parse_scalars on this object-only schema.
  ASSERT_TRUE(f.parse(payload, 1234));
  ASSERT_EQ(f.recorder.rows().size(), 1u);
  const auto& row = f.recorder.rows()[0];
  const auto* num = PJ::sdk::testing::ParserWriteRecorder::findField(row, "num_detections");
  ASSERT_NE(num, nullptr);
  EXPECT_DOUBLE_EQ(num->numeric, 2.0);

  // The header series is emitted too.
  const auto* stamp = findField(row, "/header/stamp");
  ASSERT_NE(stamp, nullptr);
  EXPECT_DOUBLE_EQ(stamp->numeric, 7.0);

  const auto* frame_id = findField(row, "/header/frame_id");
  ASSERT_NE(frame_id, nullptr);
  EXPECT_EQ(frame_id->string_value, "camera_optical");

  EXPECT_EQ(row.fields.size(), 3u);
}

// frame_id producer: parseImage must carry Header.frame_id into the canonical
// sdk::Image so a consumer can match the image to its CameraInfo / place it in 3D.
TEST(RosParserTest, ImageObjectCarriesFrameId) {
  static const char* kImageDef =
      "std_msgs/Header header\nuint32 height\nuint32 width\nstring encoding\n"
      "uint8 is_bigendian\nuint32 step\nuint8[] data\n"
      "================\nMSG: std_msgs/Header\nbuiltin_interfaces/Time stamp\nstring frame_id\n"
      "================\nMSG: builtin_interfaces/Time\nint32 sec\nuint32 nanosec\n";

  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.bindSchema("sensor_msgs/Image", kImageDef));

  const std::vector<uint8_t> pixels = {0x10, 0x20, 0x30, 0x40};  // 2x2 mono8 = step(2) * height(2)
  auto payload = serializeCdr([&pixels](RosMsgParser::NanoCDR_Serializer& enc) {
    serializeHeader(enc, 7, 0, "camera_link");
    enc.serializeUInt32(2);  // height
    enc.serializeUInt32(2);  // width
    enc.serializeString("mono8");
    enc.serialize(RosMsgParser::UINT8, RosMsgParser::Variant(static_cast<uint8_t>(0)));  // is_bigendian
    enc.serializeUInt32(2);                                                              // step
    enc.serializeUInt32(static_cast<uint32_t>(pixels.size()));                           // uint8[] data: count
    for (uint8_t b : pixels) {
      enc.serialize(RosMsgParser::UINT8, RosMsgParser::Variant(b));
    }
  });

  auto* base = static_cast<PJ::MessageParserPluginBase*>(f.handle.context());
  ASSERT_NE(base, nullptr);
  const PJ::sdk::PayloadView view{PJ::Span<const uint8_t>(payload.data(), payload.size()), {}};
  auto rec = base->parseObject(1234, view);
  ASSERT_TRUE(rec.has_value()) << rec.error();

  const auto* img = pj_compat::getBuiltinObject<PJ::sdk::Image>(rec->object);
  ASSERT_NE(img, nullptr);
  EXPECT_EQ(img->frame_id, "camera_link");
  EXPECT_EQ(img->width, 2u);
  EXPECT_EQ(img->height, 2u);
  EXPECT_EQ(img->encoding, "mono8");
}

// A truncated sensor_msgs/Image whose data[] declares more bytes than the message carries must be
// REJECTED, not decoded into a span that runs past the payload. NanoCDR's byte-sequence reader does not
// clamp the declared length to the buffer, so readByteSequence() adds the bound check the ROS 1 path
// already has; otherwise the Image's data span would extend ~82 MB past a 48-byte payload.
TEST(RosParserTest, ImageWithTruncatedDataIsRejected) {
  static const char* kImageDef =
      "std_msgs/Header header\nuint32 height\nuint32 width\nstring encoding\n"
      "uint8 is_bigendian\nuint32 step\nuint8[] data\n"
      "================\nMSG: std_msgs/Header\nbuiltin_interfaces/Time stamp\nstring frame_id\n"
      "================\nMSG: builtin_interfaces/Time\nint32 sec\nuint32 nanosec\n";

  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.bindSchema("sensor_msgs/Image", kImageDef));

  // Declare a data[] of step*height bytes but write NONE of them: the message ends
  // right after the count. Mirrors a partially-written / corrupt bag.
  constexpr uint32_t kHeight = 20000;
  constexpr uint32_t kWidth = 4096;
  constexpr uint32_t kStep = 4096;  // mono8 -> step == width*bpp
  auto payload = serializeCdr([](RosMsgParser::NanoCDR_Serializer& enc) {
    serializeHeader(enc, 7, 0, "camera_link");
    enc.serializeUInt32(kHeight);
    enc.serializeUInt32(kWidth);
    enc.serializeString("mono8");
    enc.serialize(RosMsgParser::UINT8, RosMsgParser::Variant(static_cast<uint8_t>(0)));  // is_bigendian
    enc.serializeUInt32(kStep);
    enc.serializeUInt32(kStep * kHeight);  // data[] count -- but no bytes follow
  });

  auto* base = static_cast<PJ::MessageParserPluginBase*>(f.handle.context());
  ASSERT_NE(base, nullptr);
  const PJ::sdk::PayloadView view{PJ::Span<const uint8_t>(payload.data(), payload.size()), {}};
  auto rec = base->parseObject(1234, view);
  EXPECT_FALSE(rec.has_value()) << "truncated Image must be rejected, not decoded into an out-of-bounds span";
}

// ROS Bayer CFA images (bayer_rggb8 and friends) carry one raw mosaic sample per pixel (1 byte/pixel).
// parseImage must ACCEPT them and pass the encoding through verbatim; the viewer demosaics downstream.
TEST(RosParserTest, ImageBayerRggb8IsAccepted) {
  static const char* kImageDef =
      "std_msgs/Header header\nuint32 height\nuint32 width\nstring encoding\n"
      "uint8 is_bigendian\nuint32 step\nuint8[] data\n"
      "================\nMSG: std_msgs/Header\nbuiltin_interfaces/Time stamp\nstring frame_id\n"
      "================\nMSG: builtin_interfaces/Time\nint32 sec\nuint32 nanosec\n";

  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.bindSchema("sensor_msgs/Image", kImageDef));

  // 2x2 single-channel CFA mosaic: step(2) * height(2) == 4 bytes, bpp == 1.
  const std::vector<uint8_t> pixels = {0x11, 0x22, 0x33, 0x44};
  auto payload = serializeCdr([&pixels](RosMsgParser::NanoCDR_Serializer& enc) {
    serializeHeader(enc, 7, 0, "rgb_camera");
    enc.serializeUInt32(2);  // height
    enc.serializeUInt32(2);  // width
    enc.serializeString("bayer_rggb8");
    enc.serialize(RosMsgParser::UINT8, RosMsgParser::Variant(static_cast<uint8_t>(0)));  // is_bigendian
    enc.serializeUInt32(2);                                                              // step
    enc.serializeUInt32(static_cast<uint32_t>(pixels.size()));                           // uint8[] data: count
    for (uint8_t b : pixels) {
      enc.serialize(RosMsgParser::UINT8, RosMsgParser::Variant(b));
    }
  });

  auto* base = static_cast<PJ::MessageParserPluginBase*>(f.handle.context());
  ASSERT_NE(base, nullptr);
  const PJ::sdk::PayloadView view{PJ::Span<const uint8_t>(payload.data(), payload.size()), {}};
  auto rec = base->parseObject(1234, view);
  ASSERT_TRUE(rec.has_value()) << rec.error();

  const auto* img = pj_compat::getBuiltinObject<PJ::sdk::Image>(rec->object);
  ASSERT_NE(img, nullptr);
  EXPECT_EQ(img->encoding, "bayer_rggb8");  // emitted verbatim for the viewer to demosaic
  EXPECT_EQ(img->width, 2u);
  EXPECT_EQ(img->height, 2u);
  EXPECT_EQ(img->row_step, 2u);
  ASSERT_EQ(img->data.size(), pixels.size());
  EXPECT_EQ(img->data[0], 0x11);
  EXPECT_EQ(img->data[3], 0x44);
}

// compressedDepth schema: header + format string + uint8[] data. The data may or
// may not carry a leading 12-byte ConfigHeader (see parseCompressedImage).
static const char* kCompressedImageDef =
    "std_msgs/Header header\nstring format\nuint8[] data\n"
    "================\nMSG: std_msgs/Header\nbuiltin_interfaces/Time stamp\nstring frame_id\n"
    "================\nMSG: builtin_interfaces/Time\nint32 sec\nuint32 nanosec\n";

TEST(RosParserTest, CompressedDepthBarePngHasNoConfigHeader) {
  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.bindSchema("sensor_msgs/CompressedImage", kCompressedImageDef));

  // A BARE PNG: the 8-byte signature + a token IHDR length/type. Some recorders
  // (e.g. RealSense bags) emit compressedDepth with no 12-byte ConfigHeader, so
  // the parser must pass the blob through untouched — stripping 12 bytes here
  // would chop the signature + part of the IHDR length and corrupt the PNG. The
  // bytes are never decoded by the parser; only the offset/length pass-through
  // is under test.
  const std::vector<uint8_t> bare_png = {0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A,
                                         0x00, 0x00, 0x00, 0x0D, 'I',  'H',  'D',  'R'};
  auto payload = serializeCdr([&bare_png](RosMsgParser::NanoCDR_Serializer& enc) {
    serializeHeader(enc, 7, 0, "depth_optical");
    enc.serializeString("16UC1; compressedDepth png");
    enc.serializeUInt32(static_cast<uint32_t>(bare_png.size()));
    for (uint8_t b : bare_png) {
      enc.serialize(RosMsgParser::UINT8, RosMsgParser::Variant(b));
    }
  });

  auto* base = static_cast<PJ::MessageParserPluginBase*>(f.handle.context());
  ASSERT_NE(base, nullptr);
  const PJ::sdk::PayloadView view{PJ::Span<const uint8_t>(payload.data(), payload.size()), {}};
  auto rec = base->parseObject(1234, view);
  ASSERT_TRUE(rec.has_value()) << rec.error();

  const auto* img = pj_compat::getBuiltinObject<PJ::sdk::Image>(rec->object);
  ASSERT_NE(img, nullptr);
  EXPECT_EQ(img->encoding, "compressedDepth");
  EXPECT_EQ(img->frame_id, "depth_optical");
  // Nothing stripped: the whole blob survives and still begins with the PNG
  // signature, so QImage can decode it downstream.
  ASSERT_EQ(img->data.size(), bare_png.size());
  for (size_t i = 0; i < bare_png.size(); ++i) {
    EXPECT_EQ(img->data.data()[i], bare_png[i]);
  }
  // No ConfigHeader => no quantization range.
  EXPECT_FALSE(img->compressed_depth_min.has_value());
  EXPECT_FALSE(img->compressed_depth_max.has_value());
}

TEST(RosParserTest, CompressedDepthWithConfigHeaderIsStripped) {
  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.bindSchema("sensor_msgs/CompressedImage", kCompressedImageDef));

  // A normal payload: 12-byte ConfigHeader (uint32 format, float depthQuantA,
  // float depthQuantB) ahead of the PNG. The header must be stripped and its
  // floats surfaced as the quantization range.
  const float kDepthMin = 0.5f;
  const float kDepthMax = 8.0f;
  std::vector<uint8_t> data(12, 0);
  std::memcpy(data.data() + 4, &kDepthMin, sizeof(float));
  std::memcpy(data.data() + 8, &kDepthMax, sizeof(float));
  const std::vector<uint8_t> png_sig = {0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A};
  data.insert(data.end(), png_sig.begin(), png_sig.end());

  auto payload = serializeCdr([&data](RosMsgParser::NanoCDR_Serializer& enc) {
    serializeHeader(enc, 7, 0, "depth_optical");
    enc.serializeString("16UC1; compressedDepth png");
    enc.serializeUInt32(static_cast<uint32_t>(data.size()));
    for (uint8_t b : data) {
      enc.serialize(RosMsgParser::UINT8, RosMsgParser::Variant(b));
    }
  });

  auto* base = static_cast<PJ::MessageParserPluginBase*>(f.handle.context());
  ASSERT_NE(base, nullptr);
  const PJ::sdk::PayloadView view{PJ::Span<const uint8_t>(payload.data(), payload.size()), {}};
  auto rec = base->parseObject(1234, view);
  ASSERT_TRUE(rec.has_value()) << rec.error();

  const auto* img = pj_compat::getBuiltinObject<PJ::sdk::Image>(rec->object);
  ASSERT_NE(img, nullptr);
  EXPECT_EQ(img->encoding, "compressedDepth");
  // The 12-byte header was stripped: the blob now starts at the PNG signature.
  ASSERT_EQ(img->data.size(), png_sig.size());
  for (size_t i = 0; i < png_sig.size(); ++i) {
    EXPECT_EQ(img->data.data()[i], png_sig[i]);
  }
  ASSERT_TRUE(img->compressed_depth_min.has_value());
  ASSERT_TRUE(img->compressed_depth_max.has_value());
  EXPECT_FLOAT_EQ(*img->compressed_depth_min, kDepthMin);
  EXPECT_FLOAT_EQ(*img->compressed_depth_max, kDepthMax);
}

// Parses one sensor_msgs/CompressedImage with the given format string and data
// and returns the emitted Image's encoding, or the parse error.
static PJ::Expected<std::string> compressedImageEncoding(const std::string& format, const std::vector<uint8_t>& data) {
  RosParserFixture f;
  f.setUp();
  if (!f.bindSchema("sensor_msgs/CompressedImage", kCompressedImageDef)) {
    return PJ::unexpected(std::string("bindSchema failed"));
  }
  auto payload = serializeCdr([&](RosMsgParser::NanoCDR_Serializer& enc) {
    serializeHeader(enc, 7, 0, "camera");
    enc.serializeString(format);
    enc.serializeUInt32(static_cast<uint32_t>(data.size()));
    for (uint8_t b : data) {
      enc.serialize(RosMsgParser::UINT8, RosMsgParser::Variant(b));
    }
  });
  auto* base = static_cast<PJ::MessageParserPluginBase*>(f.handle.context());
  const PJ::sdk::PayloadView view{PJ::Span<const uint8_t>(payload.data(), payload.size()), {}};
  auto rec = base->parseObject(1234, view);
  if (!rec) {
    return PJ::unexpected(rec.error());
  }
  const auto* img = pj_compat::getBuiltinObject<PJ::sdk::Image>(rec->object);
  if (img == nullptr || img->data.size() != data.size()) {
    return PJ::unexpected(std::string("no Image, or data not passed through verbatim"));
  }
  return img->encoding;
}

static const std::vector<uint8_t> kPngBytes = {0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A,
                                               0x00, 0x00, 0x00, 0x0D, 'I',  'H',  'D',  'R'};
static const std::vector<uint8_t> kJpegBytes = {0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x10, 'J', 'F', 'I', 'F'};

// compressed_image_transport writes "<encoding>; png compressed [target]"; a
// 16UC1 PNG is raw millimetres, so it takes the depth path like headerless
// compressedDepth.
TEST(RosParserTest, CompressedImageTransportPngFormats) {
  auto depth = compressedImageEncoding("16UC1; png compressed ", kPngBytes);
  ASSERT_TRUE(depth.has_value()) << depth.error();
  EXPECT_EQ(*depth, "compressedDepth");

  auto color = compressedImageEncoding("bgr8; png compressed bgr8", kPngBytes);
  ASSERT_TRUE(color.has_value()) << color.error();
  EXPECT_EQ(*color, "png");

  auto mono = compressedImageEncoding("mono8; png compressed ", kPngBytes);
  ASSERT_TRUE(mono.has_value()) << mono.error();
  EXPECT_EQ(*mono, "png");
}

// Some recorders put only the raw encoding in `format`; the payload's magic
// bytes identify the codec.
TEST(RosParserTest, CompressedImageFormatWithoutCodecIsSniffed) {
  auto depth = compressedImageEncoding("16UC1", kPngBytes);
  ASSERT_TRUE(depth.has_value()) << depth.error();
  EXPECT_EQ(*depth, "compressedDepth");

  auto color = compressedImageEncoding("rgb8", kJpegBytes);
  ASSERT_TRUE(color.has_value()) << color.error();
  EXPECT_EQ(*color, "jpeg");
}

TEST(RosParserTest, CompressedImageUnknownPayloadIsRejected) {
  auto rec = compressedImageEncoding("16UC1", {0x01, 0x02, 0x03, 0x04});
  ASSERT_FALSE(rec.has_value());
  EXPECT_NE(rec.error().find("16UC1"), std::string::npos);
}

TEST(RosParserTest, CompressedVideoProducesObject) {
  // foxglove_msgs/CompressedVideo. The first field is a BARE
  // builtin_interfaces/Time (sec, nanosec) — NOT a std_msgs/Header — followed
  // by frame_id, the compressed uint8[] data, and the format string.
  static const char* kCompressedVideoDef =
      "builtin_interfaces/Time timestamp\nstring frame_id\nuint8[] data\nstring format\n"
      "================\nMSG: builtin_interfaces/Time\nint32 sec\nuint32 nanosec\n";

  RosParserFixture f;
  f.setUp();
  const std::string def(kCompressedVideoDef);
  const PJ::Span<const uint8_t> def_span(reinterpret_cast<const uint8_t*>(def.data()), def.size());
  ASSERT_TRUE(f.bindSchema("foxglove_msgs/CompressedVideo", kCompressedVideoDef));
  EXPECT_EQ(
      f.handle.classifySchema("foxglove_msgs/CompressedVideo", def_span), PJ::sdk::BuiltinObjectType::kVideoFrame);

  // A small, recognizable H.264-ish blob. Only its verbatim round-trip and
  // zero-copy aliasing matter here.
  const std::vector<uint8_t> bitstream = {0x00, 0x00, 0x00, 0x01, 0x67, 0x42, 0xC0, 0x1E, 0xDE, 0xAD, 0xBE, 0xEF};
  auto payload = serializeCdr([&bitstream](RosMsgParser::NanoCDR_Serializer& enc) {
    enc.serialize(RosMsgParser::INT32, RosMsgParser::Variant(static_cast<int32_t>(7)));     // timestamp.sec
    enc.serialize(RosMsgParser::UINT32, RosMsgParser::Variant(static_cast<uint32_t>(42)));  // timestamp.nanosec
    enc.serializeString("camera_optical");                                                  // frame_id
    enc.serializeUInt32(static_cast<uint32_t>(bitstream.size()));                           // uint8[] data: count
    for (uint8_t b : bitstream) {
      enc.serialize(RosMsgParser::UINT8, RosMsgParser::Variant(b));
    }
    enc.serializeString("h264");  // format
  });

  auto* base = static_cast<PJ::MessageParserPluginBase*>(f.handle.context());
  ASSERT_NE(base, nullptr);
  const PJ::sdk::PayloadView view{PJ::Span<const uint8_t>(payload.data(), payload.size()), {}};
  auto rec = base->parseObject(1234, view);
  ASSERT_TRUE(rec.has_value());

  const auto* vf = pj_compat::getBuiltinObject<PJ::sdk::VideoFrame>(rec->object);
  ASSERT_NE(vf, nullptr);
  EXPECT_EQ(vf->frame_id, "camera_optical");
  EXPECT_EQ(vf->format, "h264");
  ASSERT_EQ(vf->data.size(), bitstream.size());
  for (size_t i = 0; i < bitstream.size(); ++i) {
    EXPECT_EQ(vf->data.data()[i], bitstream[i]);
  }
  // Zero-copy: the decoded data span must alias the CDR payload buffer, not a
  // fresh copy. The bytes live inside `payload` at the uint8[] body offset.
  EXPECT_GE(vf->data.data(), payload.data());
  EXPECT_LE(vf->data.data() + vf->data.size(), payload.data() + payload.size());
}

TEST(RosParserTest, CompressedVideoEmbeddedTimestamp) {
  static const char* kCompressedVideoDef =
      "builtin_interfaces/Time timestamp\nstring frame_id\nuint8[] data\nstring format\n"
      "================\nMSG: builtin_interfaces/Time\nint32 sec\nuint32 nanosec\n";

  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.handle.loadConfig(R"({"use_embedded_timestamp":true})"));
  ASSERT_TRUE(f.bindSchema("foxglove_msgs/CompressedVideo", kCompressedVideoDef));

  const std::vector<uint8_t> bitstream = {0x01, 0x02, 0x03};
  auto payload = serializeCdr([&bitstream](RosMsgParser::NanoCDR_Serializer& enc) {
    enc.serialize(RosMsgParser::INT32, RosMsgParser::Variant(static_cast<int32_t>(5)));            // sec
    enc.serialize(RosMsgParser::UINT32, RosMsgParser::Variant(static_cast<uint32_t>(250000000)));  // nanosec
    enc.serializeString("cam");
    enc.serializeUInt32(static_cast<uint32_t>(bitstream.size()));
    for (uint8_t b : bitstream) {
      enc.serialize(RosMsgParser::UINT8, RosMsgParser::Variant(b));
    }
    enc.serializeString("av1");
  });

  auto* base = static_cast<PJ::MessageParserPluginBase*>(f.handle.context());
  ASSERT_NE(base, nullptr);
  const PJ::sdk::PayloadView view{PJ::Span<const uint8_t>(payload.data(), payload.size()), {}};
  auto rec = base->parseObject(9999, view);
  ASSERT_TRUE(rec.has_value());
  // 5s + 250ms embedded -> 5'250'000'000 ns, overriding the host ts (9999).
  ASSERT_TRUE(rec->ts.has_value());
  EXPECT_EQ(*rec->ts, 5'250'000'000LL);

  const auto* vf = pj_compat::getBuiltinObject<PJ::sdk::VideoFrame>(rec->object);
  ASSERT_NE(vf, nullptr);
  EXPECT_EQ(vf->format, "av1");
  EXPECT_EQ(vf->timestamp_ns, 5'250'000'000LL);
}

TEST(RosParserTest, FoxgloveCompressedPointCloudProducesObject) {
  // foxglove_msgs/CompressedPointCloud. First field is a BARE
  // builtin_interfaces/Time, then frame_id, a geometry_msgs/Pose (read +
  // dropped), the compressed uint8[] blob, and finally the format string.
  static const char* kDef =
      "builtin_interfaces/Time timestamp\nstring frame_id\ngeometry_msgs/Pose pose\n"
      "uint8[] data\nstring format\n"
      "================\nMSG: builtin_interfaces/Time\nint32 sec\nuint32 nanosec\n"
      "================\nMSG: geometry_msgs/Pose\n"
      "geometry_msgs/Point position\ngeometry_msgs/Quaternion orientation\n"
      "================\nMSG: geometry_msgs/Point\nfloat64 x\nfloat64 y\nfloat64 z\n"
      "================\nMSG: geometry_msgs/Quaternion\nfloat64 x\nfloat64 y\nfloat64 z\nfloat64 w\n";

  RosParserFixture f;
  f.setUp();
  const std::string def(kDef);
  const PJ::Span<const uint8_t> def_span(reinterpret_cast<const uint8_t*>(def.data()), def.size());
  ASSERT_TRUE(f.bindSchema("foxglove_msgs/CompressedPointCloud", kDef));
  EXPECT_EQ(
      f.handle.classifySchema("foxglove_msgs/CompressedPointCloud", def_span),
      PJ::sdk::BuiltinObjectType::kCompressedPointCloud);

  const std::vector<uint8_t> blob = {0x44, 0x52, 0x41, 0x43, 0xDE, 0xAD, 0xBE, 0xEF, 0x01};  // "DRAC" + junk
  auto payload = serializeCdr([&blob](RosMsgParser::NanoCDR_Serializer& enc) {
    enc.serialize(RosMsgParser::INT32, RosMsgParser::Variant(static_cast<int32_t>(7)));     // timestamp.sec
    enc.serialize(RosMsgParser::UINT32, RosMsgParser::Variant(static_cast<uint32_t>(42)));  // timestamp.nanosec
    enc.serializeString("lidar_frame");                                                     // frame_id
    serializeVector3(enc, 1.0, 2.0, 3.0);                                                   // pose.position (dropped)
    serializeQuaternion(enc, 0.0, 0.0, 0.0, 1.0);             // pose.orientation (dropped)
    enc.serializeUInt32(static_cast<uint32_t>(blob.size()));  // uint8[] data: count
    for (uint8_t b : blob) {
      enc.serialize(RosMsgParser::UINT8, RosMsgParser::Variant(b));
    }
    enc.serializeString("draco");  // format
  });

  auto* base = static_cast<PJ::MessageParserPluginBase*>(f.handle.context());
  ASSERT_NE(base, nullptr);
  const PJ::sdk::PayloadView view{PJ::Span<const uint8_t>(payload.data(), payload.size()), {}};
  auto rec = base->parseObject(1234, view);
  ASSERT_TRUE(rec.has_value());

  const auto* cloud = pj_compat::getBuiltinObject<PJ::sdk::CompressedPointCloud>(rec->object);
  ASSERT_NE(cloud, nullptr);
  EXPECT_EQ(cloud->frame_id, "lidar_frame");
  EXPECT_EQ(cloud->format, "draco");
  ASSERT_EQ(cloud->data.size(), blob.size());
  for (size_t i = 0; i < blob.size(); ++i) {
    EXPECT_EQ(cloud->data.data()[i], blob[i]);
  }
  // Zero-copy: the blob span must alias the CDR payload buffer.
  EXPECT_GE(cloud->data.data(), payload.data());
  EXPECT_LE(cloud->data.data() + cloud->data.size(), payload.data() + payload.size());
}

TEST(RosParserTest, CompressedPointCloud2ProducesObject) {
  // point_cloud_interfaces/CompressedPointCloud2. Header first, then layout
  // metadata + a PointField[] (all read and discarded), the compressed blob,
  // is_dense, and finally the format string.
  static const char* kDef =
      "std_msgs/Header header\nuint32 height\nuint32 width\nsensor_msgs/PointField[] fields\n"
      "bool is_bigendian\nuint32 point_step\nuint32 row_step\nuint8[] compressed_data\n"
      "bool is_dense\nstring format\n"
      "================\nMSG: std_msgs/Header\nbuiltin_interfaces/Time stamp\nstring frame_id\n"
      "================\nMSG: builtin_interfaces/Time\nint32 sec\nuint32 nanosec\n"
      "================\nMSG: sensor_msgs/PointField\nstring name\nuint32 offset\nuint8 datatype\nuint32 count\n";

  RosParserFixture f;
  f.setUp();
  const std::string def(kDef);
  const PJ::Span<const uint8_t> def_span(reinterpret_cast<const uint8_t*>(def.data()), def.size());
  ASSERT_TRUE(f.bindSchema("point_cloud_interfaces/CompressedPointCloud2", kDef));
  EXPECT_EQ(
      f.handle.classifySchema("point_cloud_interfaces/CompressedPointCloud2", def_span),
      PJ::sdk::BuiltinObjectType::kCompressedPointCloud);

  const std::vector<uint8_t> blob = {0xCA, 0xFE, 0xBA, 0xBE, 0x10, 0x20, 0x30};
  auto payload = serializeCdr([&blob](RosMsgParser::NanoCDR_Serializer& enc) {
    serializeHeader(enc, 11, 500000000, "velodyne");  // header
    enc.serializeUInt32(1);                           // height
    enc.serializeUInt32(2048);                        // width
    // fields[]: two PointField entries (x, y) — read and discarded by the handler.
    enc.serializeUInt32(2);  // fields count
    for (const char* fname : {"x", "y"}) {
      enc.serializeString(fname);                                                          // name
      enc.serializeUInt32(0);                                                              // offset
      enc.serialize(RosMsgParser::UINT8, RosMsgParser::Variant(static_cast<uint8_t>(7)));  // datatype FLOAT32
      enc.serializeUInt32(1);                                                              // count
    }
    enc.serialize(RosMsgParser::UINT8, RosMsgParser::Variant(static_cast<uint8_t>(0)));  // is_bigendian
    enc.serializeUInt32(16);                                                             // point_step
    enc.serializeUInt32(32768);                                                          // row_step
    enc.serializeUInt32(static_cast<uint32_t>(blob.size()));                             // compressed_data: count
    for (uint8_t b : blob) {
      enc.serialize(RosMsgParser::UINT8, RosMsgParser::Variant(b));
    }
    enc.serialize(RosMsgParser::UINT8, RosMsgParser::Variant(static_cast<uint8_t>(1)));  // is_dense
    enc.serializeString("cloudini");                                                     // format
  });

  auto* base = static_cast<PJ::MessageParserPluginBase*>(f.handle.context());
  ASSERT_NE(base, nullptr);
  const PJ::sdk::PayloadView view{PJ::Span<const uint8_t>(payload.data(), payload.size()), {}};
  auto rec = base->parseObject(1234, view);
  ASSERT_TRUE(rec.has_value());

  const auto* cloud = pj_compat::getBuiltinObject<PJ::sdk::CompressedPointCloud>(rec->object);
  ASSERT_NE(cloud, nullptr);
  EXPECT_EQ(cloud->frame_id, "velodyne");
  EXPECT_EQ(cloud->format, "cloudini");
  ASSERT_EQ(cloud->data.size(), blob.size());
  for (size_t i = 0; i < blob.size(); ++i) {
    EXPECT_EQ(cloud->data.data()[i], blob[i]);
  }
  // Zero-copy: the blob span must alias the CDR payload buffer.
  EXPECT_GE(cloud->data.data(), payload.data());
  EXPECT_LE(cloud->data.data() + cloud->data.size(), payload.data() + payload.size());
}

TEST(RosParserTest, RobotDescriptionTopicProducesObject) {
  RosParserFixture f;
  f.setUp();
  // Topic-gated: only a std_msgs/String on a robot_description topic becomes a robot.
  ASSERT_TRUE(f.handle.loadConfig(R"({"topic_name":"/robot_description"})"));

  const std::string def = "string data\n";
  const PJ::Span<const uint8_t> def_span(reinterpret_cast<const uint8_t*>(def.data()), def.size());
  ASSERT_TRUE(f.bindSchema("std_msgs/String", def));
  EXPECT_EQ(f.handle.classifySchema("std_msgs/String", def_span), PJ::sdk::BuiltinObjectType::kRobotDescription);

  const std::string urdf = "<robot name=\"r\"><link name=\"base_link\"/></robot>";
  auto payload = serializeCdr([&urdf](RosMsgParser::NanoCDR_Serializer& enc) { enc.serializeString(urdf); });

  auto* base = static_cast<PJ::MessageParserPluginBase*>(f.handle.context());
  ASSERT_NE(base, nullptr);
  const PJ::sdk::PayloadView view{PJ::Span<const uint8_t>(payload.data(), payload.size()), {}};
  auto rec = base->parseObject(1234, view);
  ASSERT_TRUE(rec.has_value());

  const auto* rd = pj_compat::getBuiltinObject<PJ::sdk::RobotDescription>(rec->object);
  ASSERT_NE(rd, nullptr);
  EXPECT_EQ(rd->topic, "/robot_description");
  EXPECT_EQ(rd->format, "urdf");
  EXPECT_EQ(rd->text, urdf);
}

TEST(RosParserTest, RobotDescriptionTopicIngestsThroughTheScalarPath) {
  // The host's eager-scalar ingest calls parse() before the object route; an object-only handler
  // without parse_scalars fails with "registered handler has no parse_scalars" and the URDF never
  // reaches the store.
  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.handle.loadConfig(R"({"topic_name":"/robot_description"})"));
  ASSERT_TRUE(f.bindSchema("std_msgs/String", "string data\n"));

  const std::string urdf = "<robot name=\"r\"><link name=\"base_link\"/></robot>";
  auto payload = serializeCdr([&urdf](RosMsgParser::NanoCDR_Serializer& enc) { enc.serializeString(urdf); });

  ASSERT_TRUE(f.parse(payload));
  EXPECT_TRUE(f.recorder.rows().empty()) << "the URDF text is not stored as a scalar column";
}

TEST(RosParserTest, RobotDescriptionNamespacedTopicProducesObject) {
  RosParserFixture f;
  f.setUp();
  // A namespace-prefixed robot_description topic is matched too.
  ASSERT_TRUE(f.handle.loadConfig(R"({"topic_name":"/my_robot/robot_description"})"));

  const std::string def = "string data\n";
  const PJ::Span<const uint8_t> def_span(reinterpret_cast<const uint8_t*>(def.data()), def.size());
  ASSERT_TRUE(f.bindSchema("std_msgs/String", def));
  EXPECT_EQ(f.handle.classifySchema("std_msgs/String", def_span), PJ::sdk::BuiltinObjectType::kRobotDescription);

  const std::string sdf = "<sdf version=\"1.6\"><model name=\"m\"/></sdf>";
  auto payload = serializeCdr([&sdf](RosMsgParser::NanoCDR_Serializer& enc) { enc.serializeString(sdf); });

  auto* base = static_cast<PJ::MessageParserPluginBase*>(f.handle.context());
  ASSERT_NE(base, nullptr);
  const PJ::sdk::PayloadView view{PJ::Span<const uint8_t>(payload.data(), payload.size()), {}};
  auto rec = base->parseObject(1, view);
  ASSERT_TRUE(rec.has_value());

  const auto* rd = pj_compat::getBuiltinObject<PJ::sdk::RobotDescription>(rec->object);
  ASSERT_NE(rd, nullptr);
  EXPECT_EQ(rd->topic, "/my_robot/robot_description");
  EXPECT_EQ(rd->format, "sdf");  // also exercises the SDF format sniff
  EXPECT_EQ(rd->text, sdf);
}

TEST(RosParserTest, GenericStringTopicIsNotRobotDescription) {
  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.handle.loadConfig(R"({"topic_name":"/chatter"})"));

  const std::string def = "string data\n";
  const PJ::Span<const uint8_t> def_span(reinterpret_cast<const uint8_t*>(def.data()), def.size());
  ASSERT_TRUE(f.bindSchema("std_msgs/String", def));
  // A String on a non-robot_description topic stays a generic scalar — no object.
  EXPECT_EQ(f.handle.classifySchema("std_msgs/String", def_span), PJ::sdk::BuiltinObjectType::kNone);
}

TEST(RosParserTest, ROS1Serialization) {
  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.handle.loadConfig(R"({"serialization":"ros1"})"));

  const char* def = "int32 value\nfloat64 temperature\n";
  ASSERT_TRUE(f.bindSchema("pkg/Simple", def));

  // ROS1 wire format: raw little-endian, no CDR encapsulation header.
  std::vector<uint8_t> payload;
  // int32 value = 42
  int32_t i32 = 42;
  auto* p = reinterpret_cast<const uint8_t*>(&i32);
  payload.insert(payload.end(), p, p + sizeof(i32));
  // float64 temperature = 23.5
  double f64 = 23.5;
  p = reinterpret_cast<const uint8_t*>(&f64);
  payload.insert(payload.end(), p, p + sizeof(f64));

  ASSERT_TRUE(f.parse(payload));
  ASSERT_EQ(f.recorder.rows().size(), 1u);

  auto* val = findField(f.recorder.rows()[0], "/value");
  ASSERT_NE(val, nullptr);
  EXPECT_DOUBLE_EQ(val->numeric, 42.0);

  auto* temp = findField(f.recorder.rows()[0], "/temperature");
  ASSERT_NE(temp, nullptr);
  EXPECT_DOUBLE_EQ(temp->numeric, 23.5);
}

TEST(RosParserTest, ConfigRoundTrip) {
  RosParserFixture f;
  f.setUp();

  ASSERT_TRUE(f.handle.loadConfig(
      R"({"max_array_size":200,"use_embedded_timestamp":true,"serialization":"ros1","topic_name":"/test"})"));

  std::string cfg;
  ASSERT_TRUE(f.handle.saveConfig(cfg));
  auto json = nlohmann::json::parse(cfg);
  EXPECT_EQ(json["max_array_size"], 200);
  EXPECT_EQ(json["use_embedded_timestamp"], true);
  EXPECT_EQ(json["serialization"], "ros1");
  EXPECT_EQ(json["topic_name"], "/test");
}

TEST(RosParserTest, GenericQuaternionRPY) {
  // Test that the generic path detects quaternion fields and adds RPY.
  // Use a custom message that contains a Quaternion but is NOT a known specialization.
  RosParserFixture f;
  f.setUp();

  const char* custom_def =
      "float64 value\n"
      "geometry_msgs/Quaternion rotation\n"
      "================\n"
      "MSG: geometry_msgs/Quaternion\n"
      "float64 x\nfloat64 y\nfloat64 z\nfloat64 w\n";

  ASSERT_TRUE(f.bindSchema("my_pkg/CustomMsg", custom_def));

  auto payload = serializeCdr([](RosMsgParser::NanoCDR_Serializer& enc) {
    enc.serialize(RosMsgParser::FLOAT64, RosMsgParser::Variant(42.0));
    serializeQuaternion(enc, 0.0, 0.0, 0.0, 1.0);  // identity
  });

  ASSERT_TRUE(f.parse(payload));
  ASSERT_EQ(f.recorder.rows().size(), 1u);

  // Generic path should produce /rotation/x,y,z,w AND /rotation/roll,pitch,yaw.
  auto* roll = findField(f.recorder.rows()[0], "/rotation/roll");
  ASSERT_NE(roll, nullptr);
  EXPECT_NEAR(roll->numeric, 0.0, 1e-10);

  auto* w = findField(f.recorder.rows()[0], "/rotation/w");
  ASSERT_NE(w, nullptr);
  EXPECT_DOUBLE_EQ(w->numeric, 1.0);
}

TEST(RosParserTest, GenericEmbeddedTimestamp) {
  // Test embedded timestamp extraction in the generic path for a non-specialized message
  // that has a Header.
  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.handle.loadConfig(R"({"use_embedded_timestamp":true})"));

  const char* def =
      "std_msgs/Header header\n"
      "float64 data\n"
      "================\n"
      "MSG: std_msgs/Header\n"
      "builtin_interfaces/Time stamp\nstring frame_id\n"
      "================\n"
      "MSG: builtin_interfaces/Time\n"
      "int32 sec\nuint32 nanosec\n";

  ASSERT_TRUE(f.bindSchema("my_pkg/Stamped", def));

  auto payload = serializeCdr([](RosMsgParser::NanoCDR_Serializer& enc) {
    enc.serialize(RosMsgParser::INT32, RosMsgParser::Variant(static_cast<int32_t>(100)));
    enc.serialize(RosMsgParser::UINT32, RosMsgParser::Variant(static_cast<uint32_t>(0)));
    enc.serializeString("frame");
    enc.serialize(RosMsgParser::FLOAT64, RosMsgParser::Variant(3.14));
  });

  ASSERT_TRUE(f.parse(payload, 1000));
  // Embedded timestamp: sec=100, nsec=0 → 100*1e9 = 100000000000
  EXPECT_EQ(f.recorder.rows()[0].timestamp, 100000000000LL);
}

TEST(RosParserTest, Ros2IdlPreservesHeaderTimestampAndQuaternionOutputs) {
  const std::string schema = std::string(80, '=') + R"(
IDL: pkg/msg/Stamped
module builtin_interfaces { module msg { struct Time { int32 sec; uint32 nanosec; }; }; };
module std_msgs { module msg {
  struct Header { builtin_interfaces::msg::Time stamp; string frame_id; };
}; };
module geometry_msgs { module msg { struct Quaternion { double x; double y; double z; double w; }; }; };
module pkg { module msg {
  struct Stamped { std_msgs::msg::Header header; geometry_msgs::msg::Quaternion orientation; };
}; };
)";
  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.handle.loadConfig(R"({"use_embedded_timestamp":true})"));
  ASSERT_TRUE(f.bindSchema("pkg/msg/Stamped", schema, "ros2idl"));
  const auto payload = serializeCdr([](RosMsgParser::NanoCDR_Serializer& enc) {
    serializeHeader(enc, 123, 400, "world");
    serializeQuaternion(enc, 0.0, 0.0, 0.0, 1.0);
  });
  ASSERT_TRUE(f.parse(payload, 1000));
  ASSERT_EQ(f.recorder.rows().size(), 1U);
  const auto& row = f.recorder.rows()[0];
  EXPECT_EQ(row.timestamp, 123000000400LL);
  const auto* stamp = findField(row, "/header/stamp");
  ASSERT_NE(stamp, nullptr);
  EXPECT_DOUBLE_EQ(stamp->numeric, 123.0000004);
  for (const auto* name : {"/orientation/roll", "/orientation/pitch", "/orientation/yaw"}) {
    const auto* field = findField(row, name);
    ASSERT_NE(field, nullptr) << name;
    EXPECT_DOUBLE_EQ(field->numeric, 0.0);
  }
}

TEST(RosParserTest, TransformStampedSpecialization) {
  static const char* kTransformStampedDef =
      "std_msgs/Header header\n"
      "string child_frame_id\n"
      "geometry_msgs/Transform transform\n"
      "================\n"
      "MSG: std_msgs/Header\n"
      "builtin_interfaces/Time stamp\nstring frame_id\n"
      "================\n"
      "MSG: builtin_interfaces/Time\n"
      "int32 sec\nuint32 nanosec\n"
      "================\n"
      "MSG: geometry_msgs/Transform\n"
      "geometry_msgs/Vector3 translation\n"
      "geometry_msgs/Quaternion rotation\n"
      "================\n"
      "MSG: geometry_msgs/Vector3\n"
      "float64 x\nfloat64 y\nfloat64 z\n"
      "================\n"
      "MSG: geometry_msgs/Quaternion\n"
      "float64 x\nfloat64 y\nfloat64 z\nfloat64 w\n";

  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.bindSchema("geometry_msgs/TransformStamped", kTransformStampedDef));

  auto payload = serializeCdr([](RosMsgParser::NanoCDR_Serializer& enc) {
    serializeHeader(enc, 5, 0, "world");
    enc.serializeString("robot");
    serializeVector3(enc, 1.0, 2.0, 3.0);
    serializeQuaternion(enc, 0.0, 0.0, 0.0, 1.0);
  });

  ASSERT_TRUE(f.parse(payload));
  auto* child = findField(f.recorder.rows()[0], "/child_frame_id");
  ASSERT_NE(child, nullptr);
  EXPECT_EQ(child->type, PJ::PrimitiveType::kString);
  EXPECT_EQ(child->string_value, "robot");

  auto* tx = findField(f.recorder.rows()[0], "/transform/translation/x");
  ASSERT_NE(tx, nullptr);
  EXPECT_DOUBLE_EQ(tx->numeric, 1.0);
}

// Builds a visualization_msgs/Marker .msg definition. `humble` adds the
// texture block (texture_resource/texture/uv_coordinates) and mesh_file field
// that ROS 2 humble+ carry but EOL foxy/galactic do not.
std::string makeMarkerFields(bool humble) {
  std::string s =
      "std_msgs/Header header\nstring ns\nint32 id\nint32 type\nint32 action\n"
      "geometry_msgs/Pose pose\ngeometry_msgs/Vector3 scale\nstd_msgs/ColorRGBA color\n"
      "builtin_interfaces/Duration lifetime\nbool frame_locked\n"
      "geometry_msgs/Point[] points\nstd_msgs/ColorRGBA[] colors\n";
  if (humble) {
    s += "string texture_resource\nsensor_msgs/CompressedImage texture\n"
         "visualization_msgs/UVCoordinate[] uv_coordinates\n";
  }
  s += "string text\nstring mesh_resource\n";
  if (humble) {
    s += "visualization_msgs/MeshFile mesh_file\n";
  }
  s += "bool mesh_use_embedded_materials\n";
  return s;
}

std::string makeMarkerNested(bool humble) {
  std::string s =
      "================\nMSG: std_msgs/Header\nbuiltin_interfaces/Time stamp\nstring frame_id\n"
      "================\nMSG: builtin_interfaces/Time\nint32 sec\nuint32 nanosec\n"
      "================\nMSG: builtin_interfaces/Duration\nint32 sec\nuint32 nanosec\n"
      "================\nMSG: geometry_msgs/Pose\ngeometry_msgs/Point position\ngeometry_msgs/Quaternion orientation\n"
      "================\nMSG: geometry_msgs/Point\nfloat64 x\nfloat64 y\nfloat64 z\n"
      "================\nMSG: geometry_msgs/Quaternion\nfloat64 x\nfloat64 y\nfloat64 z\nfloat64 w\n"
      "================\nMSG: geometry_msgs/Vector3\nfloat64 x\nfloat64 y\nfloat64 z\n"
      "================\nMSG: std_msgs/ColorRGBA\nfloat32 r\nfloat32 g\nfloat32 b\nfloat32 a\n";
  if (humble) {
    s += "================\nMSG: sensor_msgs/CompressedImage\nstd_msgs/Header header\nstring format\nuint8[] data\n"
         "================\nMSG: visualization_msgs/UVCoordinate\nfloat32 u\nfloat32 v\n"
         "================\nMSG: visualization_msgs/MeshFile\nstring filename\nuint8[] data\n";
  }
  return s;
}

std::string markerDef(bool humble) {
  return makeMarkerFields(humble) + makeMarkerNested(humble);
}

std::string markerArrayDef(bool humble) {
  return std::string("visualization_msgs/Marker[] markers\n") + "================\nMSG: visualization_msgs/Marker\n" +
         makeMarkerFields(humble) + makeMarkerNested(humble);
}

struct MarkerWire {
  int32_t id = 0;
  int32_t type = 0;
  int32_t action = 0;
  std::string ns = "ns";
  std::string frame_id = "world";
  int32_t sec = 1;
  uint32_t nsec = 0;
  std::array<double, 7> pose{{0, 0, 0, 0, 0, 0, 1}};  // position xyz, orientation xyzw
  std::array<double, 3> scale{{1, 1, 1}};
  std::array<float, 4> color{{1, 1, 1, 1}};
  int32_t life_sec = 0;
  uint32_t life_nsec = 0;
  bool frame_locked = false;
  std::vector<std::array<double, 3>> points;
  std::vector<std::array<float, 4>> colors;
  std::string text;
  std::string mesh_resource;
  std::string mesh_filename;
  std::vector<uint8_t> mesh_file_data;
  bool mesh_use_embedded = false;
};

// Serializes one Marker in CDR exactly as decodeOneMarker reads it. The two
// layout flags must match the bound definition.
void serializeMarker(
    RosMsgParser::NanoCDR_Serializer& enc, const MarkerWire& m, bool has_texture_block, bool has_mesh_file) {
  serializeHeader(enc, m.sec, m.nsec, m.frame_id);
  enc.serializeString(m.ns);
  enc.serialize(RosMsgParser::INT32, RosMsgParser::Variant(m.id));
  enc.serialize(RosMsgParser::INT32, RosMsgParser::Variant(m.type));
  enc.serialize(RosMsgParser::INT32, RosMsgParser::Variant(m.action));
  for (double v : m.pose) {
    enc.serialize(RosMsgParser::FLOAT64, RosMsgParser::Variant(v));
  }
  for (double v : m.scale) {
    enc.serialize(RosMsgParser::FLOAT64, RosMsgParser::Variant(v));
  }
  for (float v : m.color) {
    enc.serialize(RosMsgParser::FLOAT32, RosMsgParser::Variant(v));
  }
  enc.serialize(RosMsgParser::INT32, RosMsgParser::Variant(m.life_sec));
  enc.serialize(RosMsgParser::UINT32, RosMsgParser::Variant(m.life_nsec));
  enc.serialize(RosMsgParser::UINT8, RosMsgParser::Variant(static_cast<uint8_t>(m.frame_locked ? 1 : 0)));

  enc.serializeUInt32(static_cast<uint32_t>(m.points.size()));
  for (const auto& p : m.points) {
    enc.serialize(RosMsgParser::FLOAT64, RosMsgParser::Variant(p[0]));
    enc.serialize(RosMsgParser::FLOAT64, RosMsgParser::Variant(p[1]));
    enc.serialize(RosMsgParser::FLOAT64, RosMsgParser::Variant(p[2]));
  }
  enc.serializeUInt32(static_cast<uint32_t>(m.colors.size()));
  for (const auto& c : m.colors) {
    enc.serialize(RosMsgParser::FLOAT32, RosMsgParser::Variant(c[0]));
    enc.serialize(RosMsgParser::FLOAT32, RosMsgParser::Variant(c[1]));
    enc.serialize(RosMsgParser::FLOAT32, RosMsgParser::Variant(c[2]));
    enc.serialize(RosMsgParser::FLOAT32, RosMsgParser::Variant(c[3]));
  }

  if (has_texture_block) {
    enc.serializeString("");         // texture_resource
    serializeHeader(enc, 0, 0, "");  // texture.header
    enc.serializeString("");         // texture.format
    enc.serializeUInt32(0);          // texture.data (empty byte sequence)
    enc.serializeUInt32(0);          // uv_coordinates (empty)
  }
  enc.serializeString(m.text);
  enc.serializeString(m.mesh_resource);
  if (has_mesh_file) {
    enc.serializeString(m.mesh_filename);                                 // mesh_file.filename
    enc.serializeUInt32(static_cast<uint32_t>(m.mesh_file_data.size()));  // mesh_file.data length
    for (uint8_t byte : m.mesh_file_data) {
      enc.serialize(RosMsgParser::UINT8, RosMsgParser::Variant(byte));
    }
  }
  enc.serialize(RosMsgParser::UINT8, RosMsgParser::Variant(static_cast<uint8_t>(m.mesh_use_embedded ? 1 : 0)));
}

const PJ::sdk::SceneEntities* parseSceneEntities(
    RosParserFixture& f, const std::vector<uint8_t>& payload, PJ::sdk::BuiltinObject& hold) {
  auto* base = static_cast<PJ::MessageParserPluginBase*>(f.handle.context());
  if (base == nullptr) {
    return nullptr;
  }
  const PJ::sdk::PayloadView view{PJ::Span<const uint8_t>(payload.data(), payload.size()), {}};
  auto rec = base->parseObject(1000, view);
  if (!rec.has_value()) {
    return nullptr;
  }
  hold = std::move(rec->object);
  return pj_compat::getBuiltinObject<PJ::sdk::SceneEntities>(hold);
}

TEST(RosParserTest, RejectsTruncatedCdrHeaders) {
  RosParserFixture markers;
  markers.setUp();
  ASSERT_TRUE(markers.bindSchema("visualization_msgs/MarkerArray", markerArrayDef(/*humble=*/true)));
  auto* marker_base = static_cast<PJ::MessageParserPluginBase*>(markers.handle.context());
  ASSERT_NE(marker_base, nullptr);

  RosParserFixture pose;
  pose.setUp();
  ASSERT_TRUE(pose.bindSchema("geometry_msgs/Pose", kPoseDef));
  auto* pose_base = static_cast<PJ::MessageParserPluginBase*>(pose.handle.context());
  ASSERT_NE(pose_base, nullptr);
  for (size_t size = 0; size < 4; ++size) {
    const std::vector<uint8_t> payload(size, 0);
    const PJ::Span<const uint8_t> bytes(payload.data(), payload.size());
    EXPECT_FALSE(marker_base->parseObject(1000, PJ::sdk::PayloadView{bytes, {}}).has_value());
    EXPECT_FALSE(pose_base->parseScalars(1000, bytes).has_value());
  }
  // Rejected payloads must not prevent a subsequent valid empty MarkerArray.
  auto payload = serializeCdr([](RosMsgParser::NanoCDR_Serializer& enc) { enc.serializeUInt32(0); });
  PJ::sdk::BuiltinObject hold;
  const auto* entities = parseSceneEntities(markers, payload, hold);
  ASSERT_NE(entities, nullptr);
  EXPECT_TRUE(entities->entities.empty());
}

TEST(RosParserTest, MarkerArrayProducesSceneEntities) {
  RosParserFixture f;
  f.setUp();
  const std::string def = markerArrayDef(/*humble=*/true);
  const PJ::Span<const uint8_t> def_span(reinterpret_cast<const uint8_t*>(def.data()), def.size());
  ASSERT_TRUE(f.bindSchema("visualization_msgs/MarkerArray", def));
  EXPECT_EQ(
      f.handle.classifySchema("visualization_msgs/MarkerArray", def_span), PJ::sdk::BuiltinObjectType::kSceneEntities);

  MarkerWire cube;
  cube.ns = "a";
  cube.id = 1;
  cube.type = 1;  // CUBE
  cube.sec = 1;
  cube.nsec = 500;
  cube.scale = {2.0, 3.0, 4.0};
  cube.color = {1.0f, 0.0f, 0.0f, 1.0f};

  MarkerWire sphere;
  sphere.ns = "a";
  sphere.id = 2;
  sphere.type = 2;  // SPHERE
  sphere.scale = {0.5, 0.5, 0.5};

  MarkerWire line;
  line.ns = "a";
  line.id = 3;
  line.type = 4;  // LINE_STRIP
  line.scale = {0.05, 0.0, 0.0};
  line.points = {{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0}, {1.0, 1.0, 0.0}};

  auto payload = serializeCdr([&](RosMsgParser::NanoCDR_Serializer& enc) {
    enc.serializeUInt32(3);
    serializeMarker(enc, cube, true, true);
    serializeMarker(enc, sphere, true, true);
    serializeMarker(enc, line, true, true);
  });

  PJ::sdk::BuiltinObject hold;
  const auto* se = parseSceneEntities(f, payload, hold);
  ASSERT_NE(se, nullptr);
  ASSERT_EQ(se->entities.size(), 3u);
  EXPECT_TRUE(se->deletions.empty());

  EXPECT_EQ(se->entities[0].id, "1:a:1");
  EXPECT_EQ(se->entities[0].frame_id, "world");
  EXPECT_EQ(se->entities[0].timestamp_ns, 1'000'000'500);
  ASSERT_EQ(se->entities[0].cubes.size(), 1u);
  EXPECT_DOUBLE_EQ(se->entities[0].cubes[0].size.x, 2.0);
  EXPECT_DOUBLE_EQ(se->entities[0].cubes[0].size.z, 4.0);
  EXPECT_EQ(se->entities[0].cubes[0].color.r, 255);
  EXPECT_EQ(se->entities[0].cubes[0].color.g, 0);

  ASSERT_EQ(se->entities[1].spheres.size(), 1u);
  EXPECT_DOUBLE_EQ(se->entities[1].spheres[0].size.x, 0.5);

  ASSERT_EQ(se->entities[2].lines.size(), 1u);
  EXPECT_EQ(se->entities[2].lines[0].type, PJ::sdk::LineType::kLineStrip);
  ASSERT_EQ(se->entities[2].lines[0].points.size(), 3u);
  EXPECT_DOUBLE_EQ(se->entities[2].lines[0].points[2].y, 1.0);
  EXPECT_DOUBLE_EQ(se->entities[2].lines[0].thickness, 0.05);
}

TEST(RosParserTest, TextMarkerHumbleAndFoxyLayouts) {
  for (bool humble : {true, false}) {
    RosParserFixture f;
    f.setUp();
    const std::string def = markerDef(humble);
    ASSERT_TRUE(f.bindSchema("visualization_msgs/Marker", def)) << (humble ? "humble" : "foxy");

    MarkerWire text;
    text.type = 9;  // TEXT_VIEW_FACING
    text.scale = {0.0, 0.0, 0.25};
    text.text = "hello";

    auto payload = serializeCdr([&](RosMsgParser::NanoCDR_Serializer& enc) {
      serializeMarker(enc, text, /*has_texture_block=*/humble, /*has_mesh_file=*/humble);
    });

    PJ::sdk::BuiltinObject hold;
    const auto* se = parseSceneEntities(f, payload, hold);
    ASSERT_NE(se, nullptr) << (humble ? "humble" : "foxy");
    ASSERT_EQ(se->entities.size(), 1u);
    ASSERT_EQ(se->entities[0].texts.size(), 1u);
    EXPECT_EQ(se->entities[0].texts[0].text, "hello");
    EXPECT_TRUE(se->entities[0].texts[0].billboard);
    EXPECT_DOUBLE_EQ(se->entities[0].texts[0].font_size, 0.25);
  }
}

TEST(RosParserTest, Ros2IdlMarkerArrayPreservesTextAndIgnoresUnreferencedFiles) {
  const std::string humble_schema = std::string(80, '=') + R"(
IDL: visualization_msgs/msg/MarkerArray
module builtin_interfaces { module msg {
  struct Time { int32 sec; uint32 nanosec; };
  struct Duration { int32 sec; uint32 nanosec; };
}; };
module std_msgs { module msg {
  struct Header { builtin_interfaces::msg::Time stamp; string frame_id; };
  struct ColorRGBA { float r; float g; float b; float a; };
}; };
module geometry_msgs { module msg {
  struct Point { double x; double y; double z; };
  struct Quaternion { double x; double y; double z; double w; };
  struct Pose { Point position; Quaternion orientation; };
  struct Vector3 { double x; double y; double z; };
}; };
module sensor_msgs { module msg {
  struct CompressedImage { std_msgs::msg::Header header; string format; sequence<uint8> data; };
}; };
module visualization_msgs { module msg {
  struct UVCoordinate { float u; float v; };
  struct MeshFile { string filename; sequence<uint8> data; };
  struct Marker {
    std_msgs::msg::Header header;
    string ns; int32 id; int32 type; int32 action;
    geometry_msgs::msg::Pose pose; geometry_msgs::msg::Vector3 scale;
    std_msgs::msg::ColorRGBA color; builtin_interfaces::msg::Duration lifetime;
    boolean frame_locked;
    sequence<geometry_msgs::msg::Point> points; sequence<std_msgs::msg::ColorRGBA> colors;
    string texture_resource; sensor_msgs::msg::CompressedImage texture;
    sequence<UVCoordinate> uv_coordinates;
    string text; string mesh_resource; MeshFile mesh_file; boolean mesh_use_embedded_materials;
  };
  struct MarkerArray { sequence<Marker> markers; };
}; };
)";
  for (bool humble : {true, false}) {
    std::string schema = humble_schema;
    if (!humble) {
      const auto first = schema.find("    string texture_resource;");
      const auto last = schema.find("    string text;", first);
      schema.erase(first, last - first);
      const std::string mesh = "MeshFile mesh_file; ";
      schema.erase(schema.find(mesh), mesh.size());
    }
    schema += std::string(80, '=') +
              "\nIDL: unrelated/msg/Extra\n"
              "module unrelated { module msg { struct Extra { int32 uv_coordinates; int32 mesh_file; }; }; };\n";
    RosParserFixture f;
    f.setUp();
    ASSERT_TRUE(f.bindSchema("visualization_msgs/msg/MarkerArray", schema, "ros2idl"));
    MarkerWire text;
    text.type = 9;  // TEXT_VIEW_FACING
    text.text = "hello";
    text.scale = {0.0, 0.0, 0.25};
    const auto payload = serializeCdr([&](RosMsgParser::NanoCDR_Serializer& enc) {
      enc.serializeUInt32(1);
      serializeMarker(enc, text, humble, humble);
    });
    PJ::sdk::BuiltinObject hold;
    const auto* scene = parseSceneEntities(f, payload, hold);
    ASSERT_NE(scene, nullptr) << (humble ? "humble" : "foxy");
    ASSERT_EQ(scene->entities.size(), 1U);
    ASSERT_EQ(scene->entities[0].texts.size(), 1U);
    EXPECT_EQ(scene->entities[0].texts[0].text, "hello");
    EXPECT_DOUBLE_EQ(scene->entities[0].texts[0].font_size, 0.25);
  }
}

TEST(RosParserTest, MeshResourceMarkerProducesModel) {
  RosParserFixture f;
  f.setUp();
  const std::string def = markerDef(/*humble=*/true);
  ASSERT_TRUE(f.bindSchema("visualization_msgs/Marker", def));

  MarkerWire mesh;
  mesh.type = 10;  // MESH_RESOURCE
  mesh.scale = {1.0, 1.0, 1.0};
  mesh.mesh_resource = "package://robot/meshes/base.dae";
  mesh.mesh_use_embedded = false;  // -> override_color = true

  auto payload = serializeCdr([&](RosMsgParser::NanoCDR_Serializer& enc) { serializeMarker(enc, mesh, true, true); });

  PJ::sdk::BuiltinObject hold;
  const auto* se = parseSceneEntities(f, payload, hold);
  ASSERT_NE(se, nullptr);
  ASSERT_EQ(se->entities.size(), 1u);
  ASSERT_EQ(se->entities[0].models.size(), 1u);
  EXPECT_EQ(se->entities[0].models[0].url, "package://robot/meshes/base.dae");
  EXPECT_TRUE(se->entities[0].models[0].override_color);
}

// ROS 2 humble+ Markers can embed the mesh bytes inline via mesh_file (no resolvable URL needed). The
// bytes must survive whole and the media_type be inferred from the filename extension.
TEST(RosParserTest, MeshFileMarkerProducesEmbeddedModel) {
  RosParserFixture f;
  f.setUp();
  const std::string def = markerDef(/*humble=*/true);
  ASSERT_TRUE(f.bindSchema("visualization_msgs/Marker", def));

  const std::vector<uint8_t> glb = {'g', 'l', 'T', 'F', 0x02, 0x00, 0xAB, 0xCD, 0xEF};
  MarkerWire mesh;
  mesh.type = 10;  // MESH_RESOURCE
  mesh.scale = {1.0, 1.0, 1.0};
  mesh.mesh_filename = "car.glb";
  mesh.mesh_file_data = glb;      // embedded, no mesh_resource URL
  mesh.mesh_use_embedded = true;  // -> override_color = false

  auto payload = serializeCdr([&](RosMsgParser::NanoCDR_Serializer& enc) { serializeMarker(enc, mesh, true, true); });

  PJ::sdk::BuiltinObject hold;
  const auto* se = parseSceneEntities(f, payload, hold);
  ASSERT_NE(se, nullptr);
  ASSERT_EQ(se->entities.size(), 1u);
  ASSERT_EQ(se->entities[0].models.size(), 1u);  // embedded-only must still produce a model (guard fix)
  const auto& model = se->entities[0].models[0];
  EXPECT_EQ(model.data, glb);  // full bytes, not truncated/dropped
  EXPECT_EQ(model.media_type, "model/gltf-binary");
  EXPECT_TRUE(model.url.empty());
  EXPECT_FALSE(model.override_color);
}

// A marker with BOTH mesh_resource (url) and mesh_file (bytes) keeps both; the consumer prefers data.
TEST(RosParserTest, MeshFileAndUrlMarkerKeepsBoth) {
  RosParserFixture f;
  f.setUp();
  const std::string def = markerDef(/*humble=*/true);
  ASSERT_TRUE(f.bindSchema("visualization_msgs/Marker", def));

  const std::vector<uint8_t> stl = {0x73, 0x6F, 0x6C, 0x69, 0x64};  // "solid"
  MarkerWire mesh;
  mesh.type = 10;
  mesh.scale = {1.0, 1.0, 1.0};
  mesh.mesh_resource = "package://robot/meshes/arm.stl";
  mesh.mesh_filename = "arm.stl";
  mesh.mesh_file_data = stl;

  auto payload = serializeCdr([&](RosMsgParser::NanoCDR_Serializer& enc) { serializeMarker(enc, mesh, true, true); });

  PJ::sdk::BuiltinObject hold;
  const auto* se = parseSceneEntities(f, payload, hold);
  ASSERT_NE(se, nullptr);
  ASSERT_EQ(se->entities.size(), 1u);
  ASSERT_EQ(se->entities[0].models.size(), 1u);
  const auto& model = se->entities[0].models[0];
  EXPECT_EQ(model.data, stl);
  EXPECT_EQ(model.media_type, "model/stl");
  EXPECT_EQ(model.url, "package://robot/meshes/arm.stl");
}

// A non-mesh marker may still carry non-empty mesh_file bytes (nonconforming
// publisher). The parser must consume them for wire alignment without copying
// or attaching them to anything, and the NEXT marker in the array must decode
// intact. Guards the gating of the mesh_file copy to MESH_RESOURCE markers.
TEST(RosParserTest, NonMeshMarkerWithMeshFileBytesStaysAligned) {
  RosParserFixture f;
  f.setUp();
  const std::string def = markerArrayDef(/*humble=*/true);
  ASSERT_TRUE(f.bindSchema("visualization_msgs/MarkerArray", def));

  MarkerWire cube;
  cube.ns = "a";
  cube.id = 1;
  cube.type = 1;  // CUBE — not MESH_RESOURCE...
  cube.scale = {2.0, 3.0, 4.0};
  cube.mesh_filename = "ignored.glb";
  cube.mesh_file_data = {0xDE, 0xAD, 0xBE, 0xEF};  // ...yet mesh_file is non-empty

  MarkerWire sphere;
  sphere.ns = "a";
  sphere.id = 2;
  sphere.type = 2;  // SPHERE
  sphere.scale = {0.5, 0.5, 0.5};

  auto payload = serializeCdr([&](RosMsgParser::NanoCDR_Serializer& enc) {
    enc.serializeUInt32(2);
    serializeMarker(enc, cube, true, true);
    serializeMarker(enc, sphere, true, true);
  });

  PJ::sdk::BuiltinObject hold;
  const auto* se = parseSceneEntities(f, payload, hold);
  ASSERT_NE(se, nullptr);
  ASSERT_EQ(se->entities.size(), 2u);
  ASSERT_EQ(se->entities[0].cubes.size(), 1u);
  EXPECT_TRUE(se->entities[0].models.empty());    // stray bytes not attached to the cube
  ASSERT_EQ(se->entities[1].spheres.size(), 1u);  // next marker stayed aligned
  EXPECT_DOUBLE_EQ(se->entities[1].spheres[0].size.x, 0.5);
}

TEST(RosParserTest, MarkerDeleteAndDeleteAll) {
  RosParserFixture f;
  f.setUp();
  const std::string def = markerArrayDef(/*humble=*/true);
  ASSERT_TRUE(f.bindSchema("visualization_msgs/MarkerArray", def));

  MarkerWire del;
  del.ns = "a";
  del.id = 5;
  del.action = 2;  // DELETE
  del.sec = 7;

  MarkerWire del_all;
  del_all.action = 3;  // DELETEALL

  auto payload = serializeCdr([&](RosMsgParser::NanoCDR_Serializer& enc) {
    enc.serializeUInt32(2);
    serializeMarker(enc, del, true, true);
    serializeMarker(enc, del_all, true, true);
  });

  PJ::sdk::BuiltinObject hold;
  const auto* se = parseSceneEntities(f, payload, hold);
  ASSERT_NE(se, nullptr);
  EXPECT_TRUE(se->entities.empty());
  ASSERT_EQ(se->deletions.size(), 2u);
  EXPECT_EQ(se->deletions[0].type, PJ::sdk::SceneEntityDeletion::Type::kMatchingId);
  EXPECT_EQ(se->deletions[0].id, "1:a:5");
  EXPECT_EQ(se->deletions[0].timestamp_ns, 7'000'000'000);
  EXPECT_EQ(se->deletions[1].type, PJ::sdk::SceneEntityDeletion::Type::kAll);
}

TEST(RosParserTest, CubeListPerPointColors) {
  RosParserFixture f;
  f.setUp();
  const std::string def = markerDef(/*humble=*/true);
  ASSERT_TRUE(f.bindSchema("visualization_msgs/Marker", def));

  MarkerWire list;
  list.type = 6;  // CUBE_LIST
  list.scale = {0.1, 0.1, 0.1};
  list.points = {{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0}};
  list.colors = {{1.0f, 0.0f, 0.0f, 1.0f}, {0.0f, 1.0f, 0.0f, 1.0f}};

  auto payload = serializeCdr([&](RosMsgParser::NanoCDR_Serializer& enc) { serializeMarker(enc, list, true, true); });

  PJ::sdk::BuiltinObject hold;
  const auto* se = parseSceneEntities(f, payload, hold);
  ASSERT_NE(se, nullptr);
  ASSERT_EQ(se->entities.size(), 1u);
  ASSERT_EQ(se->entities[0].cubes.size(), 2u);
  EXPECT_EQ(se->entities[0].cubes[0].color.r, 255);
  EXPECT_EQ(se->entities[0].cubes[1].color.g, 255);
  EXPECT_DOUBLE_EQ(se->entities[0].cubes[1].pose.position.x, 1.0);
}

TEST(RosParserTest, PointsMarkerSkipped) {
  RosParserFixture f;
  f.setUp();
  const std::string def = markerDef(/*humble=*/true);
  ASSERT_TRUE(f.bindSchema("visualization_msgs/Marker", def));

  MarkerWire pts;
  pts.type = 8;  // POINTS
  pts.points = {{0.0, 0.0, 0.0}, {1.0, 1.0, 1.0}};

  auto payload = serializeCdr([&](RosMsgParser::NanoCDR_Serializer& enc) { serializeMarker(enc, pts, true, true); });

  PJ::sdk::BuiltinObject hold;
  const auto* se = parseSceneEntities(f, payload, hold);
  ASSERT_NE(se, nullptr);
  EXPECT_TRUE(se->entities.empty());
  EXPECT_TRUE(se->deletions.empty());
}

static const char* kLaserScanDef =
    "std_msgs/Header header\n"
    "float32 angle_min\nfloat32 angle_max\nfloat32 angle_increment\n"
    "float32 time_increment\nfloat32 scan_time\n"
    "float32 range_min\nfloat32 range_max\n"
    "float32[] ranges\nfloat32[] intensities\n"
    "================\nMSG: std_msgs/Header\nbuiltin_interfaces/Time stamp\nstring frame_id\n"
    "================\nMSG: builtin_interfaces/Time\nint32 sec\nuint32 nanosec\n";

// Serializes the LaserScan body after the header: the 7 float32 params plus
// the two variable-length float32 arrays.
void serializeLaserScanBody(
    RosMsgParser::NanoCDR_Serializer& enc, float angle_min, float angle_increment, float range_min, float range_max,
    const std::vector<float>& ranges, const std::vector<float>& intensities) {
  enc.serialize(RosMsgParser::FLOAT32, RosMsgParser::Variant(angle_min));
  const float angle_max = angle_min + angle_increment * static_cast<float>(ranges.empty() ? 0 : ranges.size() - 1);
  enc.serialize(RosMsgParser::FLOAT32, RosMsgParser::Variant(angle_max));
  enc.serialize(RosMsgParser::FLOAT32, RosMsgParser::Variant(angle_increment));
  enc.serialize(RosMsgParser::FLOAT32, RosMsgParser::Variant(0.0f));  // time_increment
  enc.serialize(RosMsgParser::FLOAT32, RosMsgParser::Variant(0.1f));  // scan_time
  enc.serialize(RosMsgParser::FLOAT32, RosMsgParser::Variant(range_min));
  enc.serialize(RosMsgParser::FLOAT32, RosMsgParser::Variant(range_max));
  enc.serializeUInt32(static_cast<uint32_t>(ranges.size()));
  for (float r : ranges) {
    enc.serialize(RosMsgParser::FLOAT32, RosMsgParser::Variant(r));
  }
  enc.serializeUInt32(static_cast<uint32_t>(intensities.size()));
  for (float v : intensities) {
    enc.serialize(RosMsgParser::FLOAT32, RosMsgParser::Variant(v));
  }
}

// Reads the float32 at byte offset `off` of point `index` in a packed cloud.
float laserCloudFloat(const PJ::sdk::PointCloud& cloud, uint32_t index, uint32_t off) {
  float v = 0.0f;
  std::memcpy(&v, cloud.data.data() + static_cast<size_t>(index) * cloud.point_step + off, sizeof(float));
  return v;
}

TEST(RosParserTest, LaserScanProducesPointCloudObject) {
  RosParserFixture f;
  f.setUp();
  const std::string def(kLaserScanDef);
  const PJ::Span<const uint8_t> def_span(reinterpret_cast<const uint8_t*>(def.data()), def.size());
  ASSERT_TRUE(f.bindSchema("sensor_msgs/LaserScan", kLaserScanDef));
  EXPECT_EQ(f.handle.classifySchema("sensor_msgs/LaserScan", def_span), PJ::sdk::BuiltinObjectType::kPointCloud);

  // 5 rays; NaN (i=1), below-min (i=2) and above-max (i=3) must drop.
  const std::vector<float> ranges = {1.0f, std::numeric_limits<float>::quiet_NaN(), 0.2f, 11.0f, 2.0f};
  auto payload = serializeCdr([&ranges](RosMsgParser::NanoCDR_Serializer& enc) {
    serializeHeader(enc, 11, 22, "laser");
    serializeLaserScanBody(enc, /*angle_min=*/-1.0f, /*angle_increment=*/0.5f, 0.5f, 10.0f, ranges, {});
  });

  auto* base = static_cast<PJ::MessageParserPluginBase*>(f.handle.context());
  ASSERT_NE(base, nullptr);
  const PJ::sdk::PayloadView view{PJ::Span<const uint8_t>(payload.data(), payload.size()), {}};
  auto rec = base->parseObject(1234, view);
  ASSERT_TRUE(rec.has_value()) << rec.error();
  EXPECT_FALSE(rec->ts.has_value());  // embedded ts disabled by default

  const auto* pc = pj_compat::getBuiltinObject<PJ::sdk::PointCloud>(rec->object);
  ASSERT_NE(pc, nullptr);
  EXPECT_EQ(pc->frame_id, "laser");
  EXPECT_EQ(pc->timestamp_ns, 1234);
  EXPECT_EQ(pc->height, 1u);
  EXPECT_EQ(pc->width, 2u);  // rays 0 and 4 kept
  EXPECT_EQ(pc->point_step, 12u);
  EXPECT_EQ(pc->row_step, 2u * 12u);
  EXPECT_TRUE(pc->is_dense);
  ASSERT_EQ(pc->fields.size(), 3u);
  EXPECT_EQ(pc->fields[0].name, "x");
  EXPECT_EQ(pc->fields[1].name, "y");
  EXPECT_EQ(pc->fields[2].name, "z");

  // Ray 0: theta = -1.0; ray 4: theta = -1.0 + 4*0.5 = 1.0 (double math, float output).
  EXPECT_EQ(laserCloudFloat(*pc, 0, 0), 1.0f * static_cast<float>(std::cos(-1.0)));
  EXPECT_EQ(laserCloudFloat(*pc, 0, 4), 1.0f * static_cast<float>(std::sin(-1.0)));
  EXPECT_EQ(laserCloudFloat(*pc, 0, 8), 0.0f);
  EXPECT_EQ(laserCloudFloat(*pc, 1, 0), 2.0f * static_cast<float>(std::cos(1.0)));
  EXPECT_EQ(laserCloudFloat(*pc, 1, 4), 2.0f * static_cast<float>(std::sin(1.0)));
}

TEST(RosParserTest, LaserScanIntensitiesPassThrough) {
  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.bindSchema("sensor_msgs/LaserScan", kLaserScanDef));

  const std::vector<float> ranges = {1.0f, std::numeric_limits<float>::infinity(), 3.0f};
  const std::vector<float> intensities = {10.0f, 20.0f, 30.0f};
  auto payload = serializeCdr([&](RosMsgParser::NanoCDR_Serializer& enc) {
    serializeHeader(enc, 1, 0, "laser");
    serializeLaserScanBody(enc, 0.0f, 0.1f, 0.5f, 10.0f, ranges, intensities);
  });

  auto* base = static_cast<PJ::MessageParserPluginBase*>(f.handle.context());
  ASSERT_NE(base, nullptr);
  const PJ::sdk::PayloadView view{PJ::Span<const uint8_t>(payload.data(), payload.size()), {}};
  auto rec = base->parseObject(1, view);
  ASSERT_TRUE(rec.has_value()) << rec.error();

  const auto* pc = pj_compat::getBuiltinObject<PJ::sdk::PointCloud>(rec->object);
  ASSERT_NE(pc, nullptr);
  EXPECT_EQ(pc->width, 2u);  // Inf ray dropped
  EXPECT_EQ(pc->point_step, 16u);
  ASSERT_EQ(pc->fields.size(), 4u);
  EXPECT_EQ(pc->fields[3].name, "intensity");
  EXPECT_EQ(pc->fields[3].offset, 12u);
  // Intensity follows its ray through the drop filter.
  EXPECT_EQ(laserCloudFloat(*pc, 0, 12), 10.0f);
  EXPECT_EQ(laserCloudFloat(*pc, 1, 12), 30.0f);
}

TEST(RosParserTest, LaserScanEmptyScanProducesEmptyCloud) {
  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.bindSchema("sensor_msgs/LaserScan", kLaserScanDef));

  auto payload = serializeCdr([](RosMsgParser::NanoCDR_Serializer& enc) {
    serializeHeader(enc, 1, 0, "laser");
    serializeLaserScanBody(enc, 0.0f, 0.1f, 0.5f, 10.0f, {}, {});
  });

  auto* base = static_cast<PJ::MessageParserPluginBase*>(f.handle.context());
  ASSERT_NE(base, nullptr);
  const PJ::sdk::PayloadView view{PJ::Span<const uint8_t>(payload.data(), payload.size()), {}};
  auto rec = base->parseObject(1, view);
  ASSERT_TRUE(rec.has_value()) << rec.error();

  const auto* pc = pj_compat::getBuiltinObject<PJ::sdk::PointCloud>(rec->object);
  ASSERT_NE(pc, nullptr);
  EXPECT_EQ(pc->width, 0u);
  EXPECT_EQ(pc->data.size(), 0u);
  EXPECT_TRUE(pc->is_dense);
}

// The catalog entry keeps the scalar route on the generic flatten: angle params and ranges[i]
// columns appear, subject to the user-configured array policy.
TEST(RosParserTest, LaserScanScalarRouteKeepsGenericFlatten) {
  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.bindSchema("sensor_msgs/LaserScan", kLaserScanDef));

  const std::vector<float> ranges = {1.5f, 2.5f};
  auto payload = serializeCdr([&ranges](RosMsgParser::NanoCDR_Serializer& enc) {
    serializeHeader(enc, 1, 0, "laser");
    serializeLaserScanBody(enc, -0.5f, 0.25f, 0.1f, 20.0f, ranges, {});
  });

  ASSERT_TRUE(f.parse(payload, 99));
  ASSERT_EQ(f.recorder.rows().size(), 1u);
  const auto& row = f.recorder.rows()[0];

  const auto* angle_min = PJ::sdk::testing::ParserWriteRecorder::findField(row, "/angle_min");
  ASSERT_NE(angle_min, nullptr);
  EXPECT_FLOAT_EQ(static_cast<float>(angle_min->numeric), -0.5f);

  const auto* range0 = PJ::sdk::testing::ParserWriteRecorder::findField(row, "/ranges[0]");
  ASSERT_NE(range0, nullptr);
  EXPECT_FLOAT_EQ(static_cast<float>(range0->numeric), 1.5f);

  const auto* frame_id = PJ::sdk::testing::ParserWriteRecorder::findField(row, "/header/frame_id");
  ASSERT_NE(frame_id, nullptr);
  EXPECT_EQ(frame_id->string_value, "laser");
}

static const char* kRosLog2Def =
    "builtin_interfaces/Time stamp\n"
    "uint8 level\nstring name\nstring msg\nstring file\nstring function\nuint32 line\n"
    "================\nMSG: builtin_interfaces/Time\nint32 sec\nuint32 nanosec\n";

static const char* kRosLog1Def =
    "std_msgs/Header header\n"
    "byte level\nstring name\nstring msg\nstring file\nstring function\nuint32 line\nstring[] topics\n"
    "================\nMSG: std_msgs/Header\nuint32 seq\ntime stamp\nstring frame_id\n";

std::vector<uint8_t> serializeRosLog2(
    int32_t sec, uint32_t nsec, uint8_t level, const std::string& name, const std::string& msg, uint32_t line) {
  return serializeCdr([&](RosMsgParser::NanoCDR_Serializer& enc) {
    enc.serialize(RosMsgParser::INT32, RosMsgParser::Variant(sec));
    enc.serialize(RosMsgParser::UINT32, RosMsgParser::Variant(nsec));
    enc.serialize(RosMsgParser::UINT8, RosMsgParser::Variant(level));
    enc.serializeString(name);
    enc.serializeString(msg);
    enc.serializeString("node.cpp");
    enc.serializeString("spin");
    enc.serializeUInt32(line);
  });
}

PJ::Expected<PJ::sdk::ObjectRecord> parseRosLogObject(
    RosParserFixture& f, const std::vector<uint8_t>& payload, PJ::Timestamp ts) {
  auto* base = static_cast<PJ::MessageParserPluginBase*>(f.handle.context());
  const PJ::sdk::PayloadView view{PJ::Span<const uint8_t>(payload.data(), payload.size()), {}};
  return base->parseObject(ts, view);
}

TEST(RosParserTest, RosLogClassifiedAsLog) {
  for (const char* type : {"rcl_interfaces/msg/Log", "rcl_interfaces/Log"}) {
    RosParserFixture f;
    f.setUp();
    const std::string def(kRosLog2Def);
    const PJ::Span<const uint8_t> def_span(reinterpret_cast<const uint8_t*>(def.data()), def.size());
    ASSERT_TRUE(f.bindSchema(type, kRosLog2Def)) << type;
    EXPECT_EQ(f.handle.classifySchema(type, def_span), PJ::sdk::BuiltinObjectType::kLog) << type;
  }
  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.handle.loadConfig(R"({"serialization":"ros1"})"));
  const std::string def(kRosLog1Def);
  const PJ::Span<const uint8_t> def_span(reinterpret_cast<const uint8_t*>(def.data()), def.size());
  ASSERT_TRUE(f.bindSchema("rosgraph_msgs/Log", kRosLog1Def, "ros1msg"));
  EXPECT_EQ(f.handle.classifySchema("rosgraph_msgs/Log", def_span), PJ::sdk::BuiltinObjectType::kLog);
}

TEST(RosParserTest, RosLog2DecodesAllFields) {
  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.bindSchema("rcl_interfaces/msg/Log", kRosLog2Def));

  auto rec = parseRosLogObject(f, serializeRosLog2(12, 345, 40, "/my_node", "boom", 77), 999);
  ASSERT_TRUE(rec.has_value()) << rec.error();
  const auto* log = pj_compat::getBuiltinObject<PJ::sdk::Log>(rec->object);
  ASSERT_NE(log, nullptr);
  EXPECT_EQ(log->timestamp_ns, 12LL * 1000000000LL + 345);
  EXPECT_EQ(log->level, PJ::sdk::Log::Level::kError);
  EXPECT_EQ(log->source, "/my_node");
  EXPECT_EQ(log->message, "boom");
  EXPECT_TRUE(log->category.empty());  // ROS logs have none
}

TEST(RosParserTest, RosLog2LevelMapping) {
  using Level = PJ::sdk::Log::Level;
  const std::vector<std::pair<uint8_t, Level>> table = {{10, Level::kDebug}, {20, Level::kInfo},  {30, Level::kWarning},
                                                        {40, Level::kError}, {50, Level::kFatal}, {7, Level::kUnknown}};
  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.bindSchema("rcl_interfaces/msg/Log", kRosLog2Def));
  for (const auto& [raw, expected] : table) {
    auto rec = parseRosLogObject(f, serializeRosLog2(1, 0, raw, "n", "m", 1), 5);
    ASSERT_TRUE(rec.has_value()) << rec.error();
    const auto* log = pj_compat::getBuiltinObject<PJ::sdk::Log>(rec->object);
    ASSERT_NE(log, nullptr);
    EXPECT_EQ(log->level, expected) << "raw level " << static_cast<int>(raw);
  }
}

TEST(RosParserTest, RosLog2ZeroStampFallsBackToRecordTimestamp) {
  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.bindSchema("rcl_interfaces/msg/Log", kRosLog2Def));
  auto rec = parseRosLogObject(f, serializeRosLog2(0, 0, 20, "n", "m", 1), 4242);
  ASSERT_TRUE(rec.has_value()) << rec.error();
  const auto* log = pj_compat::getBuiltinObject<PJ::sdk::Log>(rec->object);
  ASSERT_NE(log, nullptr);
  EXPECT_EQ(log->timestamp_ns, 4242);
}

TEST(RosParserTest, RosLog1DecodesFieldsWithTopics) {
  using Level = PJ::sdk::Log::Level;
  const std::vector<std::pair<uint8_t, Level>> table = {{1, Level::kDebug}, {2, Level::kInfo},   {4, Level::kWarning},
                                                        {8, Level::kError}, {16, Level::kFatal}, {3, Level::kUnknown}};
  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.handle.loadConfig(R"({"serialization":"ros1"})"));
  ASSERT_TRUE(f.bindSchema("rosgraph_msgs/Log", kRosLog1Def, "ros1msg"));

  for (const auto& [raw, expected] : table) {
    std::vector<uint8_t> payload;
    auto put = [&payload](const auto& value) {
      const auto* bytes = reinterpret_cast<const uint8_t*>(&value);
      payload.insert(payload.end(), bytes, bytes + sizeof(value));
    };
    auto put_string = [&](const std::string& s) {
      put(static_cast<uint32_t>(s.size()));
      payload.insert(payload.end(), s.begin(), s.end());
    };
    put(uint32_t{9});         // header.seq
    put(uint32_t{3});         // header.stamp.sec
    put(uint32_t{500});       // header.stamp.nsec
    put_string("frame");      // header.frame_id
    put(raw);                 // level
    put_string("/talker");    // name
    put_string("hello");      // msg
    put_string("talker.py");  // file
    put_string("publish");    // function
    put(uint32_t{123});       // line
    put(uint32_t{2});         // topics[2]
    put_string("/rosout");
    put_string("/chatter");

    auto rec = parseRosLogObject(f, payload, 5);
    ASSERT_TRUE(rec.has_value()) << rec.error();
    const auto* log = pj_compat::getBuiltinObject<PJ::sdk::Log>(rec->object);
    ASSERT_NE(log, nullptr);
    EXPECT_EQ(log->timestamp_ns, 3LL * 1000000000LL + 500);
    EXPECT_EQ(log->level, expected) << "raw level " << static_cast<int>(raw);
    EXPECT_EQ(log->source, "/talker");
    EXPECT_EQ(log->message, "hello");
  }
}

TEST(RosParserTest, RosLogScalarRouteKeepsGenericFlatten) {
  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.bindSchema("rcl_interfaces/msg/Log", kRosLog2Def));
  ASSERT_TRUE(f.parse(serializeRosLog2(1, 0, 30, "/n", "careful", 55), 99));
  ASSERT_EQ(f.recorder.rows().size(), 1u);
  const auto& row = f.recorder.rows()[0];

  const auto* level = PJ::sdk::testing::ParserWriteRecorder::findField(row, "/level");
  ASSERT_NE(level, nullptr);
  EXPECT_DOUBLE_EQ(level->numeric, 30.0);
  const auto* line = PJ::sdk::testing::ParserWriteRecorder::findField(row, "/line");
  ASSERT_NE(line, nullptr);
  EXPECT_DOUBLE_EQ(line->numeric, 55.0);
}

TEST(RosParserTest, RosLogTruncatedPayloadIsRejected) {
  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.bindSchema("rcl_interfaces/msg/Log", kRosLog2Def));
  auto payload = serializeRosLog2(1, 0, 20, "/n", "message text", 5);
  payload.resize(payload.size() - 12);  // cut into the file string
  auto rec = parseRosLogObject(f, payload, 5);
  EXPECT_FALSE(rec.has_value());

  // Header only.
  payload.resize(8);
  EXPECT_FALSE(parseRosLogObject(f, payload, 5).has_value());
}

static const char* kFoxgloveLogDef =
    "builtin_interfaces/Time timestamp\n"
    "uint8 level\nstring message\nstring name\nstring file\nuint32 line\n"
    "================\nMSG: builtin_interfaces/Time\nint32 sec\nuint32 nanosec\n";

static const char* kStatusTextDef =
    "std_msgs/Header header\nuint8 severity\nstring text\n"
    "================\nMSG: std_msgs/Header\nbuiltin_interfaces/Time stamp\nstring frame_id\n"
    "================\nMSG: builtin_interfaces/Time\nint32 sec\nuint32 nanosec\n";

static const char* kPx4LogMessageDef = "uint64 timestamp\nuint8 severity\nchar[127] text\n";
static const char* kPx4MavlinkLogDef = "uint64 timestamp\nchar[127] text\nuint8 severity\n";

std::vector<uint8_t> serializeStatusText(int32_t sec, uint8_t severity, const std::string& text) {
  return serializeCdr([&](RosMsgParser::NanoCDR_Serializer& enc) {
    enc.serialize(RosMsgParser::INT32, RosMsgParser::Variant(sec));
    enc.serialize(RosMsgParser::UINT32, RosMsgParser::Variant(uint32_t{7}));
    enc.serializeString("base_link");
    enc.serialize(RosMsgParser::UINT8, RosMsgParser::Variant(severity));
    enc.serializeString(text);
  });
}

std::vector<uint8_t> serializePx4Log(uint8_t severity, const std::string& text, bool severity_first) {
  return serializeCdr([&](RosMsgParser::NanoCDR_Serializer& enc) {
    enc.serialize(RosMsgParser::UINT64, RosMsgParser::Variant(uint64_t{123456}));
    auto put_text = [&] {
      for (size_t i = 0; i < 127; ++i) {
        const uint8_t c = i < text.size() ? static_cast<uint8_t>(text[i]) : uint8_t{0};
        enc.serialize(RosMsgParser::UINT8, RosMsgParser::Variant(c));
      }
    };
    if (severity_first) {
      enc.serialize(RosMsgParser::UINT8, RosMsgParser::Variant(severity));
      put_text();
    } else {
      put_text();
      enc.serialize(RosMsgParser::UINT8, RosMsgParser::Variant(severity));
    }
  });
}

TEST(RosParserTest, FoxgloveLogDecodesAllFields) {
  RosParserFixture f;
  f.setUp();
  const std::string def(kFoxgloveLogDef);
  const PJ::Span<const uint8_t> def_span(reinterpret_cast<const uint8_t*>(def.data()), def.size());
  ASSERT_TRUE(f.bindSchema("foxglove_msgs/msg/Log", kFoxgloveLogDef));
  EXPECT_EQ(f.handle.classifySchema("foxglove_msgs/msg/Log", def_span), PJ::sdk::BuiltinObjectType::kLog);

  for (uint8_t raw = 0; raw <= 6; ++raw) {
    auto payload = serializeCdr([&](RosMsgParser::NanoCDR_Serializer& enc) {
      enc.serialize(RosMsgParser::INT32, RosMsgParser::Variant(int32_t{12}));
      enc.serialize(RosMsgParser::UINT32, RosMsgParser::Variant(uint32_t{345}));
      enc.serialize(RosMsgParser::UINT8, RosMsgParser::Variant(raw));
      enc.serializeString("boom");
      enc.serializeString("/my_node");
      enc.serializeString("node.cpp");
      enc.serializeUInt32(77);
    });
    auto rec = parseRosLogObject(f, payload, 999);
    ASSERT_TRUE(rec.has_value()) << rec.error();
    const auto* log = pj_compat::getBuiltinObject<PJ::sdk::Log>(rec->object);
    ASSERT_NE(log, nullptr);
    EXPECT_EQ(log->timestamp_ns, 12LL * 1000000000LL + 345);
    EXPECT_EQ(log->level, raw <= 5 ? static_cast<PJ::sdk::Log::Level>(raw) : PJ::sdk::Log::Level::kUnknown);
    EXPECT_EQ(log->message, "boom");
    EXPECT_EQ(log->source, "/my_node");
  }
}

TEST(RosParserTest, StatusTextDecodesWithSyslogSeverity) {
  using Level = PJ::sdk::Log::Level;
  const std::vector<std::pair<uint8_t, Level>> table = {{0, Level::kFatal}, {1, Level::kFatal},   {2, Level::kFatal},
                                                        {3, Level::kError}, {4, Level::kWarning}, {5, Level::kInfo},
                                                        {6, Level::kInfo},  {7, Level::kDebug},   {8, Level::kUnknown}};
  RosParserFixture f;
  f.setUp();
  const std::string def(kStatusTextDef);
  const PJ::Span<const uint8_t> def_span(reinterpret_cast<const uint8_t*>(def.data()), def.size());
  ASSERT_TRUE(f.bindSchema("mavros_msgs/msg/StatusText", kStatusTextDef));
  EXPECT_EQ(f.handle.classifySchema("mavros_msgs/msg/StatusText", def_span), PJ::sdk::BuiltinObjectType::kLog);

  for (const auto& [raw, expected] : table) {
    auto rec = parseRosLogObject(f, serializeStatusText(3, raw, "GPS lost"), 5);
    ASSERT_TRUE(rec.has_value()) << rec.error();
    const auto* log = pj_compat::getBuiltinObject<PJ::sdk::Log>(rec->object);
    ASSERT_NE(log, nullptr);
    EXPECT_EQ(log->timestamp_ns, 3LL * 1000000000LL + 7);
    EXPECT_EQ(log->level, expected) << "raw severity " << static_cast<int>(raw);
    EXPECT_EQ(log->message, "GPS lost");
  }

  // Scalar route still runs (generic flatten).
  ASSERT_TRUE(f.parse(serializeStatusText(3, 4, "GPS lost"), 99));
  ASSERT_EQ(f.recorder.rows().size(), 1u);
  const auto* severity = PJ::sdk::testing::ParserWriteRecorder::findField(f.recorder.rows()[0], "/severity");
  ASSERT_NE(severity, nullptr);
  EXPECT_DOUBLE_EQ(severity->numeric, 4.0);
}

TEST(RosParserTest, Px4LogMessagesDecodeFixedText) {
  for (const auto& [type, def, severity_first] :
       {std::tuple{"px4_msgs/msg/LogMessage", kPx4LogMessageDef, true},
        std::tuple{"px4_msgs/msg/MavlinkLog", kPx4MavlinkLogDef, false}}) {
    RosParserFixture f;
    f.setUp();
    const std::string def_text(def);
    const PJ::Span<const uint8_t> def_span(reinterpret_cast<const uint8_t*>(def_text.data()), def_text.size());
    ASSERT_TRUE(f.bindSchema(type, def)) << type;
    EXPECT_EQ(f.handle.classifySchema(type, def_span), PJ::sdk::BuiltinObjectType::kLog) << type;

    auto payload = serializePx4Log(3, "[commander] Arming denied", severity_first);
    auto rec = parseRosLogObject(f, payload, 4242);
    ASSERT_TRUE(rec.has_value()) << type << ": " << rec.error();
    const auto* log = pj_compat::getBuiltinObject<PJ::sdk::Log>(rec->object);
    ASSERT_NE(log, nullptr);
    EXPECT_EQ(log->timestamp_ns, 4242) << type;  // boot-relative stamp is not used
    EXPECT_EQ(log->level, PJ::sdk::Log::Level::kError) << type;
    EXPECT_EQ(log->message, "[commander] Arming denied") << type;

    payload.resize(40);  // cut into the text array
    EXPECT_FALSE(parseRosLogObject(f, payload, 5).has_value()) << type;
  }
}

// Any std_msgs/Header topic on the generic-flatten route gains a single combined /header/stamp
// (seconds) alongside the split sec/nanosec leaves: a plottable series for diagnosing clock
// offset/skew against the message (log/publish) time.
TEST(RosParserTest, GenericHeaderedMessageEmitsCombinedHeaderStamp) {
  static const char* kHeaderedDef =
      "std_msgs/Header header\nfloat64 value\n"
      "================\nMSG: std_msgs/Header\nbuiltin_interfaces/Time stamp\nstring frame_id\n"
      "================\nMSG: builtin_interfaces/Time\nint32 sec\nuint32 nanosec\n";

  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.bindSchema("diag_msgs/Headered", kHeaderedDef));

  auto payload = serializeCdr([](RosMsgParser::NanoCDR_Serializer& enc) {
    serializeHeader(enc, 2, 500000000, "odom");  // 2.5 s
    enc.serialize(RosMsgParser::FLOAT64, RosMsgParser::Variant(1.0));
  });

  ASSERT_TRUE(f.parse(payload));
  ASSERT_EQ(f.recorder.rows().size(), 1u);
  const auto& row = f.recorder.rows()[0];

  const auto* stamp = findField(row, "/header/stamp");
  ASSERT_NE(stamp, nullptr);
  EXPECT_DOUBLE_EQ(stamp->numeric, 2.5);

  // The split leaves still flow through the generic flatten.
  const auto* sec = findField(row, "/header/stamp/sec");
  ASSERT_NE(sec, nullptr);
  EXPECT_DOUBLE_EQ(sec->numeric, 2.0);
  const auto* nsec = findField(row, "/header/stamp/nanosec");
  ASSERT_NE(nsec, nullptr);
  EXPECT_DOUBLE_EQ(nsec->numeric, 500000000.0);
  const auto* frame = findField(row, "/header/frame_id");
  ASSERT_NE(frame, nullptr);
  EXPECT_EQ(frame->string_value, "odom");
}

// ROS 1 has no split sec/nanosec leaves: its `time` builtin already flattens to a
// single /header/stamp (seconds), so the combined series must not be added on top.
// The datastore rejects a record carrying one field name twice, which would drop EVERY headered
// ROS 1 message.
TEST(RosParserTest, Ros1HeaderedMessageEmitsHeaderStampOnce) {
  static const char* kRos1HeaderedDef =
      "Header header\nfloat64 value\n"
      "================\nMSG: std_msgs/Header\nuint32 seq\ntime stamp\nstring frame_id\n";

  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.handle.loadConfig(R"({"serialization":"ros1"})"));
  ASSERT_TRUE(f.bindSchema("diag_msgs/Headered", kRos1HeaderedDef, "ros1msg"));

  // ROS 1 wire format: raw little-endian, no CDR encapsulation header.
  std::vector<uint8_t> payload;
  auto put = [&payload](const auto& value) {
    const auto* bytes = reinterpret_cast<const uint8_t*>(&value);
    payload.insert(payload.end(), bytes, bytes + sizeof(value));
  };
  put(uint32_t{7});          // header.seq
  put(uint32_t{2});          // header.stamp.sec
  put(uint32_t{500000000});  // header.stamp.nsec  -> 2.5 s
  const std::string frame_id = "odom";
  put(static_cast<uint32_t>(frame_id.size()));
  payload.insert(payload.end(), frame_id.begin(), frame_id.end());
  put(double{1.0});  // value

  ASSERT_TRUE(f.parse(payload));
  ASSERT_EQ(f.recorder.rows().size(), 1u);
  const auto& row = f.recorder.rows()[0];

  const auto stamp_columns = std::count_if(
      row.fields.begin(), row.fields.end(), [](const auto& field) { return field.name == "/header/stamp"; });
  EXPECT_EQ(stamp_columns, 1);

  const auto* stamp = findField(row, "/header/stamp");
  ASSERT_NE(stamp, nullptr);
  EXPECT_DOUBLE_EQ(stamp->numeric, 2.5);
  const auto* seq = findField(row, "/header/seq");
  ASSERT_NE(seq, nullptr);
  EXPECT_DOUBLE_EQ(seq->numeric, 7.0);
  const auto* frame = findField(row, "/header/frame_id");
  ASSERT_NE(frame, nullptr);
  EXPECT_EQ(frame->string_value, "odom");
}

// LaserScan flows through parseScalarsGeneric, so it gets the combined stamp too
// (/scan/header/stamp as a timeseries).
TEST(RosParserTest, LaserScanScalarRouteEmitsCombinedHeaderStamp) {
  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.bindSchema("sensor_msgs/LaserScan", kLaserScanDef));

  const std::vector<float> ranges = {1.5f, 2.5f};
  auto payload = serializeCdr([&ranges](RosMsgParser::NanoCDR_Serializer& enc) {
    serializeHeader(enc, 11, 22, "laser");  // 11.000000022 s
    serializeLaserScanBody(enc, -0.5f, 0.25f, 0.1f, 20.0f, ranges, {});
  });

  ASSERT_TRUE(f.parse(payload, 99));
  ASSERT_EQ(f.recorder.rows().size(), 1u);
  const auto& row = f.recorder.rows()[0];

  const auto* stamp = findField(row, "/header/stamp");
  ASSERT_NE(stamp, nullptr);
  EXPECT_NEAR(stamp->numeric, 11.0 + 22e-9, 1e-9);
}

// TFMessage uses a specialized scalar handler (not the generic flatten), so it
// emits the per-transform header stamp under each edge's own prefix, next to the
// existing translation/rotation columns.
TEST(RosParserTest, TFMessageScalarRouteEmitsPerTransformHeaderStamp) {
  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.bindSchema("tf2_msgs/TFMessage", kTFMessageDef));

  auto payload = serializeCdr([](RosMsgParser::NanoCDR_Serializer& enc) {
    enc.serializeUInt32(2);
    serializeHeader(enc, 1, 500, "world");  // 1.0000005 s
    enc.serializeString("base_link");
    serializeVector3(enc, 1.0, 2.0, 3.0);
    serializeQuaternion(enc, 0.0, 0.0, 0.0, 1.0);
    serializeHeader(enc, 2, 0, "base_link");  // 2.0 s
    enc.serializeString("sensor");
    serializeVector3(enc, 4.0, 5.0, 6.0);
    serializeQuaternion(enc, 0.0, 0.0, 0.0, 1.0);
  });

  ASSERT_TRUE(f.parse(payload));
  ASSERT_EQ(f.recorder.rows().size(), 1u);
  const auto& row = f.recorder.rows()[0];

  const auto* s0 = findField(row, "/world/base_link/header/stamp");
  ASSERT_NE(s0, nullptr);
  EXPECT_NEAR(s0->numeric, 1.0 + 500e-9, 1e-9);

  const auto* s1 = findField(row, "/base_link/sensor/header/stamp");
  ASSERT_NE(s1, nullptr);
  EXPECT_DOUBLE_EQ(s1->numeric, 2.0);

  // The transform values are emitted alongside the stamp.
  const auto* tx = findField(row, "/world/base_link/translation/x");
  ASSERT_NE(tx, nullptr);
  EXPECT_DOUBLE_EQ(tx->numeric, 1.0);
}

// Golden fixture: one real CDR sensor_msgs/msg/LaserScan message captured from
// a ROS 2 recording (1440 rays, range [0.3, 40.0], empty intensities,
// frame_id "base_link", header stamp 1779975681.103199244). Exercises the real
// wire alignment end to end.
TEST(RosParserTest, LaserScanRealCdrMessageFromBag) {
  std::ifstream in(std::string(PJ_ROS_PARSER_TEST_DATA_DIR) + "/laserscan_real_scan.cdr", std::ios::binary);
  ASSERT_TRUE(in.is_open());
  const std::vector<uint8_t> payload((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  ASSERT_EQ(payload.size(), 5824u);

  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.bindSchema("sensor_msgs/msg/LaserScan", kLaserScanDef));
  ASSERT_TRUE(f.handle.loadConfig(R"({"use_embedded_timestamp":true})"));

  auto* base = static_cast<PJ::MessageParserPluginBase*>(f.handle.context());
  ASSERT_NE(base, nullptr);
  const PJ::sdk::PayloadView view{PJ::Span<const uint8_t>(payload.data(), payload.size()), {}};
  auto rec = base->parseObject(1000, view);
  ASSERT_TRUE(rec.has_value()) << rec.error();

  // Embedded Header stamp drives the record time when the option is on.
  ASSERT_TRUE(rec->ts.has_value());
  EXPECT_EQ(*rec->ts, 1'779'975'681'103'199'244LL);

  const auto* pc = pj_compat::getBuiltinObject<PJ::sdk::PointCloud>(rec->object);
  ASSERT_NE(pc, nullptr);
  EXPECT_EQ(pc->frame_id, "base_link");
  EXPECT_EQ(pc->timestamp_ns, 1'779'975'681'103'199'244LL);
  // 1440 rays; 1041 are finite and inside [0.3, 40.0].
  EXPECT_EQ(pc->width, 1041u);
  EXPECT_EQ(pc->point_step, 12u);  // intensities[] is empty in this scan
  EXPECT_EQ(pc->row_step, pc->width * 12u);
  ASSERT_EQ(pc->data.size(), static_cast<size_t>(pc->width) * 12u);
  EXPECT_TRUE(pc->is_dense);

  // First kept ray is wire index 1: range 8.182730674743652 at
  // theta = angle_min + 1 * angle_increment (float wire values widened).
  const double kAngleMin = -3.1415927410125732;
  const double kAngleInc = 0.0043633198365569115;
  const double theta = kAngleMin + kAngleInc;
  EXPECT_NEAR(laserCloudFloat(*pc, 0, 0), 8.182730674743652 * std::cos(theta), 1e-4);
  EXPECT_NEAR(laserCloudFloat(*pc, 0, 4), 8.182730674743652 * std::sin(theta), 1e-4);

  // Every emitted point honors the wire's range bounds (dense output).
  for (uint32_t i = 0; i < pc->width; ++i) {
    const float x = laserCloudFloat(*pc, i, 0);
    const float y = laserCloudFloat(*pc, i, 4);
    const double r = std::sqrt(static_cast<double>(x) * x + static_cast<double>(y) * y);
    ASSERT_TRUE(std::isfinite(r));
    ASSERT_GE(r, 0.29);
    ASSERT_LE(r, 40.01);
  }
}

// Message-definition fragments shared by the four PosesInFrame schemas (identical leaf geometry types).
static const char* kGeometryLeavesDef =
    "================\nMSG: geometry_msgs/Pose\n"
    "geometry_msgs/Point position\ngeometry_msgs/Quaternion orientation\n"
    "================\nMSG: geometry_msgs/Point\nfloat64 x\nfloat64 y\nfloat64 z\n"
    "================\nMSG: geometry_msgs/Quaternion\nfloat64 x\nfloat64 y\nfloat64 z\nfloat64 w\n";

static const char* kHeaderDef =
    "================\nMSG: std_msgs/Header\nbuiltin_interfaces/Time stamp\nstring frame_id\n"
    "================\nMSG: builtin_interfaces/Time\nint32 sec\nuint32 nanosec\n";

TEST(RosParserTest, PoseArrayProducesPosesInFrameObject) {
  const std::string def =
      std::string("std_msgs/Header header\ngeometry_msgs/Pose[] poses\n") + kHeaderDef + kGeometryLeavesDef;

  RosParserFixture f;
  f.setUp();
  const PJ::Span<const uint8_t> def_span(reinterpret_cast<const uint8_t*>(def.data()), def.size());
  ASSERT_TRUE(f.bindSchema("geometry_msgs/PoseArray", def));
  EXPECT_EQ(f.handle.classifySchema("geometry_msgs/PoseArray", def_span), PJ::sdk::BuiltinObjectType::kPosesInFrame);

  const double half_sqrt2 = 0.7071067811865476;  // sin/cos(45°): a 90° yaw quaternion
  auto payload = serializeCdr([half_sqrt2](RosMsgParser::NanoCDR_Serializer& enc) {
    serializeHeader(enc, 10, 500, "map");
    enc.serializeUInt32(2);                                      // poses[] count
    serializeVector3(enc, 1.0, 2.0, 0.0);                        // poses[0].position
    serializeQuaternion(enc, 0.0, 0.0, 0.0, 1.0);                // poses[0].orientation (identity)
    serializeVector3(enc, 0.0, 0.0, 1.0);                        // poses[1].position
    serializeQuaternion(enc, 0.0, 0.0, half_sqrt2, half_sqrt2);  // poses[1].orientation (90° yaw)
  });

  auto* base = static_cast<PJ::MessageParserPluginBase*>(f.handle.context());
  ASSERT_NE(base, nullptr);
  const PJ::sdk::PayloadView view{PJ::Span<const uint8_t>(payload.data(), payload.size()), {}};
  auto rec = base->parseObject(1000, view);
  ASSERT_TRUE(rec.has_value());

  const auto* pf = pj_compat::getBuiltinObject<PJ::sdk::PosesInFrame>(rec->object);
  ASSERT_NE(pf, nullptr);
  EXPECT_EQ(pf->frame_id, "map");
  // use_embedded_timestamp_ is off by default: the object keeps the message
  // receive time and the record's ts override stays unset (same convention as
  // the other Header-bearing object handlers, e.g. Image / OccupancyGrid).
  EXPECT_EQ(pf->timestamp_ns, 1000);
  EXPECT_FALSE(rec->ts.has_value());

  ASSERT_EQ(pf->poses.size(), 2u);
  EXPECT_DOUBLE_EQ(pf->poses[0].position.x, 1.0);
  EXPECT_DOUBLE_EQ(pf->poses[0].position.y, 2.0);
  EXPECT_DOUBLE_EQ(pf->poses[0].position.z, 0.0);
  EXPECT_DOUBLE_EQ(pf->poses[0].orientation.w, 1.0);
  EXPECT_DOUBLE_EQ(pf->poses[1].position.z, 1.0);
  EXPECT_DOUBLE_EQ(pf->poses[1].orientation.z, half_sqrt2);
  EXPECT_DOUBLE_EQ(pf->poses[1].orientation.w, half_sqrt2);

  // End-to-end ingest must succeed: an object-bearing entry whose parse_scalars
  // fails would abort the message push and silently drop the object. The
  // large-array discard route returns a (possibly empty) row, so parse() is ok.
  ASSERT_TRUE(f.parse(payload, 1000));
}

TEST(RosParserTest, FoxglovePosesInFrameProducesPosesInFrameObject) {
  // Foxglove's ROS variant leads with a BARE builtin_interfaces/Time (not a
  // std_msgs/Header) and an explicit frame_id, then the poses.
  const std::string def =
      std::string("builtin_interfaces/Time timestamp\nstring frame_id\ngeometry_msgs/Pose[] poses\n") +
      "================\nMSG: builtin_interfaces/Time\nint32 sec\nuint32 nanosec\n" + kGeometryLeavesDef;

  RosParserFixture f;
  f.setUp();
  // Enable embedded timestamps (before bindSchema, like the other bare-Time
  // tests) so we also prove the bare Time is decoded — NOT misread as a Header —
  // and adopted as the object time.
  ASSERT_TRUE(f.handle.loadConfig(R"({"use_embedded_timestamp":true})"));
  const PJ::Span<const uint8_t> def_span(reinterpret_cast<const uint8_t*>(def.data()), def.size());
  ASSERT_TRUE(f.bindSchema("foxglove_msgs/PosesInFrame", def));
  EXPECT_EQ(f.handle.classifySchema("foxglove_msgs/PosesInFrame", def_span), PJ::sdk::BuiltinObjectType::kPosesInFrame);

  auto payload = serializeCdr([](RosMsgParser::NanoCDR_Serializer& enc) {
    enc.serialize(RosMsgParser::INT32, RosMsgParser::Variant(int32_t{7}));     // timestamp.sec
    enc.serialize(RosMsgParser::UINT32, RosMsgParser::Variant(uint32_t{42}));  // timestamp.nanosec
    enc.serializeString("odom");
    enc.serializeUInt32(1);                        // poses[] count
    serializeVector3(enc, 5.0, 6.0, 7.0);          // poses[0].position
    serializeQuaternion(enc, 0.0, 0.0, 0.0, 1.0);  // poses[0].orientation
  });

  auto* base = static_cast<PJ::MessageParserPluginBase*>(f.handle.context());
  ASSERT_NE(base, nullptr);
  const PJ::sdk::PayloadView view{PJ::Span<const uint8_t>(payload.data(), payload.size()), {}};
  auto rec = base->parseObject(1000, view);
  ASSERT_TRUE(rec.has_value());

  const auto* pf = pj_compat::getBuiltinObject<PJ::sdk::PosesInFrame>(rec->object);
  ASSERT_NE(pf, nullptr);
  EXPECT_EQ(pf->frame_id, "odom");
  EXPECT_EQ(pf->timestamp_ns, 7'000'000'042LL);  // bare Time decoded, embedded ts on
  ASSERT_TRUE(rec->ts.has_value());
  EXPECT_EQ(*rec->ts, 7'000'000'042LL);
  ASSERT_EQ(pf->poses.size(), 1u);
  EXPECT_DOUBLE_EQ(pf->poses[0].position.x, 5.0);
  EXPECT_DOUBLE_EQ(pf->poses[0].position.z, 7.0);
  EXPECT_DOUBLE_EQ(pf->poses[0].orientation.w, 1.0);
}

TEST(RosParserTest, PoseStampedProducesSinglePosePosesInFrameObject) {
  const std::string def =
      std::string("std_msgs/Header header\ngeometry_msgs/Pose pose\n") + kHeaderDef + kGeometryLeavesDef;

  RosParserFixture f;
  f.setUp();
  const PJ::Span<const uint8_t> def_span(reinterpret_cast<const uint8_t*>(def.data()), def.size());
  ASSERT_TRUE(f.bindSchema("geometry_msgs/PoseStamped", def));
  // Dual route: PoseStamped advertises the canonical object alongside its
  // existing per-axis scalar flatten (handlePoseStamped), exactly like
  // TransformStamped does for FrameTransforms.
  EXPECT_EQ(f.handle.classifySchema("geometry_msgs/PoseStamped", def_span), PJ::sdk::BuiltinObjectType::kPosesInFrame);

  auto payload = serializeCdr([](RosMsgParser::NanoCDR_Serializer& enc) {
    serializeHeader(enc, 3, 0, "base_link");
    serializeVector3(enc, 9.0, 8.0, 7.0);
    serializeQuaternion(enc, 0.0, 0.0, 0.0, 1.0);
  });

  auto* base = static_cast<PJ::MessageParserPluginBase*>(f.handle.context());
  ASSERT_NE(base, nullptr);
  const PJ::sdk::PayloadView view{PJ::Span<const uint8_t>(payload.data(), payload.size()), {}};
  auto rec = base->parseObject(1000, view);
  ASSERT_TRUE(rec.has_value());

  const auto* pf = pj_compat::getBuiltinObject<PJ::sdk::PosesInFrame>(rec->object);
  ASSERT_NE(pf, nullptr);
  EXPECT_EQ(pf->frame_id, "base_link");
  ASSERT_EQ(pf->poses.size(), 1u);
  EXPECT_DOUBLE_EQ(pf->poses[0].position.x, 9.0);
  EXPECT_DOUBLE_EQ(pf->poses[0].position.y, 8.0);
  EXPECT_DOUBLE_EQ(pf->poses[0].position.z, 7.0);
  EXPECT_DOUBLE_EQ(pf->poses[0].orientation.w, 1.0);

  // The scalar route still runs: the per-axis pose columns remain plottable.
  f.recorder.clear();
  ASSERT_TRUE(f.parse(payload, 1000));
  ASSERT_EQ(f.recorder.rows().size(), 1u);
  const auto& row = f.recorder.rows()[0];
  const auto* pos_x = PJ::sdk::testing::ParserWriteRecorder::findField(row, "/pose/position/x");
  ASSERT_NE(pos_x, nullptr);
  EXPECT_DOUBLE_EQ(pos_x->numeric, 9.0);
}

TEST(RosParserTest, PathProducesPosesInFrameObject) {
  // nav_msgs/Path: a path-level Header, then an array of PoseStamped (each with
  // its OWN Header). PosesInFrame is "poses in one frame at one instant", so the
  // object takes the PATH header's frame_id + stamp; the per-pose stamps and
  // frames are read and dropped.
  const std::string def = std::string("std_msgs/Header header\ngeometry_msgs/PoseStamped[] poses\n") + kHeaderDef +
                          "================\nMSG: geometry_msgs/PoseStamped\n"
                          "std_msgs/Header header\ngeometry_msgs/Pose pose\n" +
                          kGeometryLeavesDef;

  RosParserFixture f;
  f.setUp();
  // Embedded ts on so we can prove the object adopts the PATH stamp, not the
  // last per-pose stamp.
  ASSERT_TRUE(f.handle.loadConfig(R"({"use_embedded_timestamp":true})"));
  const PJ::Span<const uint8_t> def_span(reinterpret_cast<const uint8_t*>(def.data()), def.size());
  ASSERT_TRUE(f.bindSchema("nav_msgs/Path", def));
  EXPECT_EQ(f.handle.classifySchema("nav_msgs/Path", def_span), PJ::sdk::BuiltinObjectType::kPosesInFrame);

  auto payload = serializeCdr([](RosMsgParser::NanoCDR_Serializer& enc) {
    serializeHeader(enc, 20, 0, "map");  // PATH header: stamp = 20 s, frame "map"
    enc.serializeUInt32(2);              // poses[] count
    // poses[0]: own header (different stamp + frame — both must be ignored)
    serializeHeader(enc, 21, 0, "ignored_inner_0");
    serializeVector3(enc, 1.0, 0.0, 0.0);
    serializeQuaternion(enc, 0.0, 0.0, 0.0, 1.0);
    // poses[1]
    serializeHeader(enc, 22, 0, "ignored_inner_1");
    serializeVector3(enc, 2.0, 0.0, 0.0);
    serializeQuaternion(enc, 0.0, 0.0, 0.0, 1.0);
  });

  auto* base = static_cast<PJ::MessageParserPluginBase*>(f.handle.context());
  ASSERT_NE(base, nullptr);
  const PJ::sdk::PayloadView view{PJ::Span<const uint8_t>(payload.data(), payload.size()), {}};
  auto rec = base->parseObject(1000, view);
  ASSERT_TRUE(rec.has_value());

  const auto* pf = pj_compat::getBuiltinObject<PJ::sdk::PosesInFrame>(rec->object);
  ASSERT_NE(pf, nullptr);
  EXPECT_EQ(pf->frame_id, "map");                 // PATH frame, not an inner one
  EXPECT_EQ(pf->timestamp_ns, 20'000'000'000LL);  // PATH stamp, not 21/22 s
  ASSERT_TRUE(rec->ts.has_value());
  EXPECT_EQ(*rec->ts, 20'000'000'000LL);
  ASSERT_EQ(pf->poses.size(), 2u);
  EXPECT_DOUBLE_EQ(pf->poses[0].position.x, 1.0);
  EXPECT_DOUBLE_EQ(pf->poses[1].position.x, 2.0);
}

namespace {

// Binds `type` with `def`, checks it classifies as `expected`, and parses `payload` as an object.
PJ::Expected<PJ::sdk::ObjectRecord> parseNavObject(
    RosParserFixture& f, const char* type, const std::string& def, PJ::sdk::BuiltinObjectType expected,
    const std::vector<uint8_t>& payload) {
  const PJ::Span<const uint8_t> def_span(reinterpret_cast<const uint8_t*>(def.data()), def.size());
  EXPECT_TRUE(f.bindSchema(type, def));
  EXPECT_EQ(f.handle.classifySchema(type, def_span), expected);
  auto* base = static_cast<PJ::MessageParserPluginBase*>(f.handle.context());
  const PJ::sdk::PayloadView view{PJ::Span<const uint8_t>(payload.data(), payload.size()), {}};
  return base->parseObject(1000, view);
}

const std::string kPoseWithCovarianceStampedDef =
    std::string("std_msgs/Header header\ngeometry_msgs/PoseWithCovariance pose\n") + kHeaderDef +
    "================\nMSG: geometry_msgs/PoseWithCovariance\ngeometry_msgs/Pose pose\nfloat64[36] covariance\n" +
    kGeometryLeavesDef;

const std::string kParticleCloudDef = std::string("std_msgs/Header header\nnav2_msgs/Particle[] particles\n") +
                                      kHeaderDef +
                                      "================\nMSG: nav2_msgs/Particle\n"
                                      "geometry_msgs/Pose pose\nfloat64 weight\n" +
                                      kGeometryLeavesDef;

const std::string kPolygonStampedDef =
    std::string("std_msgs/Header header\ngeometry_msgs/Polygon polygon\n") + kHeaderDef +
    "================\nMSG: geometry_msgs/Polygon\ngeometry_msgs/Point32[] points\n"
    "================\nMSG: geometry_msgs/Point32\nfloat32 x\nfloat32 y\nfloat32 z\n";

const std::string kCostmapDef =
    std::string("std_msgs/Header header\nnav2_msgs/CostmapMetaData metadata\nuint8[] data\n") + kHeaderDef +
    "================\nMSG: nav2_msgs/CostmapMetaData\n"
    "builtin_interfaces/Time map_load_time\nbuiltin_interfaces/Time update_time\n"
    "string layer\nfloat32 resolution\nuint32 size_x\nuint32 size_y\n"
    "geometry_msgs/Pose origin\n" +
    kGeometryLeavesDef;

std::vector<uint8_t> serializeCostmap(uint32_t size_x, uint32_t size_y, const std::vector<uint8_t>& costs) {
  return serializeCdr([&](RosMsgParser::NanoCDR_Serializer& enc) {
    serializeHeader(enc, 4, 0, "odom");
    for (int i = 0; i < 2; ++i) {  // map_load_time, update_time
      enc.serialize(RosMsgParser::INT32, RosMsgParser::Variant(int32_t{0}));
      enc.serialize(RosMsgParser::UINT32, RosMsgParser::Variant(uint32_t{0}));
    }
    enc.serializeString("master");
    enc.serialize(RosMsgParser::FLOAT32, RosMsgParser::Variant(0.05f));
    enc.serializeUInt32(size_x);
    enc.serializeUInt32(size_y);
    serializeVector3(enc, -1.0, -2.0, 0.0);
    serializeQuaternion(enc, 0.0, 0.0, 0.0, 1.0);
    enc.serializeUInt32(static_cast<uint32_t>(costs.size()));
    for (uint8_t c : costs) {
      enc.serialize(RosMsgParser::UINT8, RosMsgParser::Variant(c));
    }
  });
}

}  // namespace

TEST(RosParserTest, PoseWithCovarianceStampedProducesSinglePosePosesInFrameObject) {
  RosParserFixture f;
  f.setUp();
  auto payload = serializeCdr([](RosMsgParser::NanoCDR_Serializer& enc) {
    serializeHeader(enc, 3, 0, "map");
    serializeVector3(enc, 1.5, -2.5, 0.0);
    serializeQuaternion(enc, 0.0, 0.0, 0.7071, 0.7071);
    for (int i = 0; i < 36; ++i) {
      enc.serialize(RosMsgParser::FLOAT64, RosMsgParser::Variant(0.25));
    }
  });
  auto rec = parseNavObject(
      f, "geometry_msgs/PoseWithCovarianceStamped", kPoseWithCovarianceStampedDef,
      PJ::sdk::BuiltinObjectType::kPosesInFrame, payload);
  ASSERT_TRUE(rec.has_value());
  const auto* pf = pj_compat::getBuiltinObject<PJ::sdk::PosesInFrame>(rec->object);
  ASSERT_NE(pf, nullptr);
  EXPECT_EQ(pf->frame_id, "map");
  ASSERT_EQ(pf->poses.size(), 1u);
  EXPECT_DOUBLE_EQ(pf->poses[0].position.x, 1.5);
  EXPECT_DOUBLE_EQ(pf->poses[0].position.y, -2.5);
  EXPECT_DOUBLE_EQ(pf->poses[0].orientation.z, 0.7071);

  // The scalar route keeps the pose and the covariance plottable.
  f.recorder.clear();
  ASSERT_TRUE(f.parse(payload, 1000));
  ASSERT_EQ(f.recorder.rows().size(), 1u);
  const auto& row = f.recorder.rows()[0];
  const auto* pos_x = PJ::sdk::testing::ParserWriteRecorder::findField(row, "/pose/pose/position/x");
  ASSERT_NE(pos_x, nullptr);
  EXPECT_DOUBLE_EQ(pos_x->numeric, 1.5);
  EXPECT_NE(PJ::sdk::testing::ParserWriteRecorder::findField(row, "/pose/covariance[0]"), nullptr);
}

TEST(RosParserTest, ParticleCloudProducesOnePosePerParticle) {
  RosParserFixture f;
  f.setUp();
  auto payload = serializeCdr([](RosMsgParser::NanoCDR_Serializer& enc) {
    serializeHeader(enc, 3, 0, "map");
    enc.serializeUInt32(3);
    for (int i = 0; i < 3; ++i) {
      serializeVector3(enc, static_cast<double>(i), 2.0 * i, 0.0);
      serializeQuaternion(enc, 0.0, 0.0, 0.0, 1.0);
      enc.serialize(RosMsgParser::FLOAT64, RosMsgParser::Variant(1.0 / 3.0));  // weight
    }
  });
  auto rec = parseNavObject(
      f, "nav2_msgs/ParticleCloud", kParticleCloudDef, PJ::sdk::BuiltinObjectType::kPosesInFrame, payload);
  ASSERT_TRUE(rec.has_value());
  const auto* pf = pj_compat::getBuiltinObject<PJ::sdk::PosesInFrame>(rec->object);
  ASSERT_NE(pf, nullptr);
  EXPECT_EQ(pf->frame_id, "map");
  ASSERT_EQ(pf->poses.size(), 3u);
  // The weight after each pose is skipped, so every particle stays aligned.
  EXPECT_DOUBLE_EQ(pf->poses[2].position.x, 2.0);
  EXPECT_DOUBLE_EQ(pf->poses[2].position.y, 4.0);
  EXPECT_DOUBLE_EQ(pf->poses[2].orientation.w, 1.0);
}

TEST(RosParserTest, ParticleCloudRejectsACountBeyondThePayload) {
  RosParserFixture f;
  f.setUp();
  auto payload = serializeCdr([](RosMsgParser::NanoCDR_Serializer& enc) {
    serializeHeader(enc, 3, 0, "map");
    enc.serializeUInt32(1'000'000);
    serializeVector3(enc, 0.0, 0.0, 0.0);
  });
  auto rec = parseNavObject(
      f, "nav2_msgs/ParticleCloud", kParticleCloudDef, PJ::sdk::BuiltinObjectType::kPosesInFrame, payload);
  EXPECT_FALSE(rec.has_value());
}

TEST(RosParserTest, PolygonStampedProducesAFrameLockedLineLoop) {
  RosParserFixture f;
  f.setUp();
  auto payload = serializeCdr([](RosMsgParser::NanoCDR_Serializer& enc) {
    serializeHeader(enc, 3, 0, "base_link");
    enc.serializeUInt32(4);
    const float corners[4][2] = {{0.5f, 0.3f}, {-0.5f, 0.3f}, {-0.5f, -0.3f}, {0.5f, -0.3f}};
    for (const auto& c : corners) {
      enc.serialize(RosMsgParser::FLOAT32, RosMsgParser::Variant(c[0]));
      enc.serialize(RosMsgParser::FLOAT32, RosMsgParser::Variant(c[1]));
      enc.serialize(RosMsgParser::FLOAT32, RosMsgParser::Variant(0.0f));
    }
  });
  auto rec = parseNavObject(
      f, "geometry_msgs/PolygonStamped", kPolygonStampedDef, PJ::sdk::BuiltinObjectType::kSceneEntities, payload);
  ASSERT_TRUE(rec.has_value());
  const auto* se = pj_compat::getBuiltinObject<PJ::sdk::SceneEntities>(rec->object);
  ASSERT_NE(se, nullptr);
  ASSERT_EQ(se->entities.size(), 1u);
  const auto& entity = se->entities[0];
  EXPECT_EQ(entity.frame_id, "base_link");
  EXPECT_EQ(entity.id, "polygon");
  EXPECT_TRUE(entity.frame_locked);
  EXPECT_EQ(entity.lifetime_ns, 0);
  ASSERT_EQ(entity.lines.size(), 1u);
  const auto& line = entity.lines[0];
  EXPECT_EQ(line.type, PJ::sdk::LineType::kLineLoop);
  EXPECT_TRUE(line.scale_invariant);
  EXPECT_GT(line.thickness, 0.0);
  EXPECT_DOUBLE_EQ(line.pose.orientation.w, 1.0);
  ASSERT_EQ(line.points.size(), 4u);
  EXPECT_FLOAT_EQ(static_cast<float>(line.points[2].x), -0.5f);
  EXPECT_FLOAT_EQ(static_cast<float>(line.points[2].y), -0.3f);
}

TEST(RosParserTest, PolygonStampedWithOnePointDrawsNoLine) {
  RosParserFixture f;
  f.setUp();
  auto payload = serializeCdr([](RosMsgParser::NanoCDR_Serializer& enc) {
    serializeHeader(enc, 3, 0, "base_link");
    enc.serializeUInt32(1);
    for (int i = 0; i < 3; ++i) {
      enc.serialize(RosMsgParser::FLOAT32, RosMsgParser::Variant(1.0f));
    }
  });
  auto rec = parseNavObject(
      f, "geometry_msgs/PolygonStamped", kPolygonStampedDef, PJ::sdk::BuiltinObjectType::kSceneEntities, payload);
  ASSERT_TRUE(rec.has_value());
  const auto* se = pj_compat::getBuiltinObject<PJ::sdk::SceneEntities>(rec->object);
  ASSERT_NE(se, nullptr);
  ASSERT_EQ(se->entities.size(), 1u);  // still replaces an earlier outline
  EXPECT_TRUE(se->entities[0].lines.empty());
}

TEST(RosParserTest, Nav2CostmapTranslatesCostsLikeTheNav2Publisher) {
  RosParserFixture f;
  f.setUp();
  const std::vector<uint8_t> costs = {0, 1, 128, 252, 253, 254, 255, 0};
  auto rec = parseNavObject(
      f, "nav2_msgs/Costmap", kCostmapDef, PJ::sdk::BuiltinObjectType::kOccupancyGrid, serializeCostmap(4, 2, costs));
  ASSERT_TRUE(rec.has_value());
  const auto* grid = pj_compat::getBuiltinObject<PJ::sdk::OccupancyGrid>(rec->object);
  ASSERT_NE(grid, nullptr);
  EXPECT_EQ(grid->frame_id, "odom");
  EXPECT_EQ(grid->width, 4u);
  EXPECT_EQ(grid->height, 2u);
  EXPECT_NEAR(grid->resolution, 0.05, 1e-6);
  EXPECT_DOUBLE_EQ(grid->origin.position.x, -1.0);
  EXPECT_DOUBLE_EQ(grid->origin.position.y, -2.0);
  EXPECT_DOUBLE_EQ(grid->origin.orientation.w, 1.0);
  ASSERT_EQ(grid->data.size(), costs.size());
  ASSERT_NE(grid->anchor, nullptr);  // translated cells are owned by the object
  const std::vector<int8_t> expected = {0, 1, 1 + (97 * 127) / 251, 98, 99, 100, -1, 0};
  for (size_t i = 0; i < expected.size(); ++i) {
    EXPECT_EQ(static_cast<int8_t>(grid->data.data()[i]), expected[i]) << "cost " << int(costs[i]);
  }
}

TEST(RosParserTest, Nav2CostmapRejectsASizeThatDoesNotMatchTheData) {
  RosParserFixture f;
  f.setUp();
  auto rec = parseNavObject(
      f, "nav2_msgs/Costmap", kCostmapDef, PJ::sdk::BuiltinObjectType::kOccupancyGrid,
      serializeCostmap(3, 3, {0, 0, 0, 0}));
  EXPECT_FALSE(rec.has_value());
}

namespace {

const std::string kCostmapUpdateDef =
    std::string("std_msgs/Header header\nuint32 x\nuint32 y\nuint32 size_x\nuint32 size_y\nuint8[] data\n") +
    kHeaderDef;

std::vector<uint8_t> serializeCostmapUpdate(
    uint32_t x, uint32_t y, uint32_t size_x, uint32_t size_y, const std::vector<uint8_t>& costs) {
  return serializeCdr([&](RosMsgParser::NanoCDR_Serializer& enc) {
    serializeHeader(enc, 4, 0, "odom");
    enc.serializeUInt32(x);
    enc.serializeUInt32(y);
    enc.serializeUInt32(size_x);
    enc.serializeUInt32(size_y);
    enc.serializeUInt32(static_cast<uint32_t>(costs.size()));
    for (uint8_t c : costs) {
      enc.serialize(RosMsgParser::UINT8, RosMsgParser::Variant(c));
    }
  });
}

}  // namespace

// From Jazzy on nav2 sends the full costmap_raw only when its size or origin changes; in between,
// costmap_raw_updates carries the changed window, in the same 0..255 costs.
TEST(RosParserTest, Nav2CostmapUpdateTranslatesCostsIntoAnOccupancyGridUpdate) {
  RosParserFixture f;
  f.setUp();
  const std::vector<uint8_t> costs = {0, 128, 253, 254, 255, 252};
  auto rec = parseNavObject(
      f, "nav2_msgs/CostmapUpdate", kCostmapUpdateDef, PJ::sdk::BuiltinObjectType::kOccupancyGridUpdate,
      serializeCostmapUpdate(7, 9, 3, 2, costs));
  ASSERT_TRUE(rec.has_value());
  const auto* update = pj_compat::getBuiltinObject<PJ::sdk::OccupancyGridUpdate>(rec->object);
  ASSERT_NE(update, nullptr);
  EXPECT_EQ(update->frame_id, "odom");
  EXPECT_EQ(update->x, 7);
  EXPECT_EQ(update->y, 9);
  EXPECT_EQ(update->width, 3u);
  EXPECT_EQ(update->height, 2u);
  ASSERT_EQ(update->data.size(), costs.size());
  ASSERT_NE(update->anchor, nullptr);
  const std::vector<int8_t> expected = {0, 1 + (97 * 127) / 251, 99, 100, -1, 98};
  for (size_t i = 0; i < expected.size(); ++i) {
    EXPECT_EQ(static_cast<int8_t>(update->data.data()[i]), expected[i]) << "cost " << int(costs[i]);
  }
}

TEST(RosParserTest, Nav2CostmapUpdateRejectsASizeThatDoesNotMatchTheData) {
  RosParserFixture f;
  f.setUp();
  auto rec = parseNavObject(
      f, "nav2_msgs/CostmapUpdate", kCostmapUpdateDef, PJ::sdk::BuiltinObjectType::kOccupancyGridUpdate,
      serializeCostmapUpdate(0, 0, 3, 3, {0, 0, 0, 0}));
  EXPECT_FALSE(rec.has_value());
}

// An offset past INT32_MAX cannot be placed: OccupancyGridUpdate offsets are int32.
TEST(RosParserTest, Nav2CostmapUpdateRejectsAnOffsetBeyondInt32) {
  RosParserFixture f;
  f.setUp();
  auto rec = parseNavObject(
      f, "nav2_msgs/CostmapUpdate", kCostmapUpdateDef, PJ::sdk::BuiltinObjectType::kOccupancyGridUpdate,
      serializeCostmapUpdate(0x80000000U, 0, 1, 1, {0}));
  EXPECT_FALSE(rec.has_value());
}

TEST(RosParserTest, OdometryProducesSinglePosePosesInFrameObject) {
  // nav_msgs/Odometry: the pose of child_frame_id in the header frame. Dual route: a one-element
  // PosesInFrame object alongside the per-axis scalar flatten (handleOdometry), as for PoseStamped.
  const std::string def = std::string(
                              "std_msgs/Header header\nstring child_frame_id\n"
                              "geometry_msgs/PoseWithCovariance pose\n"
                              "geometry_msgs/TwistWithCovariance twist\n") +
                          kHeaderDef + kGeometryLeavesDef +
                          "================\nMSG: geometry_msgs/PoseWithCovariance\n"
                          "geometry_msgs/Pose pose\nfloat64[36] covariance\n"
                          "================\nMSG: geometry_msgs/TwistWithCovariance\n"
                          "geometry_msgs/Twist twist\nfloat64[36] covariance\n"
                          "================\nMSG: geometry_msgs/Twist\n"
                          "geometry_msgs/Vector3 linear\ngeometry_msgs/Vector3 angular\n"
                          "================\nMSG: geometry_msgs/Vector3\nfloat64 x\nfloat64 y\nfloat64 z\n";

  RosParserFixture f;
  f.setUp();
  const PJ::Span<const uint8_t> def_span(reinterpret_cast<const uint8_t*>(def.data()), def.size());
  ASSERT_TRUE(f.bindSchema("nav_msgs/Odometry", def));
  EXPECT_EQ(f.handle.classifySchema("nav_msgs/Odometry", def_span), PJ::sdk::BuiltinObjectType::kPosesInFrame);

  auto payload = serializeCdr([](RosMsgParser::NanoCDR_Serializer& enc) {
    serializeHeader(enc, 5, 0, "odom");
    enc.serializeString("base_link");
    // pose.pose
    serializeVector3(enc, 1.0, 2.0, 3.0);          // position
    serializeQuaternion(enc, 0.0, 0.0, 0.0, 1.0);  // orientation (identity)
    for (int i = 0; i < 36; i++) {                 // pose.covariance[36]
      enc.serialize(RosMsgParser::FLOAT64, RosMsgParser::Variant(0.0));
    }
    // twist.twist
    serializeVector3(enc, 0.5, 0.0, 0.0);  // linear
    serializeVector3(enc, 0.0, 0.0, 0.1);  // angular
    for (int i = 0; i < 36; i++) {         // twist.covariance[36]
      enc.serialize(RosMsgParser::FLOAT64, RosMsgParser::Variant(0.0));
    }
  });

  auto* base = static_cast<PJ::MessageParserPluginBase*>(f.handle.context());
  ASSERT_NE(base, nullptr);
  const PJ::sdk::PayloadView view{PJ::Span<const uint8_t>(payload.data(), payload.size()), {}};
  auto rec = base->parseObject(1000, view);
  ASSERT_TRUE(rec.has_value());

  const auto* pf = pj_compat::getBuiltinObject<PJ::sdk::PosesInFrame>(rec->object);
  ASSERT_NE(pf, nullptr);
  EXPECT_EQ(pf->frame_id, "odom");  // header frame, NOT child_frame_id
  EXPECT_EQ(pf->timestamp_ns, 1000);
  EXPECT_FALSE(rec->ts.has_value());
  ASSERT_EQ(pf->poses.size(), 1u);
  EXPECT_DOUBLE_EQ(pf->poses[0].position.x, 1.0);
  EXPECT_DOUBLE_EQ(pf->poses[0].position.y, 2.0);
  EXPECT_DOUBLE_EQ(pf->poses[0].position.z, 3.0);
  EXPECT_DOUBLE_EQ(pf->poses[0].orientation.w, 1.0);

  // The scalar route still runs: the per-axis pose columns remain plottable.
  f.recorder.clear();
  ASSERT_TRUE(f.parse(payload, 1000));
  ASSERT_EQ(f.recorder.rows().size(), 1u);
  const auto& row = f.recorder.rows()[0];
  const auto* pos_x = PJ::sdk::testing::ParserWriteRecorder::findField(row, "/pose/pose/position/x");
  ASSERT_NE(pos_x, nullptr);
  EXPECT_DOUBLE_EQ(pos_x->numeric, 1.0);
}

// A message promoted to a builtin object still needs a time base: the datastore row is filed under
// the message/log clock, so without a stamp column the sensor's own time (and its frame) would be
// unreachable from a plot. Each of these schemas has a slim scalar route that reads only the header
// (plus the one count that is a real time series).

namespace {

// sensor_msgs/PointCloud2. point_cloud_interfaces/CompressedPointCloud2 opens
// identically (header, height, width) — see kCompressedPointCloud2Def below.
static const char* kPointCloud2Def =
    "std_msgs/Header header\nuint32 height\nuint32 width\nsensor_msgs/PointField[] fields\n"
    "bool is_bigendian\nuint32 point_step\nuint32 row_step\nuint8[] data\nbool is_dense\n"
    "================\nMSG: std_msgs/Header\nbuiltin_interfaces/Time stamp\nstring frame_id\n"
    "================\nMSG: builtin_interfaces/Time\nint32 sec\nuint32 nanosec\n"
    "================\nMSG: sensor_msgs/PointField\nstring name\nuint32 offset\nuint8 datatype\nuint32 count\n";

// A complete, valid PointCloud2 on the ROS 2 CDR wire. `point_step` and the
// SIZE of data[] are explicit so a test can make len(data)/point_step disagree
// with the declared width*height.
std::vector<uint8_t> serializePointCloud2(
    int32_t sec, uint32_t nsec, const std::string& frame_id, uint32_t height, uint32_t width, uint32_t point_step,
    uint32_t data_bytes) {
  return serializeCdr([&](RosMsgParser::NanoCDR_Serializer& enc) {
    serializeHeader(enc, sec, nsec, frame_id);
    enc.serializeUInt32(height);
    enc.serializeUInt32(width);
    enc.serializeUInt32(1);                                                              // fields[]: one PointField
    enc.serializeString("x");                                                            // fields[0].name
    enc.serializeUInt32(0);                                                              // fields[0].offset
    enc.serialize(RosMsgParser::UINT8, RosMsgParser::Variant(static_cast<uint8_t>(7)));  // FLOAT32
    enc.serializeUInt32(1);                                                              // fields[0].count
    enc.serialize(RosMsgParser::UINT8, RosMsgParser::Variant(static_cast<uint8_t>(0)));  // is_bigendian
    enc.serializeUInt32(point_step);
    enc.serializeUInt32(point_step * width);  // row_step
    enc.serializeUInt32(data_bytes);          // data[]: length prefix…
    for (uint32_t i = 0; i < data_bytes; ++i) {
      enc.serialize(RosMsgParser::UINT8, RosMsgParser::Variant(static_cast<uint8_t>(i & 0xFFu)));  // …then the bytes
    }
    enc.serialize(RosMsgParser::UINT8, RosMsgParser::Variant(static_cast<uint8_t>(1)));  // is_dense
  });
}

// ROS 1 wire helpers: raw little-endian, no CDR encapsulation or alignment
// padding, and a std_msgs/Header that leads with `seq`.
void appendRos1U32(std::vector<uint8_t>& out, uint32_t v) {
  for (unsigned i = 0; i < 4; ++i) {
    out.push_back(static_cast<uint8_t>((v >> (8 * i)) & 0xFFu));
  }
}

void appendRos1String(std::vector<uint8_t>& out, const std::string& s) {
  appendRos1U32(out, static_cast<uint32_t>(s.size()));
  out.insert(out.end(), s.begin(), s.end());
}

}  // namespace

TEST(RosParserTest, PointCloud2ScalarRouteEmitsHeaderAndPointCount) {
  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.bindSchema("sensor_msgs/PointCloud2", kPointCloud2Def));

  // Deliberately inconsistent: the producer DECLARES a 4 x 1024 grid but ships
  // only 48 bytes at 16 bytes/point. /num_points must report the 3 points that
  // are actually there, not the 4096 the header claims.
  const auto payload = serializePointCloud2(12, 250000000, "velodyne", 4, 1024, 16, 48);
  ASSERT_TRUE(f.parse(payload, 1000));
  ASSERT_EQ(f.recorder.rows().size(), 1u);
  const auto& row = f.recorder.rows()[0];
  EXPECT_EQ(row.timestamp, 1000);  // use_embedded_timestamp off → message clock

  const auto* stamp = findField(row, "/header/stamp");
  ASSERT_NE(stamp, nullptr);
  EXPECT_DOUBLE_EQ(stamp->numeric, 12.25);

  const auto* frame_id = findField(row, "/header/frame_id");
  ASSERT_NE(frame_id, nullptr);
  EXPECT_EQ(frame_id->string_value, "velodyne");

  const auto* num_points = findField(row, "/num_points");
  ASSERT_NE(num_points, nullptr);
  EXPECT_DOUBLE_EQ(num_points->numeric, 3.0) << "num_points must be len(data)/point_step, not width*height";

  // Exactly those three columns: no /header/seq on ROS 2, no layout metadata.
  EXPECT_EQ(row.fields.size(), 3u);
  EXPECT_EQ(findField(row, "/header/seq"), nullptr);
  EXPECT_EQ(findField(row, "/point_step"), nullptr);
  EXPECT_EQ(findField(row, "/height"), nullptr);
  EXPECT_EQ(findField(row, "/fields[0]/name"), nullptr);
}

TEST(RosParserTest, PointCloud2ScalarRouteRos1EmitsHeaderSeq) {
  RosParserFixture f;
  f.setUp();
  // ROS 1 first: bindSchema() round-trips the config, so `serialization` sticks.
  ASSERT_TRUE(f.handle.loadConfig(R"({"serialization":"ros1"})"));
  ASSERT_TRUE(f.bindSchema("sensor_msgs/PointCloud2", kPointCloud2Def));

  std::vector<uint8_t> payload;
  appendRos1U32(payload, 5);          // header.seq  (ROS 1 only)
  appendRos1U32(payload, 12);         // header.stamp.sec
  appendRos1U32(payload, 250000000);  // header.stamp.nsec
  appendRos1String(payload, "velodyne");
  appendRos1U32(payload, 1);   // height
  appendRos1U32(payload, 10);  // width  (declared: 10 points)
  appendRos1U32(payload, 1);   // fields[]: one PointField
  appendRos1String(payload, "x");
  appendRos1U32(payload, 0);    // fields[0].offset
  payload.push_back(7);         // fields[0].datatype = FLOAT32
  appendRos1U32(payload, 1);    // fields[0].count
  payload.push_back(0);         // is_bigendian
  appendRos1U32(payload, 16);   // point_step
  appendRos1U32(payload, 160);  // row_step
  appendRos1U32(payload, 32);   // data[]: 32 bytes = 2 points, NOT the declared 10
  payload.insert(payload.end(), 32, uint8_t{0xAB});
  payload.push_back(1);  // is_dense

  ASSERT_TRUE(f.parse(payload, 1000));
  ASSERT_EQ(f.recorder.rows().size(), 1u);
  const auto& row = f.recorder.rows()[0];

  const auto* seq = findField(row, "/header/seq");
  ASSERT_NE(seq, nullptr) << "ROS 1 headers carry seq and it must be emitted";
  EXPECT_DOUBLE_EQ(seq->numeric, 5.0);

  const auto* stamp = findField(row, "/header/stamp");
  ASSERT_NE(stamp, nullptr);
  EXPECT_DOUBLE_EQ(stamp->numeric, 12.25);

  const auto* frame_id = findField(row, "/header/frame_id");
  ASSERT_NE(frame_id, nullptr);
  EXPECT_EQ(frame_id->string_value, "velodyne");

  const auto* num_points = findField(row, "/num_points");
  ASSERT_NE(num_points, nullptr);
  EXPECT_DOUBLE_EQ(num_points->numeric, 2.0);  // 32 bytes / 16 bytes per point

  EXPECT_EQ(row.fields.size(), 4u);
}

// builtin_interfaces/Time.sec is INT32 on the ROS 2 wire. Read unsigned, a negative stamp becomes
// ~4.29e9 (a year-2106 date), a wholly wrong value.
TEST(RosParserTest, PointCloud2ScalarRouteHandlesNegativeHeaderSeconds) {
  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.bindSchema("sensor_msgs/PointCloud2", kPointCloud2Def));

  // sec = -3, nsec = 250 ms  ->  -3 + 0.25 = -2.75 s
  const auto payload = serializePointCloud2(-3, 250000000, "velodyne", 1, 3, 16, 48);
  ASSERT_TRUE(f.parse(payload, 1000));
  ASSERT_EQ(f.recorder.rows().size(), 1u);

  const auto* stamp = findField(f.recorder.rows()[0], "/header/stamp");
  ASSERT_NE(stamp, nullptr);
  EXPECT_DOUBLE_EQ(stamp->numeric, -2.75);
  EXPECT_LT(stamp->numeric, 0.0) << "a negative int32 sec must stay negative, not wrap to ~4.29e9";
}

// A negative stamp must not be adopted as the row's clock either: the
// `ts_ns > 0` guard leaves the row on the message time.
TEST(RosParserTest, NegativeHeaderSecondsNotAdoptedAsEmbeddedTimestamp) {
  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.handle.loadConfig(R"({"use_embedded_timestamp":true})"));
  ASSERT_TRUE(f.bindSchema("sensor_msgs/PointCloud2", kPointCloud2Def));

  const auto payload = serializePointCloud2(-3, 250000000, "velodyne", 1, 3, 16, 48);
  ASSERT_TRUE(f.parse(payload, 1000));
  ASSERT_EQ(f.recorder.rows().size(), 1u);
  EXPECT_EQ(f.recorder.rows()[0].timestamp, 1000);  // message clock, not the negative stamp
}

// The compressed counterpart gets the header series and NOTHING else: its blob
// is compressed, so len(data)/point_step counts nothing real, and the declared
// width*height would be the producer's claim rather than a measurement.
// point_step == 0 is malformed (no point occupies zero bytes). The route must
// not divide by it — the column is simply omitted for that message.
TEST(RosParserTest, PointCloud2ScalarRouteOmitsPointCountOnZeroPointStep) {
  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.bindSchema("sensor_msgs/PointCloud2", kPointCloud2Def));

  const auto payload = serializePointCloud2(1, 0, "velodyne", 1, 0, 0, 0);
  ASSERT_TRUE(f.parse(payload, 1000));
  ASSERT_EQ(f.recorder.rows().size(), 1u);
  const auto& row = f.recorder.rows()[0];

  EXPECT_NE(findField(row, "/header/stamp"), nullptr);  // the header still lands
  EXPECT_EQ(findField(row, "/num_points"), nullptr);
  EXPECT_EQ(row.fields.size(), 2u);
}

// A data[] length prefix that runs past the buffer means a truncated or corrupt
// message: reject it rather than reporting a fabricated point count.
TEST(RosParserTest, PointCloud2ScalarRouteRejectsOverlongDataLength) {
  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.bindSchema("sensor_msgs/PointCloud2", kPointCloud2Def));

  // Serialize a valid 3-point cloud, then overwrite the data[] length prefix
  // with a value far larger than the buffer.
  auto payload = serializePointCloud2(1, 0, "velodyne", 1, 3, 16, 48);
  const std::vector<uint8_t> needle = {48, 0, 0, 0};  // the data[] length, little-endian
  auto it = std::search(payload.rbegin(), payload.rend(), needle.rbegin(), needle.rend());
  ASSERT_NE(it, payload.rend());
  const size_t offset = payload.size() - static_cast<size_t>(std::distance(payload.rbegin(), it)) - needle.size();
  payload[offset] = 0xFF;
  payload[offset + 1] = 0xFF;
  payload[offset + 2] = 0xFF;
  payload[offset + 3] = 0x7F;

  EXPECT_FALSE(f.parse(payload, 1000));
  EXPECT_TRUE(f.recorder.rows().empty());
}

TEST(RosParserTest, CompressedPointCloud2ScalarRouteEmitsHeaderOnly) {
  static const char* kCompressedPointCloud2Def =
      "std_msgs/Header header\nuint32 height\nuint32 width\nsensor_msgs/PointField[] fields\n"
      "bool is_bigendian\nuint32 point_step\nuint32 row_step\nuint8[] compressed_data\n"
      "bool is_dense\nstring format\n"
      "================\nMSG: std_msgs/Header\nbuiltin_interfaces/Time stamp\nstring frame_id\n"
      "================\nMSG: builtin_interfaces/Time\nint32 sec\nuint32 nanosec\n"
      "================\nMSG: sensor_msgs/PointField\nstring name\nuint32 offset\nuint8 datatype\nuint32 count\n";

  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.bindSchema("point_cloud_interfaces/CompressedPointCloud2", kCompressedPointCloud2Def));

  const std::vector<uint8_t> blob = {0xCA, 0xFE, 0xBA, 0xBE};
  auto payload = serializeCdr([&blob](RosMsgParser::NanoCDR_Serializer& enc) {
    serializeHeader(enc, 11, 500000000, "velodyne");
    enc.serializeUInt32(1);                                                              // height
    enc.serializeUInt32(2048);                                                           // width
    enc.serializeUInt32(0);                                                              // fields[]: none
    enc.serialize(RosMsgParser::UINT8, RosMsgParser::Variant(static_cast<uint8_t>(0)));  // is_bigendian
    enc.serializeUInt32(16);                                                             // point_step
    enc.serializeUInt32(32768);                                                          // row_step
    enc.serializeUInt32(static_cast<uint32_t>(blob.size()));
    for (uint8_t b : blob) {
      enc.serialize(RosMsgParser::UINT8, RosMsgParser::Variant(b));
    }
    enc.serialize(RosMsgParser::UINT8, RosMsgParser::Variant(static_cast<uint8_t>(1)));  // is_dense
    enc.serializeString("cloudini");
  });

  ASSERT_TRUE(f.parse(payload, 1000));
  ASSERT_EQ(f.recorder.rows().size(), 1u);
  const auto& row = f.recorder.rows()[0];

  const auto* stamp = findField(row, "/header/stamp");
  ASSERT_NE(stamp, nullptr);
  EXPECT_DOUBLE_EQ(stamp->numeric, 11.5);

  const auto* frame_id = findField(row, "/header/frame_id");
  ASSERT_NE(frame_id, nullptr);
  EXPECT_EQ(frame_id->string_value, "velodyne");

  EXPECT_EQ(findField(row, "/num_points"), nullptr) << "a compressed blob has no measurable point count";
  EXPECT_EQ(row.fields.size(), 2u);
}

TEST(RosParserTest, FoxgloveCompressedPointCloudScalarRouteEmitsTimestampAndFrameId) {
  // BARE builtin_interfaces/Time + frame_id — no std_msgs/Header — so the
  // columns are the flat /timestamp + /frame_id pair, and readHeader() must not
  // be used (its ROS 1 seq branch would misalign the read).
  static const char* kDef =
      "builtin_interfaces/Time timestamp\nstring frame_id\ngeometry_msgs/Pose pose\n"
      "uint8[] data\nstring format\n"
      "================\nMSG: builtin_interfaces/Time\nint32 sec\nuint32 nanosec\n"
      "================\nMSG: geometry_msgs/Pose\n"
      "geometry_msgs/Point position\ngeometry_msgs/Quaternion orientation\n"
      "================\nMSG: geometry_msgs/Point\nfloat64 x\nfloat64 y\nfloat64 z\n"
      "================\nMSG: geometry_msgs/Quaternion\nfloat64 x\nfloat64 y\nfloat64 z\nfloat64 w\n";

  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.bindSchema("foxglove_msgs/CompressedPointCloud", kDef));

  const std::vector<uint8_t> blob = {0x44, 0x52, 0x41, 0x43};
  auto payload = serializeCdr([&blob](RosMsgParser::NanoCDR_Serializer& enc) {
    enc.serialize(RosMsgParser::INT32, RosMsgParser::Variant(static_cast<int32_t>(7)));      // timestamp.sec
    enc.serialize(RosMsgParser::UINT32, RosMsgParser::Variant(static_cast<uint32_t>(250)));  // timestamp.nanosec
    enc.serializeString("lidar_frame");
    serializeVector3(enc, 1.0, 2.0, 3.0);
    serializeQuaternion(enc, 0.0, 0.0, 0.0, 1.0);
    enc.serializeUInt32(static_cast<uint32_t>(blob.size()));
    for (uint8_t b : blob) {
      enc.serialize(RosMsgParser::UINT8, RosMsgParser::Variant(b));
    }
    enc.serializeString("draco");
  });

  ASSERT_TRUE(f.parse(payload, 1000));
  ASSERT_EQ(f.recorder.rows().size(), 1u);
  const auto& row = f.recorder.rows()[0];

  const auto* timestamp = findField(row, "/timestamp");
  ASSERT_NE(timestamp, nullptr);
  EXPECT_DOUBLE_EQ(timestamp->numeric, 7.0 + 250e-9);

  const auto* frame_id = findField(row, "/frame_id");
  ASSERT_NE(frame_id, nullptr);
  EXPECT_EQ(frame_id->string_value, "lidar_frame");

  // No point count exists in this wire format (the cloud is an opaque blob),
  // and the bare Time is NOT a header, so no /header/* columns either.
  EXPECT_EQ(row.fields.size(), 2u);
  EXPECT_EQ(findField(row, "/header/stamp"), nullptr);
  EXPECT_EQ(findField(row, "/num_points"), nullptr);
}

// Same signedness trap on the BARE builtin_interfaces/Time layout, which is
// read by readBareTime() rather than readHeader().
TEST(RosParserTest, FoxgloveCompressedPointCloudScalarRouteHandlesNegativeSeconds) {
  static const char* kDef =
      "builtin_interfaces/Time timestamp\nstring frame_id\ngeometry_msgs/Pose pose\n"
      "uint8[] data\nstring format\n"
      "================\nMSG: builtin_interfaces/Time\nint32 sec\nuint32 nanosec\n"
      "================\nMSG: geometry_msgs/Pose\n"
      "geometry_msgs/Point position\ngeometry_msgs/Quaternion orientation\n"
      "================\nMSG: geometry_msgs/Point\nfloat64 x\nfloat64 y\nfloat64 z\n"
      "================\nMSG: geometry_msgs/Quaternion\nfloat64 x\nfloat64 y\nfloat64 z\nfloat64 w\n";

  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.bindSchema("foxglove_msgs/CompressedPointCloud", kDef));

  auto payload = serializeCdr([](RosMsgParser::NanoCDR_Serializer& enc) {
    enc.serialize(RosMsgParser::INT32, RosMsgParser::Variant(static_cast<int32_t>(-3)));           // sec
    enc.serialize(RosMsgParser::UINT32, RosMsgParser::Variant(static_cast<uint32_t>(250000000)));  // nanosec
    enc.serializeString("lidar_frame");
    serializeVector3(enc, 0.0, 0.0, 0.0);
    serializeQuaternion(enc, 0.0, 0.0, 0.0, 1.0);
    enc.serializeUInt32(0);  // data[]: empty
    enc.serializeString("draco");
  });

  ASSERT_TRUE(f.parse(payload, 1000));
  ASSERT_EQ(f.recorder.rows().size(), 1u);
  const auto* timestamp = findField(f.recorder.rows()[0], "/timestamp");
  ASSERT_NE(timestamp, nullptr);
  EXPECT_DOUBLE_EQ(timestamp->numeric, -2.75);
}

TEST(RosParserTest, MarkerScalarRouteEmitsHeader) {
  RosParserFixture f;
  f.setUp();
  const std::string def = markerDef(/*humble=*/true);
  ASSERT_TRUE(f.bindSchema("visualization_msgs/Marker", def));

  MarkerWire m;
  m.sec = 42;
  m.nsec = 500000000;
  m.frame_id = "map";
  m.type = 1;  // CUBE
  auto payload = serializeCdr([&m](RosMsgParser::NanoCDR_Serializer& enc) {
    serializeMarker(enc, m, /*has_texture_block=*/true, /*has_mesh_file=*/true);
  });

  ASSERT_TRUE(f.parse(payload, 1000));
  ASSERT_EQ(f.recorder.rows().size(), 1u);
  const auto& row = f.recorder.rows()[0];

  const auto* stamp = findField(row, "/header/stamp");
  ASSERT_NE(stamp, nullptr);
  EXPECT_DOUBLE_EQ(stamp->numeric, 42.5);

  const auto* frame_id = findField(row, "/header/frame_id");
  ASSERT_NE(frame_id, nullptr);
  EXPECT_EQ(frame_id->string_value, "map");

  // Header only — nothing else about a marker belongs on a time axis.
  EXPECT_EQ(row.fields.size(), 2u);
}

// A MarkerArray has no top-level header (only its elements do), so its scalar
// route stays the empty one: no row is written at all.
TEST(RosParserTest, MarkerArrayScalarRouteStaysEmpty) {
  RosParserFixture f;
  f.setUp();
  const std::string def = markerArrayDef(/*humble=*/true);
  ASSERT_TRUE(f.bindSchema("visualization_msgs/MarkerArray", def));

  MarkerWire m;
  auto payload = serializeCdr([&m](RosMsgParser::NanoCDR_Serializer& enc) {
    enc.serializeUInt32(1);
    serializeMarker(enc, m, /*has_texture_block=*/true, /*has_mesh_file=*/true);
  });

  ASSERT_TRUE(f.parse(payload, 1000));
  EXPECT_TRUE(f.recorder.rows().empty());
}

static const char* kGridMapDef =
    "grid_map_msgs/GridMapInfo info\nstring[] layers\nstring[] basic_layers\n"
    "std_msgs/Float32MultiArray[] data\nuint16 outer_start_index\nuint16 inner_start_index\n"
    "================\nMSG: grid_map_msgs/GridMapInfo\n"
    "std_msgs/Header header\nfloat64 resolution\nfloat64 length_x\nfloat64 length_y\ngeometry_msgs/Pose pose\n"
    "================\nMSG: std_msgs/Header\nbuiltin_interfaces/Time stamp\nstring frame_id\n"
    "================\nMSG: builtin_interfaces/Time\nint32 sec\nuint32 nanosec\n"
    "================\nMSG: geometry_msgs/Pose\n"
    "geometry_msgs/Point position\ngeometry_msgs/Quaternion orientation\n"
    "================\nMSG: geometry_msgs/Point\nfloat64 x\nfloat64 y\nfloat64 z\n"
    "================\nMSG: geometry_msgs/Quaternion\nfloat64 x\nfloat64 y\nfloat64 z\nfloat64 w\n"
    "================\nMSG: std_msgs/Float32MultiArray\nstd_msgs/MultiArrayLayout layout\nfloat32[] data\n"
    "================\nMSG: std_msgs/MultiArrayLayout\nstd_msgs/MultiArrayDimension[] dim\nuint32 data_offset\n"
    "================\nMSG: std_msgs/MultiArrayDimension\nstring label\nuint32 size\nuint32 stride\n";

// The ROS 1 definition as recorded by rosbag (uint32 seq + `time stamp` header).
static const char* kGridMapRos1Def =
    "grid_map_msgs/GridMapInfo info\nstring[] layers\nstring[] basic_layers\n"
    "std_msgs/Float32MultiArray[] data\nuint16 outer_start_index\nuint16 inner_start_index\n"
    "================\nMSG: grid_map_msgs/GridMapInfo\n"
    "std_msgs/Header header\nfloat64 resolution\nfloat64 length_x\nfloat64 length_y\ngeometry_msgs/Pose pose\n"
    "================\nMSG: std_msgs/Header\nuint32 seq\ntime stamp\nstring frame_id\n"
    "================\nMSG: geometry_msgs/Pose\nPoint position\nQuaternion orientation\n"
    "================\nMSG: geometry_msgs/Point\nfloat64 x\nfloat64 y\nfloat64 z\n"
    "================\nMSG: geometry_msgs/Quaternion\nfloat64 x\nfloat64 y\nfloat64 z\nfloat64 w\n"
    "================\nMSG: std_msgs/Float32MultiArray\nMultiArrayLayout layout\nfloat32[] data\n"
    "================\nMSG: std_msgs/MultiArrayLayout\nMultiArrayDimension[] dim\nuint32 data_offset\n"
    "================\nMSG: std_msgs/MultiArrayDimension\nstring label\nuint32 size\nuint32 stride\n";

/// A grid_map layer: {label, size, stride} dims, data_offset and the floats.
struct GridMapLayerWire {
  std::vector<std::tuple<std::string, uint32_t, uint32_t>> dims;
  uint32_t data_offset = 0;
  std::vector<float> data;
};

/// grid_map's own layout for a size_x x size_y matrix (column-major Eigen).
GridMapLayerWire gridMapLayer(std::vector<float> data, uint32_t size_x, uint32_t size_y) {
  return {
      .dims = {{"column_index", size_y, size_x * size_y}, {"row_index", size_x, size_x}},
      .data_offset = 0,
      .data = std::move(data)};
}

struct GridMapWire {
  int32_t sec = 7;
  uint32_t nsec = 500000000;
  std::string frame_id = "odom";
  double resolution = 0.5;
  double length_x = 1.5;
  double length_y = 1.0;
  double center_x = 10.0;
  double center_y = 20.0;
  std::vector<std::string> layers = {"elevation"};
  std::vector<std::string> basic_layers;
  std::vector<GridMapLayerWire> data = {gridMapLayer({0, 1, 2, 3, 4, 5}, 3, 2)};
  uint16_t outer_start_index = 0;
  uint16_t inner_start_index = 0;
};

/// The raw CDR encoder (what NanoCDR_Serializer wraps) so the same body can be
/// emitted with either encapsulation endianness.
std::vector<uint8_t> serializeGridMap(
    const GridMapWire& w, nanocdr::Endianness endianness = nanocdr::Endianness::CDR_LITTLE_ENDIAN) {
  nanocdr::CdrHeader header;
  header.endianness = endianness;
  std::vector<uint8_t> storage;
  nanocdr::Encoder enc(header, storage);
  const auto strings = [&](const std::vector<std::string>& v) {
    enc.encode(static_cast<uint32_t>(v.size()));
    for (const auto& str : v) {
      enc.encode(str);
    }
  };
  enc.encode(w.sec);
  enc.encode(w.nsec);
  enc.encode(w.frame_id);
  for (double v : {w.resolution, w.length_x, w.length_y, w.center_x, w.center_y, 0.0, 0.0, 0.0, 0.0, 1.0}) {
    enc.encode(v);
  }
  strings(w.layers);
  strings(w.basic_layers);
  enc.encode(static_cast<uint32_t>(w.data.size()));
  for (const auto& layer : w.data) {
    enc.encode(static_cast<uint32_t>(layer.dims.size()));
    for (const auto& [label, size, stride] : layer.dims) {
      enc.encode(label);
      enc.encode(size);
      enc.encode(stride);
    }
    enc.encode(layer.data_offset);
    enc.encode(static_cast<uint32_t>(layer.data.size()));
    for (float v : layer.data) {
      enc.encode(v);
    }
  }
  enc.encode(w.outer_start_index);
  enc.encode(w.inner_start_index);
  return storage;
}

void appendRos1F64(std::vector<uint8_t>& out, double v) {
  uint64_t bits = 0;
  std::memcpy(&bits, &v, sizeof(bits));
  for (unsigned i = 0; i < 8; ++i) {
    out.push_back(static_cast<uint8_t>((bits >> (8 * i)) & 0xFFu));
  }
}

float gridCell(const PJ::sdk::GridMap& g, uint32_t c, uint32_t r, size_t field = 0) {
  float v = 0.0f;
  std::memcpy(&v, g.data.data() + r * g.row_stride + c * g.cell_stride + g.fields[field].offset, sizeof(float));
  return v;
}

std::vector<float> gridRowMajor(const PJ::sdk::GridMap& g, size_t field = 0) {
  std::vector<float> out;
  for (uint32_t r = 0; r < g.row_count; ++r) {
    for (uint32_t c = 0; c < g.column_count; ++c) {
      out.push_back(gridCell(g, c, r, field));
    }
  }
  return out;
}

PJ::Expected<PJ::sdk::ObjectRecord> parseObject(RosParserFixture& f, const std::vector<uint8_t>& payload) {
  auto* base = static_cast<PJ::MessageParserPluginBase*>(f.handle.context());
  EXPECT_NE(base, nullptr);
  const PJ::sdk::PayloadView view{PJ::Span<const uint8_t>(payload.data(), payload.size()), {}};
  return base->parseObject(1234, view);
}

TEST(RosParserTest, GridMapClassifiedWithoutLoadConfig) {
  RosParserFixture f;
  f.setUp();
  const std::string def(kGridMapDef);
  const PJ::Span<const uint8_t> def_span(reinterpret_cast<const uint8_t*>(def.data()), def.size());
  ASSERT_TRUE(f.bindSchemaRaw("grid_map_msgs/msg/GridMap", def));
  EXPECT_EQ(f.handle.classifySchema("grid_map_msgs/msg/GridMap", def_span), PJ::sdk::BuiltinObjectType::kGridMap);

  RosParserFixture g;
  g.setUp();
  ASSERT_TRUE(g.bindSchemaRaw("grid_map_msgs/GridMap", def));
  EXPECT_EQ(g.handle.classifySchema("grid_map_msgs/GridMap", def_span), PJ::sdk::BuiltinObjectType::kGridMap);
}

TEST(RosParserTest, GridMapRos2ProducesTranscodedObject) {
  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.bindSchema("grid_map_msgs/msg/GridMap", kGridMapDef));
  ASSERT_TRUE(f.handle.loadConfig(R"({"use_embedded_timestamp":true})"));

  GridMapWire w;
  w.outer_start_index = 1;  // ring buffer rotated along x
  auto rec = parseObject(f, serializeGridMap(w));
  ASSERT_TRUE(rec.has_value()) << rec.error();
  ASSERT_TRUE(rec->ts.has_value());
  EXPECT_EQ(*rec->ts, 7'500'000'000LL);

  const auto* g = pj_compat::getBuiltinObject<PJ::sdk::GridMap>(rec->object);
  ASSERT_NE(g, nullptr);
  EXPECT_EQ(g->frame_id, "odom");
  EXPECT_EQ(g->timestamp_ns, 7'500'000'000LL);
  EXPECT_EQ(g->column_count, 3u);
  EXPECT_EQ(g->row_count, 2u);
  EXPECT_DOUBLE_EQ(g->cell_size.x, 0.5);
  EXPECT_DOUBLE_EQ(g->cell_size.y, 0.5);
  EXPECT_DOUBLE_EQ(g->origin.position.x, 10.0 - 0.75);
  EXPECT_DOUBLE_EQ(g->origin.position.y, 20.0 - 0.5);
  EXPECT_DOUBLE_EQ(g->origin.position.z, 0.0);
  ASSERT_EQ(g->fields.size(), 1u);
  EXPECT_EQ(g->fields[0].name, "elevation");
  // Same golden as the transcoder unit test: axis flip + outer ring start of 1.
  EXPECT_EQ(gridRowMajor(*g), (std::vector<float>{3, 5, 4, 0, 2, 1}));
  EXPECT_NE(g->anchor, nullptr) << "transcoded bytes are owned, not a payload view";
  EXPECT_TRUE(PJ::validateGridMap(*g).has_value());
}

TEST(RosParserTest, GridMapBigEndianCdrDecodesLikeLittleEndian) {
  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.bindSchema("grid_map_msgs/msg/GridMap", kGridMapDef));

  GridMapWire w;
  w.outer_start_index = 1;
  const auto little = serializeGridMap(w);
  const auto big = serializeGridMap(w, nanocdr::Endianness::CDR_BIG_ENDIAN);
  ASSERT_EQ(big[1] & 1u, 0u) << "encapsulation header must say big-endian";
  ASSERT_NE(big, little);

  auto rec = parseObject(f, big);
  ASSERT_TRUE(rec.has_value()) << rec.error();
  const auto* g = pj_compat::getBuiltinObject<PJ::sdk::GridMap>(rec->object);
  ASSERT_NE(g, nullptr);
  EXPECT_EQ(g->frame_id, "odom");
  EXPECT_DOUBLE_EQ(g->cell_size.x, 0.5);
  EXPECT_EQ(gridRowMajor(*g), (std::vector<float>{3, 5, 4, 0, 2, 1}));
}

TEST(RosParserTest, GridMapDataOffsetAndTrailingElementsSkipped) {
  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.bindSchema("grid_map_msgs/msg/GridMap", kGridMapDef));

  GridMapWire w;
  w.data[0].data_offset = 2;
  w.data[0].data = {-1, -1, 0, 1, 2, 3, 4, 5, 99, 99};  // 2 leading + 2 trailing
  auto rec = parseObject(f, serializeGridMap(w));
  ASSERT_TRUE(rec.has_value()) << rec.error();
  const auto* g = pj_compat::getBuiltinObject<PJ::sdk::GridMap>(rec->object);
  ASSERT_NE(g, nullptr);
  EXPECT_EQ(gridRowMajor(*g), (std::vector<float>{5, 4, 3, 2, 1, 0}));
  EXPECT_EQ(g->data.size(), 24u) << "only the 6-cell window is transcoded";

  // The window must lie inside the declared array even when the array is
  // long enough in total.
  w.data[0].data_offset = 5;
  EXPECT_FALSE(parseObject(f, serializeGridMap(w)).has_value());
}

TEST(RosParserTest, GridMapOversizedDeclaredFloatCountRejected) {
  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.bindSchema("grid_map_msgs/msg/GridMap", kGridMapDef));

  // The float count is the last uint32 before the 6 floats and the two uint16
  // start indices; patch it to 100 million trailing elements.
  auto payload = serializeGridMap(GridMapWire{});
  const size_t count_offset = payload.size() - 2 * sizeof(uint16_t) - 6 * sizeof(float) - sizeof(uint32_t);
  ASSERT_EQ(payload[count_offset], 6u) << "fixture layout drifted";
  const uint32_t huge = 100'000'000u;
  std::memcpy(payload.data() + count_offset, &huge, sizeof(huge));
  auto rec = parseObject(f, payload);
  ASSERT_FALSE(rec.has_value());
  EXPECT_NE(rec.error().find("layer data"), std::string::npos) << rec.error();

  // A layout with the wrong dim count is refused before any layer is copied.
  GridMapWire dims;
  dims.data[0].dims = {{"column_index", 2, 6}, {"row_index", 3, 3}, {"channel", 1, 1}};
  EXPECT_FALSE(parseObject(f, serializeGridMap(dims)).has_value());
}

TEST(RosParserTest, GridMapRejectsMalformedMessages) {
  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.bindSchema("grid_map_msgs/GridMap", kGridMapDef));

  GridMapWire count;
  count.layers = {"a", "b"};  // two names, one array
  EXPECT_FALSE(parseObject(f, serializeGridMap(count)).has_value());

  GridMapWire labels;
  labels.data[0].dims = {{"height", 2, 6}, {"width", 3, 3}};
  EXPECT_FALSE(parseObject(f, serializeGridMap(labels)).has_value());

  GridMapWire start;
  start.outer_start_index = 3;
  EXPECT_FALSE(parseObject(f, serializeGridMap(start)).has_value());

  // Truncated wire: the float array's declared length runs past the payload.
  auto truncated = serializeGridMap(GridMapWire{});
  truncated.resize(truncated.size() - 12);
  EXPECT_FALSE(parseObject(f, truncated).has_value());

  // A corrupt layer count must not trigger a huge allocation.
  GridMapWire ok;
  auto huge = serializeGridMap(ok);
  // layers[] count sits right after the pose: patch it to 0xFFFFFFFF.
  const size_t layers_count_offset = 4 /*encapsulation*/ + 4 + 4 + 8 /*"odom"+len+pad*/ + 3 * 8 + 7 * 8;
  ASSERT_EQ(huge[layers_count_offset], 1u) << "fixture layout drifted";
  for (size_t i = 0; i < 4; ++i) {
    huge[layers_count_offset + i] = 0xFF;
  }
  EXPECT_FALSE(parseObject(f, huge).has_value());
}

TEST(RosParserTest, GridMapScalarRouteIsSlim) {
  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.bindSchema("grid_map_msgs/GridMap", kGridMapDef));

  GridMapWire w;
  w.layers = {"elevation", "variance"};
  w.data = {gridMapLayer({0, 1, 2, 3, 4, 5}, 3, 2), gridMapLayer({0, 1, 2, 3, 4, 5}, 3, 2)};
  ASSERT_TRUE(f.parse(serializeGridMap(w), 1000));
  ASSERT_EQ(f.recorder.rows().size(), 1u);
  const auto& row = f.recorder.rows()[0];
  EXPECT_EQ(row.timestamp, 1000);

  auto numeric = [&](const char* name) {
    const auto* field = findField(row, name);
    EXPECT_NE(field, nullptr) << name;
    return field ? field->numeric : std::numeric_limits<double>::quiet_NaN();
  };
  EXPECT_DOUBLE_EQ(numeric("/header/stamp"), 7.5);
  ASSERT_NE(findField(row, "/header/frame_id"), nullptr);
  EXPECT_EQ(findField(row, "/header/frame_id")->string_value, "odom");
  EXPECT_DOUBLE_EQ(numeric("/info/resolution"), 0.5);
  EXPECT_DOUBLE_EQ(numeric("/info/length_x"), 1.5);
  EXPECT_DOUBLE_EQ(numeric("/info/length_y"), 1.0);
  EXPECT_DOUBLE_EQ(numeric("/info/pose/position/x"), 10.0);
  EXPECT_DOUBLE_EQ(numeric("/info/pose/position/y"), 20.0);
  EXPECT_DOUBLE_EQ(numeric("/info/pose/orientation/w"), 1.0);
  EXPECT_DOUBLE_EQ(numeric("/num_layers"), 2.0);
  EXPECT_DOUBLE_EQ(numeric("/size_x"), 3.0);
  EXPECT_DOUBLE_EQ(numeric("/size_y"), 2.0);
  // No per-cell columns leaked through.
  EXPECT_EQ(findField(row, "/data[0]/data[0]"), nullptr);
  EXPECT_EQ(findField(row, "/layers[0]"), nullptr);
}

// The mandatory real-data check, against the checked-in payload extracted from a
// real recording: an elevation-map message (ROS 1, 200x200 cells at 0.02 m,
// layers elevation + dynamic_time, basic layer elevation, ~4% NaN).
TEST(RosParserTest, GridMapRealRos1MessageFromBag) {
  std::ifstream in(std::string(PJ_ROS_PARSER_TEST_DATA_DIR) + "/gridmap_elevation_ros1.bin", std::ios::binary);
  ASSERT_TRUE(in.is_open());
  const std::vector<uint8_t> payload((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  ASSERT_EQ(payload.size(), 320284u);

  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.handle.loadConfig(R"({"serialization":"ros1","use_embedded_timestamp":true})"));
  const std::string def(kGridMapRos1Def);
  const PJ::Span<const uint8_t> def_span(reinterpret_cast<const uint8_t*>(def.data()), def.size());
  ASSERT_TRUE(f.bindSchema("grid_map_msgs/GridMap", kGridMapRos1Def, "ros1msg"));
  EXPECT_EQ(f.handle.classifySchema("grid_map_msgs/GridMap", def_span), PJ::sdk::BuiltinObjectType::kGridMap);

  auto rec = parseObject(f, payload);
  ASSERT_TRUE(rec.has_value()) << rec.error();
  ASSERT_TRUE(rec->ts.has_value());
  EXPECT_EQ(*rec->ts, 1'785'513'660'299'573'183LL);

  const auto* g = pj_compat::getBuiltinObject<PJ::sdk::GridMap>(rec->object);
  ASSERT_NE(g, nullptr);
  EXPECT_EQ(g->frame_id, "point_cloud_odom");
  EXPECT_EQ(g->column_count, 200u);
  EXPECT_EQ(g->row_count, 200u);
  EXPECT_DOUBLE_EQ(g->cell_size.x, 0.02);
  EXPECT_DOUBLE_EQ(g->cell_size.y, 0.02);
  EXPECT_EQ(g->cell_stride, 8u);
  EXPECT_EQ(g->row_stride, 1600u);
  ASSERT_EQ(g->fields.size(), 2u);
  EXPECT_EQ(g->fields[0].name, "elevation");
  EXPECT_EQ(g->fields[1].name, "dynamic_time");
  EXPECT_TRUE(PJ::validateGridMap(*g).has_value());
  // Center (4.0939, -8.0380), 4 m square -> corner 2 m towards -x/-y.
  EXPECT_NEAR(g->origin.position.x, 4.093914656842626 - 2.0, 1e-9);
  EXPECT_NEAR(g->origin.position.y, -8.037972498161322 - 2.0, 1e-9);
  EXPECT_DOUBLE_EQ(g->origin.position.z, 0.0);

  // Axis flip pinned against the raw array: storage[0] is grid_map index
  // (0,0), the +x/+y corner, i.e. canonical cell (199, 199); storage[39999]
  // is canonical (0, 0).
  EXPECT_FLOAT_EQ(gridCell(*g, 199, 199), -0.1466568112373352f);
  EXPECT_FLOAT_EQ(gridCell(*g, 0, 0), 0.119657963514328f);

  size_t nan_cells = 0;
  size_t nan_dynamic = 0;
  for (uint32_t r = 0; r < g->row_count; ++r) {
    for (uint32_t c = 0; c < g->column_count; ++c) {
      nan_cells += std::isnan(gridCell(*g, c, r, 0)) ? 1 : 0;
      nan_dynamic += std::isnan(gridCell(*g, c, r, 1)) ? 1 : 0;
    }
  }
  EXPECT_EQ(nan_cells, 1567u);  // 3.9 % of 40000
  // elevation is the basic layer, so every NaN elevation blanks dynamic_time too.
  EXPECT_GE(nan_dynamic, nan_cells);
}

static const char* kFoxgloveGridDef =
    "builtin_interfaces/Time timestamp\nstring frame_id\ngeometry_msgs/Pose pose\nuint32 column_count\n"
    "foxglove_msgs/Vector2 cell_size\nuint32 row_stride\nuint32 cell_stride\n"
    "foxglove_msgs/PackedElementField[] fields\nuint8[] data\n"
    "================\nMSG: builtin_interfaces/Time\nint32 sec\nuint32 nanosec\n"
    "================\nMSG: geometry_msgs/Pose\n"
    "geometry_msgs/Point position\ngeometry_msgs/Quaternion orientation\n"
    "================\nMSG: geometry_msgs/Point\nfloat64 x\nfloat64 y\nfloat64 z\n"
    "================\nMSG: geometry_msgs/Quaternion\nfloat64 x\nfloat64 y\nfloat64 z\nfloat64 w\n"
    "================\nMSG: foxglove_msgs/Vector2\nfloat64 x\nfloat64 y\n"
    "================\nMSG: foxglove_msgs/PackedElementField\nstring name\nuint32 offset\nuint8 type\n";

static const char* kFoxgloveGridRos1Def =
    "time timestamp\nstring frame_id\ngeometry_msgs/Pose pose\nuint32 column_count\n"
    "foxglove_msgs/Vector2 cell_size\nuint32 row_stride\nuint32 cell_stride\n"
    "foxglove_msgs/PackedElementField[] fields\nuint8[] data\n"
    "================\nMSG: geometry_msgs/Pose\nPoint position\nQuaternion orientation\n"
    "================\nMSG: geometry_msgs/Point\nfloat64 x\nfloat64 y\nfloat64 z\n"
    "================\nMSG: geometry_msgs/Quaternion\nfloat64 x\nfloat64 y\nfloat64 z\nfloat64 w\n"
    "================\nMSG: foxglove_msgs/Vector2\nfloat64 x\nfloat64 y\n"
    "================\nMSG: foxglove_msgs/PackedElementField\nstring name\nuint32 offset\nuint8 type\n";

struct FoxgloveGridWire {
  int32_t sec = 7;
  uint32_t nsec = 500000000;
  std::string frame_id = "map";
  double origin_x = 1.0;
  double origin_y = 2.0;
  uint32_t column_count = 3;
  double cell_x = 0.1;
  double cell_y = 0.2;
  uint32_t row_stride = 16;  // 3 cells x 4 bytes, padded
  uint32_t cell_stride = 4;
  std::vector<std::tuple<std::string, uint32_t, uint8_t>> fields = {{"elevation", 0, 7}};
  std::vector<uint8_t> data = std::vector<uint8_t>(48, 0xAB);  // 3 rows
};

std::vector<uint8_t> serializeFoxgloveGrid(const FoxgloveGridWire& w) {
  return serializeCdr([&](RosMsgParser::NanoCDR_Serializer& enc) {
    serializeI32(enc, w.sec);
    enc.serializeUInt32(w.nsec);
    enc.serializeString(w.frame_id);
    serializeVector3(enc, w.origin_x, w.origin_y, 0.0);
    serializeQuaternion(enc, 0.0, 0.0, 0.0, 1.0);
    enc.serializeUInt32(w.column_count);
    serializeF64(enc, w.cell_x);
    serializeF64(enc, w.cell_y);
    enc.serializeUInt32(w.row_stride);
    enc.serializeUInt32(w.cell_stride);
    enc.serializeUInt32(static_cast<uint32_t>(w.fields.size()));
    for (const auto& [name, offset, type] : w.fields) {
      enc.serializeString(name);
      enc.serializeUInt32(offset);
      enc.serialize(RosMsgParser::UINT8, RosMsgParser::Variant(type));
    }
    enc.serializeUInt32(static_cast<uint32_t>(w.data.size()));
    for (uint8_t b : w.data) {
      enc.serialize(RosMsgParser::UINT8, RosMsgParser::Variant(b));
    }
  });
}

std::vector<uint8_t> serializeFoxgloveGridRos1(const FoxgloveGridWire& w, uint32_t sec) {
  std::vector<uint8_t> out;
  appendRos1U32(out, sec);
  appendRos1U32(out, w.nsec);
  appendRos1String(out, w.frame_id);
  for (double v : {w.origin_x, w.origin_y, 0.0, 0.0, 0.0, 0.0, 1.0}) {
    appendRos1F64(out, v);
  }
  appendRos1U32(out, w.column_count);
  appendRos1F64(out, w.cell_x);
  appendRos1F64(out, w.cell_y);
  appendRos1U32(out, w.row_stride);
  appendRos1U32(out, w.cell_stride);
  appendRos1U32(out, static_cast<uint32_t>(w.fields.size()));
  for (const auto& [name, offset, type] : w.fields) {
    appendRos1String(out, name);
    appendRos1U32(out, offset);
    out.push_back(type);
  }
  appendRos1U32(out, static_cast<uint32_t>(w.data.size()));
  out.insert(out.end(), w.data.begin(), w.data.end());
  return out;
}

TEST(RosParserTest, FoxgloveGridRos2ProducesZeroCopyObject) {
  RosParserFixture f;
  f.setUp();
  const std::string def(kFoxgloveGridDef);
  const PJ::Span<const uint8_t> def_span(reinterpret_cast<const uint8_t*>(def.data()), def.size());
  ASSERT_TRUE(f.bindSchemaRaw("foxglove_msgs/msg/Grid", def));
  EXPECT_EQ(f.handle.classifySchema("foxglove_msgs/msg/Grid", def_span), PJ::sdk::BuiltinObjectType::kGridMap);
  ASSERT_TRUE(f.handle.loadConfig(R"({"use_embedded_timestamp":true})"));

  FoxgloveGridWire w;
  w.sec = -3;  // int32 on the ROS 2 wire: must stay negative
  const auto payload = serializeFoxgloveGrid(w);
  auto* base = static_cast<PJ::MessageParserPluginBase*>(f.handle.context());
  const PJ::sdk::BufferAnchor anchor = std::make_shared<std::vector<uint8_t>>();
  const PJ::sdk::PayloadView view{PJ::Span<const uint8_t>(payload.data(), payload.size()), anchor};
  auto rec = base->parseObject(1234, view);
  ASSERT_TRUE(rec.has_value()) << rec.error();
  ASSERT_TRUE(rec->ts.has_value());
  EXPECT_EQ(*rec->ts, 1234) << "a negative stamp is never adopted; the host clock stays";

  const auto* g = pj_compat::getBuiltinObject<PJ::sdk::GridMap>(rec->object);
  ASSERT_NE(g, nullptr);
  EXPECT_EQ(g->timestamp_ns, 1234) << "the object carries the envelope stamp, like every other handler";
  EXPECT_EQ(g->frame_id, "map");
  EXPECT_DOUBLE_EQ(g->origin.position.x, 1.0);
  EXPECT_DOUBLE_EQ(g->origin.position.y, 2.0);
  EXPECT_EQ(g->column_count, 3u);
  EXPECT_EQ(g->row_count, 3u);  // derived: 48 / 16
  EXPECT_DOUBLE_EQ(g->cell_size.x, 0.1);
  EXPECT_DOUBLE_EQ(g->cell_size.y, 0.2);
  EXPECT_EQ(g->row_stride, 16u);
  EXPECT_EQ(g->cell_stride, 4u);
  ASSERT_EQ(g->fields.size(), 1u);
  EXPECT_EQ(g->fields[0].name, "elevation");
  EXPECT_EQ(g->fields[0].datatype, PJ::sdk::PointField::Datatype::kFloat32);
  EXPECT_EQ(g->fields[0].count, 1u);
  // Zero-copy: the span aliases the payload and the anchor is forwarded.
  ASSERT_EQ(g->data.size(), 48u);
  EXPECT_GE(g->data.data(), payload.data());
  EXPECT_LE(g->data.data() + g->data.size(), payload.data() + payload.size());
  EXPECT_EQ(g->anchor, anchor);
  EXPECT_TRUE(PJ::validateGridMap(*g).has_value());
}

TEST(RosParserTest, FoxgloveGridRos1BareTimeIsUnsigned) {
  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.handle.loadConfig(R"({"serialization":"ros1","use_embedded_timestamp":true})"));
  ASSERT_TRUE(f.bindSchema("foxglove_msgs/Grid", kFoxgloveGridRos1Def, "ros1msg"));

  FoxgloveGridWire w;
  w.fields = {{"elevation", 0, 7}, {"red", 4, 1}, {"count", 5, 6}};  // FLOAT32, UINT8, INT32
  w.cell_stride = 9;
  w.row_stride = 27;
  w.data.assign(54, 0x01);
  // ros::Time.sec is uint32: a value past INT32_MAX must not go negative.
  const uint32_t sec = 3'000'000'000u;
  auto rec = parseObject(f, serializeFoxgloveGridRos1(w, sec));
  ASSERT_TRUE(rec.has_value()) << rec.error();
  const int64_t expected_ns = static_cast<int64_t>(sec) * 1'000'000'000LL + 500'000'000LL;
  ASSERT_TRUE(rec->ts.has_value());
  EXPECT_EQ(*rec->ts, expected_ns);

  const auto* g = pj_compat::getBuiltinObject<PJ::sdk::GridMap>(rec->object);
  ASSERT_NE(g, nullptr);
  EXPECT_EQ(g->timestamp_ns, expected_ns);
  EXPECT_EQ(g->row_count, 2u);
  ASSERT_EQ(g->fields.size(), 3u);
  EXPECT_EQ(g->fields[1].datatype, PJ::sdk::PointField::Datatype::kUint8);
  EXPECT_EQ(g->fields[2].datatype, PJ::sdk::PointField::Datatype::kInt32);
  EXPECT_EQ(g->fields[2].offset, 5u);
}

TEST(RosParserTest, FoxgloveGridRejectsBadLayouts) {
  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.bindSchema("foxglove_msgs/Grid", kFoxgloveGridDef));

  FoxgloveGridWire remainder;
  remainder.data.assign(50, 0);  // not a whole number of 16-byte rows
  EXPECT_FALSE(parseObject(f, serializeFoxgloveGrid(remainder)).has_value());

  FoxgloveGridWire zero_stride;
  zero_stride.row_stride = 0;
  EXPECT_FALSE(parseObject(f, serializeFoxgloveGrid(zero_stride)).has_value());

  FoxgloveGridWire unknown;
  unknown.fields = {{"elevation", 0, 9}};
  EXPECT_FALSE(parseObject(f, serializeFoxgloveGrid(unknown)).has_value());

  FoxgloveGridWire overflow;
  overflow.column_count = 5;  // 5 * 4 > row_stride 16
  EXPECT_FALSE(parseObject(f, serializeFoxgloveGrid(overflow)).has_value());

  auto truncated = serializeFoxgloveGrid(FoxgloveGridWire{});
  truncated.resize(truncated.size() - 10);
  EXPECT_FALSE(parseObject(f, truncated).has_value());
}

TEST(RosParserTest, FoxgloveGridTruncatedByAFewBytesRejected) {
  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.bindSchema("foxglove_msgs/Grid", kFoxgloveGridDef));

  // With one field the cursor sits 1 byte past a 4-byte boundary after the
  // uint8 `type`, so 3 padding bytes precede data[]'s length word; a bound
  // taken before that padding is consumed tolerates up to 3 missing bytes.
  const auto payload = serializeFoxgloveGrid(FoxgloveGridWire{});
  ASSERT_EQ(payload.size(), 188u) << "fixture layout drifted";
  for (size_t cut : {size_t{1}, size_t{2}, size_t{3}}) {
    auto truncated = payload;
    truncated.resize(truncated.size() - cut);
    EXPECT_FALSE(parseObject(f, truncated).has_value()) << "truncated by " << cut;
  }
}

TEST(RosParserTest, FoxgloveGridScalarRoute) {
  RosParserFixture f;
  f.setUp();
  ASSERT_TRUE(f.bindSchema("foxglove_msgs/Grid", kFoxgloveGridDef));
  ASSERT_TRUE(f.parse(serializeFoxgloveGrid(FoxgloveGridWire{}), 1000));
  ASSERT_EQ(f.recorder.rows().size(), 1u);
  const auto& row = f.recorder.rows()[0];

  auto numeric = [&](const char* name) {
    const auto* field = findField(row, name);
    EXPECT_NE(field, nullptr) << name;
    return field ? field->numeric : std::numeric_limits<double>::quiet_NaN();
  };
  EXPECT_DOUBLE_EQ(numeric("/timestamp"), 7.5);
  ASSERT_NE(findField(row, "/frame_id"), nullptr);
  EXPECT_EQ(findField(row, "/frame_id")->string_value, "map");
  EXPECT_DOUBLE_EQ(numeric("/column_count"), 3.0);
  EXPECT_DOUBLE_EQ(numeric("/row_count"), 3.0);
  EXPECT_DOUBLE_EQ(numeric("/row_stride"), 16.0);
  EXPECT_DOUBLE_EQ(numeric("/cell_stride"), 4.0);
  EXPECT_DOUBLE_EQ(numeric("/data_size"), 48.0);
  EXPECT_EQ(row.fields.size(), 7u);
}

// data_tamer_msgs Schemas + Snapshot through data_tamer 2.0.0: a schema hash above UINT32_MAX (32-bit
// stoul on Windows would truncate it), a "string" field decoded as text, and a payload that does not
// match its schema reported as an error.
std::vector<uint8_t> dataTamerSchemasMessage(uint64_t hash, const std::string& channel, const std::string& text) {
  return serializeCdr([&](RosMsgParser::NanoCDR_Serializer& enc) {
    enc.serializeUInt32(1);
    enc.serialize(RosMsgParser::UINT64, RosMsgParser::Variant(hash));
    enc.serializeString(channel);
    enc.serializeString(text);
  });
}

std::vector<uint8_t> dataTamerSnapshotMessage(
    uint64_t timestamp, uint64_t hash, const std::vector<uint8_t>& mask, const std::vector<uint8_t>& payload) {
  return serializeCdr([&](RosMsgParser::NanoCDR_Serializer& enc) {
    enc.serialize(RosMsgParser::UINT64, RosMsgParser::Variant(timestamp));
    enc.serialize(RosMsgParser::UINT64, RosMsgParser::Variant(hash));
    for (const auto* bytes : {&mask, &payload}) {
      enc.serializeUInt32(static_cast<uint32_t>(bytes->size()));
      for (const uint8_t byte : *bytes) {
        enc.serialize(RosMsgParser::UINT8, RosMsgParser::Variant(byte));
      }
    }
  });
}

TEST(RosParserTest, DataTamerFullWidthHashAndTextField) {
  const auto hash = std::numeric_limits<uint64_t>::max();
  RosParserFixture schemas;
  schemas.setUp();
  ASSERT_TRUE(schemas.bindSchema(
      "data_tamer_msgs/Schemas",
      "data_tamer_msgs/Schema[] schemas\n================\nMSG: data_tamer_msgs/Schema\n"
      "uint64 hash\nstring channel_name\nstring schema_text\n"));
  ASSERT_TRUE(schemas.parse(dataTamerSchemasMessage(
      hash, "wide_hash",
      "### version: 5\n### hash: 18446744073709551615\n### channel_name: wide_hash\n\nfloat64 value\nstring label\n")));

  RosParserFixture snapshot;
  snapshot.setUp();
  ASSERT_TRUE(snapshot.handle.loadConfig(R"({"use_embedded_timestamp":true})"));
  ASSERT_TRUE(snapshot.bindSchema(
      "data_tamer_msgs/Snapshot", "uint64 timestamp_nsec\nuint64 schema_hash\nuint8[] active_mask\nuint8[] payload\n"));

  std::vector<uint8_t> payload(sizeof(double));
  const double value = 42.5;
  std::memcpy(payload.data(), &value, sizeof(value));
  const std::string label = "hi";
  const auto label_size = static_cast<uint32_t>(label.size());
  payload.insert(
      payload.end(), reinterpret_cast<const uint8_t*>(&label_size),
      reinterpret_cast<const uint8_t*>(&label_size) + sizeof(label_size));
  payload.insert(payload.end(), label.begin(), label.end());

  ASSERT_TRUE(snapshot.parse(dataTamerSnapshotMessage(123456789, hash, {0x03}, payload)));
  ASSERT_EQ(snapshot.recorder.rows().size(), 1U);
  const auto& row = snapshot.recorder.rows()[0];
  EXPECT_EQ(row.timestamp, 123456789);
  const auto* number = findField(row, "/wide_hash/value");
  ASSERT_NE(number, nullptr);
  EXPECT_DOUBLE_EQ(number->numeric, value);
  const auto* text = findField(row, "/wide_hash/label");
  ASSERT_NE(text, nullptr);
  EXPECT_EQ(text->type, PJ::PrimitiveType::kString);
  EXPECT_EQ(text->string_value, label);

  payload.push_back(0);  // one byte more than the schema describes
  EXPECT_FALSE(snapshot.parse(dataTamerSnapshotMessage(123456790, hash, {0x03}, payload)));
  EXPECT_EQ(snapshot.recorder.rows().size(), 1U);
}

// Reuse across messages: one instance == a fresh instance per message.
//
// The parser keeps its scratch (field slots, name strings, cached leaf names,
// path buffers) from one message to the next. These tests feed ONE instance a
// sequence of messages whose shape changes (array lengths, strings, joint and
// status counts) and check that every row equals what a FRESH instance, with
// nothing to reuse, produces for the same payload. Both scalar routes: parse()
// (direct ingest) and the functional parseScalars().

std::string renderNumber(auto value) {
  std::array<char, 64> buf{};
  const auto result = std::to_chars(buf.data(), buf.data() + buf.size(), value);
  return {buf.data(), result.ptr};
}

std::vector<std::string> renderRow(const PJ::sdk::testing::RecordedRow& row) {
  std::vector<std::string> out{"ts=" + std::to_string(row.timestamp)};
  for (const auto& f : row.fields) {
    out.push_back(
        f.name + '|' + std::to_string(static_cast<int>(f.type)) + '|' + (f.is_null ? "null" : "") + '|' +
        renderNumber(f.numeric) + '|' + f.string_value);
  }
  return out;
}

std::vector<std::string> renderFields(const PJ::sdk::ScalarRecord& record) {
  std::vector<std::string> out{"ts=" + (record.ts ? std::to_string(*record.ts) : std::string("none"))};
  for (const auto& f : record.fields) {
    const std::string value = std::visit(
        [](const auto& v) -> std::string {
          using T = std::decay_t<decltype(v)>;
          if constexpr (std::is_same_v<T, std::string_view>) {
            return std::string(v);
          } else if constexpr (std::is_same_v<T, bool>) {
            return v ? "true" : "false";
          } else if constexpr (std::is_arithmetic_v<T>) {
            return renderNumber(v);
          } else if constexpr (std::is_same_v<T, PJ::sdk::TypedNull>) {
            return "null:" + std::to_string(static_cast<int>(v.type));
          } else {
            return "null";
          }
        },
        f.value);
    out.push_back(f.name + '|' + std::to_string(f.value.index()) + '|' + value);
  }
  return out;
}

void expectReuseMatchesFresh(
    std::string_view type_name, const std::string& definition, const std::vector<std::vector<uint8_t>>& payloads) {
  RosParserFixture via_parse;
  via_parse.setUp();
  ASSERT_TRUE(via_parse.bindSchema(type_name, definition));
  RosParserFixture via_scalars;
  via_scalars.setUp();
  ASSERT_TRUE(via_scalars.bindSchema(type_name, definition));
  auto* reused_base = static_cast<PJ::MessageParserPluginBase*>(via_scalars.handle.context());
  ASSERT_NE(reused_base, nullptr);

  for (size_t i = 0; i < payloads.size(); ++i) {
    SCOPED_TRACE("message " + std::to_string(i));
    const auto& payload = payloads[i];
    const PJ::Span<const uint8_t> bytes(payload.data(), payload.size());
    const int64_t ts = 1000 + static_cast<int64_t>(i);

    RosParserFixture fresh;
    fresh.setUp();
    ASSERT_TRUE(fresh.bindSchema(type_name, definition));
    ASSERT_TRUE(via_parse.parse(payload, ts));
    ASSERT_TRUE(fresh.parse(payload, ts));
    ASSERT_EQ(fresh.recorder.rows().size(), 1u);
    ASSERT_EQ(via_parse.recorder.rows().size(), i + 1);
    EXPECT_EQ(renderRow(via_parse.recorder.rows().back()), renderRow(fresh.recorder.rows().front()));

    RosParserFixture fresh_scalars;
    fresh_scalars.setUp();
    ASSERT_TRUE(fresh_scalars.bindSchema(type_name, definition));
    auto* fresh_base = static_cast<PJ::MessageParserPluginBase*>(fresh_scalars.handle.context());
    ASSERT_NE(fresh_base, nullptr);
    auto reused = reused_base->parseScalars(ts, bytes);
    ASSERT_TRUE(reused.has_value()) << reused.error();
    const auto reused_rendered = renderFields(*reused);
    auto reference = fresh_base->parseScalars(ts, bytes);
    ASSERT_TRUE(reference.has_value()) << reference.error();
    EXPECT_EQ(reused_rendered, renderFields(*reference));
  }
}

void serializeF64s(RosMsgParser::NanoCDR_Serializer& enc, const std::vector<double>& values) {
  enc.serializeUInt32(static_cast<uint32_t>(values.size()));
  for (double v : values) {
    enc.serialize(RosMsgParser::FLOAT64, RosMsgParser::Variant(v));
  }
}

TEST(RosParserReuseTest, GenericMessageOfChangingShapeMatchesFreshInstance) {
  // Header (combined /header/stamp), two variable-length arrays (they shift every
  // later leaf, and put one array's elements at another walk position with another
  // index), a string, and a quaternion whose RPY is looked up by name.
  const std::string def =
      "std_msgs/Header header\n"
      "float64[] values\n"
      "int32[] counts\n"
      "string label\n"
      "geometry_msgs/Quaternion q\n"
      "================\n"
      "MSG: std_msgs/Header\n"
      "builtin_interfaces/Time stamp\nstring frame_id\n"
      "================\n"
      "MSG: builtin_interfaces/Time\n"
      "int32 sec\nuint32 nanosec\n"
      "================\n"
      "MSG: geometry_msgs/Quaternion\n"
      "float64 x\nfloat64 y\nfloat64 z\nfloat64 w\n";
  const std::vector<size_t> lengths = {3, 2, 3, 0, 3};
  const std::vector<size_t> count_lengths = {2, 3, 2, 3, 0};
  const std::vector<std::string> labels = {"a", "bb", "", "a", "a label longer than any small-string buffer"};
  const std::vector<std::string> frames = {"map", "odom", "map", "", "base_link_with_a_long_name"};
  std::vector<std::vector<uint8_t>> payloads;
  for (size_t m = 0; m < lengths.size(); ++m) {
    payloads.push_back(serializeCdr([&](RosMsgParser::NanoCDR_Serializer& enc) {
      serializeHeader(enc, static_cast<int32_t>(100 + m), static_cast<uint32_t>(m * 1000), frames[m]);
      std::vector<double> values;
      for (size_t k = 0; k < lengths[m]; ++k) {
        values.push_back(static_cast<double>(m * 10 + k) + 0.5);
      }
      serializeF64s(enc, values);
      enc.serializeUInt32(static_cast<uint32_t>(count_lengths[m]));
      for (size_t k = 0; k < count_lengths[m]; ++k) {
        enc.serialize(RosMsgParser::INT32, RosMsgParser::Variant(static_cast<int32_t>(m * 100 + k)));
      }
      enc.serializeString(labels[m]);
      serializeQuaternion(enc, 0.1 * static_cast<double>(m), 0.2, 0.3, 0.9);
    }));
  }
  expectReuseMatchesFresh("pkg/msg/ReuseProbe", def, payloads);
}

TEST(RosParserReuseTest, JointStateOfChangingCountMatchesFreshInstance) {
  const std::vector<std::vector<std::string>> names = {
      {"shoulder", "elbow", "wrist"}, {"elbow", "shoulder"}, {"a", "b", "c"}, {}, {"shoulder", "elbow", "wrist"}};
  std::vector<std::vector<uint8_t>> payloads;
  for (size_t m = 0; m < names.size(); ++m) {
    payloads.push_back(serializeCdr([&](RosMsgParser::NanoCDR_Serializer& enc) {
      serializeHeader(enc, static_cast<int32_t>(10 + m), 0, m % 2 == 0 ? "" : "base");
      enc.serializeUInt32(static_cast<uint32_t>(names[m].size()));
      for (const auto& name : names[m]) {
        enc.serializeString(name);
      }
      std::vector<double> values;
      for (size_t k = 0; k < names[m].size(); ++k) {
        values.push_back(static_cast<double>(m) + 0.25 * static_cast<double>(k));
      }
      serializeF64s(enc, values);                                      // position
      serializeF64s(enc, m == 1 ? std::vector<double>{} : values);     // velocity, absent once
      serializeF64s(enc, m == 2 ? std::vector<double>{1.0} : values);  // effort, shorter once
    }));
  }
  expectReuseMatchesFresh("sensor_msgs/msg/JointState", kJointStateDef, payloads);
}

TEST(RosParserReuseTest, DiagnosticArrayAcrossMessagesMatchesFreshInstance) {
  struct Status {
    uint8_t level;
    std::string name, message, hardware_id;
    std::vector<std::pair<std::string, std::string>> values;
  };
  const std::vector<std::vector<Status>> messages = {
      {{0, "Network", "OK", "", {{"Interface Name", "eth0"}, {"Interface Name", "wlan0"}, {"MTU", "1500"}}},
       {1, "CPU", "warm", "cpu0", {{"temperature", "65.5"}}}},
      {{2, "CPU", "hot", "cpu0", {{"temperature", "91"}, {"", ""}, {"state", "throttled"}}}},
      {{0, "Network", "OK", "", {{"Interface Name", "eth0"}, {"Interface Name", "wlan0"}, {"MTU", "1500"}}},
       {0, "Network", "again", "", {{"MTU", "9000"}}}},
      {},
      {{1, "Battery", "Low", "", {{"voltage", "11.2"}}}},
  };
  std::vector<std::vector<uint8_t>> payloads;
  for (const auto& statuses : messages) {
    payloads.push_back(serializeCdr([&](RosMsgParser::NanoCDR_Serializer& enc) {
      serializeHeader(enc, 1, 0, "");
      enc.serializeUInt32(static_cast<uint32_t>(statuses.size()));
      for (const auto& st : statuses) {
        enc.serialize(RosMsgParser::BYTE, RosMsgParser::Variant(st.level));
        enc.serializeString(st.name);
        enc.serializeString(st.message);
        enc.serializeString(st.hardware_id);
        enc.serializeUInt32(static_cast<uint32_t>(st.values.size()));
        for (const auto& [key, value] : st.values) {
          enc.serializeString(key);
          enc.serializeString(value);
        }
      }
    }));
  }
  expectReuseMatchesFresh("diagnostic_msgs/msg/DiagnosticArray", kDiagnosticArrayDef, payloads);
}

TEST(RosParserReuseTest, TFMessageOfChangingFramesMatchesFreshInstance) {
  const std::vector<std::vector<std::pair<std::string, std::string>>> messages = {
      {{"map", "odom"}, {"odom", "base_link"}}, {{"odom", "base_link"}}, {{"", "orphan"}, {"map", "odom"}}};
  std::vector<std::vector<uint8_t>> payloads;
  for (size_t m = 0; m < messages.size(); ++m) {
    payloads.push_back(serializeCdr([&](RosMsgParser::NanoCDR_Serializer& enc) {
      enc.serializeUInt32(static_cast<uint32_t>(messages[m].size()));
      for (const auto& [parent, child] : messages[m]) {
        serializeHeader(enc, static_cast<int32_t>(5 + m), 7, parent);
        enc.serializeString(child);
        serializeVector3(enc, 1.0 * static_cast<double>(m), 2.0, 3.0);
        serializeQuaternion(enc, 0.0, 0.0, 0.1 * static_cast<double>(m), 1.0);
      }
    }));
  }
  expectReuseMatchesFresh("tf2_msgs/msg/TFMessage", kTFMessageDef, payloads);
}

// pal_statistics_msgs: names and values arrive on two topics, matched by the topic prefix and names_version.
static const char* kPalHeaderDef =
    "================\n"
    "MSG: std_msgs/Header\n"
    "builtin_interfaces/Time stamp\n"
    "string frame_id\n"
    "================\n"
    "MSG: builtin_interfaces/Time\n"
    "int32 sec\nuint32 nanosec\n";

std::string palNamesDef() {
  return std::string("std_msgs/Header header\nstring[] names\nuint32 names_version\n") + kPalHeaderDef;
}

std::string palValuesDef() {
  return std::string("std_msgs/Header header\nfloat64[] values\nuint32 names_version\n") + kPalHeaderDef;
}

struct PalStatisticsTopics {
  RosParserFixture names;
  RosParserFixture values;

  void setUp(const std::string& prefix) {
    names.setUp();
    values.setUp();
    ASSERT_TRUE(names.handle.loadConfig(nlohmann::json{{"topic_name", prefix + "/names"}}.dump()));
    ASSERT_TRUE(values.handle.loadConfig(nlohmann::json{{"topic_name", prefix + "/values"}}.dump()));
    ASSERT_TRUE(names.bindSchema("pal_statistics_msgs/StatisticsNames", palNamesDef()));
    ASSERT_TRUE(values.bindSchema("pal_statistics_msgs/StatisticsValues", palValuesDef()));
  }

  bool parseNames(const std::vector<std::string>& list, uint32_t version, int64_t ts) {
    const auto payload = serializeCdr([&](RosMsgParser::NanoCDR_Serializer& enc) {
      serializeHeader(enc, 0, 0, "");
      enc.serializeUInt32(static_cast<uint32_t>(list.size()));
      for (const auto& name : list) {
        enc.serializeString(name);
      }
      enc.serializeUInt32(version);
    });
    return names.parse(payload, ts);
  }

  bool parseValues(const std::vector<double>& list, uint32_t version, int64_t ts) {
    const auto payload = serializeCdr([&](RosMsgParser::NanoCDR_Serializer& enc) {
      serializeHeader(enc, 0, 0, "");
      enc.serializeUInt32(static_cast<uint32_t>(list.size()));
      for (double v : list) {
        enc.serialize(RosMsgParser::FLOAT64, RosMsgParser::Variant(v));
      }
      enc.serializeUInt32(version);
    });
    return values.parse(payload, ts);
  }
};

// Value of a field of a recorded row; a missing field fails the test instead of crashing it.
double palValue(const PJ::sdk::testing::RecordedRow& row, const std::string& name) {
  const auto* field = findField(row, name);
  EXPECT_NE(field, nullptr) << "no field " << name;
  return field != nullptr ? field->numeric : std::numeric_limits<double>::quiet_NaN();
}

std::vector<std::string> fieldNames(const PJ::sdk::testing::RecordedRow& row) {
  std::vector<std::string> out;
  for (const auto& f : row.fields) {
    out.push_back(f.name);
  }
  return out;
}

TEST(RosParserTest, PalStatisticsEmptyAndRepeatedNamesGetDistinctFields) {
  PalStatisticsTopics t;
  t.setUp("/pal_empty_names/statistics");
  ASSERT_TRUE(t.parseNames({"a", "", "", "b", "a"}, 1, 1000));
  ASSERT_TRUE(t.parseValues({1.0, 2.0, 3.0, 4.0, 5.0}, 1, 2000));

  ASSERT_EQ(t.values.recorder.rows().size(), 1u);
  const auto& row = t.values.recorder.rows()[0];
  EXPECT_EQ(fieldNames(row), (std::vector<std::string>{"/a", "/unnamed_1", "/unnamed_2", "/b", "/a#1"}));
  EXPECT_DOUBLE_EQ(palValue(row, "/unnamed_2"), 3.0);
  EXPECT_DOUBLE_EQ(palValue(row, "/a#1"), 5.0);
}

TEST(RosParserTest, PalStatisticsValuesBeforeNamesAreEmittedWhenNamesArrive) {
  PalStatisticsTopics t;
  t.setUp("/pal_values_first/statistics");
  ASSERT_TRUE(t.parseValues({1.0, 2.0}, 7, 1000));
  ASSERT_TRUE(t.parseValues({3.0, 4.0}, 7, 2000));
  EXPECT_TRUE(t.values.recorder.rows().empty());

  ASSERT_TRUE(t.parseNames({"x", "y"}, 7, 1000));
  ASSERT_TRUE(t.parseValues({5.0, 6.0}, 7, 3000));

  // Buffered records land on the values topic, with their own timestamps, before the record that flushed them.
  EXPECT_TRUE(t.names.recorder.rows().empty());
  const auto& rows = t.values.recorder.rows();
  ASSERT_EQ(rows.size(), 3u);
  EXPECT_EQ(rows[0].timestamp, 1000);
  EXPECT_EQ(rows[1].timestamp, 2000);
  EXPECT_EQ(rows[2].timestamp, 3000);
  EXPECT_DOUBLE_EQ(palValue(rows[0], "/x"), 1.0);
  EXPECT_DOUBLE_EQ(palValue(rows[1], "/y"), 4.0);
  EXPECT_DOUBLE_EQ(palValue(rows[2], "/x"), 5.0);
}

TEST(RosParserTest, PalStatisticsValuesWithoutNamesLeaveNoHeaderFields) {
  PalStatisticsTopics t;
  t.setUp("/pal_no_names/statistics");
  ASSERT_TRUE(t.parseValues({1.0, 2.0}, 3, 1000));
  EXPECT_TRUE(t.values.recorder.rows().empty());
}

}  // namespace
