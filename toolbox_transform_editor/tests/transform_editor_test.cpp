// SPDX-License-Identifier: MPL-2.0
// The Transform Editor through the real toolbox and dialog, against the recording and fake hosts the
// assistant's tests use. The plugin source is compiled in ONCE, for this one executable: the trial run,
// Create / Modify / load of on-demand recipes, the asynchronous preview with its teardown, and the floor
// host (manifest.json floor_test) that predates the typed requests and catalog snapshot v2. Nothing here
// runs a script: the recording host proves WHAT the editor asked the host to run or install.
#include <gtest/gtest.h>

#include <array>
#include <filesystem>
#include <memory>
#include <pj_plugins/testing/toolbox_test_store.hpp>

#include "../transform_editor_plugin.cpp"
#include "test_support/fake_catalog_host.hpp"
#include "test_support/fake_playback_viewport_hosts.hpp"
#include "test_support/recording_dp_host.hpp"
#include "test_support/scoped_env.hpp"

namespace {

using toolbox_testing::FakeCatalogHost;
using toolbox_testing::FakePlaybackHost;
using toolbox_testing::makeTempDir;
using toolbox_testing::RecordingDpHost;
using toolbox_testing::ScopedEnv;

class TransformEditorPreviewTestPeer {
 public:
  // The dialog host announces what it can do through set_host_info, as the real one does.
  static void announceHost(TransformEditorToolbox& editor, std::uint64_t capabilities) {
    PJ_dialog_host_info_t info{};
    info.struct_size = sizeof(info);
    info.capabilities = capabilities;
    PJ_error_t error{};
    const auto* vtable =
        PJ::DialogPluginBase::vtableWithCreate(static_cast<decltype(PJ_dialog_vtable_t::create)>(nullptr));
    PJ::DialogPluginBase* dialog = &editor.dialog_;
    ASSERT_TRUE(vtable->set_host_info(dialog, &info, &error)) << error.message;
  }
  static void bind(
      TransformEditorToolbox& editor, RecordingDpHost& dp, FakeCatalogHost& catalog, FakePlaybackHost& playback,
      bool embeds_scene_views = true) {
    announceHost(editor, embeds_scene_views ? PJ_DIALOG_HOST_EMBEDS_SCENE_VIEWS : 0);
    editor.dp_view_ = dp.view();
    editor.test_catalog_host_ = PJ::sdk::ToolboxHostView(catalog.makeHost());
    editor.playback_view_ = playback.view();
    editor.edit_debounce_ = std::chrono::milliseconds(0);  // no waiting for quiet in a test
    editor.dialog_.setOnSave([&editor]() { editor.onSave(); });
  }
  static TransformEditorDialog& dialog(TransformEditorToolbox& editor) {
    return editor.dialog_;
  }
  // One preview pass with every timer released: the catalog is re-read and the trial runs now.
  static void refresh(TransformEditorToolbox& editor) {
    editor.catalog_refresh_ticks_ = 0;
    editor.next_object_preview_refresh_ = {};
    editor.next_preview_refresh_ = {};
    editor.next_series_read_ = {};
    editor.refreshPreview();
  }
  // One preview pass as a tick does it: the timers stay as they are.
  static void tick(TransformEditorToolbox& editor) {
    editor.refreshPreview();
  }
  static void releaseTrialTimer(TransformEditorToolbox& editor) {
    editor.next_preview_refresh_ = {};
  }
  // The Create action as the dialog's tick delivers it.
  static void deliver(TransformEditorToolbox& editor) {
    editor.dialog_.onTick();
  }
  // Create / Modify straight away (the trial is run first, as a tick would have).
  static void save(TransformEditorToolbox& editor) {
    refresh(editor);
    editor.onSave();
  }
  static int builds(const TransformEditorToolbox& editor) {
    return editor.on_demand_build_count_;
  }
  static std::string paramsJson(TransformEditorToolbox& editor) {
    return editor.buildOnDemandRequest().request.params_json;
  }
  static std::string script(TransformEditorToolbox& editor) {
    return editor.buildOnDemandRequest().request.script;
  }
  static std::string language(TransformEditorToolbox& editor) {
    return editor.buildOnDemandRequest().request.language;
  }
  static void setDebounce(TransformEditorToolbox& editor, std::chrono::milliseconds value) {
    editor.edit_debounce_ = value;
  }
  static nlohmann::json widgets(TransformEditorToolbox& editor) {
    return nlohmann::json::parse(editor.dialog_.widget_data());
  }
  static std::string status(TransformEditorToolbox& editor) {
    return widgets(editor)["statusLabel"]["label"];
  }
  static void bind(TransformEditorToolbox& editor, PJ::sdk::DataProcessorsHostView host) {
    editor.dp_view_ = host;
    editor.edit_debounce_ = std::chrono::milliseconds(0);  // no waiting for quiet in a test
  }
  // The form resolves inputs against the catalog (object topics first), so a config-driven
  // preview needs one that knows "/cloud".
  static void bindCatalog(TransformEditorToolbox& editor, toolbox_testing::FakeCatalogHost& catalog) {
    editor.test_catalog_host_ = PJ::sdk::ToolboxHostView(catalog.makeHost());
  }
  static void submitPreview(TransformEditorToolbox& editor, std::string script = "return {count=1}") {
    PJ::sdk::DataProcessorRequest request;
    request.kind = "on_demand";
    request.language = "luau";
    request.inputs = {"/cloud"};
    request.script = script;
    request.params_json = "{}";
    // The request is injected past the form, so tell the editor the form moved (its caches are per revision).
    editor.dialog_.catalogChanged();
    TransformEditorToolbox::OnDemandBuild build;
    build.request = request;
    TransformEditorToolbox::setTrialForm(build);
    editor.previewOnDemand(build);
  }
  static void validateBatch(TransformEditorToolbox& editor) {
    editor.validateBatch();
  }
  // The callbacks of the dialog's tick that getDialog wires in production and bind() leaves out: the preview
  // refresh and the batch re-validation.
  static void wireTickCallbacks(TransformEditorToolbox& editor) {
    editor.dialog_.setOnRefreshPreview([&editor]() { editor.refreshPreview(); });
    editor.dialog_.setOnValidateBatch([&editor]() { editor.validateBatch(); });
  }
  static bool pending(const TransformEditorToolbox& editor) {
    return editor.pending_preview_.has_value();
  }
  static void expire(TransformEditorToolbox& editor) {
    editor.preview_deadline_ = std::chrono::steady_clock::time_point{};
  }
  static void configure(TransformEditorToolbox& editor, bool source, bool body) {
    nlohmann::json config = {
        {"kind", "on_demand"},
        {"function_body", body ? "return {count=1}" : ""},
        {"sources", source ? nlohmann::json::array({"/cloud"}) : nlohmann::json::array()}};
    ASSERT_TRUE(editor.dialog_.loadConfig(config.dump()));
  }
  static void refreshCurrent(TransformEditorToolbox& editor) {
    editor.refreshPreview();
  }
  // The status line shows the reason Create is disabled once no result is left, so "cleared" means that neither
  // the result of the trial nor a pending run is on screen any more.
  static bool showsReport(TransformEditorToolbox& editor) {
    return status(editor).find("count: 42") != std::string::npos;
  }
  // The preview recipe's number output `name` was installed and the host answered `topic` for it; the
  // editor reads the series for it now.
  static void readSeries(
      TransformEditorToolbox& editor, PJ::testing::ToolboxTestStore& store, const std::string& name,
      const std::string& topic) {
    editor.test_catalog_host_ = PJ::sdk::ToolboxHostView(store.makeHost());
    editor.object_preview_topics_ = {topic};
    editor.showSeriesOrReadout({{name, "number"}}, TransformEditorToolbox::OnDemandBuild{});
  }
  // One read of the preview series as a tick does it, against `store` (the catalog the samples are read from);
  // the scene catalog the rig set is put back afterwards.
  static void pollSeries(
      TransformEditorToolbox& editor, PJ::testing::ToolboxTestStore& store,
      const std::vector<PJ::sdk::DataProcessorOutput>& outputs, const std::string& topic) {
    const auto previous = editor.test_catalog_host_;
    editor.test_catalog_host_ = PJ::sdk::ToolboxHostView(store.makeHost());
    editor.object_preview_topics_ = {topic};
    editor.next_series_read_ = {};
    editor.showSeriesOrReadout(outputs, editor.buildOnDemandRequest());
    editor.test_catalog_host_ = previous;
  }
  // The host accepted the preview recipe again (an edit re-upserts it): its series starts over.
  static void reinstall(TransformEditorToolbox& editor) {
    ++editor.object_preview_installs_;
  }
  // Let the next showSeriesOrReadout read the preview recipe again, whatever the pacing.
  static void forceStateRead(TransformEditorToolbox& editor) {
    editor.next_series_read_ = {};
    editor.series_read_stamp_ = {};
    editor.series_progress_ = {};
  }
  static bool seriesAvailable(const TransformEditorToolbox& editor) {
    return editor.series_available_;
  }
  static std::string widgetText(TransformEditorToolbox& editor) {
    return editor.dialog_.widget_data();
  }
  static void close(TransformEditorToolbox& editor) {
    editor.tearDownPreview();
  }
  // A floor host: the v1 catalog lists scalars only and the data-processors vtable stops before the typed slots.
  struct FloorHost {
    RecordingDpHost dp;
    FakeCatalogHost catalog;
    FloorHost() {
      dp.supports_v2 = false;
      catalog.supportsV2(false);
      catalog.addTopic("/imu").addField("/imu", "x");
    }
  };

  static void bind(TransformEditorToolbox& editor, FloorHost& host) {
    editor.dp_view_ = host.dp.view();
    editor.test_catalog_host_ = PJ::sdk::ToolboxHostView(host.catalog.makeHost());
    editor.edit_debounce_ = std::chrono::milliseconds(0);
  }
  static void load(TransformEditorToolbox& editor, const std::string& config) {
    ASSERT_TRUE(editor.dialog_.loadConfig(config));
    editor.refreshPreview();
  }
  static void saveAsIs(TransformEditorToolbox& editor) {
    editor.onSave();
  }
  static std::string createReason(TransformEditorToolbox& editor) {
    return editor.dialog_.canCreateReason();
  }
  static void bindHost(TransformEditorToolbox& editor, PJ_toolbox_host_t host) {
    editor.test_catalog_host_ = PJ::sdk::ToolboxHostView(host);
  }
};

// What a trial of `return {cropped = ..., count = ...}` reports: the outputs it inferred and one bundle.
const char* const kTrialReport =
    R"({"coverage":{"complete":true},"bundles":[{"requested_ns":0,"stamp_ns":0,"inputs":[],"outputs":{)"
    R"("cropped":{"status":"ok","summary":{"type":"kPointCloud","points":23144}},"count":{"status":"ok","value":42}}}],)"
    R"("outputs":[{"name":"cropped","type":"kPointCloud"},{"name":"count","type":"number"}]})";
const char* const kNoSampleReport = R"({"coverage":{"complete":true},"bundles":[],"outputs":[]})";
const char* const kUnavailableReport =
    R"({"coverage":{"complete":true},"bundles":[{"requested_ns":0,"stamp_ns":0,"inputs":[],"outputs":{)"
    R"("max_z":{"status":"unavailable","reason":"no points in the box"}}}],)"
    R"("outputs":[{"name":"max_z","type":"unknown"}]})";
const char* const kNumberReport =
    R"({"coverage":{"complete":true},"bundles":[{"requested_ns":0,"stamp_ns":0,"inputs":[],"outputs":{)"
    R"("value":{"status":"ok","value":1.83}}}],"outputs":[{"name":"value","type":"number"}]})";

// Objects only: a point cloud and an image, and a 2D-only pair.
const char* const kObjectsReport =
    R"({"coverage":{"complete":true},"bundles":[{"requested_ns":0,"stamp_ns":0,"inputs":[],"outputs":{)"
    R"("cropped":{"status":"ok","summary":{"type":"kPointCloud","points":10}}}}],)"
    R"("outputs":[{"name":"cropped","type":"kPointCloud"}]})";
const char* const kImageReport =
    R"({"coverage":{"complete":true},"bundles":[{"requested_ns":0,"stamp_ns":0,"inputs":[],"outputs":{)"
    R"("img":{"status":"ok","summary":{"type":"kImage"}}}}],)"
    R"("outputs":[{"name":"img","type":"kImage"}]})";

const char* const kOverlayReport =
    R"({"coverage":{"complete":true},"bundles":[{"requested_ns":0,"stamp_ns":0,"inputs":[],"outputs":{)"
    R"("overlay":{"status":"ok","summary":{"type":"kImageAnnotations"}}}}],)"
    R"("outputs":[{"name":"overlay","type":"kImageAnnotations"}]})";

const char* const kMiddleDot = "·";

// An on-demand editor state the way the host stores it: the user's params object plus "__editor".
std::string onDemandConfig(
    const std::string& name, const std::string& params_text = "{\"k\":2}", bool pin = false,
    const std::string& source = "/cloud") {
  nlohmann::json editor = {
      {"output_name", name},
      {"global_code", ""},
      {"function_body", "return { cropped = cloud, count = 1 }"},
      {"sources", nlohmann::json::array({source})},
      {"primary_index", 0},
      {"language", "luau"},
      {"mode", "single"},
      {"kind", "on_demand"},
      {"params_text", params_text},
      {"pin_current_time", pin},
  };
  nlohmann::json params = nlohmann::json::parse(params_text);
  params["__editor"] = editor;
  return params.dump();
}

struct Rig {
  RecordingDpHost dp;
  FakeCatalogHost catalog;
  FakePlaybackHost playback;
  TransformEditorToolbox editor;
  bool embeds_scene_views = true;  // what the dialog host announces; rebind() after changing it

  Rig() {
    catalog.addObjectTopic("/cloud", "kPointCloud", 5, 0, 5000000000);
    playback.state.current_time_s = 3.0;
    dp.canned_report_json = kTrialReport;
    TransformEditorPreviewTestPeer::bind(editor, dp, catalog, playback);
  }
  TransformEditorDialog& dialog() {
    return TransformEditorPreviewTestPeer::dialog(editor);
  }
  // The fakes pick their vtable when view() is called, so a test that changes a capability
  // flag rebinds afterwards.
  void rebind() {
    TransformEditorPreviewTestPeer::bind(editor, dp, catalog, playback, embeds_scene_views);
  }
  void load(const std::string& config) {
    ASSERT_TRUE(dialog().loadConfig(config));
  }
  void refresh() {
    TransformEditorPreviewTestPeer::refresh(editor);
  }
  nlohmann::json widgets() {
    return TransformEditorPreviewTestPeer::widgets(editor);
  }
  // A new recipe built the way a user does: drop an object topic, write the body, let the trial run.
  void newObjectRecipe(const std::string& body = "return { cropped = cloud, count = 1 }") {
    refresh();  // the catalog is read: "/cloud" is a point cloud
    dialog().onItemsDropped("tableSources", {"/cloud"});
    dialog().onCodeChanged("functionText", body);
    refresh();
  }
  // Click Create..., answer the prompt with `name`, and let the tick deliver the action.
  void createNamed(const std::string& name) {
    dialog().onClicked("pushButtonCreate");
    (void)widgets();  // the prompt is a one-shot of this build
    dialog().onTextChanged("createRecipeName", name);
    dialog().onClicked("subDialogAccepted");
    TransformEditorPreviewTestPeer::deliver(editor);
  }
};

using Host = RecordingDpHost;

// Double-click the Var of input row `row` and answer the prompt with `text` (OK). Returns the prompt's widgets.
nlohmann::json renameVar(Rig& rig, int row, const std::string& text, bool press_ok = true) {
  rig.dialog().onItemDoubleClicked("tableSources", row);
  auto widgets = rig.widgets();  // the prompt is a one-shot of this build
  rig.dialog().onTextChanged("renameVarName", text);
  if (press_ok) {
    rig.dialog().onClicked("subDialogAccepted");
  }
  return widgets;
}

}  // namespace

TEST(TransformEditorTrial, SubmitsEphemeralWithNoOutputsAndParsesTheReport) {
  Rig rig;
  rig.load(onDemandConfig("my_filter"));
  rig.refresh();
  ASSERT_EQ(rig.dp.submit_calls, 1);
  EXPECT_EQ(rig.dp.submits[0].flags, static_cast<std::uint32_t>(PJ_DATA_PROCESSOR_FLAG_EPHEMERAL));
  EXPECT_EQ(rig.dp.submits[0].output_count, 0u) << "the outputs are the host's to infer";
  EXPECT_EQ(rig.dp.submits[0].instant_ns, 3000000000) << "at the cursor";
  const auto& outputs = rig.dialog().inferredOutputs();
  ASSERT_EQ(outputs.size(), 2u);
  EXPECT_EQ(outputs[0].name, "cropped");
  EXPECT_EQ(outputs[0].type, "kPointCloud");
  EXPECT_EQ(outputs[1].name, "count");
  EXPECT_EQ(outputs[1].type, "number");
  EXPECT_EQ(
      TransformEditorPreviewTestPeer::status(rig.editor),
      std::string("count: 42 ") + kMiddleDot + " cropped: point cloud, 23 144 points");
  EXPECT_EQ(rig.dialog().canCreateReason(), "");
}

TEST(TransformEditorTrial, ALoadedRecipeTrustsNoOutputsBeforeATrial) {
  Rig rig;
  rig.load(onDemandConfig("my_filter"));
  EXPECT_TRUE(rig.dialog().inferredOutputs().empty()) << "nothing is trusted before a trial";
  rig.refresh();
  ASSERT_EQ(rig.dialog().inferredOutputs().size(), 2u);
  EXPECT_EQ(rig.dialog().inferredOutputs()[0].name, "cropped");
}

TEST(TransformEditorTrial, NoSampleAtTheCursorAfterTheFirstEntryStillRetriesAtTheFirstEntry) {
  Rig rig;
  rig.catalog.addObjectTopic("/late", "kPointCloud", 5, 8000000000, 9000000000);
  rig.playback.state.current_time_s = 8.5;
  rig.dp.report_queue = {kNoSampleReport};  // the first answer: no sample at the cursor; then the canned report
  rig.load(onDemandConfig("my_filter", "{}", false, "/late"));
  rig.refresh();
  ASSERT_EQ(rig.dp.submit_calls, 2);
  EXPECT_EQ(rig.dp.submits[0].instant_ns, 8500000000);
  EXPECT_EQ(rig.dp.submits[1].instant_ns, 8000000000) << "the first entry of /late";
  const std::string status = TransformEditorPreviewTestPeer::status(rig.editor);
  EXPECT_NE(status.find("No sample of /late at the cursor (8.500 s): move the timeline to preview."), std::string::npos)
      << status;
  EXPECT_NE(status.find("Outputs: cropped (point cloud), count (number)"), std::string::npos) << status;
  EXPECT_EQ(status.find("count: 42"), std::string::npos) << "no value of the retried instant";
  EXPECT_EQ(status.find("23 144"), std::string::npos) << "no point count of the retried instant";
  EXPECT_EQ(status.find("previewing"), std::string::npos) << status;
  EXPECT_TRUE(rig.dialog().trialReadout().empty());
  EXPECT_EQ(rig.dialog().canCreateReason(), "");
}

TEST(TransformEditorTrial, AnEmptyReturnNamesTheInputsTheScriptCanRead) {
  Rig rig;
  rig.catalog.addObjectTopic("/lidar_top", "kPointCloud", 5, 0, 5000000000);
  rig.dp.canned_report_json = R"({"error":"the script returned no values"})";
  rig.dp.terminal_state = PJ_EVALUATION_STATE_FAILED;
  rig.refresh();
  rig.dialog().onItemsDropped("tableSources", {"/lidar_top"});
  rig.dialog().onCodeChanged("functionText", "local x = lidar_top");
  rig.refresh();
  EXPECT_EQ(rig.dialog().canCreateReason(), "the script returned no values · inputs are: lidar_top");
}

TEST(TransformEditorTrial, AValueTheScriptReadsButNoInputBindsIsSaidSo) {
  Rig rig;
  rig.catalog.addObjectTopic("/lidar_top", "kPointCloud", 5, 0, 5000000000);
  rig.dp.canned_report_json = R"({"error":"the script returned no values"})";
  rig.dp.terminal_state = PJ_EVALUATION_STATE_FAILED;
  rig.refresh();
  rig.dialog().onItemsDropped("tableSources", {"/lidar_top"});
  rig.dialog().onCodeChanged("functionText", "return value");
  rig.refresh();
  EXPECT_EQ(
      rig.dialog().canCreateReason(),
      "the script returned no values · `value` is not defined here; inputs are: lidar_top");
  // A field called value, or a longer name, is not the variable.
  rig.dialog().onCodeChanged("functionText", "return lidar_top.value + values");
  rig.refresh();
  EXPECT_EQ(rig.dialog().canCreateReason(), "the script returned no values · inputs are: lidar_top");
}

TEST(TransformEditorTrial, OtherHostErrorsAreLeftAsTheyAre) {
  Rig rig;
  rig.dp.canned_report_json = R"({"error":"syntax error near 'end'"})";
  rig.dp.terminal_state = PJ_EVALUATION_STATE_FAILED;
  rig.load(onDemandConfig("my_filter"));
  rig.refresh();
  EXPECT_EQ(rig.dialog().canCreateReason(), "syntax error near 'end'");
}

// A host that could not compile the script in time says so: "not checked yet", never a pass and never a
// refusal. The trial runs the script anyway and its answer replaces the note.
TEST(TransformEditorTrial, AnUncheckedScriptReadsNotCheckedYetUntilTheTrialAnswers) {
  Rig rig;
  rig.dp.check_unchecked = true;
  rig.dp.pending_polls = 1;
  rig.load(onDemandConfig("my_filter"));
  rig.refresh();
  EXPECT_EQ(rig.dp.submit_calls, 1) << "an unchecked script still runs";
  EXPECT_EQ(TransformEditorPreviewTestPeer::status(rig.editor), "Not checked yet (test: not checked: busy)");
  EXPECT_EQ(TransformEditorPreviewTestPeer::widgets(rig.editor)["pushButtonCreate"]["enabled"], false);
  TransformEditorPreviewTestPeer::tick(rig.editor);
  EXPECT_TRUE(TransformEditorPreviewTestPeer::showsReport(rig.editor))
      << TransformEditorPreviewTestPeer::status(rig.editor);
  EXPECT_EQ(rig.dialog().canCreateReason(), "");
}

TEST(TransformEditorTrial, AnUncheckedBatchFunctionReadsNotCheckedYetAndDoesNotBlockCreate) {
  Rig rig;
  rig.dp.check_unchecked = true;
  rig.dialog().onItemsDropped("tableBatchSources", {"a/x"});
  rig.dialog().onCodeChanged("functionTextBatch", "return value * 2");
  rig.dialog().onTextChanged("suffixLineEdit", "_x2");
  TransformEditorPreviewTestPeer::validateBatch(rig.editor);
  const auto widgets = rig.widgets();
  EXPECT_EQ(widgets["framePlotPreviewBatch"]["chart_placeholder"], "Not checked yet (test: not checked: busy)");
  EXPECT_EQ(widgets["pushButtonCreateBatch"]["enabled"], true) << "the host compiles it again at Create";
}

