# mruby 4.0.0 を sgnano（RP2350B、Cortex-M33）向けに組む設定（2026-10-16）。tools/mruby/build.sh から使う。
#   ファイル操作は mruby 標準の mruby-io ではなくファーム側の自前のクラス（src/ruby/mrb/rbfile_mrb.c）。mruby-io は MRB_NO_STDIO と組めず、
#   open・read などを HAL を通さずに POSIX へ直接出すので使わない（2026-10-16 の比べ、SPEC_mruby.md）
#   構成: host（比べ用の mruby・mrbc の実行ファイル）、hosttest（ホスト試験用のライブラリ。ファームと同じ gem・定義）、rp2350（ファーム）
GEMS = %w[
  mruby-compiler mruby-math mruby-sprintf mruby-string-ext mruby-array-ext mruby-hash-ext mruby-range-ext
  mruby-numeric-ext mruby-enum-ext mruby-enumerator mruby-enum-lazy mruby-enum-chain mruby-proc-ext mruby-kernel-ext
  mruby-object-ext mruby-symbol-ext mruby-class-ext mruby-compar-ext mruby-struct mruby-data mruby-error mruby-catch
  mruby-metaprog mruby-random mruby-pack mruby-fiber mruby-toplevel-ext mruby-bigint mruby-rational mruby-complex mruby-cmath
  mruby-task
  mruby-set mruby-method mruby-objectspace mruby-os-memsize
  mruby-binding mruby-eval mruby-proc-binding
]
# 2026-10-25 にさらに足した（ユーザー指示）: Kernel#binding・Binding、eval（文字列を走らせる。binding も渡せる）・instance_eval / class_eval（文字列）、Proc#binding
# 2026-10-25 に足した（ユーザー指示）: Set、method / Method / UnboundMethod、ObjectSpace（count_objects・each_object）と memsize_of
# ファームと hosttest で同じ定義（値の形・stdio を使わない・libc の abort / time をこちらの関数へ）。
# MRB_INT32: ファーム（32 ビット + NO_BOXING）の既定と同じ。ホスト（64 ビット）の hosttest も整数を 32 ビットにして、あふれ方まで合わせる
DEFINES = %w[MRB_UTF8_STRING MRB_NO_BOXING MRB_NO_STDIO MRB_INT32 MRB_USE_BIGINT MRB_USE_RATIONAL MRB_USE_COMPLEX abort=rb_mrb_abort time=rb_mrb_time]

def sgnano_gems(conf)
  GEMS.each { |g| conf.gem core: g }
  conf.gem File.expand_path('hal-sgnano-task', __dir__)
  # JSON（2026-11-02 ユーザー指示）。mattn/mruby-json の固定版（third_party/mruby-json）。ファイル入出力は外してある
  conf.gem File.expand_path('../../third_party/mruby-json', __dir__)
  # 正規表現（Onigmo）。third_party の tarball は 2026-10-23 の Ruby の修正
  # （CVE-2026-89078 / 93577 / 97229 / 110264）を当てた Onigmo 6.2.0。
  # システムの libonig に頼らず、必ず同梱版を組む
  conf.gem File.expand_path('../../third_party/mruby-onig-regexp', __dir__) do |g|
    g.bundle_onigmo
  end
end

MRuby::Build.new do |conf|              # ホスト（mruby・mrbc の実行ファイル、比べ用）
  conf.toolchain :gcc
  GEMS.each { |g| conf.gem core: g }
  conf.gem core: 'hal-posix-task'
  conf.gem core: 'mruby-bin-mruby'
  conf.gem core: 'mruby-bin-mrbc'
end

MRuby::Build.new('hosttest') do |conf|  # ホスト試験（scripts/host_mruby）のライブラリ
  conf.toolchain :gcc
  conf.cc.flags << %w[-O1 -g -include stdio.h]   # MRB_NO_STDIO でも mruby-task が snprintf を使う（ホストの既定は宣言の無い呼び出しを誤りにする）
  conf.cc.defines << DEFINES
  sgnano_gems(conf)
  conf.bins = []
  conf.build_mrbtest_lib_only
  conf.disable_cxx_exception
end

MRuby::CrossBuild.new('rp2350') do |conf|
  conf.toolchain :gcc
  conf.cc do |cc|
    cc.command = 'arm-none-eabi-gcc'
    # 最適化は -O2（2026-10-31。よく使う関数を並べる ld/placement.cmake の SGNANO_RB_HOT と組で、MANDEL.RB -38%・HAT.RB -31%・M640.RB -36%）。SGNANO_MRUBY_OPT で替えられる
    cc.flags = %w[-mcpu=cortex-m33 -mthumb -march=armv8-m.main+fp+dsp -mfloat-abi=softfp -g -w
                  -ffunction-sections -fdata-sections] + [ENV['SGNANO_MRUBY_OPT'] || '-O2']
    # NO_BOXING: 浮動小数をヒープに置かない（ワードボクシングでは MANDEL.RB が 3.2 秒・ヒープ 950KB）。
    # newlib の abort（raise -> signal -> malloc と SRAM を引き込む）と time（mruby-random の種）を、ファームの関数へ向ける
    cc.defines << DEFINES
  end
  conf.archiver.command = 'arm-none-eabi-ar'
  conf.linker.command = 'arm-none-eabi-gcc'
  sgnano_gems(conf)
  conf.bins = []
  conf.build_mrbtest_lib_only
  conf.disable_cxx_exception
end
