FROM debian:bookworm-slim AS builder

RUN apt-get update && apt-get install -y --no-install-recommends \
    g++ \
    cmake \
    ninja-build \
    pkg-config \
    libcurl4-openssl-dev \
    libssl-dev \
    nlohmann-json3-dev \
    ca-certificates \
    curl \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /src
COPY CMakeLists.txt ./
COPY third_party/ ./third_party/
COPY src/ ./src/

RUN cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
    && cmake --build build --parallel "$(nproc)"

FROM debian:bookworm-slim AS runtime

ARG TARGETARCH

RUN apt-get update && apt-get install -y --no-install-recommends \
    libcurl4 \
    libssl3 \
    ffmpeg \
    python3 \
    ca-certificates \
    curl \
    && rm -rf /var/lib/apt/lists/* \
    && if [ "$TARGETARCH" = "arm64" ]; then \
         YTDLP_BIN="yt-dlp_linux_aarch64"; \
       else \
         YTDLP_BIN="yt-dlp_linux"; \
       fi \
    && curl -fsSL "https://github.com/yt-dlp/yt-dlp/releases/latest/download/${YTDLP_BIN}" -o /usr/local/bin/yt-dlp \
    && chmod 755 /usr/local/bin/yt-dlp \
    && useradd --system --create-home --uid 10001 tornado \
    && mkdir -p /data/downloads /app/web \
    && chown -R tornado:tornado /data/downloads /app

WORKDIR /app
COPY --from=builder /src/build/tornado /usr/local/bin/tornado
COPY --chown=tornado:tornado web/ /app/web/

USER tornado

ENV PORT=8080 \
    TORNADO_HOST=0.0.0.0 \
    TORNADO_WORKERS=0 \
    TORNADO_SEGMENTS=8 \
    TORNADO_DOWNLOAD_DIR=/data/downloads \
    TORNADO_WEB_DIR=/app/web \
    TORNADO_TTL_MINUTES=60 \
    TORNADO_MAX_FILE_MB=4096

EXPOSE 8080

HEALTHCHECK --interval=30s --timeout=5s --start-period=10s --retries=3 \
    CMD curl -fsS http://127.0.0.1:8080/api/health || exit 1

ENTRYPOINT ["/usr/local/bin/tornado"]
