# syntax=docker/dockerfile:1

# Docker build environment for the artisan_ble_to_websocket_bridge Rust utility.
#
# Builds both targets from a Linux host:
#   Linux   : target/release/artisan-ble-to-websocket-bridge
#             (tests + WebSocket server, dummy source; BLE is cfg(windows))
#   Windows : target/x86_64-pc-windows-msvc/release/artisan-ble-to-websocket-bridge.exe
#             (BLE/WinRT via btleplug, cross-built with cargo-xwin and
#             +crt-static so it needs no VC++ redistributable)
#
# The image is a dev/build environment: compose bind-mounts the repository at
# /project and runs cargo in utilities/artisan_ble_to_websocket_bridge, so artifacts land on the
# host in the (gitignored) target/ tree. The default stage (last) is "dev".
#
# Build the image:   make bridge-image   (or: docker compose build bridge)
# Run tests:         make bridge-test
# Build Linux:       make bridge-build-linux
# Build Windows:     make bridge-build-windows
# Package Windows:   make bridge-package-windows
#
# The Rust/Cargo toolchain is pinned in the crate's rust-toolchain.toml; keep the
# RUST_VERSION default here in sync with it (Docker cannot read TOML when
# resolving the base image tag). These ARG defaults are the single source for the
# image build: compose does not pass them, so a plain `docker build` and
# `docker compose build` use the same values.

ARG RUST_VERSION=1.90.0
ARG CARGO_XWIN_VERSION=0.25.0

FROM rust:${RUST_VERSION}-bookworm AS dev

# Re-declare the global ARG to use it in the label and RUN below.
ARG CARGO_XWIN_VERSION

LABEL org.opencontainers.image.title="cubean-artisan-ble-to-websocket-bridge" \
      org.opencontainers.image.description="Cubean artisan_ble_to_websocket_bridge Rust build environment (Linux + Windows x64 cross-build)" \
      org.opencontainers.image.source="https://github.com/dan-1d/cubean_esp32" \
      org.opencontainers.image.version="${RUST_VERSION}"

# clang/lld/llvm: cargo-xwin uses clang-cl and lld-link (and llvm-lib) to
# cross-compile for the MSVC target. python3 + zip let package_windows.sh
# validate the Artisan machine profile and create the release archive inside the
# container. cmake covers crates with CMake-based native build scripts.
RUN --mount=type=cache,target=/var/cache/apt,sharing=locked \
    --mount=type=cache,target=/var/lib/apt,sharing=locked \
    apt-get update \
    && apt-get install -y --no-install-recommends --no-upgrade \
         clang \
         lld \
         llvm \
         cmake \
         python3 \
         zip \
    && rm -rf /var/lib/apt/lists/* \
    # Debian's clang package omits the clang-cl name, but cargo-xwin's default
    # clang-cl backend looks for it. clang-cl is the same driver as clang,
    # selected by argv[0], so point the name at the installed clang.
    && ln -sfn "$(readlink -f /usr/bin/clang)" /usr/local/bin/clang-cl

# cargo-xwin cross-compiles to x86_64-pc-windows-msvc from Linux and downloads
# the MSVC CRT / Windows SDK on first use (xwin). Install to /usr/local so the
# binary is shared through /usr/local/bin; CARGO_HOME is redirected per user
# below so the registry cache can live on a writable named volume.
RUN --mount=type=cache,target=/usr/local/cargo/registry,sharing=locked \
    cargo install --locked cargo-xwin --version "${CARGO_XWIN_VERSION}" --root /usr/local

# Windows standard library target (the BLE/WinRT code is cfg(windows)).
RUN rustup target add x86_64-pc-windows-msvc

# Non-root user matching the host; same rename-or-create approach as the root
# Dockerfile so files written to the bind-mounted repo stay host-owned.
# Declared immediately before the user is created so a different host UID/GID
# cannot invalidate the (expensive) apt/cargo layers above.
ARG USER_UID=1000
ARG USER_GID=1000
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
    install -d -o dev -g dev /home/dev/.cargo /home/dev/.cache/xwin; \
    git config --system --add safe.directory /project

# Per-user cargo home (registry/git caches on a named volume) while rustup and
# the toolchain stay in the base image's /usr/local/{rustup,cargo}. The xwin
# MSVC CRT/SDK cache is pre-populated below. XWIN_ARCH=x86_64 keeps the cache
# to the single architecture we build (the default also fetches  aarch64).
ENV CARGO_HOME=/home/dev/.cargo \
    XWIN_CACHE_DIR=/home/dev/.cache/xwin \
    XWIN_ARCH=x86_64 \
    PATH="/usr/local/cargo/bin:/usr/local/rustup/bin:${PATH}"

USER dev

# Pre-download the MSVC CRT + Windows SDK into the image cache, so the first
# build does not wait on (or depend on) the xwin download. Retry a few times:
# xwin gives up on its own retries if DNS is transiently unavailable.
RUN attempt=0; \
    until cargo xwin cache xwin; do \
      attempt=$((attempt + 1)); \
      if [ "${attempt}" -ge 3 ]; then \
        echo "xwin cache download failed after ${attempt} attempts" >&2; \
        exit 1; \
      fi; \
      echo "xwin cache download failed, retrying (${attempt}/3)..." >&2; \
      sleep 5; \
    done

WORKDIR /project
CMD ["/bin/bash"]