TEST(TransformEditorTrial, NoSampleAnywhereIsAReasonNotACrash) {
  Rig rig;
  rig.catalog.addObjectTopic("/late", "kPointCloud", 5, 8000000000, 9000000000);
  rig.dp.canned_report_json = kNoSampleReport;
  rig.load(onDemandConfig("my_filter", "{}", false, "/late"));
  rig.refresh();
  EXPECT_EQ(rig.dp.submit_calls, 1) << "the cursor is before the first entry: straight there, no second try";
  EXPECT_NE(rig.dialog().canCreateReason().find("No sample"), std::string::npos);
  EXPECT_EQ(TransformEditorPreviewTestPeer::widgets(rig.editor)["pushButtonCreate"]["enabled"], false);
}

TEST(TransformEditorTrial, ABusyHostIsNotNoSampleAndTheNextPeriodAsksAgain) {
  Rig rig;
  rig.dp.report_queue = {
      R"({"coverage":{"candidates":1,"evaluated":0,"complete":false,"stopped":"budget_bytes"},"bundles":[]})"};
  rig.load(onDemandConfig("my_filter"));
  rig.refresh();
  ASSERT_EQ(rig.dp.submit_calls, 1);
  EXPECT_EQ(TransformEditorPreviewTestPeer::status(rig.editor), "Computing…");
  EXPECT_EQ(rig.dialog().canCreateReason().find("No sample"), std::string::npos);

  // The cursor has not moved: the normal cadence asks again once the period is over.
  TransformEditorPreviewTestPeer::tick(rig.editor);
  EXPECT_EQ(rig.dp.submit_calls, 1) << "not before the period";
  TransformEditorPreviewTestPeer::releaseTrialTimer(rig.editor);
  TransformEditorPreviewTestPeer::tick(rig.editor);
  EXPECT_EQ(rig.dp.submit_calls, 2);
  const std::string status = TransformEditorPreviewTestPeer::status(rig.editor);
  EXPECT_EQ(status.find("No sample"), std::string::npos) << status;
  EXPECT_NE(status.find("count: 42"), std::string::npos) << status;
  EXPECT_EQ(rig.dialog().canCreateReason(), "");
}

TEST(TransformEditorTrial, ABusyHostKeepsTheLastVerdictOnScreen) {
  Rig rig;
  rig.load(onDemandConfig("my_filter"));
  rig.refresh();
  ASSERT_EQ(rig.dp.submit_calls, 1);
  rig.dp.report_queue = {
      R"({"coverage":{"candidates":3,"evaluated":0,"complete":false,"stopped":"budget_time"},"bundles":[]})"};
  TransformEditorPreviewTestPeer::refresh(rig.editor);
  ASSERT_EQ(rig.dp.submit_calls, 2);
  const std::string status = TransformEditorPreviewTestPeer::status(rig.editor);
  EXPECT_NE(status.find("count: 42"), std::string::npos) << status;
  EXPECT_EQ(rig.dialog().canCreateReason(), "");
}

TEST(TransformEditorTrial, ARunWaitsForQuietAfterAnEditAndThenRuns) {
  Rig rig;
  TransformEditorPreviewTestPeer::setDebounce(rig.editor, std::chrono::seconds(30));
  rig.load(onDemandConfig("my_filter"));
  rig.refresh();
  EXPECT_EQ(rig.dp.submit_calls, 0);
  EXPECT_EQ(rig.dialog().canCreateReason(), "Waiting for the script to run");
  TransformEditorPreviewTestPeer::setDebounce(rig.editor, std::chrono::milliseconds(0));
  rig.refresh();
  EXPECT_EQ(rig.dp.submit_calls, 1);
  EXPECT_EQ(rig.dialog().canCreateReason(), "");
}

TEST(TransformEditorTrial, CursorMovesRerunAtMostTwiceASecond) {
  Rig rig;
  rig.load(onDemandConfig("my_filter"));
  rig.refresh();
  ASSERT_EQ(rig.dp.submit_calls, 1);
  rig.playback.state.current_time_s = 4.0;
  TransformEditorPreviewTestPeer::tick(rig.editor);
  EXPECT_EQ(rig.dp.submit_calls, 1) << "inside the 500 ms period nothing is submitted";
  TransformEditorPreviewTestPeer::releaseTrialTimer(rig.editor);
  TransformEditorPreviewTestPeer::tick(rig.editor);
  ASSERT_EQ(rig.dp.submit_calls, 2);
  EXPECT_EQ(rig.dp.submits[1].instant_ns, 4000000000);
  EXPECT_EQ(rig.dialog().canCreateReason(), "") << "a cursor move is not an edit: Create stays enabled";
}

TEST(TransformEditorTrial, SeriesOnlyInputsRunNoTrial) {
  Rig rig;
  rig.load(R"({"output_name":"dbl","global_code":"","function_body":"return value*2","sources":["a/x"]})");
  rig.refresh();
  EXPECT_EQ(rig.dp.submit_calls, 0);
  EXPECT_FALSE(rig.dialog().isOnDemand());
  EXPECT_EQ(rig.dp.last_kind, "transform") << "the existing ephemeral transform preview";
}

TEST(TransformEditorTrial, ParseTrialReportReadsOutputsUnknownsAndErrors) {
  const TrialReport ok = parseTrialReport(kTrialReport);
  EXPECT_TRUE(ok.has_sample);
  EXPECT_FALSE(ok.has_unknown);
  EXPECT_EQ(ok.outputs.size(), 2u);
  const TrialReport unknown = parseTrialReport(kUnavailableReport);
  EXPECT_TRUE(unknown.has_unknown);
  EXPECT_EQ(unknown.outputs[0].type, "unknown");
  EXPECT_FALSE(parseTrialReport(kNoSampleReport).has_sample);
  EXPECT_EQ(parseTrialReport(R"({"error":"boom"})").error, "boom");
  EXPECT_EQ(
      parseTrialReport(R"({"bundles":[{"outputs":{"o":{"status":"error","reason":"bad return"}}}],"outputs":[]})")
          .error,
      "bad return");
}

TEST(TransformEditorTrial, StatusReadsUnavailableWithItsReason) {
  EXPECT_EQ(parseTrialReport(kUnavailableReport).summary, "max_z: unavailable (no points in the box)");
  EXPECT_EQ(parseTrialReport(kNumberReport).summary, "value: 1.83");
  EXPECT_EQ(parseTrialReport(kNumberReport).readout, "value: 1.83");
  EXPECT_EQ(parseTrialReport(kUnavailableReport).readout, "") << "an unknown-typed output is not a number output";
}

TEST(TransformEditorCreate, ModifySendsTheInferFlagTheInferredOutputsParamsEditorStateAndInstant) {
  Rig rig;
  rig.load(onDemandConfig("my_filter", "{\"k\":2}", /*pin=*/true));
  TransformEditorPreviewTestPeer::save(rig.editor);

  ASSERT_EQ(rig.dp.persistent_creates, 1);
  ASSERT_EQ(rig.dp.created.size(), 1u);
  EXPECT_EQ(rig.dp.created[0].kind, "on_demand");
  EXPECT_EQ(rig.dp.created[0].id, "my_filter");
  EXPECT_EQ(rig.dp.last_create_v2_flags, 0u) << "the user's own recipe is NOT ephemeral nor history-exempt";
  EXPECT_EQ(rig.dp.last_create_v2_inputs, std::vector<std::string>{"/cloud"});
  EXPECT_EQ(rig.dp.created[0].outputs, (std::vector<std::string>{"cropped", "count"}));
  EXPECT_EQ(rig.dp.last_output_types, (std::vector<std::string>{"kPointCloud", "number"}));
  EXPECT_EQ(rig.dp.last_create_v2_time_flags, static_cast<std::uint32_t>(PJ_DATA_PROCESSOR_TIME_FLAG_INSTANT));
  EXPECT_EQ(rig.dp.last_create_v2_instant_ns, 3000000000);  // playhead 3 s through the shared toRawNs
  EXPECT_NE(rig.dp.last_create_v2_script.find("local inputs, params = ..."), std::string::npos);
  EXPECT_NE(rig.dp.last_create_v2_script.find("local cloud = inputs[\"/cloud\"]"), std::string::npos)
      << "one local per input, named by its Var";

  const auto params = nlohmann::json::parse(rig.dp.last_create_v2_params_json);
  EXPECT_EQ(params["k"], 2);
  ASSERT_TRUE(params.contains("__editor"));
  EXPECT_EQ(params["__editor"]["kind"], "on_demand");
  EXPECT_EQ(params["__editor"]["output_name"], "my_filter");
  EXPECT_EQ(params["__editor"]["vars"], nlohmann::json::array({"cloud"}));
  EXPECT_FALSE(params["__editor"].contains("outputs")) << "a trial infers them on load";
}

TEST(TransformEditorCreate, WithoutPinTheRecipeCarriesNoInstant) {
  Rig rig;
  rig.load(onDemandConfig("my_filter"));
  TransformEditorPreviewTestPeer::save(rig.editor);
  ASSERT_EQ(rig.dp.persistent_creates, 1);
  EXPECT_EQ(rig.dp.last_create_v2_time_flags, 0u);
}

TEST(TransformEditorCreate, ModifyKeepsTheNameAndAsksNothing) {
  Rig rig;
  rig.load(onDemandConfig("my_filter"));
  rig.refresh();
  auto widgets = rig.widgets();
  EXPECT_EQ(widgets["pushButtonCreate"]["button_text"], "Modify");
  EXPECT_EQ(widgets["pushButtonCreate"]["enabled"], true);
  rig.dialog().onClicked("pushButtonCreate");
  EXPECT_FALSE(rig.widgets().contains("__request_sub_dialog")) << "Modify has no name prompt";
  rig.dialog().onClicked("pushButtonCreate");
  TransformEditorPreviewTestPeer::deliver(rig.editor);
  rig.dialog().onClicked("pushButtonCreate");
  TransformEditorPreviewTestPeer::deliver(rig.editor);
  ASSERT_EQ(rig.dp.created.size(), 2u);
  EXPECT_EQ(rig.dp.created[0].id, "my_filter");
  EXPECT_EQ(rig.dp.created[1].id, "my_filter");
}

TEST(TransformEditorCreate, CreateOpensThePromptWithTheSummaryAndOkCreatesUnderTheGivenName) {
  Rig rig;
  rig.newObjectRecipe();
  auto widgets = rig.widgets();
  EXPECT_EQ(widgets["pushButtonCreate"]["button_text"], "Create…");
  ASSERT_EQ(widgets["pushButtonCreate"]["enabled"], true);

  rig.dialog().onClicked("pushButtonCreate");
  widgets = rig.widgets();
  ASSERT_TRUE(widgets.contains("__request_sub_dialog"));
  EXPECT_NE(std::string(widgets["__request_sub_dialog"]["ui"]).find("createRecipeName"), std::string::npos);
  EXPECT_EQ(widgets["createRecipeName"]["text"], "cropped") << "prefilled with the first inferred output";
  EXPECT_EQ(
      widgets["createRecipeSummary"]["label"], "point cloud `cropped`, series `count`; computed per /cloud frame");
  EXPECT_EQ(rig.dp.persistent_creates, 0) << "nothing is created before OK";

  rig.dialog().onTextChanged("createRecipeName", "my_recipe");
  rig.dialog().onClicked("subDialogAccepted");
  TransformEditorPreviewTestPeer::deliver(rig.editor);
  ASSERT_EQ(rig.dp.persistent_creates, 1);
  EXPECT_EQ(rig.dp.created[0].id, "my_recipe");
  EXPECT_EQ(rig.dp.created[0].kind, "on_demand");
  EXPECT_EQ(rig.dp.last_create_v2_flags, 0u);
  EXPECT_EQ(rig.dp.created[0].outputs, (std::vector<std::string>{"cropped", "count"}));
}

TEST(TransformEditorCreate, ThePromptSummarizesASeriesRecipe) {
  Rig rig;
  rig.dp.canned_report_json = kNumberReport;
  rig.newObjectRecipe("return cloud:count()");
  rig.dialog().onClicked("pushButtonCreate");
  EXPECT_EQ(rig.widgets()["createRecipeSummary"]["label"], "series `value`; computed per /cloud frame");
}

TEST(TransformEditorCreate, TheNameMustBeNonEmptyNotAnInputAndWithoutDoubleUnderscore) {
  Rig rig;
  rig.newObjectRecipe();
  EXPECT_NE(rig.dialog().createNameError(""), "");
  EXPECT_NE(rig.dialog().createNameError("   "), "");
  EXPECT_NE(rig.dialog().createNameError("/cloud"), "") << "an input name";
  EXPECT_NE(rig.dialog().createNameError("a__b"), "");
  EXPECT_EQ(rig.dialog().createNameError("good_name"), "");

  for (const char* bad : {"", "/cloud", "a__b"}) {
    rig.createNamed(bad);
    EXPECT_EQ(rig.dp.persistent_creates, 0) << bad;
    const auto widgets = rig.widgets();
    EXPECT_TRUE(widgets.contains("__request_sub_dialog")) << "the prompt opens again for '" << bad << "'";
    EXPECT_NE(std::string(widgets["createRecipeNote"]["label"]), "");
  }
  rig.dialog().onTextChanged("createRecipeName", "good_name");
  rig.dialog().onClicked("subDialogAccepted");
  TransformEditorPreviewTestPeer::deliver(rig.editor);
  EXPECT_EQ(rig.dp.persistent_creates, 1);
}

TEST(TransformEditorCreate, ReplacingAnOwnRecipeNeedsASecondOk) {
  Rig rig;
  rig.dp.live_ids = {"mine"};
  rig.dp.canned_config_json = R"({"kind":"on_demand","params":{"k":1,"__editor":{"output_name":"mine"}}})";
  rig.newObjectRecipe();
  rig.dialog().onClicked("pushButtonCreate");
  rig.dialog().onTextChanged("createRecipeName", "mine");
  rig.dialog().onClicked("subDialogAccepted");
  TransformEditorPreviewTestPeer::deliver(rig.editor);
  EXPECT_EQ(rig.dp.persistent_creates, 0) << "the first OK only warns";
  auto widgets = rig.widgets();
  ASSERT_TRUE(widgets.contains("__request_sub_dialog"));
  EXPECT_NE(std::string(widgets["createRecipeNote"]["label"]).find("replace"), std::string::npos);
  rig.dialog().onTextChanged("createRecipeName", "mine");
  rig.dialog().onClicked("subDialogAccepted");
  TransformEditorPreviewTestPeer::deliver(rig.editor);
  ASSERT_EQ(rig.dp.created.size(), 1u) << "the second OK replaces";
  EXPECT_EQ(rig.dp.created[0].id, "mine");
}

TEST(TransformEditorCreate, ARecipeOfSomeoneElseIsNotTheEditorsToReplace) {
  Rig rig;
  rig.dp.live_ids = {"theirs"};
  rig.dp.canned_config_json = R"({"kind":"on_demand","params":{"k":1}})";  // no editor state: not ours
  rig.newObjectRecipe();
  rig.dialog().onClicked("pushButtonCreate");
  EXPECT_EQ(rig.widgets()["createRecipeNote"]["label"], "");
  EXPECT_FALSE(rig.dialog().canCreateReason().size());
}

TEST(TransformEditorCreate, ASeriesRecipeStillGoesThroughCreateTransform) {
  Rig rig;
  rig.refresh();
  rig.dialog().onItemsDropped("tableSources", {"a/x"});
  rig.dialog().onCodeChanged("functionText", "return value*2");
  rig.refresh();
  EXPECT_FALSE(rig.dialog().isOnDemand());
  rig.createNamed("dbl");
  EXPECT_EQ(rig.dp.create_v2_calls, 0);
  EXPECT_EQ(rig.dp.last_kind, "transform");
  EXPECT_EQ(rig.dp.last_id, "dbl");
  EXPECT_EQ(rig.dp.last_outputs, std::vector<std::string>{"dbl"});
  EXPECT_EQ(rig.dp.submit_calls, 0);
}

// The tick that creates also closes the editor: it must not replay the whole source into a preview
// nobody will see. (Native builds refresh on every tick, so without the guard this tick would.)
TEST(TransformEditorCreate, TheCreatingTickRebuildsNoPreview) {
  Rig rig;
  rig.refresh();
  rig.dialog().onItemsDropped("tableSources", {"a/x"});
  rig.dialog().onCodeChanged("functionText", "return value*2");
  rig.refresh();
  int refreshes = 0;
  rig.dialog().setOnRefreshPreview([&refreshes]() { ++refreshes; });
  rig.createNamed("dbl");
  EXPECT_EQ(rig.dp.last_id, "dbl");
  EXPECT_EQ(refreshes, 0);
}

// A create the host refuses leaves the editor open, so that tick still refreshes the preview.
TEST(TransformEditorCreate, AFailedCreateStillRefreshesThePreview) {
  Rig rig;
  rig.refresh();
  rig.dialog().onItemsDropped("tableSources", {"a/x"});
  rig.dialog().onCodeChanged("functionText", "return value*2");
  rig.refresh();
  int refreshes = 0;
  rig.dialog().setOnRefreshPreview([&refreshes]() { ++refreshes; });
  rig.dp.fail_create = true;
  rig.createNamed("dbl");
  EXPECT_EQ(refreshes, 1);
}

TEST(TransformEditorCreate, SeveralReturnedSeriesAreNamedNameSlashA) {
  Rig rig;
  rig.refresh();
  rig.dialog().onItemsDropped("tableSources", {"a/x"});
  rig.dialog().onCodeChanged("functionText", "return value, value * 2");
  rig.refresh();
  // The preview node has as many outputs as the body returns values.
  EXPECT_EQ(rig.dp.last_outputs.size(), 2u);
  rig.createNamed("mix");
  EXPECT_EQ(rig.dp.last_kind, "transform");
  EXPECT_EQ(rig.dp.last_id, "mix/a");
  EXPECT_EQ(rig.dp.last_outputs, (std::vector<std::string>{"mix/a", "mix/b"}));
}

TEST(TransformEditorCreate, ASavedCommaSeparatedNameKeepsItsOutputs) {
  Rig rig;
  rig.load(R"({"output_name":"roll,pitch","global_code":"","function_body":"return r, p","sources":["a/x"]})");
  TransformEditorPreviewTestPeer::save(rig.editor);
  EXPECT_EQ(rig.dp.last_outputs, (std::vector<std::string>{"roll", "pitch"}));
}

TEST(TransformEditorCreate, DisabledReasonsGoOnTheStatusLineAndTheButton) {
  {
    Rig rig;  // no input
    rig.refresh();
    const std::string reason = "Add an input (drag & drop a series or an object topic)";
    EXPECT_EQ(rig.dialog().canCreateReason(), reason);
    const auto widgets = rig.widgets();
    EXPECT_EQ(widgets["pushButtonCreate"]["enabled"], false);
    EXPECT_EQ(widgets["statusLabel"]["label"], reason);
    EXPECT_EQ(widgets["pushButtonCreate"]["valid_tooltip"], reason);
  }
  {
    Rig rig;  // no body
    rig.refresh();
    rig.dialog().onItemsDropped("tableSources", {"/cloud"});
    rig.dialog().onCodeChanged("functionText", "");
    rig.refresh();
    EXPECT_EQ(rig.dialog().canCreateReason(), "Write your function body");
    EXPECT_EQ(TransformEditorPreviewTestPeer::status(rig.editor), "Write your function body");
  }
  {
    Rig rig;  // a host without the on-demand surfaces
    rig.dp.supports_v2 = false;
    rig.rebind();
    rig.load(onDemandConfig("my_filter"));
    rig.refresh();
    EXPECT_NE(rig.dialog().canCreateReason().find("SDK 0.38"), std::string::npos);
    EXPECT_EQ(rig.widgets()["pushButtonCreate"]["enabled"], false);
    TransformEditorPreviewTestPeer::save(rig.editor);
    EXPECT_EQ(rig.dp.persistent_creates, 0);
    EXPECT_EQ(rig.dp.submit_calls, 0);
  }
  {
    Rig rig;  // an output unavailable at this instant: its type is not known yet
    rig.dp.canned_report_json = kUnavailableReport;
    rig.load(onDemandConfig("my_filter"));
    rig.refresh();
    EXPECT_NE(rig.dialog().canCreateReason().find("unavailable at this instant"), std::string::npos);
    EXPECT_NE(
        TransformEditorPreviewTestPeer::status(rig.editor).find("max_z: unavailable (no points in the box)"),
        std::string::npos);
    TransformEditorPreviewTestPeer::save(rig.editor);
    EXPECT_EQ(rig.dp.persistent_creates, 0);
    EXPECT_EQ(rig.dp.created.size(), 0u);
    rig.dp.canned_report_json = kTrialReport;  // the cursor reaches a frame with points
    rig.refresh();
    EXPECT_EQ(rig.dialog().canCreateReason(), "");
  }
  {
    Rig rig;  // a script error: the host's message, and the names the script can read
    rig.dp.canned_report_json = R"({"error":"attempt to index nil with 'crop_box'"})";
    rig.dp.terminal_state = PJ_EVALUATION_STATE_FAILED;
    rig.load(onDemandConfig("my_filter"));
    rig.refresh();
    const std::string shown = std::string("attempt to index nil with 'crop_box' ") + kMiddleDot + " inputs are: cloud";
    EXPECT_EQ(rig.dialog().canCreateReason(), shown);
    EXPECT_EQ(TransformEditorPreviewTestPeer::status(rig.editor), shown);
    TransformEditorPreviewTestPeer::save(rig.editor);
    EXPECT_EQ(rig.dp.persistent_creates, 0);
  }
  {
    Rig rig;  // the host rejects the script
    rig.dp.fail_validate = true;
    rig.load(onDemandConfig("my_filter"));
    rig.refresh();
    EXPECT_NE(rig.dialog().canCreateReason().find("compile error"), std::string::npos);
    EXPECT_EQ(rig.dp.submit_calls, 0);
  }
  {
    Rig rig;  // params must be a JSON object, and not use the editor's own key
    rig.load(onDemandConfig("my_filter"));
    rig.dialog().onTextChanged("paramsLineEdit", "{\"__editor\":1}");
    rig.refresh();
    EXPECT_NE(rig.dialog().canCreateReason().find("reserved"), std::string::npos);
    TransformEditorPreviewTestPeer::save(rig.editor);
    EXPECT_EQ(rig.dp.persistent_creates, 0);
  }
}

TEST(TransformEditorCreate, ACreateWithNoSuccessfulTrialIsRefusedEvenWhenAskedDirectly) {
  Rig rig;
  rig.dp.fail_submit = true;
  rig.load(onDemandConfig("my_filter"));
  TransformEditorPreviewTestPeer::save(rig.editor);
  EXPECT_EQ(rig.dp.persistent_creates, 0);
}

