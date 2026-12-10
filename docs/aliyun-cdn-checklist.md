# 阿里云 CDN 上线检查清单

适用：`docs/aliyun-cdn-setup.md` 的「方案 1：主域走 CDN」。

## 一、上线前

- [ ] 源站直连正常：`curl -I https://oneprint.cloud/api/state` 返回 200；
- [ ] 现有证书 SAN 覆盖 `oneprint.cloud`、`www.oneprint.cloud`：

      openssl s_client -connect oneprint.cloud:443 -servername oneprint.cloud </dev/null 2>/dev/null \
        | openssl x509 -noout -subject -ext subjectAltName

- [ ] 备份当前 DNS 解析记录（截图或导出）；
- [ ] DNS TTL 提前调到 300 秒（便于回滚）；
- [ ] CDN 域名、回源 Host、证书已配置，但**还没切 DNS**；
- [ ] RAM 子账号 + `aliyun` CLI 配置完成；
- [ ] `tools/aliyun-cdn-cert.sh` 手动跑通，CDN 控制台显示新证书；
- [ ] certbot deploy 钩子已安装，`certbot renew --dry-run` 不报错。

## 二、切换

- [ ] 低峰期把 `oneprint.cloud` 解析改为 CDN 的 CNAME；
- [ ] 观察 5–10 分钟：
  - `curl -I https://oneprint.cloud/api/state` → 200；
  - `curl -I https://oneprint.cloud/update/status` → 200；
  - 设备在云端仍显示在线（管理页 `online`）。

## 三、功能验证

- [ ] `curl -I .../ota/v1/esp32s3-n16r8/<sha>.espota`：第一次 `X-Cache: MISS`，第二次 `HIT`；
- [ ] `Content-Length` 与文件大小一致；
- [ ] 设备 OTA 一次（同版本会被拒，需更高版本或跳过）；
- [ ] 打印、扫描、USB/IP 行为不变；
- [ ] 证书链无告警：

      openssl s_client -connect oneprint.cloud:443 -servername oneprint.cloud </dev/null 2>/dev/null \
        | openssl x509 -noout -dates -subject

## 四、回滚

- [ ] DNS 改回源站 A 记录（TTL 300 秒内生效）；
- [ ] CDN 域名停用；
- [ ] 设备 URL 不变，无需任何操作；
- [ ] 确认源站直连恢复正常。

## 五、监控与运维

- [ ] CDN 命中率、回源流量、4xx/5xx 告警；
- [ ] 证书到期提醒（90 天；钩子自动同步，但要确认钩子真的执行）；
- [ ] 源站带宽变化（回源流量应明显下降）；
- [ ] 记录本次切换时间与 DNS 变化，便于事故复盘。

## 六、常见问题

| 现象 | 处理 |
|---|---|
| 证书告警 | CDN 证书未上传或未生效，重新上传 fullchain + privkey |
| OTA 下载 404 | 缓存规则/回源 Host 不对，或源站路径不一致 |
| 设备离线 | `POST /poll` 被 CDN 拦截或回源失败；检查 CDN 是否缓存了 `/api/*`（必须不缓存） |
| 命中率低 | 缓存规则未命中带参数的 URL，确认「忽略参数」已开 |
| 续期后仍旧证书 | deploy 钩子未执行；检查 `/etc/letsencrypt/renewal-hooks/deploy/` 权限 |
