# sgnano の S: の更新を元に戻す（2026-11-28）。install.rb が取った控え（このフォルダの backup/ の下のいちばん新しいもの）から S: へ戻す。
# BACKUP.txt の K の行（控えたファイル）は控えの ZIP（S: のフォルダごと）から書き戻し、N の行（更新で新しく入ったファイル）は S: から消す。
# 中身は Machine::Archive がファイルからファイルへ C の側で流す（展開のとき ZIP の CRC32 を確かめる）

A = Machine::Archive

def say(s) puts s end
def hex32(c) format("%04x%04x", (c >> 16) & 0xFFFF, c & 0xFFFF) end
def mkdir_p(path)
  parts = path.split("/")
  cur = parts.shift
  parts.each do |p|
    next if p.empty?
    cur = cur + "/" + p
    Dir.mkdir(cur) unless File.directory?(cur)
  end
end
def zip_name(dir) dir.split("/").join("_") + ".zip" end
def zip_crcs(zip)
  h = {}
  A.list(zip).each { |e| h[e[:name]] = [e[:size], hex32(e[:crc])] unless e[:dir] }
  h
end

class RestoreStop < StandardError; end
def fail_out(msg) raise RestoreStop, msg end

def main
  here = Dir.pwd
  say "sgnano S: update - restore"
  fail_out("外部のドライブから走らせてください / run this from an external drive (not S:)") if here[0, 2].upcase == "S:"
  broot = File.join(here, "backup")
  fail_out("控えがありません / no backup folder: " + broot) unless File.directory?(broot)
  dirs = Dir.entries(broot).select { |d| d != "." && d != ".." && File.file?(File.join(broot, d, "BACKUP.txt")) }.sort
  fail_out("控えがありません / no backup in " + broot) if dirs.empty?
  bdir = File.join(broot, dirs[-1])
  say "控え / backup: " + bdir
  keep = {}                         # S: のフォルダ -> [[名前, 大きさ, CRC], ...]
  drop = []
  File.read(File.join(bdir, "BACKUP.txt")).each_line do |l|
    l = l.chomp
    next if l.empty? || l.start_with?("#")
    it = l.split("\t")
    if it[0] == "K"
      (keep[File.dirname(it[1])] ||= []) << [File.basename(it[1]), it[2].to_i, it[3]]
    else
      drop << it[1]
    end
  end
  # 控えがそろっているか（そろわなければ S: に触らない）
  keep.each do |dir, files|
    zip = File.join(bdir, zip_name(dir))
    fail_out("控えが見つかりません / missing in the backup: " + zip_name(dir)) unless File.exist?(zip)
    have = zip_crcs(zip)
    files.each { |n, s, c| fail_out("控えと合いません / backup mismatch: " + dir + "/" + n) unless have[n] == [s, c] }
  end
  nk = 0
  keep.each_value { |f| nk += f.size }
  say "書き戻し " + nk.to_s + " 本、消す " + drop.size.to_s + " 本 / restore " + nk.to_s + ", remove " + drop.size.to_s
  say "Y で戻す、ほかのキーでやめる / Y to restore, any other key to cancel"
  k = Machine.wait_key
  unless k == "y".ord || k == "Y".ord
    say "やめました / cancelled"
    return
  end
  bad = 0
  # 先に消してから展開する（新旧の両方の空きが要らないように。install.rb と同じ、2026-11-28）。更新で新しく入ったものも先に消す
  drop.each { |p| File.delete("S:/" + p) if File.exist?("S:/" + p) rescue nil }
  keep.each do |dir, files|
    begin
      mkdir_p("S:/" + dir)
      files.each { |n, s, c| p = "S:/" + dir + "/" + n; File.delete(p) if File.exist?(p) }
      A.extract(File.join(bdir, zip_name(dir)), "S:/" + dir)
      say "    OK  restore " + dir + " (" + files.size.to_s + ")"
    rescue => e
      bad += 1
      say "    NG  restore " + dir + " (" + e.message + ")"
    end
  end
  drop.each do |p|
    begin
      File.delete("S:/" + p) if File.exist?("S:/" + p)
      ok = !File.exist?("S:/" + p)
    rescue
      ok = false
    end
    bad += 1 unless ok
    say "    " + (ok ? "OK  " : "NG  ") + "remove  " + p
  end
  say bad == 0 ? "終わりました。本体を再起動してください（Shift+F12）/ done, restart (Shift+F12)" : bad.to_s + " 件が失敗しました / " + bad.to_s + " failed"
  say "何かキーで終わる / press a key"
  Machine.wait_key
end

begin
  main
rescue RestoreStop => e
  say ""
  say "** " + e.message
  say "S: は変えていません / S: was not changed."
  say "何かキーで終わる / press a key"
  Machine.wait_key
end
