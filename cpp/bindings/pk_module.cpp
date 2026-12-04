#include <pybind11/pybind11.h>
#include <pybind11/stl.h>

#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "engine/cards.h"
#include "engine/equity.h"
#include "engine/eval.h"
#include "engine/game.h"
#include "abstraction/features.h"
#include "cfr/betting.h"
#include "cfr/match.h"
#include "cfr/policy.h"
#include "cfr/search_policy.h"

#include <random>

namespace py = pybind11;
using namespace pk;

namespace {

std::vector<Card> to_cards(const std::vector<int>& ints) {
  std::vector<Card> cards;
  for (int c : ints) {
    if (c < 0 || c >= kNumCards) throw py::value_error("card index out of range");
    cards.push_back(static_cast<Card>(c));
  }
  return cards;
}

std::vector<int> to_ints(const std::vector<Card>& cards) {
  return {cards.begin(), cards.end()};
}

void require_size(const std::vector<Card>& cards, size_t n, const char* what) {
  if (cards.size() != n)
    throw py::value_error(std::string(what) + " must have " + std::to_string(n) + " cards");
}

}  // namespace

PYBIND11_MODULE(_pk, m) {
  m.doc() = "C++ poker engine bindings";
  m.def("version", [] { return "0.1.0"; });

  m.def("parse_cards", [](const std::string& s) {
    try {
      return to_ints(parse_cards(s));
    } catch (const std::invalid_argument& e) {
      throw py::value_error(e.what());
    }
  });
  m.def("card_str", [](int c) { return card_str(to_cards({c})[0]); });
  m.def("eval7", [](const std::vector<int>& ints) {
    auto cards = to_cards(ints);
    require_size(cards, 7, "eval7 input");
    return eval7(cards.data());
  });
  m.def("category", [](HandRank r) { return static_cast<int>(category(r)); });
  m.def("equity_vs_random",
        [](const std::vector<int>& hole, const std::vector<int>& board, int iters, uint64_t seed) {
          auto h = to_cards(hole);
          require_size(h, 2, "hole");
          return equity_vs_random(h.data(), to_cards(board), iters, seed);
        },
        py::arg("hole"), py::arg("board"), py::arg("iters"), py::arg("seed"));

  m.def("equity_vs_range",
        [](const std::vector<int>& hole, const std::vector<int>& board, const std::vector<double>& weights) {
          auto h = to_cards(hole);
          require_size(h, 2, "hole");
          try {
            return equity_vs_range(h.data(), to_cards(board), weights);
          } catch (const std::invalid_argument& e) {
            throw py::value_error(e.what());
          }
        },
        py::arg("hole"), py::arg("board"), py::arg("weights"),
        py::call_guard<py::gil_scoped_release>());
  m.def("combos", [] {
    std::vector<std::pair<int, int>> out;
    for (const Combo& c : combos()) out.emplace_back(c.c[0], c.c[1]);
    return out;
  });

  m.def("flop_histogram", [](const std::vector<int>& hole, const std::vector<int>& board) {
    auto h = to_cards(hole), b = to_cards(board);
    require_size(h, 2, "hole");
    require_size(b, 3, "board");
    py::gil_scoped_release release;
    const auto hist = flop_histogram(h.data(), b.data(), [](const Card hh[2], const Card bb[5]) {
      return static_cast<float>(river_ehs(hh, bb));
    });
    return std::vector<float>(hist.begin(), hist.end());
  });

  m.def("turn_histogram", [](const std::vector<int>& hole, const std::vector<int>& board) {
    auto h = to_cards(hole), b = to_cards(board);
    require_size(h, 2, "hole");
    require_size(b, 4, "board");
    py::gil_scoped_release release;
    const auto hist = turn_histogram(h.data(), b.data(), [](const Card hh[2], const Card bb[5]) {
      return static_cast<float>(river_ehs(hh, bb));
    });
    return std::vector<float>(hist.begin(), hist.end());
  });

  m.def("river_ochs", [](const std::vector<int>& hole, const std::vector<int>& board) {
    auto h = to_cards(hole), b = to_cards(board);
    require_size(h, 2, "hole");
    require_size(b, 5, "board");
    py::gil_scoped_release release;
    const auto ochs = river_ochs(h.data(), b.data());
    return std::vector<float>(ochs.begin(), ochs.end());
  });

  py::class_<HandState>(m, "HandState")
      .def(py::init<>())
      .def("apply",
           [](HandState& st, const std::string& token) {
             auto a = Action::parse(token);
             if (!a) throw py::value_error("bad action token: " + token);
             std::string err;
             if (!st.apply(*a, &err)) throw py::value_error(err);
           })
      .def("legal",
           [](const HandState& st) {
             LegalActions la = st.legal();
             py::dict d;
             d["fold"] = la.fold;
             d["check"] = la.check;
             d["call"] = la.call;
             d["call_amount"] = la.call_amount;
             d["bet"] = la.bet;
             d["min_to"] = la.min_to;
             d["max_to"] = la.max_to;
             return d;
           })
      .def("to_act", [](const HandState& st) { return static_cast<int>(st.to_act()); })
      .def("street", &HandState::street)
      .def("is_terminal", &HandState::is_terminal)
      .def("ended_by_fold", &HandState::ended_by_fold)
      .def("needs_runout", &HandState::needs_runout)
      .def("pot", &HandState::pot)
      .def("committed", [](const HandState& st, int s) { return st.committed(static_cast<Seat>(s)); })
      .def("street_committed",
           [](const HandState& st, int s) { return st.street_committed(static_cast<Seat>(s)); })
      .def("action_string", &HandState::action_string)
      .def("net_chips",
           [](const HandState& st, int hero, const std::vector<int>& hero_hole,
              const std::optional<std::vector<int>>& villain_hole,
              const std::optional<std::vector<int>>& board) {
             if (!st.is_terminal()) throw py::value_error("hand is not over");
             if (hero != 0 && hero != 1) throw py::value_error("hero must be 0 or 1");
             if (st.ended_by_fold())
               return st.net_chips(static_cast<Seat>(hero), nullptr, nullptr, nullptr);
             if (!villain_hole || !board) throw py::value_error("showdown needs all cards");
             auto h = to_cards(hero_hole), v = to_cards(*villain_hole), b = to_cards(*board);
             require_size(h, 2, "hero_hole");
             require_size(v, 2, "villain_hole");
             require_size(b, 5, "board");
             return st.net_chips(static_cast<Seat>(hero), h.data(), v.data(), b.data());
           },
           py::arg("hero"), py::arg("hero_hole"), py::arg("villain_hole") = py::none(),
           py::arg("board") = py::none());

  m.def("bet_to_for_fraction", [](const HandState& st, double f) {
    if (st.is_terminal() || !st.legal().bet) throw py::value_error("no bet is legal here");
    return bet_to_for_fraction(st, f);
  });

  m.def("parse_action_string", [](const std::string& s) {
    std::string err;
    auto st = parse_action_string(s, {}, &err);
    if (!st) throw py::value_error(err);
    return *st;
  });

  py::class_<BlueprintPolicy>(m, "BlueprintPolicy")
      .def(py::init([](const std::string& blueprint_dir, const std::string& abstraction_dir,
                       const std::string& betting) {
             try {
               return BlueprintPolicy::load(blueprint_dir, abstraction_dir,
                                            BettingAbstraction::preset(betting));
             } catch (const std::invalid_argument& e) {
               throw py::value_error(e.what());
             }
           }),
           py::arg("blueprint_dir"), py::arg("abstraction_dir"), py::arg("betting"))
      .def("act",
           [](const BlueprintPolicy& p, const HandState& st, const std::vector<int>& hole,
              const std::vector<int>& board, uint64_t seed) {
             auto h = to_cards(hole), b = to_cards(board);
             require_size(h, 2, "hole");
             std::mt19937_64 rng(seed);
             return p.act(st, h.data(), b.empty() ? nullptr : b.data(), rng).str();
           },
           py::arg("state"), py::arg("hole"), py::arg("board"), py::arg("seed"))
      .def("action_probs",
           [](const BlueprintPolicy& p, const HandState& st, const std::vector<int>& hole,
              const std::vector<int>& board) {
             auto h = to_cards(hole), b = to_cards(board);
             require_size(h, 2, "hole");
             py::dict d;
             for (const auto& [a, prob] : p.action_probs(st, h.data(), b.empty() ? nullptr : b.data()))
               d[py::str(a.str())] = prob;
             return d;
           },
           py::arg("state"), py::arg("hole"), py::arg("board"))
      .def("range_probs",
           [](const BlueprintPolicy& p, const HandState& st, const std::vector<int>& board,
              const std::string& token) {
             auto b = to_cards(board);
             auto a = Action::parse(token);
             if (!a) throw py::value_error("bad action token: " + token);
             py::gil_scoped_release release;
             return p.range_probs(st, b.empty() ? nullptr : b.data(), *a);
           },
           py::arg("state"), py::arg("board"), py::arg("token"))
      .def("translated_range_probs",
           [](const BlueprintPolicy& p, const HandState& st, const std::vector<int>& board,
              const std::string& token) {
             auto b = to_cards(board);
             auto a = Action::parse(token);
             if (!a) throw py::value_error("bad action token: " + token);
             py::gil_scoped_release release;
             return p.translated_range_probs(st, b.empty() ? nullptr : b.data(), *a);
           },
           py::arg("state"), py::arg("board"), py::arg("token"))
      .def("inspect",
           [](const BlueprintPolicy& p, const HandState& st, const std::vector<int>& hole,
              const std::vector<int>& board) {
             auto h = to_cards(hole), b = to_cards(board);
             require_size(h, 2, "hole");
             const auto info = p.inspect(st, h.data(), b.empty() ? nullptr : b.data());
             py::dict d;
             d["node_id"] = info.node_id;
             d["bucket_id"] = info.bucket_id;
             d["num_buckets"] = info.num_buckets;
             d["fallback"] = info.fallback;
             py::dict tr;
             tr["triggered"] = info.translation.triggered;
             tr["real_token"] = info.translation.real_token;
             tr["real_frac"] = info.translation.real_frac;
             tr["low_frac"] = info.translation.low_frac;
             tr["low_to"] = info.translation.low_to;
             tr["low_prob"] = info.translation.low_prob;
             tr["high_frac"] = info.translation.high_frac;
             tr["high_to"] = info.translation.high_to;
             tr["high_prob"] = info.translation.high_prob;
             d["translation"] = tr;
             py::dict raw_d, pur_d;
             for (const auto& [a, pr] : info.raw_probs) raw_d[py::str(a.str())] = pr;
             for (const auto& [a, pr] : info.probs) pur_d[py::str(a.str())] = pr;
             d["raw_probs"] = raw_d;
             d["probs"] = pur_d;
             return d;
           },
           py::arg("state"), py::arg("hole"), py::arg("board"))
      .def("rollout_action_evs",
           [](const BlueprintPolicy& p, const HandState& st, const std::vector<int>& hole,
              const std::vector<int>& board, const std::vector<float>& opp_range,
              int num_rollouts, uint64_t seed) {
             auto h = to_cards(hole), b = to_cards(board);
             require_size(h, 2, "hole");
             std::vector<ActionRolloutStats> stats;
             {
               py::gil_scoped_release release;
               stats = p.rollout_action_evs(st, h.data(), b.empty() ? nullptr : b.data(),
                                            opp_range, num_rollouts, seed);
             }
             py::list out;
             for (const auto& s : stats) {
               py::dict row;
               row["token"] = s.action.str();
               row["ev_bb"] = s.ev_bb;
               row["win_pct"] = s.win_pct;
               row["fold_eq_pct"] = s.fold_eq_pct;
               row["showdown_eq_pct"] = s.showdown_eq_pct;
               out.append(row);
             }
             return out;
           },
           py::arg("state"), py::arg("hole"), py::arg("board"), py::arg("opp_range"),
           py::arg("num_rollouts") = 1000, py::arg("seed") = 1)
      .def("set_purify_threshold", &BlueprintPolicy::set_purify_threshold, py::arg("threshold"))
      .def("purify_threshold", &BlueprintPolicy::purify_threshold);

  py::class_<SearchPolicy>(m, "SearchPolicy")
      .def(py::init([](const BlueprintPolicy& bp, int iterations, std::vector<double> first_bet,
                       std::vector<double> raise, int max_raises, int turn_iterations,
                       bool multi_continuation, bool safe_resolving, int flop_iterations) {
             RiverSolverConfig cfg;
             cfg.iterations = iterations;
             cfg.first_bet = std::move(first_bet);
             cfg.raise = std::move(raise);
             cfg.max_raises = max_raises;
             cfg.safe_resolving = safe_resolving;
             TurnSolverConfig tc = default_turn_cfg(cfg);
             if (turn_iterations >= 0) tc.iterations = turn_iterations;
             tc.multi_continuation = multi_continuation;
             FlopSolverConfig fc = default_flop_cfg(cfg);
             if (flop_iterations >= 0) fc.iterations = flop_iterations;
             return std::make_unique<SearchPolicy>(bp, cfg, tc, fc);
           }),
           py::arg("blueprint"), py::arg("iterations") = RiverSolverConfig{}.iterations,
           py::arg("first_bet") = RiverSolverConfig{}.first_bet, py::arg("raise_") = RiverSolverConfig{}.raise,
           py::arg("max_raises") = RiverSolverConfig{}.max_raises,
           py::arg("turn_iterations") = -1, py::arg("multi_continuation") = true,
           py::arg("safe_resolving") = true, py::arg("flop_iterations") = -1,
           py::keep_alive<1, 2>())
      .def("act",
           [](const SearchPolicy& p, const HandState& st, const std::vector<int>& hole,
              const std::vector<int>& board, uint64_t seed) {
             auto h = to_cards(hole), b = to_cards(board);
             require_size(h, 2, "hole");
             std::mt19937_64 rng(seed);
             py::gil_scoped_release release;
             return p.act(st, h.data(), b.empty() ? nullptr : b.data(), rng).str();
           },
           py::arg("state"), py::arg("hole"), py::arg("board"), py::arg("seed"))
      .def("action_probs",
           [](const SearchPolicy& p, const HandState& st, const std::vector<int>& hole,
              const std::vector<int>& board) {
             auto h = to_cards(hole), b = to_cards(board);
             require_size(h, 2, "hole");
             std::vector<std::pair<Action, float>> probs;
             {
               py::gil_scoped_release release;
               probs = p.action_probs(st, h.data(), b.empty() ? nullptr : b.data());
             }
             py::dict d;
             for (const auto& [a, prob] : probs) d[py::str(a.str())] = prob;  // solver actions are distinct
             return d;
           },
           py::arg("state"), py::arg("hole"), py::arg("board"))
      .def("range_probs",
           [](const SearchPolicy& p, const HandState& st, const std::vector<int>& board,
              const std::string& token) {
             auto b = to_cards(board);
             auto a = Action::parse(token);
             if (!a) throw py::value_error("bad action token: " + token);
             py::gil_scoped_release release;
             return p.range_probs(st, b.empty() ? nullptr : b.data(), *a);
           },
           py::arg("state"), py::arg("board"), py::arg("token"))
      .def("bayesian_ranges",
           [](const SearchPolicy& p, const HandState& st, const std::vector<int>& board) {
             auto b = to_cards(board);
             py::gil_scoped_release release;
             const auto r = p.bayesian_ranges(st, b.empty() ? nullptr : b.data());
             return std::pair<std::vector<float>, std::vector<float>>(r[0], r[1]);
           },
           py::arg("state"), py::arg("board"))
      .def("inspect_river",
           [](const SearchPolicy& p, const HandState& st, const std::vector<int>& hole,
              const std::vector<int>& board) {
             auto h = to_cards(hole), b = to_cards(board);
             require_size(h, 2, "hole");
             require_size(b, 5, "board");
             SearchPolicy::RiverInspection info;
             {
               py::gil_scoped_release release;
               info = p.inspect_river(st, h.data(), b.data());
             }
             py::dict d;
             d["iterations"] = info.iterations;
             d["active_combos"] = info.active_combos;
             d["num_nodes"] = info.num_nodes;
             d["solve_ms"] = info.solve_ms;
             d["exploitability_chips"] = info.exploitability_chips;
             d["exploitability_pot_pct"] = info.exploitability_pot_pct;
             py::list acts;
             for (const auto& s : info.actions) {
               py::dict a;
               a["token"] = s.action.str();
               a["prob"] = s.prob;
               a["ev_bb"] = s.ev_bb;
               a["win_pct"] = s.win_pct;
               a["fold_eq_pct"] = s.fold_eq_pct;
               a["showdown_eq_pct"] = s.showdown_eq_pct;
               acts.append(a);
             }
             d["actions"] = acts;
             py::dict bp_d;
             for (const auto& [a, pr] : info.blueprint_probs) bp_d[py::str(a.str())] = pr;
             d["blueprint_probs"] = bp_d;
             py::list branches;
             for (const auto& cs : info.child_summaries) {
               py::dict b_d;
               b_d["branch"] = cs.branch.str();
               py::list resps;
               for (const auto& [ra, freq] : cs.responses) {
                 py::dict rd;
                 rd["token"] = ra.str();
                 rd["freq"] = freq;
                 resps.append(rd);
               }
               b_d["responses"] = resps;
               branches.append(b_d);
             }
             d["child_summaries"] = branches;
             return d;
           },
           py::arg("state"), py::arg("hole"), py::arg("board"));

  py::class_<MatchBotSpec>(m, "MatchBotSpec")
      .def_static("checkcall", []() { return MatchBotSpec{MatchBotSpec::Kind::CheckCall}; })
      .def_static("potbet", []() { return MatchBotSpec{MatchBotSpec::Kind::PotBet}; })
      .def_static("equity",
                  [](double threshold, int iters, uint64_t seed) {
                    MatchBotSpec s;
                    s.kind = MatchBotSpec::Kind::Equity;
                    s.equity_threshold = threshold;
                    s.equity_iters = iters;
                    s.seed = seed;
                    return s;
                  },
                  py::arg("threshold") = 0.6, py::arg("iters") = 2000, py::arg("seed") = 0)
      .def_static("blueprint",
                  [](const BlueprintPolicy& bp, uint64_t seed) {
                    MatchBotSpec s;
                    s.kind = MatchBotSpec::Kind::Blueprint;
                    s.blueprint = &bp;
                    s.seed = seed;
                    return s;
                  },
                  py::arg("blueprint"), py::arg("seed") = 0, py::keep_alive<0, 1>())
      .def_static("search",
                  [](const BlueprintPolicy& bp, int iterations, uint64_t seed, int turn_iterations,
                     bool multi_continuation, bool safe_resolving, int flop_iterations) {
                    MatchBotSpec s;
                    s.kind = MatchBotSpec::Kind::Search;
                    s.blueprint = &bp;
                    s.river_cfg.iterations = iterations;
                    s.river_cfg.safe_resolving = safe_resolving;
                    s.turn_cfg = default_turn_cfg(s.river_cfg);
                    if (turn_iterations >= 0) s.turn_cfg.iterations = turn_iterations;
                    s.turn_cfg.multi_continuation = multi_continuation;
                    s.flop_cfg = default_flop_cfg(s.river_cfg);
                    if (flop_iterations >= 0) s.flop_cfg.iterations = flop_iterations;
                    s.seed = seed;
                    return s;
                  },
                  py::arg("blueprint"), py::arg("iterations") = RiverSolverConfig{}.iterations,
                  py::arg("seed") = 0, py::arg("turn_iterations") = -1,
                  py::arg("multi_continuation") = true, py::arg("safe_resolving") = true,
                  py::arg("flop_iterations") = -1, py::keep_alive<0, 1>());

  m.def("play_mirrored",
        [](const MatchBotSpec& a, const MatchBotSpec& b, int deals, uint64_t seed, int threads) {
          MirroredMatchResult r;
          {
            py::gil_scoped_release release;
            r = play_mirrored_cpp(a, b, deals, seed, threads);
          }
          py::dict d;
          d["deals"] = r.deals;
          d["a_chips"] = r.a_chips;
          d["bb_per_100"] = r.bb_per_100;
          d["ci95"] = r.ci95;
          return d;
        },
        py::arg("a"), py::arg("b"), py::arg("deals"), py::arg("seed"), py::arg("threads") = 1);
}
