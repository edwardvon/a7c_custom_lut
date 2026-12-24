#pragma once

#include <stdint.h>

/* 相机当前 UI 语言，来自 libObj.so 的 LkmLanguageIF::GetMode()。
 * 与上游一致：只有 7（简中）/ 8（繁中）显示中文，其余语言回退 ASCII 英文。 */
#define ZVC_LANG_ZH_CN 7
#define ZVC_LANG_ZH_TW 8

/* 面板管理页文案 ID（由 preload 的 zvc_sd_lang_text 提供）。 */
enum {
    ZVC_TXT_TITLE = 0,
    ZVC_TXT_PACKS,
    ZVC_TXT_IMPORT,
    ZVC_TXT_DELETE,
    ZVC_TXT_ACTIVE_DOT,
    ZVC_TXT_ITEMS,
    ZVC_TXT_STAGED,
    ZVC_TXT_CURRENT,
    ZVC_TXT_DELETABLE,
    ZVC_TXT_CONFIRM_DEL,
    ZVC_TXT_HINT_PACKS,
    ZVC_TXT_HINT_IMPORT,
    ZVC_TXT_HINT_DELETE,
    ZVC_TXT_SWITCHED,
    ZVC_TXT_IMPORTED,
    ZVC_TXT_DELETED,
    ZVC_TXT_SAME,
    ZVC_TXT_FULL,
    ZVC_TXT_IO,
    ZVC_TXT_OLD,
    ZVC_TXT_DEAD,
    ZVC_TXT_BAD,
    ZVC_TXT_EMPTY,
    ZVC_TXT_MANY,
    ZVC_TXT_NOFALL,
    ZVC_TXT_FAIL,
    ZVC_TXT_LCD,
    ZVC_TXT_LCD_SWITCH,
    ZVC_TXT_LCD_ON,
    ZVC_TXT_LCD_OFF,
    ZVC_TXT_LCD_LEVEL,
    ZVC_TXT_LCD_PRESET,
    ZVC_TXT_LCD_RESET,
    ZVC_TXT_LCD_TEMP,
    ZVC_TXT_LCD_TINT,
    ZVC_TXT_LCD_SAT,
    ZVC_TXT_LCD_CONTRAST,
    ZVC_TXT_LCD_GAMMA,
    ZVC_TXT_LCD_RED,
    ZVC_TXT_LCD_GREEN,
    ZVC_TXT_LCD_BLUE,
    ZVC_TXT_LCD_P0,
    ZVC_TXT_LCD_P1,
    ZVC_TXT_LCD_P2,
    ZVC_TXT_LCD_P3,
    ZVC_TXT_LCD_HINT,
    ZVC_TXT_LCD_HINT_EDIT,
    ZVC_TXT_LCD_APPLIED,
    ZVC_TXT_LCD_DISABLED,
    ZVC_TXT_LCD_RESTORED,
    ZVC_TXT_LCD_UNAVAIL,
    ZVC_TXT_LCD_READONLY,
    ZVC_TXT_LCD_EDITING,
    ZVC_TXT_HUD_SWITCH,
    ZVC_TXT_HUD_PRESET,
    ZVC_TXT_HUD_RESTORE,
    ZVC_TXT_HUD_CONFIRM,
    ZVC_TXT_HUD_HINT,
    ZVC_TXT_HUD_HINT_PB,
    ZVC_TXT_HUD_HINT_BROWSE,
    ZVC_TXT_HUD_CONFIRM_HINT,
    ZVC_TXT_HUD_DEBUG,
    ZVC_TXT_HUD_DEBUG_HINT,
    ZVC_TXT_HUD_A0,
    ZVC_TXT_HUD_A1,
    ZVC_TXT_HUD_A2,
    ZVC_TXT_HUD_A3,
    ZVC_TXT_HUD_A4,
    ZVC_TXT_HUD_A5,
    ZVC_TXT_HUD_A6,
    ZVC_TXT_HUD_A7,
    ZVC_TXT_HUB_TITLE,
    ZVC_TXT_HUB_HINT,
    ZVC_TXT_LUT_MANAGE,
    ZVC_TXT_HUD_HINT_HIDDEN,
    ZVC_TXT_LUT_SELECT,
    ZVC_TXT_BACK,
    ZVC_TXT_OK,
    ZVC_TXT_CONFIRM,
    ZVC_TXT_NO_PACKS,
    ZVC_TXT_NO_IMPORTS,
    ZVC_TXT_NO_MODULES,
    /* wifi_shell 模块三语文案（2026-12-18）。 */
    ZVC_TXT_WIFI,
    ZVC_TXT_WIFI_STATUS,
    ZVC_TXT_WIFI_SCAN,
    ZVC_TXT_WIFI_LINK,
    ZVC_TXT_WIFI_NET,
    ZVC_TXT_WIFI_IP,
    ZVC_TXT_WIFI_SIGNAL,
    ZVC_TXT_WIFI_JOB,
    ZVC_TXT_WIFI_CONNECTED,
    ZVC_TXT_WIFI_DISCONNECTED,
    ZVC_TXT_WIFI_STOPPED,
    ZVC_TXT_WIFI_NO_IFACE,
    ZVC_TXT_WIFI_IDLE,
    ZVC_TXT_WIFI_BUSY,
    ZVC_TXT_WIFI_SCANNING,
    ZVC_TXT_WIFI_CONNECTING,
    ZVC_TXT_WIFI_DISCONNECTING,
    ZVC_TXT_WIFI_UP,
    ZVC_TXT_WIFI_DOWN,
    ZVC_TXT_WIFI_REFRESH,
    ZVC_TXT_WIFI_DISCONNECT,
    ZVC_TXT_WIFI_CONNECT,
    ZVC_TXT_WIFI_SAVED,
    ZVC_TXT_WIFI_HIDDEN,
    ZVC_TXT_WIFI_NO_RESULTS,
    ZVC_TXT_WIFI_HINT_STATUS,
    ZVC_TXT_WIFI_HINT_SCAN,
    ZVC_TXT_WIFI_NEED_PSK,
    ZVC_TXT_WIFI_ERR_EXT,
    ZVC_TXT_WIFI_ERR_WPA,
    ZVC_TXT_WIFI_ERR_DHCP,
    ZVC_TXT_WIFI_ERR_SCAN,
    ZVC_TXT_WIFI_ERR_PSK,
    ZVC_TXT_WIFI_ERR_DRV,
    ZVC_TXT_WIFI_ERR_LOCK,
    ZVC_TXT_WIFI_ERR_FAIL,
    ZVC_TXT_WIFI_CMD_FAIL,
    /* lutmgr Wi-Fi 网页管理（2026-12-19）。 */
    ZVC_TXT_WEB_TAB,
    ZVC_TXT_WEB_TITLE,
    ZVC_TXT_WEB_ON,
    ZVC_TXT_WEB_OFF,
    ZVC_TXT_WEB_URL,
    ZVC_TXT_WEB_TOKEN,
    ZVC_TXT_WEB_WAIT,
    ZVC_TXT_WEB_BUSY,
    ZVC_TXT_WEB_NOIP,
    ZVC_TXT_WEB_HINT,
    ZVC_TXT_WEB_START_FAIL,
    ZVC_TXT_WEB_PORT_ERR,
    ZVC_TXT_WEB_KEEP,
    /* dlna_raw 模块（2026-12-24）：DLNA MediaServer .ARW 运行时补丁。 */
    ZVC_TXT_DLNA_RAW,
    ZVC_TXT_DLNA_PATCH,
    ZVC_TXT_DLNA_STATUS,
    ZVC_TXT_DLNA_ST_UNLOADED,
    ZVC_TXT_DLNA_ST_ORIGINAL,
    ZVC_TXT_DLNA_ST_ENABLED,
    ZVC_TXT_COUNT
};

