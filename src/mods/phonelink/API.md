# PHONELINK 对外接口文档

> 适用：Sony ILCE-7C 固件 2.02 / 模块 `PHONELINK.7CM`
> 配套模块：`72,912 B` / md5 `5171f58fd11b124c08e05ff3b995ee58`（以 `prebuilt/manifest.json` 当前产物为准）
> 面向：手机 App、Web 管理前端、模块维护者
> 实现细节：[IMPLEMENTATION.md](IMPLEMENTATION.md)、[README.md](README.md)、[BT_TRIGGER_PLAN.md](BT_TRIGGER_PLAN.md)、[PATCH_PATH.md](PATCH_PATH.md)

## 0. 接口总览

`PHONELINK` 把「手机直连」做成一个会话：手机通过 **BLE** 触发相机，相机拉起原厂「发送到智能手机」热点，随后手机在同一热点内使用 **HTTP 管理服务（7790）** 与 **DLNA/照片接收（64321/60151）**。

| 接口 | 方向 | 端点 / 地址 | 用途 |
|---|---|---|---|
| BLE GATT 触发 | 手机 → 相机 | Service `8000CC00-CC00-FFFF-FFFF-FFFFFFFFFFFF`，写 `CC02 = 00` | 免操作相机屏幕，自动启动手机会话 |
| BLE 凭据读取 | 手机 ← 相机 | 读 `CC06`（SSID）/ `CC07`（密码） | 获取相机当前热点 SSID/密码，供 App 自动入网 |
| Wi-Fi 热点 | 相机 → 手机 | `DIRECT-*`，网关 `192.168.122.1` | 承载照片接收、RAW 与 7790 网页 |
| HTTP 管理 API | 手机/浏览器 → 相机 | `http://192.168.122.1:7790/` | LUT 包列表/详情/上传/删除与静态管理页 |
| 照片/RAW 接收 | 相机 → 手机 | `64321` / `60151`（原厂 DLNA/照片服务） | 原厂照片接收 + 经 phonelink 补丁启用的 `.ARW` 传输 |

会话入口二选一（共用同一套启动流程）：

1. **手动**：相机 page7「手机直连」页面按 `OK`；
2. **自动**：手机 BLE 写入 `CC02`（或会话进行中的任意远端 GATT 写事件）触发 pending，由常驻帧泵启动。

会话期间离开 page7 不会停止服务；停止方式为原厂页面 `MENU` 退出、page7 页面 `OK` 停止、原厂链路退出、启动失败/超时或 **10 分钟无 7790 活动**自动停止。重启后所有内存补丁复原。

---

## 1. BLE GATT 接口

### 1.1 前置条件

- 相机开机，`Network → Bluetooth → Bluetooth Function = On`；
- 相机与手机已完成蓝牙配对/绑定（由用户在 App 中选择或保存设备，不写死设备名/MAC）；
- `PHONELINK.7CM` 为 boot 策略且开机后 30 s 内 `libInfraBluetoothLowEnergy.so` 已映射、钩子门禁匹配；
- 相机处于可进入「发送到智能手机」的状态（游离拍摄界面即可；回放/设置弹窗阻塞时可能拒绝）。

### 1.2 服务与特征

服务 UUID：

```text
8000CC00-CC00-FFFF-FFFF-FFFFFFFFFFFF
```

| 特征 UUID | 属性 | 本流程用途 |
|---|---|---|
| `0000CC01-0000-1000-8000-00805F9B34FB` | Notify + CCCD | 相机状态通知，**非必需** |
| `0000CC02-0000-1000-8000-00805F9B34FB` | Write（with response） | **触发入口**：写 1 字节 `0x00` |
| `0000CC05-0000-1000-8000-00805F9B34FB` | Notify + CCCD | Wi-Fi 状态通知，**非必需**（phonelink 不依赖它判断就绪） |
| `0000CC06-0000-1000-8000-00805F9B34FB` | Read | **热点 SSID**；未就绪返回 `02 00 00` |
| `0000CC07-0000-1000-8000-00805F9B34FB` | Read | **热点密码**；格式同 CC06 |
| `0000CC21` .. `0000CC2C`、`CC40` | FTP 组 | 不操作 |

