#pragma once

/* ILCE-7C fw 2.02：libInfraDlnaControl.so 固定映射基址与两处补丁偏移。
 * 基址来自实机 /proc/<im.elf>/maps（无 ASLR）；写入前模块会校验门禁字节，
 * 固件/映射不符时拒绝修改。 */
#define DLNA_RAW_BASE            0x0e266000u
#define DLNA_RAW_OFF_GATE        0x3bd4cu
#define DLNA_RAW_GATE_LEN        12u
#define DLNA_RAW_OFF_PATCH1      0x3bd58u
#define DLNA_RAW_OFF_PATCH2      0x3d530u
#define DLNA_RAW_PATCH1_LEN      2u
#define DLNA_RAW_PATCH2_LEN      4u
