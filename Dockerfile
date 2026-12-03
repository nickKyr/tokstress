# syntax=docker/dockerfile:1
# ---------- build stage: compiler, CMake, vcpkg (dependencies from vcpkg.json)
FROM ubuntu:24.04 AS builder
RUN apt-get update && apt-get install -y --no-install-recommends \
        build-essential cmake ninja-build git curl zip unzip tar pkg-config ca-certificates \
    && rm -rf /var/lib/apt/lists/*

ENV VCPKG_ROOT=/opt/vcpkg
RUN git clone https://github.com/microsoft/vcpkg.git "$VCPKG_ROOT" \
    && "$VCPKG_ROOT/bootstrap-vcpkg.sh" -disableMetrics

WORKDIR /src
COPY . .
RUN --mount=type=cache,target=/root/.cache/vcpkg \
    cmake --preset release \
    && cmake --build --preset release \
    && cmake --install build/release --prefix /out

# ---------- runtime stage: only the installed binaries
FROM ubuntu:24.04
RUN useradd --create-home --uid 10001 app
COPY --from=builder /out/bin/ /usr/local/bin/
USER 10001
ENTRYPOINT ["tokstress"]
