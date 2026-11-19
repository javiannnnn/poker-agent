#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace pk {

// Card index = rank * 4 + suit. Rank 0..12 = 2..A, suit 0..3 = c d h s.
using Card = uint8_t;
constexpr int kNumCards = 52;
constexpr int kNumRanks = 13;
constexpr int kNumSuits = 4;

// Bit i set = card i present.
using CardMask = uint64_t;

constexpr int rank(Card c) { return c >> 2; }
constexpr int suit(Card c) { return c & 3; }
constexpr Card make_card(int r, int s) { return static_cast<Card>(r * 4 + s); }
constexpr CardMask card_bit(Card c) { return CardMask{1} << c; }

std::optional<Card> parse_card(std::string_view text);
std::string card_str(Card c);

// Parses concatenated two-char cards, e.g. "AsKd". Throws std::invalid_argument.
std::vector<Card> parse_cards(std::string_view text);

}  // namespace pk
