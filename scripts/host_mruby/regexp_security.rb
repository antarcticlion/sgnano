# Onigmo security regressions (host only, 2026-10-28). These build large patterns, so do not run on the device.
# CVE-2026-89078 / 93577 / 97229 / 110264: a bad pattern must raise, not crash or hang.
bad = false
check = ->(name, ok) { puts((ok ? "ok  " : "NG  ") + name); bad = true unless ok }

def regexp_error?(pattern)
  Regexp.new(pattern)
  false
rescue RegexpError
  true
end

check.call("too many range repeat", regexp_error?("(?:a){0,100}" * 33000))
check.call("too many null check", regexp_error?("(?:(?:a)?|(?:b)?)*" * 33000))
check.call("unmatched parenthesis", regexp_error?("a|("))
check.call("too big repeat range", regexp_error?("|{1000000}"))

# A nested repeat that used to overflow the compiled size must not crash; it may compile or raise.
begin
  r = Regexp.new("(?:.{90000,}){90000}")
  m = r.match("x" * 10)
  check.call("compiled size overflow", m.nil?)
rescue RegexpError
  check.call("compiled size overflow", true)
end

puts(bad ? "regexp security: NG" : "regexp security: all ok")
