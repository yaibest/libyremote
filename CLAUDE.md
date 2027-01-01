# libyremote

YRemote 的引擎拆出来的库（2026-12-22，YRemote 的第 12 批 E1）：被控端、控制端、系统服务和显示画面的 CUI 部件。YRemote 和 ycode 都以 submodule 引用它（`third_party/libyremote`），不反过来。设计、实测、踩过的坑在 YRemote 的 `docs/`（`docs/design/embed.md` 是接法）；这里只放规则。

## 库的规矩

- **不认识具体的程序**：不定义 ybase 的 `YB_APP`，不写死程序名、数据目录、服务名。程序名、服务和管道的名字、launchd 的标签从 `yr_ident_get()` 取（`yremote/base/ident.h`，程序启动时 `yr_ident_set`）；数据目录由程序经各部分的 `*_cfg` / 选项传进来。协议里的名字（`yremote/1`、平台的型号 `yremote`、libnpf 的模块）属于协议，不算程序名。
- **include 一律带 `yremote/` 前缀**：`#include "yremote/viewer/viewer.h"`。不带前缀的 `base/…`、`os/…` 是 ybase 的。`tools/check-deps.sh` 查这条。
- **对外的接口**只有 `viewer.h`、`host.h`、`service.h`、`service/granted.h`（只认凭据的被控端，ycode 的 `--desk-agent` 用）、`remote_view.h`、不要画面、只要文件和端口的 `viewer/tools.h` 和它的另一头 `service/user_host.h`（ycode 的远程环境用，通道由程序自己的连接带）、它们的页面 `files_page.h` 和 `ports_card.h`、手机应用用的 `viewer/phone.h`（连同 `viewer/touch.h`、`viewer/keypad.h`）、桌面和手机共用的 `viewer/account.h`（账号和设备列表）、`viewer/book.h`（手机的平台配置、保存的和最近的、去连）、`viewer/termkeys.h`、`proto/cards.h`、`proto/recent.h`、`proto/home.h`、`proto/invite.h`、`proto/qr.h` 和它们要的 `proto/caps.h`、`proto/input.h`、`proto/grant.h`；其余头文件不保证稳定。一次性凭据怎么用、能带什么、各种拒绝：`docs/grants.md`。符号一律 `yr_` 前缀。
- `YREMOTE_*` 环境变量开关是调试用的，留在库里，名字不改。
- 界面文字：库里的部件不自己写给人看的词（`remote_view` 没有文字）；以后的部件（标签条、控制中心）走 YKit 的多语言，词放在库自己的语言目录里。

## 语言、依赖、约束

和 YRemote 的 `CLAUDE.md` 相同：纯 C99（平台层在系统要求时用 Objective-C，COM 用 C），Apache-2.0，依赖只用宽松许可证；一切有上限、热路径不 malloc、不阻塞；解析外部输入的代码都有 fuzz target；性能结论要有测量数字。只看 GPL / AGPL 产品的文档，不看源码。

依赖：程序带来 ybase、libnpf、libuv、yyjson、Monocypher、CUI、YKit（`cmake/deps.cmake` 是 YRemote 的做法）；库自己带 Opus 和 zstd（`third_party/`，vendored，`README.yremote.md` 记版本和改动），换了更新 `THIRD-PARTY-LICENSES.txt`。

## 目录与分层

| 层 | 目录 | 可以依赖 |
|---|---|---|
| 基础 | `src/yremote/base/`：带上限的字节缓冲、队列、按键表、编解码词汇、程序的身份（`ident.h`） | libc、ybase 的 base |
| 协议 | `src/yremote/proto/`：被控端和控制端之间的全部约定 | base |
| 平台 | `src/yremote/os/`：截屏、编解码、注入、服务、权限，文件按“能力_平台”命名；和 ybase 同名的头文件不放这里 | base、ybase 的 base 和 os |
| 会话 | `src/yremote/session/`：libnpf 之上的连接、服务、流、档位、LTR | base、proto、os、libnpf |
| 被控端 | `src/yremote/host/` | base、proto、os、session |
| 服务 | `src/yremote/service/`：系统服务和会话进程、数据目录的设置 | base、proto、os、session、host |
| 控制端核心 | `src/yremote/viewer/`；不碰 CUI | base、proto、os、session |
| 界面 | `src/yremote/ui/`：CUI 部件 | base、proto、os、viewer、CUI、YKit |

