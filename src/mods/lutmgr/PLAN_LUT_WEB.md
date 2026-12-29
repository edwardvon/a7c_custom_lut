# Wi‑Fi LUT 包管理网页工具方案（PLAN_LUT_WEB）

> 状态：**已按 v6 实现并真机验收通过（2026-12-19）**：Host NET v1（已部署 192.168.1.88）+ LUTMGR 网页服务/UI 开关 + `src/mods/lutmgr/web/` 源文件与 `prebuilt/sd/7CM/WEB/` 产物已落地，离线构建/门禁/全量单测通过。
> 已确认决策：
> 1. 只做 **SD 通道**（`B:/7CM/LUTS/` 的列表/上传/删除/元数据预览），不做 `/setting/a7c` 数据面的通用文件管理；
> 2. **功能落在 `LUTMGR.7CM`**：进入「LUT管理」页由用户手动开启网页服务；**服务仅在页面活跃期间存在**（关闭开关/离开页面/重启即停），无常驻底层进程；
> 3. **采用方式 A**：LUTMGR 模块内实现最小 HTTP/JSON + CORS + token，PC 浏览器直连相机，不需要 PC 本地桥；
> 4. **静态资源放 SD 卡**：HTML/CSS/JS 放 SD `B:/7CM/WEB/`，由 LUTMGR 只读后经 HTTP 提供，**不内嵌进 `.7CM`**（可随时改页面无需重建模块）；同时保留仓库源码与 PC 本地 `file://` 打开作为开发/备用方式（CORS 已支持）；
> 5. **wifi_shell 零改动**；
> 6. 底座唯一新增：一个**通用 Host `NET`（非阻塞 socket）服务**（模块红线禁止直接 `socket/syscall`），按 L4 重建 preload/boot 后部署；
> 7. 预览**只做元数据**（不渲染图像）；
> 8. **删除活动包复用 LUTMGR 删除语义**（同时删同名缓存、按活动包回落规则原子写 `look.conf`；这是唯一会写 `/setting/a7c` 的操作）；列表/上传仍只针对 SD `B:/7CM/LUTS/`；
> 9. **静态资源固定白名单多文件**：`B:/7CM/WEB/{INDEX.HTM,APP.JS,STYLE.CSS}` 固定路由映射；另用 `B:/7CM/WEB/CONFIG.TXT`（`token=XXXXXX`）保存跨重启静态口令，手动刷新时更新；
> 10. **默认策略**：允许 v1 上传并标注“旧版”；同名覆盖需显式确认；开关默认关且不持久化；端口固定 7790、token 6–8 位随机显示在相机屏、鉴权失败多次冷却/断开；Wi‑Fi 状态默认用 `NET.local_ip()`（wifi_shell 快照仅可选补显）。

> 关联：
> - `../../../docs/40-UI与菜单/41-自绘菜单模块接口说明.md`（Host v7 通用服务/钩子/FRAME_PUMP）
> - `../../../docs/40-UI与菜单/42-自绘模块动态加载与解耦方案.md`（模块红线与回调契约）
> - `../../../docs/40-UI与菜单/47-LUT选择与LUT管理说明.md`（LUTMGR 职责、包库/包格式、look.conf 契约）
> - `./`（现有业务实现 `lutmgr_store.c`、`lut_manage.c`、`lut_web.c`）
> - `../../sd_import/README.md`、`../../../../a7c_ui/notes/28-SD卡Fsys读写通道.md`（SD 服务/Fsys 约束）
> - `../../../../a7c_wifi_agent/PLAN_WIFI_SHELL.md`、`../../../../a7c_wifi_agent/NOTES.md` §11

---

## 1. 目标与边界

### 1.1 目标

用户在相机「LUT管理」页手动开启“Wi‑Fi 网页管理”后（保持页面打开，Wi‑Fi 已连接），PC 浏览器访问相机地址即可（页面资源来自 SD `B:/7CM/WEB/`），对 SD `B:/7CM/LUTS/` 下的 LUT 包（`ZVLOOK01` `.bin`）做：

- **浏览**：列出包与元数据（版本、滤镜数、名称、校验状态）；
- **上传**：浏览器选择/拖入 `.bin`，LUTMGR 先校验后写入 SD；
- **删除**：二次确认后删除 SD 上的包；
- **预览**：仅元数据（不渲染色彩效果图）。

访问方式：
1. **主用**：相机屏显示 `http://<cam-ip>:<port>/`，PC 浏览器直接打开；HTML/CSS/JS 由 LUTMGR 从 SD `B:/7CM/WEB/` 读取并返回（同源，无 CORS 问题）；
2. **备用/开发**：`a7c_custom_lut/src/mods/lutmgr/web/` 下同一份 HTML 用 `file://` 或本地静态服务打开，直连 `http://<cam-ip>:<port>/api/v1/*`（靠 CORS 头 + token）。

