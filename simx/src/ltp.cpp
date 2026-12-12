#include "../include/matchingEngine.hpp"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace {

namespace fs = std::filesystem;
constexpr auto LATEST_FILE = "ltp_latest.csv";
constexpr auto SEED_FILE = "ltp_seed.csv";
constexpr auto CSV_HEADER = "symbol,price";

bool readLine(std::istream &input, std::string &line) {
  if (!std::getline(input, line)) {
    return false;
  }
  if (!line.empty() && line.back() == '\r') {
    line.pop_back();
  }
  return true;
}

struct SnapshotDirectory {
  fs::path path;

  explicit SnapshotDirectory(const fs::path &parent)
      : path(parent / (".ltp-" + std::to_string(
                          std::chrono::steady_clock::now().time_since_epoch().count()))) {
    if (!fs::create_directory(path)) {
      throw std::runtime_error("Cannot create LTP staging directory " + path.string());
    }
  }

  ~SnapshotDirectory() {
    std::error_code error;
    fs::remove_all(path, error);
  }
};

} // namespace

MatchingEngine::MatchingEngine(const fs::path &ltpDirectory) {
  auto path = ltpDirectory / LATEST_FILE;
  if (!fs::exists(path)) {
    path = ltpDirectory / SEED_FILE;
    if (!fs::exists(path)) {
      std::cerr << "[WARN] SIMX found no LTP file in " << ltpDirectory
                << ". Opening all " << INSTRUMENT_REGISTRY_SIZE
                << " instruments at 0.\n";
      return;
    }
  }
  std::ifstream input(path);
  if (!input) {
    throw std::runtime_error("Cannot open LTP file " + path.string());
  }

  std::string line;
  if (!readLine(input, line) || line != CSV_HEADER) {
    throw std::runtime_error("Expected symbol,price header in " + path.string());
  }

  std::array<bool, INSTRUMENT_REGISTRY_SIZE> loaded{};
  size_t lineNumber = 1;
  while (readLine(input, line)) {
    ++lineNumber;
    const std::string_view row(line);
    const auto comma = row.find(',');
    const auto instrument = std::find(INSTRUMENT_REGISTRY.begin(),
                                      INSTRUMENT_REGISTRY.end(), row.substr(0, comma));
    if (comma == row.npos || instrument == INSTRUMENT_REGISTRY.end()) {
      throw std::runtime_error("Invalid LTP symbol at " + path.string() + ":" +
                               std::to_string(lineNumber));
    }

    const auto index = static_cast<size_t>(instrument - INSTRUMENT_REGISTRY.begin());
    const auto field = row.substr(comma + 1);
    const auto end = field.data() + field.size();
    uint64_t price = 0;
    const auto parsed = std::from_chars(field.data(), end, price);
    if (loaded[index] || parsed.ec != std::errc{} || parsed.ptr != end ||
        !validPrice(price)) {
      throw std::runtime_error("Invalid or duplicate LTP row at " + path.string() +
                               ":" + std::to_string(lineNumber));
    }

    lastTradedPrices[index] = price;
    loaded[index] = true;
  }

  if (!input.eof() || input.bad()) {
    throw std::runtime_error("Cannot read LTP file " + path.string());
  }

  const auto missing = std::count(loaded.begin(), loaded.end(), false);
  if (missing != 0) {
    std::cerr << "[WARN] SIMX missing opening LTPs for " << missing
              << " of " << INSTRUMENT_REGISTRY_SIZE << " instruments in "
              << path << ". Using 0 for missing prices.\n";
  }
}

fs::path MatchingEngine::saveClosingPrices(const fs::path &ltpDirectory,
                                           const std::string &tradingDate) const {
  if (tradingDate.size() != 8 ||
      tradingDate.find_first_not_of("0123456789") != std::string::npos) {
    throw std::invalid_argument("Trading date must use YYYYMMDD");
  }

  const auto filename = tradingDate + ".csv";
  const auto snapshot = ltpDirectory / filename;
  const SnapshotDirectory temporary(ltpDirectory);
  const auto pendingSnapshot = temporary.path / filename;
  const auto pendingLatest = temporary.path / LATEST_FILE;

  std::ofstream output;
  output.exceptions(std::ios::failbit | std::ios::badbit);
  output.open(pendingSnapshot);
  output << CSV_HEADER << '\n';
  for (size_t i = 0; i < lastTradedPrices.size(); ++i) {
    output << INSTRUMENT_REGISTRY[i] << ',' << lastTradedPrices[i] << '\n';
  }
  output.close();

  fs::create_symlink(filename, pendingLatest);
  // Both renames are within the LTP directory's filesystem.
  fs::rename(pendingSnapshot, snapshot);
  fs::rename(pendingLatest, ltpDirectory / LATEST_FILE);
  return snapshot;
}
