# OnePrint 0.4.17 鍒锋満鏁欑▼锛堝畼鏂瑰伐鍏凤級

鏈枃鐢?Espressif 瀹樻柟宸ュ叿鍒峰叆 OnePrint 鍥轰欢銆備笁绉嶆柟寮忎换閫変竴绉嶏細

1. **Espressif Flash Download Tool**锛圵indows 鍥惧舰鐣岄潰锛屾渶鐩磋锛?2. **esptool**锛堝畼鏂瑰懡浠よ锛岃法骞冲彴锛?3. **ESP-IDF `idf.py`**锛堝凡鏈?ESP-IDF 宸ョ▼鏃讹級

OTA 鍗囩骇涓嶉渶瑕?USB 绾匡紝瑙佺 6 鑺傘€?
---

## 1. 鍑嗗

### 鏉垮瓙涓庢帴绾?
- 鏉垮瓙锛?*ESP32-S3-N16S8**锛?6 MB Flash / 8 MB PSRAM锛?- 鏉垮瓙閫氬父鏈変袱涓?USB-C锛?  - **UART**锛圕H343 涓插彛锛夆啋 鎺?PC锛岀敤浜庡埛鏈恒€佹棩蹇椼€佷緵鐢碉紱
  - **USB/OTG** 鈫?鎺ユ墦鍗版満锛堝埛鏈烘椂涓嶉渶瑕佹帴锛夈€?- 鍒锋満鍙帴 **UART** 鍙ｃ€傝浣跨敤鑳戒紶鏁版嵁鐨?USB 绾裤€?
### 瀹夎涓插彛椹卞姩

璁惧绠＄悊鍣ㄩ噷搴斿嚭鐜帮細

```
绔彛 (COM 鍜?LPT)
  USB-Enhanced-SERIAL CH343 (COM6)
```

- 娌℃湁鍑虹幇锛氬畨瑁?CH343/CH34x 椹卞姩锛圵CH 瀹樻柟锛夛紝鎹?USB 绾?鎺ュ彛銆?- 璁颁笅 COM 鍙凤紙鏈枃浠?**COM6** 涓轰緥锛夈€?
### 杩涘叆涓嬭浇妯″紡

ESP32-S3 閫氬父鑳借嚜鍔ㄥ浣嶈繘鍏ヤ笅杞芥ā寮忋€傚鏋滄彁绀?`Failed to connect`锛?
1. 鎸変綇鏉夸笂鐨?**BOOT** 閿紱
2. 鐐逛竴涓?**RST/EN**锛堟垨閲嶆柊鎻掓嫈 USB锛夛紱
3. 鏉惧紑 BOOT锛?4. 鍐嶆墽琛屽埛鏈哄懡浠ゃ€?
### 鍒锋満鏂囦欢

| 鏂囦欢 | 澶у皬 | 鍦板潃 | 鐢ㄩ€?|
|---|---|---|---|
| `firmware/OnePrint-0.4.17-full.bin` | 16 MB | `0x0` | 棣栨瀹夎/鏁戠爾/鎭㈠锛?*浼氭竻 NVS** |
| `firmware/OnePrint-0.4.17.app.bin` | ~2.2 MB | `0x20000` | 涓插彛鍙洿鏂?app锛屼繚鐣?NVS |
| `ota/OnePrint-0.4.17.espota` | ~2.2 MB | OTA | 缃戦〉/鍛戒护琛?OTA锛屼繚鐣?NVS |

> **NVS** 閲屾槸 Wi-Fi銆佺鐞嗗瘑鐮併€佷簯绔?token銆乁SB/IP ACL 绛夐厤缃€俧ull 浼氳鐩栨垚 0xFF锛屽埛瀹岃閲嶆柊閰嶇綉銆?
---

## 2. 鏂瑰紡 A锛欵spressif Flash Download Tool锛圵indows锛?
### 涓嬭浇

浠?Espressif 瀹樼綉涓嬭浇 **Flash Download Tool**锛?
- 鎼滅储 鈥淓spressif Flash Download Tool鈥?鎴栬闂?Espressif 瀹樼綉鐨?Support 鈫?Download 鈫?Flash Download Tools锛?- 瑙ｅ帇鍚庤繍琛?`flash_download_tool_*.exe`銆?
### 閰嶇疆

1. 鑺墖閫夋嫨 **ESP32-S3**锛屽伐浣滄ā寮?**Develop**锛岀偣鍑?**OK**锛?2. 杩涘叆 **SPIDownload** 椤甸潰锛?3. 鍕鹃€夌涓€琛岋紝閫夋嫨鏂囦欢骞跺～鍦板潃锛?
| 琛?| 鏂囦欢 | 鍦板潃 |
|---|---|---|
| 1 | `OnePrint-0.4.17-full.bin` | `0x0` |

  鎴栧彧鏇存柊 app锛?
| 琛?| 鏂囦欢 | 鍦板潃 |
|---|---|---|
| 1 | `OnePrint-0.4.17.app.bin` | `0x20000` |

  涔熷彲浠ュ垎鍒儳褰曞洓涓枃浠讹紙涓?full 绛変环锛夛細

