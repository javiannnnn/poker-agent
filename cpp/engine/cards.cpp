#include "engine/cards.h"

#include <stdexcept>

namespace pk {
namespace {
constexpr std::string_view kRankChars = "23456789TJQKA";
constexpr std::string_view kSuitChars = "cdhs";
}  // namespace

std::optional<Card> parse_card(std::string_view text) {
  if (text.size() != 2) return std::nullopt;
  auto r = kRankChars.find(text[0]);
  auto s = kSuitChars.find(text[1]);
  if (r == std::string_view::npos || s == std::string_view::npos) return std::nullopt;
  return make_card(static_cast<int>(r), static_cast<int>(s));
}

std::string card_str(Card c) { return {kRankChars[rank(c)], kSuitChars[suit(c)]}; }

std::vector<Card> parse_cards(std::string_view text) {
  if (text.size() % 2 != 0) throw std::invalid_argument("odd-length card string");
  std::vector<Card> cards;
  for (size_t i = 0; i < text.size(); i += 2) {
    auto card = parse_card(text.substr(i, 2));
    if (!card) throw std::invalid_argument("bad card: " + std::string(text.substr(i, 2)));
    cards.push_back(*card);
  }
  return cards;
}

}  // namespace pk
