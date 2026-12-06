Machine.Mode = 3
Machine.VSync 1
Machine.VSync(2)
Machine.PSet 1, 2, 3
Machine.Line 0, 0, 10, 10, 5
X = Machine.PGet(1, 2) + Machine.Ms
Machine.TextColor 7, 0
PRINT Machine.KEY_F12; Machine.TEXT_CLEAR; Machine.VideoInfo("frames")
Machine.LrObj 0, 10, 20, 1, 16, 16
Machine.FbVisible = 0
Sound.Play "CDE"
Dim S As Sound
Dim M As Machine
M.Cls
Y = Machine
Z = Machine.Lowres.Width
Machine.WritePage = Machine.DispPage
