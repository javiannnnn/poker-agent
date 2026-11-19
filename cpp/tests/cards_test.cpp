#include "engine/cards.h"

#include <gtest/gtest.h>

using namespace pk;

TEST(Cards, ParsesAceOfSpades) {
  EXPECT_EQ(parse_card("As"), make_card(12, 3));
}

TEST(Cards, FormatsDeuceOfClubs) { EXPECT_EQ(card_str(make_card(0, 0)), "2c"); }

TEST(Cards, RoundTripsAll52) {
  for (int c = 0; c < kNumCards; ++c) {
    Card card = static_cast<Card>(c);
    EXPECT_EQ(rank(card) * 4 + suit(card), c);
    EXPECT_EQ(parse_card(card_str(card)), card);
  }
}

TEST(Cards, RejectsMalformedCard) {
  EXPECT_EQ(parse_card("1x"), std::nullopt);
  EXPECT_EQ(parse_card("A"), std::nullopt);
  EXPECT_EQ(parse_card("Asd"), std::nullopt);
}

TEST(Cards, ParsesConcatenatedCards) {
  auto cards = parse_cards("AsKd");
  ASSERT_EQ(cards.size(), 2u);
  EXPECT_EQ(cards[1], make_card(11, 1));
}

TEST(Cards, ParseCardsThrowsOnOddLength) {
  EXPECT_THROW(parse_cards("AsK"), std::invalid_argument);
}