TEST(TransformEditorCreate, PreviewTicksReuseTheResolvedBuild) {
  Rig rig;
  rig.load(onDemandConfig("my_filter"));
  rig.refresh();
  const int after_first = TransformEditorPreviewTestPeer::builds(rig.editor);
  ASSERT_GE(after_first, 1);
  const int validations = rig.dp.validate_calls;
  ASSERT_GE(validations, 1);
  for (int i = 0; i < 5; ++i) {
    TransformEditorPreviewTestPeer::tick(rig.editor);
  }
  EXPECT_EQ(TransformEditorPreviewTestPeer::builds(rig.editor), after_first) << "unchanged form: cached build";
  EXPECT_EQ(rig.dp.validate_calls, validations) << "the host compiles the script once per form revision";
  rig.dialog().onTextChanged("paramsLineEdit", "{\"k\":3}");
  EXPECT_NE(TransformEditorPreviewTestPeer::paramsJson(rig.editor).find("\"k\":3"), std::string::npos);
  EXPECT_EQ(TransformEditorPreviewTestPeer::builds(rig.editor), after_first + 1);
  rig.refresh();  // a catalog re-read drops the cache
  EXPECT_EQ(TransformEditorPreviewTestPeer::builds(rig.editor), after_first + 2);
}

TEST(TransformEditorSavedState, AV10TransformStateLoadsAndKeepsItsShape) {
  Rig rig;
  rig.load(
      R"({"output_name":"dbl","global_code":"","function_body":"return value*2","sources":["a/x","b/y"],)"
      R"("primary_index":1,"language":"luau","mode":"single"})");
  EXPECT_FALSE(rig.dialog().isOnDemand());
  EXPECT_EQ(rig.dialog().outputName(), "dbl");
  EXPECT_EQ(rig.dialog().sourceSeries(), "b/y");
  EXPECT_EQ(rig.dialog().extraSources(), std::vector<std::string>{"a/x"});
  EXPECT_EQ(rig.dialog().variableNames(), (std::vector<std::string>{"v1", "value"})) << "series keep value, v1...";
  const auto saved = nlohmann::json::parse(rig.dialog().saveConfig());
  EXPECT_FALSE(saved.contains("kind"));
  EXPECT_FALSE(saved.contains("outputs"));
  EXPECT_FALSE(saved.contains("__editor"));
  EXPECT_EQ(saved["function_body"], "return value*2");
  EXPECT_EQ(rig.widgets()["pushButtonCreate"]["button_text"], "Modify") << "opened from Custom Topics: name locked";
}

TEST(TransformEditorSavedState, AStateWithKindLoadsAsAnOnDemandRecipe) {
  Rig rig;
  rig.load(onDemandConfig("my_filter", "{\"k\":2}"));
  rig.refresh();
  EXPECT_TRUE(rig.dialog().isOnDemand());
  EXPECT_EQ(rig.dialog().outputName(), "my_filter");
  EXPECT_EQ(rig.dialog().sources(), std::vector<std::string>{"/cloud"});
  EXPECT_EQ(rig.dialog().paramsText(), "{\"k\":2}");
  EXPECT_EQ(rig.dialog().variableNames(), std::vector<std::string>{"cloud"});
  EXPECT_FALSE(nlohmann::json::parse(rig.dialog().saveConfig()).contains("outputs")) << "a trial infers them";
  EXPECT_TRUE(rig.widgets()["advancedPane"]["visible"].get<bool>()) << "params are set: the disclosure opens";
}

TEST(TransformEditorSavedState, ASavedOnDemandKindStaysOnDemandUntilTheInputsChange) {
  Rig rig;
  nlohmann::json editor = {
      {"output_name", "n"},
      {"function_body", "return {r = inputs[\"a/x\"]}"},
      {"sources", nlohmann::json::array({"a/x"})},
      {"kind", "on_demand"}};
  nlohmann::json params = {{"__editor", editor}};
  rig.load(params.dump());
  EXPECT_TRUE(rig.dialog().isOnDemand()) << "its script is an on-demand chunk whatever it reads";
  rig.dialog().onItemsDropped("tableSources", {"b/y"});
  EXPECT_FALSE(rig.dialog().isOnDemand());
}

TEST(TransformEditorSavedState, AStateSavedByThisEditorLoadsBackWithItsVars) {
  Rig rig;
  rig.catalog.addObjectTopic("/a/lidar", "kPointCloud", 1, 0, 1);
  rig.catalog.addObjectTopic("/b/lidar", "kPointCloud", 1, 0, 1);
  rig.refresh();
  rig.dialog().onItemsDropped("tableSources", {"/a/lidar", "/b/lidar"});
  rig.dialog().onCodeChanged("functionText", "return a_cloud:count() + b_cloud:count()");
  renameVar(rig, 0, "b_cloud");
  EXPECT_EQ(rig.dialog().variableNames(), (std::vector<std::string>{"b_cloud", "lidar"}));
  const std::string saved = rig.dialog().saveConfig();
  Rig other;
  other.catalog.addObjectTopic("/a/lidar", "kPointCloud", 1, 0, 1);
  other.catalog.addObjectTopic("/b/lidar", "kPointCloud", 1, 0, 1);
  other.load(saved);
  other.refresh();
  EXPECT_EQ(other.dialog().variableNames(), (std::vector<std::string>{"b_cloud", "lidar"}));
}

TEST(TransformEditorLayout, TheRemovedWidgetsAreGone) {
  Rig rig;
  const std::string ui = rig.dialog().ui_content();
  for (const char* removed :
       {"tableOutputs", "outputNameEdit", "outputTypeCombo", "buttonAddOutput", "engineLabel", "nameLineEdit",
        "outputTimeseriesHeader", "onDemandReportPreview"}) {
    EXPECT_EQ(ui.find(std::string("name=\"") + removed + "\""), std::string::npos) << removed;
  }
  rig.newObjectRecipe();
  const auto widgets = rig.widgets();
  for (const char* removed :
       {"tableOutputs", "outputNameEdit", "outputTypeCombo", "buttonAddOutput", "engineLabel", "nameLineEdit",
        "onDemandReportPreview"}) {
    EXPECT_FALSE(widgets.contains(removed)) << removed << " is not in the widget data";
  }
  for (const char* wanted :
       {"tableSources", "statusLabel", "pushButtonCreate", "framePlotPreview", "buttonAdvanced", "advancedPane"}) {
    EXPECT_NE(ui.find(std::string("name=\"") + wanted + "\""), std::string::npos) << wanted;
  }
  // Inputs are added by drag and drop only: no picker, no Add input, no spacer holding space under the table.
  for (const char* gone : {"objectTopicCombo", "buttonAddObjectTopic", "objectTopicLayout", "leftSpacer"}) {
    EXPECT_EQ(ui.find(std::string("name=\"") + gone + "\""), std::string::npos) << gone;
    EXPECT_FALSE(widgets.contains(gone)) << gone;
  }
}

TEST(TransformEditorLayout, TheInputsTableHasAVisibleHeaderAndReadableTypes) {
  Rig rig;
  rig.catalog.addObjectTopic("/img", "kImage", 3, 0, 1000000000);
  rig.catalog.addObjectTopic("/ann", "kImageAnnotations", 3, 0, 1000000000);
  rig.catalog.addObjectTopic("/scene", "kSceneEntities", 3, 0, 1000000000);
  rig.catalog.addObjectTopic("/tf", "kFrameTransforms", 3, 0, 1000000000);
  rig.refresh();
  rig.dialog().onItemsDropped("tableSources", {"/cloud", "/img", "/ann", "/scene", "/tf", "pose/x"});
  const auto widgets = rig.widgets();
  EXPECT_EQ(widgets["tableSources"]["headers"], nlohmann::json::array({"", "Input", "Var", "Type"}));
  const auto rows = widgets["tableSources"]["rows"];
  EXPECT_EQ(rows[0][3], "point cloud");
  EXPECT_EQ(rows[1][3], "image");
  EXPECT_EQ(rows[2][3], "image annotations");
  EXPECT_EQ(rows[3][3], "scene");
  EXPECT_EQ(rows[4][3], "transforms");
  EXPECT_EQ(rows[5][3], "number");
  EXPECT_EQ(
      rig.dialog().ui_content().find("<attribute name=\"horizontalHeaderVisible\">\n                   <bool>false"),
      std::string::npos);
  const std::string text = rig.dialog().ui_content();
  const std::size_t table = text.find("name=\"tableSources\"");
  const std::size_t header = text.find("horizontalHeaderVisible", table);
  ASSERT_NE(header, std::string::npos);
  EXPECT_NE(text.substr(header, 80).find("<bool>true</bool>"), std::string::npos) << "the header is visible";
}

TEST(TransformEditorLayout, ObjectTopicsDroppedFromTheDatasetsTreeAreTheOnlyWayToAddThem) {
  Rig rig;
  rig.catalog.addObjectTopic("/img", "kImage", 3, 0, 1000000000);
  rig.catalog.addObjectTopic("/a", "kPointCloud", 1, 0, 1000000000, "{}", "runA");
  rig.refresh();
  EXPECT_TRUE(rig.widgets()["tableSources"]["rows"].empty());
  EXPECT_TRUE(rig.dialog().onItemsDropped("tableSources", {"/img", "runA:/a", "/img"}));
  EXPECT_EQ(rig.dialog().sources(), (std::vector<std::string>{"/img", "runA:/a"})) << "no duplicates";
  const auto rows = rig.widgets()["tableSources"]["rows"];
  EXPECT_EQ(rows[0][3], "image");
  EXPECT_EQ(rows[1][3], "point cloud");
  EXPECT_EQ(rig.dialog().variableNames(), (std::vector<std::string>{"img", "a"}));
  // The removed button is not a click target.
  EXPECT_FALSE(rig.dialog().onClicked("buttonAddObjectTopic"));
}

TEST(TransformEditorLayout, TheInputsTableKeepsTheLeftPaneHeight) {
  Rig rig;
  const std::string ui = rig.dialog().ui_content();
  const std::size_t table = ui.find("name=\"tableSources\"");
  const std::size_t advanced = ui.find("name=\"buttonAdvanced\"");
  ASSERT_NE(table, std::string::npos);
  ASSERT_NE(advanced, std::string::npos);
  const std::string between = ui.substr(table, advanced - table);
  EXPECT_NE(between.find("vsizetype=\"Expanding\""), std::string::npos);
  EXPECT_NE(between.find("<verstretch>1</verstretch>"), std::string::npos);
  EXPECT_EQ(between.find("<spacer"), std::string::npos);
  const std::size_t left_end = ui.find("name=\"rightWidget\"");
  EXPECT_EQ(ui.substr(advanced, left_end - advanced).find("<spacer"), std::string::npos)
      << "nothing after Advanced soaks up the height";
}

TEST(TransformEditorLayout, TheFunctionHeaderIsElidedAndTheRightPaneKeepsRoomForItsButtons) {
  Rig rig;
  rig.refresh();
  rig.dialog().onItemsDropped("tableSources", {"/cloud"});
  rig.dialog().onCodeChanged("functionText", "return {}");
  EXPECT_EQ(rig.widgets()["functionTitle"]["text"], "function( cloud )");
  rig.catalog.addObjectTopic("/a/a_really_long_topic_leaf_name", "kPointCloud", 1, 0, 1);
  rig.refresh();
  rig.dialog().onItemsDropped("tableSources", {"/a/a_really_long_topic_leaf_name"});
  const std::string title = rig.widgets()["functionTitle"]["text"];
  EXPECT_LE(title.size(), 28u) << title;
  EXPECT_EQ(title.substr(title.size() - 3), "...");
  const std::string ui = rig.dialog().ui_content();
  const std::size_t right = ui.find("name=\"rightWidget\"");
  ASSERT_NE(right, std::string::npos);
  EXPECT_NE(ui.substr(right, 200).find("<width>480</width>"), std::string::npos);
}

TEST(TransformEditorBody, TheUntouchedDefaultFollowsTheFirstObjectInput) {
  Rig rig;
  rig.refresh();
  EXPECT_EQ(rig.dialog().functionBody(), "return value");
  rig.dialog().onItemsDropped("tableSources", {"/cloud"});
  EXPECT_EQ(rig.dialog().functionBody(), "return cloud");
  // The host echoes the code it was given: not an edit.
  rig.dialog().onCodeChanged("functionText", "return cloud");
  rig.dialog().onClicked("buttonClearSources");
  EXPECT_EQ(rig.dialog().functionBody(), "return value") << "back to the template with no object input";
}

TEST(TransformEditorBody, AnEmptyBodyIsFilledWhenTheRecipeBecomesOnDemand) {
  Rig rig;
  rig.refresh();
  rig.dialog().onCodeChanged("functionText", "");
  EXPECT_EQ(rig.dialog().functionBody(), "");
  rig.dialog().onItemsDropped("tableSources", {"/cloud"});
  EXPECT_EQ(rig.dialog().functionBody(), "return cloud");
}

TEST(TransformEditorBody, AnEditedBodyIsNeverTouched) {
  Rig rig;
  rig.refresh();
  rig.dialog().onCodeChanged("functionText", "return value * 2");
  rig.dialog().onItemsDropped("tableSources", {"/cloud"});
  EXPECT_EQ(rig.dialog().functionBody(), "return value * 2");
  rig.dialog().onClicked("buttonClearSources");
  EXPECT_EQ(rig.dialog().functionBody(), "return value * 2");

  // An automatic body the user then edits stays theirs, also after the inputs go.
  Rig second;
  second.refresh();
  second.dialog().onItemsDropped("tableSources", {"/cloud"});
  ASSERT_EQ(second.dialog().functionBody(), "return cloud");
  second.dialog().onCodeChanged("functionText", "return { n = 1 }");
  second.dialog().onClicked("buttonClearSources");
  EXPECT_EQ(second.dialog().functionBody(), "return { n = 1 }");

  // Clearing the editor by hand while an object input is there leaves it empty.
  Rig third;
  third.refresh();
  third.dialog().onItemsDropped("tableSources", {"/cloud"});
  third.dialog().onCodeChanged("functionText", "");
  EXPECT_EQ(third.dialog().functionBody(), "");
}

TEST(TransformEditorBody, SeriesOnlyInputsKeepReturnValue) {
  Rig rig;
  rig.refresh();
  rig.dialog().onItemsDropped("tableSources", {"a/x"});
  EXPECT_EQ(rig.dialog().functionBody(), "return value");
}

TEST(TransformEditorLayout, TheAdvancedDisclosureIsCollapsedUntilToggled) {
  Rig rig;
  rig.newObjectRecipe();
  auto widgets = rig.widgets();
  EXPECT_EQ(widgets["buttonAdvanced"]["visible"], true);
  EXPECT_EQ(widgets["advancedPane"]["visible"], false);
  EXPECT_EQ(widgets["buttonAdvanced"]["button_text"], "Advanced >");
  rig.dialog().onClicked("buttonAdvanced");
  widgets = rig.widgets();
  EXPECT_EQ(widgets["advancedPane"]["visible"], true);
  EXPECT_EQ(widgets["buttonAdvanced"]["button_text"], "Advanced v");
  rig.dialog().onClicked("buttonAdvanced");
  EXPECT_EQ(rig.widgets()["advancedPane"]["visible"], false);
}

TEST(TransformEditorLayout, NothingAdvancedIsOfferedToSeriesOnlyRecipes) {
  Rig rig;
  rig.refresh();
  rig.dialog().onItemsDropped("tableSources", {"a/x"});
  const auto widgets = rig.widgets();
  EXPECT_EQ(widgets["buttonAdvanced"]["visible"], false);
  EXPECT_EQ(widgets["advancedPane"]["visible"], false);
}

TEST(TransformEditorVars, DefaultToTheSanitizedLeafWithSuffixesAndNoKeywords) {
  Rig rig;
  rig.catalog.addObjectTopic("/a/lidar_top", "kPointCloud", 1, 0, 1);
  rig.catalog.addObjectTopic("/b/lidar_top", "kPointCloud", 1, 0, 1);
  rig.catalog.addObjectTopic("/end", "kPointCloud", 1, 0, 1);
  rig.refresh();
  rig.dialog().onItemsDropped("tableSources", {"/a/lidar_top", "/b/lidar_top", "/end", "pose/x"});
  EXPECT_EQ(rig.dialog().variableNames(), (std::vector<std::string>{"lidar_top", "lidar_top_2", "end_", "x"}));
  const auto rows = rig.widgets()["tableSources"]["rows"];
  EXPECT_EQ(rows[1][2], "lidar_top_2");
  EXPECT_EQ(rig.widgets()["functionTitle"]["text"], "function( lidar_top, lida...") << "elided to fit the band";
  EXPECT_EQ(rig.dialog().variableBindings()[1].key, "/b/lidar_top");
}

TEST(TransformEditorVars, ASeriesOnlyRecipeKeepsValueAndV1) {
  Rig rig;
  rig.refresh();
  rig.dialog().onItemsDropped("tableSources", {"a/x", "b/y"});
  EXPECT_EQ(rig.dialog().variableNames(), (std::vector<std::string>{"value", "v1"}));
  EXPECT_EQ(rig.widgets()["functionTitle"]["text"], "function( time, value, v1 )");
  rig.dialog().onTableRadioSelected("tableSources", 1);
  EXPECT_EQ(rig.dialog().variableNames(), (std::vector<std::string>{"v1", "value"}));
}

TEST(TransformEditorVars, TheBodyReadsEveryInputByItsVarAndStillByItsPath) {
  Rig rig;
  rig.newObjectRecipe();
  const std::string script = TransformEditorPreviewTestPeer::script(rig.editor);
  EXPECT_NE(script.find("local cloud = inputs[\"/cloud\"]"), std::string::npos) << script;
  EXPECT_NE(script.find("[\"/cloud\"] = inputs[\"/cloud\"]"), std::string::npos) << "inputs[\"/topic\"] keeps working";
  EXPECT_LT(script.find("local cloud = "), script.find("return { cropped"));
  EXPECT_EQ(TransformEditorPreviewTestPeer::language(rig.editor), "luau");
}

TEST(TransformEditorVars, PythonRecipesRunThePythonChunk) {
  Rig rig;
  rig.newObjectRecipe("return {'count': cloud.count()}");
  rig.dialog().onToggled("pythonButton", true);
  rig.refresh();
  EXPECT_EQ(TransformEditorPreviewTestPeer::language(rig.editor), "python");
  const std::string script = TransformEditorPreviewTestPeer::script(rig.editor);
  EXPECT_NE(script.find("def evaluate(inputs, params):\n"), std::string::npos) << script;
  EXPECT_NE(script.find("    cloud = inputs[\"/cloud\"]\n"), std::string::npos) << script;
  EXPECT_NE(script.find("    return {'count': cloud.count()}"), std::string::npos) << script;
  ASSERT_GE(rig.dp.submits.size(), 1u);
  EXPECT_EQ(rig.dp.submits.back().language, "python") << "the trial runs the selected language";
  EXPECT_NE(rig.dp.submits.back().script.find("def evaluate"), std::string::npos);
  EXPECT_EQ(rig.dialog().canCreateReason(), "");
}

TEST(TransformEditorPreview, ObjectOutputsPreviewInAnEphemeralRecipeShownInTheEmbeddedSceneView) {
  Rig rig;
  rig.load(onDemandConfig("my_filter"));
  rig.refresh();
  ASSERT_EQ(rig.dp.create_v2_calls, 1);
  EXPECT_EQ(rig.dp.last_create_v2_flags, static_cast<std::uint32_t>(PJ_DATA_PROCESSOR_FLAG_EPHEMERAL));
  EXPECT_EQ(rig.dp.last_id, "__te_obj_preview__");
  EXPECT_EQ(rig.dp.last_outputs, (std::vector<std::string>{"cropped", "count"})) << "the inferred outputs";
  EXPECT_EQ(rig.dp.last_create_v2_time_flags, 0u) << "no instant: the preview follows the cursor";
  EXPECT_EQ(rig.dp.liveCount(), 0) << "an ephemeral recipe is never one of the user's";
  const auto widgets = rig.widgets();
  EXPECT_EQ(widgets["frameScenePreview"]["scene_view"]["kind"], "3d");
  ASSERT_EQ(widgets["frameScenePreview"]["scene_view"]["topics"].size(), 1u);
  EXPECT_EQ(widgets["frameScenePreview"]["scene_view"]["topics"][0]["topic"], "cropped");
  EXPECT_EQ(widgets["frameScenePreview"]["visible"], true);
  EXPECT_EQ(widgets["framePlotPreview"]["visible"], true) << "a mixed return shows both panes";

  // Ticks with an unchanged form install nothing new and keep sending the view.
  TransformEditorPreviewTestPeer::tick(rig.editor);
  EXPECT_EQ(rig.dp.create_v2_calls, 1);
  EXPECT_EQ(rig.widgets()["frameScenePreview"]["scene_view"]["kind"], "3d");

  // A change re-upserts the same id in place (no remove) and the view keeps its topics.
  rig.dp.last_removed.clear();
  rig.dialog().onTextChanged("paramsLineEdit", "{\"k\":3}");
  rig.refresh();
  EXPECT_EQ(rig.dp.create_v2_calls, 2);
  EXPECT_TRUE(rig.dp.last_removed.empty());
  const auto again = rig.widgets();
  ASSERT_EQ(again["frameScenePreview"]["scene_view"]["topics"].size(), 1u);
  EXPECT_NE(rig.dp.last_create_v2_params_json.find("\"k\":3"), std::string::npos);
}

// The host could not attach a topic of the embedded scene view: its reason shows in the preview, like the
// other preview errors, until the scene request changes (the host does not retry the same request).
TEST(TransformEditorPreview, ASceneViewErrorShowsInThePreviewUntilTheViewChanges) {
  Rig rig;
  rig.dp.canned_report_json = kObjectsReport;
  rig.newObjectRecipe("return { cropped = cloud }");
  ASSERT_EQ(rig.widgets()["frameScenePreview"]["scene_view"]["kind"], "3d");
  const nlohmann::json event = {
      {"scene_view_error", {{"kind", "3d"}, {"topic", "cropped"}, {"dataset", ""}, {"reason", "no layer for it"}}}};
  PJ_error_t error{};
  const auto* vtable =
      PJ::DialogPluginBase::vtableWithCreate(static_cast<decltype(PJ_dialog_vtable_t::create)>(nullptr));
  PJ::DialogPluginBase* dialog = &rig.dialog();
  ASSERT_TRUE(vtable->on_widget_event(dialog, "frameScenePreview", event.dump().c_str(), &error)) << error.message;
  const std::string reason = "Scene view: cropped: no layer for it";
  auto widgets = rig.widgets();
  EXPECT_NE(widgets["framePlotPreview"]["chart_placeholder"].dump().find(reason), std::string::npos);
  EXPECT_EQ(widgets["framePlotPreview"]["visible"], true) << "the reason needs the pane the overlay is on";
  TransformEditorPreviewTestPeer::tick(rig.editor);
  EXPECT_NE(rig.widgets()["framePlotPreview"]["chart_placeholder"].dump().find(reason), std::string::npos);

  // The script now returns a number: the view goes away, and its error with it.
  rig.dp.canned_report_json = kNumberReport;
  rig.dialog().onCodeChanged("functionText", "return cloud:count()");
  rig.refresh();
  EXPECT_EQ(rig.widgets()["framePlotPreview"]["chart_placeholder"].dump().find("Scene view"), std::string::npos);
}

