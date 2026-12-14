# syntax=docker/dockerfile:1.7
#
# Reproducibility image for "Teach Your Database to LIKE Strings via Efficient
# Wildcard Joins and Filters".
#
# The two engine binaries (bin/umbraOurs, bin/umbraNaive) need libabsl20260107, libboost-context1.90.0,
# libthrift-0.22.0, libre2-11 and libllvm21 (DT_RUNPATH /usr/lib/llvm-21/lib),
# which is exactly what the 26.04 release pocket ships. So the image is plain
# Ubuntu 26.04, with apt pinned to a snapshot date so a rebuild later resolves
# the same package versions.
#
# ./reproduce.sh at the repository root builds and runs it. By hand:
#   reproducibility/fetch_dataset.sh        # the data is copied into the image
#   docker build -f docker/Dockerfile -t wildcard-join-artifact .
#   docker run --rm -v "$PWD/work:/work" -v "$PWD/out:/out" wildcard-join-artifact run_all.sh

ARG UBUNTU=ubuntu:26.04@sha256:a8417def3fc37c2d8cf513fe69ef871d415a45a27847779fae461c5047710edd
# Ubuntu snapshot service (snapshot.ubuntu.com), so apt sees the archive as it
# was at this instant and not as it is on the day somebody rebuilds.
ARG APT_SNAPSHOT=20261201T000000Z

############################################################################
FROM ${UBUNTU} AS base
ARG APT_SNAPSHOT
ENV DEBIAN_FRONTEND=noninteractive
# snapshot.ubuntu.com is https only and the base image has no CA bundle, so
# ca-certificates comes from the live archive; everything after it from the
# snapshot.
RUN apt-get update && apt-get install -y --no-install-recommends ca-certificates \
 && rm -rf /var/lib/apt/lists/* \
 && printf 'APT::Snapshot "%s";\n' "${APT_SNAPSHOT}" > /etc/apt/apt.conf.d/50snapshot

############################################################################
# The prototype in src/: configure, build, run the test suite. A failing test
# fails the image build.
FROM base AS proto
ARG JOBS=8
RUN apt-get update && apt-get install -y --no-install-recommends \
      build-essential cmake ninja-build ca-certificates git \
 && rm -rf /var/lib/apt/lists/*
WORKDIR /artifact/prototype
COPY CMakeLists.txt CMakePresets.json ./
COPY cmake ./cmake
COPY src ./src
COPY test ./test
COPY benchmark ./benchmark
COPY third_party ./third_party
COPY reproducibility/expected/baseline_workloads.tsv ./reproducibility/expected/
RUN cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DENABLE_TESTING=ON \
 && cmake --build build -j${JOBS} \
 && ctest --test-dir build --output-on-failure -j${JOBS} \
 && rm -rf build/_deps/*-src build/_deps/*-subbuild build/_deps/*-build/test

############################################################################
FROM base AS runtime
RUN apt-get update && apt-get install -y --no-install-recommends \
      libabsl20260107 libboost-context1.90.0 libthrift-0.22.0 libre2-11 \
      libllvm21 libsnappy1v5 liburing2 libjemalloc2 libssl3t64 libzstd1 \
      liblz4-1 libbrotli1 zlib1g libstdc++6 \
      python3 python3-matplotlib time procps ca-certificates \
 && rm -rf /var/lib/apt/lists/*

############################################################################
FROM runtime AS final
WORKDIR /artifact
COPY bin/ ./bin/
RUN cd bin && sha256sum -c SHA256SUMS \
 && for b in duckdb umbraOurs umbraNaive; do \
      if ldd "./$b" | grep 'not found'; then echo "$b: missing libraries" >&2; exit 1; fi; \
    done
COPY --from=proto /artifact/prototype /artifact/prototype
COPY reproducibility/schema.sql reproducibility/load.sql ./sql/
COPY reproducibility/queries ./queries
COPY reproducibility/expected ./expected
COPY docker/scripts/ ./scripts/
COPY README.md ./README.md
# The data, copied so the image is self-contained, and checked again here so
# a wrong file fails the build instead of producing wrong numbers.
COPY reproducibility/dataset/hackernews.csv reproducibility/dataset/blocklists.csv \
     reproducibility/dataset/topics.csv ./data/
COPY reproducibility/dataset.sha256 ./data/SHA256SUMS
RUN cd data && sha256sum -c SHA256SUMS
ENV PATH=/artifact/scripts:/artifact/bin:$PATH
RUN selfcheck.sh
CMD ["run_all.sh", "--help"]
