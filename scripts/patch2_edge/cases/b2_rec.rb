# B-2 infinite recursion (SystemStackError)
def rec(n)
  rec(n + 1)
end
puts "[B2-REC] starting..."
rec(0)