TEST(TransformEditorPreview, ObjectsOnlyHideThePlotAndNumbersOnlyHideTheSceneAndClearTheView) {
  Rig rig;
  rig.dp.canned_report_json = kObjectsReport;
  rig.newObjectRecipe("return { cropped = cloud }");
  auto widgets = rig.widgets();
  EXPECT_EQ(widgets["frameScenePreview"]["scene_view"]["kind"], "3d");
  EXPECT_EQ(widgets["frameScenePreview"]["visible"], true);
  EXPECT_EQ(widgets["framePlotPreview"]["visible"], false) << "objects only: the scene takes the area";

  // The script now returns a number: the view goes away and the plot returns.
  rig.dp.canned_report_json = kNumberReport;
  rig.dialog().onCodeChanged("functionText", "return cloud:count()");
  rig.refresh();
  widgets = rig.widgets();
  EXPECT_EQ(widgets["frameScenePreview"]["visible"], false);
  EXPECT_EQ(widgets["framePlotPreview"]["visible"], true);
  ASSERT_TRUE(widgets["frameScenePreview"].contains("scene_view"));
  EXPECT_TRUE(widgets["frameScenePreview"]["scene_view"].is_null()) << "clearSceneView";
  // The full state goes out every tick: the view stays cleared.
  TransformEditorPreviewTestPeer::tick(rig.editor);
  const auto later = rig.widgets();
  ASSERT_TRUE(later["frameScenePreview"].contains("scene_view"));
  EXPECT_TRUE(later["frameScenePreview"]["scene_view"].is_null());
}

TEST(TransformEditorPreview, WithoutTheHostsSceneViewBitTheSceneFrameStaysHiddenAndTheReadoutShows) {
  Rig rig;
  rig.embeds_scene_views = false;  // the dialog host binds no scene_view frame
  rig.rebind();
  rig.dp.canned_report_json = kTrialReport;
  rig.newObjectRecipe();
  const auto widgets = rig.widgets();
  EXPECT_EQ(widgets["frameScenePreview"]["visible"], false);
  EXPECT_TRUE(widgets["frameScenePreview"]["scene_view"].is_null());
  EXPECT_EQ(widgets["framePlotPreview"]["visible"], true);
  EXPECT_NE(TransformEditorPreviewTestPeer::status(rig.editor).find("count: 42"), std::string::npos);
  EXPECT_FALSE(rig.dialog().trialFailed());
}

TEST(TransformEditorPreview, AHostWithoutCatalogV2StillWarnsAboutObjectInputs) {
  Rig rig;
  rig.catalog.supportsV2(false);  // the v1 snapshot lists scalars only: an object topic is not there
  rig.catalog.addTopic("/imu").addField("/imu", "x");
  rig.rebind();
  rig.refresh();
  rig.dialog().onItemsDropped("tableSources", {"/imu/x"});
  rig.dialog().onCodeChanged("functionText", "return value");
  rig.refresh();
  EXPECT_FALSE(rig.dialog().isOnDemand()) << "a scalar is a series input on any host";
  EXPECT_EQ(rig.dialog().canCreateReason().find("SDK 0.38"), std::string::npos);

  rig.dialog().onItemsDropped("tableSources", {"/cloud"});
  rig.refresh();
  EXPECT_TRUE(rig.dialog().isOnDemand()) << "not a scalar of the v1 snapshot: object-shaped";
  EXPECT_NE(rig.dialog().canCreateReason().find("SDK 0.38"), std::string::npos) << rig.dialog().canCreateReason();
  EXPECT_EQ(rig.widgets()["pushButtonCreate"]["enabled"], false);
  EXPECT_EQ(rig.dp.submit_calls, 0);
}

TEST(TransformEditorPreview, NumbersOnlySendAClearedSceneView) {
  Rig rig;
  rig.dp.canned_report_json = kNumberReport;
  rig.newObjectRecipe("return cloud:count()");
  const auto widgets = rig.widgets();
  ASSERT_TRUE(widgets["frameScenePreview"].contains("scene_view"));
  EXPECT_TRUE(widgets["frameScenePreview"]["scene_view"].is_null());
  EXPECT_EQ(widgets["frameScenePreview"]["visible"], false);
  EXPECT_EQ(widgets["framePlotPreview"]["visible"], true);
}

TEST(TransformEditorPreview, TheEmbeddedViewIs2DOnlyWhenEveryObjectOutputIs2D) {
  Rig rig;
  rig.dp.canned_report_json = kImageReport;
  rig.newObjectRecipe("return { img = cloud }");
  EXPECT_EQ(rig.widgets()["frameScenePreview"]["scene_view"]["kind"], "2d");
  // A cloud next to the number of the default report is 3D.
  rig.dp.canned_report_json = kTrialReport;
  rig.dialog().onCodeChanged("functionText", "return { cropped = cloud, count = 1 }");
  rig.refresh();
  EXPECT_EQ(rig.widgets()["frameScenePreview"]["scene_view"]["kind"], "3d");
}

TEST(TransformEditorPreview, AnOverlayAlonePreviewsOverItsImageInput) {
  // A 2D view draws an overlay only over the image it names, so the image input goes in first.
  Rig rig;
  rig.catalog.addObjectTopic("/cam", "kImage", 5, 0, 5000000000);
  rig.refresh();
  rig.dp.canned_report_json = kOverlayReport;
  rig.dialog().onItemsDropped("tableSources", {"/cam"});
  rig.dialog().onCodeChanged("functionText", "return { overlay = cam }");
  rig.refresh();
  const auto widgets = rig.widgets();
  EXPECT_EQ(widgets["frameScenePreview"]["scene_view"]["kind"], "2d");
  ASSERT_EQ(widgets["frameScenePreview"]["scene_view"]["topics"].size(), 2u);
  EXPECT_EQ(widgets["frameScenePreview"]["scene_view"]["topics"][0]["topic"], "/cam");
  EXPECT_EQ(widgets["frameScenePreview"]["scene_view"]["topics"][1]["topic"], "overlay");

  // A result that is itself an image needs no other: only the outputs are shown.
  rig.dp.canned_report_json = kImageReport;
  rig.dialog().onCodeChanged("functionText", "return { img = cam }");
  rig.refresh();
  const auto image = rig.widgets();
  ASSERT_EQ(image["frameScenePreview"]["scene_view"]["topics"].size(), 1u);
  EXPECT_EQ(image["frameScenePreview"]["scene_view"]["topics"][0]["topic"], "img");
}

TEST(TransformEditorPreview, CreateClearsTheEmbeddedView) {
  Rig rig;
  rig.dp.canned_report_json = kObjectsReport;
  rig.load(onDemandConfig("my_filter"));
  rig.refresh();
  ASSERT_EQ(rig.widgets()["frameScenePreview"]["scene_view"]["kind"], "3d");
  TransformEditorPreviewTestPeer::save(rig.editor);
  EXPECT_EQ(rig.dp.last_removed, "__te_obj_preview__");
  const auto widgets = rig.widgets();
  ASSERT_TRUE(widgets["frameScenePreview"].contains("scene_view"));
  EXPECT_TRUE(widgets["frameScenePreview"]["scene_view"].is_null());
}

TEST(TransformEditorPreview, NumberOutputsShowTheReadoutWhileTheSeriesIsComputing) {
  Rig rig;
  rig.dp.canned_report_json = kNumberReport;
  rig.dp.config_series = {{"value", 0, 0, "", false}};  // the host has not produced a row yet
  rig.newObjectRecipe("return cloud:count()");
  const auto widgets = rig.widgets();
  const std::string placeholder = widgets["framePlotPreview"]["chart_placeholder"].dump();
  EXPECT_NE(placeholder.find("value: 1.83"), std::string::npos) << placeholder;
  EXPECT_NE(placeholder.find("computing the series"), std::string::npos) << placeholder;
  EXPECT_EQ(placeholder.find("newer host"), std::string::npos) << "that note is gone: " << placeholder;
  EXPECT_EQ(widgets["frameScenePreview"]["visible"], false);
  EXPECT_EQ(
      TransformEditorPreviewTestPeer::status(rig.editor),
      std::string("value: 1.83 ") + kMiddleDot + " computing the series…");
  EXPECT_EQ(rig.dialog().canCreateReason(), "") << "a missing series preview never blocks Create";
}

std::string placeholderOf(Rig& rig) {
  return rig.widgets()["framePlotPreview"]["chart_placeholder"].dump();
}

TEST(TransformEditorPreview, AHostThatRefusesThePreviewRecipeSaysSoUntilItIsAccepted) {
  Rig rig;
  rig.dp.canned_report_json = kNumberReport;
  rig.dp.fail_create = true;
  rig.newObjectRecipe("return cloud:count()");
  EXPECT_NE(placeholderOf(rig).find("Preview: test: create rejected"), std::string::npos) << placeholderOf(rig);
  rig.refresh();
  rig.refresh();
  EXPECT_NE(placeholderOf(rig).find("Preview: test: create rejected"), std::string::npos)
      << "it stays: no refresh clears it";
  EXPECT_EQ(rig.dialog().canCreateReason(), "") << "a refused preview never blocks Create";
  rig.dp.fail_create = false;
  rig.dialog().onCodeChanged("functionText", "return cloud:count() + 1");
  rig.refresh();
  rig.refresh();
  EXPECT_EQ(placeholderOf(rig).find("Preview:"), std::string::npos) << placeholderOf(rig);
}

TEST(TransformEditorPreview, TheRecipesStateShowsAnErrorOrAMissingInputAndClearsWhenHealthy) {
  Rig rig;
  rig.dp.canned_report_json = kNumberReport;
  rig.dp.canned_config_json = R"({"kind":"on_demand","state":"error","detail":"the script failed at row 3"})";
  rig.newObjectRecipe("return cloud:count()");
  EXPECT_NE(placeholderOf(rig).find("Preview: the script failed at row 3"), std::string::npos) << placeholderOf(rig);

  rig.dp.canned_config_json = R"({"kind":"on_demand","state":"missing_input","detail":"input '/cloud' has no data"})";
  TransformEditorPreviewTestPeer::forceStateRead(rig.editor);
  rig.refresh();
  EXPECT_NE(placeholderOf(rig).find("Preview: input '/cloud' has no data"), std::string::npos) << placeholderOf(rig);

  rig.dp.canned_config_json = R"({"kind":"on_demand","state":"ready"})";
  TransformEditorPreviewTestPeer::forceStateRead(rig.editor);
  rig.refresh();
  EXPECT_EQ(placeholderOf(rig).find("Preview:"), std::string::npos) << placeholderOf(rig);
}

TEST(TransformEditorPreview, TheSeriesProgressShowsWhileItComputesAndGoesWhenComplete) {
  Rig rig;
  rig.dp.canned_report_json = kNumberReport;
  rig.dp.canned_config_json =
      R"({"kind":"on_demand","series":{"topic":"value","rows":0,"failed":0,"first_error":"","complete":false,"done":3,"total":10}})";
  rig.newObjectRecipe("return cloud:count()");
  EXPECT_NE(TransformEditorPreviewTestPeer::status(rig.editor).find("Computing series: 3 / 10"), std::string::npos)
      << TransformEditorPreviewTestPeer::status(rig.editor);
  rig.dp.canned_config_json =
      R"({"kind":"on_demand","series":{"topic":"value","rows":0,"failed":0,"first_error":"","complete":true,"done":10,"total":10}})";
  TransformEditorPreviewTestPeer::forceStateRead(rig.editor);
  rig.refresh();
  EXPECT_EQ(TransformEditorPreviewTestPeer::status(rig.editor).find("Computing"), std::string::npos)
      << TransformEditorPreviewTestPeer::status(rig.editor);
}

TEST(TransformEditorPreview, AFailedCreateStaysOnScreenUntilTheFormIsEdited) {
  Rig rig;
  rig.dp.canned_report_json = kNumberReport;
  rig.newObjectRecipe("return cloud:count()");
  rig.dp.fail_create = true;
  rig.createNamed("mine");
  EXPECT_NE(placeholderOf(rig).find("Create: test: create rejected"), std::string::npos) << placeholderOf(rig);
  rig.refresh();
  rig.refresh();
  EXPECT_NE(placeholderOf(rig).find("Create: test: create rejected"), std::string::npos) << "outlives the refreshes";
  rig.dialog().onCodeChanged("functionText", "return cloud:count() + 2");
  EXPECT_EQ(placeholderOf(rig).find("Create:"), std::string::npos) << placeholderOf(rig);
}

TEST(TransformEditorPreview, CreateRemovesThePreviewRecipeAndCloseLeavesItToTheHost) {
  {
    Rig rig;
    rig.load(onDemandConfig("my_filter"));
    rig.refresh();
    ASSERT_EQ(rig.widgets()["frameScenePreview"]["scene_view"]["kind"], "3d");
    rig.dp.last_removed.clear();
    TransformEditorPreviewTestPeer::save(rig.editor);
    EXPECT_EQ(rig.dp.last_removed, "__te_obj_preview__");
    EXPECT_EQ(rig.dp.liveCount(), 1);
  }
  RecordingDpHost dp;
  FakeCatalogHost catalog;
  FakePlaybackHost playback;
  catalog.addObjectTopic("/cloud", "kPointCloud", 5, 0, 5000000000);
  dp.canned_report_json = kTrialReport;
  {
    TransformEditorToolbox editor;
    TransformEditorPreviewTestPeer::bind(editor, dp, catalog, playback);
    ASSERT_TRUE(TransformEditorPreviewTestPeer::dialog(editor).loadConfig(onDemandConfig("f")));
    TransformEditorPreviewTestPeer::refresh(editor);
    ASSERT_EQ(dp.create_v2_calls, 1);
  }  // closing the editor
  EXPECT_TRUE(dp.last_removed.empty()) << "the host removes the previews of a closed panel";
}

TEST(TransformEditorPreview, AFailedTrialTakesThePreviewRecipeAway) {
  Rig rig;
  rig.load(onDemandConfig("my_filter"));
  rig.refresh();
  ASSERT_EQ(rig.widgets()["frameScenePreview"]["scene_view"]["kind"], "3d");
  rig.dp.canned_report_json = R"({"error":"boom"})";
  rig.dp.terminal_state = PJ_EVALUATION_STATE_FAILED;
  rig.dialog().onCodeChanged("functionText", "return nope");
  rig.refresh();
  EXPECT_EQ(rig.dp.last_removed, "__te_obj_preview__");
  EXPECT_TRUE(rig.widgets()["frameScenePreview"]["scene_view"].is_null());
}

TEST(TransformEditorPreview, SeriesOnlyRecipesInstallNoScenePreview) {
  Rig rig;
  rig.load(R"({"output_name":"dbl","global_code":"","function_body":"return value*2","sources":["a/x"]})");
  rig.refresh();
  EXPECT_EQ(rig.dp.create_v2_calls, 0);
}

TEST(TransformEditorPreview, SummaryReadsAPointCloudReport) {
  const std::string report =
      R"({"bundles":[{"outputs":{"cloud":{"status":"ok","summary":{"type":"kPointCloud","points":23144,)"
      R"("bounds":{"min":[-10,-10,-2],"max":[10,10,3]}}},"count":{"status":"ok","value":42}}}]})";
  EXPECT_EQ(parseTrialReport(report).summary, "cloud: point cloud, 23 144 points\ncount: 42");
  EXPECT_EQ(parseTrialReport(R"({"error":"boom"})").summary, "boom");
  EXPECT_EQ(
      parseTrialReport(R"({"bundles":[{"outputs":{"o":{"status":"unavailable","reason":"no frame"}}}]})").summary,
      "o: unavailable (no frame)");
}

TEST(TransformEditorLibrary, TheNewFieldsRoundTripAndAnOldLibraryStillLoads) {
  const auto dir = std::filesystem::temp_directory_path() / "te_snippets_test";
  std::filesystem::create_directories(dir);
  const auto path = dir / "snippets.json";

  Snippet object;
  object.name = "crop";
  object.function_body = "return cloud:count()";
  object.kind = "object";
  object.inputs = {{"cloud", "kPointCloud"}, {"info", "kCameraInfo"}};
  object.description = "counts";
  Snippet series;
  series.name = "twice";
  series.function_body = "return value*2";
  ASSERT_TRUE(saveSnippetsToPath({object, series}, path));
  const auto loaded = loadSnippetsFromPath(path);
  ASSERT_TRUE(loaded);
  ASSERT_EQ(loaded->size(), 2u);
  EXPECT_EQ((*loaded)[0].kind, "object");
  ASSERT_EQ((*loaded)[0].inputs.size(), 2u);
  EXPECT_EQ((*loaded)[0].inputs[1].var, "info");
  EXPECT_EQ((*loaded)[0].inputs[1].type, "kCameraInfo");
  EXPECT_EQ((*loaded)[0].description, "counts");
  EXPECT_EQ((*loaded)[1].kind, "series");
  EXPECT_TRUE((*loaded)[1].inputs.empty());

  // An older library has none of the fields; a hand-edited one may have them malformed.
  {
    std::ofstream out(path);
    out << R"([{"name":"old","global_code":"g","function_body":"return value","language":"python"},)"
           R"({"name":"odd","function_body":"x","kind":7,"inputs":"nope","description":3},)"
           R"({"name":"mixed","function_body":"x","kind":"object","inputs":[{"var":"a","type":"kImage"},{"type":"x"},5]}])";
  }
  const auto old = loadSnippetsFromPath(path);
  ASSERT_TRUE(old);
  ASSERT_EQ(old->size(), 3u);
  EXPECT_EQ((*old)[0].name, "old");
  EXPECT_EQ((*old)[0].language, "python");
  EXPECT_EQ((*old)[0].kind, "series");
  EXPECT_TRUE((*old)[0].inputs.empty());
  EXPECT_EQ((*old)[0].description, "");
  EXPECT_EQ((*old)[1].kind, "series") << "a malformed kind falls back";
  EXPECT_TRUE((*old)[1].inputs.empty());
  EXPECT_EQ((*old)[2].inputs.size(), 1u) << "only the well-formed input is kept";
  std::filesystem::remove_all(dir);
}

// The host hands the Export target over as UTF-8; on Windows a narrow conversion reads it in the ANSI code page.
TEST(TransformEditorLibrary, ExportWritesToAFileUnderANonAsciiPath) {
  Rig rig;
  Snippet twice;
  twice.name = "twice";
  twice.function_body = "return value*2";
  rig.dialog().setSnippets({twice});

  const auto dir = std::filesystem::temp_directory_path() /
                   std::filesystem::path(u8"te_snippets_utf8_\u043f\u0443\u0442\u044c_\u98db\u884c");
  std::filesystem::create_directories(dir);
  const std::string path = PJ::utf8_path::pathToUtf8(
      dir / std::filesystem::path(u8"\u0444\u0443\u043d\u043a\u0446\u0438\u0438_\u95a2\u6570.json"));

  EXPECT_TRUE(rig.dialog().onFileSelected("buttonSaveFunctions", path));
  const auto loaded = loadSnippetsFromPath(PJ::utf8_path::pathFromUtf8(path));
  ASSERT_TRUE(loaded);
  ASSERT_EQ(loaded->size(), 1u);
  EXPECT_EQ((*loaded)[0].name, "twice");
  std::filesystem::remove_all(dir);
}

TEST(TransformEditorLibrary, TheBuiltInsKeepTheNineSeriesFunctionsAndAddTheObjectOnes) {
  const auto snippets = defaultSnippets();
  const auto count = [&](const std::string& kind) {
    return std::count_if(snippets.begin(), snippets.end(), [&](const Snippet& s) { return s.kind == kind; });
  };
  EXPECT_EQ(count("series"), 9);
  EXPECT_EQ(count("object"), 7);
  for (const char* name :
       {"points_per_frame", "lidar_crop", "lidar_crop_map", "witness_of_crop", "cam_threshold", "cam_annotations",
        "depth_cloud"}) {
    const auto it = std::find_if(snippets.begin(), snippets.end(), [&](const Snippet& s) { return s.name == name; });
    ASSERT_NE(it, snippets.end()) << name;
    EXPECT_EQ(it->kind, "object");
    EXPECT_FALSE(it->inputs.empty()) << name;
    EXPECT_FALSE(it->description.empty()) << name;
    EXPECT_EQ(it->language, "luau");
    EXPECT_EQ(it->function_body.find("params."), std::string::npos) << name << " needs no params";
    EXPECT_EQ(it->function_body.find("inputs["), std::string::npos) << name << " reads its variables";
  }
  const auto depth =
      std::find_if(snippets.begin(), snippets.end(), [](const Snippet& s) { return s.name == "depth_cloud"; });
  ASSERT_EQ(depth->inputs.size(), 2u);
  EXPECT_EQ(depth->inputs[0].var, "depth");
  EXPECT_EQ(depth->inputs[1].var, "camera_info");
}

TEST(TransformEditorLibrary, UseOnAnObjectFunctionRewritesTheTextToTheVarsOfTheMatchingInputs) {
  Rig rig;
  rig.catalog.addObjectTopic("/img", "kImage", 1, 0, 1);
  rig.catalog.addObjectTopic("/depth", "kDepthImage", 1, 0, 1);
  rig.catalog.addObjectTopic("/info", "kCameraInfo", 1, 0, 1);
  rig.refresh();
  rig.dialog().setSnippets(defaultSnippets());
  rig.dialog().onItemsDropped("tableSources", {"/img", "/cloud", "/info", "/depth"});
  rig.dialog().loadSnippetsIntoEditor({"depth_cloud"});
  // The Vars stay what they were; the template's camera_info reads the Var of the camera info input.
  EXPECT_EQ(rig.dialog().variableNames(), (std::vector<std::string>{"img", "cloud", "info", "depth"}));
  EXPECT_EQ(rig.dialog().language(), "luau");
  EXPECT_NE(rig.dialog().functionBody().find("depth:to_point_cloud(info"), std::string::npos)
      << rig.dialog().functionBody();
  EXPECT_EQ(rig.dialog().functionBody().find("camera_info"), std::string::npos);
  EXPECT_EQ(TransformEditorPreviewTestPeer::status(rig.editor).find("needs:"), std::string::npos);

  rig.dialog().loadSnippetsIntoEditor({"lidar_crop"});
  EXPECT_EQ(rig.dialog().variableNames(), (std::vector<std::string>{"img", "cloud", "info", "depth"}));
  EXPECT_NE(rig.dialog().functionBody().find("cloud"), std::string::npos);
}

