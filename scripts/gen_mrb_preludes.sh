#!/usr/bin/env bash
# mruby の前置き（rbfile_prelude.rb / rbsocket_prelude.rb）をホスト mrbc で
# 事前コンパイルし、フラッシュ常駐の C 配列（IREP）へ変換する。
set -euo pipefail
cd "$(dirname "$0")/.."
MRBC="${MRBC:-build_mruby/out/host/bin/mrbc}"
if [ ! -x "$MRBC" ]; then
    echo "mrbc not found: $MRBC" >&2
    exit 1
fi
"$MRBC" -B rbfile_mrb_prelude_irep -o src/ruby/mrb/rbfile_prelude_irep.h src/ruby/mrb/rbfile_prelude.rb
"$MRBC" -B rbsocket_mrb_prelude_irep -o src/ruby/mrb/rbsocket_prelude_irep.h src/ruby/mrb/rbsocket_prelude.rb
ls -la src/ruby/mrb/rbfile_prelude_irep.h src/ruby/mrb/rbsocket_prelude_irep.h
