#include "cansub_phy.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <nlohmann/json.hpp>

#include "cansub_bitrates.hpp"

namespace cansub {

namespace {

struct BitTiming {
  int brp;
  int seg1;
  int seg2;
  int sjw;
};

/// A preset phase's timing; the table keeps only what the segments follow from.
BitTiming timingOf(std::uint32_t bitrate, int brp, int sample_point) {
  const auto tq = static_cast<int>(std::lround(80e6 / (brp * static_cast<double>(bitrate))));
  const int seg1 = tq * sample_point / 10000 - 1;
  const int seg2 = tq - 1 - seg1;
  return {brp, seg1, seg2, std::min(4, seg2)};
}

/// The same bit rate and the same sample point.
bool equivalent(const BitTiming& a, const BitTiming& b) {
  const int tq_a = 1 + a.seg1 + a.seg2;
  const int tq_b = 1 + b.seg1 + b.seg2;
  return a.brp * tq_a == b.brp * tq_b && (1 + a.seg1) * tq_b == (1 + b.seg1) * tq_a;
}

template <typename T, typename Matches, typename Field>
std::vector<T> valuesOf(Matches matches, Field field) {
  std::vector<T> values;
  for (const auto& preset : kBitratePresets) {
    if (matches(preset) && std::find(values.begin(), values.end(), field(preset)) == values.end()) {
      values.push_back(field(preset));
    }
  }
  return values;
}

/// The first of the closest values wins a tie, as in webCAN.
template <typename T>
T snap(const std::vector<T>& values, T target) {
  if (values.empty() || std::find(values.begin(), values.end(), target) != values.end()) {
    return target;
  }
  const auto distance = [target](T value) { return std::llabs(static_cast<long long>(value) - target); };
  return *std::min_element(values.begin(), values.end(), [&](T a, T b) { return distance(a) < distance(b); });
}

nlohmann::json timingJson(const BitTiming& timing) {
  return {{"brp", timing.brp}, {"seg1", timing.seg1}, {"seg2", timing.seg2}, {"sjw", timing.sjw}};
}

}  // namespace

std::vector<std::uint32_t> nominalRates() {
  return valuesOf<std::uint32_t>([](const BitratePreset&) { return true; }, [](const auto& p) { return p.nominal; });
}

std::vector<std::uint32_t> dataRates(std::uint32_t nominal) {
  return valuesOf<std::uint32_t>(
      [nominal](const BitratePreset& p) { return p.nominal == nominal; }, [](const auto& p) { return p.data; });
}

std::vector<int> samplePoints(std::uint32_t nominal, std::uint32_t data) {
  return valuesOf<int>(
      [nominal, data](const BitratePreset& p) { return p.nominal == nominal && p.data == data; },
      [](const auto& p) { return p.sample_point; });
}

PhySelection resolve(PhySelection selection) {
  selection.nominal = snap(nominalRates(), selection.nominal);
  selection.data = snap(dataRates(selection.nominal), selection.data);
  selection.sample_point = snap(samplePoints(selection.nominal, selection.data), selection.sample_point);
  return selection;
}

std::string phyJson(const PhySelection& selection) {
  const PhySelection s = resolve(selection);
  const auto preset = std::find_if(std::begin(kBitratePresets), std::end(kBitratePresets), [&s](const auto& p) {
    return p.nominal == s.nominal && p.data == s.data && p.sample_point == s.sample_point;
  });
  return nlohmann::json{
      {"listen_only", s.listen_only},
      {"auto_reset", true},
      {"error_frames", false},
      {"tx_ack_frames", false},
      {"timing", timingJson(timingOf(s.nominal, preset->brp, s.sample_point))},
      {"timing_data", timingJson(timingOf(s.data, preset->brp, s.sample_point))}}
      .dump();
}

std::optional<PhySelection> selectionFromPhyJson(std::string_view body) {
  const auto phy = nlohmann::json::parse(body, nullptr, false);
  try {
    const auto timing = [&phy](const char* key) {
      const auto& t = phy.at(key);
      return BitTiming{t.at("brp").get<int>(), t.at("seg1").get<int>(), t.at("seg2").get<int>(), 0};
    };
    const BitTiming nominal = timing("timing");
    const BitTiming data = timing("timing_data");
    for (const auto& p : kBitratePresets) {
      if (equivalent(timingOf(p.nominal, p.brp, p.sample_point), nominal) &&
          equivalent(timingOf(p.data, p.brp, p.sample_point), data)) {
        return PhySelection{p.nominal, p.data, p.sample_point, phy.value("listen_only", false)};
      }
    }
  } catch (const nlohmann::json::exception&) {}
  return std::nullopt;
}

std::string bitrateLabel(std::uint32_t bitrate) {
  char label[32];
  if (bitrate >= 1000000) {
    std::snprintf(label, sizeof(label), "%g Mbit/s", bitrate / 1e6);
  } else {
    std::snprintf(label, sizeof(label), "%g kbit/s", bitrate / 1e3);
  }
  return label;
}

std::string samplePointLabel(int sample_point) {
  char label[16];
  std::snprintf(label, sizeof(label), "%.2f%%", sample_point / 100.0);
  return label;
}

}  // namespace cansub
