# USB/IP / AirUSB attach harness

`tools/usbip_airusb_harness.py` is a standalone, black-box compatibility check
for the standard USB/IP server used by OnePrint and by
[AirUSB](https://github.com/M-Abozaid/airusb). It speaks the wire protocol
directly, so it does not need `usbip-win2`, `zeroconf`, or any other Python
package.

The default run performs only control transfers and does not print. Optional
`--pjl-probe` sends a harmless PJL INFO ID over bulk; the experimental
`--pcl-test` can print one page and is separately guarded for that reason.

## Live check

```sh
python tools/usbip_airusb_harness.py --host 192.168.3.151 \
        --expect-vid 04f9 --expect-pid 0271
```

For firmware using the virtual-printer proxy (`0.3.104+`), add `--proxy`. It
checks that IMPORT advertises no interface records and that the configuration
Windows receives has exactly one printer-class interface:

```sh
python tools/usbip_airusb_harness.py --host 192.168.3.151 \
        --expect-vid 04f9 --expect-pid 0271 --proxy
```

Omit `--host` to discover the bridge over mDNS. Discover only:

```sh
python tools/usbip_airusb_harness.py --discover
```

This finds both AirUSB `_usbip._tcp` and OnePrint
`_oneprint-usbip._tcp` services. Auto-connect prefers the standard AirUSB
`_usbip._tcp` advertisement. Discovered names are display data only; the TCP
address comes from the mDNS A record.

Repeat attach/detach cycles (1–5) with one final local-recovery check:

```sh
python tools/usbip_airusb_harness.py --host 192.168.3.151 --repeat 2
```

Typical output:

```text
PASS  192.168.3.151:3240  busid=1-1  04f9:0271  interfaces=0
      config 1, 1 interface(s), 2 endpoint(s)
      proxy layout: printer-only, no physical handoff
      recovered: usbip=ready printer=connected
```

Checks, in order:

1. `OP_REQ_DEVLIST` sees a device with the expected bus ID (`1-1`).
2. `OP_REQ_IMPORT` returns status 0 and the device/interface records, on a
   fresh TCP connection.
3. USB control `GET_DESCRIPTOR(DEVICE)` returns a valid descriptor whose
   VID/PID match the imported record.
4. `GET_DESCRIPTOR(CONFIGURATION)` returns a bounded, well-formed descriptor
   with interfaces/endpoints.
5. `GET_CONFIGURATION` and `GET_STATUS` complete.
6. With `--pjl-probe`, a known-harmless `@PJL INFO ID` is sent on the Printer-
   Class bulk OUT endpoint and the bulk IN endpoint is read with a short 1 s
   timeout. This physical-backchannel check applies to raw-export firmware,
   not to the virtual-printer proxy. In proxy mode the bulk stream is routed to
   the local 9100 queue, so `--pjl-probe` and `--pcl-test` are not used; use
   `--proxy` to validate the printer-only descriptor layout instead.
7. Bulk endpoints are chosen from the alt-0 Printer-Class interface (class
   07/subclass 01), not simply the first endpoint in the configuration. This
   avoids sending PJL/PCL data to a scanner/vendor interface on a Canon-ordered
   composite device.
8. After the harness closes the session, `GET /api/state` must show USB/IP
   `ready` **and** the local printer `connected`. `--no-http` skips this check.

Important: USB/IP `DEVLIST` is a one-shot connection. `IMPORT` must use a new
TCP connection; the harness does that.

Options:

```text
--discover             only list mDNS USB/IP services
--discover-timeout N   mDNS window (default 2.5 s)
--repeat N             attach/detach cycles, 1..5 (default 1)
--json                 machine-readable result
--no-http              skip the local-recovery check
--proxy                assert the virtual-printer proxy layout (printer-only)
--pjl-probe            send a harmless PJL INFO ID bulk OUT/IN probe
--pcl-test             experimental bulk PCL page; requires --allow-print,
                       an explicit --host and --expect-vid/--expect-pid;
                       prints one page and is rejected with --repeat > 1
--allow-print          confirm the experimental PCL page consumes paper
--pcl-drain N          seconds to keep the session open after the page (default 8)
--recovery-wait N      seconds to wait for /api/state (default 35; the
                       USB/IP cleanup/handback can take the 30 s idle window)
--timeout N            socket timeout (default 8)
--port N               default 3240
```

Exit codes: `0` pass/discovery, `1` protocol/expectation/transport failure,
`2` argparse usage error (for example `--pcl-test` without `--allow-print`).
`--discover` with no services exits 0; host mode with no discovered service
exits 1.

## Offline tests

The fake server exercises the exact request/response framing without hardware:

```sh
cd tools
python -m unittest -v test_usbip_airusb_harness
```

It covers DEVLIST, fresh-connection IMPORT, descriptor parsing, control setup,
a successful end-to-end run, an import-error path, two repeat cycles, mDNS
PTR/SRV/TXT/A parsing for both service names and AirUSB preference, service
filtering, Printer-Class endpoint selection on scanner-first Canon ordering,
raw URB direction/endpoint/length checks, PJL reply and timeout, and PCL guard
behaviour. The fake PCL test uses `pcl_drain_s=0`, so the suite no longer sleeps
8 seconds.

## Limits

- This proves discovery, import, descriptor/control traffic and local handback.
  It does not install a Windows driver, print a page, or scan a document.
- **A harness PASS does not prove Windows enumeration.** Live `usbip-win2`
  attach reported port 1 but created no `USB\VID_04F9` child device and no
  printer queue; that remains an open server/client issue, not a harness PASS.
- Actual Windows printing/scanning through `usbip-win2` or the AirUSB app still
  needs a client-side test with the vendor driver. `tools/oneprint_usbip.py`
  also treats `attach` return code 0 as success; verify `usbip port` and the
  Device Manager entry separately.
- mDNS discovery is unauthenticated. The harness rejects loopback/multicast
  addresses, wrong ports, wrong `v`/`busid` TXT values and sanitizes displayed
  names, but it cannot authenticate a spoofed LAN advertisement.
- The OnePrint USB/IP server may skip an auxiliary interface when the ESP32-S3
  HCD runs out of channels. The harness reports the interface count from the
  import record and the configuration descriptor; it does not require every
  interface to be server-claimed.
- `--pcl-test` is intentionally guarded by `--allow-print` and is **not yet a
  passing acceptance test**. On the real Brother MFC-7470D the 162-byte job
  was accepted, but the printer disappeared after the session and recovered
  only after an ESP32-S3 hard reset. Do not use this option as evidence of a
  working USB/IP print path.
- The mDNS advertisement for AirUSB is `_usbip._tcp` on port 3240 with
  `model=OnePrint`; `_oneprint-usbip._tcp` remains for OnePrint clients.
- Live after the endpoint-selection fix: two attach/control cycles passed,
  `PJL INFO ID` returned 50 bytes (`responded=true`), and recovery reached
  `usbip=ready printer=connected`. Windows enumeration/printing remains
  unverified and the PCL page still caused a printer disconnect.
