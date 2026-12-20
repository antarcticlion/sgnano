class IO
  SEEK_SET = 0
  SEEK_CUR = 1
  SEEK_END = 2
  def read(n = nil) = __read(n)
  def readpartial(n) = (s = __read(n)) ? s : raise(EOFError, 'end of file reached')
  def readline(*a) = (l = gets(*a)) ? l : raise(EOFError, 'end of file reached')
  def readchar = (c = getc) ? c : raise(EOFError, 'end of file reached')
  def readbyte = (b = getbyte) ? b : raise(EOFError, 'end of file reached')
  def readlines(sep = "\n")
    r = []
    while (l = gets(sep)); r << l; end
    r
  end
  def each_line(sep = "\n")
    while (l = gets(sep)); yield l; end
    self
  end
  alias each each_line
  def each_byte
    while (c = getbyte); yield c; end
    self
  end
  def each_char
    while (c = getc); yield c; end
    self
  end
  def write(*a) = a.sum(0) { |x| __write(x.to_s) }
  def print(*a)
    a.each { |x| __write(x.to_s) }
    nil
  end
  def puts(*a)
    return __write("\n") && nil if a.empty?
    a.flatten.each do |x|
      s = x.nil? ? '' : x.to_s
      __write(s)
      __write("\n") unless s.end_with?("\n")
    end
    nil
  end
  def p(*a)
    a.each { |x| __write(x.inspect + "\n") }
    a.size <= 1 ? a[0] : a
  end
  def <<(x)
    __write(x.to_s)
    self
  end
  def putc(c)
    __write(c.is_a?(Integer) ? (c & 255).chr : c.to_s[0])
    c
  end
  def rewind
    seek(0)
    0
  end
  def tell = pos
  def pos=(n)
    seek(n)
    n
  end
  def eof = eof?
  def sync = true
  def sync=(v)
    v
  end
  def binmode = self
  def to_io = self
end
class File < IO
  SEPARATOR = '/'
  def self.open(path, mode = 'r')
    f = __open(path, mode)
    return f unless block_given?
    begin
      yield f
    ensure
      f.close
    end
  end
  def self.new(path, mode = 'r') = __open(path, mode)
  def self.read(path) = open(path, 'rb') { |f| f.read }
  def self.binread(path) = read(path)
  def self.write(path, s) = open(path, 'wb') { |f| f.write(s) }
  def self.binwrite(path, s) = write(path, s)
  def self.readlines(path, sep = "\n") = open(path) { |f| f.readlines(sep) }
  def self.foreach(path, sep = "\n", &b)
    open(path) { |f| f.each_line(sep, &b) }
    nil
  end
  def self.exist?(p) = !__stat(p).nil?
  def self.file?(p) = (s = __stat(p)) ? !s[0] : false
  def self.directory?(p) = (s = __stat(p)) ? s[0] : false
  def self.size(p) = (s = __stat(p)) ? s[1] : raise(Errno::ENOENT, "No such file or directory @ #{p}")
  def self.size?(p) = (s = __stat(p)) && s[1] > 0 ? s[1] : nil
  def self.zero?(p) = (s = __stat(p)) ? s[1] == 0 && !s[0] : false
  def self.empty?(p) = zero?(p)
  def self.delete(*ps)
    ps.each { |p| __delete(p) }
    ps.size
  end
  def self.unlink(*ps) = delete(*ps)
  def self.rename(a, b) = __rename(a, b)
  ATTR_READONLY = 0x01
  ATTR_HIDDEN = 0x02
  ATTR_SYSTEM = 0x04
  ATTR_DIRECTORY = 0x10
  ATTR_ARCHIVE = 0x20
  class Stat
    include Comparable
    def initialize(a) = @a = a
    def directory? = @a[0]
    def file? = !@a[0]
    def ftype = @a[0] ? 'directory' : 'file'
    def size = @a[1]
    def size? = @a[1] > 0 ? @a[1] : nil
    def zero? = !@a[0] && @a[1] == 0
    def attributes = @a[2]
    def readonly? = @a[2] & 1 != 0
    def hidden? = @a[2] & 2 != 0
    def system? = @a[2] & 4 != 0
    def archive? = @a[2] & 0x20 != 0
    def readable? = true
    def writable? = @a[2] & 1 == 0
    def executable? = @a[0]
    def mode = (@a[0] ? 0o40755 : 0o100644) & ~(@a[2] & 1 != 0 ? 0o222 : 0)
    def mtime = @a[3]
    def ctime = @a[4]
    def birthtime = @a[4]
    def atime = @a[5]
    def <=>(o) = mtime <=> o.mtime
    def inspect = "#<File::Stat size=#{size}, attributes=0x#{format('%02x', attributes)}, mtime=#{mtime}>"
  end
  def self.stat(p) = Stat.new(__stat(p) || raise(Errno::ENOENT, "No such file or directory @ rb_file_s_stat - #{p}"))
  def self.lstat(p) = stat(p)
  def self.mtime(p) = stat(p).mtime
  def self.atime(p) = stat(p).atime
  def self.ctime(p) = stat(p).ctime
  def self.birthtime(p) = stat(p).birthtime
  def self.readable?(p) = exist?(p)
  def self.writable?(p) = (s = __stat(p)) ? s[2] & 1 == 0 : false
  def self.executable?(p) = directory?(p)
  def self.attributes(p) = stat(p).attributes
  def self.set_attributes(p, a)
    __set_attr(p, a)
    a
  end
  def self.chmod(mode, *ps)
    ps.each { |p| a = attributes(p); __set_attr(p, mode & 0o200 == 0 ? a | 1 : a & ~1) }
    ps.size
  end
  def stat = File.stat(path)
  def mtime = stat.mtime
  def atime = stat.atime
  def ctime = stat.ctime
  def birthtime = stat.birthtime
  def chmod(mode) = File.chmod(mode, path)
  def self.join(*parts)
    s = ''
    parts.flatten.each do |x|
      x = x.to_s
      if s.empty? then s = x.dup
      else
        s = s.chomp('/') while s.end_with?('/')
        x = x[1..] while x.start_with?('/')
        s = s + '/' + x
      end
    end
    s
  end
end
class Dir
  def self.entries(p) = ['.', '..'] + __entries(p)
  def self.children(p) = __entries(p)
  def self.each_child(p, &b)
    __entries(p).each(&b)
    nil
  end
  def self.exist?(p) = File.directory?(p)
  def self.empty?(p) = File.directory?(p) && __entries(p).empty?
  def self.getwd = pwd
  def self.delete(p) = rmdir(p)
  def self.unlink(p) = rmdir(p)
  def self.chdir(p = nil)
    p ||= pwd[0, 3]
    return __chdir(p) unless block_given?
    old = pwd
    __chdir(p)
    begin
      yield p
    ensure
      __chdir(old)
    end
  end
end
STDIN = IO.__std(0)
STDOUT = IO.__std(1)
STDERR = IO.__std(2)
$stdin = STDIN
$stdout = STDOUT
$stderr = STDERR
module Kernel
  def gets(*a) = $stdin.gets(*a)
end
