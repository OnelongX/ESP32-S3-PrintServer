# CAPT virtual-printer simulator

`host/capt_sim` is a host-side CAPT virtual printer. It drives the production
`canon_capt.c` through the same bounded public-callback transport as
`host/capt_host`, runs one job, and writes the CAPT byte stream.

It is useful when no physical LBP printer is available. It is **synthetic**:
there is no electrical USB, no CAPT ASIC timing and no physical paper.

## Build

```sh
make -C host capt_sim
```

The unsanitized MinGW build used on this workstation:

```sh
make -C host capt_sim CC=x86_64-w64-mingw32-gcc \
  CFLAGS='-O2 -g -Wall -Wextra -Wno-unused-parameter -ffp-contract=off'
```

## Run

```text
capt_sim <variant 0..3> <paper 0=A4 1=Letter> <pages 1..2> <output.capt>
```

Variants:

| number | driver |
|---:|---|
| 0 | `canon-capt` (LBP2900) |
| 1 | `canon-capt-lbp3000` |
| 2 | `canon-capt-v3` (LBP3010) |
| 3 | `canon-capt-lbp6000` |

Example:

```sh
host/capt_sim 1 0 2 out/capt-sim-lbp3000.capt
```

The last stdout line is JSON:

```json
{"variant":1,"paper":"a4","pages":2,"bytes":68424,
 "fnv1a":"9240fc7277cce727","checks":... ,"failures":0}
```

## Verification

`tools/test_capt_sim.py` runs all four variants on A4 and Letter, checks the
pinned byte/FNV baselines, parses every CAPT packet, and verifies a two-page
LBP3000 stream contains two page ends and two FIRE commands:

```sh
python3 tools/test_capt_sim.py
```

The simulator does not replace the QEMU CAPT peer
(`src/qemu_capt_peer.h`) or the independent Hi-SCoA decoder
(`tools/lbp3000_raster_verify.py`). Those are needed for firmware-level and
pixel-level checks. The simulator proves that the production encoder, command
framing, page counters and fault-free public callback path agree with the
existing host baselines.

## Limits

- Same host transport boundaries as `capt_host`; not a real USB device.
- The two-page stream is parsed for control/page milestones, not decoded to
  pixels by this tool.
- Hi-SCoA pixel decoding still requires the independent decoder and the
  LBP3000 QEMU fixture.
- No actual CAPT printer has been used for acceptance.
- The full `capt_host` fixture now runs on the MinGW host build: **1940 checks,
  0 failures**. The host build compiles with `CAPT_POLL_SLEEP_MS=0` so synthetic
  counter-stall tests do not spend wall time in the driver's 100 ms poll; the
  device build keeps the real default. A zero-read guard also bounds a stalled
  synthetic read instead of hanging the fixture.