#define ZVC_UI_STRINGS(X) \
    X(TITLE, "LUT管理 · ", "LUT管理 · ", "LUT Manage · ") \
    X(PACKS, "包列表", "包列表", "Packs") \
    X(IMPORT, "导入", "匯入", "Import") \
    X(DELETE, "删除", "刪除", "Delete") \
    X(ACTIVE_DOT, "当前 · ", "目前 · ", "Active · ") \
    X(ITEMS, "项", "項", " looks") \
    X(STAGED, "待导入", "待匯入", "Staged") \
    X(CURRENT, "当前", "目前", "Active") \
    X(DELETABLE, "可删除", "可刪除", "Deletable") \
    X(CONFIRM_DEL, "再按OK确认删除", "再按OK確認刪除", "OK again to delete") \
    X(HINT_PACKS, "OK切换 左右换页", "OK切換 左右換頁", "OK switch L/R") \
    X(HINT_IMPORT, "OK导入 左右换页", "OK匯入 左右換頁", "OK import L/R") \
    X(HINT_DELETE, "OK删除 左右换页", "OK刪除 左右換頁", "OK delete L/R") \
    X(SWITCHED, "已切换", "已切換", "Switched") \
    X(IMPORTED, "已导入", "已匯入", "Imported") \
    X(DELETED, "已删除", "已刪除", "Deleted") \
    X(SAME, "已是当前包", "已是目前包", "Already active") \
    X(FULL, "包已满(18)", "包已滿(18)", "18 packs full") \
    X(IO, "IO错误", "IO錯誤", "IO error") \
    X(OLD, "旧版包需转换", "舊版包需轉換", "Pack needs convert") \
    X(DEAD, "模块未响应", "模組未回應", "Module no response") \
    X(BAD, "包损坏", "包損毀", "Pack corrupt") \
    X(EMPTY, "列表为空", "列表為空", "List empty") \
    X(MANY, "导入项超限", "匯入項超限", "Too many items") \
    X(NOFALL, "已删/回落失败", "已刪/回落失敗", "Delete/fallback err") \
    X(FAIL, "操作失败", "操作失敗", "Operation err") \
    X(LCD, "LCD校准", "LCD校準", "LCD Cal") \
    X(LCD_SWITCH, "校准开关", "校準開關", "Calib switch") \
    X(LCD_ON, "开", "開", "On") \
    X(LCD_OFF, "关", "關", "Off") \
    X(LCD_LEVEL, "配置档", "配置檔", "Profile") \
    X(LCD_PRESET, "应用预设", "套用預設", "Apply preset") \
    X(LCD_RESET, "恢复原厂", "恢復原廠", "Restore factory") \
    X(LCD_TEMP, "冷暖", "冷暖", "Temp") \
    X(LCD_TINT, "绿品", "綠品", "Tint") \
    X(LCD_SAT, "饱和", "飽和", "Sat") \
    X(LCD_CONTRAST, "反差", "反差", "Contrast") \
    X(LCD_GAMMA, "伽马", "伽瑪", "Gamma") \
    X(LCD_RED, "红色", "紅色", "Red") \
    X(LCD_GREEN, "绿色", "綠色", "Green") \
    X(LCD_BLUE, "蓝色", "藍色", "Blue") \
    X(LCD_P0, "原厂", "原廠", "Factory") \
    X(LCD_P1, "清晰", "清晰", "Clear") \
    X(LCD_P2, "暖色", "暖色", "Warm") \
    X(LCD_P3, "户外", "戶外", "Outdoor") \
    X(LCD_HINT, "上下选择 OK确认 左右换页", "上下選擇 OK確認 左右換頁", "Up/Down OK L/R page") \
    X(LCD_HINT_EDIT, "上下调值 OK返回", "上下調值 OK返回", "Up/Down adjust OK back") \
    X(LCD_APPLIED, "已应用", "已套用", "Applied") \
    X(LCD_DISABLED, "校准关闭", "校準關閉", "Calib off") \
    X(LCD_RESTORED, "已恢复原厂", "已恢復原廠", "Factory restored") \
    X(LCD_UNAVAIL, "屏幕页不可用", "螢幕頁不可用", "LCD page unavailable") \
    X(LCD_READONLY, "屏幕页只读", "螢幕頁唯讀", "LCD page read-only") \
    X(LCD_EDITING, "调节中", "調節中", "Editing") \
    X(HUD_SWITCH, "开关", "開關", "Switch") \
    X(HUD_PRESET, "预设", "預設", "Preset") \
    X(HUD_RESTORE, "恢复", "恢復", "Reset") \
    X(HUD_CONFIRM, "确认?", "確認?", "Sure?") \
    X(HUD_HINT, "上下 选项 · 左右 调整 · OK 隐藏 · MENU 退出", "上下 選項 · 左右 調整 · OK 隱藏 · MENU 退出", "Up/Dn L/R · OK hide · MENU exit") \
    X(HUD_HINT_PB, "OK 浏览 · 上下 选项 · 左右 调整", "OK 瀏覽 · 上下 選項 · 左右 調整", "OK browse · Up/Dn L/R adj") \
    X(HUD_HINT_BROWSE, "回放键位保留 · OK 调值", "回放鍵位保留 · OK 調值", "Playback keys kept · OK adjust") \
    X(HUD_CONFIRM_HINT, "再按 OK 或 左右 确认恢复原厂", "再按 OK 或 左右 確認恢復原廠", "OK or L/R again to reset") \
    X(HUD_DEBUG, "HUD 调试入口", "HUD 偵錯入口", "HUD debug") \
    X(HUD_DEBUG_HINT, "OK 进入 HUD（临时调试入口）", "OK 進入 HUD（臨時偵錯入口）", "OK opens HUD (temp debug)") \
    X(HUD_A0, "色温", "色溫", "Temp") \
    X(HUD_A1, "色调", "色調", "Tint") \
    X(HUD_A2, "饱和度", "飽和度", "Sat") \
    X(HUD_A3, "对比度", "對比度", "Contrast") \
    X(HUD_A4, "伽马", "伽瑪", "Gamma") \
    X(HUD_A5, "红色", "紅色", "Red") \
    X(HUD_A6, "绿色", "綠色", "Green") \
    X(HUD_A7, "蓝色", "藍色", "Blue") \
    X(HUB_TITLE, "功能菜单", "功能選單", "Functions") \
    X(HUB_HINT, "上下选择 OK确认 MENU退出", "上下選擇 OK確認 MENU退出", "Up/Dn OK · MENU exit") \
    X(LUT_MANAGE, "LUT管理", "LUT管理", "LUT Manage") \
    X(HUD_HINT_HIDDEN, "LCD 校准中 · OK 显示", "LCD 校準中 · OK 顯示", "LCD calib on · OK show") \
    X(LUT_SELECT, "LUT选择", "LUT選擇", "LUT Select") \
    X(BACK, "返回", "返回", "Back") \
    X(OK, "确定", "確定", "OK") \
    X(CONFIRM, "确认", "確認", "Confirm") \
    X(NO_PACKS, "暂无可用 LUT", "暫無可用 LUT", "No LUT packs") \
    X(NO_IMPORTS, "暂无待导入 LUT", "暫無待匯入 LUT", "No staged LUTs") \
    X(NO_MODULES, "未检测到7CM模块", "未偵測到7CM模組", "No 7CM modules") \
    X(WIFI, "Wi-Fi", "Wi-Fi", "Wi-Fi") \
    X(WIFI_STATUS, "状态", "狀態", "Status") \
    X(WIFI_SCAN, "扫描", "掃描", "Scan") \
    X(WIFI_LINK, "连接", "連線", "Link") \
    X(WIFI_NET, "网络", "網路", "Network") \
    X(WIFI_IP, "IP", "IP", "IP") \
    X(WIFI_SIGNAL, "信号", "訊號", "Signal") \
    X(WIFI_JOB, "任务", "任務", "Job") \
    X(WIFI_CONNECTED, "已连接", "已連線", "Connected") \
    X(WIFI_DISCONNECTED, "未连接", "未連線", "Disconnected") \
    X(WIFI_STOPPED, "后台未运行", "後台未執行", "Daemon stopped") \
    X(WIFI_NO_IFACE, "未检测到网卡", "未偵測到網卡", "No interface") \
    X(WIFI_IDLE, "空闲", "閒置", "Idle") \
    X(WIFI_BUSY, "请等待当前任务完成", "請等待目前任務完成", "Wait for current job") \
    X(WIFI_SCANNING, "正在扫描...", "正在掃描...", "Scanning...") \
    X(WIFI_CONNECTING, "正在连接...", "正在連線...", "Connecting...") \
    X(WIFI_DISCONNECTING, "正在断开...", "正在斷開...", "Disconnecting...") \
    X(WIFI_UP, "开启 Wi-Fi", "開啟 Wi-Fi", "Wi-Fi on") \
    X(WIFI_DOWN, "关闭 Wi-Fi", "關閉 Wi-Fi", "Wi-Fi off") \
    X(WIFI_REFRESH, "刷新", "重新整理", "Refresh") \
    X(WIFI_DISCONNECT, "断开", "斷開", "Disconnect") \
    X(WIFI_CONNECT, "连接", "連線", "Connect") \
    X(WIFI_SAVED, "已保存", "已儲存", "Saved") \
    X(WIFI_HIDDEN, "(隐藏)", "(隱藏)", "(hidden)") \
    X(WIFI_NO_RESULTS, "暂无扫描结果", "暫無掃描結果", "No scan results") \
    X(WIFI_HINT_STATUS, "左右换页 OK执行", "左右換頁 OK執行", "L/R page · OK run") \
    X(WIFI_HINT_SCAN, "上下选择 OK连接 左右换页", "上下選擇 OK連線 左右換頁", "Up/Dn · OK connect · L/R") \
    X(WIFI_NEED_PSK, "未保存密码，请在电脑端添加", "未儲存密碼，請在電腦端新增", "No saved password (add on PC)") \
    X(WIFI_ERR_EXT, "相机 Wi-Fi 已开启，请先在菜单关闭", "相機 Wi-Fi 已開啟，請先在選單關閉", "Turn off camera Wi-Fi first") \
    X(WIFI_ERR_WPA, "连接超时", "連線逾時", "Connect timeout") \
    X(WIFI_ERR_DHCP, "获取 IP 超时", "取得 IP 逾時", "DHCP timeout") \
    X(WIFI_ERR_SCAN, "扫描超时", "掃描逾時", "Scan timeout") \
    X(WIFI_ERR_PSK, "密码无效", "密碼無效", "Bad password") \
    X(WIFI_ERR_DRV, "Wi-Fi 驱动启动失败", "Wi-Fi 驅動啟動失敗", "Supplicant start failed") \
    X(WIFI_ERR_LOCK, "设备忙，请重试", "裝置忙碌，請重試", "Busy, retry") \
    X(WIFI_ERR_FAIL, "操作失败", "操作失敗", "Operation failed") \
    X(WIFI_CMD_FAIL, "后台无响应", "後台無回應", "No daemon response") \
    X(WEB_TAB, "网页", "網頁", "Web") \
    X(WEB_TITLE, "Wi-Fi 网页管理", "Wi-Fi 網頁管理", "Wi-Fi Web") \
    X(WEB_ON, "开", "開", "On") \
    X(WEB_OFF, "关", "關", "Off") \
    X(WEB_URL, "地址", "位址", "URL") \
    X(WEB_TOKEN, "口令", "口令", "Token") \
    X(WEB_WAIT, "等待连接", "等待連線", "Waiting") \
    X(WEB_BUSY, "传输中", "傳輸中", "Transferring") \
    X(WEB_NOIP, "先连接 Wi-Fi", "先連線 Wi-Fi", "Connect Wi-Fi first") \
    X(WEB_HINT, "OK开关 左右换页 刷新换口令", "OK開關 左右換頁 重新整理換口令", "OK toggle L/R · refresh token") \
    X(WEB_START_FAIL, "服务启动失败", "服務啟動失敗", "Service start failed") \
    X(WEB_PORT_ERR, "端口7790被占用", "連接埠7790被佔用", "Port 7790 in use") \
    X(WEB_KEEP, "保持本页打开·退出即停", "保持本頁開啟·退出即停", "Keep page open; exit stops") \
    X(DLNA_RAW, "DLNA RAW", "DLNA RAW", "DLNA RAW") \
    X(DLNA_PATCH, "DLNA RAW 支持", "DLNA RAW 支援", "DLNA RAW support") \
    X(DLNA_STATUS, "补丁状态", "補丁狀態", "Patch status") \
    X(DLNA_ST_UNLOADED, "未加载", "未載入", "Not loaded") \
    X(DLNA_ST_ORIGINAL, "原版", "原版", "Original") \
    X(DLNA_ST_ENABLED, "已启用", "已啟用", "Enabled")

const char *zvc_sd_lang_text(uint32_t id);
int zvc_lang_mode(void);
