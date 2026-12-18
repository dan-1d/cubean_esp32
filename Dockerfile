# syntax=docker/dockerfile:1

# Docker build environment for the Cubean ESP32 roaster controller.
#
# Layout (stages are ordered so a plain `docker build .` without --target
# produces the build image, i.e. the last stage):
#   stage "flash" : esptool + serial monitor only (~200 MB, python:3.14-slim).
#                   Independent of the toolchain; used by the `flash` compose
#                   service in the engine that owns the USB device.
#   stage "dev"   : ESP-IDF core toolchain, taken from Espressif's official
#                   image (Ubuntu based, toolchains + Python env + ccache
#                   preinstalled), plus the few host-side tools we want and a
#                   non-root user that matches the host UID/GID. The base layers
#                   are expensive and are only re-created when IDF_VERSION
#                   changes; rebuilding "dev" reuses them.
#
# Build the environment:   make image
# Open a shell:            make shell
# Build the firmware:      make build-roastersim
#
# The version defaults below are mirrored in .env (read by `docker compose` and
# the Makefile); the ARGs here only apply to builds that bypass compose, e.g.
# `docker build .`. Bump .env and these defaults together.

ARG IDF_VERSION=v6.1.1

# ---- flasher: esptool + serial monitor only (runs in the device engine) -----
# Flashing and monitoring do not need the toolchain: `idf.py build` already
# produced build/flash_args, and the ESP32-S3's USB-serial/JTAG port is just a
# serial port to esptool. This independent stage never builds the ESP-IDF
# stages below, so it costs ~200 MB (python:3.14-slim + a few wheels) instead of
# ~9 GB in the engine that owns the USB device. The versions are pinned to the
# ones inside espressif/idf:${IDF_VERSION} (esptool 5.6.0, esp-idf-monitor
# 1.10.0 for v6.1.1); bump them together with IDF_VERSION (see .env).
# The base is digest-pinned for reproducible flash/monitor behaviour; bump the
# digest (and the tag) to pick up python security updates.
FROM python:3.14-slim@sha256:03d49e06b761277805c529646a538515c22d7b1e2240fc62b704b0e027a2ae2e AS flash

ARG ESPTOOL_VERSION=5.6.0
ARG ESP_IDF_MONITOR_VERSION=1.10.0

# Cache the wheels across rebuilds; they change only when a version is bumped.
RUN --mount=type=cache,target=/root/.cache/pip,sharing=locked \
    pip install \
      "esptool==${ESPTOOL_VERSION}" \
      "esp-idf-monitor==${ESP_IDF_MONITOR_VERSION}"

WORKDIR /project
CMD ["/bin/bash"]

# ---- build environment: ESP-IDF toolchain from Espressif's official image ---
FROM espressif/idf:${IDF_VERSION} AS dev

# Re-declare the global ARG to use it in the label below.
ARG IDF_VERSION

LABEL org.opencontainers.image.title="cubean-esp32-idf" \
      org.opencontainers.image.description="Cubean ESP32-S3 roaster firmware build environment (ESP-IDF)" \
      org.opencontainers.image.source="https://github.com/dan-1d/cubean_esp32" \
      org.opencontainers.image.version="${IDF_VERSION}"

# Extra, host-facing tooling only (formatting, linting, json/serial
# inspection). clang-tools is required: `idf.py clang-check` uses pyclang, which
# calls run-clang-tidy from that package. Set --build-arg
# INSTALL_DEV_EXTRAS=0 for a leaner image.
ARG INSTALL_DEV_EXTRAS=1
RUN --mount=type=cache,target=/var/cache/apt,sharing=locked \
    --mount=type=cache,target=/var/lib/apt,sharing=locked \
    if [ "$INSTALL_DEV_EXTRAS" = "1" ]; then \
      apt-get update \
      && apt-get install -y --no-install-recommends --no-upgrade \
           clang-format \
           clang-tidy \
           clang-tools \
           jq \
           less \
           vim-tiny \
           usbutils ; \
    fi

# Declared here, immediately before the user is created, so a different host
# UID/GID cannot invalidate the (expensive) apt layer above: BuildKit records
# in-scope ARGs in each layer's environment.
ARG USER_UID=1000
ARG USER_GID=1000

# Non-root user matching the host, member of dialout so /dev/ttyACM0 is usable.
# The base image already ships an "ubuntu" user with UID/GID 1000, so an
# existing account/group is renamed instead of blindly re-created.
# ccache dir is created here so the named volume inherits the right ownership.
# git safe.directory covers the bind-mounted project (IDF_PATH is already
# configured as safe by the base image).
RUN set -eux; \
    if getent group "${USER_GID}" >/dev/null; then \
      groupmod -n dev "$(getent group "${USER_GID}" | cut -d: -f1)"; \
    else \
      groupadd -g "${USER_GID}" dev; \
    fi; \
    if getent passwd "${USER_UID}" >/dev/null; then \
      usermod -l dev -g "${USER_GID}" -d /home/dev -m -s /bin/bash \
        "$(getent passwd "${USER_UID}" | cut -d: -f1)"; \
    else \
      useradd -m -u "${USER_UID}" -g "${USER_GID}" -s /bin/bash dev; \
    fi; \
    usermod -aG dialout dev; \
    install -d -o dev -g dev /home/dev/.ccache; \
    git config --system --add safe.directory /project

# Docker's image/volume layers can report unstable compiler mtimes, which makes
# ccache ("compiler_check = mtime", the upstream default) miss on every build.
# Hashing the compiler's content instead keeps hits reproducible: a clean
# rebuild of an unchanged tree then hits the cache ~99% of the time.
# CCACHE_MAXSIZE caps the named volume that persists across containers.
ENV CCACHE_DIR=/home/dev/.ccache \
    CCACHE_COMPILERCHECK=content \
    CCACHE_MAXSIZE=5G

# The base image ENTRYPOINT (/opt/esp/entrypoint.sh) sources export.sh, so the
# shell below already has idf.py, the toolchains and the Python env on PATH.
USER dev
WORKDIR /project
CMD ["/bin/bash"]
