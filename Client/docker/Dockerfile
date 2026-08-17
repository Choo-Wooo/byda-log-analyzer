# syntax=docker/dockerfile:1
# BYDA headless CLI client (byda_client_cli).
# The Dear ImGui GUI (byda_client_gui) is Windows-only and is NOT built here.
# Same ubuntu:20.04 pin as the server for toolchain parity.
#
# Build context is the REPOSITORY ROOT:
#   docker build -f Client/docker/Dockerfile -t byda-client .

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

COPY CMakeLists.txt ./
COPY Common/ ./Common/
COPY Server/  ./Server/
COPY Client/  ./Client/

RUN cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
    && cmake --build build --target byda_client_cli -j"$(nproc)" \
    && strip build/byda_client_cli 2>/dev/null || true

# ---------------------------------------------------------------------------
# Stage 2: runtime
# ---------------------------------------------------------------------------
FROM ubuntu:20.04 AS runtime

ENV DEBIAN_FRONTEND=noninteractive

RUN apt-get update && apt-get install -y --no-install-recommends \
        libsqlite3-0 \
    && rm -rf /var/lib/apt/lists/* \
    && groupadd --system --gid 10002 byda \
    && useradd  --system --uid 10002 --gid byda --no-create-home --shell /usr/sbin/nologin byda \
    && mkdir -p /out \
    && chown byda:byda /out

COPY --from=builder /src/build/byda_client_cli /usr/local/bin/byda_client_cli

USER byda
WORKDIR /out

# /data is a READ-ONLY bind mount of the host Data/ directory (500 MB sample
# log). It is deliberately never COPYed into the image.
ENTRYPOINT ["/usr/local/bin/byda_client_cli"]
CMD ["--host", "byda-server", "--port", "9000", \
     "--file", "/data/BYDA_Test_Log_500MB.log", \
     "--out", "/out/result.csv"]
