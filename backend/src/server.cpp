#include "server.hpp"

#include "engine.hpp"
#include "sha1_base64.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cctype>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <map>
#include <mutex>
#include <optional>
#include <random>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#ifdef _MSC_VER
#pragma comment(lib, "ws2_32.lib")
#endif
using socket_t = SOCKET;
constexpr socket_t kInvalidSocket = INVALID_SOCKET;
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
using socket_t = int;
constexpr socket_t kInvalidSocket = -1;
#endif

namespace bluff {
namespace {

constexpr int kHttpMaxHeader = 64 * 1024;
constexpr int kHttpMaxBody = 4 * 1024 * 1024;
constexpr int kWsMaxPayload = 1024 * 1024;
const std::string kWebSocketGuid = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";

std::string lowerAscii(std::string value) {
  std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) {
    return static_cast<char>(std::tolower(c));
  });
  return value;
}

std::string trim(const std::string& value) {
  std::size_t begin = 0;
  while (begin < value.size() && std::isspace(static_cast<unsigned char>(value[begin]))) ++begin;
  std::size_t end = value.size();
  while (end > begin && std::isspace(static_cast<unsigned char>(value[end - 1]))) --end;
  return value.substr(begin, end - begin);
}

std::string upperAscii(std::string value) {
  std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) {
    return static_cast<char>(std::toupper(c));
  });
  return value;
}