A7C 2.02 的 `8000CC00` 服务**没有 `CC08`**，不要依赖 `CC03/CC08/CC09/CC0A/CC0B/CC0C`。

### 1.3 触发与凭据读取流程

```text
1. 连接已配对相机的 GATT（TRANSPORT_LE）
2. （可选）requestMtu(185)，等待 onMtuChanged(status=0)
3. discoverServices()，找到 8000CC00 服务
4. 写 CC02 = 00（WRITE_TYPE_DEFAULT）
5. onCharacteristicWrite status ∈ {0, 144} 均视为触发已到达相机
6. 保持 GATT 连接：每 ~500 ms 依次读 CC06、CC07（一次只发一个 GATT 操作）
7. 两者都返回非空字符串后，断开 BLE，自动加入该 DIRECT-* 热点
8. 热点内使用网关 192.168.122.1 访问 7790 / DLNA
```

约束与建议：

- **写完后不要立即断开 BLE**：相机进入热点后约 3~4 s 才把 SSID/密码写入 LowEnergy，随后 `CC06/CC07` 才会返回真实值；
- 轮询间隔建议 500 ms，最长等待约 10~15 s；期间读到 `02 00 00` 应继续等待，不要判失败；
- 触发是 pending 语义：会话处于 `STARTING/SERVING` 时再次写入会被忽略；一次尝试只写一次 `CC02`，UI 侧做 2~3 s 防抖；
- 任意远端 GATT 写入（包括 CCCD 订阅）都会进入相机钩子，但 `CC02 = 00` 是最确定、无副作用的触发入口；不要把 CCCD 订阅作为必需前置；
- 相机侧**没有**单独的 BLE 停止/取消命令；退出由原厂页面 `MENU`、页面 `OK` 或超时完成。

### 1.4 CC06 / CC07 数据格式

每次读取返回若干字节：

```text
[len + 2, 0x00, 0x00, <len 字节 ASCII 内容>]
```

- 总长度 `len + 3` 字节，首字节 `raw[0] == len + 2 == raw.size - 1`；
- `len == 0` 时空包为 `02 00 00`：表示凭据未就绪（或相机侧不是支持凭据补全的版本）；
- 内容为 ASCII 字符串：`CC06` 是热点 SSID（形如 `DIRECT-xxxx:cam`），`CC07` 是热点密码；
- 相机端缓冲上限：SSID 32 字节、密码 64 字节，均为 NUL 结尾的 C 串；
- 凭据仅在会话 `STARTING/SERVING` 且原厂视图已缓存 `INFO_DATA_WIFI_AP` 后写入；会话停止/原厂页面退出时清空，下次会话重新填充。

### 1.5 GATT 状态码约定（Android 实测）

| 回调结果 | 含义 | App 处理 |
|---|---|---|
| 写 `status == 0` | 写成功 | 触发成功，保持连接并轮询 |
| 写 `status == 144`（`0x90`） | 相机应用层返回错误，但服务端回调已执行 | **仍按触发成功处理** |
| 写/描述符 `status == 133` | Android GATT 内部错误（常见于刚连接/加密未完成） | 断开重连后重试一次；不要依赖 CCCD |
| 读 `status == 0` 且内容 `02 00 00` | 凭据未就绪 | 继续 500 ms 轮询 |
| 读 `status == 0` 且内容非空 | 已取得 SSID/密码 | 解析后断开 BLE，加入热点 |
| 连接断开（如 status 19） | 链路断开/超时 | 检查配对与蓝牙状态，重试一次 |

---

## 2. Wi-Fi 与网络接口

| 项目 | 值 |
|---|---|
| 热点 SSID / 密码 | 来自 `CC06 / CC07`（或相机屏幕原厂页面显示） |
| 统一网关 | `192.168.122.1` |
| HTTP 管理服务 | `http://192.168.122.1:7790/` |
| 原厂照片/DLNA 端口 | `64321`（DLNA ContentDirectory/RAW）、`60151`（照片相关原厂端口） |

