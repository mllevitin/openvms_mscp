# SPDX-License-Identifier: Apache-2.0
# Created by mlevitin & Codex.

FROM debian:bookworm-slim AS build-tools
RUN apt-get update \
    && apt-get install -y --no-install-recommends build-essential ca-certificates cmake git python3 \
    && rm -rf /var/lib/apt/lists/*
ENV PYTHONDONTWRITEBYTECODE=1
WORKDIR /src
COPY . .

FROM build-tools AS test
RUN cmake -S /src -B /build -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr \
    && cmake --build /build --parallel \
    && ctest --test-dir /build --output-on-failure \
    && python3 -m unittest discover -s /src/tests

FROM test AS native-package
RUN cpack --config /build/CPackConfig.cmake -B /package \
    && mkdir /out \
    && cp /package/mscpd-*.tar.gz /out/

FROM build-tools AS powerpc-package
RUN apt-get update \
    && apt-get install -y --no-install-recommends gcc-powerpc-linux-gnu libc6-dev-powerpc-cross binutils-powerpc-linux-gnu \
    && rm -rf /var/lib/apt/lists/*
RUN cmake -S /src -B /build -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr \
    -DCMAKE_TOOLCHAIN_FILE=/src/cmake/powerpc-linux-gnu.cmake -DBUILD_TESTING=OFF \
    && cmake --build /build --parallel
RUN set -eu; \
    header="$(LC_ALL=C powerpc-linux-gnu-readelf -h /build/mscpd-nisca-active)"; \
    printf '%s\n' "$header" | grep -E 'Class:[[:space:]]+ELF32'; \
    printf '%s\n' "$header" | grep -E 'Data:.*big endian'; \
    printf '%s\n' "$header" | grep -E 'Machine:[[:space:]]+PowerPC[[:space:]]*$'; \
    cpack --config /build/CPackConfig.cmake -B /package; \
    mkdir /out; \
    cp /package/mscpd-*.tar.gz /out/

FROM debian:bookworm-slim AS x64-runtime
COPY --from=test /build/mscpd-ra81 /usr/bin/mscpd-ra81
COPY --from=test /build/mscpd-nisca-active /usr/sbin/mscpd-nisca-active
COPY LICENSE NOTICE /usr/share/doc/mscpd/
COPY third_party/libyaml/License /usr/share/doc/mscpd/licenses/libyaml-LICENSE
ENTRYPOINT ["/usr/sbin/mscpd-nisca-active"]
CMD ["--config", "/etc/mscpd/mscpd.yaml"]

FROM scratch AS powerpc-artifacts
COPY --from=powerpc-package /out/ /

FROM scratch AS native-artifacts
COPY --from=native-package /out/ /
