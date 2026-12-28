# EpsilonDB server image.
#
#   docker build -t typicallhavok/epsilondb .
#   docker build --build-arg RUN_TESTS=1 .      # also runs the test suite

FROM debian:trixie-slim AS build
RUN apt-get update \
    && apt-get install -y --no-install-recommends cmake g++ make zlib1g-dev \
    && rm -rf /var/lib/apt/lists/*
WORKDIR /src
COPY . .
ARG RUN_TESTS=0
# zlib is linked statically because the runtime image does not ship it.
RUN tests=OFF; if [ "$RUN_TESTS" = 1 ]; then tests=ON; fi; \
    cmake -S . -B /build -DCMAKE_BUILD_TYPE=Release -DEPSILONDB_TESTS=$tests -DZLIB_USE_STATIC_LIBS=ON \
    && cmake --build /build --parallel "$(nproc)" \
    && if [ "$RUN_TESTS" = 1 ]; then ctest --test-dir /build --output-on-failure; fi \
    && cmake --install /build --prefix /out --strip \
    && mkdir /out/data

# glibc and libstdc++ only: no shell, no package manager.
FROM gcr.io/distroless/cc-debian13:nonroot
ARG REVISION=unknown
LABEL org.opencontainers.image.title="EpsilonDB" \
      org.opencontainers.image.description="A key-value database built on a B-epsilon tree, speaking the Redis protocol" \
      org.opencontainers.image.version="1.0.0" \
      org.opencontainers.image.licenses="Apache-2.0" \
      org.opencontainers.image.revision="${REVISION}" \
      org.opencontainers.image.url="https://github.com/typicallhavok/epsilondb" \
      org.opencontainers.image.source="https://github.com/typicallhavok/epsilondb" \
      org.opencontainers.image.documentation="https://github.com/typicallhavok/epsilondb#readme"

COPY --from=build /out/bin/epsilondb /usr/local/bin/epsilondb
COPY LICENSE NOTICE /usr/share/doc/epsilondb/
# A new named volume takes its ownership from this directory.
COPY --from=build --chown=65532:65532 /out/data /data

ENV EPSILONDB_DIR=/data \
    EPSILONDB_HOST=0.0.0.0 \
    EPSILONDB_PORT=7379
VOLUME ["/data"]
EXPOSE 7379
USER 65532:65532

# The client reads EPSILONDB_PASSWORD and EPSILONDB_PORT, so set those as environment
# variables rather than as server flags, or the check cannot see them.
HEALTHCHECK --interval=10s --timeout=3s --start-period=30s --retries=3 \
    CMD ["/usr/local/bin/epsilondb", "cli", "ping"]

# Exec form: the server is PID 1, so `docker stop` reaches it and it checkpoints.
ENTRYPOINT ["/usr/local/bin/epsilondb"]
CMD ["server"]