| 鏂囦欢 | 鍦板潃 |
|---|---|
| `bootloader/bootloader.bin` | `0x0` |
| `partition_table/partition-table.bin` | `0x8000` |
| `ota_data_initial.bin` | `0xf000` |
| `usb_host_probe.bin` | `0x20000` |

4. 鍙充晶璁剧疆锛?
```
SPI SPEED: 80MHz
SPI MODE:  DIO
FLASH SIZE: 16MB
COM:       COM6
BAUD:      460800锛堜笉绋冲畾鏃舵敼 115200锛?```

5. 鐐瑰嚮 **START**锛?6. 鑻ユ彁绀鸿繛鎺ュけ璐ワ紝鎸夌 1 鑺傜殑 BOOT 鏂规硶閲嶈瘯锛?7. 鐪嬪埌 `FINISH` 鍚庯紝鎸?RST 閲嶅惎銆?
---

## 3. 鏂瑰紡 B锛歟sptool锛堝畼鏂瑰懡浠よ锛?
### 瀹夎

```bash
pip install esptool
python -m esptool version
```

> 鏂扮増鏄?`esptool`锛堝懡浠?`write-flash`锛夛紝鏃х増鏄?`esptool.py`锛堝懡浠?`write_flash`锛夛紝鍙傛暟鐩稿悓銆備笅闈㈢敤鏂扮増鍐欐硶銆?
### 鐑?full锛堥娆?鎭㈠锛屼細娓?NVS锛?
```bash
python -m esptool --chip esp32s3 -p COM6 -b 460800 write-flash \
  --flash-mode dio --flash-freq 80m --flash-size 16MB \
  0x0 OnePrint-0.4.17-full.bin
```

### 鍙儳 app锛堜繚鐣?NVS锛?
```bash
python -m esptool --chip esp32s3 -p COM6 -b 460800 write-flash \
  --flash-mode dio --flash-freq 80m --flash-size 16MB \
  0x20000 OnePrint-0.4.17.app.bin
```

### 鍒嗗埆鐑у洓涓枃浠?
```bash
python -m esptool --chip esp32s3 -p COM6 -b 460800 write-flash \
  --flash-mode dio --flash-freq 80m --flash-size 16MB \
  0x0     bootloader/bootloader.bin \
  0x8000  partition_table/partition-table.bin \
  0xf000  ota_data_initial.bin \
  0x20000 usb_host_probe.bin
```

### 甯歌鍙傛暟

- `-b 115200`锛氭尝鐗圭巼涓嶇ǔ瀹氭椂鏀圭敤 115200锛?- `--before default-reset --after hard-reset`锛氶粯璁よ涓猴紝涓€鑸棤闇€鏄惧紡鍐欙紱
- `erase-flash`锛氭暣鐗囨摝闄わ紙浼氭竻 NVS 鍜?OTA 璁板綍锛夛細

```bash
python -m esptool --chip esp32s3 -p COM6 erase-flash
```

---

## 4. 鏂瑰紡 C锛欵SP-IDF `idf.py`

宸叉湁 ESP-IDF 宸ョ▼鏃讹細

```bash
idf.py -p COM6 -b 460800 flash
idf.py -p COM6 monitor
```

- `idf.py flash` 鍙儳 app锛堜互鍙婃瀯寤轰骇鐗╅噷鐨?bootloader/鍒嗗尯琛紝鑻ラ渶瑕侊級锛屼繚鐣?NVS锛?- 闇€瑕佹暣鐗囨仮澶嶆椂浠嶇敤绗?3 鑺傜殑 `esptool` + full锛?- `idf.py -p COM6 erase-flash` 鏁寸墖鎿﹂櫎銆?
---

## 5. 绗竴娆″惎鍔?
1. 鍒峰畬鍚庢寜 RST锛堟垨閲嶆柊鎻掓嫈 USB锛夛紱
2. 涓插彛搴旂湅鍒板惎鍔ㄦ棩蹇楋紝鏈€鍚庡嚭鐜?IP 鍦板潃锛?3. 棣栨寮€鏈轰細杩涘叆 **Wi-Fi 閰嶇綉鐑偣**锛坄OnePrint-...`锛夛紝鐢ㄦ墜鏈?鐢佃剳杩炴帴骞舵寜鎻愮ず閰嶇疆锛?4. 閰嶇綉瀹屾垚鍚庤闂澶?IP锛堝 `http://192.168.3.151`锛夈€?
楠岃瘉锛?
```
http://<璁惧IP>/api/state
```

搴旂湅鍒?`printer`銆乣scan.scanner=true`銆乣usbip` 鐘舵€侊紝浠ュ強鍥轰欢鐗堟湰 `0.4.17`銆?
---

## 6. OTA 鍗囩骇锛堜笉闇€瑕?USB 绾匡級

OTA 浣跨敤绛惧悕鍖?`ota/OnePrint-0.4.17.espota`锛屼繚鐣?NVS/閰嶇疆銆?
### 缃戦〉鍗囩骇

