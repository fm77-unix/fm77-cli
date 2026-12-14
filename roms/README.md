# ROM 镜像目录

本目录默认空白。出于版权原因，工程不附带任何富士通 ROM。

把 ROM 文件放在这里（或用 `--rom-dir /path/to/roms` 指向别处），文件名需与原模拟器一致。

FM-77 常用文件：

- `WB11_12.ROM`（整合启动 ROM，0x1000 字节；存在时优先）
- 或 `BOOT_BAS.ROM` / `BOOT_DOS.ROM` / `BOOT_MMR.ROM` / `BOOT_2HD.ROM`（各 0x200 字节）
- `SUBSYS_A.ROM` / `SUBSYS_B.ROM` / `SUBSYS_C.ROM` / `SUBSYSCG.ROM`（子 CPU 固件）
- `FBASIC30.ROM`（FM-BASIC）

FM-8 常用：`BOOT_BAS8.ROM`、`BOOT_DOS8.ROM`、`SUBSYS_8.ROM` 等。

完整文件名清单见 `src/vm/fm7/fm7_common.h` 中的 `ROM_*` 宏，以及 `src/vm/fm7/mainmem_utils.cpp` / `display.cpp` 的读取逻辑。
