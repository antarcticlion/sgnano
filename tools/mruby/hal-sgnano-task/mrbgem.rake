# sgnano の mruby-task の HAL（試作、2026-10-16）。関数そのもの（mrb_hal_task_init など）はファームの側で書いて、リンクのときに合わせる
MRuby::Gem::Specification.new('hal-sgnano-task') do |spec|
  spec.license = 'MIT'
  spec.authors = 'sgnano'
  spec.summary = 'mruby-task HAL for sgnano (RP2350B); the functions live in the firmware'
  spec.add_dependency 'mruby-task', core: 'mruby-task'
end
