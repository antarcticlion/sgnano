class Socket
  def self.tcp(host, port, timeout: 10)
    s = TCPSocket.new(host, port, timeout)
    return s unless block_given?
    begin
      yield s
    ensure
      s.close unless s.closed?
    end
  end
end