### 1.2 明确不做 / 边界

- **无常驻底层**：不加 sd_agent、不加 preload fork worker；服务生命周期 = LUTMGR 页面手动开启且页面活跃期间；
- **wifi_shell 零改动**：不提供 HTTP/JSON、不加中继帧、不托管页面；不依赖 wifi_shell 进程存在（只要求相机网络在线）；
- **静态资源不进 `.7CM`**：HTML/CSS/JS 放 SD `B:/7CM/WEB/`（可编辑、无 96 KB 限制）；模块只新增 HTTP/JSON 逻辑；
- **模块不碰网络 syscall**：网络能力通过新增通用 Host `NET` 服务获取；模块红线（禁 `socket/connect/syscall/sleep/pthread`）保持不变并由 `check_ui_modules.py` 把关；
- SD 访问范围：**只允许** `B:/7CM/LUTS/`（写/删/枚举）与 `B:/7CM/WEB/`（静态只读 + `CONFIG.TXT` 口令读写）；显式排除 `B:/7CM/LUTSEL/`、`DCIM/`、`PRIVATE/` 等；
- 不提供网页切包/导入缓存/微调修改；**唯一涉及 `/setting/a7c` 的操作是删除活动包时复用 LUTMGR 删除语义**（同时删同名缓存并按活动包回落规则原子写 `look.conf`），其余列表/上传/删除均只针对 SD `B:/7CM/LUTS/`；
- 不做图像/色卡预览；不做 TLS、不做公网访问、不做多用户。

---

## 2. 现状约束（方案输入）

| # | 事实 | 对方案的影响 | 依据 |
|---|---|---|---|
| 1 | `.7CM` 模块红线：`check_ui_modules.py` 的 `FORBIDDEN_MODULE_TOKENS` 禁 `socket/connect/syscall/sleep/pthread_create` 等；docs/42 禁止模块直接网络 I/O、裸 syscall、线程、阻塞等待 | 模块不能自己 `socket()`；必须新增通用 Host 服务（只提供原语，无 LUT/HTTP 语义） | `tools/check_ui_modules.py`、docs/42 |
| 2 | 模块回调只在 `enter/action/draw/leave` 及钩子中执行（UI 线程、per-visit）；已有 **`A7C_HOOK_FRAME_PUMP`**（UI 帧泵，挂在 libObj 渲染入口，按帧分发，`lcd_hud` 即用此刷新 HUD）；不提供 sleep/定时器，模块用 `uptime_ms()` + 分片状态机计时 | LUTMGR 在服务开启时注册 `FRAME_PUMP` 驱动非阻塞 HTTP 状态机；每次回调必须短小（分片限时/限量） | docs/41 §11、`ui_core.c`、`ui_evt_hook.S` |
| 3 | `LUTMGR.7CM` 现为 `on_demand`（首次开菜单装载、驻留到重启），容器 27,964 B、span 57,344 B；`.7CM` 单文件上限 96 KB、span ≤128 KB、`ram_budget=12288`；已依赖 FS v2 / SD v1 / MEM v1，已有包库/校验/18 上限/导入回滚/删除回落逻辑（`lutmgr_store.c` 28 KB 源码） | 业务天然属于 LUTMGR，可直接复用；静态资源不占模块体积，模块只剩 HTTP/JSON 状态机，余量充足；大缓冲走 MEM 工作区 | `build/ui_mods/lutmgr.json`、`src/mods/lutmgr/`、docs/47 |
| 4 | Host 通用服务已含 FS v2/TIME/IPC/LOG/SD/KMOD/MEM/HOOK/PROC/TOUCH/WIDGET；**尚无 NET/SOCKET**；新增服务走 `service_get` 注册表，不改 `A7cUiHost`、不升 ABI | 新增 `A7C_UI_SVC_NET (0x000C) v1` 符合既有扩展方式；需重建 preload/boot（CRC 门禁）并按 L4 部署 | `a7c_ui_mod.h`、`host_svc/a7c_ui_svc.c`、docs/41 §11 |
| 5 | SD v1 服务：`mounted/list/stat/read(off)/write(整文件)/remove`，无 mkdir/rename/分块写；写卡要求相机空闲，录制/回放/取景同时写卡可能撞 PrFILE2；常规态 SD 可能断电 EIO | 服务限定在「LUT管理」页且页面活跃期间（菜单态最安全）；整包经 MEM 工作区缓冲后整写 + 回读校验；静态资源读同样走 SD v1 `stat/read(off)` 分块流式返回 | `a7c_ui_svc.h`、`sd_import/README.md`、`notes/28` |
| 6 | `B:/7CM/LUTS/*.bin`：包名 ≤56 字节（UTF-8，支持中文）、路径 ≤80 B；`ZVLOOK01` v1 条目 2156 B / v2 2204 B，最多 18 款，满载 39,696 B；LUTMGR 识别 v1/v2、同名 SD 优先 | 上传体量小（≤64 KB）；校验/命名/上限复用 lutmgr 规则；静态资源同卡另目录 | docs/47 §2.2、`look_schema.py` |
| 7 | Wi‑Fi：`wifi_shell` 快照 `/tmp/wifi_shell/state/status` 可经 FS v2 读取；相机也可能用系统 Wi‑Fi 而不启 wifi_shell；模块不能读 `/proc` | 在线状态用 NET 服务 `local_ip()` 判断（空则 UI 提示先连 Wi‑Fi）；wifi_shell 快照仅作可选补充显示 SSID | `a7c_ui_svc.c` FS v2 白名单 |
| 8 | 静态资源在 SD 上不占 `.7CM` 体积；部署目录与现有 `B:/7CM/{LUTS,LUTSEL,MODS}` 并列 | 新增 `B:/7CM/WEB/` 目录，构建产物放 `a7c_custom_lut/prebuilt/sd/7CM/WEB/`，与 LUT 运行文件一起复制到卡上；模块缺失静态文件时给出 404 提示 | docs/47 §5 SD 部署、README |
| 9 | 页面在相机端同源提供时无需 CORS；PC 本地 `file://` 备用方式需 CORS 预检（`OPTIONS`）；新版 Chrome 对 `file://` 访问私有网络可能有权限策略限制 | 主用“浏览器打开相机地址”规避该问题；CORS 仍完整实现以支持本地备用 | 浏览器行为（P0 实测备用方式） |

