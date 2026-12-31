# 32-bit toolchain for the irrigation farm simulator, see bin/irrigation-sim.sh
FROM i386/debian:trixie-slim

ENV DEBIAN_FRONTEND=noninteractive PIP_BREAK_SYSTEM_PACKAGES=1

# hadolint ignore=DL3008
RUN echo 'Acquire::Retries "5";' > /etc/apt/apt.conf.d/80retries && apt-get update && apt-get install --no-install-recommends -y \
        g++ git ca-certificates pkg-config python3 python3-pip python3-pytest python3-pytest-xdist \
        libgpiod-dev libyaml-cpp-dev libjsoncpp-dev libbluetooth-dev libi2c-dev libuv1-dev \
        libusb-1.0-0-dev libssl-dev libx11-dev libinput-dev libxkbcommon-x11-dev libsdl2-dev \
    && apt-get clean && rm -rf /var/lib/apt/lists/* \
    && pip install --no-cache-dir --break-system-packages platformio==6.1.19

WORKDIR /work
