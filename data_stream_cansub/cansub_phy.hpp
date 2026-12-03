#pragma once

// The CANsub's PHY settings (GET/PUT /api/can/<channel>/phy) as a bit-rate choice among the presets webCAN offers
// (cansub_bitrates.hpp). The device takes raw bit timing only, on its 80 MHz CAN clock.

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cansub {

struct PhySelection {
  std::uint32_t nominal = 500000;  ///< bit/s
  std::uint32_t data = 1000000;    ///< bit/s, the CAN FD data phase
  int sample_point = 8000;         ///< hundredths of a percent
  bool listen_only = false;

  bool operator==(const PhySelection&) const = default;
};

[[nodiscard]] std::vector<std::uint32_t> nominalRates();
[[nodiscard]] std::vector<std::uint32_t> dataRates(std::uint32_t nominal);
[[nodiscard]] std::vector<int> samplePoints(std::uint32_t nominal, std::uint32_t data);

/// Snaps each field in dropdown order to the closest value the presets offer for the fields before it (webCAN's
/// resolvePhySelection), so a valid field keeps its value.
[[nodiscard]] PhySelection resolve(PhySelection selection);

/// The PUT body for `selection` (resolved first), with error frames off as webCAN sends it.
[[nodiscard]] std::string phyJson(const PhySelection& selection);

/// The preset a GET body's timings match by bit rate and sample point, whatever brp split and sjw wrote them
/// (webCAN's findConfigByTiming); none when the presets have no such pair or the body is malformed.
[[nodiscard]] std::optional<PhySelection> selectionFromPhyJson(std::string_view body);

/// "500 kbit/s", "2 Mbit/s", "83.333 kbit/s" and "80.00%", as webCAN shows them.
[[nodiscard]] std::string bitrateLabel(std::uint32_t bitrate);
[[nodiscard]] std::string samplePointLabel(int sample_point);

}  // namespace cansub