int hexValue(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

std::string urlDecode(const std::string& value) {
  std::string out;
  out.reserve(value.size());
  for (std::size_t i = 0; i < value.size(); ++i) {
    if (value[i] == '%' && i + 2 < value.size()) {
      int hi = hexValue(value[i + 1]);
      int lo = hexValue(value[i + 2]);
      if (hi >= 0 && lo >= 0) {
        out.push_back(static_cast<char>((hi << 4) | lo));
        i += 2;
        continue;
      }
    }
    if (value[i] == '+') out.push_back(' ');
    else out.push_back(value[i]);
  }
  return out;
}

std::map<std::string, std::string> parseQuery(const std::string& query) {
  std::map<std::string, std::string> result;
  std::size_t start = 0;
  while (start <= query.size()) {
    std::size_t end = query.find('&', start);
    if (end == std::string::npos) end = query.size();
    std::string part = query.substr(start, end - start);
    if (!part.empty()) {
      std::size_t equal = part.find('=');
      std::string key = equal == std::string::npos ? part : part.substr(0, equal);
      std::string value = equal == std::string::npos ? "" : part.substr(equal + 1);
      result[urlDecode(key)] = urlDecode(value);
    }
    if (end == query.size()) break;
    start = end + 1;
  }
  return result;
}

std::string truncateUtf8(const std::string& value, std::size_t maxChars) {
  std::size_t chars = 0;
  std::size_t i = 0;
  while (i < value.size()) {
    unsigned char c = static_cast<unsigned char>(value[i]);
    std::size_t width = 1;
    if ((c & 0x80) == 0) width = 1;
    else if ((c & 0xE0) == 0xC0) width = 2;
    else if ((c & 0xF0) == 0xE0) width = 3;
    else if ((c & 0xF8) == 0xF0) width = 4;
    if (i + width > value.size()) break;
    if (chars == maxChars) break;
    i += width;
    ++chars;
  }
  return value.substr(0, i);
}

bool socketValid(socket_t fd) { return fd != kInvalidSocket; }

void closeSocket(socket_t& fd) {
  if (!socketValid(fd)) return;
#ifdef _WIN32
  closesocket(fd);
#else
  ::close(fd);
#endif
  fd = kInvalidSocket;
}

bool sendAll(socket_t fd, const char* data, std::size_t length) {
  std::size_t offset = 0;
  while (offset < length) {
    int chunk = static_cast<int>(std::min<std::size_t>(length - offset, 65536));
#ifdef _WIN32
    int sent = ::send(fd, data + offset, chunk, 0);
#else
    int sent = static_cast<int>(::send(fd, data + offset, chunk, 0));
#endif
    if (sent <= 0) return false;
    offset += static_cast<std::size_t>(sent);
  }
  return true;
}

bool setReuseAddress(socket_t fd) {
  int yes = 1;
  return setsockopt(fd, SOL_SOCKET, SO_REUSEADDR,
                    reinterpret_cast<const char*>(&yes), sizeof(yes)) == 0;
}

std::string makeCode() {
  static const char alphabet[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
  std::random_device device;
  std::mt19937 rng(device());
  std::uniform_int_distribution<int> pick(0, static_cast<int>(sizeof(alphabet) - 2));
  std::string code;
  code.reserve(6);
  for (int i = 0; i < 6; ++i) code.push_back(alphabet[pick(rng)]);
  return code;
}

std::string encodeFrame(unsigned char opcode, const std::string& payload) {
  std::string frame;
  frame.push_back(static_cast<char>(0x80 | opcode));
  const std::size_t size = payload.size();
  if (size < 126) {
    frame.push_back(static_cast<char>(size));
  } else if (size <= 0xFFFF) {
    frame.push_back(static_cast<char>(126));
    frame.push_back(static_cast<char>((size >> 8) & 0xFF));
    frame.push_back(static_cast<char>(size & 0xFF));
  } else {
    frame.push_back(static_cast<char>(127));
    for (int shift = 56; shift >= 0; shift -= 8) {
      frame.push_back(static_cast<char>((static_cast<unsigned long long>(size) >> shift) & 0xFF));
    }
  }
  frame += payload;
  return frame;
}

std::string closePayload(int code, const std::string& reason) {
  std::string payload;
  payload.push_back(static_cast<char>((code >> 8) & 0xFF));
  payload.push_back(static_cast<char>(code & 0xFF));
  payload += reason.substr(0, 120);
  return payload;
}

std::string httpStatusText(int status) {
  switch (status) {
    case 101: return "Switching Protocols";
    case 200: return "OK";
    case 201: return "Created";
    case 204: return "No Content";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 409: return "Conflict";
    case 422: return "Unprocessable Entity";
    case 500: return "Internal Server Error";
    default: return "Error";
  }
}

struct HttpRequest {
  std::string method;
  std::string target;
  std::string path;
  std::string query;
  std::map<std::string, std::string> headers;
  std::string body;
  std::string leftover;
};

bool readHttpRequest(socket_t fd, HttpRequest& request, std::string& error) {
  std::string data;
  data.reserve(8192);
  char buffer[8192];
  std::size_t headerEnd = std::string::npos;
  while (headerEnd == std::string::npos) {
    int n = static_cast<int>(::recv(fd, buffer, sizeof(buffer), 0));
    if (n <= 0) {
      error = "连接在请求头完成前关闭";
      return false;
    }
    data.append(buffer, static_cast<std::size_t>(n));
    if (data.size() > static_cast<std::size_t>(kHttpMaxHeader)) {
      error = "请求头过大";
      return false;
    }
    headerEnd = data.find("\r\n\r\n");
  }

  std::string headerBlock = data.substr(0, headerEnd);
  std::vector<std::string> lines;
  std::size_t start = 0;
  while (start <= headerBlock.size()) {
    std::size_t end = headerBlock.find("\r\n", start);
    if (end == std::string::npos) end = headerBlock.size();
    lines.push_back(headerBlock.substr(start, end - start));
    if (end == headerBlock.size()) break;
    start = end + 2;
  }
  if (lines.empty()) {
    error = "空的 HTTP 请求";
    return false;
  }
  std::istringstream first(lines[0]);
  std::string version;
  if (!(first >> request.method >> request.target >> version)) {
    error = "HTTP 请求行无效";
    return false;
  }
  std::size_t question = request.target.find('?');
  request.path = question == std::string::npos ? request.target : request.target.substr(0, question);
  request.query = question == std::string::npos ? "" : request.target.substr(question + 1);
  request.path = urlDecode(request.path);
  for (std::size_t i = 1; i < lines.size(); ++i) {
    std::size_t colon = lines[i].find(':');
    if (colon == std::string::npos) continue;
    request.headers[lowerAscii(trim(lines[i].substr(0, colon)))] = trim(lines[i].substr(colon + 1));
  }

  std::size_t contentLength = 0;
  auto it = request.headers.find("content-length");
  if (it != request.headers.end()) {
    try {
      long long value = std::stoll(it->second);
      if (value < 0) throw std::runtime_error("bad length");
      contentLength = static_cast<std::size_t>(value);
    } catch (...) {
      error = "Content-Length 无效";
      return false;
    }
    if (contentLength > static_cast<std::size_t>(kHttpMaxBody)) {
      error = "请求体过大";
      return false;
    }
  }

  const std::size_t bodyStart = headerEnd + 4;
  const std::size_t total = bodyStart + contentLength;
  while (data.size() < total) {
    int n = static_cast<int>(::recv(fd, buffer, sizeof(buffer), 0));
    if (n <= 0) {
      error = "请求体不完整";
      return false;
    }
    data.append(buffer, static_cast<std::size_t>(n));
  }
  request.body = data.substr(bodyStart, contentLength);
  request.leftover = data.substr(total);
  return true;
}

void httpResponse(socket_t fd,
                  int status,
                  const std::string& contentType,
                  const std::string& body,
                  const std::string& extraHeaders = "") {
  std::ostringstream head;
  head << "HTTP/1.1 " << status << ' ' << httpStatusText(status) << "\r\n";
  head << "Content-Length: " << body.size() << "\r\n";
  if (!contentType.empty()) head << "Content-Type: " << contentType << "\r\n";
  head << "Connection: close\r\n";
  head << "Access-Control-Allow-Origin: *\r\n";
  head << "Access-Control-Allow-Methods: GET, POST, OPTIONS\r\n";
  head << "Access-Control-Allow-Headers: Content-Type\r\n";
  head << extraHeaders;
  head << "\r\n";
  const std::string header = head.str();
  sendAll(fd, header.data(), header.size());
  if (!body.empty()) sendAll(fd, body.data(), body.size());
}

void httpJson(socket_t fd, int status, const Json& value) {
  httpResponse(fd, status, "application/json; charset=utf-8", value.dump());
}

void httpError(socket_t fd, int status, const std::string& code, const std::string& message) {
  Json error = Json::object();
  Json detail = Json::object();
  detail.set("code", Json(code));
  detail.set("message", Json(message));
  error.set("error", detail);
  httpJson(fd, status, error);
}

std::string mimeType(const std::string& path) {
  auto ends = [&path](const char* suffix) {
    std::string s(suffix);
    if (path.size() < s.size()) return false;
    std::string tail = path.substr(path.size() - s.size());
    std::transform(tail.begin(), tail.end(), tail.begin(), [](unsigned char c) {
      return static_cast<char>(std::tolower(c));
    });
    return tail == s;
  };
  if (ends(".html")) return "text/html; charset=utf-8";
  if (ends(".css")) return "text/css; charset=utf-8";
  if (ends(".js") || ends(".mjs")) return "text/javascript; charset=utf-8";
  if (ends(".json")) return "application/json; charset=utf-8";
  if (ends(".svg")) return "image/svg+xml";
  if (ends(".png")) return "image/png";
  if (ends(".jpg") || ends(".jpeg")) return "image/jpeg";
  if (ends(".webp")) return "image/webp";
  if (ends(".ico")) return "image/x-icon";
  if (ends(".woff2")) return "font/woff2";
  return "application/octet-stream";
}

bool readFileBytes(const std::string& path, std::string& content) {
  std::ifstream file(path, std::ios::binary);
  if (!file) return false;
  std::ostringstream out;
  out << file.rdbuf();
  content = out.str();
  return true;
}

struct Connection : std::enable_shared_from_this<Connection> {
  socket_t fd = kInvalidSocket;
  std::mutex writeMutex;
  std::atomic<bool> closed{false};
  std::string roomCode;
  std::string playerId;
  std::string token;

  bool sendRaw(const std::string& data) {
    std::lock_guard<std::mutex> lock(writeMutex);
    if (closed.load()) return false;
    if (!sendAll(fd, data.data(), data.size())) {
      closed.store(true);
      return false;
    }
    return true;
  }

  void sendText(const std::string& text) {
    if (closed.load()) return;
    sendRaw(encodeFrame(0x1, text));
  }

  void sendClose(int code, const std::string& reason) {
    if (closed.load()) return;
    std::lock_guard<std::mutex> lock(writeMutex);
    if (closed.load()) return;
    const std::string frame = encodeFrame(0x8, closePayload(code, reason));
    sendAll(fd, frame.data(), frame.size());
    closed.store(true);
    closeSocket(fd);
  }

  void closeSocketNow() {
    if (closed.exchange(true)) return;
    closeSocket(fd);
  }
};

struct RoomPlayer {
  std::string playerId;
  std::string token;
  std::string name;
  std::string persona;
  bool isAI = false;
  bool ready = false;
  bool connected = false;
  int seat = 0;
};

struct Room {
  std::string code;
  int maxPlayers = 2;
  std::string phase = "waiting";
  std::string hostId;
  int seq = 1;
  std::vector<RoomPlayer> players;
  std::optional<GameState> game;
  std::vector<Json> history;
  bool historyTruncated = false;
  int eventCounter = 0;
  std::string createdAt;
  std::string updatedAt;
  std::mutex mutex;
  std::unordered_map<std::string, std::weak_ptr<Connection>> connections;
  std::unordered_set<std::string> actionIds;
  bool aiScheduled = false;
};

Json addRoomEvent(Room& room, const std::string& type, Json fields = Json::object()) {
  room.eventCounter += 1;
  Json event = Json::object();
  event.set("id", Json("h_" + std::to_string(room.eventCounter)));
  event.set("type", Json(type));
  event.set("at", Json(nowIso()));
  if (fields.isObject()) {
    for (const auto& entry : fields.asObject()) event.set(entry.first, entry.second);
  }
  room.history.push_back(event);
  if (room.history.size() > static_cast<std::size_t>(kMaxHistory)) {
    room.history.erase(room.history.begin(),
                       room.history.begin() + static_cast<std::ptrdiff_t>(
                                                 room.history.size() - kMaxHistory));
    room.historyTruncated = true;
  }
  room.updatedAt = nowIso();
  return event;
}

Json roomSummary(const Room& room) {
  Json summary = Json::object();
  summary.set("roomCode", Json(room.code));
  summary.set("maxPlayers", Json(room.maxPlayers));
  summary.set("status", Json(room.phase));
  summary.set("playerCount", Json(static_cast<long long>(room.players.size())));
  std::string hostName;
  int aiCount = 0;
  for (const auto& player : room.players) {
    if (player.playerId == room.hostId) hostName = player.name;
    if (player.isAI) ++aiCount;
  }
  summary.set("hostName", Json(hostName));
  summary.set("aiCount", Json(aiCount));
  return summary;
}

Json sessionJson(const Room& room, const RoomPlayer& player) {
  Json result = Json::object();
  result.set("protocol", Json(1));
  result.set("roomCode", Json(room.code));
  result.set("playerId", Json(player.playerId));
  result.set("playerToken", Json(player.token));
  result.set("wsPath", Json("/ws"));
  result.set("room", roomSummary(room));
  return result;
}

Json waitingActions(const Room& room, const RoomPlayer& me) {
  const bool isHost = me.playerId == room.hostId;
  const bool full = static_cast<int>(room.players.size()) >= room.maxPlayers;
  bool allReady = true;
  int humans = 0;
  for (const auto& player : room.players) {
    if (player.isAI) continue;
    ++humans;
    if (!player.ready) allReady = false;
  }
  Json actions = Json::object();
  Json ready = Json::object();
  ready.set("allowed", Json(room.phase == "waiting"));
  ready.set("value", Json(me.ready));
  actions.set("ready", ready);

  Json start = Json::object();
  bool startAllowed = room.phase == "waiting" && isHost && full && humans >= 1 && allReady;
  start.set("allowed", Json(startAllowed));
  if (!startAllowed) {
    if (!isHost) start.set("reason", Json("只有房主可以开始牌局"));
    else if (!full) start.set("reason", Json("座位还没有坐满"));
    else if (!allReady) start.set("reason", Json("还有玩家未准备"));
    else start.set("reason", Json("当前不能开始牌局"));
  }
  actions.set("start", start);

  Json addAI = Json::object();
  addAI.set("allowed", Json(room.phase == "waiting" && isHost && !full));
  actions.set("addAI", addAI);

  Json removeAI = Json::object();
  removeAI.set("allowed", Json(room.phase == "waiting" && isHost));
  Json ids = Json::array();
  for (const auto& player : room.players) {
    if (player.isAI) ids.push(Json(player.playerId));
  }
  removeAI.set("playerIds", ids);
  actions.set("removeAI", removeAI);
  return actions;
}

Json waitingView(const Room& room, const RoomPlayer& me) {
  Json players = Json::array();
  std::vector<const RoomPlayer*> sorted;
  for (const auto& player : room.players) sorted.push_back(&player);
  std::sort(sorted.begin(), sorted.end(), [](const RoomPlayer* a, const RoomPlayer* b) {
    return a->seat < b->seat;
  });
  for (const RoomPlayer* player : sorted) {
    Json item = Json::object();
    item.set("playerId", Json(player->playerId));
    item.set("seat", Json(player->seat));
    item.set("name", Json(player->name));
    item.set("isAI", Json(player->isAI));
    item.set("isHost", Json(player->playerId == room.hostId));
    item.set("ready", Json(player->isAI ? true : player->ready));
    item.set("connected", Json(player->isAI ? true : player->connected));
    item.set("cardCount", Json(0));
    item.set("status", Json("active"));
    item.set("rank", Json());
    item.set("passCount", Json(0));
    item.set("isTurn", Json(false));
    if (!player->persona.empty()) item.set("persona", Json(player->persona));
    players.push(item);
  }

  Json you = Json::object();
  you.set("playerId", Json(me.playerId));
  you.set("seat", Json(me.seat));
  you.set("isHost", Json(me.playerId == room.hostId));
  you.set("hand", Json::array());
  you.set("actions", waitingActions(room, me));

  Json history = Json::array();
  for (const auto& event : room.history) history.push(event);

  Json view = Json::object();
  view.set("protocol", Json(1));
  view.set("roomCode", Json(room.code));
  view.set("gameId", Json());
  view.set("maxPlayers", Json(room.maxPlayers));
  view.set("phase", Json("waiting"));
  view.set("serverTime", Json(nowIso()));
  view.set("hostId", Json(room.hostId));
  view.set("players", players);
  view.set("you", you);
  view.set("round", Json());
  view.set("turn", Json());
  view.set("result", Json());
  view.set("history", history);
  view.set("historyTruncated", Json(room.historyTruncated));
  return view;
}

Json stateEnvelope(const Json& view, int seq, const std::vector<Json>& events) {
  Json payload = Json::object();
  payload.set("view", view);
  Json eventList = Json::array();
  for (const auto& event : events) eventList.push(event);
  payload.set("events", eventList);
  Json envelope = Json::object();
  envelope.set("v", Json(1));
  envelope.set("type", Json("state"));
  envelope.set("seq", Json(seq));
  envelope.set("payload", payload);
  return envelope;
}

Json errorEnvelope(const std::string& code,
                   const std::string& message,
                   const std::string& actionId,
                   int seq,
                   Json details = Json()) {
  Json payload = Json::object();
  payload.set("code", Json(code));
  payload.set("message", Json(message));
  if (!actionId.empty()) payload.set("actionId", Json(actionId));
  payload.set("seq", Json(seq));
  if (!details.isNull()) payload.set("details", details);
  Json envelope = Json::object();
  envelope.set("v", Json(1));
  envelope.set("type", Json("error"));
  envelope.set("payload", payload);
  return envelope;
}

RoomPlayer* findRoomPlayer(Room& room, const std::string& playerId) {
  for (auto& player : room.players) {
    if (player.playerId == playerId) return &player;
  }
  return nullptr;
}

RoomPlayer* findRoomPlayerByToken(Room& room, const std::string& token) {
  for (auto& player : room.players) {
    if (player.token == token) return &player;
  }
  return nullptr;
}

void sortPlayersBySeat(Room& room) {
  std::sort(room.players.begin(), room.players.end(),
            [](const RoomPlayer& a, const RoomPlayer& b) { return a.seat < b.seat; });
}

int firstFreeSeat(const Room& room) {
  for (int seat = 0; seat < room.maxPlayers; ++seat) {
    bool used = false;
    for (const auto& player : room.players) {
      if (player.seat == seat) used = true;
    }
    if (!used) return seat;
  }
  return -1;
}

bool isValidRoomCode(const std::string& code) {
  if (code.size() != 6) return false;
  for (char c : code) {
    if (!((c >= 'A' && c <= 'Z') || (c >= '2' && c <= '9'))) return false;
  }
  return true;
}

}  // namespace

std::string makeRandomHex(std::size_t bytes) {
  std::random_device device;
  std::mt19937_64 rng(device());
  static const char* digits = "0123456789abcdef";
  std::string result;
  result.reserve(bytes * 2);
  for (std::size_t i = 0; i < bytes * 2; ++i) {
    result.push_back(digits[rng() & 0xF]);
  }
  return result;
}

struct Server::Impl {
  ServerOptions options;
  socket_t listenFd = kInvalidSocket;
  std::atomic<bool> running{false};
  std::atomic<unsigned long long> abortEventCounter_{0};
  std::mutex roomsMutex;
  std::unordered_map<std::string, std::shared_ptr<Room>> rooms;

  explicit Impl(ServerOptions value) : options(std::move(value)) {}
  ~Impl() { shutdownSocket(); }

  bool startup() {
#ifdef _WIN32
    WSADATA data;
    if (WSAStartup(MAKEWORD(2, 2), &data) != 0) {
      std::cerr << "WSAStartup 失败\n";
      return false;
    }
#else
    std::signal(SIGPIPE, SIG_IGN);
#endif
    listenFd = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (!socketValid(listenFd)) {
      std::cerr << "创建监听 socket 失败\n";
      return false;
    }
    setReuseAddress(listenFd);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(static_cast<unsigned short>(options.port));
    if (options.host.empty() || options.host == "0.0.0.0") {
      address.sin_addr.s_addr = htonl(INADDR_ANY);
    } else {
      address.sin_addr.s_addr = inet_addr(options.host.c_str());
      if (address.sin_addr.s_addr == INADDR_NONE) {
        std::cerr << "监听地址无效：" << options.host << "\n";
        closeSocket(listenFd);
        return false;
      }
    }
    if (::bind(listenFd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) {
      std::cerr << "绑定端口 " << options.port << " 失败\n";
      closeSocket(listenFd);
      return false;
    }
    if (::listen(listenFd, 32) != 0) {
      std::cerr << "监听失败\n";
      closeSocket(listenFd);
      return false;
    }
    running.store(true);
    std::cout << "唬牌 C++ 后端已启动: http://127.0.0.1:" << options.port
              << "  (WebSocket /ws)\n";
    if (!options.staticDir.empty()) {
      std::cout << "静态文件目录: " << options.staticDir << "\n";
    }
    return true;
  }

  void shutdownSocket() {
    running.store(false);
    closeSocket(listenFd);
  }

  void stop() { shutdownSocket(); }

  void run() {
    while (running.load()) {
      sockaddr_in remote{};
#ifdef _WIN32
      int remoteLength = sizeof(remote);
#else
      socklen_t remoteLength = sizeof(remote);
#endif
      socket_t client = ::accept(listenFd, reinterpret_cast<sockaddr*>(&remote), &remoteLength);
      if (!socketValid(client)) {
        if (!running.load()) break;
        continue;
      }
      std::thread([this, client]() { handleConnection(client); }).detach();
    }
  }

  void handleConnection(socket_t client) {
    HttpRequest request;
    std::string error;
    if (!readHttpRequest(client, request, error)) {
      httpError(client, 400, "BAD_REQUEST", error);
      closeSocket(client);
      return;
    }
    if (lowerAscii(request.headers["upgrade"]) == "websocket") {
      handleWebSocket(client, request);
      return;
    }
    handleHttp(client, request);
    closeSocket(client);
  }

  void handleHttp(socket_t client, const HttpRequest& request) {
    if (request.method == "OPTIONS") {
      httpResponse(client, 204, "", "");
      return;
    }
    if (request.method == "GET" && request.path == "/api/health") {
      Json health = Json::object();
      health.set("ok", Json(true));
      health.set("protocol", Json(1));
      health.set("serverTime", Json(nowIso()));
      httpJson(client, 200, health);
      return;
    }
    if (request.method == "POST" && request.path == "/api/rooms") {
      handleCreateRoom(client, request);
      return;
    }
    if (request.path.rfind("/api/rooms/", 0) == 0) {
      std::string rest = request.path.substr(std::string("/api/rooms/").size());
      std::size_t slash = rest.find('/');
      std::string code = slash == std::string::npos ? rest : rest.substr(0, slash);
      std::string tail = slash == std::string::npos ? "" : rest.substr(slash + 1);
      code = upperAscii(code);
      if (request.method == "GET" && tail.empty()) {
        handleRoomInfo(client, code);
        return;
      }
      if (request.method == "POST" && tail == "join") {
        handleJoinRoom(client, request, code);
        return;
      }
    }
    if (request.method == "GET" && !options.staticDir.empty()) {
      if (serveStatic(client, request.path)) return;
    }
    httpError(client, 404, "NOT_FOUND", "接口不存在");
  }

  bool serveStatic(socket_t client, const std::string& path) {
    std::string relative = path == "/" ? "/index.html" : path;
    if (relative.find("..") != std::string::npos ||
        relative.find('\\') != std::string::npos) {
      httpError(client, 400, "BAD_REQUEST", "静态路径无效");
      return true;
    }
    if (!relative.empty() && relative[0] == '/') relative.erase(relative.begin());
    const std::string full = options.staticDir + "/" + relative;
    std::string content;
    if (!readFileBytes(full, content)) return false;
    httpResponse(client, 200, mimeType(relative), content);
    return true;
  }

  void handleCreateRoom(socket_t client, const HttpRequest& request) {
    Json body = parseBody(client, request);
    if (body.isNull()) return;
    int maxPlayers = 2;
    if (body["maxPlayers"].isInt()) {
      maxPlayers = static_cast<int>(body["maxPlayers"].asInt());
    }
    if (maxPlayers != 2 && maxPlayers != 3) {
      httpError(client, 400, "BAD_REQUEST", "maxPlayers 只能是 2 或 3");
      return;
    }
    std::string nickname = trim(body["nickname"].isString() ? body["nickname"].asString() : "");
    nickname = truncateUtf8(nickname, 24);
    if (nickname.empty()) nickname = "玩家";
    if (nickname.size() > 96) nickname = nickname.substr(0, 96);

    std::shared_ptr<Room> room = std::make_shared<Room>();
    room->maxPlayers = maxPlayers;
    room->createdAt = nowIso();
    room->updatedAt = room->createdAt;
    room->seq = 1;
    room->hostId.clear();
    {
      std::lock_guard<std::mutex> lock(roomsMutex);
      for (int attempt = 0; attempt < 50; ++attempt) {
        std::string code = makeCode();
        if (rooms.find(code) == rooms.end()) {
          room->code = code;
          rooms[code] = room;
          break;
        }
      }
      if (room->code.empty()) {
        httpError(client, 500, "INTERNAL_ERROR", "无法生成房间码");
        return;
      }
    }

    std::lock_guard<std::mutex> lock(room->mutex);
    RoomPlayer host;
    host.playerId = "p_" + makeRandomHex(6);
    host.token = "tok_" + makeRandomHex(24);
    host.name = nickname;
    host.ready = false;
    host.connected = false;
    host.seat = 0;
    host.isAI = false;
    room->players.push_back(host);
    room->hostId = host.playerId;

    Json joined = Json::object();
    joined.set("playerId", Json(host.playerId));
    joined.set("seat", Json(host.seat));
    joined.set("name", Json(host.name));
    joined.set("isAI", Json(false));
    addRoomEvent(*room, "playerJoined", joined);

    httpJson(client, 201, sessionJson(*room, host));
  }

  void handleJoinRoom(socket_t client, const HttpRequest& request, const std::string& code) {
    if (!isValidRoomCode(code)) {
      httpError(client, 404, "ROOM_NOT_FOUND", "房间不存在");
      return;
    }
    std::shared_ptr<Room> room;
    {
      std::lock_guard<std::mutex> lock(roomsMutex);
      auto it = rooms.find(code);
      if (it == rooms.end()) {
        httpError(client, 404, "ROOM_NOT_FOUND", "房间不存在");
        return;
      }
      room = it->second;
    }
    Json body = parseBody(client, request);
    if (body.isNull()) return;
    std::string nickname = trim(body["nickname"].isString() ? body["nickname"].asString() : "");
    nickname = truncateUtf8(nickname, 24);
    if (nickname.empty()) nickname = "玩家";
    if (nickname.size() > 96) nickname = nickname.substr(0, 96);

    std::lock_guard<std::mutex> lock(room->mutex);
    if (room->phase != "waiting") {
      httpError(client, 409, "ROOM_NOT_WAITING", "房间已开局，无法加入");
      return;
    }
    if (static_cast<int>(room->players.size()) >= room->maxPlayers) {
      httpError(client, 409, "ROOM_FULL", "房间已满");
      return;
    }
    const int seat = firstFreeSeat(*room);
    if (seat < 0) {
      httpError(client, 409, "NO_EMPTY_SEAT", "没有空座位");
      return;
    }
    RoomPlayer player;
    player.playerId = "p_" + makeRandomHex(6);
    player.token = "tok_" + makeRandomHex(24);
    player.name = nickname;
    player.ready = false;
    player.connected = false;
    player.seat = seat;
    player.isAI = false;
    room->players.push_back(player);
    sortPlayersBySeat(*room);
    room->seq += 1;
    Json joined = Json::object();
    joined.set("playerId", Json(player.playerId));
    joined.set("seat", Json(player.seat));
    joined.set("name", Json(player.name));
    joined.set("isAI", Json(false));
    Json event = addRoomEvent(*room, "playerJoined", joined);
    broadcastLocked(*room, std::vector<Json>{event});
    httpJson(client, 201, sessionJson(*room, player));
  }

  void handleRoomInfo(socket_t client, const std::string& code) {
    std::shared_ptr<Room> room;
    {
      std::lock_guard<std::mutex> lock(roomsMutex);
      auto it = rooms.find(code);
      if (it == rooms.end()) {
        httpError(client, 404, "ROOM_NOT_FOUND", "房间不存在");
        return;
      }
      room = it->second;
    }
    std::lock_guard<std::mutex> lock(room->mutex);
    httpJson(client, 200, roomSummary(*room));
  }

  Json parseBody(socket_t client, const HttpRequest& request) {
    Json body = Json::object();
    if (!request.body.empty()) {
      Json parsed;
      std::string parseError;
      if (!Json::parse(request.body, parsed, parseError)) {
        httpError(client, 400, "BAD_REQUEST", "请求体不是合法 JSON");
        return Json();
      }
      body = std::move(parsed);
    }
    if (!body.isObject()) {
      httpError(client, 400, "BAD_REQUEST", "请求体必须是 JSON 对象");
      return Json();
    }
    return body;
  }

  void handleWebSocket(socket_t client, const HttpRequest& request) {
    const std::string key = request.headers.count("sec-websocket-key")
                                ? request.headers.at("sec-websocket-key")
                                : "";
    const std::string upgrade = lowerAscii(request.headers.count("upgrade")
                                               ? request.headers.at("upgrade")
                                               : "");
    const std::string connectionHeader = lowerAscii(request.headers.count("connection")
                                                        ? request.headers.at("connection")
                                                        : "");
    if (key.empty() || upgrade != "websocket" ||
        connectionHeader.find("upgrade") == std::string::npos) {
      httpError(client, 400, "BAD_REQUEST", "不是合法的 WebSocket 握手");
      closeSocket(client);
      return;
    }
    if (request.headers.count("sec-websocket-version") == 0 ||
        request.headers.at("sec-websocket-version") != "13") {
      httpError(client, 400, "BAD_REQUEST", "仅支持 WebSocket 13");
      closeSocket(client);
      return;
    }
    const std::string accept = websocketAccept(key);
    std::ostringstream response;
    response << "HTTP/1.1 101 Switching Protocols\r\n";
    response << "Upgrade: websocket\r\n";
    response << "Connection: Upgrade\r\n";
    response << "Sec-WebSocket-Accept: " << accept << "\r\n";
    response << "Access-Control-Allow-Origin: *\r\n";
    response << "\r\n";
    const std::string responseText = response.str();
    if (!sendAll(client, responseText.data(), responseText.size())) {
      closeSocket(client);
      return;
    }

    auto connection = std::make_shared<Connection>();
    connection->fd = client;
    const auto query = parseQuery(request.query);
    const bool hasRoom = query.count("room") > 0;
    const bool hasToken = query.count("token") > 0;
    const std::string version = query.count("v") > 0 ? query.at("v") : "";
    if (!hasRoom || !hasToken || version.empty()) {
      connection->sendClose(4400, "缺少必要参数");
      connection->closeSocketNow();
      return;
    }
    if (version != "1") {
      connection->sendClose(4404, "协议版本不匹配");
      connection->closeSocketNow();
      return;
    }
    const std::string roomCode = upperAscii(query.at("room"));
    const std::string token = query.at("token");
    std::shared_ptr<Room> room;
    {
      std::lock_guard<std::mutex> lock(roomsMutex);
      auto it = rooms.find(roomCode);
      if (it == rooms.end()) {
        connection->sendClose(4402, "房间不存在");
        connection->closeSocketNow();
        return;
      }
      room = it->second;
    }

    std::shared_ptr<Connection> oldConnection;
    {
      std::lock_guard<std::mutex> lock(room->mutex);
      RoomPlayer* player = findRoomPlayerByToken(*room, token);
      if (!player) {
        connection->sendClose(4401, "身份无效");
        connection->closeSocketNow();
        return;
      }
      connection->roomCode = room->code;
      connection->playerId = player->playerId;
      connection->token = token;
      auto old = room->connections.find(player->playerId);
      if (old != room->connections.end()) oldConnection = old->second.lock();
      room->connections[player->playerId] = connection;
      player->connected = true;
      room->seq += 1;
      broadcastLocked(*room, {});
    }
    if (oldConnection && oldConnection != connection) {
      oldConnection->sendClose(4410, "连接被新的会话替换");
      oldConnection->closeSocketNow();
    }

    wsFrameLoop(connection, request.leftover);
    detachConnection(connection);
  }

  void wsFrameLoop(const std::shared_ptr<Connection>& connection, std::string buffer) {
    while (running.load() && !connection->closed.load()) {
      while (buffer.size() < 2) {
        char chunk[4096];
        int n = static_cast<int>(::recv(connection->fd, chunk, sizeof(chunk), 0));
        if (n <= 0) {
          detachConnection(connection);
          closeSocket(connection->fd);
          return;
        }
        buffer.append(chunk, static_cast<std::size_t>(n));
      }
      const unsigned char first = static_cast<unsigned char>(buffer[0]);
      const unsigned char second = static_cast<unsigned char>(buffer[1]);
      const bool fin = (first & 0x80) != 0;
      const unsigned char opcode = first & 0x0F;
      const bool masked = (second & 0x80) != 0;
      std::uint64_t length = second & 0x7F;
      std::size_t headerSize = 2;
      if (length == 126) {
        while (buffer.size() < 4) {
          char chunk[4096];
          int n = static_cast<int>(::recv(connection->fd, chunk, sizeof(chunk), 0));
          if (n <= 0) return;
          buffer.append(chunk, static_cast<std::size_t>(n));
        }
        length = (static_cast<unsigned char>(buffer[2]) << 8) |
                 static_cast<unsigned char>(buffer[3]);
        headerSize = 4;
      } else if (length == 127) {
        while (buffer.size() < 10) {
          char chunk[4096];
          int n = static_cast<int>(::recv(connection->fd, chunk, sizeof(chunk), 0));
          if (n <= 0) return;
          buffer.append(chunk, static_cast<std::size_t>(n));
        }
        length = 0;
        for (int i = 0; i < 8; ++i) {
          length = (length << 8) | static_cast<unsigned char>(buffer[2 + i]);
        }
        headerSize = 10;
      }
      if (length > static_cast<std::uint64_t>(kWsMaxPayload)) {
        connection->sendClose(1009, "消息过大");
        break;
      }
      if (!fin) {
        connection->sendClose(1003, "不支持分片消息");
        break;
      }
      if (!masked) {
        connection->sendClose(1002, "客户端帧必须掩码");
        break;
      }
      const std::size_t maskSize = 4;
      const std::size_t frameSize = headerSize + maskSize + static_cast<std::size_t>(length);
      while (buffer.size() < frameSize) {
        char chunk[4096];
        int n = static_cast<int>(::recv(connection->fd, chunk, sizeof(chunk), 0));
        if (n <= 0) {
          detachConnection(connection);
          return;
        }
        buffer.append(chunk, static_cast<std::size_t>(n));
      }
      std::string payload = buffer.substr(headerSize + maskSize, static_cast<std::size_t>(length));
      const unsigned char* mask = reinterpret_cast<const unsigned char*>(buffer.data() + headerSize);
      for (std::size_t i = 0; i < payload.size(); ++i) {
        payload[i] = static_cast<char>(static_cast<unsigned char>(payload[i]) ^ mask[i % 4]);
      }
      buffer.erase(0, frameSize);

      if (opcode == 0x8) {
        int code = 1000;
        if (payload.size() >= 2) {
          code = (static_cast<unsigned char>(payload[0]) << 8) |
                 static_cast<unsigned char>(payload[1]);
        }
        connection->sendClose(code, "");
        break;
      }
      if (opcode == 0x9) {
        connection->sendRaw(encodeFrame(0xA, payload));
        continue;
      }
      if (opcode == 0xA) continue;
      if (opcode != 0x1) {
        connection->sendClose(1003, "不支持的消息类型");
        break;
      }
      handleClientMessage(connection, payload);
    }
  }

  void detachConnection(const std::shared_ptr<Connection>& connection) {
    if (connection->roomCode.empty()) return;
    std::shared_ptr<Room> room;
    {
      std::lock_guard<std::mutex> lock(roomsMutex);
      auto it = rooms.find(connection->roomCode);
      if (it == rooms.end()) return;
      room = it->second;
    }
    std::lock_guard<std::mutex> lock(room->mutex);
    RoomPlayer* player = findRoomPlayer(*room, connection->playerId);
    if (!player) return;
    auto it = room->connections.find(player->playerId);
    if (it != room->connections.end()) {
      auto active = it->second.lock();
      if (active == connection) {
        room->connections.erase(it);
        player->connected = false;
        room->seq += 1;
        broadcastLocked(*room, {});
      }
    }
  }

  void broadcastLocked(Room& room, const std::vector<Json>& events) {
    for (const auto& entry : room.connections) {
      auto connection = entry.second.lock();
      if (!connection || connection->closed.load()) continue;
      const RoomPlayer* player = findRoomPlayer(room, entry.first);
      if (!player) continue;
      Json view = room.phase == "waiting" ? waitingView(room, *player)
                                         : (room.game ? getView(*room.game, player->playerId)
                                                      : waitingView(room, *player));
      Json envelope = stateEnvelope(view, room.seq, events);
      connection->sendText(envelope.dump());
    }
  }

  void sendStateTo(const std::shared_ptr<Connection>& connection, Room& room,
                   const std::vector<Json>& events = {}) {
    const RoomPlayer* player = findRoomPlayer(room, connection->playerId);
    if (!player) return;
    Json view = room.phase == "waiting" ? waitingView(room, *player)
                                       : (room.game ? getView(*room.game, player->playerId)
                                                    : waitingView(room, *player));
    connection->sendText(stateEnvelope(view, room.seq, events).dump());
  }

  void sendError(const std::shared_ptr<Connection>& connection, Room& room,
                 const std::string& code, const std::string& message,
                 const std::string& actionId, Json details = Json()) {
    connection->sendText(
        errorEnvelope(code, message, actionId, room.seq, std::move(details)).dump());
  }

  void handleClientMessage(const std::shared_ptr<Connection>& connection,
                           const std::string& text) {
    Json message;
    std::string parseError;
    if (!Json::parse(text, message, parseError)) {
      sendProtocolError(connection, "BAD_ACTION", "动作不是合法 JSON", "");
      return;
    }
    if (!message.isObject()) {
      sendProtocolError(connection, "BAD_ACTION", "动作必须是 JSON 对象", "");
      return;
    }
    if (!message["v"].isInt() || message["v"].asInt() != 1) {
      sendProtocolError(connection, "PROTOCOL_MISMATCH", "协议版本不匹配", "");
      return;
    }
    const std::string type = message["type"].isString() ? message["type"].asString() : "";
    const std::string actionId = message["actionId"].isString() ? message["actionId"].asString() : "";
    if (type.empty()) {
      sendProtocolError(connection, "BAD_ACTION", "缺少动作类型", actionId);
      return;
    }
    if (!message["baseSeq"].isInt()) {
      sendProtocolError(connection, "BAD_ACTION", "缺少 baseSeq", actionId);
      return;
    }
    const long long baseSeq = message["baseSeq"].asInt();
    Json payload = message["payload"].isObject() ? message["payload"] : Json::object();

    std::shared_ptr<Room> room;
    {
      std::lock_guard<std::mutex> lock(roomsMutex);
      auto it = rooms.find(connection->roomCode);
      if (it == rooms.end()) {
        connection->sendClose(4402, "房间不存在");
        connection->closeSocketNow();
        return;
      }
      room = it->second;
    }
    std::lock_guard<std::mutex> lock(room->mutex);
    if (type != "sync" && baseSeq != room->seq) {
      sendError(connection, *room, "STALE_STATE", "状态已过期，正在同步", actionId);
      sendStateTo(connection, *room, {});
      return;
    }
    if (!actionId.empty() && room->actionIds.count(actionId) > 0) {
      sendStateTo(connection, *room, {});
      return;
    }
    if (!actionId.empty()) {
      room->actionIds.insert(actionId);
      if (room->actionIds.size() > 500) {
        // Keep the idempotency set bounded; IDs are random UUIDs.
        room->actionIds.clear();
        room->actionIds.insert(actionId);
      }
    }

    if (type == "ping") {
      Json pong = Json::object();
      pong.set("v", Json(1));
      pong.set("type", Json("pong"));
      pong.set("payload", Json::object());
      connection->sendText(pong.dump());
      return;
    }
    if (type == "sync") {
      sendStateTo(connection, *room, {});
      return;
    }
    if (type == "leave") {
      handleLeave(connection, *room, payload);
      return;
    }
    if (room->phase == "waiting") {
      handleLobbyAction(connection, *room, type, payload, actionId);
      return;
    }
    if (room->phase == "finished") {
      if (type == "rematch") {
        if (connection->playerId != room->hostId) {
          sendError(connection, *room, "NOT_HOST", "只有房主可以再来一局", actionId);
          return;
        }
        startRematch(*room);
        return;
      }
      sendError(connection, *room, "GAME_OVER", "对局已结束", actionId);
      return;
    }
    if (room->phase == "playing") {
      handleGameAction(connection, *room, type, payload, actionId);
      return;
    }
    sendError(connection, *room, "BAD_ACTION", "未知房间状态", actionId);
  }

  void sendProtocolError(const std::shared_ptr<Connection>& connection,
                         const std::string& code, const std::string& message,
                         const std::string& actionId) {
    std::shared_ptr<Room> room;
    {
      std::lock_guard<std::mutex> lock(roomsMutex);
      auto it = rooms.find(connection->roomCode);
      if (it != rooms.end()) room = it->second;
    }
    if (!room) {
      connection->sendClose(4402, "房间不存在");
      connection->closeSocketNow();
      return;
    }
    std::lock_guard<std::mutex> lock(room->mutex);
    sendError(connection, *room, code, message, actionId);
  }

  void handleLobbyAction(const std::shared_ptr<Connection>& connection, Room& room,
                         const std::string& type, const Json& payload,
                         const std::string& actionId) {
    RoomPlayer* me = findRoomPlayer(room, connection->playerId);
    if (!me) {
      sendError(connection, room, "UNAUTHORIZED", "你不在房间里", actionId);
      return;
    }
    const bool isHost = me->playerId == room.hostId;
    std::vector<Json> events;

    if (type == "ready") {
      bool ready = payload["ready"].isBool() ? payload["ready"].asBool() : !me->ready;
      me->ready = ready;
      Json event = Json::object();
      event.set("playerId", Json(me->playerId));
      event.set("ready", Json(ready));
      events.push_back(addRoomEvent(room, "readyChanged", event));
      room.seq += 1;
      broadcastLocked(room, events);
      return;
    }
    if (type == "start") {
      if (!isHost) {
        sendError(connection, room, "NOT_HOST", "只有房主可以开始牌局", actionId);
        return;
      }
      if (room.players.size() < static_cast<std::size_t>(room.maxPlayers)) {
        sendError(connection, room, "ROOM_NOT_FULL", "座位还没有坐满", actionId);
        return;
      }
      bool allReady = true;
      for (const auto& player : room.players) {
        if (!player.isAI && !player.ready) allReady = false;
      }
      if (!allReady) {
        sendError(connection, room, "NOT_READY", "还有玩家未准备", actionId);
        return;
      }
      startGame(room);
      return;
    }
    if (type == "addAI") {
      if (!isHost) {
        sendError(connection, room, "NOT_HOST", "只有房主可以添加 AI", actionId);
        return;
      }
      if (static_cast<int>(room.players.size()) >= room.maxPlayers) {
        sendError(connection, room, "NO_EMPTY_SEAT", "房间已满", actionId);
        return;
      }
      int seat = -1;
      if (payload["seat"].isInt()) seat = static_cast<int>(payload["seat"].asInt());
      if (seat < 0 || seat >= room.maxPlayers) seat = firstFreeSeat(room);
      for (const auto& player : room.players) {
        if (player.seat == seat) {
          sendError(connection, room, "SEAT_TAKEN", "该座位已被占用", actionId);
          return;
        }
      }
      std::string persona = payload["persona"].isString() ? payload["persona"].asString() : "balanced";
      if (persona != "steady" && persona != "balanced" && persona != "bluffer") {
        persona = "balanced";
      }
      int aiNumber = 1;
      std::string aiId;
      do {
        aiId = "ai_" + std::to_string(aiNumber);
        ++aiNumber;
      } while (findRoomPlayer(room, aiId) != nullptr);
      RoomPlayer ai;
      ai.playerId = aiId;
      ai.token = "tok_ai_" + makeRandomHex(8);
      ai.name = persona == "steady" ? "阿稳" : persona == "bluffer" ? "阿诈" : "阿衡";
      if (findRoomPlayer(room, aiId) != nullptr) ai.name += std::to_string(aiNumber);
      ai.persona = persona;
      ai.isAI = true;
      ai.ready = true;
      ai.connected = true;
      ai.seat = seat;
      room.players.push_back(ai);
      sortPlayersBySeat(room);
      room.seq += 1;
      Json event = Json::object();
      event.set("playerId", Json(ai.playerId));
      event.set("seat", Json(ai.seat));
      event.set("name", Json(ai.name));
      event.set("persona", Json(ai.persona));
      events.push_back(addRoomEvent(room, "aiAdded", event));
      broadcastLocked(room, events);
      return;
    }
    if (type == "removeAI") {
      if (!isHost) {
        sendError(connection, room, "NOT_HOST", "只有房主可以移除 AI", actionId);
        return;
      }
      const std::string target = payload["playerId"].isString() ? payload["playerId"].asString() : "";
      auto it = std::find_if(room.players.begin(), room.players.end(),
                             [&target](const RoomPlayer& player) {
                               return player.playerId == target && player.isAI;
                             });
      if (it == room.players.end()) {
        sendError(connection, room, "AI_NOT_FOUND", "找不到该 AI", actionId);
        return;
      }
      Json event = Json::object();
      event.set("playerId", Json(it->playerId));
      event.set("seat", Json(it->seat));
      event.set("name", Json(it->name));
      room.players.erase(it);
      room.seq += 1;
      events.push_back(addRoomEvent(room, "aiRemoved", event));
      broadcastLocked(room, events);
      return;
    }
    if (type == "rematch") {
      sendError(connection, room, "ROOM_NOT_WAITING", "当前不能重新开局", actionId);
      return;
    }
    sendError(connection, room, "BAD_ACTION", "等待房间不支持该动作", actionId);
  }

  void startGame(Room& room) {
    std::vector<PlayerSeed> seeds;
    for (const auto& player : room.players) {
      PlayerSeed seed;
      seed.playerId = player.playerId;
      seed.seat = player.seat;
      seed.name = player.name;
      seed.isAI = player.isAI;
      seed.persona = player.persona;
      seeds.push_back(seed);
    }
    GameState game;
    try {
      game = createGame(seeds, room.maxPlayers, room.code, 0, "", room.hostId, "");
    } catch (const std::exception& error) {
      std::cerr << "开局失败: " << error.what() << "\n";
      return;
    }
    room.game = std::move(game);
    room.phase = "playing";
    room.seq += 1;
    std::vector<Json> events;
    for (const auto& event : room.game->history) events.push_back(event);
    for (auto& player : room.players) {
      if (player.isAI) player.ready = true;
    }
    broadcastLocked(room, events);
    maybeScheduleAI(room);
  }

  void startRematch(Room& room) {
    if (room.phase != "finished") return;
    room.game.reset();
    room.phase = "waiting";
    room.seq += 1;
    room.history.clear();
    room.historyTruncated = false;
    room.eventCounter = 0;
    room.actionIds.clear();
    for (auto& player : room.players) {
      if (!player.isAI) player.ready = false;
      else player.ready = true;
    }
    Json event = Json::object();
    event.set("byPlayerId", Json(room.hostId));
    Json roomEvent = addRoomEvent(room, "rematch", event);
    broadcastLocked(room, std::vector<Json>{roomEvent});
  }

  void handleGameAction(const std::shared_ptr<Connection>& connection, Room& room,
                        const std::string& type, const Json& payload,
                        const std::string& actionId) {
    if (!room.game) {
      sendError(connection, room, "GAME_NOT_STARTED", "游戏尚未开始", actionId);
      return;
    }
    if (type != "play" && type != "challenge" && type != "pass") {
      sendError(connection, room, "BAD_ACTION", "对局中不支持该动作", actionId);
      return;
    }
    if (!findRoomPlayer(room, connection->playerId)) {
      sendError(connection, room, "UNAUTHORIZED", "你不在房间里", actionId);
      return;
    }
    ActionResult result = applyAction(*room.game, connection->playerId, type, payload);
    if (!result.ok) {
      sendError(connection, room, result.error["code"].asString(),
                result.error["message"].asString(), actionId, result.error["details"]);
      return;
    }
    room.seq += 1;
    if (room.game->phase == "finished") room.phase = "finished";
    broadcastLocked(room, result.events);
    maybeScheduleAI(room);
  }

  void handleLeave(const std::shared_ptr<Connection>& connection, Room& room,
                   const Json& /*payload*/) {
    RoomPlayer* me = findRoomPlayer(room, connection->playerId);
    if (!me) return;
    const std::string playerId = me->playerId;
    const std::string name = me->name;
    const int seat = me->seat;
    const bool wasPlaying = room.phase == "playing";

    auto it = std::remove_if(room.players.begin(), room.players.end(),
                             [&playerId](const RoomPlayer& player) {
                               return player.playerId == playerId;
                             });
    room.players.erase(it, room.players.end());
    room.connections.erase(playerId);
    room.seq += 1;

    if (wasPlaying && room.game) {
      room.phase = "finished";
      room.game->phase = "finished";
      room.game->turnId.clear();
      room.game->players.erase(
          std::remove_if(room.game->players.begin(), room.game->players.end(),
                         [&playerId](const Player& player) {
                           return player.playerId == playerId;
                         }),
          room.game->players.end());
      std::vector<RankEntry> ranking;
      int rank = 1;
      for (const auto& player : room.players) {
        RankEntry entry;
        entry.playerId = player.playerId;
        entry.seat = player.seat;
        entry.name = player.name;
        entry.rank = rank++;
        ranking.push_back(entry);
        for (auto& gamePlayer : room.game->players) {
          if (gamePlayer.playerId == player.playerId) {
            gamePlayer.rank = entry.rank;
            gamePlayer.status = PlayerStatus::Locked;
          }
        }
      }
      room.game->round.reset();
      GameResult result;
      result.ranking = ranking;
      result.winnerId = ranking.empty() ? "" : ranking.front().playerId;
      result.reason = "aborted";
      result.endedAt = nowIso();
      room.game->result = result;
      Json aborted = Json::object();
      aborted.set("reason", Json("playerLeft"));
      aborted.set("playerId", Json(playerId));
      aborted.set("name", Json(name));
      room.game->history.push_back(addSimpleEvent("gameAborted", aborted));
    }

    if (room.players.empty()) {
      connection->sendClose(1000, "leave");
      connection->closeSocketNow();
      return;
    }
    if (room.hostId == playerId) {
      std::string newHost;
      for (const auto& player : room.players) {
        if (!player.isAI) {
          newHost = player.playerId;
          break;
        }
      }
      if (newHost.empty()) newHost = room.players.front().playerId;
      room.hostId = newHost;
      if (room.game) room.game->hostId = newHost;
    }
    Json left = Json::object();
    left.set("playerId", Json(playerId));
    left.set("seat", Json(seat));
    left.set("name", Json(name));
    Json event = addRoomEvent(room, "playerLeft", left);
    broadcastLocked(room, std::vector<Json>{event});
    connection->sendClose(1000, "leave");
    connection->closeSocketNow();
  }

  Json addSimpleEvent(const std::string& type, Json fields) {
    Json event = Json::object();
    event.set("id", Json("h_abort_" + std::to_string(abortEventCounter_++)));
    event.set("type", Json(type));
    event.set("at", Json(nowIso()));
    if (fields.isObject()) {
      for (const auto& entry : fields.asObject()) event.set(entry.first, entry.second);
    }
    return event;
  }

  void maybeScheduleAI(Room& room) {
    if (room.aiScheduled || room.phase != "playing" || !room.game) return;
    if (room.game->turnId.empty()) return;
    const Player* turn = nullptr;
    for (const auto& player : room.game->players) {
      if (player.playerId == room.game->turnId) turn = &player;
    }
    if (!turn || !turn->isAI) return;
    room.aiScheduled = true;
    const std::string code = room.code;
    std::thread([this, code]() { runAI(code); }).detach();
  }

  void runAI(const std::string& code) {
    std::this_thread::sleep_for(std::chrono::milliseconds(700 + (std::rand() % 500)));
    std::shared_ptr<Room> room;
    {
      std::lock_guard<std::mutex> lock(roomsMutex);
      auto it = rooms.find(code);
      if (it == rooms.end()) return;
      room = it->second;
    }
    std::lock_guard<std::mutex> lock(room->mutex);
    room->aiScheduled = false;
    if (room->phase != "playing" || !room->game) return;
    const std::string turnId = room->game->turnId;
    const Player* turn = nullptr;
    for (const auto& player : room->game->players) {
      if (player.playerId == turnId) turn = &player;
    }
    if (!turn || !turn->isAI) return;
    Json action = chooseAIAction(*room->game, turnId);
    if (!action.isObject() || !action["type"].isString()) return;
    ActionResult result = applyAction(*room->game, turnId, action["type"].asString(),
                                      action["payload"].isObject() ? action["payload"]
                                                                   : Json::object());
    if (!result.ok) {
      // Fallback: pass if legal, otherwise challenge if legal.
      Json actions = getActions(*room->game, turnId);
      if (actions["pass"]["allowed"].asBool()) {
        result = applyAction(*room->game, turnId, "pass", Json::object());
      }
      if (!result.ok && actions["challenge"]["allowed"].asBool()) {
        Json payload = Json::object();
        payload.set("targetPlayerId", actions["challenge"]["targetPlayerId"]);
        result = applyAction(*room->game, turnId, "challenge", payload);
      }
    }
    if (!result.ok) {
      std::cerr << "AI 动作失败: " << result.error["message"].asString() << "\n";
      return;
    }
    room->seq += 1;
    if (room->game->phase == "finished") room->phase = "finished";
    broadcastLocked(*room, result.events);
    maybeScheduleAI(*room);
  }

  Json chooseAIAction(const GameState& game, const std::string& playerId) {
    Json actions = getActions(game, playerId);
    if (!actions.isObject()) return Json();
    const Json& play = actions["play"];
    const Json& challenge = actions["challenge"];
    const Json& pass = actions["pass"];
    std::mt19937 rng(std::random_device{}());
    auto chance = [&rng](int percent) { return static_cast<int>(rng() % 100) < percent; };

    if (challenge["allowed"].asBool() && chance(18)) {
      Json payload = Json::object();
      payload.set("targetPlayerId", challenge["targetPlayerId"]);
      Json action = Json::object();
      action.set("type", Json("challenge"));
      action.set("payload", payload);
      return action;
    }
    if (pass["allowed"].asBool() && chance(26)) {
      Json action = Json::object();
      action.set("type", Json("pass"));
      action.set("payload", Json::object());
      return action;
    }
    if (!play["allowed"].asBool()) return Json();

    Json view = getView(game, playerId);
    const Json& hand = view["you"]["hand"];
    if (!hand.isArray() || hand.size() == 0) return Json();
    std::string claimRank;
    if (play["fixedRank"].isString()) claimRank = play["fixedRank"].asString();
    if (claimRank.empty()) {
      const Json& allowedRanks = play["allowedRanks"];
      std::map<std::string, int> counts;
      for (const auto& card : hand.asArray()) {
        const std::string rank = card["rank"].asString();
        if (rank == "SJ" || rank == "BJ") continue;
        counts[rank] += 1;
      }
      int best = -1;
      for (const auto& entry : counts) {
        if (entry.second > best) {
          best = entry.second;
          claimRank = entry.first;
        }
      }
      if (claimRank.empty() && allowedRanks.isArray() && allowedRanks.size() > 0) {
        claimRank = allowedRanks.asArray()[rng() % allowedRanks.size()].asString();
      }
    }
    if (claimRank.empty()) return Json();

    std::vector<Json> candidates;
    for (const auto& card : hand.asArray()) {
      const std::string rank = card["rank"].asString();
      if (rank == claimRank || rank == "SJ" || rank == "BJ") candidates.push_back(card);
    }
    if (candidates.empty()) {
      // Bluff with one or two arbitrary cards.
      std::vector<Json> all = hand.asArray();
      std::shuffle(all.begin(), all.end(), rng);
      int count = 1 + static_cast<int>(rng() % std::min<std::size_t>(2, all.size()));
      for (int i = 0; i < count; ++i) candidates.push_back(all[i]);
    } else {
      std::shuffle(candidates.begin(), candidates.end(), rng);
      if (candidates.size() > 3) candidates.resize(3);
    }
    if (candidates.empty()) return Json();
    Json cards = Json::array();
    for (const auto& card : candidates) cards.push(card["id"]);
    Json claim = Json::object();
    claim.set("rank", Json(claimRank));
    claim.set("count", Json(static_cast<long long>(candidates.size())));
    Json payload = Json::object();
    payload.set("cards", cards);
    payload.set("claim", claim);
    Json action = Json::object();
    action.set("type", Json("play"));
    action.set("payload", payload);
    return action;
  }
};

Server::Server(ServerOptions options) : impl_(std::make_unique<Impl>(std::move(options))) {}
Server::~Server() = default;
bool Server::start() { return impl_->startup(); }
void Server::run() { impl_->run(); }
void Server::stop() { impl_->stop(); }

}  // namespace bluff
