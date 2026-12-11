#!/usr/bin/env bash
# ./reproduce.sh [options]    run everything in the container, results in ./out
#
#   ./reproduce.sh --quick    the five main queries, once each
#   ./reproduce.sh            everything, as in the paper
#   ./reproduce.sh --help     all options
#
# Uses the image wildcard-join-artifact if docker already has it. Otherwise
# loads wildcard-join-artifact.tar.zst if that file is here, and otherwise
# builds the image (downloading the dataset first if needed).
set -euo pipefail
cd "$(dirname "$0")"
IMAGE=${IMAGE:-wildcard-join-artifact}

if ! docker image inspect "$IMAGE" >/dev/null 2>&1; then
  if [ -f "$IMAGE.tar.zst" ]; then
    echo "loading $IMAGE.tar.zst"
    zstd -dc "$IMAGE.tar.zst" | docker load
  else
    echo "building $IMAGE (about 15 minutes)"
    reproducibility/fetch_dataset.sh
    docker build -f docker/Dockerfile -t "$IMAGE" .
  fi
fi

mkdir -p work out
exec docker run --rm --init --user "$(id -u):$(id -g)" -e HOME=/tmp \
  -v "$PWD/work:/work" -v "$PWD/out:/out" "$IMAGE" run_all.sh "$@"
