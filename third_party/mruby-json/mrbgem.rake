require "#{MRUBY_ROOT}/lib/mruby/source"

MRuby::Gem::Specification.new('mruby-json') do |spec|
  spec.license = 'MIT'
  spec.authors = 'mattn'
  spec.cc.defines << 'JSON_FIXED_NUMBER'
  # sgnano: parson のファイル入出力（fopen/fputs）を外す。MRB_NO_STDIO と組むため
  spec.cc.defines << 'MRB_DISABLE_STDIO'
end