TEST(TransformEditorLibrary, UseReadsTheUsersOwnVarAndLeavesStringsFieldsAndKeysAlone) {
  Rig rig;
  rig.refresh();
  rig.dialog().setSnippets({Snippet{
      "crop",
      "",
      "return { cropped = cloud:crop(), note = \"cloud\", n = cloud.cloud }",
      "luau",
      "object",
      {{"cloud", "kPointCloud"}}}});
  rig.dialog().onItemsDropped("tableSources", {"/cloud"});
  renameVar(rig, 0, "lidar");
  rig.dialog().loadSnippetsIntoEditor({"crop"});
  EXPECT_EQ(rig.dialog().variableNames(), std::vector<std::string>{"lidar"}) << "the Var is the user's";
  EXPECT_EQ(rig.dialog().functionBody(), "return { cropped = lidar:crop(), note = \"cloud\", n = lidar.cloud }")
      << "only the variable reads the Var";
}

TEST(TransformEditorLibrary, UseWithNoInputOfTheNeededTypeSaysWhatIsNeeded) {
  Rig rig;
  rig.refresh();
  rig.dialog().setSnippets(defaultSnippets());
  rig.dialog().onItemsDropped("tableSources", {"a/x"});
  rig.dialog().loadSnippetsIntoEditor({"lidar_crop"});
  EXPECT_EQ(TransformEditorPreviewTestPeer::status(rig.editor), "needs: cloud (point cloud)");
  rig.dialog().loadSnippetsIntoEditor({"depth_cloud"});
  EXPECT_EQ(
      TransformEditorPreviewTestPeer::status(rig.editor), "needs: depth (depth image), camera_info (camera info)");
  rig.dialog().onItemsDropped("tableSources", {"/cloud"});  // editing the form drops the remark
  EXPECT_EQ(TransformEditorPreviewTestPeer::status(rig.editor).find("needs:"), std::string::npos);
}

TEST(TransformEditorLibrary, UseOnASeriesFunctionJustLoadsTheCode) {
  Rig rig;
  rig.refresh();
  rig.dialog().setSnippets(defaultSnippets());
  rig.dialog().onItemsDropped("tableSources", {"a/x"});
  rig.dialog().loadSnippetsIntoEditor({"rad_to_deg"});
  EXPECT_EQ(rig.dialog().functionBody(), "return value*180/3.14159");
  EXPECT_EQ(TransformEditorPreviewTestPeer::status(rig.editor).find("needs:"), std::string::npos);
}

TEST(TransformEditorLibrary, TheTableShowsAReadsColumnAndThePreviewTheDescriptionAndInputs) {
  Rig rig;
  rig.dialog().setSnippets(defaultSnippets());
  rig.dialog().onClicked("buttonLibraryBox");
  auto widgets = rig.widgets();
  EXPECT_EQ(widgets["tableFunctions"]["headers"], nlohmann::json::array({"Function", "Reads", "Language"}));
  const auto rows = widgets["tableFunctions"]["rows"];
  const auto row = [&](const std::string& name) {
    for (const auto& r : rows) {
      if (r[0] == name) {
        return r;
      }
    }
    return nlohmann::json();
  };
  EXPECT_EQ(row("rad_to_deg")[1], "series");
  EXPECT_EQ(row("lidar_crop")[1], "point cloud");
  EXPECT_EQ(row("cam_threshold")[1], "image");
  EXPECT_EQ(row("depth_cloud")[1], "depth image, camera info");
  rig.dialog().onSelectionChanged("tableFunctions", {"depth_cloud"});
  widgets = rig.widgets();
  const std::string info = widgets["previewInfoLabel"]["label"];
  EXPECT_NE(info.find("point cloud"), std::string::npos) << info;
  EXPECT_NE(info.find("Inputs: depth (depth image), camera_info (camera info)"), std::string::npos) << info;
}

TEST(TransformEditorLibrary, SavingAnObjectFunctionRecordsItsInputs) {
  Rig rig;
  rig.refresh();
  rig.dialog().onItemsDropped("tableSources", {"/cloud", "pose/x"});
  rig.dialog().onCodeChanged("functionText", "return cloud:count()");
  const Snippet saved = rig.dialog().currentAsSnippet("mine");
  EXPECT_EQ(saved.kind, "object");
  ASSERT_EQ(saved.inputs.size(), 1u) << "only the object inputs are recorded";
  EXPECT_EQ(saved.inputs[0].var, "cloud");
  EXPECT_EQ(saved.inputs[0].type, "kPointCloud");
  EXPECT_EQ(saved.function_body, "return cloud:count()");
}

TEST(TransformEditorPreview, PendingYieldsThenCompletesAndReleasesOnce) {
  Host host;
  host.pending_polls = 2;
  host.canned_report_json = kTrialReport;
  TransformEditorToolbox editor;
  TransformEditorPreviewTestPeer::bind(editor, host.view());
  TransformEditorPreviewTestPeer::submitPreview(editor);
  EXPECT_EQ(host.poll_calls, 1);
  EXPECT_TRUE(TransformEditorPreviewTestPeer::pending(editor));
  EXPECT_TRUE(host.released_handles.empty());
  TransformEditorPreviewTestPeer::submitPreview(editor);
  TransformEditorPreviewTestPeer::submitPreview(editor);
  EXPECT_FALSE(TransformEditorPreviewTestPeer::pending(editor));
  EXPECT_EQ(host.submit_calls, 1);
  EXPECT_EQ(host.released_handles.size(), 1u);
  TransformEditorPreviewTestPeer::close(editor);
  EXPECT_EQ(host.released_handles.size(), 1u);
}
TEST(TransformEditorPreview, CompletedSameInstantRefreshesForLiveInputChanges) {
  Host host;
  host.canned_report_json = kTrialReport;
  TransformEditorToolbox editor;
  TransformEditorPreviewTestPeer::bind(editor, host.view());
  TransformEditorPreviewTestPeer::submitPreview(editor);
  TransformEditorPreviewTestPeer::submitPreview(editor);
  EXPECT_EQ(host.submit_calls, 1);
  TransformEditorPreviewTestPeer::releaseTrialTimer(editor);
  TransformEditorPreviewTestPeer::submitPreview(editor);
  EXPECT_EQ(host.submit_calls, 2);
  EXPECT_EQ(host.released_handles.size(), 2u);
}
TEST(TransformEditorPreview, FailedReleasesOnceAndShowsTheCoverageError) {
  Host host;
  host.pending_polls = 1;
  host.terminal_state = PJ_EVALUATION_STATE_FAILED;
  host.canned_report_json =
      R"({"coverage":{"candidates":1,"evaluated":0,"stopped":"error","error":"deliberate failure","gaps":[]},"bundles":[]})";
  TransformEditorToolbox editor;
  TransformEditorPreviewTestPeer::bind(editor, host.view());
  TransformEditorPreviewTestPeer::submitPreview(editor);
  TransformEditorPreviewTestPeer::submitPreview(editor);
  EXPECT_FALSE(TransformEditorPreviewTestPeer::pending(editor));
  EXPECT_EQ(host.released_handles.size(), 1u);
  const std::string shown = TransformEditorPreviewTestPeer::widgetText(editor);
  EXPECT_NE(shown.find("deliberate failure"), std::string::npos) << shown;
  EXPECT_EQ(shown.find("coverage"), std::string::npos) << "the reason, not the raw report: " << shown;
}
TEST(TransformEditorPreview, ExpiryReleasesOnceWithoutBlocking) {
  Host host;
  host.pending_polls = 100;
  TransformEditorToolbox editor;
  TransformEditorPreviewTestPeer::bind(editor, host.view());
  TransformEditorPreviewTestPeer::submitPreview(editor);
  TransformEditorPreviewTestPeer::expire(editor);
  TransformEditorPreviewTestPeer::submitPreview(editor);
  EXPECT_FALSE(TransformEditorPreviewTestPeer::pending(editor));
  EXPECT_EQ(host.released_handles.size(), 1u);
}
TEST(TransformEditorPreview, ReplacementAndDestructionReleasePendingRequests) {
  Host host;
  host.pending_polls = 100;
  {
    TransformEditorToolbox editor;
    TransformEditorPreviewTestPeer::bind(editor, host.view());
    TransformEditorPreviewTestPeer::submitPreview(editor);
    TransformEditorPreviewTestPeer::submitPreview(editor, "return {count=2}");
    EXPECT_EQ(host.submit_calls, 2);
    EXPECT_EQ(host.released_handles.size(), 1u);
  }
  EXPECT_EQ(host.released_handles.size(), 2u);
}
TEST(TransformEditorPreview, AnEditWaitsForTheDebounceAndDropsTheRunInFlight) {
  Host host;
  host.pending_polls = 100;
  TransformEditorToolbox editor;
  TransformEditorPreviewTestPeer::bind(editor, host.view());
  TransformEditorPreviewTestPeer::submitPreview(editor);
  ASSERT_TRUE(TransformEditorPreviewTestPeer::pending(editor));
  TransformEditorPreviewTestPeer::setDebounce(editor, std::chrono::seconds(30));  // the user keeps typing
  TransformEditorPreviewTestPeer::submitPreview(editor, "return {count=2}");
  EXPECT_FALSE(TransformEditorPreviewTestPeer::pending(editor)) << "the stale run is released at once";
  EXPECT_EQ(host.released_handles.size(), 1u);
  EXPECT_EQ(host.submit_calls, 1) << "nothing is submitted while the edits keep coming";
  TransformEditorPreviewTestPeer::setDebounce(editor, std::chrono::milliseconds(0));
  TransformEditorPreviewTestPeer::submitPreview(editor, "return {count=2}");
  EXPECT_EQ(host.submit_calls, 2);
}

TEST(TransformEditorPreview, TheSeriesPreviewReadsExactlyTheNameTheHostReturned) {
  const std::string real = "toolbox-transform-editor/__te_obj_preview__/value";
  // The real series: topic `<owner>/<id>`, one column per output. Decoys: a topic whose column leaf is also
  // `value`, one at a guessed name, and one with the same leaf under another topic.
  auto build = [&](bool with_real) {
    auto store = std::make_unique<PJ::testing::ToolboxTestStore>();
    if (with_real) {
      store->addTopic("toolbox-transform-editor/__te_obj_preview__")
          .addField("toolbox-transform-editor/__te_obj_preview__", "value", {0, 1000000000}, {1.0, 2.0});
    }
    store->addTopic("__te_obj_preview__").addField("__te_obj_preview__", "value", {0, 1000000000}, {9.0, 9.0});
    store->addTopic("/imu").addField("/imu", "value", {0, 1000000000}, {7.0, 7.0});
    return store;
  };
  {
    auto store = build(/*with_real=*/true);
    TransformEditorToolbox editor;
    TransformEditorPreviewTestPeer::readSeries(editor, *store, "value", real);
    ASSERT_TRUE(TransformEditorPreviewTestPeer::seriesAvailable(editor));
    const std::string shown = TransformEditorPreviewTestPeer::widgetText(editor);
    EXPECT_EQ(shown.find("9.0"), std::string::npos) << shown;
    EXPECT_EQ(shown.find("7.0"), std::string::npos) << shown;
  }
  {
    // The host did not materialize a series for this recipe (pinned, or no object input): nothing to plot,
    // whatever else is called `value` in the catalog.
    auto store = build(/*with_real=*/false);
    TransformEditorToolbox editor;
    TransformEditorPreviewTestPeer::readSeries(editor, *store, "value", real);
    EXPECT_FALSE(TransformEditorPreviewTestPeer::seriesAvailable(editor));
  }
  {
    // A host that returned no name for the output: the editor does not look one up.
    auto store = build(/*with_real=*/false);
    TransformEditorToolbox editor;
    TransformEditorPreviewTestPeer::readSeries(editor, *store, "value", "");
    EXPECT_FALSE(TransformEditorPreviewTestPeer::seriesAvailable(editor));
  }
}

TEST(TransformEditorPreview, TheHostsCoverageErrorIsShownNotANoSampleNote) {
  Host host;
  host.canned_report_json =
      R"({"coverage":{"complete":false,"stopped":"error","error":"input 'cloud' has no data source"},"bundles":[]})";
  TransformEditorToolbox editor;
  TransformEditorPreviewTestPeer::bind(editor, host.view());
  TransformEditorPreviewTestPeer::submitPreview(editor);
  const std::string shown = TransformEditorPreviewTestPeer::widgetText(editor);
  EXPECT_NE(shown.find("input 'cloud' has no data source"), std::string::npos) << shown;
  EXPECT_EQ(shown.find("No sample to run on"), std::string::npos) << shown;
}

TEST(TransformEditorPreview, TheStatusLineShowsTheResultAndCreateWaitsForAnInferredTrial) {
  TransformEditorDialog dialog;
  ASSERT_TRUE(dialog.loadConfig(R"({"kind":"on_demand","function_body":"return {count=1}","sources":["/cloud"]})"));
  dialog.setStatus("count: 42");
  const auto widgets = nlohmann::json::parse(dialog.widget_data());
  EXPECT_EQ(widgets["statusLabel"]["label"], "count: 42");
  EXPECT_EQ(widgets["pushButtonCreate"]["enabled"], false) << "no trial has succeeded yet";
}

TEST(TransformEditorPreview, ClearingBodyOrInputClearsCompletedAndPendingReports) {
  for (bool clear_source : {false, true}) {
    Host host;
    host.canned_report_json = kTrialReport;
    toolbox_testing::FakeCatalogHost catalog;
    catalog.addObjectTopic("/cloud", "kPointCloud", 1, 0, 1);
    TransformEditorToolbox editor;
    TransformEditorPreviewTestPeer::bind(editor, host.view());
    TransformEditorPreviewTestPeer::bindCatalog(editor, catalog);
    TransformEditorPreviewTestPeer::configure(editor, true, true);
    TransformEditorPreviewTestPeer::refreshCurrent(editor);
    ASSERT_TRUE(TransformEditorPreviewTestPeer::showsReport(editor));
    TransformEditorPreviewTestPeer::configure(editor, !clear_source, clear_source);
    TransformEditorPreviewTestPeer::refreshCurrent(editor);
    EXPECT_FALSE(TransformEditorPreviewTestPeer::showsReport(editor));

    host.pending_polls = 100;
    TransformEditorPreviewTestPeer::configure(editor, true, true);
    TransformEditorPreviewTestPeer::refreshCurrent(editor);
    ASSERT_TRUE(TransformEditorPreviewTestPeer::pending(editor));
    const int polls = host.poll_calls;
    TransformEditorPreviewTestPeer::configure(editor, !clear_source, clear_source);
    TransformEditorPreviewTestPeer::refreshCurrent(editor);
    EXPECT_FALSE(TransformEditorPreviewTestPeer::pending(editor));
    EXPECT_EQ(host.released_handles.size(), 2u);
    // A terminal report arriving after invalidation must never be polled back
    // into the editor: the old handle was released and the recipe is incomplete.
    host.pending_polls = 0;
    TransformEditorPreviewTestPeer::refreshCurrent(editor);
    EXPECT_EQ(host.poll_calls, polls);
    EXPECT_FALSE(TransformEditorPreviewTestPeer::showsReport(editor));
  }
}

namespace {

// The 1-based line of the first line of `script` that is exactly `line`.
int scriptLineOf(const std::string& script, const std::string& line) {
  std::istringstream in(script);
  std::string text;
  for (int n = 1; std::getline(in, text); ++n) {
    if (text == line) {
      return n;
    }
  }
  return -1;
}

const std::vector<PJ::sdk::DataProcessorOutput> kValueOutput = {{"value", "number"}};

// The points of the first plotted series of the dialog, -1 when nothing is plotted.
int plottedPoints(Rig& rig) {
  const auto series = rig.widgets()["framePlotPreview"]["chart_series"];
  return series.is_array() && !series.empty() ? static_cast<int>(series[0]["points"].size()) : -1;
}

std::string statusOf(Rig& rig) {
  return TransformEditorPreviewTestPeer::status(rig.editor);
}

// A rig whose recipe has one number output, `value`, plotted from the series topic "value" of `store`.
void numberRecipe(Rig& rig) {
  rig.dp.canned_report_json = kNumberReport;
  rig.newObjectRecipe("return cloud:count()");
  rig.dp.config_calls = 0;
  rig.dp.config_series_served = 0;
}

}  // namespace

TEST(TransformEditorSeries, ItIsReadAgainAsTheRowsGrowAndNotAnyMoreOnceComplete) {
  Rig rig;
  numberRecipe(rig);
  rig.dp.config_series = {{"value", 0, 0, "", false}, {"value", 4, 0, "", false}, {"value", 8, 0, "", true}};
  PJ::testing::ToolboxTestStore store;
  store.addTopic("value").addField("value", "value", {}, {});
  TransformEditorPreviewTestPeer::reinstall(rig.editor);

  TransformEditorPreviewTestPeer::pollSeries(rig.editor, store, kValueOutput, "value");
  EXPECT_EQ(plottedPoints(rig), -1) << "no row yet";
  EXPECT_NE(statusOf(rig).find("computing the series…"), std::string::npos) << statusOf(rig);

  store.extendField("value", {0, 1000000000, 2000000000, 3000000000}, {1, 2, 3, 4});
  TransformEditorPreviewTestPeer::pollSeries(rig.editor, store, kValueOutput, "value");
  EXPECT_EQ(plottedPoints(rig), 4);
  EXPECT_NE(statusOf(rig).find("computing the series… 4 rows"), std::string::npos) << statusOf(rig);

  store.extendField("value", {4000000000, 5000000000, 6000000000, 7000000000}, {5, 6, 7, 8});
  TransformEditorPreviewTestPeer::pollSeries(rig.editor, store, kValueOutput, "value");
  EXPECT_EQ(plottedPoints(rig), 8) << "re-read as the rows grew";
  EXPECT_EQ(statusOf(rig).find("computing"), std::string::npos) << statusOf(rig);
  EXPECT_EQ(rig.dp.last_config_id, "__te_obj_preview__") << "the owner reads its own ephemeral recipe by id";
  ASSERT_EQ(rig.dp.config_calls, 3);

  TransformEditorPreviewTestPeer::pollSeries(rig.editor, store, kValueOutput, "value");
  TransformEditorPreviewTestPeer::pollSeries(rig.editor, store, kValueOutput, "value");
  EXPECT_EQ(rig.dp.config_calls, 3) << "complete: nothing is asked again";
  EXPECT_EQ(plottedPoints(rig), 8);
}

TEST(TransformEditorSeries, NumberOutputsPlotTheSeriesTheHostNames) {
  Rig rig;
  numberRecipe(rig);
  // The host returns the bare output name and names the topic of the series in the recipe's config.
  rig.dp.config_series = {{"owner/~preview/1/x", 4, 0, "", true}};
  PJ::testing::ToolboxTestStore store;
  store.addTopic("owner/~preview/1/x")
      .addField("owner/~preview/1/x", "value", {0, 1000000000, 2000000000, 3000000000}, {1, 2, 3, 4});
  TransformEditorPreviewTestPeer::reinstall(rig.editor);
  TransformEditorPreviewTestPeer::pollSeries(rig.editor, store, kValueOutput, "value");
  EXPECT_EQ(plottedPoints(rig), 4);
}

TEST(TransformEditorSeries, ARowCountThatDidNotMoveIsNotReadAgain) {
  Rig rig;
  numberRecipe(rig);
  rig.dp.config_series = {{"value", 4, 0, "", false}, {"value", 4, 0, "", false}, {"value", 6, 0, "", false}};
  PJ::testing::ToolboxTestStore store;
  store.addTopic("value").addField("value", "value", {0, 1000000000, 2000000000, 3000000000}, {1, 2, 3, 4});
  TransformEditorPreviewTestPeer::reinstall(rig.editor);
  TransformEditorPreviewTestPeer::pollSeries(rig.editor, store, kValueOutput, "value");
  ASSERT_EQ(plottedPoints(rig), 4);
  // The store grows behind the editor's back: with the host's row count unchanged there is nothing new to read.
  store.extendField("value", {4000000000, 5000000000}, {5, 6});
  TransformEditorPreviewTestPeer::pollSeries(rig.editor, store, kValueOutput, "value");
  EXPECT_EQ(plottedPoints(rig), 4);
  TransformEditorPreviewTestPeer::pollSeries(rig.editor, store, kValueOutput, "value");
  EXPECT_EQ(plottedPoints(rig), 6) << "the row count moved: read again";
}

TEST(TransformEditorSeries, WhilePendingThePreviousCurveStaysAndTheStatusSaysComputing) {
  Rig rig;
  numberRecipe(rig);
  rig.dp.config_series = {{"value", 3, 0, "", true}};
  PJ::testing::ToolboxTestStore first;
  first.addTopic("value").addField("value", "value", {0, 1000000000, 2000000000}, {1, 2, 3});
  TransformEditorPreviewTestPeer::reinstall(rig.editor);
  TransformEditorPreviewTestPeer::pollSeries(rig.editor, first, kValueOutput, "value");
  ASSERT_EQ(plottedPoints(rig), 3);

  // An edit re-installs the recipe: the host restarts the series, so the topic is empty for a while.
  PJ::testing::ToolboxTestStore restarted;
  restarted.addTopic("value").addField("value", "value", {}, {});
  rig.dp.config_series = {{"value", 0, 0, "", false}};
  rig.dp.config_series_served = 0;
  TransformEditorPreviewTestPeer::reinstall(rig.editor);
  TransformEditorPreviewTestPeer::pollSeries(rig.editor, restarted, kValueOutput, "value");
  EXPECT_EQ(plottedPoints(rig), 3) << "the previous curve stays";
  EXPECT_NE(statusOf(rig).find("computing the series…"), std::string::npos) << statusOf(rig);
  EXPECT_EQ(statusOf(rig).find("newer host"), std::string::npos);
  EXPECT_EQ(rig.widgets()["framePlotPreview"]["chart_placeholder"], "") << "the curve is not covered by a note";

  // The same wait for outputs that are not the ones plotted: that curve is of no use any more.
  rig.dp.config_series_served = 0;
  TransformEditorPreviewTestPeer::reinstall(rig.editor);
  TransformEditorPreviewTestPeer::pollSeries(rig.editor, restarted, {{"other", "number"}}, "value");
  EXPECT_EQ(plottedPoints(rig), -1) << "different names: cleared";

  // Rows arrive: the new curve replaces it.
  PJ::testing::ToolboxTestStore arrived;
  arrived.addTopic("value").addField("value", "value", {0, 1000000000}, {7, 8});
  rig.dp.config_series = {{"value", 2, 0, "", true}};
  rig.dp.config_series_served = 0;
  TransformEditorPreviewTestPeer::reinstall(rig.editor);
  TransformEditorPreviewTestPeer::pollSeries(rig.editor, arrived, kValueOutput, "value");
  EXPECT_EQ(plottedPoints(rig), 2);
  EXPECT_EQ(statusOf(rig).find("computing"), std::string::npos) << statusOf(rig);
}

