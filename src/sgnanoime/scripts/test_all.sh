#!/bin/sh
# ホスト試験と ARM のライブラリ作りをまとめて回す。
set -e
cd "$(dirname "$0")/.."

scripts/install_host_dict.sh
cmake -B build_host -G Ninja -DSGIME_BUILD_TESTS=ON
cmake --build build_host
ctest --test-dir build_host --output-on-failure

scripts/build_arm.sh 1
scripts/build_arm.sh 0
ls -lh dist/*.a
