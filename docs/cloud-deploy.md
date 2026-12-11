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