---

## 3. 总体架构

```
┌──────────────────────── PC 端浏览器 ─────────────────────────────────────┐
│ 主用：打开 http://<cam-ip>:<port>/   （同源，无 CORS）                    │
│ 备用：打开本地 web/index.html（file://）→ /api/v1/* 跨域（CORS+token）    │
│ 页面：GET /（静态）、列表/详情 GET JSON、上传 PUT raw .bin、删除 DELETE   │
└───────────────────────────────┬──────────────────────────────────────────┘
                                │ 局域网 HTTP/1.1（仅手动开启且页面活跃期间）
┌───────────────────────────────▼──────────────────────────────────────────┐
│ im.elf 进程内（UI 主线程）                                                │
│ ┌─ LUTMGR.7CM（on_demand，扩展） ──────────────────────────────────────┐ │
│ │ 「Wi‑Fi 网页管理」开关（默认关）→ 显示 地址:端口 / token / 状态         │ │
│ │ enter + 开启：注册 FRAME_PUMP + NET.listen_tcp(port)                   │ │
│ │ FRAME_PUMP 每帧：非阻塞 accept/recv/send 分片状态机                    │ │
│ │   ├─ 静态路由：/、/app.js、/style.css ← 只读 SD B:/7CM/WEB/（分块流式） │ │
│ │   ├─ API：/api/v1/{info,packs,packs/<name>,active?}（JSON+CORS+token）  │ │
│ │   ├─ 校验/命名/18 上限/写入回读：复用 lutmgr_store.c / look_bundle.h    │ │
│ │   └─ SD list/stat/read/write/remove：经 SD v1 服务（Fsys）              │ │
│ │ leave/关开关/重启：关闭连接与监听、注销 hook（仅页面活跃期间）           │ │
│ └──────────────────────────────────────────────────────────────────────┘ │
│          │ a7c_ui_service_get(0x000C, 1)  │ a7c_ui_service_get(SD 0x0005)  │
│          ▼                                 ▼                              │
│ ┌─ host_svc：新增通用 NET v1（非阻塞 socket 原语，裸 syscall） ─┐  已用 SD v1│
│ └──────────────────────────────────────────────────────────────┘          │
└───────────────────────────────┬──────────────────────────────────────────┘
                                │ PrFILE2（B: = SD）
                                ▼
            SD 卡  B:/7CM/LUTS/*.bin  +  B:/7CM/WEB/{INDEX.HTM,APP.JS,STYLE.CSS}
```

设计原则：

