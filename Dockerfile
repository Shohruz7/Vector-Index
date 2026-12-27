# vindex-server with the AWS CLI for its copies in S3 (ADR 0016).
#   docker run -p 127.0.0.1:8080:8080 -v vindex:/data \
#     -e VINDEX_READ_TOKEN=... -e VINDEX_WRITE_TOKEN=... <image>
# There is no TLS: publish the port on localhost only, or put a proxy with TLS in front.
FROM debian:trixie-slim AS build
RUN apt-get update && apt-get install -y --no-install-recommends \
    ca-certificates cmake g++ git ninja-build xz-utils
WORKDIR /src
COPY . .
RUN cmake --preset release -DVINDEX_BUILD_TESTS=OFF \
 && cmake --build --preset release --target vindex-server \
 && strip build/release/vindex-server

FROM debian:trixie-slim
# awscli: Debian 13 packages version 2, signed like every other package.
RUN apt-get update \
 && apt-get install -y --no-install-recommends awscli ca-certificates libstdc++6 \
 && rm -rf /var/lib/apt/lists/* \
 && useradd --uid 10001 --no-create-home --shell /usr/sbin/nologin vindex \
 && install -d -o vindex -g vindex /data
COPY --from=build /src/build/release/vindex-server /usr/local/bin/
COPY LICENSE /usr/share/doc/vindex/
USER 10001
# aws writes its cache to HOME; the root file system can be read-only.
ENV VINDEX_DATA=/data VINDEX_LISTEN=0.0.0.0:8080 HOME=/tmp
VOLUME /data
EXPOSE 8080
ENTRYPOINT ["vindex-server"]
