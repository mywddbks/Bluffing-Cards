// Unit tests for the server-authoritative rules engine.
// Build: g++ -std=c++17 -O2 -Ibackend/src backend/tests/engine_test.cpp backend/src/engine.cpp -o backend/bluff-engine-tests
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

#include "engine.hpp"

using bluff::ActionResult;
using bluff::Card;
using bluff::GameState;
using bluff::Json;
using bluff::PlayerSeed;

namespace {

int failures = 0;

void check(bool condition, const char* what) {
  if (!condition) {
    std::cerr << "FAIL: " << what << "\n";
    ++failures;
  }
}

GameState makeGame(int players, const std::string& seedTag) {
  std::vector<PlayerSeed> seeds;
  for (int i = 0; i < players; ++i) {
    seeds.push_back({"p" + std::to_string(i + 1), i, "P" + std::to_string(i + 1), false, ""});
  }
  return bluff::createGame(seeds, players, "TEST", 42, "p1", "p1", "g_" + seedTag);
}

Json playPayload(const std::string& id, const std::string& rank) {
  Json payload = Json::object();
  payload["cards"].push(id);
  payload["claim"]["rank"] = rank;
  payload["claim"]["count"] = 1;
  return payload;
}

void setSmallHands(GameState& game) {
  game.players[0].hand = {{"S-A", "A", "S"}, {"H-K", "K", "H"}};
  game.players[1].hand = {{"D-5", "5", "D"}, {"C-9", "9", "C"}};
  if (game.players.size() == 3) {
    game.players[2].hand = {{"S-3", "3", "S"}, {"H-7", "7", "H"}};
  }
}

void testDealAndRedaction() {
  GameState game = makeGame(3, "deal");
  check(game.players.size() == 3, "three players dealt");
  check(game.players[0].hand.size() == 18 && game.players[1].hand.size() == 18 &&
            game.players[2].hand.size() == 18,
        "54 cards split 18/18/18");
  check(game.history.size() >= 2, "initial game/round events");
  Json view = bluff::getView(game, "p1");
  check(view["players"].size() == 3, "view has all players");
  for (const auto& player : view["players"].asArray()) {
    check(!player.contains("hand") && !player.contains("cards"), "public player has no hand");
  }
  check(view["you"]["hand"].size() == 18, "own hand visible");
  check(view["round"]["lastPlay"].isNull(), "no last play before first action");
  check(view["players"][1]["cardCount"].asInt() == 18, "opponent only card count");
}

void testLeaderRestrictions() {
  GameState game = makeGame(2, "leader");
  ActionResult pass = bluff::applyAction(game, "p1", "pass", Json::object());
  check(!pass.ok && pass.error["code"].asString() == "CANNOT_PASS", "leader cannot pass");
  ActionResult challenge = bluff::applyAction(game, "p1", "challenge", Json::object());
  check(!challenge.ok && challenge.error["code"].asString() == "CANNOT_CHALLENGE",
        "leader cannot challenge");
  ActionResult mismatch = bluff::applyAction(game, "p1", "play", playPayload("X-NOT", "A"));
  check(!mismatch.ok, "card not in hand rejected");
  Json badCount = Json::object();
  badCount["cards"].push("S-A");
  badCount["claim"]["rank"] = "A";
  badCount["claim"]["count"] = 2;
  ActionResult count = bluff::applyAction(game, "p1", "play", badCount);
  check(!count.ok && count.error["code"].asString() == "CLAIM_COUNT_MISMATCH",
        "claim count must match cards");
  Json jokerClaim = playPayload("S-A", "SJ");
  ActionResult joker = bluff::applyAction(game, "p1", "play", jokerClaim);
  check(!joker.ok && joker.error["code"].asString() == "CLAIM_RANK_INVALID",
        "cannot claim a joker rank");
}

void testTruthfulChallenge() {
  GameState game = makeGame(2, "truth");
  setSmallHands(game);
  std::string card = game.players[0].hand[0].id;
  ActionResult play = bluff::applyAction(game, "p1", "play", playPayload(card, "A"));
  check(play.ok, "leader plays");
  check(game.turnId == "p2" && game.round->lastPlay.has_value(), "turn passes");
  check(game.round->lastPlay->cards.size() == 1, "server keeps real cards internally");
  ActionResult challenge = bluff::applyAction(game, "p2", "challenge", Json::object());
  check(challenge.ok, "challenge is accepted");
  check(game.players[1].hand.size() == 3, "truthful challenger collects the pile");
  check(game.round.has_value() && game.round->number == 2 && game.round->leaderId == "p1",
        "round 2 leader is next active after collector");
  bool sawReveal = false;
  for (const auto& event : challenge.events) {
    if (event["type"].asString() == "reveal") {
      sawReveal = true;
      check(event["cards"].size() == 1, "reveal exposes only challenged group");
      check(event["truthful"].asBool(), "truthful result");
    }
  }
  check(sawReveal, "challenge emits reveal");
}

void testLieChallenge() {
  GameState game = makeGame(2, "lie");
  setSmallHands(game);
  ActionResult play = bluff::applyAction(game, "p1", "play", playPayload("H-K", "A"));
  check(play.ok, "leader can bluff");
  ActionResult challenge = bluff::applyAction(game, "p2", "challenge", Json::object());
  check(challenge.ok, "challenge accepted");
  check(game.players[0].hand.size() == 2, "liar collects the pile");
  check(game.round.has_value() && game.round->leaderId == "p2", "collector's next player leads");
  bool saw = false;
  for (const auto& event : challenge.events) {
    if (event["type"].asString() == "reveal") {
      saw = true;
      check(!event["truthful"].asBool(), "lie is exposed");
    }
  }
  check(saw, "reveal on lie");
}

void testTwoPassesEndRound() {
  GameState game = makeGame(2, "passes");
  setSmallHands(game);
  std::string card = game.players[0].hand[0].id;
  check(bluff::applyAction(game, "p1", "play", playPayload(card, "A")).ok, "play for pass test");
  check(bluff::applyAction(game, "p2", "pass", Json::object()).ok, "p2 first pass");
  check(bluff::applyAction(game, "p1", "pass", Json::object()).ok, "p1 first pass");
  check(game.round->stage == "finalConfirm", "all active passed once -> finalConfirm");
  check(bluff::applyAction(game, "p2", "pass", Json::object()).ok, "p2 final pass");
  check(bluff::applyAction(game, "p1", "pass", Json::object()).ok, "p1 final pass");
  check(game.round.has_value() && game.round->number == 2, "round advances after all pass");
  check(game.round->leaderId == "p2", "last player's next active leads");
  check(game.round->pile.empty(), "discarded pile cleared");
}

void testPendingLocksAndGameOver() {
  GameState game = makeGame(2, "pending");
  game.players[0].hand = {{"S-A", "A", "S"}};
  game.players[1].hand = {{"D-5", "5", "D"}, {"C-9", "9", "C"}};
  check(bluff::applyAction(game, "p1", "play", playPayload("S-A", "A")).ok, "last card play");
  check(game.players[0].status == bluff::PlayerStatus::Pending, "last card is pending");
  check(bluff::applyAction(game, "p2", "pass", Json::object()).ok, "p2 first pass");
  check(bluff::applyAction(game, "p2", "pass", Json::object()).ok, "p2 final pass");
  check(game.phase == "finished", "2P ends after one rank locked");
  check(game.players[0].rank == 1 && game.players[1].rank == 2, "ranks assigned");
  check(game.result.has_value() && game.result->winnerId == "p1", "winner recorded");
  Json view = bluff::getView(game, "p1");
  check(view["phase"].asString() == "finished", "finished view");
  check(view["you"]["hand"].size() == 0, "finished hand empty");
}

void testTurnAndErrors() {
  GameState game = makeGame(3, "errors");
  setSmallHands(game);
  std::string card = game.players[0].hand[0].id;
  check(bluff::applyAction(game, "p1", "play", playPayload(card, "A")).ok, "p1 plays");
  ActionResult notTurn = bluff::applyAction(game, "p3", "play", playPayload("S-3", "A"));
  check(!notTurn.ok && notTurn.error["code"].asString() == "NOT_YOUR_TURN", "not your turn");
  ActionResult own = bluff::applyAction(game, "p1", "challenge", Json::object());
  check(!own.ok && own.error["code"].asString() == "NOT_YOUR_TURN", "challenge on other turn rejected");
  ActionResult wrongTarget = bluff::applyAction(game, "p2", "challenge",
                                                Json::object().set("targetPlayerId", "p3"));
  check(!wrongTarget.ok && wrongTarget.error["code"].asString() == "CANNOT_CHALLENGE",
        "challenge wrong target rejected");
  Json fixed = playPayload("D-5", "K");
  ActionResult wrongRank = bluff::applyAction(game, "p2", "play", fixed);
  check(!wrongRank.ok && wrongRank.error["code"].asString() == "CLAIM_RANK_INVALID",
        "follower must match claim rank");
}

void testSeqAndHistory() {
  GameState game = makeGame(2, "seq");
  setSmallHands(game);
  long long before = game.seq;
  std::string card = game.players[0].hand[0].id;
  check(bluff::applyAction(game, "p1", "play", playPayload(card, "A")).ok, "play increments seq");
  check(game.seq == before + 1, "seq increments exactly once");
  for (int i = 0; i < 260; ++i) {
    game.history.push_back(Json::object().set("id", "x"));
  }
  // getHistory is capped only when events are added; this sanity-checks the view contract.
  Json view = bluff::getView(game, "p1");
  check(view["history"].size() <= bluff::kMaxHistory, "history view capped at 200");
}

}  // namespace

int main() {
  testDealAndRedaction();
  testLeaderRestrictions();
  testTruthfulChallenge();
  testLieChallenge();
  testTwoPassesEndRound();
  testPendingLocksAndGameOver();
  testTurnAndErrors();
  testSeqAndHistory();
  if (failures != 0) {
    std::cerr << failures << " engine test(s) failed\n";
    return 1;
  }
  std::cout << "engine tests passed\n";
  return 0;
}
