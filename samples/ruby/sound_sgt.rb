# Play an SGT file with the built-in sequencer (2026-10-29, ABI 1.5).
# Sound.play accepts SMF (.mid / .smf) and SGT (.sgt).  SGT uses four tracks on four ports.
# Keys: Space pause/resume, + / - tempo, r restart, q quit.  ESC stops the program.
path = "NOISE_ROCK.SGT"
path = "A:/NOISE_ROCK.SGT" unless File.exist?(path)
raise "NOISE_ROCK.SGT was not found" unless File.exist?(path)

Sound.play(path)
puts format("SGT: %s  %d ms", path, Sound.length)
tempo = 100
last = -1
while Sound.playing?
  k = Machine.key
  case k
  when 32 then Sound.paused? ? Sound.resume : Sound.pause
  when 43 then tempo = [tempo + 10, 400].min; Sound.tempo(tempo)       # +
  when 45 then tempo = [tempo - 10, 25].max; Sound.tempo(tempo)        # -
  when 114 then Sound.play(path)                                       # r
  when 113 then break                                                  # q
  end
  s = Sound.position / 1000
  if s != last
    last = s
    puts format("%3d / %d s  tempo %d%%%s", s, Sound.length / 1000, tempo,
                Sound.paused? ? "  (paused)" : "")
  end
  Machine.vsync
end
Sound.stop
puts "done"
