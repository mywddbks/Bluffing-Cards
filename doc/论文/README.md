# 唬牌毕业论文与展示

本目录存放《唬牌：面向不完全信息博弈的轻量级网页卡牌游戏设计与实现》的 LaTeX 源文件、编译产物与 Beamer 展示。

## 目录

```
doc/论文/
├── main.tex              # 论文主文件（封面、声明、摘要、目录、正文组装）
├── chapters/
│   ├── ch1.tex ~ ch8.tex # 正文八章
├── refs.tex              # 参考文献（顺序编码，手工 thebibliography）
├── thanks.tex            # 致谢
├── main.pdf              # 论文成品（A4）
├── beamer/
│   ├── main.tex          # 展示源文件
│   └── main.pdf          # 展示成品（16:9，13 页）
├── .gitignore
└── README.md
```

## 编译

环境：TeX Live 2026（XeLaTeX + xdvipdfmx），Windows 字体 SimSun / SimHei / Times New Roman / Consolas。

在本目录执行：

```bash
xelatex -no-pdf -interaction=nonstopmode -output-directory=build main.tex
xelatex -no-pdf -interaction=nonstopmode -output-directory=build main.tex
xdvipdfmx -q -o build/main.pdf build/main.xdv
cp build/main.pdf main.pdf
```

Beamer：

```bash
cd beamer
xelatex -no-pdf -interaction=nonstopmode -output-directory=build main.tex
xelatex -no-pdf -interaction=nonstopmode -output-directory=build main.tex
xdvipdfmx -q -o build/main.pdf build/main.xdv
cp build/main.pdf main.pdf
```

> 本机沙箱环境禁止 XeLaTeX 直接写 PDF（`! I can't write on file '...pdf'.`），因此采用 `-no-pdf` 生成 XDV、再用 `xdvipdfmx` 转 PDF 的两步方式。普通桌面环境也可以直接 `latexmk -xelatex main.tex`。

## 版式说明

- A4，上下 2.54 cm、左右 3.17 cm；正文 1.5 倍行距，中文小四宋体、英文小四 Times New Roman。
- 章标题小三黑体居中，节标题四号黑体，小节小四黑体。
- 封面与声明不编页码；摘要与目录用大写罗马数字，正文用阿拉伯数字连续编号。
- 页眉五号宋体、章节名居中；页脚页码居中。
- 图表按章编号，表用三线表，图题在下、表题在上。
- 参考文献五号，顺序编码，悬挂缩进。

## 说明

论文中的实现与测试数据来自本仓库 `static/`、`tests/` 与 `backend/`：前端 33 个用例、后端 engine 测试、3 人 WebSocket 联机冒烟。C++ 服务端为单进程内存态实现，未实现自动重连、旁观、聊天、TLS 与持久化，正文与展示中均作为明确限制列出。
