// Server-authoritative bluff-card rules engine.
// The C++ port follows static/js/game/mock/engine.js and doc/api.md.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "json.hpp"

namespace bluff {

constexpr int kMaxHistory = 200;

enum class PlayerStatus { Active, Pending, Locked };

struct Card {
  std::string id;
  std::string rank;
  std::string suit;
};

struct Player {
  std::string playerId;
  int seat = 0;
  std::string name;
  bool isAI = false;
  std::string persona;
  std::vector<Card> hand;
  PlayerStatus status = PlayerStatus::Active;
  int rank = 0;  // 0 means not ranked
  bool ready = false;
  bool connected = true;
  bool isHost = false;
};

struct LastPlay {
  std::string playerId;
  int seat = 0;
  int count = 0;
  std::string claimRank;
  std::vector<Card> cards;  // internal only, never serialized in public view
  std::string at;
};

struct Round {
  int number = 1;
  std::string leaderId;
  std::string claimRank;
  std::string lastPlayerId;
  std::optional<LastPlay> lastPlay;
  std::vector<Card> pile;
  std::string stage = "normal";
  std::unordered_map<std::string, int> passCounts;
  std::vector<std::string> emptyOrder;
  std::string startedAt;
};

struct RankEntry {
  std::string playerId;
  int seat = 0;
  std::string name;
  int rank = 0;
};

struct GameResult {
  std::vector<RankEntry> ranking;
  std::string winnerId;
  std::string reason = "normal";
  std::string endedAt;
};

struct GameState {
  std::string roomCode;
  std::string gameId;
  int maxPlayers = 2;
  std::string phase = "playing";
  long long seq = 1;
  std::string hostId;
  std::vector<Player> players;
  std::string turnId;
  std::optional<Round> round;
  std::optional<GameResult> result;
  std::vector<Json> history;
  bool historyTruncated = false;
  int eventCounter = 0;
  std::string createdAt;
  std::string updatedAt;
};

struct PlayerSeed {
  std::string playerId;
  int seat = 0;
  std::string name;
  bool isAI = false;
  std::string persona;
};

struct ActionResult {
  bool ok = false;
  Json error;      // set when !ok
  std::vector<Json> events;
};

std::string nowIso();
std::string statusToString(PlayerStatus status);
PlayerStatus statusFromString(const std::string& status);

std::vector<Card> createDeck();
void sortHand(std::vector<Card>& hand);
bool isJoker(const Card& card);
bool isWild(const Card& card);
bool isClaimRank(const std::string& rank);
std::string rankLabel(const std::string& rank);
Json cardToJson(const Card& card);

GameState createGame(const std::vector<PlayerSeed>& players,
                     int maxPlayers,
                     const std::string& roomCode,
                     std::uint32_t seed,
                     const std::string& firstLeaderId,
                     const std::string& hostId,
                     const std::string& gameId);

Json getActions(const GameState& state, const std::string& playerId);
Json getView(const GameState& state, const std::string& playerId);
ActionResult applyAction(GameState& state,
                         const std::string& playerId,
                         const std::string& type,
                         const Json& payload);

Json makeError(const std::string& code,
               const std::string& message,
               const Json& details = Json());

}  // namespace bluff
