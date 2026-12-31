# blah2

This is fork of blah2, modified to run on a Raspberry Pi 5 with an RSPDuo.

The default dockerfile has been optimized to build faster by only installing the RSPDuo dependencies. If you would like to use another SDR, rename the following files to remove the .all:

blah2-arm/CMakeLists.all.txt
blah2-arm/Dockerfile.all
blah2-arm/src/capture/Capture.all.h
blah2-arm/src/capture/Capture.all.cpp


A real-time radar which can support various SDR platforms. See a live instance at [http://radar4.30hours.dev](http://radar4.30hours.dev).

![blah2 example display](./example.png "blah2")

## Features

- 2 channel processing for a reference and surveillance signal.
- Designed to be used with external RF source (for passive radar or active radar).
- Outputs delay-Doppler maps to a web front-end.
- Record raw IQ data by pressing spacebar on the web front-end.
- Saves delay-Doppler maps in a JSON array.

## SDR Support

- [SDRplay RSPDuo](https://www.sdrplay.com/rspduo/).
- [USRP](https://www.ettus.com/products/) (only tested on the B210).
- 2x [HackRF](https://greatscottgadgets.com/hackrf/) with clock synchronisation and hardware trigger.
- 2x [RTL-SDR](https://www.rtl-sdr.com/) with clock synchronisation.
- [KrakenSDR](https://www.krakenrf.com/) with 2x channels only.

## Services

The build environment consists of a docker-compose.yml file running the following services;

- The radar processor responsible for IQ capture and processing.
- The API middleware responsible for reading TCP ports for delay-Doppler map data, and exposing this on a REST API.
- The web front-end displaying processed radar data.

## Desktop nodes

The images are built for linux/amd64 and linux/arm64, so the stack also runs on a desktop machine.

- The blah2 runtime image carries the SDRplay API 3.15.2 library (`/usr/local/lib/libsdrplay_api.so.3.15`, linked as `.so.3`) and `/usr/local/bin/sdrplay_apiService` from `lib/sdrplay-3.15.2`, for its own architecture. On a Pi, a host library mounted over `.so.3` still takes precedence.
- `/opt/blah2/wait-for-rspduo.sh` returns as soon as a USB device with vendor 1df7 is present. Until then it logs `no RSPduo found on USB (vendor 1df7), waiting` once a minute. `USB_SYSFS_ROOT` overrides the sysfs root (default `/sys/bus/usb/devices`).
- The desktop compose in retina-node runs the service as an `sdrplay-api` container with `wait-for-rspduo.sh && exec sdrplay_apiService`.
- `BLAH2_API_HOST` is a comma-separated list of addresses the HTTP API listens on (default `::`). An address the host does not have is logged and skipped; any other listen error, or no address binding at all, stops the process. `BLAH2_INGEST_HOST` is the address the ingest servers listen on (default unset, all interfaces). The desktop compose sets `BLAH2_API_HOST=127.0.0.1` and `BLAH2_INGEST_HOST=127.0.0.1`, so the stack is reachable only from the computer itself. The Docker bridge address 172.17.0.1 is not used: on native Linux it is an address of the host that the network can route to, so the blah2_host `/api` proxy is not served on desktop.

## Network capture source

With `capture.device.type: "Network"`, blah2 takes its IQ over TCP from an IQ stream server instead of a USB radio. It sends the server the tuner settings from `capture.device` (the keys RspDuo reads, plus `fs` and `fc`), and reconnects by itself whenever the stream drops. The protocol is in [docs/iq-stream.md](docs/iq-stream.md).

| Setting | Environment (wins when set and non-empty) | Config | Default |
| --- | --- | --- | --- |
| Capture type | `BLAH2_CAPTURE_TYPE` | `capture.device.type` | `RspDuo` in config.yml |
| Server host | `BLAH2_CAPTURE_HOST` | `capture.device.host` | `127.0.0.1` |
| Server port | `BLAH2_CAPTURE_PORT` | `capture.device.port` | `30120` |

A Pi sets none of these and keeps capturing from the RSPduo. `wait-for-rspduo.sh` returns at once when `BLAH2_CAPTURE_TYPE=Network`.

On macOS, where a container cannot reach USB, blah2 runs in Docker Desktop with host networking and connects to the Mac's `127.0.0.1:30120`: either the RSPduo bridge in [bridge](bridge) or the synthetic stand-in in [tools/iq-standin](tools/iq-standin). The bridge also builds for Windows x64; see [bridge/README.md](bridge/README.md).

## Usage

Building the code using the following instructions; 

- Install docker and docker-compose on the host machine.

**Step 1: Update Your Raspberry Pi**

Run the following commands to ensure your Raspberry Pi is up-to-date:

`sudo apt update`

`sudo apt upgrade -y`

**Step 2: Install Required Packages**

Install dependencies required to add Docker’s repository:

`sudo apt install -y apt-transport-https ca-certificates curl software-properties-common gnupg`

**Step 3: Add Docker’s Official GPG Key**

Add Docker’s GPG key to ensure downloads are trusted:

`sudo install -m 0755 -d /etc/apt/keyrings
curl -fsSL https://download.docker.com/linux/debian/gpg | sudo gpg --dearmor -o /etc/apt/keyrings/docker.gpg
sudo chmod a+r /etc/apt/keyrings/docker.gpg`

**Step 4: Add Docker’s Repository**

Add Docker’s repository for ARM-based devices like Raspberry Pi:

`echo \
  "deb [arch="$(dpkg --print-architecture)" signed-by=/etc/apt/keyrings/docker.gpg] https://download.docker.com/linux/debian \
  "$(. /etc/os-release && echo "$VERSION_CODENAME")" stable" | \
  sudo tee /etc/apt/sources.list.d/docker.list > /dev/null`

**Step 5: Install Docker**

Update the package index and install Docker:

`sudo apt update`

`sudo apt install -y docker-ce docker-ce-cli containerd.io`

**Step 6: Verify Installation**

Check if Docker is installed correctly:

`docker --version`

**Step 7: Enable Docker to Start on Boot**

Enable Docker service to run at startup:

`sudo systemctl enable docker`

`sudo systemctl start docker`

**Step 8: (Optional) Run Docker Without sudo**

If you want to run Docker commands without sudo, add your user to the docker group:

`sudo usermod -aG docker $USER`

Log out and back in for the changes to take effect.

**Step 9: Test Docker**

Run a test Docker container to ensure everything works:

`docker run hello-world`

Check Docker-Compose:
`docker compose version`

- Install Graph Viz
```bash
sudo apt install graphviz
```

- Clone this repository to some directory.
- Install SDRplay API to run service on host.
- Edit the `config/config.yml` for desired processing parameters. [config/README.md](config/README.md) explains each one.
- Run the docker-compose command.

```bash
sudo git clone https://github.com/offworldlabs/blah2-arm /opt/blah2
cd /opt/blah2
sudo chown -R $USER .
sudo chmod a+x ./lib/sdrplay-3.15.2/SDRplay_RSP_API-Linux-3.15.2.run
sudo ./lib/sdrplay-3.15.2/SDRplay_RSP_API-Linux-3.15.2.run --tar -xvf -C ./lib/sdrplay-3.15.2
cd lib/sdrplay-3.15.2/ && sudo ./install_lib.sh && cd ../../
sudo docker network create blah2
sudo systemctl enable docker
sudo docker compose up -d --build
```

The radar processing output is available on [http://localhost:49152](http://localhost:49152).

## Documentation

- See `doxygen` pages hosted at [http://doc.30hours.dev/blah2](http://doc.30hours.dev/blah2).
- Each `process.*` setting in `config.yml` is described in `config/README.md`. Design notes for individual features are in `docs/`, for example `docs/iq-cache.md`.
- The API in `api/server.js` is described by `api/openapi.json`, an OpenAPI document generated from its routes by [swagger-autogen](https://swagger-autogen.github.io/docs/). After changing a route, regenerate it with `npm ci && npm run openapi` in `api/` and commit the result; CI (`.github/workflows/api.yml`) fails while the committed copy is stale. Summaries, descriptions and schemas can be added per route with `#swagger` comments in `server.js`.

## Future Work

- Tracking is deliberately out of scope here. blah2's built-in tracker was
  removed because tracking is done downstream by the retina-tracker sidecar,
  which is fed detections rather than tracks.
- Support for the HackRF/RTL-SDR using a front-end mixer, to sample 2 RF channels in 1 stream.
- Support for the Kraken SDR with all 5 channels.
- Add [SoapySDR](https://github.com/pothosware/SoapySDR) support for the [C++ API](https://github.com/pothosware/SoapySDR/wiki/Cpp_API_Example) to include a wide range of SDR platforms.

## FAQ

- If the SDRplay RSPduo does not capture data, run the watchdog on the host: `sudo ./script/blah2_rspduo_restart.bash`. It acts only when the map data is stale. It restarts the stack and the API service, and from its second recovery in a row it also resets the RSPduo on USB. On owl-os nodes cron runs it every 5 minutes. This file mirrors owl-os's copy, so change it there first: see owl-os `docs/rspduo-watchdog.md`.

## Contributing

Pull requests are welcome - especially for adding support for a new SDR. 

- Currently have an issue where the USRP B210 is timing out after 5-10 mins and crashes the code. Convinced it's an issue with my usage of the API - contact me for more info.

## Links

- Join the [Discord](https://discord.gg/ewNQbeK5Zn) chat for sharing results and support.

- Watch a [Youtube video](https://www.youtube.com/watch?v=FF2n28qoTQM) showing the hardware and software setup.

## License

Copyright (C) 2026 Offworld Labs

This program is free software: you can redistribute it and/or modify it
under the terms of the GNU Affero General Public License as published by
the Free Software Foundation, either version 3 of the License, or (at your
option) any later version.

This program is distributed in the hope that it will be useful, but
WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU Affero
General Public License for more details.

The full licence text is in [LICENSE](LICENSE).

### Third-party code

Parts of this repository are derived from software released under the MIT
License. Those parts remain available under the MIT License, and their
copyright and permission notices are reproduced in [LICENSE-MIT](LICENSE-MIT),
as that licence requires. The combined work is distributed under the
GNU Affero General Public License, version 3 or later.