- **业务归 LUTMGR**：校验、命名、18 上限、包库读写复用 `lutmgr_store.c`/`look_bundle.h`；与相机 UI 同处 UI 线程，天然串行，无跨模块/跨进程锁。
- **底座只加通用原语**：NET v1 仅提供非阻塞 socket 原语，不含 HTTP/LUT 语义；符合 docs/46“基座无 LUT 业务”。
- **静态资源外置 SD**：页面源码在 `a7c_custom_lut/src/mods/lutmgr/web/`，发布/部署放到 SD `B:/7CM/WEB/`；改 UI 只需替换 SD 文件，不必重编 `.7CM`；模块缺失资源时给清晰提示。
- **零常驻**：不新增进程、不 fork、不依赖 wifi_shell；服务仅在手动开启且页面活跃期间存在。
- **PC 只做展示/交互**：校验与业务在 LUTMGR，页面只渲染返回的 JSON。

---

## 4. 组件设计

### 4.1 新增通用 Host 服务：`A7C_UI_SVC_NET`（0x000C，v1）

**位置**：`a7c_custom_lut/src/host_svc/a7c_ui_svc.c` + `a7c_ui_mod.h` 声明；随 preload 编译；不升 Host ABI。

**原则**：全部**非阻塞**、无内部线程、无阻塞等待；只返回原语结果；模块在 `FRAME_PUMP` 中循环调用推进状态机。

**建议接口（草案）**：

```c
typedef struct A7cUiNetVt {
    int32_t (*listen_tcp)(uint32_t port);            /* 0.0.0.0:port；返回 listener id 或负错误碼 */
    int32_t (*accept)(int32_t lfd);                  /* 非阻塞；有连接返回 conn id，无连接返回 -EAGAIN */
    int32_t (*recv)(int32_t cfd, void *buf, uint32_t cap);  /* >0 字节数；-EAGAIN；0=对端关；<0 错误 */
    int32_t (*send)(int32_t cfd, const void *buf, uint32_t len); /* >0 已发；-EAGAIN */
    int32_t (*close_fd)(int32_t fd);                 /* 关闭 listener 或 conn */
    int32_t (*local_ip)(char *buf, uint32_t cap);    /* 本机 wlan0 IPv4 文本（空=未联网） */
    int32_t (*status)(int32_t fd, uint32_t *flags);  /* READABLE/WRITABLE/PEER_CLOSED 等 */
} A7cUiNetVt;
```

- 设备侧裸 syscall：`socket/bind/listen/accept`（或 `accept4`）+ `fcntl(O_NONBLOCK)`、`recv/send/close/getsockname/ioctl(SIOCGIFADDR)`；错误码风格对齐 FS/SD 服务；
- 主机单测注入点：`a7c_ui_svc_test_net_*`，离线驱动模块 HTTP 状态机；
- 服务表新增 `A7C_UI_SVC_NET, 1u`；LUTMGR `A7C_UI_MOD_SERVICES` 增加 `{A7C_UI_SVC_NET, 1u}`，`check_ui_modules.py` 自动核对依赖；
- 预计 preload 增量 2–4 KB；需重建 `zvc_boot.elf`/prebuilt 并按 L4 安装；**不涉及 Fsys/fork 风险**。

### 4.2 LUTMGR.7CM：手动开启的临时 HTTP 服务

**UI（最小改动，`lut_manage.c`）**：
- 在「LUT管理」页增加开关/条目「Wi‑Fi 网页管理」（默认**关**，不持久化，重启需重新开启）；
- 开启后显示：`http://<cam-ip>:<port>/`（IP 来自 `NET.local_ip()`，空则提示先连 Wi‑Fi）、**token**（静态口令：启动时优先读取 SD `B:/7CM/WEB/CONFIG.TXT` 的 `token=`，文件不存在/非法时生成并回写；冷重启/反复启停保持同一口令；相机「网页」页按刷新键可手动换新口令并更新 SD 配置）、状态（等待连接/传输中）、提示“使用期间请保持本页面打开；关闭开关或退出页面即停止服务”；
- 关闭/退出页面/按 MENU 返回/异常：关闭连接与监听、注销 `FRAME_PUMP`、释放 MEM 工作区与状态。

**生命周期**：
1. 开关开启：`a7c_ui_hook_add(A7C_HOOK_FRAME_PUMP, ...)` + `NET.listen_tcp(port)`（默认 7790；失败提示端口占用）；启动时从 SD `B:/7CM/WEB/CONFIG.TXT` 读取静态 token，缺失/非法时生成（TIME 服务/随机源混合）并写回（写后回读校验）；后续启停/重启复用；仅手动刷新才重新生成并更新配置；
2. `FRAME_PUMP`（UI 线程，每渲染帧回调）：非阻塞推进连接与请求状态机，每次有界工作（建议每帧 ≤4 KB 读写或 ≤2–3 ms，`uptime_ms()` 控制节奏，保证界面不卡）；
3. `action`：焦点/开关操作；关闭即停；
4. `leave`：**一律停止服务**（关 socket、注销 hook、清状态）。

