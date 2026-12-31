FROM debian:bookworm-slim

RUN apt-get update && apt-get install -y --no-install-recommends \
    build-essential \
    g++-powerpc-linux-gnu \
    gcc-powerpc-linux-gnu \
    cmake \
    ninja-build \
    git \
    ca-certificates \
    file \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /workspace
