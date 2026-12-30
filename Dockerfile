FROM debian:bookworm as blah2_env
LABEL maintainer="Jehan <jehan.azad@gmail.com>"
LABEL org.opencontainers.image.source https://github.com/30hours/blah2

WORKDIR /opt/blah2
ADD lib lib

# Install base dependencies (note: libfftw3-dev removed - building from source with NEON)
RUN apt-get update && apt-get install -y \
    g++ \
    make \
    cmake \
    ninja-build \
    git \
    curl \
    zip \
    unzip \
    doxygen \
    graphviz \
    expect \
    pkg-config \
    gfortran \
    libhackrf-dev \
    libusb-dev \
    libusb-1.0.0-dev \
    libiio-dev \
    python3-pip \
    python3-mako \
    python3-numpy \
    libboost-all-dev \
    && apt-get autoremove -y \
    && apt-get clean -y \
    && rm -rf /var/lib/apt/lists/*

# Build FFTW from source with ARM NEON optimizations (2-4x faster FFTs)
# Building both double and single precision for flexibility
# Uses generic ARMv8+SIMD target for portability across all 64-bit Pi models (3/4/5)
RUN cd /tmp \
    && curl -L http://www.fftw.org/fftw-3.3.10.tar.gz -o fftw-3.3.10.tar.gz \
    && tar xzf fftw-3.3.10.tar.gz \
    && cd fftw-3.3.10 \
    # Build double-precision with NEON (what blah2 uses)
    && ./configure --enable-shared --enable-threads --enable-neon --prefix=/usr/local \
        CFLAGS="-O3 -march=armv8-a+simd" \
    && make -j$(nproc) \
    && make install \
    # Build single-precision with NEON (for safety/future use)
    && make clean \
    && ./configure --enable-shared --enable-threads --enable-neon --enable-single --prefix=/usr/local \
        CFLAGS="-O3 -march=armv8-a+simd" \
    && make -j$(nproc) \
    && make install \
    && ldconfig \
    && cd /tmp \
    && rm -rf fftw-3.3.10*

# install dependencies from vcpkg
ENV VCPKG_ROOT=/opt/vcpkg
ENV CC=/usr/bin/gcc
ENV CXX=/usr/bin/g++
RUN export PATH="/opt/vcpkg:${PATH}" \
    && git clone --branch 2026.06.24 https://github.com/microsoft/vcpkg /opt/vcpkg \
    && if [ "$(uname -m)" = "aarch64" ]; then export VCPKG_FORCE_SYSTEM_BINARIES=1; fi \
    && /opt/vcpkg/bootstrap-vcpkg.sh -disableMetrics \
    && cd /opt/blah2/lib && vcpkg integrate install \
    && vcpkg install --clean-after-build

# install SDRplay API
USER root

RUN export ARCH=$(uname -m) \
    && if [ "$ARCH" = "x86_64" ]; then \
         ARCH="amd64"; \
    elif [ "$ARCH" = "aarch64" ]; then \
         ARCH="arm64"; \
    fi \
    && export MAJVER="3.15" \
    && export MINVER="2" \
    && export VER=${MAJVER}.${MINVER} \
    && cd /opt/blah2/lib/sdrplay-${VER} \
    && chmod +x SDRplay_RSP_API-Linux-${VER}.run \
    && ./SDRplay_RSP_API-Linux-${VER}.run --noexec --target /opt/blah2/lib/sdrplay-${VER}/extract \


    # Then manually copy the files to the target location
    && cp -r /opt/blah2/lib/sdrplay-${VER}/extract/* /opt/blah2/lib/sdrplay-${VER}/ \

    && cp ${ARCH}/libsdrplay_api.so.${MAJVER} /usr/local/lib/libsdrplay_api.so.${MAJVER} \
    && cp inc/* /usr/local/include \
    && chmod 644 /usr/local/lib/libsdrplay_api.so.${MAJVER} 


FROM blah2_env as blah2
LABEL maintainer="Jehan <jehan.azad@gmail.com>"

WORKDIR /opt/blah2

ADD src src
ADD test test
ADD script script
ADD CMakeLists.txt CMakePresets.json Doxyfile ./

# Updated build step to use the correct binary location
RUN set -ex \
    && mkdir -p build \
    && cd build \
    && cmake -S .. --preset prod-release \
        -DCMAKE_PREFIX_PATH=$(echo /opt/blah2/lib/vcpkg_installed/*/share) \
    && cd prod-release \
    && make \
    && echo "==== Binary location: ====" \
    && ls -l /opt/blah2/bin/blah2 \
    && mkdir -p /blah2/bin \
    && cp -v /opt/blah2/bin/blah2 /blah2/bin/ \
    && chmod +x /blah2/bin/blah2

