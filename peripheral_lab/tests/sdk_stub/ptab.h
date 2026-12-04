/*
 * ptab.h 的替身（仅主机语法检查用）。
 *
 * 真实 ptab.h 在构建目录里，是生成物，不该被 tests 直接 include。
 * 这里只抄我们要用的几个常量，数值对照
 * peripheral_lab/project/build_sf32lb52-lchspi-ulp_hcpu/ptab.h：
 *   FS_REGION_START_ADDR (0x129A0000)
 *   FS_REGION_SIZE       (0x00400000)
 */
#ifndef FOCUS_SDK_STUB_PTAB_H
#define FOCUS_SDK_STUB_PTAB_H

#define FS_REGION_START_ADDR (0x129A0000)
#define FS_REGION_SIZE       (0x00400000)

#endif /* FOCUS_SDK_STUB_PTAB_H */
