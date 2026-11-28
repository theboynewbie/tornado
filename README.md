# TORNADO

Web-based media downloader written in C++20 with multicore worker scheduling and parallel HTTP range segmentation. Supports YouTube, Instagram, TikTok, and Threads, packaged for Docker and Portainer.

## Architecture

- **HTTP & SSE Server (`src/server.cpp`)**: C++20 multi-threaded HTTP server (`cpp-httplib`) serving the static web client, JSON API, byte-range file downloads, and Server-Sent Events (`/api/events`) for live job updates.
- **Multicore Thread Pool (`src/thread_pool.hpp`)**: Scales worker threads to `std::thread::hardware_concurrency()` (or `TORNADO_WORKERS` when set).
- **Segmented HTTP Downloader (`src/segmented_downloader.cpp`)**: Uses `libcurl` + `pwrite()` across parallel byte-range connections (`TORNADO_SEGMENTS`, default 8) to write directly at exact file offsets without a merge copy step. Falls back to `yt-dlp --concurrent-fragments` when a stream uses HLS/DASH manifests or requires signed fragment handling.
- **Safe Process Runner (`src/process_runner.cpp`)**: Executes `yt-dlp` and `ffmpeg` directly via `fork()` + `execvp()` without invoking `/bin/sh`, with cooperative process-group cancellation.
- **Probe TTL Cache (`src/probe_cache.hpp`)**: Caches URL metadata lookups in memory for 10 minutes to speed up repeat inspections.
- **Auto Janitor**: Removes finished download files older than `TORNADO_TTL_MINUTES` on a background interval.

## Deploy on Portainer

### Option 1: Portainer Stack from Git Repository

1. Open **Stacks > Add stack** in Portainer.
2. Select **Repository** as the build method.
3. Set Repository URL to `https://github.com/theboynewbie/tornado.git` and Compose path to `docker-compose.yml`.
4. Deploy the stack. Tornado will be available on port `8080`.

### Option 2: Portainer Stack using Prebuilt GHCR Image

Paste the contents of `portainer-stack.yml` into **Stacks > Add stack > Web editor**, then deploy.

## Environment Variables

| Variable | Default | Description |
|---|---|---|
| `PORT` | `8080` | HTTP listen port |
| `TORNADO_HOST` | `0.0.0.0` | Bind address |
| `TORNADO_WORKERS` | `0` | Worker thread count (`0` = auto-detect CPU cores, minimum 2) |
| `TORNADO_SEGMENTS` | `8` | Parallel HTTP range connections per direct stream (`1` to `16`) |
| `TORNADO_DOWNLOAD_DIR` | `/data/downloads` | Storage directory for active and completed downloads |
| `TORNADO_WEB_DIR` | `/app/web` | Static web UI directory |
| `TORNADO_TTL_MINUTES` | `60` | Retention time in minutes before completed files are cleaned up |
| `TORNADO_MAX_FILE_MB` | `4096` | Maximum allowed file size in megabytes |

## API Endpoints

- `GET /api/health`: Service readiness check
- `GET /api/system`: CPU core count, active workers, queued tasks, free disk space, uptime
- `POST /api/probe`: Inspect metadata and available formats for a URL
- `POST /api/download`: Queue one or multiple download jobs
- `GET /api/jobs`: List all jobs
- `GET /api/jobs/:id`: Inspect a single job
- `DELETE /api/jobs/:id`: Cancel an active job or remove a finished job and its file
- `POST /api/jobs/:id/retry`: Re-queue a failed or cancelled job
- `POST /api/jobs/clear-completed`: Remove completed, failed, and cancelled jobs
- `GET /api/events`: Server-Sent Events stream for real-time job and telemetry updates
- `GET /api/files/:id`: Download completed media with `Content-Range` support