- 会话启动后相机 `wlan0` STA 断开并切到原厂等待连接画面；退出后热点关闭，相机需数十秒重新接入原先保存的 Wi-Fi；
- 10 分钟空闲计时**只统计 phonelink 会话的 SERVING 空闲**，且只有 7790 的连接/请求续期；单纯 DLNA 传输、BLE 连接、停留在 page7 页面都不续期；
- 启动阶段有 25 s 超时，未就绪会回滚；端口 7790 被占用时在调用原厂视图前即失败回滚；
- 若只做照片接收而长期不访问 7790，到 10 分钟会收尾并退出原厂视图。

---

## 3. HTTP API（端口 7790）

### 3.1 通用约定

- **Base URL**：`http://192.168.122.1:7790`（仅在 PHONELINK 会话 `SERVING` 且 7790 已监听时可用）；
- **协议**：HTTP/1.1，单连接串行处理；响应固定 `Connection: close`，不支持 keep-alive、`Transfer-Encoding: chunked`；
- **连接空闲超时**：15 s（请求/响应期间持续刷新）；
- **限值**：请求头 ≤ 4 KiB；PUT 请求体 ≤ 65,536 B（64 KiB）；静态文件 ≤ 64 KiB；输出按连接流式发送；
- **CORS**：所有响应带 `Access-Control-Allow-Origin: *`、`Access-Control-Allow-Headers: X-Cam-Token, Content-Type`、`Access-Control-Allow-Methods: GET, PUT, DELETE, OPTIONS`、`Access-Control-Max-Age: 600`；
- **OPTIONS**：`/api/v1/*` 的预检请求免鉴权返回 `204 No Content`（带 CORS 头）；静态资源路径不支持 OPTIONS（返回 `501`）。

### 3.2 鉴权

所有 `/api/v1/*`（除 `OPTIONS`）都要求请求头：

```http
X-Cam-Token: <6 位口令>
```

| 项目 | 规则 |
|---|---|
| 口令格式 | 6 位大写字母/数字；字符集 `ABCDEFGHJKLMNPQRSTUVWXYZ23456789`（不含 `I`、`O`、`0`、`1`） |
| 来源 | SD `B:/7CM/WEB/CONFIG.TXT`（格式 `token=XXXXXX` 或裸 6 位；首次生成并落盘）；相机屏幕口令与之一致 |
| 刷新 | 相机端刷新口令后立即写回 SD 并生效；客户端收到 401 时应提示重新读取/输入当前口令 |
| 连续失败 | 5 次失败后锁定 10 s，锁定期间同样返回 `401 bad_token`（消息 `too many attempts; retry later`） |
| 鉴权成功 | 清空失败计数 |

鉴权失败响应示例：

```json
{"ok":false,"error":"bad_token","message":"missing or invalid X-Cam-Token"}
```

### 3.3 静态资源（仅 GET）

| 路径 | 实际 SD 文件 | `Content-Type` |
|---|---|---|
| `/`、`/index.html`、`/index.htm` | `B:/7CM/WEB/INDEX.HTM` | `text/html; charset=utf-8` |
| `/app.js` | `B:/7CM/WEB/APP.JS` | `application/javascript; charset=utf-8` |
| `/style.css` | `B:/7CM/WEB/STYLE.CSS` | `text/css; charset=utf-8` |
| `/favicon.ico` | — | 固定 `204 No Content` |

白名单固定；文件缺失返回 `404 not_found`，SD 未挂载返回 `503 sd_not_mounted`；非 GET 方法返回 `501 unsupported`。

### 3.4 API 一览

| 方法 | 路径 | 说明 |
|---|---|---|
| GET | `/api/v1/info` | 服务与 SD/网页资源状态 |
| GET | `/api/v1/packs` | 列出 SD `B:/7CM/LUTS` 中的包及活动包 |
| GET | `/api/v1/packs/<name>` | 读取单个包详情（含解析后的 looks） |
| PUT | `/api/v1/packs/<name>` | 上传/覆盖 `ZVLOOK01` 包（可选 `?overwrite=1`） |
| DELETE | `/api/v1/packs/<name>` | 删除包（同时删机身缓存；活动包删除后回落） |