# Run the unit tests here, in the build stage, because this is the only image
# that has them: the runtime stage deliberately ships the binary alone. The
# workflow used to run them against the runtime image, where the directory does
# not exist, and swallowed that with `exit 0`, so no test had ever actually
# executed in CI.
#
# set -e means a failing test fails the build. The emptiness checks mean a
# missing or empty test directory fails the build too, rather than passing
# silently the way the old step did.
RUN set -eu; \
    cd /opt/blah2/bin/test/unit; \
    if [ -z "$(ls -A .)" ]; then echo "FAIL: no unit tests were built"; exit 1; fi; \
    export BLAH2_FFT_CACHE=/tmp/blah2-fft-length.cache; \
    count=0; \
    for t in *; do \
      if [ -f "$t" ] && [ -x "$t" ]; then \
        echo "==== $t ===="; \
        ./"$t"; \
        count=$((count+1)); \
      fi; \
    done; \
    if [ "$count" -eq 0 ]; then echo "FAIL: no executable unit tests found"; exit 1; fi; \
    echo "==== $count unit test binaries passed ===="

WORKDIR /blah2/bin

# =============================================================================
# Stage 3: Runtime (DEFAULT - this is what gets deployed)
# Minimal image with only the binary and runtime libraries
# For full build environment: docker build --target blah2 -t blah2:dev .
# =============================================================================
# Pinned, tag and digest: glibc 2.36-9+deb12u15 (bookworm-slim from 2026-12-18 on) makes the
# SDRplay client lose ~90% of the RSPduo's samples. Move the pin only after checking the
# newer base on an RSPduo node; see docs/runtime-base-image.md.
FROM debian:bookworm-20261123-slim@sha256:e67eeead736ff7bbe258ef088bff683635c561b1fcfefad0806c1df4ab49ce0e as runtime
LABEL maintainer="Jehan <jehan.azad@gmail.com>"
LABEL org.opencontainers.image.source https://github.com/30hours/blah2

# Install only runtime dependencies (no dev packages, no compilers)
# Note: libfftw3-double3 removed - using NEON-optimized build from source
RUN apt-get update && apt-get install -y --no-install-recommends \
    libgfortran5 \
    procps \
    && apt-get clean \
    && rm -rf /var/lib/apt/lists/*

# Fail the build if anything above moved glibc off the pinned release (an apt dependency could).
RUN /lib/$(uname -m)-linux-gnu/libc.so.6 | head -1 | grep -q "2.36-9+deb12u14" \
    || { echo "runtime glibc is not 2.36-9+deb12u14: see docs/runtime-base-image.md"; exit 1; }

# Copy NEON-optimized FFTW libraries from build stage
COPY --from=blah2_env /usr/local/lib/libfftw3.so* /usr/local/lib/
COPY --from=blah2_env /usr/local/lib/libfftw3f.so* /usr/local/lib/
COPY --from=blah2_env /usr/local/lib/libfftw3_threads.so* /usr/local/lib/
COPY --from=blah2_env /usr/local/lib/libfftw3f_threads.so* /usr/local/lib/

# Copy OpenBLAS libraries from vcpkg build stage
COPY --from=blah2_env /opt/blah2/lib/vcpkg_installed/*/lib/libopenblas* /usr/local/lib/

RUN ldconfig

# Copy the compiled binary from build stage
COPY --from=blah2 /blah2/bin/blah2 /opt/blah2/bin/blah2
COPY --from=blah2 /opt/blah2/bin/blah2_replay /opt/blah2/bin/blah2_replay

# Copy SDRplay restart script (requires pid:host at runtime)
COPY sdrplay-restart.sh /opt/blah2/sdrplay-restart.sh
RUN chmod +x /opt/blah2/sdrplay-restart.sh

WORKDIR /opt/blah2/bin
