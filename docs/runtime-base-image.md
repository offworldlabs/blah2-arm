# Runtime base image

The blah2 image's runtime stage (`Dockerfile`, stage 3) is pinned to
`debian:bookworm-20261123-slim`, by tag and digest, and the build fails if its glibc is not
`2.36-9+deb12u14`. This page says why, and how to move the pin.

## Why it is pinned

On 2026-12-18 Debian rebuilt `debian:bookworm-slim` with glibc `2.36-9+deb12u15`. Every blah2
image built on that base loses about 90% of the RSPduo's samples:

- blah2 processes 0.195 CPIs a second instead of 2.0, with `duty_cycle` near 9.7% and the CPU
  idle;
- the SDRplay service on the host logs `libusbDriverCallback: Error: USB buffer overflow`
  hundreds of times a minute, with stream gaps. The lines only appear while blah2 has the SDK's
  debug level above Error.

The SDRplay client library (`libsdrplay_api.so`, mounted from the host) runs inside the
container, on the container's glibc, and takes the samples from the host's `sdrplay_apiService`
over shared memory. The host on the nodes tested runs Raspberry Pi OS glibc
`2.36-9+rpt2+deb12u14`. Which change in deb12u15 breaks the handoff is not yet known.

**Evidence (owl-ded9, 2026-12-30, 503 MHz, every run started from a fresh
`systemctl restart sdrplay.service`):**

| Image | Code | Runtime glibc | CPIs per second |
|---|---|---|---|
| GHCR v0.9.0 | v0.9.0 | deb12u14 | 2.000 (5 of 5 runs) |
| v0.9.0 rebuilt on 2026-12-30 | v0.9.0, unchanged | deb12u15 | 0.195 (2 of 2) |
| main and each commit of PR #88, built 2026-12-30 | main | deb12u15 | 0.195 (8 of 8) |
| a 2026-12-30 binary on a deb12u14 base | main | deb12u14 | 2.000 (2 of 2) |
| a 2026-12-09 binary on a deb12u15 base | 2026-12-09 batch | deb12u15 | 0.195 (2 of 2) |

The last two rows swap only the base layer, so the base decides it, not the binary.

On a Linux desktop node the SDRplay service runs from this image too, so it always has the
client's glibc. retina-spectrum is a client of the same service, so its image has to stay on the
same pin.

## Moving the pin

Do not move it to a newer bookworm-slim just to pick up security fixes. Check first:

1. Build the image on the new base (change the `FROM` line and the `grep` in the glibc check).
2. Run it on an RSPduo node, from a fresh `systemctl restart sdrplay.service`, for a few
   minutes.
3. Read `/api/timing`: `nCpi` must rise at 2 a second (at `cpi: 0.5`) and `duty_cycle` must
   not collapse. Check the host journal for `USB buffer overflow`.

Dated tags and their digests are listed by Docker Hub
(`https://hub.docker.com/v2/repositories/library/debian/tags?name=bookworm-`). The digest is
the multi-arch index, so the same pin serves arm64 and amd64 builds.

**Check an existing image's glibc:**

```
docker run --rm --entrypoint sh <image> -c '/lib/$(uname -m)-linux-gnu/libc.so.6 | head -1'
```