手机（iOS、Android，CMake 里的 `YR_PHONE`）只构建控制端：没有 host、service、ui 和桌面的注入、截屏。手势和画面摆在哪的规则在 `viewer/touch.c`，应用只交手指、画图；**Swift、Kotlin 的画面组件不放在这个库里**，在 `yaibest/yremote-kit`（YRemote 的 `docs/design/mobile.md`）。

Android 上系统接口只在 Java 里有的两样由应用告诉库（`os/android.h`，JNI 装好引擎前说一次）：有哪些解码器，和怎么发 HTTPS 请求。

CMake 目标：每层一个静态库（`yr_base` … `yr_service`），程序链接 `yremote_core`（`yr_service`、`yr_host`、`yr_viewer`）和 `yremote_ui`；只要文件和端口的链接 `yr_tools`、`yr_tools_host`、`yremote_tools_ui`（不带 Opus、截屏和服务，Linux 也能用）。新文件放进所属的层并更新 `CMakeLists.txt`。

## 构建与测试

- `tests/run.sh`：分层检查、单元测试（ASan/UBSan）、fuzz 种子；后面的参数交给 `yremote_unit`，没有硬件编码器的机器用 `-video_codec -video_rate -video_floor -video_colour -video_crowd`。共用库从 `YREMOTE_DEPS_DIR` 找，默认是库所在的目录（程序的 `third_party/`）；单独检出时先由 `tools/fetch-deps.sh` 按 `deps.lock` 拉到 `build/deps/`。
- `yremote_host_unit`（`tests/unit/host_unit.c`）：把 `host/host.c` 整个包进来，节点、用户的进程、编码器都是测试自己的，用来定“什么时候到什么”；不要网络、屏幕和编码器，三个系统都跑。
- `yremote_view_unit`（`tests/unit/view_unit.c`）：画面画进窗口（CUI 的软件渲染），100–200 % 各种缩放下和原图逐像素比；macOS、Windows 跑，不要编码器和窗口。
- CI（`.github/workflows/ci.yml`）：macOS、Linux 跑 `tests/run.sh`，Windows 用 VS 2022 构建并跑单元测试，再用 MinGW-w64 交叉构建（ycode 的 Windows 版用它，只构建不跑）。会编码的五个测试不在 CI 里跑，原因写在文件开头。
- **版本**：`src/yremote/version.h`（`YREMOTE_LIB_VERSION_*`）和 `CHANGELOG.md` 最新的一节一致，`tools/check-deps.sh` 查。0.x 期间 minor 升级可以不兼容；改了对外的接口就升版本，并写进 `CHANGELOG.md`。
- **依赖的版本**：`deps.lock` 跟着 YRemote 钉的提交走，YRemote 升了指针这里也升。用到共用库的新接口时，把 `CMakeLists.txt` 里 `yremote_need` 的最低版本一起升。
- 手机的构建由 yremote-kit 的 `tools/build-engine.sh` 做（YRemote 里是 `tools/build-phone.sh`）；改了 `os/`、`session/`、`viewer/` 后跑一次，两个平台都要能过。
- 改到解析外部输入的代码后跑 `tools/fuzz.sh 60 <目标>`。
- 程序的端到端检查（服务、重连、文件、声音、多显示器）在 YRemote 的 `tests/run.sh`；改了库要在 YRemote 里跑一遍，Windows 在 102windev 上构建和跑单元测试（YRemote 的 `tools/win-build.sh`）。
- 改库的流程：在 submodule 里提交、推送 `main`，再在 YRemote、ycode 里提交新的指针，两边钉同一个提交。
