# 云端部署手册（oneprint-control / oneprint-api）

## 0. 前置

- 服务器能拿到仓库新代码（直连、代理或离线拷贝）；
- Docker 与 Nginx 已就绪；
- 控制服务有私有状态目录（SQLite）和 `/data`（放 `ota/`、`catalog/`）。

## 1. 备份

```bash
# 停服务或用 SQLite 在线备份；不要只复制主库（WAL）
sqlite3 /srv/oneprint-control/state/control.sqlite ".backup '/srv/backup/control-$(date +%F).sqlite'"
sudo cp -a /etc/nginx /etc/nginx.bak-$(date +%F)
```

## 2. 更新代码

```bash
cd /srv/oneprint
git fetch --all
git checkout main
git pull --ff-only        # 服务器访问 GitHub 受限时走代理或离线拷贝
```

## 3. 构建镜像

```bash
docker build -f server/oneprint-control/Dockerfile -t oneprint-control:pilot .
docker build -f server/oneprint-api/Dockerfile -t oneprint-api:latest server/oneprint-api
```

> 控制镜像必须包含 `diagnose.js`（Dockerfile 已更新）。缺它会启动即报
> `ERR_MODULE_NOT_FOUND`。

## 4. 重启控制服务

用你现有的 run 参数，只换镜像 tag。`DATA_DIR` 必须**可写**（目录文件写入）：

```bash
docker stop oneprint-control && docker rm oneprint-control
docker run -d --name oneprint-control --restart unless-stopped \
  --read-only --cap-drop ALL --security-opt no-new-privileges \
  -v /srv/oneprint-control/state:/state \
  -v /srv/oneprint-control/data:/data \
  -e CONTROL_DB=/state/control.sqlite \
  -e DATA_DIR=/data \
  -e CONTROL_ADMIN_HASH=<现有值，不要改> \
  -p 127.0.0.1:18766:8080 \
  oneprint-control:pilot
```

## 5. Nginx

- 使用仓库里的 `server/oneprint-control/nginx-locations.inc`（新增 `/catalog/v1/`）；
- 校验并重载：

```bash
sudo nginx -t && sudo systemctl reload nginx
```

## 6. 验证

```bash
curl -s -o /dev/null -w 'admin=%{http_code}\n' https://oneprint.cloud/api/v1/control/admin/devices   # 401
curl -s -o /dev/null -w 'catalog=%{http_code}\n' https://oneprint.cloud/catalog/v1/printer/<sha>.bin # 200 或 404
curl -s -o /dev/null -w 'ui=%{http_code}\n' https://oneprint.cloud/control/                          # 200
```

- 管理台能登录、设备列表正常；
- “请求诊断”能创建任务；
- 设备 `/api/settings/cloud` 的 `cloudLink` 不再是 `rejected`。

## 7. 回滚

- 保留旧镜像 tag（如 `oneprint-control:previous`），用旧 tag 重新 `docker run`；
- Nginx 回退到备份配置；
- 数据库只新增表（`catalog`、`diagnostic`），旧代码会忽略，回滚安全。

## 8. 常见问题

| 现象 | 处理 |
|---|---|
| 容器起不来 | 镜像缺 `diagnose.js`；重新构建 |
| 目录发布 500 | `/data` 不可写 |
| 设备 poll 400 | 服务端旧代码不接受 `catalog` 字段 |
| `/catalog/v1/` 404 | nginx 未加 location 或未 reload |
| 管理台空白 | 静态资源未更新，确认镜像 tag |

## 本次部署记录（2026-12-11，0.3.157）

### 做了什么

1. 服务器没有 `git`，用本机打包构建上下文并 `scp` 上传：

   ```powershell
   tar -czf oneprint-0.3.157.tgz server src
   scp oneprint-0.3.157.tgz root@oneprint.cloud:/opt/
   ```

2. 服务器上解包并构建：

   ```bash
   mkdir -p /opt/oneprint-0.3.157 && tar xzf /opt/oneprint-0.3.157.tgz -C /opt/oneprint-0.3.157
   cd /opt/oneprint-0.3.157
   docker build -f server/oneprint-control/Dockerfile -t oneprint-control:0.3.157 .
   ```

3. 备份数据库（服务器无 `sqlite3`，主库 + WAL 一起拷贝）：

   ```bash
   mkdir -p /srv/backup-0.3.157
   cp -a /srv/oneprint-control/control.sqlite* /srv/backup-0.3.157/
   ```

4. 用与旧容器完全相同的挂载/环境/端口重建容器，只换镜像 tag：

   ```bash
   docker stop oneprint-control && docker rm oneprint-control
   docker run -d --name oneprint-control --restart unless-stopped --read-only \
     -v /srv/oneprint-control:/state \
     -v /opt/oneprint-api/data:/data:ro \
     -v /opt/oneprint-cups-0.3.43.YFY4b3/driver-reference.json:/reference/driver-reference.json:ro \
     -v /srv/oneprint-cups-socket:/run/oneprint-cups:ro \
     -e CONTROL_ADMIN_HASH=<原值> \
     -e CONTROL_CUPS_REFERENCE=/reference/driver-reference.json \
     -e CONTROL_CUPS_SOCKET=/run/oneprint-cups/worker.sock \
     -e 'CONTROL_CUPS_WORKERS=<原值>' \
     -p 127.0.0.1:18766:8080 \
     oneprint-control:0.3.157
   ```

5. nginx 增加 `/catalog/v1/`（原文件备份为 `.bak-0.3.157`），校验并重载：

   ```bash
   nginx -t && systemctl reload nginx
   ```

### 验证结果

```
https://oneprint.cloud/                              200
https://www.oneprint.cloud/                          200
https://oneprint.cloud/control/                      200
https://oneprint.cloud/api/v1/control/admin/devices  401
https://oneprint.cloud/catalog/v1/printer/<sha>.bin  404（路由存在，无该目录）
容器 oneprint-control  oneprint-control:0.3.157  Up
```

### 注意

- `/data` 在容器里是只读的，目录文件改为写到 `/state/catalog`（与 SQLite 同目录），代码已适配；
- `CONTROL_CUPS_WORKERS` 原值本身是一串用 `n` 连接的异常值，本次**原样保留**，
  避免改变 CUPS 行为；后续可单独修正；
- 旧镜像 `oneprint-control:brfilter` 仍在，回滚只需用它重建容器；
- 备份为文件拷贝（主库 + WAL），不是 SQLite 在线备份。

### 回滚

```bash
docker stop oneprint-control && docker rm oneprint-control
docker run -d --name oneprint-control ... oneprint-control:brfilter
```

nginx 回滚：`cp /etc/nginx/oneprint-control-locations.inc.bak-0.3.157 /etc/nginx/oneprint-control-locations.inc && nginx -t && systemctl reload nginx`