TEST(TransformEditorSeries, TheHostsFirstSeriesErrorIsOnTheStatusLine) {
  Rig rig;
  numberRecipe(rig);
  const int body_line = scriptLineOf(TransformEditorPreviewTestPeer::script(rig.editor), "return cloud:count()");
  ASSERT_GT(body_line, 1);
  rig.dp.config_series = {
      {"value", 0, 5, "script:" + std::to_string(body_line) + ": attempt to index nil with 'count'", true}};
  PJ::testing::ToolboxTestStore store;
  store.addTopic("value").addField("value", "value", {}, {});
  TransformEditorPreviewTestPeer::reinstall(rig.editor);
  TransformEditorPreviewTestPeer::pollSeries(rig.editor, store, kValueOutput, "value");
  EXPECT_NE(statusOf(rig).find("series error: line 1: attempt to index nil with 'count'"), std::string::npos)
      << statusOf(rig) << " (the chunk line is the user's line)";
}

TEST(TransformEditorTrial, ACursorBeforeTheFirstEntryRunsThereAndSaysSoInDisplaySeconds) {
  Rig rig;
  rig.playback.display_offset_ns = 1000000000000;  // display 0 s is raw 1000 s
  rig.playback.state.current_time_s = 3.0;
  rig.catalog.addObjectTopic("/late", "kPointCloud", 5, 1008000000000, 1009000000000);
  rig.dp.first_sample_ns = 1008000000000;  // the host cannot run an input before its first entry
  rig.dp.first_sample_input = "/late";
  rig.load(onDemandConfig("my_filter", "{}", false, "/late"));
  rig.refresh();
  ASSERT_EQ(rig.dp.submit_calls, 1) << "straight at the first entry: no run at the cursor";
  EXPECT_EQ(rig.dp.submits[0].instant_ns, 1008000000000);
  const std::string status = TransformEditorPreviewTestPeer::status(rig.editor);
  EXPECT_NE(
      status.find("No sample of /late at the cursor (3.000 s): move the timeline to preview. Outputs: "),
      std::string::npos)
      << status;
  EXPECT_EQ(status.find("t="), std::string::npos) << status;
  EXPECT_EQ(status.find("1003"), std::string::npos) << "no raw ns: " << status;
  EXPECT_EQ(status.find("missing input"), std::string::npos) << status;
  EXPECT_EQ(rig.dialog().canCreateReason(), "") << "the outputs are known: Create stays enabled";
  EXPECT_EQ(rig.widgets()["pushButtonCreate"]["enabled"], true);
  const std::string overlay = rig.widgets()["framePlotPreview"]["chart_placeholder"].dump();
  EXPECT_EQ(overlay.find("missing input"), std::string::npos) << overlay;
}

TEST(TransformEditorTrial, TheFirstEntryIsTheLatestFirstEntryOfTheInputs) {
  Rig rig;
  rig.catalog.addObjectTopic("/early", "kPointCloud", 5, 1000000000, 9000000000);
  rig.catalog.addObjectTopic("/late", "kPointCloud", 5, 4000000000, 9000000000);
  rig.playback.state.current_time_s = 2.0;
  rig.dp.first_sample_ns = 4000000000;
  rig.dp.first_sample_input = "/late";
  rig.refresh();
  rig.dialog().onItemsDropped("tableSources", {"/early", "/late"});
  rig.dialog().onCodeChanged("functionText", "return { count = 1 }");
  rig.refresh();
  ASSERT_GE(rig.dp.submit_calls, 1);
  EXPECT_EQ(rig.dp.submits.back().instant_ns, 4000000000) << "the instant at which every input has a sample";
  const std::string status = TransformEditorPreviewTestPeer::status(rig.editor);
  EXPECT_NE(status.find("No sample of /late at the cursor (2.000 s)"), std::string::npos) << status;
}

TEST(TransformEditorTrial, TheValidationErrorSurvivesTheTickThatSubmitsAgain) {
  Rig rig;
  rig.dp.canned_report_json = R"({"error":"boom"})";
  rig.dp.terminal_state = PJ_EVALUATION_STATE_FAILED;
  rig.load(onDemandConfig("my_filter"));
  rig.refresh();
  auto overlay = [&] { return rig.widgets()["framePlotPreview"]["chart_placeholder"].dump(); };
  ASSERT_NE(overlay().find("boom"), std::string::npos) << overlay();
  // The next trial is submitted and stays pending for a while: the verdict on screen is the last one.
  rig.dp.pending_polls = 100;
  TransformEditorPreviewTestPeer::releaseTrialTimer(rig.editor);
  TransformEditorPreviewTestPeer::tick(rig.editor);
  ASSERT_TRUE(TransformEditorPreviewTestPeer::pending(rig.editor));
  EXPECT_NE(overlay().find("boom"), std::string::npos) << "tick 1 (the submit): " << overlay();
  TransformEditorPreviewTestPeer::tick(rig.editor);
  EXPECT_NE(overlay().find("boom"), std::string::npos) << "tick 2 (still pending): " << overlay();
  // The next verdict replaces it.
  rig.dp.pending_polls = 0;
  rig.dp.canned_report_json = kTrialReport;
  rig.dp.terminal_state = PJ_EVALUATION_STATE_COMPLETED;
  TransformEditorPreviewTestPeer::expire(rig.editor);
  TransformEditorPreviewTestPeer::tick(rig.editor);
  rig.refresh();
  EXPECT_EQ(overlay().find("boom"), std::string::npos) << overlay();
}

TEST(TransformEditorTrial, AnErrorInTheUsersCodeNamesTheUsersLineAndTheInputs) {
  Rig rig;
  rig.catalog.addObjectTopic("/lidar_top", "kPointCloud", 5, 0, 5000000000);
  rig.dp.terminal_state = PJ_EVALUATION_STATE_FAILED;
  rig.dp.canned_report_json = R"({"error":"x"})";
  rig.refresh();
  rig.dialog().onItemsDropped("tableSources", {"/lidar_top"});
  rig.dialog().onCodeChanged("functionText", "return cloud.count");
  rig.refresh();
  // The host reports the line of the chunk; the chunk's directive and bindings come before the user's code.
  const std::string script = TransformEditorPreviewTestPeer::script(rig.editor);
  const int body_line = scriptLineOf(script, "return cloud.count");
  ASSERT_GT(body_line, 1);
  rig.dp.canned_report_json =
      R"({"error":"script:)" + std::to_string(body_line) + R"(: attempt to index nil with 'count'"})";
  rig.refresh();
  const std::string reason = rig.dialog().canCreateReason();
  EXPECT_EQ(reason, "line 1: attempt to index nil with 'count' " + std::string(kMiddleDot) + " inputs are: lidar_top");
  EXPECT_EQ(reason.find("script:"), std::string::npos) << reason;
  EXPECT_EQ(script.rfind("-- pj-script: luau\n", 0), 0u) << "the directive stays on line 1";

  // A second line of the body is the second line of the user's code.
  rig.dialog().onCodeChanged("functionText", "local n = 1\nreturn cloud.count");
  rig.refresh();
  const int second = scriptLineOf(TransformEditorPreviewTestPeer::script(rig.editor), "return cloud.count");
  rig.dp.canned_report_json =
      R"({"error":"script:)" + std::to_string(second) + R"(: attempt to index nil with 'count'"})";
  rig.refresh();
  EXPECT_EQ(rig.dialog().canCreateReason().rfind("line 2: attempt to index nil", 0), 0u);
}

TEST(TransformEditorTrial, APythonErrorIsRemappedToo) {
  Rig rig;
  rig.refresh();
  rig.dialog().onItemsDropped("tableSources", {"/cloud"});
  rig.dialog().onCodeChanged("functionText", "return {'count': cloud.count()}");
  rig.dialog().onToggled("pythonButton", true);
  rig.dp.terminal_state = PJ_EVALUATION_STATE_FAILED;
  rig.dp.canned_report_json = R"({"error":"x"})";
  rig.refresh();
  const int line =
      scriptLineOf(TransformEditorPreviewTestPeer::script(rig.editor), "    return {'count': cloud.count()}");
  ASSERT_GT(line, 2);
  rig.dp.canned_report_json = R"j({"error":"Python error: NameError: name 'cloudd' is not defined <string>()j" +
                              std::to_string(line) + R"j()"})j";
  rig.refresh();
  EXPECT_EQ(
      rig.dialog().canCreateReason(),
      "Python error: NameError: name 'cloudd' is not defined line 1 " + std::string(kMiddleDot) + " inputs are: cloud");
}

TEST(TransformEditorTrial, ASeriesFunctionErrorIsRemappedToTheUsersLine) {
  Rig rig;
  rig.dp.fail_validate = true;
  rig.refresh();
  rig.dialog().onItemsDropped("tableSources", {"a/x"});
  rig.dialog().onCodeChanged("functionText", "local y = value\nreturn yy");
  rig.refresh();
  // The host names the line of the generated chunk; the user's code starts after the wrapper.
  const int line = scriptLineOf(rig.dp.last_validate_script, "return yy");
  ASSERT_GT(line, 3);
  rig.dp.validate_error = "script:" + std::to_string(line) + ": unknown global 'yy'";
  rig.dialog().onCodeChanged("functionText", "local y = value\nreturn yy ");  // a new form revision: asked again
  rig.refresh();
  EXPECT_EQ(rig.dialog().canCreateReason(), "test: line 2: unknown global 'yy'");
}

// The editor turns the preview's zoom on every tick, also while the banner covers the plot; with a curve it
// sends the series and chart_auto_zoom. There is no Fit button.
TEST(TransformEditorChart, ThePreviewZoomsAndSendsTheSeriesWithAutoZoom) {
  {
    Rig empty;
    const auto widgets = empty.widgets();
    ASSERT_NE(widgets["framePlotPreview"]["chart_placeholder"], "") << "the banner covers the plot";
    EXPECT_EQ(widgets["framePlotPreview"]["chart_zoom_enabled"], true) << "the chart is built zoomable";
  }
  Rig rig;
  rig.dp.canned_report_json = kNumberReport;
  rig.newObjectRecipe("return cloud:count()");
  rig.dp.config_series = {{"value", 3, 0, "", true}};
  PJ::testing::ToolboxTestStore store;
  store.addTopic("value").addField("value", "value", {0, 1000000000, 2000000000}, {1, 2, 3});
  TransformEditorPreviewTestPeer::reinstall(rig.editor);
  TransformEditorPreviewTestPeer::pollSeries(rig.editor, store, {{"value", "number"}}, "value");
  ASSERT_EQ(plottedPoints(rig), 3);
  for (int tick = 0; tick < 3; ++tick) {
    const auto widgets = rig.widgets();
    EXPECT_EQ(widgets["framePlotPreview"]["chart_zoom_enabled"], true) << "tick " << tick;
    EXPECT_EQ(widgets["framePlotPreview"]["chart_auto_zoom"], true) << "tick " << tick;
    EXPECT_FALSE(widgets.contains("buttonFitPlot")) << "tick " << tick << ": the Fit button is gone";
  }
}

TEST(TransformEditorVars, ADoubleClickOnAnInputRowOpensThePromptWithTheCurrentVar) {
  Rig rig;
  rig.newObjectRecipe();
  const auto widgets = renameVar(rig, 0, "cloud", /*press_ok=*/false);
  ASSERT_TRUE(widgets.contains("__request_sub_dialog"));
  EXPECT_NE(std::string(widgets["__request_sub_dialog"]["ui"]).find("renameVarName"), std::string::npos);
  EXPECT_EQ(widgets["renameVarName"]["text"], "cloud");
  EXPECT_EQ(widgets["renameVarLabel"]["label"], "Variable name for /cloud:");
  EXPECT_EQ(widgets["renameVarNote"]["label"], "");
}

TEST(TransformEditorVars, RenamingSetsTheVarWithoutTouchingTheScriptAndItIsSaved) {
  Rig rig;
  rig.newObjectRecipe("return { cropped = cloud, count = 1 }");
  const std::string body = rig.dialog().functionBody();
  const std::string globals = rig.dialog().globalCode();
  renameVar(rig, 0, "lidar");
  EXPECT_EQ(rig.dialog().variableNames(), std::vector<std::string>{"lidar"});
  EXPECT_EQ(rig.dialog().functionBody(), body) << "the script is never edited by a rename";
  EXPECT_EQ(rig.dialog().globalCode(), globals);
  rig.refresh();
  EXPECT_NE(
      TransformEditorPreviewTestPeer::script(rig.editor).find("local lidar = inputs[\"/cloud\"]"), std::string::npos);
  EXPECT_EQ(rig.widgets()["tableSources"]["rows"][0][2], "lidar");
  EXPECT_EQ(nlohmann::json::parse(rig.dialog().saveConfig()).at("vars"), nlohmann::json::array({"lidar"}));

  Rig other;
  other.load(rig.dialog().saveConfig());
  other.refresh();
  EXPECT_EQ(other.dialog().variableNames(), std::vector<std::string>{"lidar"});
  EXPECT_EQ(other.dialog().functionBody(), body);
}

TEST(TransformEditorVars, ABadNameIsRefusedWithItsReasonAndThePromptReopens) {
  Rig rig;
  rig.catalog.addObjectTopic("/lidar_top", "kPointCloud", 1, 0, 1);
  rig.refresh();
  rig.dialog().onItemsDropped("tableSources", {"/lidar_top", "/cloud"});
  ASSERT_EQ(rig.dialog().variableNames(), (std::vector<std::string>{"lidar_top", "cloud"}));
  struct Case {
    std::string name;
    std::string reason;
  };
  for (const Case& bad :
       {Case{"end", "reserved"}, Case{"inputs", "reserved"}, Case{"2x", "not a valid name"},
        Case{"a-b", "not a valid name"}, Case{"cloud", "already the name of another input"}}) {
    renameVar(rig, 0, bad.name);
    const auto widgets = rig.widgets();
    ASSERT_TRUE(widgets.contains("__request_sub_dialog")) << bad.name << ": the prompt reopens";
    EXPECT_NE(std::string(widgets["renameVarNote"]["label"]).find(bad.reason), std::string::npos)
        << bad.name << ": " << widgets["renameVarNote"]["label"];
    EXPECT_EQ(widgets["renameVarName"]["text"], bad.name) << "what was typed stays to be fixed";
    EXPECT_EQ(rig.dialog().variableNames()[0], "lidar_top") << bad.name << " changed nothing";
  }
  // A valid one on the reopened prompt is accepted.
  rig.dialog().onTextChanged("renameVarName", "crop");
  rig.dialog().onClicked("subDialogAccepted");
  EXPECT_EQ(rig.dialog().variableNames(), (std::vector<std::string>{"crop", "cloud"}));
}

TEST(TransformEditorVars, AnEmptyNameGivesBackTheDefaultAndTheOwnNameIsAccepted) {
  Rig rig;
  rig.refresh();
  rig.dialog().onItemsDropped("tableSources", {"/cloud"});
  renameVar(rig, 0, "crop");
  ASSERT_EQ(rig.dialog().variableNames(), std::vector<std::string>{"crop"});
  renameVar(rig, 0, "  ");
  EXPECT_EQ(rig.dialog().variableNames(), std::vector<std::string>{"cloud"}) << "the default of the row";
  EXPECT_EQ(nlohmann::json::parse(rig.dialog().saveConfig()).at("vars"), nlohmann::json::array({"cloud"}));
  renameVar(rig, 0, "cloud");  // the current name is not a clash with itself
  EXPECT_FALSE(rig.widgets().contains("__request_sub_dialog"));
  EXPECT_EQ(rig.dialog().variableNames(), std::vector<std::string>{"cloud"});
}

TEST(TransformEditorVars, OnlyOnDemandRecipesRenameAndABadRowIsIgnored) {
  Rig rig;
  rig.refresh();
  rig.dialog().onItemsDropped("tableSources", {"a/x", "b/y"});
  EXPECT_FALSE(rig.dialog().onItemDoubleClicked("tableSources", 0)) << "a series recipe keeps value and v1";
  EXPECT_FALSE(rig.widgets().contains("__request_sub_dialog"));
  Rig objects;
  objects.refresh();
  objects.dialog().onItemsDropped("tableSources", {"/cloud"});
  EXPECT_FALSE(objects.dialog().onItemDoubleClicked("tableSources", 5));
  EXPECT_FALSE(objects.dialog().onItemDoubleClicked("tableSources", -1));
  EXPECT_TRUE(objects.dialog().onItemDoubleClicked("tableSources", 0));
}

TEST(TransformEditorVars, AnAbandonedRenamePromptDoesNotHijackTheCreatePrompt) {
  Rig rig;
  rig.newObjectRecipe();
  rig.dialog().onItemDoubleClicked("tableSources", 0);
  (void)rig.widgets();
  // Cancel is not reported to the plugin: opening the Create prompt afterwards must not be taken for a rename.
  rig.dialog().onClicked("pushButtonCreate");
  (void)rig.widgets();
  rig.dialog().onTextChanged("createRecipeName", "made");
  rig.dialog().onClicked("subDialogAccepted");
  TransformEditorPreviewTestPeer::deliver(rig.editor);
  ASSERT_EQ(rig.dp.persistent_creates, 1);
  EXPECT_EQ(rig.dp.created[0].id, "made");
  EXPECT_EQ(rig.dialog().variableNames(), std::vector<std::string>{"cloud"});
}

namespace {

// FakeCatalogHost's catalog plus read_series_arrow: each field answers the rows given for it, as numbers or as text.
// Add one field per topic, in order: FakeCatalogHost numbers the fields 1, 2, ... in topic order, and a field id
// picks its column here. The Arrow structs a read hands out point into this host, which outlives every read.
class SeriesCatalogHost : public FakeCatalogHost {
 public:
  SeriesCatalogHost& numbers(
      const std::string& topic, const std::string& field, std::vector<std::int64_t> ts, std::vector<double> values,
      const std::string& dataset = {}) {
    addTopic(topic, dataset).addField(topic, field);
    auto& c = *columns_.emplace_back(std::make_unique<Column>());
    c.ts = std::move(ts);
    c.numbers = std::move(values);
    return *this;
  }
  SeriesCatalogHost& texts(
      const std::string& topic, const std::string& field, std::vector<std::int64_t> ts,
      const std::vector<std::string>& values, const std::vector<bool>& nulls = {}) {
    addTopic(topic).addField(topic, field, PJ_PRIMITIVE_TYPE_STRING);
    auto& c = *columns_.emplace_back(std::make_unique<Column>());
    c.ts = std::move(ts);
    c.text = true;
    c.offsets.push_back(0);
    for (const std::string& value : values) {
      c.chars += value;
      c.offsets.push_back(static_cast<std::int32_t>(c.chars.size()));
    }
    if (!nulls.empty()) {
      c.validity.assign((values.size() + 7) / 8, 0);
      for (std::size_t i = 0; i < values.size(); ++i) {
        if (i >= nulls.size() || !nulls[i]) {
          c.validity[i / 8] |= static_cast<std::uint8_t>(1u << (i % 8));
        }
      }
    }
    return *this;
  }
  PJ_toolbox_host_t makeHost() {
    const PJ_toolbox_host_t host = FakeCatalogHost::makeHost();
    vtable_ = *host.vtable;
    vtable_.read_series_arrow = &tRead;
    return PJ_toolbox_host_t{host.ctx, &vtable_};
  }

 private:
  struct Column {
    std::vector<std::int64_t> ts;
    std::vector<double> numbers;
    bool text = false;
    std::vector<std::int32_t> offsets;
    std::string chars;
    std::vector<std::uint8_t> validity;  // empty: every row valid
    ArrowSchema ts_schema{};
    ArrowSchema value_schema{};
    std::array<ArrowSchema*, 2> schema_children{};
    ArrowArray ts_array{};
    ArrowArray value_array{};
    std::array<ArrowArray*, 2> array_children{};
    std::array<const void*, 2> ts_buffers{};
    std::array<const void*, 3> value_buffers{};
    std::array<const void*, 1> struct_buffers{};
  };

  static void noRelease(ArrowSchema* schema) {
    schema->release = nullptr;
  }
  static void noRelease(ArrowArray* array) {
    array->release = nullptr;
  }

  static bool tRead(
      void* ctx, PJ_field_handle_t field, ArrowSchema* out_schema, ArrowArray* out_array, PJ_error_t*) noexcept {
    auto* self = static_cast<SeriesCatalogHost*>(static_cast<FakeCatalogHost*>(ctx));
    if (field.id == 0 || field.id > self->columns_.size()) {
      return false;
    }
    Column& c = *self->columns_[field.id - 1];
    const auto rows = static_cast<std::int64_t>(c.ts.size());
    c.ts_schema = ArrowSchema{};
    c.ts_schema.format = "l";
    c.ts_schema.release = &noRelease;
    c.value_schema = ArrowSchema{};
    c.value_schema.format = c.text ? "u" : "g";
    c.value_schema.release = &noRelease;
    c.schema_children = {&c.ts_schema, &c.value_schema};
    *out_schema = ArrowSchema{};
    out_schema->format = "+s";
    out_schema->n_children = 2;
    out_schema->children = c.schema_children.data();
    out_schema->release = &noRelease;

    c.ts_buffers = {nullptr, c.ts.data()};
    c.ts_array = ArrowArray{};
    c.ts_array.length = rows;
    c.ts_array.n_buffers = 2;
    c.ts_array.buffers = c.ts_buffers.data();
    c.ts_array.release = &noRelease;
    c.value_buffers = {
        c.validity.empty() ? nullptr : c.validity.data(),
        c.text ? static_cast<const void*>(c.offsets.data()) : c.numbers.data(), c.chars.data()};
    c.value_array = ArrowArray{};
    c.value_array.length = rows;
    c.value_array.n_buffers = c.text ? 3 : 2;
    c.value_array.buffers = c.value_buffers.data();
    c.value_array.release = &noRelease;
    c.array_children = {&c.ts_array, &c.value_array};
    *out_array = ArrowArray{};
    out_array->length = rows;
    out_array->n_buffers = 1;
    out_array->buffers = c.struct_buffers.data();
    out_array->n_children = 2;
    out_array->children = c.array_children.data();
    out_array->release = &noRelease;
    return true;
  }

  std::vector<std::unique_ptr<Column>> columns_;
  PJ_toolbox_host_vtable_t vtable_{};
};

// A series recipe on `a/x` whose body returns labels.
void labelRecipe(Rig& rig) {
  rig.refresh();
  rig.dialog().onItemsDropped("tableSources", {"a/x"});
  rig.dialog().onCodeChanged("functionText", "return value > 0 and \"walking\" or \"standing\"");
}

}  // namespace

