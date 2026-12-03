#include "server.hpp"

#include <cstdlib>
#include <iostream>
#include <string>

namespace {

void printUsage(const char* argv0) {
  std::cout << "用法: " << argv0 << " [选项]\n"
            << "  --port <端口>       监听端口，默认 9000\n"
            << "  --host <地址>       监听地址，默认 0.0.0.0\n"
            << "  --static <目录>     同时提供前端静态文件（例如 ../static）\n"
            << "  --verbose           输出连接与动作日志\n"
            << "  --help              显示帮助\n";
}

}  // namespace

int main(int argc, char** argv) {
  bluff::ServerOptions options;
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--help" || arg == "-h") {
      printUsage(argv[0]);
      return 0;
    }
    if (arg == "--verbose") {
      options.verbose = true;
      continue;
    }
    if (arg == "--port" && i + 1 < argc) {
      try {
        options.port = std::stoi(argv[++i]);
      } catch (...) {
        std::cerr << "端口必须是数字\n";
        return 1;
      }
      if (options.port <= 0 || options.port > 65535) {
        std::cerr << "端口必须在 1–65535 之间\n";
        return 1;
      }
      continue;
    }
    if (arg == "--host" && i + 1 < argc) {
      options.host = argv[++i];
      continue;
    }
    if (arg == "--static" && i + 1 < argc) {
      options.staticDir = argv[++i];
      continue;
    }
    std::cerr << "未知选项: " << arg << "\n";
    printUsage(argv[0]);
    return 1;
  }

  bluff::Server server(std::move(options));
  if (!server.start()) return 1;
  server.run();
  return 0;
}
