# Split server with receipt scanning (Tesseract + ImageMagick) and email
# verification (sent over SMTP with curl; configure with SMTP_* env vars).
#
#   docker build -t split .
#   docker run -p 8080:8080 -v split-data:/data split
#
# The SQLite database lives in /data, so mount a volume there to keep it.

# ---------- build ----------
FROM ubuntu:24.04 AS build

RUN apt-get update && apt-get install -y --no-install-recommends \
        build-essential cmake git ca-certificates libsqlite3-dev libssl-dev \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /src
COPY CMakeLists.txt ./
COPY api ./api
COPY service ./service
COPY data/methods ./data/methods
COPY tests ./tests

# CMake downloads cpp-httplib and nlohmann/json here (needs internet during build).
# httplib's optional compression is switched off so the binary only needs the
# libraries installed in the run stage below.
RUN cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
        -DHTTPLIB_USE_ZLIB_IF_AVAILABLE=OFF -DHTTPLIB_USE_BROTLI_IF_AVAILABLE=OFF \
    && cmake --build build -j"$(nproc)" --target split_server

# ---------- run ----------
FROM ubuntu:24.04

RUN apt-get update && apt-get install -y --no-install-recommends \
        libsqlite3-0 libssl3t64 \
        tesseract-ocr tesseract-ocr-eng tesseract-ocr-slv \
        imagemagick \
        curl ca-certificates \
    && rm -rf /var/lib/apt/lists/*

# Run as an unprivileged user; /data holds the database.
RUN useradd --system --create-home --home-dir /app split \
    && mkdir -p /data && chown split:split /data

WORKDIR /app
COPY --from=build /src/build/split_server ./split_server
# The server reads these relative to its working directory.
COPY web/index.html ./web/index.html
COPY data/schema.sql ./data/schema.sql

USER split
EXPOSE 8080
VOLUME ["/data"]

CMD ["./split_server", "--host", "0.0.0.0", "--port", "8080", \
     "--db", "/data/split.db", "--schema", "data/schema.sql", \
     "--ocr-lang", "eng+slv"]
