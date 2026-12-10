# Web scan and print dialog fix 鈥?2026-12-09

## Web scan: `cannot start the scan thread`

Observed state after a web scan attempt:

```text
state=failed  phase=acquire  clean=true
error="cannot start the scan thread"
lines=0  bytes=0
```

The request had reached `start_scan`, but `pthread_create()` for the per-scan
thread failed with EAGAIN after Wi-Fi, USB/IP, cloud and HTTP activity. The
failure path set the scan to failed and released its buffer; the UI then showed
"涓婃鎵弿澶辫触锛堣幏鍙栬澶囷級".

### Fix

`components/scanner/scan_service.c` now creates one persistent scan worker at
`scan_service_init`, while boot-time internal RAM is still contiguous. The
worker waits on the existing condition variable and runs `scan_run()` for each
job. `start_scan` signals it instead of creating a thread per scan. A failed
worker creation still returns the same 500 error, but the normal path no longer
depends on fragmented heap/task availability.

This also avoids the resource pressure that could affect the web HTTP
connections on a scanner attempt.

### Real-device check

Browser started a 150 dpi A4 web scan and then canceled it:

```text
before:  state=idle
during:  state=scanning, phase=brother_read, id=f3ce5dd8-1
after:   state=canceled, error=canceled
```

The scan did reach the scanner phase; no image was retained or inspected, and
no `cannot start the scan thread` failure occurred.

A later full A4/150 dpi browser scan reached:

```text
state=done, 1754/1754 lines, 277,295 bytes, 15.4 s
UI: "扫描完成" and "扫描件已保存到本地文件"
```

### Logs

The serial log contained:

```text
E (7910) pthread: Failed to create task!
E (8055) pthread: Failed to create task!
E (15781) pthread: Failed to create task!
```

The 16 KiB per-connection HTTP stack (and the old per-scan pthread) exhausted
internal RAM/task capacity once the browser held several connections. The
0.3.71 build keeps one scan worker, gives web connections a 10 KiB stack while
IPP keeps 16 KiB, restores `MAX_CONNECTIONS` to 8, and retries transient
`/scan/last.jpg` reads in `follow()`. The UI no longer depends on a successful
`/api/state` poll while the scanner is running.

The full scan above completed and saved even while some browser polling
requests were still reset; those transient resets are no longer treated as a
failed scan.

## Web print: viewer print button

The viewer's print button called `onclose()` before `openPrint(file)`. In the
real browser this unmounted the viewer and could leave no print dialog; the
tile print button worked and sent IPP successfully.

### Fix

`web/src/components/Viewer.svelte` now opens the print dialog first, then closes
the viewer:

```ts
openPrint(file);
onclose();
```

Real-browser check after the fix:

```text
viewer: "device-test.png 鈥?鎵撳嵃"
after print click: modal count 1
has print dialog: true
target: default OnePrint 路 Brother MFC-7470D
```

The dialog's Cancel button was used; no test print was submitted by this check.

## HTTP connection budget

`components/airprint/airprint.c` `MAX_CONNECTIONS` was raised from 8 to 12.
A browser page holds an event/poll connection plus asset/API requests; with 8
the server intermittently reset `/api/state` and scan/print setup requests.
This is a bounded increase, not a general connection-limit removal.

## Build and deployment

```text
Device: 0.3.71-scan-web
Server stable: 0.3.71-scan-web
Package: bacdde8c...espota, 2,216,172 bytes
```

Public stable and package HEAD were verified. The earlier cloud link and
device enrollment remain in place.

