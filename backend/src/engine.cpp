#include "engine.hpp"

#include <algorithm>
#include <chrono>
#include <ctime>
#include <cstddef>
#include <iomanip>
#include <random>
#include <set>
#include <sstream>
#include <stdexcept>
#include <unordered_set>

namespace bluff {
namespace {

const std::vector<std::string> kRanks = {
    "A", "2", "3", "4", "5", "6", "7", "8", "9", "10", "J", "Q", "K"};
const std::vector<std::string> kSuits = {"S", "H", "D", "C"};
const std::vector<std::string> kPersonas = {"steady", "balanced", "bluffer"};
constexpr int kMaxRank = 999;

int rankOrder(const std::string& rank) {
  if (rank == "SJ") return 13;
  if (rank == "BJ") return 14;
  for (std::size_t i = 0; i < kRanks.size(); ++i) {
    if (kRanks[i] == rank) return static_cast<int>(i);
  }
  return 99;
}

int suitOrder(const std::string& suit) {
  for (std::size_t i = 0; i < kSuits.size(); ++i) {
    if (kSuits[i] == suit) return static_cast<int>(i);
  }
  return 4;
}

Player* playerById(GameState& state, const std::string& id) {
  for (auto& player : state.players) {
    if (player.playerId == id) return &player;
  }
  return nullptr;
}

const Player* playerById(const GameState& state, const std::string& id) {
  for (const auto& player : state.players) {
    if (player.playerId == id) return &player;
  }
  return nullptr;
}

Player* playerBySeat(GameState& state, int seat) {
  for (auto& player : state.players) {
    if (player.seat == seat) return &player;
  }
  return nullptr;
}

std::vector<const Player*> activePlayers(const GameState& state) {
  std::vector<const Player*> result;
  for (const auto& player : state.players) {
    if (player.status == PlayerStatus::Active) result.push_back(&player);
  }
  return result;
}

Player* nextActive(GameState& state, int fromSeat) {
  const int count = static_cast<int>(state.players.size());
  for (int step = 1; step <= count; ++step) {
    int seat = (fromSeat + step) % count;
    Player* player = playerBySeat(state, seat);
    if (player && player->status == PlayerStatus::Active) return player;
  }
  return nullptr;
}

Player* firstActive(GameState& state) {
  for (auto& player : state.players) {
    if (player.status == PlayerStatus::Active) return &player;
  }
  return nullptr;
}

bool allActivePassed(const GameState& state, int count) {
  const auto active = activePlayers(state);
  if (active.empty()) return true;
  const Round& round = *state.round;
  for (const Player* player : active) {
    auto it = round.passCounts.find(player->playerId);
    int passes = it == round.passCounts.end() ? 0 : it->second;
    if (passes < count) return false;
  }
  return true;
}

void resetPassCounts(GameState& state) {
  state.round->passCounts.clear();
  for (const auto& player : state.players) {
    state.round->passCounts[player.playerId] = 0;
  }
  state.round->stage = "normal";
}

Player* nextUnconfirmed(GameState& state, int fromSeat) {
  const int count = static_cast<int>(state.players.size());
  Round& round = *state.round;
  for (int step = 1; step <= count; ++step) {
    int seat = (fromSeat + step) % count;
    Player* player = playerBySeat(state, seat);
    if (!player || player->status != PlayerStatus::Active) continue;
    auto it = round.passCounts.find(player->playerId);
    int passes = it == round.passCounts.end() ? 0 : it->second;
    if (passes < 2) return player;
  }
  return nullptr;
}

Json addEvent(GameState& state,
              std::vector<Json>* events,
              const std::string& type,
              Json fields = Json::object()) {
  state.eventCounter += 1;
  Json event = Json::object();
  event.set("id", Json("h_" + std::to_string(state.eventCounter)));
  event.set("type", Json(type));
  event.set("at", Json(nowIso()));
  if (fields.isObject()) {
    for (const auto& entry : fields.asObject()) {
      event.set(entry.first, entry.second);
    }
  }
  state.history.push_back(event);
  if (state.history.size() > static_cast<std::size_t>(kMaxHistory)) {
    state.history.erase(state.history.begin(),
                        state.history.begin() + static_cast<std::ptrdiff_t>(
                                                  state.history.size() - kMaxHistory));
    state.historyTruncated = true;
  }
  if (events) events->push_back(event);
  return event;
}

Json makePlayerRef(const Player& player) {
  Json value = Json::object();
  value.set("playerId", Json(player.playerId));
  value.set("seat", Json(player.seat));
  value.set("name", Json(player.name));
  return value;
}

std::vector<RankEntry> publicRanking(const GameState& state) {
  std::vector<RankEntry> entries;
  for (const auto& player : state.players) {
    RankEntry entry;
    entry.playerId = player.playerId;
    entry.seat = player.seat;
    entry.name = player.name;
    entry.rank = player.rank;
    entries.push_back(entry);
  }
  std::sort(entries.begin(), entries.end(), [](const RankEntry& a, const RankEntry& b) {
    int ar = a.rank > 0 ? a.rank : kMaxRank;
    int br = b.rank > 0 ? b.rank : kMaxRank;
    return ar < br || (ar == br && a.seat < b.seat);
  });
  return entries;
}

Json rankingToJson(const std::vector<RankEntry>& ranking) {
  Json array = Json::array();
  for (const auto& entry : ranking) {
    Json item = Json::object();
    item.set("playerId", Json(entry.playerId));
    item.set("seat", Json(entry.seat));
    item.set("name", Json(entry.name));
    if (entry.rank > 0) item.set("rank", Json(entry.rank));
    else item.set("rank", Json());
    array.push(item);
  }
  return array;
}

void finishGame(GameState& state,
                std::vector<Json>* events,
                const std::string& reason,
                int discardedCount) {
  std::vector<RankEntry> ranking = publicRanking(state);
  const RankEntry* winner = nullptr;
  for (const auto& entry : ranking) {
    if (entry.rank == 1) {
      winner = &entry;
      break;
    }
  }
  const int endingNumber = state.round ? state.round->number : 0;
  state.phase = "finished";
  state.turnId.clear();
  state.round.reset();
  GameResult result;
  result.ranking = ranking;
  result.winnerId = winner ? winner->playerId : (ranking.empty() ? "" : ranking.front().playerId);
  result.reason = "normal";
  result.endedAt = nowIso();
  state.result = result;
  Json roundEnded = Json::object();
  roundEnded.set("reason", Json(reason));
  roundEnded.set("nextLeaderId", Json());
  roundEnded.set("discardedCount", Json(discardedCount));
  if (endingNumber > 0) roundEnded.set("roundNumber", Json(endingNumber));
  addEvent(state, events, "roundEnded", roundEnded);
  Json gameOver = Json::object();
  gameOver.set("ranking", rankingToJson(ranking));
  gameOver.set("winnerId", Json(result.winnerId));
  addEvent(state, events, "gameOver", gameOver);
  state.updatedAt = nowIso();
}

void finishRound(GameState& state,
                 std::vector<Json>* events,
                 const std::string& reason,
                 const std::string& collectorId,
                 const std::string& nextLeaderAfter,
                 int discardedCount) {
  if (!state.round) return;
  Round& round = *state.round;
  const int endingNumber = round.number;

  std::vector<Player*> pending;
  for (auto& player : state.players) {
    if (player.status == PlayerStatus::Pending && player.hand.empty()) pending.push_back(&player);
  }
  std::sort(pending.begin(), pending.end(), [&round](const Player* a, const Player* b) {
    auto ia = std::find(round.emptyOrder.begin(), round.emptyOrder.end(), a->playerId);
    auto ib = std::find(round.emptyOrder.begin(), round.emptyOrder.end(), b->playerId);
    bool hasA = ia != round.emptyOrder.end();
    bool hasB = ib != round.emptyOrder.end();
    if (hasA || hasB) {
      int sa = hasA ? static_cast<int>(std::distance(round.emptyOrder.begin(), ia)) : kMaxRank;
      int sb = hasB ? static_cast<int>(std::distance(round.emptyOrder.begin(), ib)) : kMaxRank;
      if (sa != sb) return sa < sb;
    }
    return a->seat < b->seat;
  });

  int nextRank = 1;
  for (const auto& player : state.players) {
    if (player.rank > 0) ++nextRank;
  }
  for (Player* player : pending) {
    player->status = PlayerStatus::Locked;
    player->rank = nextRank;
    ++nextRank;
    Json locked = makePlayerRef(*player);
    locked.set("rank", Json(player->rank));
    locked.set("reason", Json("roundEnd"));
    addEvent(state, events, "rankLocked", locked);
  }

  int lockedCount = 0;
  for (const auto& player : state.players) {
    if (player.status == PlayerStatus::Locked) ++lockedCount;
  }
  const bool shouldEnd = state.maxPlayers == 2 ? lockedCount >= 1 : lockedCount >= 2;

  if (shouldEnd) {
    std::vector<Player*> remaining;
    for (auto& player : state.players) {
      if (player.rank == 0) remaining.push_back(&player);
    }
    std::sort(remaining.begin(), remaining.end(), [](const Player* a, const Player* b) {
      return a->seat < b->seat;
    });
    for (Player* player : remaining) {
      player->status = PlayerStatus::Locked;
      player->rank = nextRank;
      ++nextRank;
      Json locked = makePlayerRef(*player);
      locked.set("rank", Json(player->rank));
      locked.set("reason", Json("remaining"));
      addEvent(state, events, "rankLocked", locked);
    }
    std::vector<RankEntry> ranking = publicRanking(state);
    const RankEntry* winner = nullptr;
    for (const auto& entry : ranking) {
      if (entry.rank == 1) {
        winner = &entry;
        break;
      }
    }
    state.phase = "finished";
    state.turnId.clear();
    state.round.reset();
    GameResult result;
    result.ranking = ranking;
    result.winnerId = winner ? winner->playerId : (ranking.empty() ? "" : ranking.front().playerId);
    result.reason = "normal";
    result.endedAt = nowIso();
    state.result = result;
    Json roundEnded = Json::object();
    roundEnded.set("roundNumber", Json(endingNumber));
    roundEnded.set("reason", Json(reason));
    roundEnded.set("nextLeaderId", Json());
    roundEnded.set("discardedCount", Json(discardedCount));
    addEvent(state, events, "roundEnded", roundEnded);
    Json gameOver = Json::object();
    gameOver.set("ranking", rankingToJson(ranking));
    gameOver.set("winnerId", Json(result.winnerId));
    addEvent(state, events, "gameOver", gameOver);
    state.updatedAt = nowIso();
    return;
  }

  if (!state.round) return;
  Round& current = *state.round;
  std::string afterPlayer = collectorId;
  if (afterPlayer.empty()) afterPlayer = nextLeaderAfter;
  if (afterPlayer.empty()) afterPlayer = current.lastPlayerId;
  if (afterPlayer.empty()) afterPlayer = current.leaderId;
  Player* nextLeader = nullptr;
  Player* after = playerById(state, afterPlayer);
  if (after) nextLeader = nextActive(state, after->seat);
  if (!nextLeader) nextLeader = firstActive(state);
  if (!nextLeader) {
    // Defensive fallback: no one can continue; finish the game cleanly.
    for (auto& player : state.players) {
      if (player.rank == 0) {
        player.status = PlayerStatus::Locked;
        player.rank = nextRank++;
      }
    }
    finishGame(state, events, reason, discardedCount);
    return;
  }

  Json roundEnded = Json::object();
  roundEnded.set("roundNumber", Json(endingNumber));
  roundEnded.set("reason", Json(reason));
  roundEnded.set("nextLeaderId", Json(nextLeader->playerId));
  roundEnded.set("discardedCount", Json(discardedCount));
  addEvent(state, events, "roundEnded", roundEnded);

  Round newRound;
  newRound.number = endingNumber + 1;
  newRound.leaderId = nextLeader->playerId;
  newRound.stage = "normal";
  newRound.startedAt = nowIso();
  for (const auto& player : state.players) newRound.passCounts[player.playerId] = 0;
  state.round = newRound;
  state.turnId = nextLeader->playerId;
  Json started = Json::object();
  started.set("number", Json(newRound.number));
  started.set("leaderId", Json(nextLeader->playerId));
  started.set("claimRank", Json());
  addEvent(state, events, "roundStarted", started);
  state.updatedAt = nowIso();
}

int collectPile(Round& round, Player& collector) {
  int count = static_cast<int>(round.pile.size());
  if (count > 0) {
    collector.hand.insert(collector.hand.end(), round.pile.begin(), round.pile.end());
    round.pile.clear();
    sortHand(collector.hand);
  }
  if (collector.status == PlayerStatus::Pending) {
    collector.status = PlayerStatus::Active;
    auto it = std::find(round.emptyOrder.begin(), round.emptyOrder.end(), collector.playerId);
    if (it != round.emptyOrder.end()) round.emptyOrder.erase(it);
  }
  return count;
}

bool specialPass(const GameState& state, const Player& player) {
  if (state.maxPlayers != 2) return false;
  if (player.hand.size() != 1) return false;
  if (!state.round || state.round->claimRank.empty() || !state.round->lastPlay) return false;
  if (state.round->lastPlay->playerId == player.playerId) return false;
  const Card& only = player.hand.front();
  return !isWild(only) && only.rank != state.round->claimRank;
}

std::string turnReason(const GameState& state, const Player& player) {
  if (state.phase == "finished") return "游戏已结束";
  if (state.turnId.empty()) return "等待结算";
  if (player.status == PlayerStatus::Pending) return "你已出完手牌，等待本轮结算";
  if (player.status == PlayerStatus::Locked) return "你已完成排名";
  if (state.turnId != player.playerId) return "还没轮到你";
  return "";
}

Json fail(const std::string& code,
          const std::string& message,
          Json details = Json()) {
  Json error = Json::object();
  error.set("code", Json(code));
  error.set("message", Json(message));
  if (!details.isNull()) error.set("details", details);
  return error;
}

bool validatePlay(const GameState& state,
                  const Player& player,
                  const Json& payload,
                  std::vector<Card>& cards,
                  std::string& claimRank,
                  Json& error) {
  if (!payload.isObject() || !payload["cards"].isArray() || !payload["claim"].isObject()) {
    error = fail("INVALID_PLAY", "出牌必须包含牌和宣称");
    return false;
  }
  const Json& claim = payload["claim"];
  if (!claim["rank"].isString() || !isClaimRank(claim["rank"].asString())) {
    error = fail("CLAIM_RANK_INVALID", "宣称牌面必须是 A～K");
    return false;
  }
  claimRank = claim["rank"].asString();
  const Json& cardIds = payload["cards"];
  if (cardIds.size() == 0) {
    error = fail("INVALID_PLAY", "至少选择一张牌");
    return false;
  }
  if (static_cast<int>(cardIds.size()) > static_cast<int>(player.hand.size())) {
    error = fail("INVALID_PLAY", "选择的牌超过手牌数量");
    return false;
  }
  if (claim["count"].asInt() != static_cast<long long>(cardIds.size())) {
    error = fail("CLAIM_COUNT_MISMATCH", "宣称数量必须等于实际出牌数量");
    return false;
  }

  std::unordered_set<std::string> ids;
  for (const auto& idValue : cardIds.asArray()) {
    if (!idValue.isString()) {
      error = fail("INVALID_PLAY", "牌 ID 必须是字符串");
      return false;
    }
    const std::string id = idValue.asString();
    if (!ids.insert(id).second) {
      error = fail("INVALID_PLAY", "不能重复选择同一张牌");
      return false;
    }
    auto it = std::find_if(player.hand.begin(), player.hand.end(),
                           [&id](const Card& card) { return card.id == id; });
    if (it == player.hand.end()) {
      Json details = Json::object();
      details.set("cardId", Json(id));
      error = fail("CARD_NOT_IN_HAND", "选择的牌不在你的手牌中", details);
      return false;
    }
    cards.push_back(*it);
  }

  const Round& round = *state.round;
  if (round.claimRank.empty()) {
    if (round.leaderId != player.playerId) {
      error = fail("CANNOT_PLAY", "本轮先手尚未确定牌面");
      return false;
    }
    if (round.lastPlay) {
      error = fail("CANNOT_PLAY", "本轮牌面已锁定，必须跟牌");
      return false;
    }
  } else if (claimRank != round.claimRank) {
    Json details = Json::object();
    details.set("fixedRank", Json(round.claimRank));
    error = fail("CLAIM_RANK_INVALID", "本轮必须宣称 " + round.claimRank, details);
    return false;
  }
  return true;
}

}  // namespace

std::string nowIso() {
  using namespace std::chrono;
  auto now = system_clock::now();
  std::time_t seconds = system_clock::to_time_t(now);
  std::tm tm{};
#ifdef _WIN32
  gmtime_s(&tm, &seconds);
#else
  gmtime_r(&seconds, &tm);
#endif
  auto millis = duration_cast<milliseconds>(now.time_since_epoch()) % 1000;
  std::ostringstream out;
  out << std::put_time(&tm, "%Y-%m-%dT%H:%M:%S") << '.'
      << std::setw(3) << std::setfill('0') << millis.count() << 'Z';
  return out.str();
}

std::string statusToString(PlayerStatus status) {
  switch (status) {
    case PlayerStatus::Pending: return "pending";
    case PlayerStatus::Locked: return "locked";
    case PlayerStatus::Active:
    default: return "active";
  }
}

PlayerStatus statusFromString(const std::string& status) {
  if (status == "pending") return PlayerStatus::Pending;
  if (status == "locked") return PlayerStatus::Locked;
  return PlayerStatus::Active;
}

std::vector<Card> createDeck() {
  std::vector<Card> deck;
  for (const auto& suit : kSuits) {
    for (const auto& rank : kRanks) {
      deck.push_back(Card{suit + "-" + rank, rank, suit});
    }
  }
  deck.push_back(Card{"J-SJ", "SJ", "J"});
  deck.push_back(Card{"J-BJ", "BJ", "J"});
  return deck;
}

void sortHand(std::vector<Card>& hand) {
  std::sort(hand.begin(), hand.end(), [](const Card& a, const Card& b) {
    int ar = rankOrder(a.rank), br = rankOrder(b.rank);
    if (ar != br) return ar < br;
    int as = suitOrder(a.suit), bs = suitOrder(b.suit);
    if (as != bs) return as < bs;
    return a.id < b.id;
  });
}

bool isJoker(const Card& card) { return card.rank == "SJ" || card.rank == "BJ"; }
bool isWild(const Card& card) { return isJoker(card); }
bool isClaimRank(const std::string& rank) {
  return std::find(kRanks.begin(), kRanks.end(), rank) != kRanks.end();
}
std::string rankLabel(const std::string& rank) { return rank; }

Json cardToJson(const Card& card) {
  Json value = Json::object();
  value.set("id", Json(card.id));
  value.set("rank", Json(card.rank));
  value.set("suit", Json(card.suit));
  return value;
}

GameState createGame(const std::vector<PlayerSeed>& seeds,
                     int maxPlayers,
                     const std::string& roomCode,
                     std::uint32_t seed,
                     const std::string& firstLeaderId,
                     const std::string& hostId,
                     const std::string& gameId) {
  if (maxPlayers != 2 && maxPlayers != 3) throw std::runtime_error("当前版本仅支持 2～3 人");
  if (seeds.empty() || static_cast<int>(seeds.size()) != maxPlayers) {
    throw std::runtime_error("players.length 必须等于 maxPlayers");
  }

  std::vector<PlayerSeed> normalized = seeds;
  std::sort(normalized.begin(), normalized.end(),
            [](const PlayerSeed& a, const PlayerSeed& b) { return a.seat < b.seat; });
  std::unordered_set<std::string> ids;
  for (std::size_t i = 0; i < normalized.size(); ++i) {
    if (normalized[i].seat != static_cast<int>(i)) throw std::runtime_error("座位必须连续编号");
    if (!ids.insert(normalized[i].playerId).second) throw std::runtime_error("playerId 必须唯一");
  }

  std::uint32_t actualSeed = seed;
  if (actualSeed == 0) {
    std::random_device device;
    actualSeed = device();
  }
  std::mt19937 rng(actualSeed);
  std::vector<Card> deck = createDeck();
  std::shuffle(deck.begin(), deck.end(), rng);

  GameState state;
  state.roomCode = roomCode;
  state.maxPlayers = maxPlayers;
  state.phase = "playing";
  state.seq = 1;
  state.createdAt = nowIso();
  state.updatedAt = state.createdAt;
  state.gameId = gameId.empty() ? ("g_" + std::to_string(actualSeed)) : gameId;

  std::string host = hostId;
  bool hostFound = false;
  for (const auto& seedPlayer : normalized) {
    if (seedPlayer.playerId == host) hostFound = true;
  }
  if (!hostFound) {
    for (const auto& seedPlayer : normalized) {
      if (!seedPlayer.isAI) {
        host = seedPlayer.playerId;
        hostFound = true;
        break;
      }
    }
  }
  if (!hostFound) host = normalized.front().playerId;
  state.hostId = host;

  for (std::size_t i = 0; i < normalized.size(); ++i) {
    Player player;
    player.playerId = normalized[i].playerId;
    player.seat = normalized[i].seat;
    player.name = normalized[i].name.substr(0, 24);
    player.isAI = normalized[i].isAI;
    player.persona = normalized[i].persona;
    player.ready = true;
    player.connected = true;
    player.isHost = player.playerId == host;
    player.status = PlayerStatus::Active;
    player.rank = 0;
    state.players.push_back(std::move(player));
  }
  for (std::size_t i = 0; i < deck.size(); ++i) {
    state.players[i % state.players.size()].hand.push_back(deck[i]);
  }
  for (auto& player : state.players) sortHand(player.hand);

  std::string leader = firstLeaderId;
  bool leaderFound = false;
  for (const auto& player : state.players) {
    if (player.playerId == leader) leaderFound = true;
  }
  if (!leaderFound) {
    std::uniform_int_distribution<std::size_t> pick(0, state.players.size() - 1);
    leader = state.players[pick(rng)].playerId;
  }
  state.turnId = leader;

  Round round;
  round.number = 1;
  round.leaderId = leader;
  round.stage = "normal";
  round.startedAt = nowIso();
  for (const auto& player : state.players) round.passCounts[player.playerId] = 0;
  state.round = round;

  Json started = Json::object();
  started.set("gameId", Json(state.gameId));
  started.set("roomCode", Json(roomCode));
  started.set("maxPlayers", Json(maxPlayers));
  started.set("firstLeaderId", Json(leader));
  Json playerList = Json::array();
  for (const auto& player : state.players) {
    Json item = Json::object();
    item.set("playerId", Json(player.playerId));
    item.set("seat", Json(player.seat));
    item.set("name", Json(player.name));
    item.set("isAI", Json(player.isAI));
    playerList.push(item);
  }
  started.set("players", playerList);
  addEvent(state, nullptr, "gameStarted", started);
  Json roundStarted = Json::object();
  roundStarted.set("number", Json(1));
  roundStarted.set("leaderId", Json(leader));
  roundStarted.set("claimRank", Json());
  addEvent(state, nullptr, "roundStarted", roundStarted);
  return state;
}

Json getActions(const GameState& state, const std::string& playerId) {
  const Player* player = playerById(state, playerId);
  if (!player) return Json::object();
  if (state.phase == "finished") {
    Json result = Json::object();
    Json rematch = Json::object();
    bool isHost = state.hostId == playerId;
    rematch.set("allowed", Json(isHost));
    if (!isHost) rematch.set("reason", Json("只有房主可以再来一局"));
    result.set("rematch", rematch);
    return result;
  }
  if (state.phase != "playing" || !state.round) return Json::object();

  const Round& round = *state.round;
  const bool myTurn = state.turnId == playerId && player->status == PlayerStatus::Active;
  const std::string reason = turnReason(state, *player);
  const std::string& claimRank = round.claimRank;
  const bool mustPlay = claimRank.empty() && round.leaderId == playerId;
  const int passes = [&]() {
    auto it = round.passCounts.find(playerId);
    return it == round.passCounts.end() ? 0 : it->second;
  }();
  const bool special = specialPass(state, *player);

  Json result = Json::object();
  Json play = Json::object();
  play.set("allowed", Json(myTurn));
  play.set("claimMode", Json(claimRank.empty() ? "choose" : "fixed"));
  Json allowedRanks = Json::array();
  if (claimRank.empty()) {
    for (const auto& rank : kRanks) allowedRanks.push(Json(rank));
  } else {
    allowedRanks.push(Json(claimRank));
  }
  play.set("allowedRanks", allowedRanks);
  if (!claimRank.empty()) play.set("fixedRank", Json(claimRank));
  else play.set("fixedRank", Json());
  play.set("maxCards", Json(static_cast<long long>(player->hand.size())));
  play.set("mustPlay", Json(mustPlay));
  if (!myTurn && !reason.empty()) play.set("reason", Json(reason));
  result.set("play", play);

  const bool hasLastPlay = round.lastPlay.has_value();
  const bool challengeAllowed = myTurn && hasLastPlay &&
                                round.lastPlay->playerId != playerId;
  std::string challengeReason = reason;
  if (myTurn) {
    if (!hasLastPlay) challengeReason = "本轮还没有人出牌";
    else if (round.lastPlay->playerId == playerId) challengeReason = "不能揭牌自己的牌";
    else challengeReason.clear();
  }
  Json challenge = Json::object();
  challenge.set("allowed", Json(challengeAllowed));
  if (hasLastPlay) challenge.set("targetPlayerId", Json(round.lastPlay->playerId));
  else challenge.set("targetPlayerId", Json());
  if (!challengeAllowed && !challengeReason.empty()) {
    challenge.set("reason", Json(challengeReason));
  }
  result.set("challenge", challenge);

  std::string passReason = reason;
  if (myTurn) {
    if (mustPlay) passReason = "本轮先手必须出牌";
    else if (passes >= 2) passReason = "你已最终确认过牌";
    else passReason.clear();
  }
  std::string kind = "first";
  if (round.stage == "finalConfirm" && passes < 2) kind = "final";
  else if (special) kind = "special";
  Json pass = Json::object();
  pass.set("allowed", Json(myTurn && !mustPlay && passes < 2));
  pass.set("kind", Json(kind));
  pass.set("special", Json(special));
  if (!passReason.empty()) pass.set("reason", Json(passReason));
  result.set("pass", pass);
  return result;
}

Json getView(const GameState& state, const std::string& playerId) {
  const Player* me = playerById(state, playerId);
  if (!me) return Json();
  const Round* round = state.round ? &*state.round : nullptr;

  Json players = Json::array();
  std::vector<const Player*> sorted;
  for (const auto& player : state.players) sorted.push_back(&player);
  std::sort(sorted.begin(), sorted.end(), [](const Player* a, const Player* b) {
    return a->seat < b->seat;
  });
  for (const Player* player : sorted) {
    Json item = Json::object();
    item.set("playerId", Json(player->playerId));
    item.set("seat", Json(player->seat));
    item.set("name", Json(player->name));
    item.set("isAI", Json(player->isAI));
    item.set("isHost", Json(player->playerId == state.hostId));
    item.set("ready", Json(player->ready));
    item.set("connected", Json(player->connected));
    item.set("cardCount", Json(static_cast<long long>(player->hand.size())));
    item.set("status", Json(statusToString(player->status)));
    if (player->rank > 0) item.set("rank", Json(player->rank));
    else item.set("rank", Json());
    int passCount = 0;
    if (round) {
      auto it = round->passCounts.find(player->playerId);
      if (it != round->passCounts.end()) passCount = it->second;
    }
    item.set("passCount", Json(passCount));
    item.set("isTurn", Json(state.turnId == player->playerId));
    if (!player->persona.empty()) item.set("persona", Json(player->persona));
    players.push(item);
  }

  Json publicRound = Json();
  if (round) {
    publicRound = Json::object();
    publicRound.set("number", Json(round->number));
    publicRound.set("leaderId", Json(round->leaderId));
    if (round->claimRank.empty()) publicRound.set("claimRank", Json());
    else publicRound.set("claimRank", Json(round->claimRank));
    if (round->lastPlayerId.empty()) publicRound.set("lastPlayerId", Json());
    else publicRound.set("lastPlayerId", Json(round->lastPlayerId));
    if (round->lastPlay) {
      Json last = Json::object();
      last.set("playerId", Json(round->lastPlay->playerId));
      last.set("seat", Json(round->lastPlay->seat));
      last.set("count", Json(round->lastPlay->count));
      last.set("claimRank", Json(round->lastPlay->claimRank));
      last.set("at", Json(round->lastPlay->at));
      publicRound.set("lastPlay", last);
    } else {
      publicRound.set("lastPlay", Json());
    }
    publicRound.set("pileCount", Json(static_cast<long long>(round->pile.size())));
    publicRound.set("stage", Json(round->stage));
    publicRound.set("activeCount", Json(static_cast<long long>(activePlayers(state).size())));
    int confirmed = 0;
    for (const Player* player : activePlayers(state)) {
      auto it = round->passCounts.find(player->playerId);
      if (it != round->passCounts.end() && it->second >= 2) ++confirmed;
    }
    publicRound.set("confirmedCount", Json(confirmed));
  }

  Json you = Json::object();
  you.set("playerId", Json(me->playerId));
  you.set("seat", Json(me->seat));
  you.set("isHost", Json(state.hostId == me->playerId));
  Json hand = Json::array();
  if (state.phase == "playing") {
    std::vector<Card> sortedHand = me->hand;
    sortHand(sortedHand);
    for (const auto& card : sortedHand) hand.push(cardToJson(card));
  }
  you.set("hand", hand);
  you.set("actions", getActions(state, playerId));

  Json turn = Json();
  if (!state.turnId.empty()) {
    const Player* turnPlayer = playerById(state, state.turnId);
    if (turnPlayer) {
      turn = Json::object();
      turn.set("playerId", Json(turnPlayer->playerId));
      turn.set("seat", Json(turnPlayer->seat));
    }
  }

  Json result = Json();
  if (state.result) {
    result = Json::object();
    result.set("ranking", rankingToJson(state.result->ranking));
    result.set("winnerId", Json(state.result->winnerId));
    result.set("reason", Json(state.result->reason));
    result.set("endedAt", Json(state.result->endedAt));
  }

  Json history = Json::array();
  const std::size_t historyStart = state.history.size() > static_cast<std::size_t>(kMaxHistory)
                                       ? state.history.size() - static_cast<std::size_t>(kMaxHistory)
                                       : 0;
  for (std::size_t i = historyStart; i < state.history.size(); ++i) history.push(state.history[i]);

  Json view = Json::object();
  view.set("protocol", Json(1));
  view.set("roomCode", Json(state.roomCode));
  view.set("gameId", Json(state.gameId));
  view.set("maxPlayers", Json(state.maxPlayers));
  view.set("phase", Json(state.phase));
  view.set("serverTime", Json(nowIso()));
  view.set("hostId", Json(state.hostId));
  view.set("players", players);
  view.set("you", you);
  view.set("round", publicRound);
  view.set("turn", turn);
  view.set("result", result);
  view.set("history", history);
  view.set("historyTruncated", Json(state.historyTruncated || historyStart > 0));
  return view;
}

Json makeError(const std::string& code, const std::string& message, const Json& details) {
  return fail(code, message, details);
}

ActionResult applyAction(GameState& state,
                         const std::string& playerId,
                         const std::string& type,
                         const Json& payload) {
  ActionResult bad;
  bad.ok = false;
  if (state.phase != "playing" || !state.round) {
    bad.error = fail("GAME_NOT_STARTED", "游戏当前不在进行中");
    return bad;
  }
  Player* player = playerById(state, playerId);
  if (!player) {
    bad.error = fail("BAD_ACTION", "你不在当前对局中");
    return bad;
  }
  if (state.turnId != player->playerId) {
    Json details = Json::object();
    details.set("turnPlayerId", Json(state.turnId));
    bad.error = fail("NOT_YOUR_TURN", "还没轮到你", details);
    return bad;
  }
  if (player->status != PlayerStatus::Active) {
    bad.error = fail("CANNOT_PLAY", player->status == PlayerStatus::Pending
                                        ? "你已出完手牌，等待结算"
                                        : "你已完成排名");
    return bad;
  }

  Round& round = *state.round;
  std::vector<Json> events;
  if (type == "play") {
    std::vector<Card> cards;
    std::string claimRank;
    Json error;
    if (!validatePlay(state, *player, payload, cards, claimRank, error)) {
      bad.error = error;
      return bad;
    }
    std::unordered_set<std::string> ids;
    for (const auto& card : cards) ids.insert(card.id);
    player->hand.erase(
        std::remove_if(player->hand.begin(), player->hand.end(),
                       [&ids](const Card& card) { return ids.count(card.id) > 0; }),
        player->hand.end());

    if (round.claimRank.empty()) round.claimRank = claimRank;
    round.pile.insert(round.pile.end(), cards.begin(), cards.end());
    round.lastPlayerId = player->playerId;
    LastPlay last;
    last.playerId = player->playerId;
    last.seat = player->seat;
    last.count = static_cast<int>(cards.size());
    last.claimRank = claimRank;
    last.cards = cards;
    last.at = nowIso();
    round.lastPlay = last;
    resetPassCounts(state);

    const bool emptied = player->hand.empty();
    if (emptied) {
      player->status = PlayerStatus::Pending;
      round.emptyOrder.push_back(player->playerId);
    }

    Json played = makePlayerRef(*player);
    played.set("count", Json(last.count));
    played.set("claimRank", Json(claimRank));
    played.set("pileCount", Json(static_cast<long long>(round.pile.size())));
    played.set("handCount", Json(static_cast<long long>(player->hand.size())));
    addEvent(state, &events, "play", played);

    Player* next = nextActive(state, player->seat);
    if (!next) {
      finishRound(state, &events, "noActive", "", player->playerId,
                  static_cast<int>(round.pile.size()));
    } else {
      state.turnId = next->playerId;
    }
  } else if (type == "challenge") {
    if (!round.lastPlay) {
      bad.error = fail("CANNOT_CHALLENGE", "本轮还没有人出牌");
      return bad;
    }
    const LastPlay& last = *round.lastPlay;
    if (last.playerId == player->playerId) {
      bad.error = fail("CANNOT_CHALLENGE", "不能揭牌自己的牌");
      return bad;
    }
    if (payload["targetPlayerId"].isString() &&
        !payload["targetPlayerId"].asString().empty() &&
        payload["targetPlayerId"].asString() != last.playerId) {
      Json details = Json::object();
      details.set("targetPlayerId", Json(last.playerId));
      bad.error = fail("CANNOT_CHALLENGE", "只能揭牌本轮最后一组出牌", details);
      return bad;
    }
    Player* challenged = playerById(state, last.playerId);
    if (!challenged) {
      bad.error = fail("CANNOT_CHALLENGE", "找不到被揭牌玩家");
      return bad;
    }
    bool truthful = true;
    for (const auto& card : last.cards) {
      if (!isWild(card) && card.rank != round.claimRank) {
        truthful = false;
        break;
      }
    }
    Player* collector = truthful ? player : challenged;
    const int pileCount = static_cast<int>(round.pile.size());

    Json challengeEvent = Json::object();
    challengeEvent.set("challengerId", Json(player->playerId));
    challengeEvent.set("challengerSeat", Json(player->seat));
    challengeEvent.set("challengerName", Json(player->name));
    challengeEvent.set("targetPlayerId", Json(challenged->playerId));
    challengeEvent.set("targetSeat", Json(challenged->seat));
    challengeEvent.set("targetName", Json(challenged->name));
    challengeEvent.set("claimRank", Json(round.claimRank));
    challengeEvent.set("count", Json(last.count));
    challengeEvent.set("pileCount", Json(pileCount));
    addEvent(state, &events, "challenge", challengeEvent);

    Json revealEvent = Json::object();
    revealEvent.set("challengerId", Json(player->playerId));
    revealEvent.set("targetPlayerId", Json(challenged->playerId));
    revealEvent.set("claimRank", Json(round.claimRank));
    revealEvent.set("count", Json(last.count));
    revealEvent.set("truthful", Json(truthful));
    Json revealCards = Json::array();
    for (const auto& card : last.cards) revealCards.push(cardToJson(card));
    revealEvent.set("cards", revealCards);
    revealEvent.set("collectorId", Json(collector->playerId));
    addEvent(state, &events, "reveal", revealEvent);

    collectPile(round, *collector);
    Json collectEvent = Json::object();
    collectEvent.set("collectorId", Json(collector->playerId));
    collectEvent.set("collectorSeat", Json(collector->seat));
    collectEvent.set("collectorName", Json(collector->name));
    collectEvent.set("count", Json(pileCount));
    collectEvent.set("handCount", Json(static_cast<long long>(collector->hand.size())));
    collectEvent.set("truthful", Json(truthful));
    addEvent(state, &events, "collect", collectEvent);

    finishRound(state, &events, "challenge", collector->playerId, "", 0);
  } else if (type == "pass") {
    if (round.claimRank.empty() && round.leaderId == player->playerId) {
      bad.error = fail("CANNOT_PASS", "本轮先手必须出牌");
      return bad;
    }
    int passes = 0;
    auto it = round.passCounts.find(player->playerId);
    if (it != round.passCounts.end()) passes = it->second;
    if (passes >= 2) {
      bad.error = fail("CANNOT_PASS", "你已最终确认过牌");
      return bad;
    }
    round.passCounts[player->playerId] = passes + 1;
    const bool isSecond = passes + 1 >= 2;
    round.stage = allActivePassed(state, 1) ? "finalConfirm" : "normal";

    Json passEvent = makePlayerRef(*player);
    passEvent.set("passCount", Json(passes + 1));
    passEvent.set("stage", Json(round.stage));
    passEvent.set("final", Json(isSecond));
    addEvent(state, &events, "pass", passEvent);

    if (allActivePassed(state, 2)) {
      finishRound(state, &events, "allPassed", "", "", static_cast<int>(round.pile.size()));
    } else {
      Player* next = round.stage == "finalConfirm" ? nextUnconfirmed(state, player->seat)
                                                   : nextActive(state, player->seat);
      if (!next) {
        std::string after = round.lastPlayerId.empty() ? player->playerId : round.lastPlayerId;
        finishRound(state, &events, "noActive", "", after, static_cast<int>(round.pile.size()));
      } else {
        state.turnId = next->playerId;
      }
    }
  } else {
    bad.error = fail("UNSUPPORTED", "未知动作类型");
    return bad;
  }

  state.seq += 1;
  state.updatedAt = nowIso();
  ActionResult ok;
  ok.ok = true;
  ok.events = std::move(events);
  return ok;
}

}  // namespace bluff
