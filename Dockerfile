FROM ubuntu:24.04 AS build
RUN apt-get update && apt-get install -y --no-install-recommends \
    build-essential cmake ninja-build && rm -rf /var/lib/apt/lists/*
WORKDIR /src
COPY . .
RUN cmake -S . -B build -G Ninja && cmake --build build && ctest --test-dir build --output-on-failure

FROM gcr.io/distroless/cc-debian12
COPY --from=build /src/build/kv_node /usr/local/bin/kv_node
ENTRYPOINT ["/usr/local/bin/kv_node"]