错误统一格式：

```json
{"ok":false,"error":"<code>","message":"<可读说明>"}
```

### 3.5 GET /api/v1/info

成功响应 `200`：

```json
{
  "ok": true,
  "sd_mounted": true,
  "dir": "B:/7CM/LUTS",
  "web_dir": "B:/7CM/WEB",
  "port": 7790,
  "version": 1,
  "web_assets": true,
  "token_required": true
}
```

| 字段 | 类型 | 含义 |
|---|---|---|
| `ok` | bool | 恒为 `true` |
| `sd_mounted` | bool | SD 卡是否已挂载（不会因未挂载而失败，仍返回 200） |
| `dir` | string | LUT 包目录 |
| `web_dir` | string | 网页资源目录 |
| `port` | number | 监听端口 `7790` |
| `version` | number | API 版本 `1` |
| `web_assets` | bool | 三个静态文件是否齐全 |
| `token_required` | bool | 恒为 `true` |

发布版不返回诊断字段（无 `pump` / `sess` / `dlna` 等内部状态）。

### 3.6 GET /api/v1/packs

成功响应 `200`（连接关闭定界，列表较大时可能分片输出；SD 未挂载返回 `503 sd_not_mounted`）：

```json
{
  "ok": true,
  "sd_mounted": true,
  "dir": "B:/7CM/LUTS",
  "active": "default",
  "truncated": false,
  "packs": [
    {
      "name": "default",
      "size": 39696,
      "valid": true,
      "version": 2,
      "count": 18,
      "active": true,
      "looks": [
        {
          "index": 1,
          "id": "03a1b2c4",
          "code": "ST",
          "name": "Standard",
          "adjust": {
            "contrast": 0,
            "saturation": 0,
            "highlights": 0,
            "shadows": 0,
            "fade": 0,
            "strength10": 10
          },
          "grid": true,
          "coef24": true,
          "v2": true
        }
      ]
    }
  ]
}
```

| 字段 | 类型 | 含义 |
|---|---|---|
| `active` | string | 当前活动包名（无活动包时为空串） |
| `truncated` | bool | SD 目录内符合包格式的文件超过 24 个时为 `true`，`packs` 仅返回前 24 个 |
| `packs[]` | array | 按文件名（大小写不敏感）排序；同名（大小写不敏感 stem）去重 |
| `packs[].name` | string | 包名（不含 `.bin` 后缀） |
| `packs[].size` | number | 文件字节数 |
| `packs[].valid` | bool | `ZVLOOK01` 校验是否通过 |
| `packs[].version` | number | 仅 `valid=true` 时有：`1` 或 `2` |
| `packs[].count` | number | 仅 `valid=true` 时有：look 条目数（1..18） |
| `packs[].active` | bool | 仅 `valid=true` 时有：是否为当前活动包 |
| `packs[].looks[]` | array | 仅 `valid=true` 时有：条目元数据 |
| `packs[].error` | string | 仅 `valid=false` 时有：校验失败原因（如 `bundle_crc`） |

`looks[]` 字段：

| 字段 | 类型 | 含义 |
|---|---|---|
| `index` | number | 条目序号，从 1 开始 |
| `id` | string | look id，8 位十六进制字符串 |
| `code` | string | 短码（如 `ST`、`FL`、`VV2`） |
| `name` | string | 条目名称（UTF-8） |
| `adjust.contrast / saturation / highlights / shadows` | number | 调整值（通常 `-9..9`） |
| `adjust.fade` | number | 褪色（`0..9`） |
| `adjust.strength10` | number | 强度×10（`10..100`，即 1.0..10.0） |
| `grid` | bool | 是否启用 405 节点网格 |
| `coef24` | bool | 是否含 v2 三组色度系数 |
| `v2` | bool | 是否 v2 包条目 |

### 3.7 GET /api/v1/packs/&lt;name&gt;

路径参数 `<name>` 为包名（不含 `.bin`，需 URL 编码；非法名称返回 `400 bad_name`）。成功响应 `200`：

