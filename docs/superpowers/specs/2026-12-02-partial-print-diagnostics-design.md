# Partial-print diagnostic design (2026-12-02)

The previous crash was a pthread stack overflow. The most recent physical image job was recorded as aborted after 36,099,633 document bytes, zero completed pages; no contemporaneous serial log exists. Do not infer root cause from bytes alone.

Keep the print data path and printer drivers unchanged. Record a compact per-job diagnostic in the existing recent-job ring and expose it in `/api/state`: raster decode result, last processed row/total, printer output bytes, remaining fixed-length HTTP body bytes, socket error class/errno, and driver finalization status. No document content, IP address, SSID, or credentials. An aborted job should show whether it stopped reading, decoding, writing to the printer, or closing the driver. A premature socket EOF must not be reported as a clean document end. The state remains available after browser disconnect without opening COM6.

Exercise a valid one-page job, an intentionally truncated one-page upload, and an injected backend write failure against the host server using the generic PCL-XL driver; assert that the truncated input reports a read failure and partial row count, while the injected backend failure reports a write error. Build both ESP32-S3 and QEMU targets. Do not flash, reboot, or print without new authorization; report simulation limits explicitly.

After the authorized firmware flash, the user reported a complete physical print of the original image. This validates that one observed print, not every possible image or AirPrint workload.
