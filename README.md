# SorceryFontHook

面向 Steam Windows 及 Steam Deck（Proton）版《巫术！》（*Sorcery!*）的现代中文化套件，集成了 **Win32 原生渲染与语言热切换运行时**、**法术书图形设置程序**、**编译期 AST 译文与字体打包工具链**，以及 **ParaTranz 在线校对油猴脚本**。

项目全程采用 **零改原版文件** 的覆盖架构：安装与运行期间保持原版 `Sorcery!.exe` 与全部 `*.obb` 只读不变，通过轻量 `version.dll` 代理注入核心运行时，并从紧凑的单文件语言包 `locale.sfhpak` 按需提供本地化资源。整包体积控制在 **17 MiB 左右**，同时兼顾 Windows 与 Steam Deck / Linux（Proton）环境。

> **当前版本支持范围**：完整提供 *Sorcery! 1* 与 *Sorcery! 2* 的游玩汉化、译文在线追更与网页校对；编译器、分卷语言包与校对拓扑工具链已统一扩展至 *Sorcery! 1–4* 卷。

---

## 目录

- [核心特性](#核心特性)
- [整体架构](#整体架构)
- [玩家安装与使用指南](#玩家安装与使用指南)
- [设置程序与配置项说明](#设置程序与配置项说明)
- [默认字体方案与自定义字体](#默认字体方案与自定义字体)
- [译者与 ParaTranz 校对工作流](#译者与-paratranz-校对工作流)
- [项目结构](#项目结构)
- [开发者构建与验证](#开发者构建与验证)
- [云端自动同步与发版说明](#云端自动同步与发版说明)
- [常见问题与合规声明](#常见问题与合规声明)

---

## 核心特性

### 1. 高清双层矢量字体与中文排版引擎（`runtime/`）

- **DirectWrite 原生像素 + 解析矢量 MTSDF 双层渲染**：小字号正文与工具栏走 DirectWrite 原生像素光栅层，笔画锐利清晰；大字号标题、缩放或旋转文本自动切至四点 RGSS 解析矢量多通道距离场（RGBA8 MTSDF）图集，边缘平滑无灰雾、无串边。
- **按需懒加载与任意字体替换**：9 套随包字体在启动时延迟加载，大幅降低启动开销与空闲内存；支持在设置程序中自由更换任意 Windows 系统字体或本地 `.ttf` / `.otf` / `.ttc` / `.otc` 字体，中英混排时保留原版西文字形、字距与连字。
- **中文精细排版**：内置 JIS 禁则避头尾（宽松 / 严格）、光学标点挤压（关闭 / 标准 / 严格）、中西文自动六分空、正文强调样式切换（粗体 / 粗斜体 / 斜体，斜体强调后自动补尾空），并在单次重排中同步完成断行与两端对齐。
- **战斗标点与代词自然衔接**：按规则清理剧情拼接、动态句、行内标签与战斗文本中的多余空格与重复标点，并支持独立词条表驱动的守护灵译名、战斗怪物名称与人称代词替换。

### 2. 全界面实时双语热切换

- **快捷键一键切换（默认 `Q` 键）**：无需重启游戏即可在中英文之间实时来回切换，支持在设置程序中自定义按键或关闭。
- **全场景覆盖**：同步刷新同屏多段历史剧情、已选选项标题、全部三类选项入口（保留原版居中宽度与自适应高度）、序章与尾声、地图旗帜与地名、时间倒流提示、背包、法术书前言与施法描述、守护灵页、确认弹窗、悬浮提示、制作人员页，以及战斗与掷骰界面。
- **格式化文案双语溯源**：对游戏内动态拼接的格式化文本建立有界双向溯源缓存，确保带变量的提示语、倒流地名、属性与押注在任意语言下启动后都能完整双向切换。

### 3. 零改原版文件的资源覆盖与跨端兼容

- **轻量 `version.dll` 代理（5 KiB）**：通过系统库导出转发机制随游戏自动加载 `SorceryFontHook.dll`，缺失 Hook 时安全放行游戏原版逻辑；Windows 与 Steam Deck / Linux（Proton）共享同一份通用发行包。
- **`SFHPAK01` 紧凑语言包**：在内存路由层直接拦截 `PAK_Item::data` 与故事根 `INKKnot`，无需解包或改写游戏原版 OBB；同步支持按卷拆分 `locale-s1.sfhpak`～`locale-s4.sfhpak`。
- **按模块独立 ABI 自检**：运行时逐项核对游戏内 Objective-C 类、Selector、类型编码与成员变量偏移；任一扩展模块条件不满足时仅停用该模块并保持游戏原行为。

### 4. 法术书桌面设置程序（`settings-app/`）

- 仿游戏手绘法术书界面，静态内嵌全部界面素材，支持高刷新率翻页动画、等比自由缩放与高分屏 DPI 适配。
- 集成了 **启动游戏、修复汉化、在线更新（支持多镜像与中途取消）、本地导入更新包、卸载汉化、实时预览、可视化参数调节、书页内字体选择器、缺字检查、配置片段编辑与诊断信息复制**。

### 5. 编译期 AST 模板引擎与 ParaTranz 校对脚本（`compiler/`、`review-script/`）

- **编译期 AST 精确写回**：从 `utf8/模版句/` 单一权威输入出发，在编译阶段直接按槽位重写故事与战斗 AST，阻断未译英文模板倒灌覆盖已译中文叶子，并自动产出缺槽、中英混排、纯英文模板与未译内叶 QA 报告。
- **ParaTranz 油猴校对脚本（v0.5.0）**：采用原生压缩分片拓扑与直通 AST 组句，提供完整中英原貌预览、分支流程图、战斗前后衔接预览、带模板序列完整句 TXT 导出、批量 TXT 回贴生成草稿，以及按当前登录账号逐条写回。

---

## 整体架构

```mermaid
flowchart LR
    subgraph Author["译文与校对闭环"]
        PT["ParaTranz 项目 14173"]
        US["review-script<br/>油猴校对脚本 v0.5.0"]
        UTF8["utf8/模版句/<br/>权威译文输入"]
        PT <--> US
        PT --> UTF8
    end

    subgraph Build["编译与打包工具链 (compiler/)"]
        LC["locale_compiler.py<br/>编译期 AST 改写 + QA"]
        VF["build_vector_fonts.py<br/>9 套矢量字体子集与校准"]
        PAK["locale_pak.py<br/>SFHPAK01 语言包"]
        PKG["sorcery_build.py<br/>通用包 + 轻量更新包"]
        UTF8 --> LC --> PAK --> PKG
        VF --> PKG
    end

    subgraph Runtime["游戏运行时 (runtime/ + shared/)"]
        PROXY["version.dll<br/>5 KiB 转发代理"]
        DLL["SorceryFontHook.dll<br/>核心 Win32 x86 Hook"]
        FONT["双层矢量字图<br/>DirectWrite + RGSS MTSDF"]
        TYPO["JIS 排版引擎<br/>禁则 + 挤压 + 标点清洗"]
        HOT["全界面双语热切换<br/>剧情 + 选项 + UI + 战斗/骰局"]
        ROUTE["PAK 覆盖路由<br/>零改原版 OBB"]
        PROXY --> DLL
        DLL --> FONT
        DLL --> TYPO
        DLL --> HOT
        DLL --> ROUTE
        PAK -.-> ROUTE
    end

    subgraph Settings["桌面管理 (settings-app/ + shared/)"]
        APP["SorceryFontHook Settings.exe<br/>设置 + 字体选择 + 在线更新 + 修复"]
        INI["SorceryFontHook.ini<br/>统一配置文件"]
        APP <--> INI
        INI -.-> DLL
        APP -.->|"下载 / 导入更新包"| PAK
    end
```

---

## 玩家安装与使用指南

### Windows 安装（首次）

1. 完全退出正在运行的 *Sorcery!*。
2. 前往 GitHub [Releases](https://github.com/psychommuhalo/SorceryFontHook/releases/latest) 下载最新的 `SorceryFontHook.zip`。
3. 将压缩包内容**直接解压到游戏根目录**（与 `Sorcery!.exe`、`common.obb` 同级），解压后核心结构如下：

```text
<Sorcery! 游戏根目录>/
├── Sorcery!.exe                      # 原版游戏程序（保持不变）
├── common.obb / s1*.obb / s2*.obb    # 原版游戏资源（保持不变）
├── version.dll                       # 汉化加载代理
├── SorceryFontHook Settings.exe      # 法术书汉化设置程序
└── SorceryFontHook/
    ├── SorceryFontHook.dll           # 核心运行时 DLL
    ├── defaults/                     # 默认配置与核心文件恢复副本
    ├── localization/                 # locale.sfhpak 语言包与更新清单
    └── mods/                         # 随包矢量字体、贴图与用户配置
```

4. 之后直接从 Steam 启动游戏，或双击 `SorceryFontHook Settings.exe` 调整设置并启动。

### Steam Deck / Linux（Proton）安装

1. 下载同一份 `SorceryFontHook.zip`，直接解压到 *Sorcery!* 的游戏根目录。
2. 在 Steam 库中右键 *Sorcery!* → **属性** → **通用** → **启动选项**，填入：

```bash
WINEDLLOVERRIDES="version=n,b" %command%
```

3. 正常启动游戏即可生效。

### 更新译文

- **在线更新（推荐）**：退出游戏后打开 `SorceryFontHook Settings.exe`，点击左侧「在线更新」。若直连 GitHub 较慢，可翻至设置页将「更新镜像」切换为 `镜像1`、`镜像2` 或 `镜像3`。
- **本地导入**：退出游戏后下载 `SorceryFontHook-LocaleUpdate.zip`，在设置程序首页点击「本地导入」或将压缩包拖入窗口。

### 快捷键与日常操作

- **游戏内实时切语**：默认按 `Q` 键即时切换简体中文与原版英文；可在设置页改为任意单键或关闭。
- **修复汉化**：若误删核心文件或配置损坏，在设置程序首页点击「修复汉化」即可校验并恢复核心文件。
- **卸载汉化**：退出游戏后，在设置程序首页点击「卸载汉化」，或直接删除根目录的 `version.dll`、`SorceryFontHook Settings.exe` 与 `SorceryFontHook/` 文件夹即可恢复原版，Steam 更新或验证文件完整性前也无需复杂还原步骤。

---

## 设置程序与配置项说明

双击 `SorceryFontHook Settings.exe` 可翻阅三组法术书跨页：

| 书页 | 左侧功能 | 右侧功能 |
|---|---|---|
| **首页** | 启动游戏、修复汉化、在线更新（含进度与取消）、本地导入、卸载汉化 | 实时文本预览（正文、提示语、选项、地图旗帜）、正文字号与地图旗帜字号滑块 |
| **设置页** | 正文强调（粗体 / 粗斜 / 斜体）、避头尾（宽松 / 严格）、行排版与挤压（关闭 / 标准 / 严格）、游戏语言（中文 / English）、切换语言热键（关闭 / `Q` / 自定义）、更新镜像（官方 / 镜像1～3）、语言选择器开关、标点修正开关、已审核进度开关，以及自定义字体 / 打开日志 / 打开目录 / 复制诊断入口 | 强调效果实时预览、矢量缺字检测（支持粘贴文本或扫描全量译文）、配置片段查看与编辑 |
| **图鉴页** | 随机原版怪物插画展示 | 随机原版怪物插画展示 |
| **自定义字体页** | 9 个字体槽位分组管理与一键批量预设（正文 / 界面 / 选项 / 全部）、清空全部 | 实时字体预览、书页内字体选择器（支持系统字体、本地 TTF/OTF/TTC/OTC、TTC 多字面切换、中英文/拼音/首字母检索与「仅中文」筛选） |

全部玩家配置统一保存在 `SorceryFontHook/mods/SorceryFontHook.ini`（UTF-8 编码，默认模板见 [config/SorceryFontHook.release.ini](config/SorceryFontHook.release.ini)）：

| 配置段 | 键名 | 默认值 | 说明 |
|---|---|---|---|
| `[general]` | `font_scale` | `1.15` | 全局字号倍率（`0.5`～`2.0`），修改后重启游戏生效 |
| `[general]` | `map_label_scale` | `1.5` | 地图旗帜与地名倍率（`0.5`～`3.0`） |
| `[general]` | `body_italic_style` | `bold` | 中文正文强调样式：`bold` / `bold_italic` / `italic` |
| `[general]` | `kinsoku_mode` | `strict` | 中文断行禁则：`strict`（严格）/ `loose`（宽松） |
| `[general]` | `typography_mode` | `standard` | 光学标点挤压与行排版：`off` / `standard` / `strict` |
| `[general]` | `cjk_latin_spacing` | 随排版模式 | 中西文自动间距，可显式设为 `on` 或 `off` |
| `[general]` | `combat_zh_punctuation_cleanup` | `on` | 剧情拼接与战斗标点清洗开关 |
| `[general]` | `ui_text_localization` | `on` | 原生 UI 文本本地化与双语热切开关 |
| `[language]` | `profile` | `zh-CN` | 默认启动语言：`zh-CN` 或 `original` |
| `[language]` | `show_selector` | `off` | 是否在启动前弹出语言选择窗口 |
| `[language]` | `toggle_key` | `Q` | 游戏内实时切换语言快捷键（空值或 `off` 表示关闭） |
| `[update]` | `mirror_url` | 空（官方） | 在线更新镜像前缀或完整 `locale-update.json` 地址 |
| `[update]` | `show_reviewed_progress` | `off` | 在线更新时是否额外显示 ParaTranz 已审核进度 |
| `[vector_fonts]` | 9 个游戏字体名 | 空（随包字体） | 自定义覆盖：`system:字体家族` 或 `file:相对/绝对路径#字面索引` |

---

## 默认字体方案与自定义字体

发布包内置 6 款开源主字体与 2 款缺字兜底字体（全部核实为 OFL 开源授权，子集化覆盖 7,314 全常用字与符号，配置文件见 [config/font-build.toml](config/font-build.toml)）：

| 游戏原字体槽位 | 用途场景 | 默认随包字体 | 样式合成 |
|---|---|---|---|
| `Baskerville` | 故事正文标准体 | 京华老宋体 GB（`京華老宋体GB.ttf`） | 正体 |
| `Baskerville-Bold` | 故事正文粗体 / 默认强调 | 京华老宋体 GB（`京華老宋体GB.ttf`） | 自动加粗 |
| `Baskerville-BoldItalic` | 故事正文粗斜体 | 京华老宋体 GB（`京華老宋体GB.ttf`） | 自动加粗 + 斜体 |
| `Baskerville-Italic` | 选项按钮与斜体提示 | 司源赢宋（`CorpSrcWinSong-.4.ttf`） | 自动斜体 |
| `Helvetica` | 界面标准体 | FrexSansGB Medium（`FrexSansGB-Medium.ttf`） | 正体 |
| `Helvetica-Bold` | 界面粗体 / 地图旗帜 | FrexSansGB Bold（`FrexSansGB-Bold.ttf`） | 粗体 |
| `Helvetica-Oblique` | 界面斜体 | FrexSansGB Bold（`FrexSansGB-Bold.ttf`） | 自动斜体 |
| `Journal` | 手写笔记与日志 | 简笺体（`LikeJianJianTi-Regular-ntgt.ttf`） | 手写正体 |
| `ShangriLaNF` | 装饰大标题 | 小狼天穹体（`XiaoLangTianQiong.ttf`） | 装饰体 |

如需更换任意槽位字体，打开设置程序进入「自定义字体」选择系统字体或浏览本地字体文件并点击「应用字体」，系统会实时以 DirectWrite 矢量渲染并支持缺字兜底，无需任何离线转换工具。

---

## 译者与 ParaTranz 校对工作流

- **权威译文目录**：仓库中的 [utf8/](utf8/) 仅维护 `utf8/模版句/` 一套单一译文输入，由 [config/sources.json](config/sources.json) 声明全部文档路线、卷归属与翻译映射。
- **安装油猴校对脚本**：在 Chrome / Edge 的 Tampermonkey 中安装 [review-script/userscript/sorcery-paratranz-review.user.js](review-script/userscript/sorcery-paratranz-review.user.js)（详见 [review-script/README.md](review-script/README.md)），登录 ParaTranz 项目 `14173` 后在词条页右侧展开「Sorcery校对」。
- **核心校对能力**：
  - **直通 AST 完整句预览与流程图**：即时还原动态模板与内嵌叶子的真实显示效果，自动处理中文间多余空格与括号/分支衔接，并在战斗词条中展示前后场景衔接。
  - **AIPE / MTPE 校对闭环**：支持一键导出「带模板序列完整句」TXT 供外部校对或润色，完成后可将润色 TXT 直接拖回脚本生成批量草稿，并按精确行身份逐条写回 ParaTranz。
  - **SPA 翻页保活**：内置持久单例挂载与侧栏重挂监测，翻页、切文件或弹出独立只读窗时状态稳定保留。
- **译文 QA 检查**：编译译文包时会生成 `qa-report.json`，自动汇总 `missing_slots`（漏槽）、`mixed_fight_english` / `mixed_story_english`（中英混排）、`untranslated_template`（纯英文模板，编译期自动跳过不倒灌已译叶子）与 `untranslated_template_leaf`（中文外框夹未译英文叶子）。

---

## 项目结构

仓库按职责物理拆分为五大顶层代码目录与统一配置/验证目录，依赖单向清晰：

```text
SorceryFontHook/
├── SorceryFontHook.sln              # Visual Studio Win32 (x86) 解决方案（4 个原生工程）
├── runtime/                         # 核心游戏运行时（SorceryFontHook.dll + version.dll）
│   ├── include/sfh/                 # 公共运行时头文件（字体、MTSDF、排版、Hook、UI、配置）
│   └── src/                         # DirectWrite/MTSDF 图集、着色器、PAK 路由、双语热切、标点、守护灵、骰局
├── settings-app/                    # 法术书桌面设置程序（SorceryFontHook Settings.exe）
│   ├── manager_assets/              # 静态内嵌界面素材与内嵌子集字体 sfh_ui_body.ttf
│   └── *.cpp / *.h                  # 首页/设置/图鉴/选字器页面、翻页物理动画、在线更新与包导入
├── shared/                          # runtime 与 settings-app 共享的 UTF-8、JSON、归档与设置读写层
├── compiler/                        # Python 本地化编译、打包与作者工具链
│   ├── packager/                    # AST 编译器、SFHPAK01 读写、矢量字体构建、拓扑编译、发行校验
│   ├── template_lab/                # 四卷模板/额外词条/UI 词条提取、贴图校验、ParaTranz API 与分片交换
│   ├── subset_manager_font.py       # 设置程序内嵌字体子集生成器
│   └── check_markdown_links.py      # Git 跟踪 Markdown 相对链接校验器
├── review-script/                   # ParaTranz 油猴校对脚本源码（模块化 JS）、构建器与 Node 用例
├── config/                          # 发行默认 INI、字体构建清单、四卷文档与路线配置 sources.json
├── utf8/                            # 权威中文译文输入（utf8/模版句/）
├── tests/                           # 原生 C++ 套件（SorceryFontHookTests.exe）与 Python 自动化套件
└── .github/workflows/               # Fast checks、标签发布包、每日同步译文更新包工作流
```

---

## 开发者构建与验证

### 环境要求

- **原生构建**：Windows + Visual Studio Build Tools（`Release | Win32`，x86 工具集）
- **Python 工具链**：Python `3.11`，安装依赖：
  ```powershell
  py -3.11 -m pip install orjson -r requirements-font-converter.txt
  ```
- **校对脚本检查**：Node.js `24`
- **本地原版输入**：仓库父目录放置玩家合法拥有的 *Sorcery!* 游戏文件（含 `common.obb` 及各卷 OBB），`localization/source/` 放置解包后的原版 JSON / Ink 文本（已列入 `.gitignore`，不进入 Git）。

### 1. 原生编译与验证

```powershell
# 全量构建 4 个 Win32 Release 工程（SorceryFontHook.dll / version.dll / Settings.exe / Tests.exe）
MSBuild SorceryFontHook.sln /t:Rebuild /p:Configuration=Release /p:Platform=Win32 /m

# 运行全部原生自动化用例（传入真实游戏目录以启用完整路径核验）
$env:SORCERY_GAME_DIR = "d:\SteamLibrary\steamapps\common\Sorcery!"
.\out\Win32\Release\SorceryFontHookTests.exe

# 按关键字定向运行部分原生用例
.\out\Win32\Release\SorceryFontHookTests.exe --filter pak_route
```

### 2. 打包发行产物与核验

```powershell
# 打包通用完整玩家包（SorceryFontHook.zip，同时自动构建并校验 9 套随包矢量字体）
py -3.11 -B -X utf8 -m compiler.packager.sorcery_build package --output-dir .generated/release

# 独立核验随包矢量字体覆盖率与缺字数
py -3.11 -B -X utf8 -m tests.test_vector_fonts .generated/release/SorceryFontHook.zip

# 独立打包轻量译文更新包（SorceryFontHook-LocaleUpdate.zip + locale-update.json + qa-report.json）
py -3.11 -B -X utf8 -m compiler.packager.sorcery_build package-locale-update --output-dir .generated/update
```

### 3. 模板提取与作者工具（含 Sorcery! 3 / 4 支持）

```powershell
# 查看全部作者侧子命令（提取故事/战斗模板、额外词条、界面词条、贴图导出校验、ParaTranz 分片与覆盖审计）
py -3.11 -B -X utf8 -m compiler.template_lab --help

# 示例：提取 Sorcery! 3 / 4 故事与战斗模板
py -3.11 -B -X utf8 -m compiler.template_lab extract-story-templates --volumes 3 4 --output-dir .generated/s34
py -3.11 -B -X utf8 -m compiler.template_lab extract-fight-templates --volumes 3 4 --output-dir .generated/s34

# 重建设置程序内嵌中文字体子集（修改设置程序中文文案后执行）
py -3.11 -B -X utf8 compiler/subset_manager_font.py config/font-shared/京華老宋体GB.ttf
```

### 4. 油猴脚本构建与全量自动化检查

```powershell
# 重建油猴单文件脚本并校验语法
py -3.11 -B -X utf8 review-script/build_userscript.py
node --check review-script/userscript/sorcery-paratranz-review.user.js

# 运行全量 Node 用例（校对脚本、拓扑、写回与性能）
node --test (Get-ChildItem -Path review-script/tests -Filter '*.test.mjs' -File).FullName

# 运行全量 Python 自动化套件与 Markdown 链接检查
py -3.11 -B -X utf8 -m unittest discover -s tests -p "test_*.py"
py -3.11 -B -X utf8 compiler/check_markdown_links.py
```

---

## 云端自动同步与发版说明

仓库内置三条 GitHub Actions 自动化工作流：

- **[checks.yml](.github/workflows/checks.yml)（Fast checks）**：每次推送或 PR 自动在 `ubuntu-24.04` 核验 Markdown 链接、路线与编译器用例、打包契约、油猴脚本逐字节构建一致性及 Node 全量套件。
- **[sync-locale-update.yml](.github/workflows/sync-locale-update.yml)（同步译文更新包）**：每日 `UTC 16:00`（北京时间 `00:00`）自动检测 ParaTranz 项目 `14173` 变更，也可手动触发并勾选 `force_publish` 强制发布；1 分钟内完成全量译文拉取、AST 编译、QA 统计并滚动更新至 [locale-latest](https://github.com/psychommuhalo/SorceryFontHook/releases/tag/locale-latest)，供玩家设置程序直接一键在线更新。
- **[release.yml](.github/workflows/release.yml)（标签发布包）**：推送 `v*` 或 `sorceryfonthook-final-*` 标签时在自托管 Windows 构建机上执行完整 Win32 构建、全量校验并上传双包产物。

---

## 常见问题与合规声明

- **下载或更新译文失败**：在 `SorceryFontHook Settings.exe` 的设置页将「更新镜像」切换为 `镜像1` / `镜像2` / `镜像3` 重试，或手动从 GitHub Releases 下载 `SorceryFontHook-LocaleUpdate.zip` 使用「本地导入」。
- **遇到文字缺字或方块**：打开设置程序 → 翻到设置页右侧「缺字检查」粘贴对应文本或全量扫描，复制诊断详情反馈给译者，或在「自定义字体」页切换覆盖更广的系统字体。
- **版权与资源边界**：本仓库与发布包**仅包含汉化运行时代码、配置、开源 OFL 字体子集与社区中文译文**，严禁分发任何原版游戏二进制、原版 OBB 归档或原版英文资源；请通过正版渠道购买并安装 *Sorcery!*。