**HTTP 服务细节（模块内，新增 `lut_web.c/.h`）**：
- 连接模型：串行，最多 1–2 个并发连接（浏览器可能并行预检+请求）；其余返回 503 或排队等待，单连接 `Connection: close`；
- 请求解析：只支持 `GET/PUT/DELETE/OPTIONS`；请求头 ≤4 KB；不支持 `Transfer-Encoding: chunked`（返回 501）；`Content-Length ≤ 64 KB`（超限 413）；URL 简单百分号解码；拒绝 `..`；
- **静态资源路由（从 SD 只读）**：
  - `GET /`、`GET /index.html` → `B:/7CM/WEB/INDEX.HTM`
  - `GET /app.js` → `B:/7CM/WEB/APP.JS`
  - `GET /style.css` → `B:/7CM/WEB/STYLE.CSS`
  - `GET /favicon.ico` → 204
  - 固定白名单映射（不接受任意文件名）；`Content-Type` 按扩展名；`Cache-Control: no-cache`；
  - 读取方式：`SD.stat` 取大小 → 设置 `Content-Length` → 分块 `SD.read(offset, 4 KB)` 流式发送（借用 MEM 工作区或小缓冲；无需整文件载入）；文件缺失 → 404 + 提示“请把仓库 web/ 对应文件复制到 SD 7CM/WEB/”；
  - 静态资源不需要 token（页面本身无秘密），但页面内需用户输入 token 才会调用 API。
- **API 路由（`/api/v1/*`，全部要 token）**：
  - `OPTIONS /api/v1/*` → 204（CORS 预检）
  - `GET /api/v1/info` → `{ok, sd_mounted, dir:"B:/7CM/LUTS", port, version, web_assets:true/false}`
  - `GET /api/v1/packs` → **仅枚举 SD `B:/7CM/LUTS/*.bin`**（不合并机身缓存）+ 逐个校验 → `{ok, packs:[{name,size,valid,error?,version,count,active,looks:[...]}]}`（`active` 由 LUTMGR 按 `look.conf` 只读比对，用于页面标记与删除前确认；校验复用现有 `lutmgr_store`/`look_bundle.h`；读取走 SD v1 + MEM 工作区；跨帧分片推进）
  - `GET /api/v1/packs/<name>` → 单包元数据
  - `PUT /api/v1/packs/<name>[?overwrite=1]` → body=完整 `.bin`，见下
  - `DELETE /api/v1/packs/<name>` → **复用 LUTMGR 删除逻辑**：校验名字 → 删 SD 文件及同名缓存 → 若为活动包按 `out_fallback` 规则回落并原子写 `look.conf`（无剩余包写空文件）→ `STAT` 复核 SD 文件不存在；非活动包不写 `look.conf`；响应注明是否发生活动包回落
- **鉴权与 CORS**：
  - 除 `OPTIONS` 与静态路由外，所有请求校验 `X-Cam-Token`；不符 401；
  - `/api/*` 响应统一带 `Access-Control-Allow-Origin: *`、`Access-Control-Allow-Headers: X-Cam-Token, Content-Type`、`Access-Control-Allow-Methods: GET, PUT, DELETE, OPTIONS`、`Access-Control-Max-Age: 600`（同源主用方式下无副作用，同时支持本地 `file://` 备用）；
  - 失败限速：tensor 错误 N 次可断开/短冷却（可选，P2）。
- **错误响应**：`{ok:false,error:"code",message:"..."}`；码表：`bad_request/bad_name/too_large/bad_pack/exists/not_found/too_many/sd_not_mounted/sd_io/bad_token/unsupported`；HTTP 状态码一一对应（400/401/404/409/413/422/500/501/503）。

**上传流程（模块内，复用现有逻辑）**：
1. 读取 body 到 MEM 工作区（≤64 KB）→ 超限 413；
2. 全量校验：magic `ZVLOOK01`、version∈{1,2}、count∈[1,18]、entry_size（2156/2204）、总长==20+count*entry_size+4、逐条目 CRC32、整包 CRC32（均与 `look_bundle.h`/`look_schema.py` 一致，校验可跨帧分片）；
3. 名称：ASCII 限 `[A-Za-z0-9._-]`、非 ASCII 必须是合法 UTF-8（支持中文）、不以 `.` 开头/结尾、总长 ≤56 字节、扩展名 `.bin`（大小写不敏感）、总路径 ≤80 B；
4. 上限与覆盖：现有有效 `.bin` 去重 ≥18 且为新名字 → 409 `too_many`；同名且无 `overwrite=1` → 409 `exists`；
5. 写入 SD：整包校验通过后 `SD.write("B:/7CM/LUTS/<name>.bin", data, len)`（当前无 rename 可用）→ `SD.read` 回读整包 CRC32 比对 → 不一致 `REMOVE` 并报 `sd_io`；
6. 返回 200 + 元数据（若可复用 `lutmgr_store` 的写入/回滚封装，优先复用，避免语义分叉）。

