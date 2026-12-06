# 見つからない require は LoadError（2026-11-02）
begin
  require "S:/shtest/no_such_file"
  raise "no LoadError"
rescue LoadError
  puts "LoadError ok"
end