```json
{
  "ok": true,
  "pack": {
    "name": "default",
    "size": 39696,
    "valid": true,
    "version": 2,
    "count": 18,
    "active": false,
    "looks": []
  }
}
```

- 包不存在：`404 not_found`（`pack not found on SD`）；
- 包存在但校验失败：**仍返回 `200`**，结构为：

```json
{
  "ok": true,
  "pack": {
    "name": "broken",
    "size": 1234,
    "valid": false,
    "error": "bundle_crc"
  }
}
```

### 3.8 PUT /api/v1/packs/&lt;name&gt;

上传一个 `ZVLOOK01` 包（v1 或 v2），写入 SD `B:/7CM/LUTS/<name>.bin`。

请求：

```http
PUT /api/v1/packs/<name>[?overwrite=1] HTTP/1.1
Host: 192.168.122.1:7790
X-Cam-Token: ABC234
Content-Type: application/octet-stream
Content-Length: <size>

<raw ZVLOOK01 bytes>
```

规则：

- 请求体必须是完整 `ZVLOOK01` 包，最大 65,536 B（超过返回 `413 too_large`）；不支持 `Transfer-Encoding: chunked`（返回 `501`）；
- 包名规则（PUT 严格校验）：ASCII 仅允许 `[A-Za-z0-9._-]`，非 ASCII 必须是合法 UTF-8（支持中文等，拒绝控制字符/代理区/过长编码），总长度 **1..56 字节（UTF-8，中文约 18 字以内）**，不以 `.` 开头或结尾；不含 `/`；
- 同名包已存在且未带 `?overwrite=1`：`409 exists`；存在且带 `?overwrite=1`：覆盖写入，响应 `overwritten:true`；
- 新建时 SD 包数量已达上限（18）：`409 too_many`；
- 写入后回读并重新 CRC 复核；复核失败会删除该文件并返回 `500 sd_io`；
- 校验失败（`too_short` / `bad_magic` / `bad_version` / `bad_count` / `bad_entry_size` / `bad_length` / `bundle_crc` / `entry_invalid`）：`422 bad_pack`，`message` 为具体原因；
- 不自动切换活动包；上传成功后应调用 `GET /api/v1/packs` 或由页面刷新当前包状态。

成功响应 `200`：

```json
{
  "ok": true,
  "overwritten": false,
  "pack": {
    "name": "my-look",
    "size": 39696,
    "valid": true,
    "version": 2,
    "count": 18,
    "active": false,
    "looks": []
  }
}
```

### 3.9 DELETE /api/v1/packs/&lt;name&gt;

删除 SD 上的包 `<name>.bin` 以及机身缓存 `/setting/a7c/packs/<name>.bin`。若删除的是**当前活动包**，按管理端规则回落到剩余首个包（无剩余包时写空 `look.conf`，LUTSEL 视为显式原厂关闭）。

成功响应 `200`：

```json
{
  "ok": true,
  "deleted": "my-look",
  "was_active": false,
  "fallback": "",
  "fallback_ok": true,
  "cache_removed": true
}
```

| 字段 | 类型 | 含义 |
|---|---|---|
| `deleted` | string | 实际删除的包名 |
| `was_active` | bool | 删除前是否为活动包 |
| `fallback` | string | 仅 `was_active=true` 时有意义：回落到的包名；无剩余包时为空串 |
| `fallback_ok` | bool | 回落/写 `look.conf` 是否成功；失败时需在相机端检查 |
| `cache_removed` | bool | 固定为 `true` |

错误：名称非法 `400 bad_name`；不存在 `404 not_found`；SD 删除失败 `500 sd_io`；SD 未挂载 `503 sd_not_mounted`。

### 3.10 HTTP 错误码

