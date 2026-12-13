# sgnano の S: の更新インストーラ（2026-11-28、ユーザー指示: Ruby で、外部のドライブに置いて使い、控えは外部のドライブに必ず取る）
#
# 使い方: このフォルダ（install.rb・restore.rb・MANIFEST.txt・update/）を USB メモリなどの外部のドライブに写し、ファイラーで install.rb を Enter。
#   1. update/ の ZIP（S: のフォルダごとに 1 つ、無圧縮）を、このフォルダの work/ へ一度展開して確かめる（展開のとき ZIP の CRC32 を確かめる。
#      大きさと CRC32 は MANIFEST.txt とも照らし合わせる）。合わなければ何も書かずに止める
#   2. S: の空きが足りるかを確かめる（S: の空きは少ないので、ファイルの置き換えで増える分だけを数える）
#   3. 上書きする S: のファイルを、このフォルダの backup/<版>_<日時>/<フォルダ>.zip に控える（控えられなければ S: に触らずに止める）
#   4. ZIP を S: のフォルダへ展開する
#   5. S: に入ったものを work/ に ZIP にして CRC32 を照らし合わせ、結果を画面・S:/SystemLogs/install_<版>.txt・控えのフォルダに残す
# 元に戻すときは、同じフォルダの restore.rb を Enter。
# 中身はみな Machine::Archive がファイルからファイルへ C の側で流す（Ruby のヒープに大きなデータを持たない。持つと PSRAM の連続した空きが
# 割れて、800KB のファイルを開けなくなった。2026-11-28）。mruby に exit と正規表現のリテラルは無い

A = Machine::Archive

def say(s) puts s end

def hex32(c) format("%04x%04x", (c >> 16) & 0xFFFF, c & 0xFFFF) end   # 32 ビットの整数（負のこともある）を 8 桁の 16 進に

def mkdir_p(path)
  parts = path.split("/")
  cur = parts.shift            # "S:" や "B:"
  parts.each do |p|
    next if p.empty?
    cur = cur + "/" + p
    Dir.mkdir(cur) unless File.directory?(cur)
  end
end

def rm_rf(path)
  return unless File.exist?(path)
  if File.directory?(path)
    Dir.entries(path).each { |e| rm_rf(File.join(path, e)) unless e == "." || e == ".." }
    Dir.rmdir(path)
  else
    File.delete(path)
  end
end

def clusters(bytes) (bytes + 4095) / 4096 end
def zip_name(dir) dir.split("/").join("_") + ".zip" end

# S:/<dir> 配下の全ファイルを { フォルダ相対パス => [ファイル名, ...] } で返す
def list_tree_files(rel_dir, out = {})
  full = "S:/" + rel_dir
  return out unless File.directory?(full)
  Dir.entries(full).sort.each do |e|
    next if e == "." || e == ".."
    p = full + "/" + e
    if File.directory?(p)
      list_tree_files(rel_dir + "/" + e, out)
    else
      (out[rel_dir] ||= []) << e
    end
  end
  out
end

def under_purge?(dir, purges)
  purges.any? { |p| dir == p || dir.start_with?(p + "/") }
end

# ZIP の中の名前 -> [大きさ, CRC32 の 16 進]
def zip_crcs(zip)
  h = {}
  A.list(zip).each { |e| h[e[:name]] = [e[:size], hex32(e[:crc])] unless e[:dir] }
  h
end

class InstallStop < StandardError; end
def fail_out(msg) raise InstallStop, msg end