**体积/资源预估**：
- `lutmgr.7CM` 当前 27,964 B（上限 96 KB），span 57,344 B（≤128 KB）；HTTP/JSON/CORS/静态路由/状态机预估 +8–15 KB，页面资源不占模块；构建后跑 `check_ui_modules.py` 核对依赖/红线/span；
- 大缓冲走 MEM 工作区（LUTMGR 导入流程已用 ~125 KB 工作区；本功能按 64 KB + 4 KB 静态读缓冲规划），不加大模块 `.bss`/`ram_budget`。

### 4.3 静态页面与 PC 端（`a7c_custom_lut` LUTMGR 目录 → SD `B:/7CM/WEB/`）

- 源码：`a7c_custom_lut/src/mods/lutmgr/web/{index.html,app.js,style.css}`（无外部 CDN）；构建/部署时复制到 SD：
  - `B:/7CM/WEB/INDEX.HTM`、`APP.JS`、`STYLE.CSS`（拆分便于只改样式不重传大文件）；
  - 产物目录：`a7c_custom_lut/prebuilt/sd/7CM/WEB/`（与现有 `a7c_custom_lut/prebuilt/sd/7CM/LUTSEL/` 同级部署方式），README/文档注明复制到 SD `7CM/WEB/`；
  - 不落在 `a7c_wifi_agent/`（wifi_shell 零改动，页面资源随 LUTMGR 模块维护）；
- 页面功能：
  - 首次进入填 token（`/api/v1/info` 失败时提示；token 显示在相机屏），存 `localStorage`；
  - 状态条（SD 挂载/服务版本）、包列表（名称/大小/版本/look 数/校验状态/上传删除）、拖拽上传（校验失败原因/覆盖确认/进度）、详情面板（每 look 的 id/name/adjust 默认值/grid/coef24 标记）、删除二次确认；
  - 主用方式：浏览器打开相机返回的页面（同源）；备用：本地 `file://` 打开同一 HTML，把相机地址填成 `http://<cam-ip>:7790`（走 CORS）；
- 页面不调用任何 shell 能力/非白名单接口；不展示/不上传非 `.bin` 文件。

### 4.4 包解析、校验与命名（复用 LUTMGR，单一实现）

- 全部在 LUTMGR 现有 `look_bundle.h`/`lutmgr_store.c` 逻辑上扩展，不复制到 PC：
  - 头/count/entry_size/总长/条目 CRC/整包 CRC；
  - 元数据字段：`look_id`(32B)、`name`(64B UTF-8)、revision、payload_len、adjust（contrast/saturation/highlights/shadows/fade/strength10 原始字节与换算值）、flags（grid_enabled/v2）、coef24 存在标记；
  - 失败原因可读化（`bad_magic/bad_version/bad_length/entry_crc/bundle_crc/...`），列表内标红无效文件；
  - 命名规则与 18 上限与 docs/47 完全一致。

---

## 5. 安全与合规

| 项 | 措施 |
|---|---|
| 开关与暴露面 | 默认关闭；仅在相机「LUT管理」页手动开启且页面活跃期间监听；关闭/离开/重启即停；仅局域网使用 |
| 未认证访问 | 静态 token 存 SD `B:/7CM/WEB/CONFIG.TXT`（`token=XXXXXX`），启动读取/缺失时生成写回；显示在相机屏，跨启停/重启复用；仅相机端手动刷新更换并更新配置；`/api/*` 必须带 `X-Cam-Token`，不符 401；token 明文仅存 SD 配置与模块内存、不写日志；失败可限速/冷却 |
| 跨域 | `/api/*` 返回 CORS 头支持本地 `file://` 备用；页面无 cookie；静态路由不需要 token 但不含敏感数据 |
| 路径越界 | 写/删/枚举仅 `B:/7CM/LUTS/`；静态只读固定白名单文件（`B:/7CM/WEB/INDEX.HTM` 等），不做任意文件名/目录浏览；文件名白名单；拒绝 `..`/控制字符/超长 |
| 恶意包 | 上传先全量校验后落盘（≤64 KB）；失败不触 SD；只接收 `.bin`，不写可执行路径 |
| SD 安全 | 服务限定菜单页活跃期间，避免录制/回放写卡；写后回读校验；失败清理残留；写/删不触 `LUTSEL/`、`DCIM/`、`PRIVATE/` |
| 并发 | 状态机与相机 UI 同处 UI 线程，天然串行；每帧分片限时限量，避免卡 UI；连接串行 |
| L4 纪律 | Host NET 服务入库 preload、重建 boot CRC/prebuilt、上机安装按 L4：备份、sha256、回退步骤、批准后执行；测试文件用完删除并只读复读 |
| 红线 | `check_ui_modules.py` 全过：模块源码不出现 socket/syscall/sleep/线程等禁用符号，只经 Host 服务调用 |

