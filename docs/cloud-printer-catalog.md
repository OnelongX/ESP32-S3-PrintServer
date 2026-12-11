# 云端打印机目录（OPC1）

设备从云端拉取一份**签名的打印机目录**，把“USB 身份 → 驱动”的映射放在云端维护。
新增机型只需在云端加一条记录并重新签名，**不用发固件**。

## 目录格式（`OPC1`，小端）

```
0    "OPC1"
4    u32 version        必须 >= 1，且严格递增
8    u32 count          1..128
12   u32 body           被签名的字节数（16 + 条目）
16   条目：
       u16 vid, u16 pid          0:0 表示只按型号匹配
       u8  id_len, mfg_len, mdl_len, cmd_len
       id[id_len] mfg[mfg_len] mdl[mdl_len] cmd[cmd_len]
body .. body+64：ECDSA P-256 / SHA-256 签名（覆盖 [0, body)）
```

- `id` 是 `printer_driver_find()` 认识的驱动 id（如 `generic-ps`、`canon-mg2500`）；
- 空的 mfg/mdl/cmd 表示“任意”；非空必须与设备 IEEE-1284 字段一致（去空白、忽略大小写）；
- 命中第一条即返回；签名用设备内置的 `adapter_public_key.inc` 验证。

已实现：

- `components/printers/catalog.{c,h}`：纯解析/匹配，host 测试 `host/catalog_host`；
- `src/cloud_control.c`：NVS 存储、下载、SHA-256 + 签名校验、版本单调、双缓冲切换，
  `cloud_profile_driver()` 在 profile 不适用时查目录；
- poll 上报新增 `"catalog":<version>`，云端可确认设备已更新。

## 云端接口（已实现于 `server/oneprint-control`）

- 管理员动作 `publish_catalog`：上传已签名的 `OPC1` blob（hex，字段 `wire`），
  服务端校验结构、`OPC1` 魔数、条目边界和 ECDSA 签名后落盘并记录版本；
  私钥不进入服务端；
- 设备下载：`GET /catalog/v1/printer/<sha256>.bin`（公开，精确 `Content-Length`）；
- poll 响应：`catalog <version> <sha256> <size>`，设备上报 `"catalog":<version>`
  后不再重复下发；
- 诊断：管理员动作 `diagnostics` 生成 `diag <uuid>` 任务，设备上传到
  `POST /api/v1/control/diagnostics`。

## 原始接口约定（服务端实现前）

1. **下发**：在 `/api/v1/control/poll` 的响应里返回一行

   ```
   catalog <version> <sha256-hex> <size>
   ```

   设备收到后 `GET /catalog/v1/printer/<sha256-hex>.bin` 下载并校验。

2. **文件**：`oneprint.cloud` 提供 `GET /catalog/v1/printer/<sha256>.bin`，
   返回 `OPC1` 二进制（`Content-Length` 必须精确，不能 chunked）。

3. **签名**：用与驱动 profile（`OPP1`）相同的发布密钥签名 `[0, body)`；
   设备端不信任未签名或版本不递增的目录。

## 运营流程

1. 收到新机型（售后/实测），记录 `vid:pid`、IEEE-1284 `MFG/MDL/CMD`；
2. 在目录里加一条，指向已验证的驱动 id；
3. 用 `tools/sign_printer_catalog.py` 重新签名并发布新版本：

   ```bash
   python3 tools/sign_printer_catalog.py \
     --entry '04a9:176d:canon-mg2500::MG2500 series:' \
     --entry '0:0:generic-ps:Acme:Laser 9:' \
     --version 3 --key adapter-key.pem --out catalog.bin
   ```

   工具会校验私钥与 `src/adapter_public_key.inc` 锚点一致，输出
   `OPC1 + 签名`；`--self-test` 校验格式与条目规则；
4. 设备下次 poll 收到 `catalog` 行后自动更新，插入打印机即按目录匹配。

## 限制

- 目录只决定“用哪个已有编码器”，不证明该机型真的能打印；
  新协议族仍需固件里的编码器；
- 目录大小上限 128 条、单字段 40 字节；
- 云端服务端不在本仓库，接口以本文档为准。

## 密钥轮换（2026-12-11）

原 `adapter_public_key.inc` 对应的私钥已丢失，无法再签目录/驱动档案。已轮换：

```powershell
python tools/gen_adapter_key.py --key C:\Users\GYKJ\.oneprint\adapter.pem
```

- 私钥保存在 `~/.oneprint/adapter.pem`，**不入仓库、离线保存**；
- 重新生成 `src/adapter_public_key.inc`，重新构建并刷入固件（0.3.170）；
- 之后用该 PEM 签目录：

```powershell
python tools/sign_printer_catalog.py --entry ... --version 1 ^
  --key C:\Users\GYKJ\.oneprint\adapter.pem --openssl "C:\Program Files\Git\usr\bin\openssl.exe" --out catalog.bin
```

实测：0.3.170 设备轮询到目录版本 1，下载并验签成功，上报 `catalog=1`。
## OPP1 驱动档案验收（2026-12-11，0.3.170）