def main
  here = Dir.pwd
  rel = "update"
  entries = []
  purges = []
  man_path = File.join(here, "MANIFEST.txt")
  fail_out("MANIFEST.txt がありません / MANIFEST.txt is missing: " + man_path) unless File.exist?(man_path)
  File.read(man_path).each_line do |l|
    l = l.chomp
    next if l.empty?
    if l.start_with?("#")
      rel = l[10, l.size - 10].strip if l.start_with?("# release ")
      purges << l[8, l.size - 8].strip if l.start_with?("# purge ")
      next
    end
    path, size, crc = l.split("\t")
    entries << [path, size.to_i, crc.downcase]
  end
  groups = {}                       # S: のフォルダ -> [[名前, 大きさ, CRC], ...]
  entries.each do |path, size, crc|
    (groups[File.dirname(path)] ||= []) << [File.basename(path), size, crc]
  end

  say "sgnano S: update installer  (" + rel + ")"
  say "フォルダ / folder: " + here
  say ""
  if here[0, 2].upcase == "S:"
    fail_out("外部のドライブ（USB メモリなど）に写してから走らせてください / run this from an external drive (not S:)")
  end

  # 1. 確かめる（work/ へ展開して CRC を確かめる）
  say "1/5 ファイルを確かめています / checking the files (" + entries.size.to_s + ")"
  work = File.join(here, "work")
  rm_rf(work)
  groups.each do |dir, files|
    zip = File.join(here, "update", zip_name(dir))
    fail_out("見つかりません / missing: update/" + zip_name(dir)) unless File.exist?(zip)
    have = zip_crcs(zip)
    files.each do |name, size, crc|
      fail_out("ZIP に入っていません / not in the ZIP: " + dir + "/" + name) unless have[name]
      fail_out("MANIFEST と合いません / does not match MANIFEST: " + dir + "/" + name) unless have[name] == [size, crc]
    end
    begin
      mkdir_p(File.join(work, dir))
      A.extract(zip, File.join(work, dir))
    rescue => e
      fail_out("ZIP が壊れています / the ZIP is broken: update/" + zip_name(dir) + " (" + e.message + ")")
    end
    files.each do |name, size, crc|
      fail_out("展開したものの大きさが違います / wrong size: " + dir + "/" + name) unless File.size(File.join(work, dir, name)) == size
    end
  end
  rm_rf(work)
  say "    OK"

  # 2. S: の空き（置き換え・整理で増える分だけ）
  need = 0
  existing = 0
  purge_trees = {}
  purges.each do |pdir|
    tree = list_tree_files(pdir)
    purge_trees[pdir] = tree
    tree.each do |sdir, fnames|
      fnames.each do |fn|
        need -= clusters(File.size("S:/" + sdir + "/" + fn))
      end
    end
  end
  groups.each do |dir, files|
    in_p = under_purge?(dir, purges)
    need += 1 unless File.directory?("S:/" + dir)      # 新しいフォルダ
    files.each do |name, size, crc|
      dst = "S:/" + dir + "/" + name
      old = (!in_p && File.exist?(dst)) ? File.size(dst) : nil
      existing += 1 if old
      need += clusters(size) - (old ? clusters(old) : 0)
    end
  end
  free = SystemDrive.free_bytes / 4096
  say "2/5 S: の空き / free on S:: " + free.to_s + " clusters (4KB), 増える分 / more needed: " + (need > 0 ? need : 0).to_s
  fail_out("S: の空きが足りません / not enough space on S:") if need > free

  say ""
  say "上書き " + existing.to_s + " 本、新しく " + (entries.size - existing).to_s + " 本 / replace " +
      existing.to_s + ", add " + (entries.size - existing).to_s
  say "入れる間は ESC で止めないでください / do not press ESC while installing"
  say "Y で入れる、ほかのキーでやめる / Y to install, any other key to cancel"
  k = Machine.wait_key
  unless k == "y".ord || k == "Y".ord
    say "やめました / cancelled"
    return
  end

  # 3. 控え（外部のドライブ）
  stamp = Time.now.strftime("%Y%m%d_%H%M%S")
  bdir = File.join(here, "backup", rel + "_" + stamp)
  say "3/5 控えを取っています / backing up to " + bdir
  mkdir_p(bdir)
  blog = []
  nback = 0
  purged_set = {}
  # purge 対象のフォルダは中身をすべてサブフォルダ単位で控える
  purges.each do |pdir|
    purge_trees[pdir].each do |sdir, fnames|
      olds = fnames.map { |fn| "S:/" + sdir + "/" + fn }
      next if olds.empty?
      bzip = File.join(bdir, zip_name(sdir))
      begin
        A.create(bzip, olds, A::STORE)
        got = zip_crcs(bzip)
      rescue => e
        fail_out("控えを取れません / backup failed: " + sdir + " (" + e.message + ")")
      end
      olds.each do |p|
        name = File.basename(p)
        fail_out("控えに入っていません / missing in the backup: " + sdir + "/" + name) unless got[name] && got[name][0] == File.size(p)
        relp = sdir + "/" + name
        purged_set[relp] = true
        blog << "K\t" + relp + "\t" + got[name][0].to_s + "\t" + got[name][1]
        nback += 1
      end
    end
  end
  groups.each do |dir, files|
    if under_purge?(dir, purges)
      files.each do |name, s, c|
        relp = dir + "/" + name
        blog << "N\t" + relp unless purged_set[relp]
      end
      next
    end
    olds = files.map { |name, s, c| "S:/" + dir + "/" + name }.select { |p| File.exist?(p) }
    files.each { |name, s, c| blog << "N\t" + dir + "/" + name unless File.exist?("S:/" + dir + "/" + name) }
    next if olds.empty?
    bzip = File.join(bdir, zip_name(dir))
    begin
      A.create(bzip, olds, A::STORE)
      got = zip_crcs(bzip)
    rescue => e
      fail_out("控えを取れません / backup failed: " + dir + " (" + e.message + ")")
    end
    olds.each do |p|
      name = File.basename(p)
      fail_out("控えに入っていません / missing in the backup: " + dir + "/" + name) unless got[name] && got[name][0] == File.size(p)
      blog << "K\t" + dir + "/" + name + "\t" + got[name][0].to_s + "\t" + got[name][1]
      nback += 1
    end
  end
  File.write(File.join(bdir, "BACKUP.txt"), "# backup " + rel + " " + stamp + "\n" + blog.join("\n") + "\n")
  say "    OK (" + nback.to_s + " files)"

  # 4. S: へ。フォルダごとに、置き換えるファイルを先に消してから展開する（展開は新しいファイルを書き終えてから古いものと入れ替えるので、
  # 書いている間は新旧の両方の空きが要り、S: の空きが少ないと 810KB の locales.7z が入らなかった。2026-11-28）。
  # 空きが減る分の小さいフォルダから
  say "4/5 S: へ入れています / installing"
  errs = []
  # purge 対象のフォルダを先に空にして空きを確保する
  purges.each do |pdir|
    begin
      rm_rf("S:/" + pdir)
      mkdir_p("S:/" + pdir)
    rescue => e
      errs << pdir + " (purge): " + e.message
    end
  end
  order = groups.keys.sort_by do |dir|
    groups[dir].map { |name, size, crc| p = "S:/" + dir + "/" + name; clusters(size) - (File.exist?(p) ? clusters(File.size(p)) : 0) }.inject(0) { |a, b| a + b }
  end
  # 失敗したフォルダは 1 秒おいて 3 回まで（restore.rb で S: に書いた直後に走らせたとき、S: のフォルダを見る所で一時的に
  # Input/output error になったことがある。2026-11-28、原因は未調査）
  order.each do |dir|
    files = groups[dir]
    last = nil
    3.times do |try|
      if try > 0
        t0 = Machine.ms
        Machine.vsync while Machine.ms - t0 < 1000
      end
      begin
        mkdir_p("S:/" + dir)
        files.each { |name, size, crc| p = "S:/" + dir + "/" + name; File.delete(p) if File.exist?(p) }
        A.extract(File.join(here, "update", zip_name(dir)), "S:/" + dir)
        last = nil
        break
      rescue => e
        last = e.message
      end
    end
    errs << dir + ": " + last if last
  end

  # 5. 照らし合わせ（S: のファイルを work/ に ZIP にして CRC を見る）
  say "5/5 照らし合わせています / verifying"
  log = []
  bad = 0
  mkdir_p(work)
  groups.each do |dir, files|
    paths = files.map { |name, s, c| "S:/" + dir + "/" + name }.select { |p| File.exist?(p) }
    got = {}
    begin
      unless paths.empty?
        cz = File.join(work, zip_name(dir))
        A.create(cz, paths, A::STORE)
        got = zip_crcs(cz)
      end
    rescue => e
      errs << dir + " (verify): " + e.message
    end
    files.each do |name, size, crc|
      ok = got[name] == [size, crc]
      bad += 1 unless ok
      log << (ok ? "OK  " : "NG  ") + dir + "/" + name
    end
  end
  rm_rf(work)
  log.each { |l| say "    " + l } if bad != 0
  errs.each { |l| say "    ERR " + l }
  text = "# install " + rel + " " + stamp + "\n# from " + here + "\n# backup " + bdir + "\n" + log.join("\n") + "\n" +
         errs.map { |l| "ERR " + l }.join("\n") + "\n"
  begin
    File.write("S:/SystemLogs/install_" + rel + ".txt", text)
  rescue
  end
  File.write(File.join(bdir, "INSTALL.txt"), text)
  if bad == 0 && errs.empty?
    say "終わりました（" + entries.size.to_s + " 本）/ done (" + entries.size.to_s + " files)"
    say "本体を再起動してください（Shift+F12）/ restart (Shift+F12)"
  else
    say bad.to_s + " 本が合いません / " + bad.to_s + " files do not match"
    say "restore.rb で元に戻せます / run restore.rb to undo"
  end
  say "何かキーで終わる / press a key"
  Machine.wait_key
end

begin
  main
rescue InstallStop => e
  say ""
  say "** " + e.message
  say "S: は変えていません / S: was not changed."
  say "何かキーで終わる / press a key"
  Machine.wait_key
end
