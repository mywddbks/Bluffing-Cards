# 唬牌 C++ 后端

这是「唬牌」项目的服务端权威实现：C++17 编写，负责房间管理、发牌、规则裁判、玩家状态脱敏、WebSocket 推送和演示 AI 调度。

- 不依赖 Boost、OpenSSL 或其他第三方库。
- 同源提供 REST、WebSocket，并可顺带托管 `static/` 前端。
- 与 [`doc/api.md`](../doc/api.md) 的 v1 契约一致；规则以 [`doc/游戏规则.md`](../doc/游戏规则.md) 为准。
- 前端本地「快速人机」仍使用浏览器内的 mock 引擎；只有「创建/加入联机房间」才需要本服务。

## 1. 功能

- 2～3 人房间：创建、加入、准备、开始、离开、房主转移。
- 房主可添加/移除演示 AI；AI 自动准备并按公开信息行动。
- 54 张牌全部发完：2 人各 27 张，3 人各 18 张。
- 完整规则：先手选 A～K、跟牌锁定牌面、宣称数量=实际张数、大小王万能、揭牌只查最后一组、真假收牌、收牌者下一位领出、两次过牌/最终确认、待确认名次、2 人/3 人结束条件。
- 服务端权威：前端只收到个性化 `GameView`；不会下发其他玩家手牌、未揭牌的牌面或随机种子。
- WebSocket 动作带 `actionId`（幂等）和 `baseSeq`（过期检测）；房间级单调 `seq`。
- 断线由前端重新加入；本服务不保存跨进程持久状态。

## 2. 目录

```text
backend/
  CMakeLists.txt
  README.md
  src/
    main.cpp            命令行入口
    engine.hpp/.cpp     纯规则引擎与 GameView 脱敏
    server.hpp/.cpp     HTTP / WebSocket / 房间 / AI 调度
    json.hpp            零依赖 JSON 解析与序列化
    sha1_base64.hpp     WebSocket 握手的 SHA-1/Base64
  tests/
    engine_test.cpp     规则引擎单元测试（CTest）
```

`backend/build/`、`*.exe`、`*.o` 已被 `.gitignore` 忽略。

## 3. 构建

要求：支持 C++17 的编译器；Windows 额外需要 Winsock（MinGW 下链接 `ws2_32`）。

### 3.1 CMake（推荐）

本仓库曾用 CMake 3.9 验证；如使用更新版本也可以：

```bash
mkdir -p backend/build
cd backend/build
cmake .. -G "MinGW Makefiles"     # Linux/macOS 去掉 -G
cmake --build . -- -j2
ctest --output-on-failure
```

Windows 下生成 `backend/build/bluff-server.exe`；Linux/macOS 生成 `backend/build/bluff-server`。

### 3.2 直接编译（Windows MinGW）

```bash
g++ -std=c++17 -O2 -pthread -Ibackend/src \
  backend/src/main.cpp backend/src/engine.cpp backend/src/server.cpp \
  -o backend/build/bluff-server.exe -lws2_32
```

Linux/macOS 将 `-lws2_32` 换成 `-pthread` 即可（源码已带 POSIX socket 分支）。

## 4. 运行

从仓库根目录启动，才能让 `--static static` 指向前端：

```bash
./backend/build/bluff-server.exe --port 9000 --static static --verbose
# 浏览器打开 http://127.0.0.1:9000/
```

Windows PowerShell 也可以：

```powershell
.\backend\build\bluff-server.exe --port 9000 --static static
```

参数：

| 参数 | 默认 | 说明 |
| --- | --- | --- |
| `--port` | `9000` | 监听端口 |
| `--host` | `0.0.0.0` | 监听地址 |
| `--static` | 空 | 静态目录；提供 `/` 和静态文件；空则只提供 API |
| `--verbose` | 关 | 打印 HTTP/WS 连接与关键动作 |
| `--help` | — | 帮助 |

同源部署时前端默认配置即可工作。若前后端分端口，在页面加载 `main.js` 前设置 `window.__BLUFF_CONFIG__ = { apiBase: "http://127.0.0.1:9000", wsPath: "/ws" }`，服务端已发送 CORS 头。

## 5. 接口

REST：

| 方法 | 路径 | 说明 |
| --- | --- | --- |
| GET | `/api/health` | 健康检查 |
| POST | `/api/rooms` | 创建房间，返回 session |
| GET | `/api/rooms/{code}` | 房间摘要 |
| POST | `/api/rooms/{code}/join` | 加入房间，返回 session |

WebSocket：`/ws?room=CODE&token=TOKEN&v=1`。

完整字段、动作、事件、错误码和 JSON 示例见 [`doc/api.md`](../doc/api.md) 与 [`doc/examples/`](../doc/examples/)。实现遵循以下关键点：

- 首帧必须是 `state`，其中 `payload.view` 是按玩家生成的 `GameView`。
- 客户端动作 `{v,type,actionId,baseSeq,payload}`；`actionId` 去重，`baseSeq` 不一致返回 `STALE_STATE` 并补发当前状态。
- 支持 `ready/start/addAI/removeAI/play/challenge/pass/rematch/leave/sync/ping`。
- 鉴权/房间/协议错误用关闭码 `4400/4401/4402/4403/4404`；正常关闭 `4410` 或 `1000`。

## 6. 测试

### 规则单元测试

```bash
cd backend/build
ctest --output-on-failure
```

覆盖：发牌数量/排序、视图脱敏、先手限制、宣称数量与牌面、真假揭牌、两次过牌、2 人锁名结束、非法动作、history 截断与 seq。

### 手工联调

1. 启动服务并打开 `http://127.0.0.1:9000/`。
2. 创建 2 人/3 人房间，添加 AI，准备并开始。
3. 出牌、揭牌、过牌，观察服务端日志和 `doc/api.md` 的视图字段。
4. 用两个浏览器加入同一房间，验证个性化手牌和 `reveal` 只公开被查组。

开发时使用过 Node fetch + WebSocket 的端到端脚本（不随交付提交，位于 `.probe/`）；建议后端同学在改动协议后至少重新跑一遍 3 人全流程。

### 前端测试

```bash
npm test
```

## 7. 演示 AI 的边界

`backend/src/server.cpp` 中的 `chooseAIAction` 只读取该 AI 自己的 `GameView` 与 `YouActions`：

- 优先出真牌/王，偶尔 bluff；
- 根据最后出牌张数、手牌数量和概率决定揭牌/过牌；
- 所有动作先经 `applyAction` 裁判，非法时回退到合法过牌/揭牌。

它是演示机器人，不等同于课程报告中的正式人机策略；正式 AI 可在相同公开信息约束下替换。

## 8. 已知限制

- 单进程内存状态；重启后房间丢失。
- 未实现自动重连、旁观、聊天、持久化、排行榜。
- 未做 TLS；生产部署应在反向代理后使用 `wss`。
- 演示 AI 只做合法决策，不追求强度；无超时托管。
- WebSocket 仅支持单帧文本消息（最大 1 MiB），不支持分片。
- 当前主要验证环境为 Windows 10/11 + MinGW-w64 + Chrome/Edge。

## 9. 课程分工与许可

课程项目分工见根目录 [`README.md`](../README.md) 与 `doc/程序设计.md`。代码沿用仓库 MIT 许可，见 [`LICENSE`](../LICENSE)。