---

## 6. 实施阶段与验收

### P0 — 可行性验证（先证伪，不写 SD）

| 任务 | 判据 |
|---|---|
| `FRAME_PUMP` 实测 | 在「LUT管理」页注册临时 pump 钩子，记录调用间隔/频率与页面对帧率影响；确认 `enter` 注册、`leave` 注销可靠 |
| Host NET v1 最小实现 | 设备上临时测试模块/命令验证：非阻塞 listen/accept/recv/send/close、`local_ip()` 正确；不阻塞 UI、相机不掉线不重启 |
| 静态资源读通道 | LUTMGR 页内用临时测试代码经 SD v1 读取 `B:/7CM/WEB/INDEX.HTM` 分块返回（只读，无需写卡）；确认 exFAT 文件名大小写/8.3 名解析正常 |
| 模块体积/内存核对 | NET 包装 + 空 HTTP 状态机编译进 LUTMGR 后 `.7CM` 尺寸/span/`ram_budget`、`check_ui_modules.py` 依赖门禁通过 |
| 业务复用点梳理 | 明确可复用的校验/列表/写入函数与需新增的 Web 状态机接口；确认 MEM 工作区可用大小（导入流程现值）与 64 KB 上传缓冲可行 |
| SD 写入小样（另行 L4 批准） | `B:/7CM/LUTS/__WEBTMP.TMP` 写→回读→删→只读确认不存在；相机无异常 |

### P1 — MVP 闭环（真机可用）

- Host NET v1 + 主机单测注入；
- LUTMGR：管理页开关/地址/token/状态；`FRAME_PUMP` HTTP 服务（静态路由 + info/list/detail/upload/delete 元数据）；复用校验与 SD 服务；
- `a7c_custom_lut/src/mods/lutmgr/web/` 页面源文件 + `a7c_custom_lut/prebuilt/sd/7CM/WEB/` 部署产物（`INDEX.HTM`/`APP.JS`/`STYLE.CSS`）；
- 真机验收：把 `7CM/WEB/` 放上 SD → 相机进「LUT管理」开启服务 → PC 浏览器直接打开 `http://<cam-ip>:7790/` → 填 token → 页面上传测试包 → 列表/元数据正确 → 相机内重新进 LUT管理可见该包 → 网页删除 → 相机内消失；换 SD `7CM/WEB/` 文件即改页面无需重建模块；损坏/超限/非法名/无 token/错误 token 被拒；关闭开关或退出页面后连接断开；损坏静态缺失返回 404 提示；另验证删除活动包时同名缓存清理与 `look.conf` 回落写生效、页面标记 `active` 正确；相机无重启/掉线；测试后清理残留并只读复读。

### P2 — 加固

- 覆盖写/18 上限/并发连接/慢客户端/超时断开；静态大文件分块流式与分帧发送稳定；失败限速；
- 安全回归：路径穿越、超大 body、chunked、错误方法、CORS 预检、错误 token；
- 页面刷新与相机 UI 列表同步（操作后刷新提示）；文档更新（docs/41 服务清单、47 关联说明、NOTES/AI_QUICKREF 视情况）。

### P3 — 收尾

- 发布形态：`build_all.py --prebuilt`、`build_ui_mod.py src/mods/lutmgr`、`prebuilt/sd/7CM/WEB/` 生成/复制说明、`check_ui_modules.py`、离线单测全绿；
- 发布包同步 `src/mods/lutmgr/web/` 源文件与 `prebuilt/sd/7CM/WEB/` 部署产物。

---

## 7. 改动清单（预估）

