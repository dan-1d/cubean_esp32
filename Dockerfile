# Docker build environment for the Cubean ESP32 roaster controller.
#
# Layout:
#   stage "idf" : ESP-IDF core toolchain, taken from Espressif's official image
#                 (Ubuntu based, toolchains + Python env + ccache preinstalled).
#                 This layer is expensive; it is only re-created when IDF_VERSION changes.
#   stage "dev" : thin leaf layer with the few host-side tools we want and a
#                 non-root user that matches the host UID/GID. Rebuilding this
#                 stage reuses the cached "idf" stage.
#
# Build the environment:   make image
# Open a shell:            make shell
# Build the firmware:      make build-roastersim

ARG IDF_VERSION=v6.1.1

FROM espressif/idf:${IDF_VERSION} AS idf

FROM idf AS dev

ARG USER_UID=1000
ARG USER_GID=1000

# Extra, host-facing tooling only (code formatting, json/serial inspection).
# Set --build-arg INSTALL_DEV_EXTRAS=0 for a leaner image.
ARG INSTALL_DEV_EXTRAS=1
RUN if [ "$INSTALL_DEV_EXTRAS" = "1" ]; then \
      apt-get update \
      && apt-get install -y --no-install-recommends \
           clang-format \
           clang-tidy \
           clang-tools \
           jq \
           less \
           vim-tiny \
           usbutils \
      && apt-get autoremove -y \
      && rm -rf /var/lib/apt/lists/* ; \
    fi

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
ENV IDF_GIT_SAFE_DIR=/project \
    CCACHE_DIR=/home/dev/.ccache \
    CCACHE_COMPILERCHECK=content

# The base image ENTRYPOINT (/opt/esp/entrypoint.sh) sources export.sh, so the
# shell below already has idf.py, the toolchains and the Python env on PATH.
USER dev
WORKDIR /project
CMD ["/bin/bash"]

# ---- flasher: esptool + serial monitor only (runs in the device engine) -----
# Flashing and monitoring do not need the toolchain: `idf.py build` already
# produced build/flash_args, and the ESP32-S3's USB-serial/JTAG port is just a
# serial port to esptool. This independent stage never builds the ESP-IDF
# stages above, so it costs ~200 MB (python:3.14-slim + a few wheels) instead of
# ~9 GB in the engine that owns the USB device. The versions are pinned to the
# ones inside espressif/idf:${IDF_VERSION} (esptool 5.6.0, esp-idf-monitor
# 1.10.0 for v6.1.1); bump them together with IDF_VERSION.
FROM python:3.14-slim AS flash

ARG ESPTOOL_VERSION=5.6.0
ARG ESP_IDF_MONITOR_VERSION=1.10.0

RUN pip install --no-cache-dir \
      "esptool==${ESPTOOL_VERSION}" \
      "esp-idf-monitor==${ESP_IDF_MONITOR_VERSION}"

WORKDIR /project
CMD ["/bin/bash"]
