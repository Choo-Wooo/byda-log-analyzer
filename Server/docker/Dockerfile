# syntax=docker/dockerfile:1
# BYDA log analysis server - Linux build image.
# Base is pinned to ubuntu:20.04 so the container toolchain is byte-for-byte the
# same as the verified development environment (GCC 9.4.0 / CMake 3.16.3 /
# SQLite 3.31.1). Anything newer would silently enable C++20 / from_chars(double)
# / SQLite SQRT() features that the target environment does not have.
#
# Build context is the REPOSITORY ROOT:
#   docker build -f Server/docker/Dockerfile -t byda-server .

# ---------------------------------------------------------------------------
# Stage 1: builder
# ---------------------------------------------------------------------------
FROM ubuntu:20.04 AS builder

ENV DEBIAN_FRONTEND=noninteractive

RUN apt-get update && apt-get install -y --no-install-recommends \
        build-essential \
        cmake \
        libsqlite3-dev \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /src

# Only source + build system is copied. Data/ (500 MB) is excluded by
# .dockerignore at the repository root and never enters any layer.
COPY CMakeLists.txt ./
COPY Common/ ./Common/
COPY Server/  ./Server/
COPY Client/  ./Client/

RUN cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
    && cmake --build build --target byda_server -j"$(nproc)" \
    && strip build/byda_server 2>/dev/null || true

# ---------------------------------------------------------------------------
# Stage 2: runtime (no compiler, no headers, no sources)
# ---------------------------------------------------------------------------
FROM ubuntu:20.04 AS runtime

ENV DEBIAN_FRONTEND=noninteractive

RUN apt-get update && apt-get install -y --no-install-recommends \
        libsqlite3-0 \
    && rm -rf /var/lib/apt/lists/* \
    && groupadd --system --gid 10001 byda \
    && useradd  --system --uid 10001 --gid byda --no-create-home --shell /usr/sbin/nologin byda \
    && mkdir -p /var/lib/byda \
    && chown byda:byda /var/lib/byda

COPY --from=builder /src/build/byda_server /usr/local/bin/byda_server

# SQLite database lives here; mounted as a named volume by docker-compose.
VOLUME ["/var/lib/byda"]

USER byda
WORKDIR /var/lib/byda

EXPOSE 9000

# bash's /dev/tcp needs no extra package, so the runtime image stays minimal.
HEALTHCHECK --interval=30s --timeout=5s --start-period=5s --retries=3 \
    CMD bash -c 'exec 3<>/dev/tcp/127.0.0.1/9000' || exit 1

# Runs in the foreground (no --daemon): the container IS the service supervisor.
ENTRYPOINT ["/usr/local/bin/byda_server"]
CMD ["--port", "9000", "--db", "/var/lib/byda/byda.db"]