TEST(TransformEditorTextOutput, TheCheckboxDeclaresAStringOutputInThePreviewAndTheCreatedTransform) {
  Rig rig;
  labelRecipe(rig);
  auto widgets = rig.widgets();
  EXPECT_TRUE(widgets["textOutputCheck"]["visible"].get<bool>());
  EXPECT_FALSE(widgets["textOutputCheck"]["checked"].get<bool>()) << "numbers unless asked";
  rig.refresh();
  EXPECT_NE(rig.dp.last_script.find("output = \"double\""), std::string::npos) << rig.dp.last_script;

  EXPECT_TRUE(rig.dialog().onToggled("textOutputCheck", true));
  rig.refresh();
  EXPECT_NE(rig.dp.last_script.find("output = \"string\""), std::string::npos) << "the preview runs it as text";
  EXPECT_NE(rig.dp.last_validate_script.find("output = \"string\""), std::string::npos) << "and checks it as text";
  EXPECT_TRUE(rig.widgets()["textOutputCheck"]["checked"].get<bool>());

  rig.dialog().onClicked("pushButtonCreate");
  EXPECT_EQ(rig.widgets()["createRecipeSummary"]["label"], "text series `result`; computed per sample");
  rig.createNamed("gait");
  ASSERT_EQ(rig.dp.created.size(), 1u);
  EXPECT_EQ(rig.dp.created[0].kind, "transform");
  EXPECT_NE(rig.dp.created[0].script.find("output = \"string\""), std::string::npos) << rig.dp.created[0].script;
  EXPECT_EQ(nlohmann::json::parse(rig.dialog().saveConfig()).value("text_output", false), true);
}

TEST(TransformEditorTextOutput, AReopenedSeriesKeepsItsOutputTypeAndCannotSwitchIt) {
  Rig rig;
  rig.load(R"({"output_name":"gait","function_body":"return \"walking\"","sources":["a/x"],"text_output":true})");
  auto widgets = rig.widgets();
  EXPECT_TRUE(widgets["textOutputCheck"]["checked"].get<bool>());
  EXPECT_FALSE(widgets["textOutputCheck"]["enabled"].get<bool>()) << "the host refuses an edit that switches it";
  TransformEditorPreviewTestPeer::save(rig.editor);
  ASSERT_EQ(rig.dp.created.size(), 1u);
  EXPECT_NE(rig.dp.created[0].script.find("output = \"string\""), std::string::npos);

  Rig numbers;
  numbers.load(R"({"output_name":"dbl","function_body":"return value*2","sources":["a/x"]})");
  EXPECT_FALSE(numbers.widgets()["textOutputCheck"]["checked"].get<bool>()) << "absent = numbers";
  EXPECT_FALSE(nlohmann::json::parse(numbers.dialog().saveConfig()).contains("text_output")) << "the shape is kept";
  TransformEditorPreviewTestPeer::save(numbers.editor);
  ASSERT_EQ(numbers.dp.created.size(), 1u);
  EXPECT_NE(numbers.dp.created[0].script.find("output = \"double\""), std::string::npos);
}

TEST(TransformEditorTextOutput, ObjectRecipesInferTheirOutputsAndOfferNoTextChoice) {
  Rig rig;
  rig.dialog().onToggled("textOutputCheck", true);
  rig.newObjectRecipe();
  EXPECT_FALSE(rig.widgets()["textOutputCheck"]["visible"].get<bool>());
  EXPECT_FALSE(nlohmann::json::parse(rig.dialog().saveConfig()).contains("text_output"));
}

TEST(TransformEditorTextOutput, ThePreviewPlotsTheLabelsAsStatesAndNamesThemOnTheStatusLine) {
  Rig rig;
  SeriesCatalogHost host;
  host.numbers("a", "x", {0, 1000000000, 2000000000, 3000000000}, {1.0, -1.0, -2.0, 3.0})
      .texts(
          "__te_preview___0", "value", {0, 1000000000, 2000000000, 3000000000},
          {"walking", "standing", "standing", "walking"});
  TransformEditorPreviewTestPeer::bindHost(rig.editor, host.makeHost());
  labelRecipe(rig);
  rig.dialog().onToggled("textOutputCheck", true);
  rig.refresh();

  const auto widgets = rig.widgets();
  EXPECT_EQ(widgets["framePlotPreview"]["chart_placeholder"], "") << "a text result is a result, not a missing one";
  const auto series = widgets["framePlotPreview"]["chart_series"];
  ASSERT_EQ(series.size(), 2u) << series.dump();
  std::vector<double> states;
  for (const auto& point : series[1]["points"]) {
    states.push_back(point[1].get<double>());
  }
  EXPECT_EQ(states, (std::vector<double>{0, 1, 1, 0})) << "each label is its index in order of appearance";
  const std::string status = statusOf(rig);
  EXPECT_NE(status.find("0 = walking"), std::string::npos) << status;
  EXPECT_NE(status.find("1 = standing"), std::string::npos) << status;
}

TEST(TransformEditorTextOutput, ThePreviewSkipsANullLabel) {
  Rig rig;
  SeriesCatalogHost host;
  host.numbers("a", "x", {0, 1000000000, 2000000000}, {1.0, 0.0, -1.0})
      .texts(
          "__te_preview___0", "value", {0, 1000000000, 2000000000}, {"walking", "", "standing"}, {false, true, false});
  TransformEditorPreviewTestPeer::bindHost(rig.editor, host.makeHost());
  labelRecipe(rig);
  rig.dialog().onToggled("textOutputCheck", true);
  rig.refresh();

  const auto series = rig.widgets()["framePlotPreview"]["chart_series"];
  ASSERT_EQ(series.size(), 2u) << series.dump();
  std::vector<double> states;
  for (const auto& point : series[1]["points"]) {
    states.push_back(point[1].get<double>());
  }
  EXPECT_EQ(states, (std::vector<double>{0, 1})) << "a null row is no label and no point";
  const std::string status = statusOf(rig);
  EXPECT_NE(status.find("1 = standing"), std::string::npos) << status;
  EXPECT_EQ(status.find("= ,"), std::string::npos) << "the null is not an empty label: " << status;
}

TEST(TransformEditorTextOutput, NoOutputFromATextFunctionSaysItMustReturnStrings) {
  Rig rig;
  SeriesCatalogHost host;
  host.numbers("a", "x", {0, 1000000000}, {1.0, -1.0});
  TransformEditorPreviewTestPeer::bindHost(rig.editor, host.makeHost());
  labelRecipe(rig);
  rig.dialog().onToggled("textOutputCheck", true);
  rig.refresh();
  const std::string placeholder = rig.widgets()["framePlotPreview"]["chart_placeholder"];
  EXPECT_NE(placeholder.find("1 string per point"), std::string::npos) << placeholder;

  rig.dialog().onToggled("textOutputCheck", false);
  rig.refresh();
  const std::string numbers = rig.widgets()["framePlotPreview"]["chart_placeholder"];
  EXPECT_NE(numbers.find("Text output"), std::string::npos) << "a label needs the text choice: " << numbers;
}

TEST(TransformEditorTextOutput, AHostWithoutTextOutputsIsNamedNotTheFunction) {
  Rig rig;
  SeriesCatalogHost host;
  // A PlotJuggler without text outputs runs the class as numbers: the output is a number column with no rows.
  host.numbers("a", "x", {0, 1000000000}, {1.0, -1.0}).numbers("__te_preview___0", "value", {}, {});
  TransformEditorPreviewTestPeer::bindHost(rig.editor, host.makeHost());
  labelRecipe(rig);
  rig.dialog().onToggled("textOutputCheck", true);
  rig.refresh();
  const std::string placeholder = rig.widgets()["framePlotPreview"]["chart_placeholder"];
  EXPECT_NE(placeholder.find("cannot run text outputs"), std::string::npos) << placeholder;
}

TEST(TransformEditorTextOutput, ModifyNeitherSwitchesTheKindNorSuggestsIt) {
  Rig rig;
  SeriesCatalogHost host;
  host.numbers("a", "x", {0, 1000000000}, {1.0, -1.0});
  TransformEditorPreviewTestPeer::bindHost(rig.editor, host.makeHost());
  rig.load(R"({"output_name":"dbl","function_body":"return valu","sources":["a/x"]})");
  rig.refresh();
  const std::string placeholder = rig.widgets()["framePlotPreview"]["chart_placeholder"];
  EXPECT_NE(placeholder.find("produced no output"), std::string::npos) << placeholder;
  EXPECT_EQ(placeholder.find("Text output"), std::string::npos) << "the check is locked in Modify: " << placeholder;

  Rig text;
  text.load(R"({"output_name":"gait","function_body":"return \"walking\"","sources":["a/x"],"text_output":true})");
  EXPECT_TRUE(text.dialog().onToggled("textOutputCheck", false));
  EXPECT_TRUE(text.widgets()["textOutputCheck"]["checked"].get<bool>()) << "a toggle that reaches a locked check";
  TransformEditorPreviewTestPeer::save(text.editor);
  ASSERT_EQ(text.dp.created.size(), 1u);
  EXPECT_NE(text.dp.created[0].script.find("output = \"string\""), std::string::npos);
}

TEST(TransformEditorTextOutput, ALibraryFunctionKeepsItsTextOutput) {
  const auto dir = std::filesystem::temp_directory_path() / "te_snippets_text_test";
  std::filesystem::create_directories(dir);
  const auto path = dir / "snippets.json";
  Snippet labels;
  labels.name = "gait";
  labels.function_body = "return \"walking\"";
  labels.text_output = true;
  Snippet numbers;
  numbers.name = "twice";
  numbers.function_body = "return value*2";
  ASSERT_TRUE(saveSnippetsToPath({labels, numbers}, path));
  const auto loaded = loadSnippetsFromPath(path);
  ASSERT_TRUE(loaded);
  ASSERT_EQ(loaded->size(), 2u);
  EXPECT_TRUE((*loaded)[0].text_output);
  EXPECT_FALSE((*loaded)[1].text_output);
  std::filesystem::remove_all(dir);

  Rig rig;
  rig.dialog().setSnippets(*loaded);
  rig.dialog().loadSnippetsIntoEditor({"gait"});
  EXPECT_TRUE(rig.widgets()["textOutputCheck"]["checked"].get<bool>());
  EXPECT_TRUE(rig.dialog().currentAsSnippet("again").text_output) << "saved back, it stays a text function";
  rig.dialog().loadSnippetsIntoEditor({"twice"});
  EXPECT_FALSE(rig.widgets()["textOutputCheck"]["checked"].get<bool>());
}

namespace {

// A script the generator did not write: the view shows it whole and does not offer to save it.
constexpr const char* kUnrecognisedScript = "-- pj-script: luau\nreturn agent_class\n";

std::string generatedScript() {
  return derived_recipes::buildTransformScript("speed", "speed", "local k = 2", "return value * k + v1", 1).script;
}

std::string viewConfig(
    const std::string& kind, const std::string& language, const std::string& params,
    const std::string& script = kUnrecognisedScript,
    const nlohmann::json& inputs = nlohmann::json::array({"/odom/x", "/odom/y"})) {
  return nlohmann::json{{"view",
                         {{"owner", "AI agent (agent-claude-code)"},
                          {"name", "speed"},
                          {"kind", kind},
                          {"language", language},
                          {"script", script},
                          {"inputs", inputs},
                          {"outputs", {"speed"}},
                          {"params", params}}}}
      .dump();
}

}  // namespace

TEST(TransformEditorView, ShowsTheScriptAndInputsReadOnlyWithTheOwner) {
  Rig rig;
  rig.load(viewConfig("transform", "luau", "{}"));
  rig.refresh();
  const auto widgets = rig.widgets();
  EXPECT_EQ(widgets["functionText"]["code_content"], "-- pj-script: luau\nreturn agent_class\n");
  EXPECT_EQ(widgets["functionText"]["read_only"], true);
  EXPECT_EQ(widgets["globalVarsText"]["read_only"], true);
  EXPECT_EQ(widgets["paramsLineEdit"]["read_only"], true);
  ASSERT_EQ(widgets["tableSources"]["rows"].size(), 2u);
  EXPECT_EQ(widgets["tableSources"]["rows"][0][1], "/odom/x");
  EXPECT_EQ(widgets["tableSources"]["rows"][1][1], "/odom/y");
  EXPECT_EQ(widgets["tableSources"]["list_deletable"], false);
  EXPECT_EQ(widgets["tableSources"]["drop_target"], false);
  EXPECT_EQ(widgets["pushButtonCreate"]["visible"], false);
  EXPECT_EQ(widgets["pushButtonCreate"]["enabled"], false);
  for (const char* name :
       {"luaButton", "pythonButton", "pinCurrentTimeCheck", "buttonClearSources", "buttonLibraryBox",
        "buttonSaveCurrent", "buttonLoadFunctions", "buttonSaveFunctions", "tab_2"}) {
    EXPECT_EQ(widgets[name]["enabled"], false) << name;
  }
  const std::string status = widgets["statusLabel"]["label"];
  EXPECT_NE(status.find("Read-only"), std::string::npos) << status;
  EXPECT_NE(status.find("AI agent (agent-claude-code)"), std::string::npos) << status;
  EXPECT_EQ(rig.dp.create_calls, 0) << "a view runs no preview";
  EXPECT_EQ(rig.dp.submit_calls, 0);
  EXPECT_EQ(rig.dp.validate_calls, 0) << "and checks no script";
}

TEST(TransformEditorView, ATickReachesNeitherTheHostNorACreate) {
  for (const char* kind : {"transform", "on_demand"}) {
    Rig rig;
    TransformEditorPreviewTestPeer::wireTickCallbacks(rig.editor);
    rig.load(viewConfig(kind, "luau", "{}", generatedScript()));
    TransformEditorPreviewTestPeer::deliver(rig.editor);
    TransformEditorPreviewTestPeer::deliver(rig.editor);
    EXPECT_EQ(rig.dp.validate_calls, 0) << kind << ": the batch function is not the view's, nothing to check";
    EXPECT_EQ(rig.dp.create_calls, 0) << kind;
    EXPECT_EQ(rig.dp.submit_calls, 0) << kind;
    EXPECT_EQ(rig.dp.persistent_creates, 0) << kind;
  }
}

TEST(TransformEditorView, TheBatchFunctionIsStillCheckedOnceAnEditableFormReplacesTheView) {
  Rig rig;
  TransformEditorPreviewTestPeer::wireTickCallbacks(rig.editor);
  rig.load(viewConfig("transform", "luau", "{}", generatedScript()));
  TransformEditorPreviewTestPeer::deliver(rig.editor);
  ASSERT_EQ(rig.dp.validate_calls, 0);
  rig.load(onDemandConfig("f"));
  TransformEditorPreviewTestPeer::deliver(rig.editor);
  EXPECT_GT(rig.dp.validate_calls, 0) << "the view left the batch tab unchecked, not checked";
}

TEST(TransformEditorView, AnOnDemandViewShowsTheTypesOfItsInputsFromTheCatalog) {
  Rig rig;
  rig.load(viewConfig("on_demand", "luau", "{}", kUnrecognisedScript, nlohmann::json::array({"/cloud", "/odom/x"})));
  rig.refresh();
  const auto rows = rig.widgets()["tableSources"]["rows"];
  ASSERT_EQ(rows.size(), 2u);
  EXPECT_EQ(rows[0][3], "point cloud");
  EXPECT_EQ(rows[1][3], "number");
  EXPECT_EQ(rig.dp.create_calls, 0);
  EXPECT_EQ(rig.dp.submit_calls, 0);
  EXPECT_EQ(rig.dp.validate_calls, 0);
}

TEST(TransformEditorView, TheCreateReasonIsTheReadOnlyNoticeAndCreateReachesNothing) {
  Rig rig;
  rig.load(viewConfig("transform", "luau", "{}"));
  rig.refresh();
  EXPECT_EQ(
      rig.dialog().canCreateReason(), "Read-only: created by AI agent (agent-claude-code). It cannot be changed here.");
  TransformEditorPreviewTestPeer::saveAsIs(rig.editor);
  EXPECT_EQ(rig.dp.create_calls, 0);
  EXPECT_EQ(rig.dp.persistent_creates, 0);
  EXPECT_EQ(rig.dp.submit_calls, 0);
  EXPECT_EQ(rig.dp.create_v2_calls, 0);

  // A view without an owner names none.
  auto view = nlohmann::json::parse(viewConfig("transform", "luau", "{}"));
  view["view"].erase("owner");
  rig.load(view.dump());
  EXPECT_EQ(rig.dialog().canCreateReason(), "Read-only. It cannot be changed here.");
  EXPECT_EQ(TransformEditorPreviewTestPeer::status(rig.editor), "Read-only. It cannot be changed here.");
}

TEST(TransformEditorView, AnOwnOnDemandRecipeWhoseParamsHaveAViewKeyIsNotAView) {
  Rig rig;
  rig.load(
      R"({"view":{"zoom":2},"__editor":{"output_name":"r","kind":"on_demand","sources":["/cloud"],)"
      R"("function_body":"return {}"}})");
  EXPECT_FALSE(rig.dialog().viewOnly());
  EXPECT_EQ(rig.dialog().outputName(), "r");
  const auto widgets = rig.widgets();
  EXPECT_NE(widgets["functionText"]["read_only"], true);
  EXPECT_NE(widgets["pushButtonCreate"]["visible"], false);
  EXPECT_EQ(widgets["tableSources"]["rows"].size(), 1u);
  // The user's params stay the user's.
  EXPECT_EQ(widgets["paramsLineEdit"]["text"], R"({"view":{"zoom":2}})");
}

namespace {

// Points PJ::sdk::userDataDir() (where the function library is written) into a fresh temp dir for the scope, so a
// test that saves to the library never touches the developer's own.
class ScopedUserDataDir {
 public:
  ScopedUserDataDir() = default;
  ~ScopedUserDataDir() {
    std::error_code ec;
    std::filesystem::remove_all(dir_, ec);
  }
  ScopedUserDataDir(const ScopedUserDataDir&) = delete;
  ScopedUserDataDir& operator=(const ScopedUserDataDir&) = delete;

  const std::filesystem::path& dir() const {
    return dir_;
  }

 private:
  std::filesystem::path dir_ = makeTempDir("te_user_data_");
  ScopedEnv xdg_data_home_{"XDG_DATA_HOME", dir_};
  ScopedEnv home_{"HOME", dir_};
  ScopedEnv local_app_data_{"LOCALAPPDATA", dir_};
};

}  // namespace

TEST(TransformEditorView, ARecognisedFormulaShowsItsGlobalsAndBodySplitAndCanBeSaved) {
  Rig rig;
  rig.load(viewConfig("transform", "luau", "{}", generatedScript()));
  rig.refresh();
  const auto widgets = rig.widgets();
  EXPECT_EQ(widgets["globalVarsText"]["code_content"], "local k = 2");
  EXPECT_EQ(widgets["functionText"]["code_content"], "return value * k + v1");
  EXPECT_EQ(widgets["functionText"]["read_only"], true);
  EXPECT_EQ(widgets["globalVarsText"]["read_only"], true);
  EXPECT_EQ(widgets["buttonSaveCurrent"]["enabled"], true);
  for (const char* name : {"luaButton", "pythonButton", "buttonLibraryBox", "buttonLoadFunctions", "tab_2"}) {
    EXPECT_EQ(widgets[name]["enabled"], false) << name;
  }
  EXPECT_EQ(widgets["pushButtonCreate"]["visible"], false);
  EXPECT_EQ(rig.dp.validate_calls, 0);
}

TEST(TransformEditorView, ATextFormulaShowsTextOutputLockedOnAndSavesItToTheLibrary) {
  const ScopedUserDataDir user_data;
  Rig rig;
  rig.dialog().setSnippets({});
  rig.load(viewConfig(
      "transform", "luau", "{}",
      derived_recipes::buildTransformScript("gait", "gait", "", "return \"walking\"", 0, "luau", true).script));
  rig.refresh();
  auto widgets = rig.widgets();
  EXPECT_TRUE(widgets["textOutputCheck"]["checked"].get<bool>());
  EXPECT_FALSE(widgets["textOutputCheck"]["enabled"].get<bool>());
  rig.dialog().onToggled("textOutputCheck", false);
  EXPECT_TRUE(rig.widgets()["textOutputCheck"]["checked"].get<bool>()) << "a view takes no toggle";
  EXPECT_EQ(rig.dialog().currentAsSnippet("gait_template").text_output, true);

  rig.load(viewConfig("transform", "luau", "{}", generatedScript()));
  rig.refresh();
  EXPECT_FALSE(rig.widgets()["textOutputCheck"]["checked"].get<bool>()) << "a number formula after a text one";
  EXPECT_EQ(rig.dp.validate_calls, 0);
}

TEST(TransformEditorView, AnUnrecognisedScriptCannotBeSaved) {
  Rig rig;
  rig.load(viewConfig("transform", "luau", "{}"));
  rig.refresh();
  EXPECT_EQ(rig.widgets()["buttonSaveCurrent"]["enabled"], false);
  rig.dialog().onClicked("buttonSaveCurrent");
  EXPECT_FALSE(rig.widgets().contains("__request_sub_dialog")) << "no name prompt";
  EXPECT_EQ(rig.dp.validate_calls, 0);
}

TEST(TransformEditorView, SavingAViewToTheLibraryAddsTheTemplateAndCreatesNothing) {
  const ScopedUserDataDir user_data;
  ASSERT_EQ(snippetLibraryPath().string().rfind(user_data.dir().string(), 0), 0u)
      << "the library path was not redirected";
  Rig rig;
  rig.dialog().setSnippets({});
  rig.load(viewConfig("transform", "luau", "{}", generatedScript()));
  rig.refresh();

  rig.dialog().onClicked("buttonSaveCurrent");
  auto widgets = rig.widgets();
  ASSERT_TRUE(widgets.contains("__request_sub_dialog")) << "the name prompt";
  EXPECT_EQ(widgets["saveFunctionName"]["text"], "speed") << "the prompt starts with the series name";
  rig.dialog().onTextChanged("saveFunctionName", "speed_template");
  rig.dialog().onClicked("subDialogAccepted");

  ASSERT_TRUE(rig.dialog().snippetExists("speed_template"));
  const Snippet saved = rig.dialog().currentAsSnippet("speed_template");
  EXPECT_EQ(saved.kind, "series");
  EXPECT_EQ(saved.global_code, "local k = 2");
  EXPECT_EQ(saved.function_body, "return value * k + v1");
  EXPECT_EQ(saved.language, "luau");
  const auto on_disk = loadSnippetsFromPath(snippetLibraryPath());
  ASSERT_TRUE(on_disk.has_value());
  ASSERT_EQ(on_disk->size(), 1u);
  EXPECT_EQ((*on_disk)[0].name, "speed_template");
  EXPECT_EQ((*on_disk)[0].function_body, "return value * k + v1");

  // The same name again asks before it overwrites, and the view is still a view. The library holds another body
  // under that name by now: only a rewrite puts the view's back.
  Snippet stale = saved;
  stale.function_body = "return 0";
  ASSERT_TRUE(saveSnippetsToPath({stale}, snippetLibraryPath()));
  rig.dialog().setSnippets({stale});
  rig.dialog().onClicked("buttonSaveCurrent");
  (void)rig.widgets();
  rig.dialog().onTextChanged("saveFunctionName", "speed_template");
  rig.dialog().onClicked("subDialogAccepted");
  EXPECT_TRUE(rig.widgets().contains("__request_sub_dialog")) << "the overwrite warning";
  EXPECT_EQ(loadSnippetsFromPath(snippetLibraryPath()).value().at(0).function_body, "return 0")
      << "nothing is written before the overwrite is confirmed";
  rig.dialog().onClicked("subDialogAccepted");
  const auto rewritten = loadSnippetsFromPath(snippetLibraryPath());
  ASSERT_TRUE(rewritten.has_value());
  ASSERT_EQ(rewritten->size(), 1u);
  EXPECT_EQ((*rewritten)[0].name, "speed_template");
  EXPECT_EQ((*rewritten)[0].function_body, "return value * k + v1") << "the entry on disk was rewritten";
  EXPECT_EQ((*rewritten)[0].global_code, "local k = 2");
  EXPECT_TRUE(nlohmann::json::parse(rig.dialog().saveConfig()).contains("view"));
  EXPECT_EQ(rig.dp.create_calls, 0);
  EXPECT_EQ(rig.dp.persistent_creates, 0);
  EXPECT_EQ(rig.dp.submit_calls, 0);
  EXPECT_EQ(rig.dp.validate_calls, 0);
}

