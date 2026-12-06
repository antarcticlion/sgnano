# 圧縮と書庫の実機の試し（2026-11-17）: シェルのコマンド（SGX ABI 5.12 の arc_*）を system で走らせ、展開したものが元と一致するかを見る。
# 使い方: 書いてよいドライブのフォルダで走らせる（引数でフォルダを渡せる。既定は C:/!arctest）。結果は画面と <フォルダ>/result.txt。
# 元のフォルダには日本語の名前・空のファイル・空のフォルダ・深いパス・300KB の乱数を混ぜる。
D = (ARGV[0] || "C:/!arctest")
$log = []
$fail = 0
def say(s) ; puts s ; $log << s ; end
def sh(c)
  t = Machine.ms
  r = system(c)
  say("#{r ? 'OK' : 'NG'}  #{c}  (#{Machine.ms - t} ms)")
  $fail += 1 unless r
  r
end
def check(ok, what) ; say("#{ok ? 'OK' : 'NG'}  #{what}") ; $fail += 1 unless ok ; end
def tree(dir, base = dir, out = {})
  Dir.entries(dir).each do |n|
    next if n == "." || n == ".."
    p = dir + "/" + n
    rel = p[(base.size + 1)..-1]
    if File.directory?(p) then out[rel + "/"] = :dir ; tree(p, base, out)
    else out[rel] = File.size(p) end
  end
  out
end
def same_tree(a, b)
  ta = tree(a) ; tb = tree(b)
  return false unless ta == tb
  ta.each { |k, v| next if v == :dir ; return false unless File.read(a + "/" + k) == File.read(b + "/" + k) }
  true
end

system("rm -rf #{D}")
Dir.mkdir(D)
S = D + "/src"
Dir.mkdir(S)
Dir.mkdir(S + "/日本語 フォルダ")
Dir.mkdir(S + "/日本語 フォルダ/空")
File.write(S + "/日本語 フォルダ/テキスト.txt", "こんにちは、圧縮の試しです。\n" * 50)
File.write(S + "/empty.bin", "")
deep = S + "/" + "d" * 60 + "/" + "e" * 60
Dir.mkdir(S + "/" + "d" * 60) ; Dir.mkdir(deep)
File.write(deep + "/" + "f" * 60 + ".txt", "long path\n")
srand(1)
r = "" ; 300_000.times { r << rand(256).chr } rescue nil
File.write(S + "/random.bin", r)
txt = ""
2000.times { |i| txt << "line #{i}: the quick brown fox jumps over the lazy dog / いろはにほへと\n" }
File.write(S + "/text.txt", txt)
say("src: #{tree(S).size} entries")

# 1 つのファイル
%w[gzip bzip2 xz lzma].each do |c|
  ext = { "gzip" => ".gz", "bzip2" => ".bz2", "xz" => ".xz", "lzma" => ".lzma" }[c]
  f = D + "/one_#{c}.txt"
  File.write(f, txt)
  sh("#{c} -v #{f}")
  check(!File.exist?(f) && File.exist?(f + ext), "#{c}: removed the original, made #{File.basename(f + ext)}")
  un = { "gzip" => "gunzip", "bzip2" => "bunzip2", "xz" => "unxz", "lzma" => "unlzma" }[c]
  sh("#{un} -v #{f + ext}")
  check(File.exist?(f) && File.read(f) == txt, "#{un}: same as the original")
end

# 書庫
[["zip", "zip -q #{D}/t.zip #{S}", "unzip -q -d #{D}/x_zip #{D}/t.zip", "x_zip"],
 ["zip bzip2", "zip -q -Z bzip2 #{D}/tb.zip #{S}", "unzip -q -d #{D}/x_zipb #{D}/tb.zip", "x_zipb"],
 ["zip lzma", "zip -q -Z lzma #{D}/tl.zip #{S}", "unzip -q -d #{D}/x_zipl #{D}/tl.zip", "x_zipl"],
 ["7z", "7z a #{D}/t.7z #{S}", "7z x #{D}/t.7z -o#{D}/x_7z", "x_7z"],
 ["tar", "tar cf #{D}/t.tar #{S}", "tar xf #{D}/t.tar -C #{D}/x_tar", "x_tar"],
 ["tar.gz", "tar czf #{D}/t.tar.gz #{S}", "tar xzf #{D}/t.tar.gz -C #{D}/x_tgz", "x_tgz"],
 ["tar.bz2", "tar cjf #{D}/t.tar.bz2 #{S}", "tar xjf #{D}/t.tar.bz2 -C #{D}/x_tbz", "x_tbz"],
 ["tar.xz", "tar cJf #{D}/t.tar.xz #{S}", "tar xJf #{D}/t.tar.xz -C #{D}/x_txz", "x_txz"],
].each do |name, mk, x, dir|
  sh(mk)
  sh(x)
  check(same_tree(S, D + "/" + dir + "/src"), "#{name}: the extracted tree is the same as the source")
end
sh("unzip -l #{D}/t.zip")
sh("7z l #{D}/t.7z")
sh("tar tvf #{D}/t.tar.gz")
# 1 つだけ取り出す
sh("unzip -q -d #{D}/x_one #{D}/t.zip src/text.txt")
check(File.exist?(D + "/x_one/src/text.txt") && File.read(D + "/x_one/src/text.txt") == txt, "unzip: one entry")
# 壊れたもの
b = File.read(D + "/t.tar.gz")
b[b.size / 2] = (b[b.size / 2].ord ^ 0x55).chr
File.write(D + "/bad.tar.gz", b)
r = system("tar xzf #{D}/bad.tar.gz -C #{D}/x_bad")
check(!r, "a damaged .tar.gz is refused")

say("#{$fail == 0 ? 'ALL OK' : "#{$fail} FAILED"}")
File.write(D + "/result.txt", $log.join("\n") + "\n")