1. 娴忚鍣ㄦ墦寮€璁惧椤甸潰锛?2. 杩涘叆 **鍥轰欢鏇存柊/OTA**锛?3. 閫夋嫨 `OnePrint-0.4.17.espota` 涓婁紶锛?4. 璁惧鏍￠獙绛惧悕鍜岀増鏈紙蹇呴』姣斿綋鍓嶇増鏈柊锛夛紝鍐欏叆澶囩敤 OTA 鍒嗗尯锛?5. 閲嶅惎鍚庣‘璁わ紱纭澶辫触浼氳嚜鍔ㄥ洖婊氥€?
### 鍛戒护琛屽崌绾?
```bash
python tools/signed_ota.py <璁惧IP> ota/OnePrint-0.4.17.espota
```

- 璁惧鍚敤浜?LAN token 鏃惰拷鍔?`--token <token>`锛?- 鑴氭湰鍙?POST 涓€娆★紝涓嶄細鑷姩閲嶈瘯锛?- 鍗囩骇鍚庤澶囦細鍒囨崲 OTA 鍒嗗尯骞堕噸鍚紝纭鎴愬姛鍚庣増鏈彉涓?`0.4.17`銆?
> OTA 瑕佹眰鍖呯増鏈?*涓ユ牸澶т簬**褰撳墠鐗堟湰銆傚綋鍓?`0.3.152` 鍙洿鎺ュ崌 `0.4.17`锛涘悓鐗堟湰涓嶈兘閲嶅瀹夎銆?
---

## 7. 鏁呴殰鎺掓煡

### 鎵句笉鍒?COM 鍙?
- 纭鐢ㄧ殑鏄澘瀛愮殑 **UART** USB-C锛屼笉鏄?USB/OTG锛?- 瀹夎 CH343 椹卞姩锛屾崲鏁版嵁绾匡紱
- 璁惧绠＄悊鍣ㄧ湅鏄惁鏈?`USB-Enhanced-SERIAL CH343`銆?
### `Failed to connect` / 鍚屾澶辫触

- 鎸夌 1 鑺傝繘鍏ヤ笅杞芥ā寮忥紙BOOT + RST锛夛紱
- 闄嶄綆娉㈢壒鐜囷細`-b 115200`锛?- 纭 COM 鍙锋纭紝涓插彛娌℃湁琚叾浠栫▼搴忓崰鐢紙鍏抽棴涓插彛鍔╂墜/鐩戣鍣級銆?
### 鍒峰畬鍚姩涓嶄簡 / 鍙嶅閲嶅惎

- 鐢?**full** 鏁寸墖閲嶅埛锛?- 蹇呰鏃跺厛 `erase-flash` 鍐嶅埛 full锛?- 娉ㄦ剰 full 浼氭竻 NVS锛屽埛瀹岃閲嶆柊閰嶇綉銆?
### OTA 澶辫触

- 鐗堟湰蹇呴』鏇存柊锛坄0.4.17` > 褰撳墠鐗堟湰锛夛紱
- `.espota` 蹇呴』鐢卞搴旂閽ョ鍚嶏紝璁惧鍏挜涓嶅尮閰嶄細琚嫆缁濓紱
- 璁惧闇€鑱旂綉涓?OTA 鎺堟潈宸查€氳繃锛?- 鐪?`/update/status` 鐨勮繑鍥炵爜涓庡師鍥犮€?
### 鍒锋満鍚?USB/IP 鎴栨壂鎻忓紓甯?
- 纭鐢ㄧ殑鏄湰鍙戝竷鍖呯殑鍥轰欢锛?- 鏈湴缃戦〉鎵弿搴斿彲鐢紱Windows 鍘傚晢 WIA/TWAIN 缁?USB/IP 浠嶆湭楠岃瘉锛堣 README 鐨勫凡鐭ラ檺鍒讹級锛?- USB/IP 鏄槑鏂囷紝鍙湪鍙俊 LAN 浣跨敤鎴栧惎鐢?ACL銆?
---

## 8. 鍦板潃閫熸煡

| 鍖哄煙 | 鍦板潃 |
|---|---|
| bootloader | `0x0` |
| 鍒嗗尯琛?| `0x8000` |
| NVS | `0x9000`锛坒ull 浼氳鐩栵紝app/OTA 淇濈暀锛?|
| otadata | `0xf000` |
| app锛坥ta_0锛?| `0x20000` |

Flash 鍙傛暟鍥哄畾涓猴細

```
--flash-mode dio --flash-freq 80m --flash-size 16MB
```

---

## 9. 涓€鍙ヨ瘽鎬荤粨

- **绗竴娆?鏁戠爾**锛氬埛 `full` 鍒?`0x0`锛堜細娓呴厤缃紝鍒峰畬閲嶆柊閰嶇綉锛夛紱
- **涓插彛鍗囩骇**锛氬埛 `app` 鍒?`0x20000`锛堜繚鐣欓厤缃級锛?- **鏃ュ父鍗囩骇**锛氱敤 `espota` 璧扮綉椤垫垨 `signed_ota.py`锛堜繚鐣欓厤缃級銆?
