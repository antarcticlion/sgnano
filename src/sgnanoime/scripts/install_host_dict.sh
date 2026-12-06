#!/bin/sh
# ホスト試験用の S:（host_sd/）に辞書を置く。
set -e
cd "$(dirname "$0")/.."
mkdir -p host_sd/SystemFiles/SgnanoIME
cp data/sgnanoime.dic host_sd/SystemFiles/SgnanoIME/sgnanoime.dic
ls -l host_sd/SystemFiles/SgnanoIME/sgnanoime.dic