| HTTP | `error` | 典型 `message` | 场景 |
|---|---|---|---|
| 400 | `bad_request` | `bad request line` / `bad header` / `path not allowed` | 请求行、头字段、路径非法 |
| 400 | `bad_name` | `invalid pack name` / `name must be 1..56 UTF-8 bytes ([A-Za-z0-9._-] or valid UTF-8), no leading/trailing dot` | 包名非法 |
| 401 | `bad_token` | `missing or invalid X-Cam-Token` / `too many attempts; retry later` | 口令缺失/错误/锁定 |
| 404 | `not_found` | `pack not found on SD` / `no such resource` / `unknown api` | 资源或 API 不存在 |
| 409 | `exists` | `pack exists; use ?overwrite=1` | 上传重名且未确认覆盖 |
| 409 | `too_many` | `pack limit 18 reached` | SD 包数量达到上限 |
| 413 | `too_large` | `body exceeds 64 KiB` | 上传或网页资源超过 64 KiB |
| 422 | `bad_pack` | `bundle_crc` / `bad_magic` / `entry_invalid` 等 | `ZVLOOK01` 校验失败 |
| 500 | `sd_io` | `SD write failed` / `verify failed; file removed` / `delete failed` | SD 读写/复核失败 |
| 501 | `unsupported` | `method not supported` / `Transfer-Encoding not supported` | 方法或传输编码不支持 |
| 503 | `sd_not_mounted` | `SD card not mounted` | SD 未挂载 |

### 3.11 包与名称约束

- SD 包目录：`B:/7CM/LUTS/*.bin`；列表最多扫描 32 个目录项并返回最多 24 个包（`truncated=true` 表示有截断）；
- 上传新包上限：**18 个**（`A7C_PACK_LIMIT`）；每个包 1..18 个 look 条目；
- 包文件格式：`ZVLOOK01`，v1 条目 2156 B / v2 条目 2204 B，整体含 4 B CRC32；详细字段见 [README.md](README.md) 与 `look_bundle.h`；
- 包名建议统一使用 1..56 个 UTF-8 字节（ASCII 部分限 `[A-Za-z0-9._-]`，可含中文等有效 UTF-8 字符），且不以 `.` 开头/结尾；URL 路径中需按 UTF-8 百分号编码（如 `中文` → `%E4%B8%AD%E6%96%87`）；
- 删除/覆盖操作可能同时触及 `/setting/a7c` 缓存或 `look.conf`，这是 7790 服务唯一会写相机内部配置的路径。

---

## 4. 端到端调用示例

```text
[手机] 连接已配对相机 BLE
  → 写 CC02 = 00
  → 保持 GATT 连接，500 ms 轮询读 CC06 / CC07
  → 读到非空 SSID / 密码（约 3~4 s；最长等 10~15 s）
  → 断开 BLE，加入 DIRECT-* 热点（网关 192.168.122.1）
  → GET http://192.168.122.1:7790/api/v1/info（带 X-Cam-Token）
  → 静态页/上传/删除/详情（7790）
  → 原厂页面 / DLNA 64321/60151（照片与 RAW 接收）

[兜底] 若 BLE 尚未配对或 15 s 未拿到凭据：
  → 在相机 page7 打开「手机直连」按 OK
  → 手动查看相机屏幕上的热点 SSID/密码/口令
```

口令获取方式：

1. 相机 page7「手机直连」页面或原厂页底部叠加条显示 6 位口令；
2. 或直接读取 SD `B:/7CM/WEB/CONFIG.TXT`（`token=XXXXXX`）；
3. 若相机端刷新口令，旧口令立即失效，客户端需重新获取。

---

## 5. 模块/C 接口（维护者参考）

### 5.1 模块描述符

| 项 | 值 |
|---|---|
| 模块 id / 符号 | `phonelink` / `zvc_mod_phonelink` |
| 策略 | `A7C_UI_MOD_POLICY=1`（boot 常驻） |
| 入口 | PAGE `route=0, order=25`；`a7c_mod_page7` 声明 1 条入口 |
| 控件预算 | `PL_PANELS=8`（页面 7 + HUD 1）、`PL_LABELS=16`（页面 14 + HUD 2） |
| Host 服务依赖 | `FS v2 / SD v1 / TIME v1 / MEM v2 / NET v1 / PM v1 / HOOK v1` |
| 原生钩子 | `a7c_mod_hooks` 1 条：`ABS 0x0000b7b0`（im.elf IMDB 模块打开入口，12 B REPLACE） |
| 静态资源 | 无图片/图标；仅 Panel + Label；不写固件 flash，仅按需写 SD 与活动包删除时的 `look.conf` |

