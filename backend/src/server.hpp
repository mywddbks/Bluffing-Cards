#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>

namespace bluff {

struct ServerOptions {
  int port = 9000;
  std::string host = "0.0.0.0";
  std::string staticDir;
  bool verbose = false;
};

class Server {
 public:
  explicit Server(ServerOptions options);
  ~Server();

  Server(const Server&) = delete;
  Server& operator=(const Server&) = delete;

  bool start();
  void run();
  void stop();

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

std::string makeRandomHex(std::size_t bytes);

}  // namespace bluff
