#include <pj_base/sdk/text_utils.hpp>
#include <pj_can_dbc/csv_dictionary.hpp>
#include <pj_can_dbc/dictionary_loader.hpp>
#include <pj_can_dbc/dictionary_paths.hpp>

namespace pj_can_dbc {

PJ::Status loadDictionary(CanDecoder& decoder, const std::string& path, std::string& warnings) {
  // On the UTF-8 string: a std::filesystem::path built from it would use the ANSI code page on Windows.
  const bool is_csv = path.size() >= 4 && PJ::sdk::lowerAscii(path.substr(path.size() - 4)) == ".csv";
  if (!is_csv) {
    return decoder.loadDbcFile(path);
  }
  auto csv_text = readAuxFile(path, "dictionary");
  if (!csv_text) {
    return PJ::unexpected(csv_text.error());
  }
  std::string dbc_text;
  std::string csv_warnings;
  PJ::Status status = arusCsvToDbc(*csv_text, dbc_text, csv_warnings);
  if (status) {
    status = decoder.loadDbcString(dbc_text);
  }
  if (!csv_warnings.empty()) {
    warnings += path + ": " + csv_warnings;
  }
  return status;
}

}  // namespace pj_can_dbc
