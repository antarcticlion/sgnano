10 REM sgnano test: Machine class (screen + HID)
20 Machine.Mode = 2
30 Machine.Cls 0
40 PRINT "MODE"; Machine.Mode; Machine.Width; Machine.Height; Machine.Bits
50 FOR X = 0 TO 639
60   Y = INT(240 + SIN(X / 40) * 100)
70   Machine.PSet X, Y, Machine.RGB(0, 255, 255)
80 NEXT X
90 Machine.Line 0, 0, 639, 479, Machine.RGB(255, 128, 0)
100 Machine.Rect 20, 20, 200, 100, Machine.RGB(0, 255, 0)
110 Machine.FillRect 40, 40, 160, 60, Machine.RGB(0, 0, 128)
120 PRINT "PADS"; Machine.PadCount
130 FOR I = 0 TO 3
140   IF Machine.PadConnected(I) THEN PRINT "PAD"; I; Machine.PadVid(I); Machine.PadPid(I); Machine.PadButtons(I); Machine.PadHat(I); Machine.PadAxis(I, 0); Machine.PadAxis(I, 1)
150 NEXT I
160 PRINT "MOUSE"; Machine.MouseConnected; Machine.MouseX; Machine.MouseY; Machine.MouseButtons; Machine.MouseWheel
170 PRINT "TABLET"; Machine.TabletConnected; Machine.TabletName; Machine.TabletX; Machine.TabletY; Machine.TabletPressure
180 PRINT "KEYBOARD"; Machine.Keyboard
190 Machine.WaitFrames 60
200 PRINT "DONE"
