# 剥离与平台移植记录

## 目标

从 `../common-src-project`（多机种模拟器公共源码）中只保留 FM-8 / FM-7 / FM-77 相关部分，使模拟器无 SDL/X/Windows 依赖，可作为纯 CLI 程序运行；GUI 后端作为可选项。

## 文件裁剪

保留：

- 框架：`common.*`、`config.*`、`emu.*`、`fifo.*`、`fileio.*`、`debugger.cpp`
- 通用设备：`vm/` 根目录下的 6809、Z80、memory、io、event、disk、mb8877、AY-3-8910、YM2203、fmgen 等
- 机器：`vm/fm7/*`、`vm/fmgen/*`
- CLI 新增：`src/cli/*`

移除：

- 其他 60+ 机型的 `vm/<machine>/` 目录
- `src/win32/*`（Win32 + DirectX/DirectInput/DirectSound 前端）
- `src/res/*`、`zlib-1.2.11/*`、`vc++2008/*`、`vc++2013/*`

裁剪后源码从 21 MB / 1065 个文件降到约 1.9 MB / 121 个文件。

## 关键改造

### 平台抽象层

- 用 `src/cli/osd.h/.cpp` 替代 `src/win32/osd.h` 及 `osd_*.cpp`。
- `emu.h` 新增 `OSD_CLI` 分支（`FM77CLI_CLI_BUILD` 触发），include `cli/osd.h`。
- `OSD` 实现：键盘（VM VK 码）、帧缓冲、控制台输出、睡眠、锁、no-op 声音、no-op 调试器、最小 bitmap 辅助。
- Win32 GDI 类型 `bitmap_t/font_t/pen_t` 用 `std::vector<scrntype_t>` 等中性结构替代。
- `OSD_CONSOLE_*`、`VK_*`、`KEY_KEEP_FRAMES` 在 CLI 构建中集中定义。

### 兼容性补丁

| 问题 | 处理 |
| --- | --- |
| `common.h` 无条件 `#include <io.h>` | `src/cli/compat/io.h` 映射到 `<unistd.h>/<fcntl.h>` |
| `fifo.cpp` `#include <malloc.h>` | `src/cli/compat/malloc.h` 映射到 `<stdlib.h>` |
| MSVC `_tcs*` / `my_tcs*_s` 双参数重载 | 在 `common.h` 补 POSIX 映射与两参数重载 |
| `vswprintf` POSIX 需要长度参数 | 在 `common.cpp` 按编译器分支 |
| `register` 关键字与 C++17 冲突 | 工程降到 C++14 |
| `INT_MAX`/`std::string`/`std::toupper` 缺少头文件 | 在 `common.h` / `common.cpp` 补齐 |
| `debugger_thread_t` 在非 Win32 下用了 `int pthread_t` | `emu.h` 改为 `pthread_t`，`emu.h` 引入 `<pthread.h>` |
| VM 源码依赖全局 `osd` | `cli/osd.cpp` 定义全局别名，`EMU` 构造时赋值 |
| `mc6809_base.cpp` 调用 `osd->check_feature()` | CLI OSD 提供该查询 |
| `disk.cpp` 中 `min(size_t, uint32_t)` 歧义 | 显式转换为 `uint32_t` |
| ROM 路径固定到 `~/CommonSourceCodeProject` | `common.cpp` 在 CLI 构建中改用全局 `fm77cli_resource_dir`（`--rom-dir`） |
| `floppy_2HD.cpp` 在非 FM77 机型上声明不匹配 | CMake 按机型选择设备源文件 |

### 构建选项

- `FM77CLI_MACHINE`：选择目标机型宏（默认 `_FM77`）。
- `WITH_SDL=ON`：编译 `src/cli/sdl_backend.cpp`，提供 `DisplayBackend` 接口与 SDL2 实现；默认关闭时该接口仍声明在 `osd.h`，但无任何 SDL 头文件被包含。

### 已知限制

- CLI 声音后端刻意静音（`update_sound()` 直接返回 0 extra frames）。
- 无交互式调试器 UI，`USE_DEBUGGER` 相关 OSD 方法为空实现。
- `--binary` 选项调用 `VM::load_binary()`，但 FM-7 系列 VM 未实现该方法，实际为 no-op；请用软盘/磁泡/ROM 加载程序。
- 无 ROM 时屏幕为空白，这是正常现象。
