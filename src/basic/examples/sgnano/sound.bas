10 REM sgnano test: direct tone ports through the Sound class
20 Sound.Open
30 PRINT "CHANNELS="; Sound.Channels
40 Sound.Wave 0, 3
50 Sound.Adsr 0, 0, 40, 100, 40
60 Sound.Volume 0, 100
70 Sound.Master 110
80 Sound.NoteOn 0, 69, 110
90 FOR I = 1 TO 4000000: NEXT I
100 Sound.NoteOff 0
110 Sound.AllOff
120 PRINT "OPENED="; Sound.Opened
130 REM BGM:  Sound.Play "A:/SONG.MID"
140 REM SFX:  Sound.Sfx "A:/CLICK.MID", 1
150 REM PCM:  Sound.PcmOpen 22050, 1
160 REM       Sound.PcmPlay 0, "A:/SAMPLE.RAW", 0, 22050, 255, 255