**a7c_custom_lut（共享底座 + LUTMGR，L4 重建）**
- 修改：`src/ui_core/a7c_ui_mod.h`（声明 `A7C_UI_SVC_NET 0x000C`、`A7cUiNetVt`）、`src/host_svc/a7c_ui_svc.{h,c}`（NET v1 实现 + 主机测试注入点）、host_svc/模块文档；
- 新增（模块业务）：`src/mods/lutmgr/lut_web.c/.h`（HTTP 解析/CORS/token/静态路由/SD 流式读/状态机）、`lut_manage.c` UI 开关与状态行；`lutmgr_internal.h` 增加 `{A7C_UI_SVC_NET, 1u}`；必要时在 `lutmgr_store.c` 暴露复用小函数（不改现有语义）；
- 重建：`python tools/build_all.py --prebuilt`（preload/boot CRC/门禁）、`python tools/build_ui_mod.py src/mods/lutmgr`、`check_ui_modules.py`、离线单测；
- 不改：Host ABI v7、现有服务表项与签名、`LUTSEL`、`zvc_fl4`、SD v1 语义、`look.conf` 契约；删除活动包复用 LUTMGR 现有删除逻辑（不新增第二套语义）。

**a7c_custom_lut（LUTMGR 静态页面，随模块维护）**
- 新增：`src/mods/lutmgr/web/{index.html,app.js,style.css}` 源文件；`prebuilt/sd/7CM/WEB/{INDEX.HTM,APP.JS,STYLE.CSS}` 部署产物（与 `prebuilt/sd/7CM/LUTSEL/` 同级）；
- **a7c_wifi_agent / wifi_shell 零改动**；不改端口/配置/协议；`deploy_wifi_shell.py` 不变；
- 文档说明 SD `7CM/WEB/` 部署步骤（与 `7CM/LUTSEL/`、`7CM/MODS/` 并列）。

---

## 8. 已确认决策（2026-12-19 审核）

| # | 决策项 | 结论 |
|---|---|---|
| 1 | 静态资源目录/文件名 | `B:/7CM/WEB/` + 固定白名单多文件 `INDEX.HTM`/`APP.JS`/`STYLE.CSS`，固定路由映射 |
| 2 | 删除活动包 | 复用 LUTMGR 删除语义：删 SD 与同名缓存、活动包回落并原子写 `look.conf`（唯一写 `/setting/a7c` 的路径） |
| 3 | 列表/操作范围 | 仅 SD `B:/7CM/LUTS/`；不合并、不列出机身缓存（`GET /api/v1/packs` 只含 SD 包；`active` 字段仅由 `look.conf` 只读比对得出） |
| 4 | v1 包上传 | 允许，UI 标注“旧版（无动态色度）” |
| 5 | 覆盖写 | 同名默认 409 `exists`，需 `overwrite=1` / 页面二次确认 |
| 6 | 服务生命周期 | 仅「LUT管理」页手动开启且页面活跃期间；离开/关闭/重启即停 |
| 7 | 开关持久化 | 默认关，不持久化（重启后重新手动开启） |
| 8 | 端口与 token | 端口固定 7790；token 6–8 位随机显示在相机屏；鉴权失败多次冷却/断开 |
| 9 | 实现方式 | 方式 A：LUTMGR 模块内最小 HTTP/JSON + CORS；无 PC 本地桥、wifi_shell 零改动 |

**实施期确认（不阻塞，P0/P1 落地时定）**：
- Wi‑Fi 状态默认仅用 `NET.local_ip()`；wifi_shell 快照只作可选 SSID 补充显示、不构成依赖；
- token 冷却阈值/断开次数、端口占用错误提示文案、DELETE 返回体字段（`out_fallback`/cache 是否清理）在实现时定；
- `Fsys_Rename` 暂未取证，上传采用“全量校验→覆盖写→回读 CRC 比对→失败删除”的降级路径。

---

## 9. 测试计划（离线优先）

- Host NET v1：主机单测注入伪 socket（可模拟 EAGAIN/PEER_CLOSED/错误/部分发送）；ARM 编译检查；真机 P0 冒烟；
- LUTMGR HTTP 状态机离线：主机桩注入伪 NET 字节流，喂 HTTP 请求（GET 静态/API、PUT、DELETE、OPTIONS、token、CORS、非法路径、超大 body、chunked、短写）验证响应与状态迁移；用现有 `tools/testdata/`、`looks/*.bin` 验证校验/元数据 JSON；静态路由用假 SD 注入验证 `INDEX.HTM` 等分块读取与 404；
- 回归：`python tools/check_ui_modules.py`、既有 `test_wifi_ui`/`test_ui_modules`/`test_ui_mod_loader` 等全量离线测试；
- 真机：P1 清单逐项；USB 取日志；写入后回读校验并清理；核对相机内「LUT管理」列表变化、相机无重启/掉线；核对 `.7CM` 尺寸与 UI 帧率；核对替换 SD `7CM/WEB/` 文件后页面即时变化。
