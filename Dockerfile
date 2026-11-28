FROM debian:bookworm-slim AS build

RUN apt-get update && apt-get install -y --no-install-recommends \
    cmake g++ make ca-certificates \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /src
COPY . .
RUN cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DCPPKV_BUILD_TESTS=OFF \
    && cmake --build build -j --target cppkv_server cppkv_proxy

FROM debian:bookworm-slim

RUN apt-get update && apt-get install -y --no-install-recommends libstdc++6 \
    && rm -rf /var/lib/apt/lists/* \
    && useradd --system --no-create-home cppkv

COPY --from=build /src/build/cppkv_server /usr/local/bin/cppkv_server
COPY --from=build /src/build/cppkv_proxy /usr/local/bin/cppkv_proxy

USER cppkv
EXPOSE 6380
ENTRYPOINT ["/usr/local/bin/cppkv_server"]
