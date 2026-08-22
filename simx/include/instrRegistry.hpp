#ifndef INSTRUMENT_REGISTRY_HPP
#define INSTRUMENT_REGISTRY_HPP

#include <array>
#include <cstdint>
#include <string>

constexpr std::uint16_t INSTRUMENT_REGISTRY_SIZE = 24;

const std::array<std::string, INSTRUMENT_REGISTRY_SIZE> INSTRUMENT_REGISTRY = {
    "ALPHA", "BETA",    "GAMMA",   "DELTA", "EPSILON", "ZETA",
    "ETA",   "THETA",   "IOTA",    "KAPPA", "LAMBDA",  "MU",
    "NU",    "XI",      "OMICRON", "PI",    "RHO",     "SIGMA",
    "TAU",   "UPSILON", "PHI",     "CHI",   "PSI",     "OMEGA"};

#endif