TEST(TransformEditorView, APromptLeftOpenBeforeTheViewLoadedDoesNotActInIt) {
  Rig rig;
  rig.newObjectRecipe();
  rig.dialog().onClicked("pushButtonCreate");
  ASSERT_TRUE(rig.widgets().contains("__request_sub_dialog")) << "the Create prompt is on screen";
  const int validations = rig.dp.validate_calls;
  rig.load(viewConfig("transform", "luau", "{}", generatedScript()));
  rig.dialog().onClicked("subDialogAccepted");
  TransformEditorPreviewTestPeer::deliver(rig.editor);
  EXPECT_EQ(rig.dialog().outputName(), "speed") << "the Create prompt's OK renamed the view";
  EXPECT_EQ(rig.dp.persistent_creates, 0);
  EXPECT_EQ(rig.dp.validate_calls, validations) << "the view checks no script";
}

TEST(TransformEditorView, NoEditReachesTheFormOrTheHost) {
  Rig rig;
  TransformEditorPreviewTestPeer::wireTickCallbacks(rig.editor);
  rig.load(viewConfig("transform", "luau", "{}"));
  rig.dialog().onCodeChanged("functionText", "return 0");
  rig.dialog().onCodeChanged("globalVarsText", "local k = 1");
  rig.dialog().onItemsDropped("tableSources", {"/cloud"});
  rig.dialog().onItemDeleteRequested("tableSources", 0);
  rig.dialog().onTableRadioSelected("tableSources", 1);
  rig.dialog().onToggled("pythonButton", true);
  rig.dialog().onClicked("buttonClearSources");
  rig.dialog().onClicked("pushButtonCreate");
  TransformEditorPreviewTestPeer::deliver(rig.editor);
  rig.refresh();
  const auto widgets = rig.widgets();
  EXPECT_EQ(widgets["functionText"]["code_content"], "-- pj-script: luau\nreturn agent_class\n");
  EXPECT_EQ(widgets["globalVarsText"]["code_content"], "");
  EXPECT_EQ(widgets["tableSources"]["rows"].size(), 2u);
  EXPECT_EQ(widgets["luaButton"]["checked"], true);
  EXPECT_FALSE(widgets.contains("__request_sub_dialog")) << "no name prompt";
  EXPECT_EQ(rig.dp.create_calls, 0);
  EXPECT_EQ(rig.dp.persistent_creates, 0);
  EXPECT_EQ(rig.dp.validate_calls, 0);
  // Saved, the view stays a view: a reopened layout does not turn it into an editable form.
  EXPECT_TRUE(nlohmann::json::parse(rig.dialog().saveConfig()).contains("view"));
}

TEST(TransformEditorView, APythonObjectRecipeShowsItsLanguageAndParams) {
  Rig rig;
  rig.load(viewConfig("on_demand", "python", R"({"k":2})"));
  rig.refresh();
  const auto widgets = rig.widgets();
  EXPECT_EQ(widgets["pythonButton"]["checked"], true);
  EXPECT_EQ(widgets["functionText"]["code_language"], "python");
  EXPECT_EQ(widgets["paramsLineEdit"]["text"], R"({"k":2})");
  EXPECT_EQ(widgets["buttonAdvanced"]["visible"], true) << "the params stay reachable";
  EXPECT_EQ(rig.dp.create_calls, 0);
  EXPECT_EQ(rig.dp.submit_calls, 0);
  EXPECT_EQ(rig.dp.validate_calls, 0);
}

TEST(TransformEditorFloorTest, TheSeriesPathStillCreatesATransformOnAFloorHost) {
  TransformEditorPreviewTestPeer::FloorHost host;
  TransformEditorToolbox editor;
  TransformEditorPreviewTestPeer::bind(editor, host);
  TransformEditorPreviewTestPeer::load(
      editor, R"({"output_name":"dbl","function_body":"return value*2","sources":["/imu/x"]})");
  EXPECT_EQ(TransformEditorPreviewTestPeer::createReason(editor), "");
  TransformEditorPreviewTestPeer::saveAsIs(editor);
  ASSERT_EQ(host.dp.persistent_creates, 1);
  EXPECT_EQ(host.dp.created[0].kind, "transform");
  EXPECT_EQ(host.dp.created[0].inputs, std::vector<std::string>{"/imu/x"});
  EXPECT_EQ(host.dp.submit_calls, 0);
}

TEST(TransformEditorFloorTest, OnDemandSubmitReportsUnsupportedOnFloorHost) {
  TransformEditorPreviewTestPeer::FloorHost host;
  TransformEditorToolbox editor;
  TransformEditorPreviewTestPeer::bind(editor, host);
  // "/cloud" is not a scalar of the v1 snapshot: the editor cannot tell what it is on this host, so it
  // takes it for an object.
  TransformEditorPreviewTestPeer::load(
      editor, R"({"output_name":"n","function_body":"return {count = 1}","sources":["/cloud"]})");
  const std::string reason = TransformEditorPreviewTestPeer::createReason(editor);
  EXPECT_NE(reason.find("SDK 0.38"), std::string::npos) << reason;
  TransformEditorPreviewTestPeer::saveAsIs(editor);
  EXPECT_EQ(host.dp.persistent_creates, 0);
  EXPECT_EQ(host.dp.create_v2_calls, 0);
  EXPECT_EQ(host.dp.submit_calls, 0) << "no trial on a host without the typed requests";
}

namespace {

using Dropped = PJ::DialogPluginTyped::DroppedItem;

// Two recordings, data sources 1 ("A") and 2 ("B"), that both carry the field "a/x".
void twoRecordingsWithAX(FakeCatalogHost& catalog) {
  catalog.addTopic("a", "A").addField("a", "x");
  catalog.addTopic("a", "B").addField("a", "x");
}

}  // namespace

TEST(TransformEditorDatasets, TheSameFieldOfTwoRecordingsIsTwoInputsEachNamingItsRecording) {
  Rig rig;
  twoRecordingsWithAX(rig.catalog);
  rig.refresh();
  EXPECT_TRUE(rig.dialog().onDroppedItems("tableSources", {Dropped{"a/x", 1}}));
  EXPECT_TRUE(rig.dialog().onDroppedItems("tableSources", {Dropped{"a/x", 2}}));
  EXPECT_TRUE(rig.dialog().onDroppedItems("tableSources", {Dropped{"a/x", 1}}));
  EXPECT_EQ(rig.dialog().sources(), (std::vector<std::string>{"A:a/x", "B:a/x"})) << "the same drop twice is one row";
  const auto rows = rig.widgets()["tableSources"]["rows"];
  ASSERT_EQ(rows.size(), 2u);
  EXPECT_EQ(rows[0][3], "number");
  EXPECT_EQ(rows[1][3], "number");

  rig.dialog().onCodeChanged("functionText", "return value - v1");
  rig.refresh();
  rig.createNamed("dz");
  ASSERT_EQ(rig.dp.created.size(), 1u);
  EXPECT_EQ(rig.dp.created[0].kind, "transform");
  EXPECT_EQ(rig.dp.created[0].inputs, (std::vector<std::string>{"A:a/x", "B:a/x"}));
}

TEST(TransformEditorDatasets, AFieldOnlyOneRecordingCarriesStaysBare) {
  Rig rig;
  rig.catalog.addTopic("a", "A").addField("a", "x");
  rig.catalog.addTopic("b", "B").addField("b", "y");
  rig.refresh();
  EXPECT_TRUE(rig.dialog().onDroppedItems("tableSources", {Dropped{"a/x", 1}, Dropped{"b/y", 0}}));
  EXPECT_EQ(rig.dialog().sources(), (std::vector<std::string>{"a/x", "b/y"}));
}

TEST(TransformEditorDatasets, WithoutTheRecordingAnAmbiguousDropIsRefusedAndSaysWhy) {
  Rig rig;
  twoRecordingsWithAX(rig.catalog);
  rig.refresh();
  EXPECT_TRUE(rig.dialog().onDroppedItems("tableSources", {Dropped{"a/x", 0}}));
  EXPECT_TRUE(rig.dialog().sources().empty()) << "a bare name would read whichever recording the host picks";
  const std::string status = statusOf(rig);
  EXPECT_NE(status.find("'a/x' is in several recordings"), std::string::npos) << status;

  EXPECT_TRUE(rig.dialog().onDroppedItems("tableSources", {Dropped{"a/x", 2}}));
  EXPECT_EQ(rig.dialog().sources(), (std::vector<std::string>{"B:a/x"}));
  EXPECT_EQ(statusOf(rig).find("several recordings"), std::string::npos) << "the next drop clears the remark";
}

TEST(TransformEditorDatasets, TheBatchTableTellsTheRecordingsApartTheSameWay) {
  Rig rig;
  twoRecordingsWithAX(rig.catalog);
  rig.catalog.addTopic("c", "B").addField("c", "z");
  rig.refresh();
  EXPECT_TRUE(rig.dialog().onDroppedItems(
      "tableBatchSources", {Dropped{"a/x", 1}, Dropped{"a/x", 2}, Dropped{"a/x", 2}, Dropped{"c/z", 2}}));
  EXPECT_EQ(rig.dialog().batchSources(), (std::vector<std::string>{"A:a/x", "B:a/x", "c/z"}));

  EXPECT_TRUE(rig.dialog().onDroppedItems("tableBatchSources", {Dropped{"a/x", 0}}));
  EXPECT_EQ(rig.dialog().batchSources().size(), 3u);
  const std::string placeholder = rig.widgets()["framePlotPreviewBatch"]["chart_placeholder"];
  EXPECT_NE(placeholder.find("'a/x' is in several recordings"), std::string::npos) << placeholder;
}

TEST(TransformEditorDatasets, ANameTheHostAlreadyQualifiedIsKept) {
  Rig rig;
  rig.catalog.addTopic("a", "runA").addField("a", "x");
  rig.catalog.addObjectTopic("/obj", "kPointCloud", 1, 0, 1000000000, "{}", "runA");
  rig.catalog.addTopic("a", "runB").addField("a", "x");
  rig.catalog.addObjectTopic("/obj", "kPointCloud", 1, 0, 1000000000, "{}", "runB");
  rig.refresh();
  EXPECT_TRUE(rig.dialog().onDroppedItems("tableSources", {Dropped{"runA:/obj", 1}, Dropped{"runB:a/x", 2}}));
  EXPECT_EQ(rig.dialog().sources(), (std::vector<std::string>{"runA:/obj", "runB:a/x"}));
  EXPECT_EQ(rig.widgets()["tableSources"]["rows"][0][3], "point cloud");
}

TEST(TransformEditorDatasets, ARecordingWhoseQualifiedNameAnotherRecordingClaimsIsRefused) {
  Rig rig;
  // "run" + ":" + "1:z/x" reads back as recording "run:1", field "z/x".
  rig.catalog.addTopic("1:z", "run").addField("1:z", "x");
  rig.catalog.addTopic("1:z", "run:1").addField("1:z", "x");
  rig.refresh();
  EXPECT_TRUE(rig.dialog().onDroppedItems("tableSources", {Dropped{"1:z/x", 1}}));
  EXPECT_TRUE(rig.dialog().sources().empty());
  EXPECT_NE(statusOf(rig).find("'1:z/x' is in several recordings"), std::string::npos) << statusOf(rig);
  EXPECT_TRUE(rig.dialog().onDroppedItems("tableSources", {Dropped{"1:z/x", 2}}));
  EXPECT_EQ(rig.dialog().sources(), (std::vector<std::string>{"run:1:1:z/x"}));
}

TEST(TransformEditorDatasets, ThePreviewGhostIsTheDraggedRecordingsField) {
  Rig rig;
  SeriesCatalogHost host;
  host.numbers("a", "x", {0, 1000000000}, {1.0, 1.0}, "A")
      .numbers("a", "x", {0, 1000000000}, {5.0, 5.0}, "B")
      .numbers("__te_preview___0", "value", {0, 1000000000}, {10.0, 10.0});
  TransformEditorPreviewTestPeer::bindHost(rig.editor, host.makeHost());
  rig.refresh();
  rig.dialog().onDroppedItems("tableSources", {Dropped{"a/x", 2}});
  rig.dialog().onCodeChanged("functionText", "return value * 2");
  rig.refresh();
  const auto series = rig.widgets()["framePlotPreview"]["chart_series"];
  ASSERT_EQ(series.size(), 2u) << series.dump();
  EXPECT_EQ(series[0]["label"], "B:a/x");
  ASSERT_FALSE(series[0]["points"].empty()) << series.dump();
  EXPECT_EQ(series[0]["points"][0][1].get<double>(), 5.0) << "recording B's samples, not A's";
}

TEST(TransformEditorDatasets, AQualifiedInputIsAScalarOnAHostWithoutCatalogV2) {
  TransformEditorPreviewTestPeer::FloorHost host;
  twoRecordingsWithAX(host.catalog);
  TransformEditorToolbox editor;
  TransformEditorPreviewTestPeer::bind(editor, host);
  TransformEditorPreviewTestPeer::load(
      editor, R"({"output_name":"dbl","function_body":"return value*2","sources":["B:a/x"]})");
  EXPECT_EQ(TransformEditorPreviewTestPeer::createReason(editor), "");
  TransformEditorPreviewTestPeer::saveAsIs(editor);
  ASSERT_EQ(host.dp.persistent_creates, 1);
  EXPECT_EQ(host.dp.created[0].inputs, std::vector<std::string>{"B:a/x"});
}

TEST(TransformEditorDatasets, AnOnDemandRecipeNamesTheVarAfterTheFieldAndReadsTheQualifiedInput) {
  Rig rig;
  twoRecordingsWithAX(rig.catalog);
  rig.refresh();
  rig.dialog().onDroppedItems("tableSources", {Dropped{"/cloud", 0}, Dropped{"a/x", 2}});
  EXPECT_EQ(rig.dialog().sources(), (std::vector<std::string>{"/cloud", "B:a/x"}));
  EXPECT_EQ(rig.dialog().variableNames(), (std::vector<std::string>{"cloud", "x"}));
}

TEST(TransformEditorDatasets, ModifyOfAReopenedSeriesSendsTheSameRecordings) {
  Rig rig;
  twoRecordingsWithAX(rig.catalog);
  rig.refresh();
  rig.dialog().onDroppedItems("tableSources", {Dropped{"a/x", 2}, Dropped{"a/x", 1}});
  rig.dialog().onCodeChanged("functionText", "return value - v1");
  rig.refresh();
  rig.createNamed("dz");
  ASSERT_EQ(rig.dp.created.size(), 1u);
  const std::string stored = rig.dialog().saveConfig();  // what Create stores as the series' editor params

  Rig reopened;
  twoRecordingsWithAX(reopened.catalog);
  reopened.load(stored);
  reopened.refresh();
  EXPECT_EQ(reopened.widgets()["pushButtonCreate"]["button_text"], "Modify");
  EXPECT_EQ(reopened.dialog().sources(), (std::vector<std::string>{"B:a/x", "A:a/x"}));
  TransformEditorPreviewTestPeer::save(reopened.editor);
  ASSERT_EQ(reopened.dp.created.size(), 1u);
  EXPECT_EQ(reopened.dp.created[0].id, "dz");
  EXPECT_EQ(reopened.dp.created[0].inputs, (std::vector<std::string>{"B:a/x", "A:a/x"}));
}

TEST(TransformEditorHoldJoin, TheCheckAppearsWithASecondSeriesAndDeclaresTheJoinInThePreviewAndTheCreatedTransform) {
  Rig rig;
  rig.refresh();
  rig.dialog().onItemsDropped("tableSources", {"a/x"});
  EXPECT_FALSE(rig.widgets()["holdJoinCheck"]["visible"].get<bool>()) << "one input has nothing to join";
  rig.dialog().onItemsDropped("tableSources", {"b/y"});
  rig.dialog().onCodeChanged("functionText", "return value * v1");
  auto widgets = rig.widgets();
  EXPECT_TRUE(widgets["holdJoinCheck"]["visible"].get<bool>());
  EXPECT_FALSE(widgets["holdJoinCheck"]["checked"].get<bool>()) << "shared timestamps unless asked";
  rig.refresh();
  EXPECT_EQ(rig.dp.last_script.find("join"), std::string::npos) << rig.dp.last_script;

  EXPECT_TRUE(rig.dialog().onToggled("holdJoinCheck", true));
  rig.refresh();
  EXPECT_NE(rig.dp.last_script.find("join = \"hold\""), std::string::npos) << "the preview runs the hold join";
  EXPECT_NE(rig.dp.last_validate_script.find("join = \"hold\""), std::string::npos) << "and checks it";
  EXPECT_TRUE(rig.widgets()["holdJoinCheck"]["checked"].get<bool>());

  rig.createNamed("power");
  ASSERT_EQ(rig.dp.created.size(), 1u);
  EXPECT_NE(rig.dp.created[0].script.find("join = \"hold\""), std::string::npos) << rig.dp.created[0].script;
  EXPECT_EQ(nlohmann::json::parse(rig.dialog().saveConfig()).value("hold_join", false), true);
}

TEST(TransformEditorHoldJoin, OneInputDeclaresNoJoin) {
  Rig rig;
  rig.refresh();
  rig.dialog().onItemsDropped("tableSources", {"a/x"});
  rig.dialog().onToggled("holdJoinCheck", true);
  EXPECT_FALSE(nlohmann::json::parse(rig.dialog().saveConfig()).contains("hold_join"));
  rig.createNamed("same");
  ASSERT_EQ(rig.dp.created.size(), 1u);
  EXPECT_EQ(rig.dp.created[0].script.find("join"), std::string::npos) << rig.dp.created[0].script;
}

TEST(TransformEditorHoldJoin, AReopenedSeriesKeepsItsJoinAndModifyCanSwitchIt) {
  Rig rig;
  rig.load(R"({"output_name":"power","function_body":"return value*v1","sources":["a/x","b/y"],"hold_join":true})");
  auto widgets = rig.widgets();
  EXPECT_TRUE(widgets["holdJoinCheck"]["checked"].get<bool>());
  EXPECT_TRUE(widgets["holdJoinCheck"]["enabled"].get<bool>()) << "the host replays the series with the new join";
  TransformEditorPreviewTestPeer::save(rig.editor);
  ASSERT_EQ(rig.dp.created.size(), 1u);
  EXPECT_NE(rig.dp.created[0].script.find("join = \"hold\""), std::string::npos) << "Modify keeps it";
  rig.dialog().onToggled("holdJoinCheck", false);
  TransformEditorPreviewTestPeer::save(rig.editor);
  ASSERT_EQ(rig.dp.created.size(), 2u);
  EXPECT_EQ(rig.dp.created[1].script.find("join"), std::string::npos) << rig.dp.created[1].script;
  EXPECT_FALSE(nlohmann::json::parse(rig.dialog().saveConfig()).contains("hold_join")) << "absent = shared timestamps";
}

TEST(TransformEditorView, AHoldJoinFormulaShowsTheCheckLockedOn) {
  Rig rig;
  rig.load(viewConfig(
      "transform", "luau", "{}",
      derived_recipes::buildTransformScript("power", "power", "", "return value * v1", 1, "luau", false, true).script));
  rig.refresh();
  auto widgets = rig.widgets();
  EXPECT_TRUE(widgets["holdJoinCheck"]["visible"].get<bool>());
  EXPECT_TRUE(widgets["holdJoinCheck"]["checked"].get<bool>());
  EXPECT_FALSE(widgets["holdJoinCheck"]["enabled"].get<bool>());
  rig.dialog().onToggled("holdJoinCheck", false);
  EXPECT_TRUE(rig.widgets()["holdJoinCheck"]["checked"].get<bool>()) << "a view takes no toggle";

  rig.load(R"({"output_name":"power","function_body":"return value*v1","sources":["a/x","b/y"]})");
  widgets = rig.widgets();
  EXPECT_FALSE(widgets["holdJoinCheck"]["checked"].get<bool>());
  EXPECT_TRUE(widgets["holdJoinCheck"]["enabled"].get<bool>()) << "an own series after a view";
}

// A script the editor cannot read may declare any join: the check would state one it does not know.
TEST(TransformEditorView, AnUnrecognisedScriptHidesTheHoldCheck) {
  Rig rig;
  rig.load(viewConfig("transform", "luau", "{}"));  // two inputs
  rig.refresh();
  EXPECT_FALSE(rig.widgets()["holdJoinCheck"]["visible"].get<bool>());
}

TEST(TransformEditorHoldJoin, AnEmptyPreviewOfSeveralInputsPointsToTheCheck) {
  Rig rig;
  SeriesCatalogHost host;
  // The two inputs share no timestamp, so the exact join writes no row.
  host.numbers("a", "x", {0, 1000000000}, {1.0, 2.0}).numbers("b", "y", {500000000}, {3.0});
  TransformEditorPreviewTestPeer::bindHost(rig.editor, host.makeHost());
  rig.refresh();
  rig.dialog().onItemsDropped("tableSources", {"a/x", "b/y"});
  rig.dialog().onCodeChanged("functionText", "return value * v1");
  rig.refresh();
  std::string placeholder = rig.widgets()["framePlotPreview"]["chart_placeholder"];
  EXPECT_NE(placeholder.find("Hold other inputs"), std::string::npos) << placeholder;

  rig.dialog().onToggled("holdJoinCheck", true);
  rig.refresh();
  placeholder = rig.widgets()["framePlotPreview"]["chart_placeholder"];
  EXPECT_NE(placeholder.find("produced no output"), std::string::npos) << placeholder;
  EXPECT_EQ(placeholder.find("Hold other inputs"), std::string::npos) << "checked, the join is not the cause";
}
