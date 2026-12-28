#pragma once

/* ILCE-7C fw 2.02：libInfraDlnaControl.so 固定段偏移与两处补丁偏移。
 * 该库由固件按需加载（进入 Send to Smartphone 等），运行期基址不固定；
 * 模块经 MEM v2 module_base() 从 /proc/self/maps 实时解析基址，写入前校验
 * 门禁字节，固件/库不符时拒绝修改。
 * 合并后由 PHONELINK 会话自动 armed，不再提供独立 DLNARAW 命令入口。 */
#define DLNA_RAW_LIB_NAME        "libInfraDlnaControl.so"
#define DLNA_RAW_OFF_GATE        0x3bd4cu
#define DLNA_RAW_GATE_LEN        12u
#define DLNA_RAW_OFF_PATCH1      0x3bd58u
#define DLNA_RAW_OFF_PATCH2      0x3d530u
#define DLNA_RAW_PATCH1_LEN      2u
#define DLNA_RAW_PATCH2_LEN      4u

/* 事件型钩子：im.elf（ET_EXEC，固定基址 0x8000）内 IMDB 模块打开入口
 * `im_open_module(id, a1, a2)`；固件打开 0x141（DlnaControl）模块后库即
 * 已加载并初始化，由钩子回调在返回前解析基址并施加补丁（不做轮询）。 */
#define DLNA_RAW_IM_OPEN_VA      0x0000b7b0u
#define DLNA_RAW_IM_OPEN_LEN     12u
#define DLNA_RAW_IMDB_ID_DLNA    0x00000141u