### 5.2 7790 Web 内部 API（`phonelink_internal.h`）

| 函数 | 说明 |
|---|---|
| `lut_web_start(ip_out, ip_cap, token_out, token_cap)` | 启动监听 7790、分配工作区、加载/生成口令；返回 `0` 成功，`LUT_WEB_ERR_SERVICE/NOMEM/INUSE/LISTEN` 失败 |
| `lut_web_stop()` | 关闭连接/监听、释放工作区、清空令牌/状态 |
| `lut_web_pump()` | `FRAME_PUMP` 中非阻塞推进 accept/收请求/收 body/发响应 |
| `lut_web_state()` | `0=停止`，`1=等待连接`，`2=连接活跃` |
| `lut_web_last_activity_ms()` | 最近一次连接/请求活动时刻，用于会话 10 分钟续期 |
| `lut_web_peek_token(out, cap)` | 读取当前口令（不启动服务也可读 SD 持久化值） |
| `lut_web_refresh_token()` | 生成新口令并写回 SD（失败回滚旧口令） |
| `lut_web_ip()` / `lut_web_token()` / `lut_web_take_dirty()` | 当前 IP、口令、待重绘标志 |

### 5.3 其余内部模块接口

| 文件 | 关键接口 |
|---|---|
| `phonelink_bt.c` | `pl_bt_init/poll/state/take_pending/note_connection`、`pl_bt_set_wifi_info/clear_wifi_info`（CC06/CC07 数据源） |
| `phonelink_view.c` | `pl_view_resolve/open_smartphone/gate_arm/gate_restore/gate_status/has_view/state/set_mode/product_action/read_wifi` |
| `phonelink_dlna.c/.h` | `pl_dlna_init/arm/disarm/poll/base`、`pl_dlna_im_open_done`（DLNA RAW 两处补丁状态机） |
| `ui_phonelink.c` | `a7c_mod_init`、页面 `enter/action/draw/leave`、常驻 `FRAME_PUMP`、会话状态机与 HUD |
| `phonelink_store.c` | `mgr_list_packs/list_imports/activate/import_one/delete/name_check/active_name`（与 LUTMGR 同契约） |

### 5.4 生命周期与常量

| 常量 | 值 | 含义 |
|---|---|---|
| `PL_SESSION_IDLE_MS` | `600000`（10 分钟） | SERVING 无 7790 活动自动停止 |
| `PL_START_TIMEOUT_MS` | `25000`（25 s） | 启动未就绪回滚 |
| `PL_READY_DELAY_MS` | `4000`（4 s） | 原厂动作 14/2 后宽限，再判定就绪 |
| `PL_VIEW_REJECT_MS` | `2000`（2 s） | 原厂拒绝打开快速回滚 |
| `PL_BT_ST_WAIT/READY/FAILED` | `0/1/2` | BLE 钩子安装状态 |
| HTTP 限值 | 端口 7790；头 4 KiB；体 64 KiB；输出缓冲 4 KiB；连接空闲 15 s；鉴权失败 5 次/冷却 10 s | 见 `phonelink_web.c` |

---

## 6. 兼容性与版本说明

- 接口面向 **ILCE-7C 固件 2.02 + 当前 `PHONELINK.7CM`**；换固件或换模块版本前请核对 `prebuilt/manifest.json` 中的大小与 SHA-256；
- 支持 `CC06/CC07` 凭据补全的版本才可用于 App 自动入网；旧版模块恒返回 `02 00 00`，只能走相机屏幕手动连接；
- 发布版不创建诊断日志，`/api/v1/info` 不暴露内部状态字段；若需要排障请使用源码/开发版测试桩，不要依赖未文档化字段；
- 服务只随 phonelink 会话启停，不常驻、重启不自动监听；原厂页面退出或超时后 7790 与热点均关闭。