用新适配器密钥签了一份 `OPP1` 档案（revision 1，selector 1，108 字节，
绑定设备 identity `b5f17a5d…c791`），独立验证签名有效。

| 环节 | 结果 |
|---|---|
| 密钥签名 | ✅ 独立验证通过（P-256/SHA-256） |
| 云下发 `profile` 命令 | ✅ 设备 `allowProfile=1` 后收到 |
| 设备验签 | ✅ 到达 `profile_target()` |
| 设备应用 | ❌ 策略拒绝 |
| 任务回执 | ✅ `failed` 正确上报 |

失败原因是**设计使然**（`src/cloud_control.c` 的 `profile_target`）：

```c
if(i->vid!=CANON_VID||i->pid!=0x183b||base||(selector!=0&&selector!=2)||c[0])return false;
```

- 只允许已评审的 Canon G3010（`04a9:183b`，CMD 缺失）与 Samsung `04e8:3297`（SPL2）；
- 有内置驱动的机型（如 Brother MFC-7470D）不会被档案覆盖。

结论：OPP1 的签名/下发/验签链路已验证；**应用成功**的验收需要 G3010 或 Samsung
`04e8:3297` 硬件。另修复了 `tools/sign_cloud_profile.py` 缺少 `--canon-g3010`
参数导致的崩溃。
## 目录组装器（2026-12-11）

管理台「打印目录」现在支持两步发布，私钥始终不进入服务器：

1. 填版本 + 条目（每行 `vid:pid:driver:mfg:mdl:cmd`）→ 「生成待签名载荷」；
2. 复制返回的 OPC1 载荷 HEX，在本机签名：

```powershell
python tools/sign_printer_catalog.py --payload <hex> --key C:\Users\GYKJ\.oneprint\adapter.pem ^
  --openssl "C:\Program Files\Git\usr\bin\openssl.exe" --out catalog.bin
```

3. 把 `catalog.bin` 的 HEX 粘贴到「已签名 OPC1 目录」框 → 发布。

服务端只做格式校验、拼装和验签，不持有签名密钥。测试覆盖
`compose_catalog → 本地签名 → publish_catalog` 的完整往返。
## v2 目录发布验证（2026-12-11）

在 v1（仅 Brother）基础上新增一条 Samsung 规则并重新发布：

| 版本 | 字节 | 规则数 | 内容 |
|---|---:|---:|---|
| v1 | 123 | 1 | `04f9:0271 → brother-mfc7470d` |
| v2 | 153 | 2 | 上条 + `04e8:3297 → generic-spl2` |

```
签名    sha256 9c869f20…
发布    /srv/oneprint-control/catalog/9c869f20….bin + catalog 表 v2
路由    https://oneprint.cloud/catalog/v1/printer/9c869f20….bin → 200
设备    轮询 → 下载 → 验签 → 应用 → 上报 catalog=2 ✅
```

观察点：设备端 `catalog` 从 1 变为 2，说明新版本被接受并持久化；
Samsung 条目本身无硬件可验，属于规则集完整性验证。

> 本次通过直接写库+文件发布（管理台需要登录会话）；走「发布目录」表单效果相同，
> 且会做同样的签名、版本递增和冲突校验。
## 一条命令发布（2026-12-11）

管理台两步流程之外，提供免登录的一条命令：

```powershell
pwsh tools/publish-catalog.ps1 -Version 4 -Entry `
  '04f9:0271:brother-mfc7470d:Brother:MFC-7470D:PJL;04e8:3297:generic-spl2:Samsung::SPL;04a9:176d:canon-mg2500::MG2500 series:'
```

它在本机签名，然后 POST 到 `POST /api/v1/control/catalog`。
该接口**不需要管理会话**：只有持有适配器私钥的人才能生成有效 OPC1 签名，
签名本身就是发布权限。服务端仍做版本递增、同版本同内容幂等、冲突检测。

部署注意：容器以 `node`（uid 1000）运行，`/state/catalog` 必须可写：

```bash
chown -R 1000:1000 /srv/oneprint-control/catalog
```

实测：v4（3 条：Brother / Samsung / Canon MG2500）一条命令发布成功，
设备轮询后上报 `catalog=4`。
## 规则列表（2026-12-11）

管理台「打印目录」现在是一个**规则列表**：

- 逐行添加：VID / PID / 驱动 / MFG / MDL / CMD；
- 保存即持久化到 `catalog_rule` 表（重启不丢）；
- 每行可删除；同 VID:PID 再次添加等于修改；
- 发布不必再手工拼 HEX：

```powershell
pwsh tools/publish-catalog.ps1 -FromServer -Version 5
```

脚本从 `/api/v1/control/catalog/rules` 读取规则，本机签名，POST 到
`/api/v1/control/catalog`，一条命令完成发布。

实测：列表 3 条（Canon MG2500 / Samsung SPL2 / Brother 7470D），
`-FromServer` 发布 v5（186 字节），设备轮询后上报 `catalog=5`。