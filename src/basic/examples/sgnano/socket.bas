10 REM sgnano test: TCP Socket class (HTTP GET)
20 Dim S As New Socket
30 S.Timeout = 5000
40 R = S.Connect("example.com", 80)
50 IF R = 0 THEN PRINT "CONNECT: "; S.Error
60 IF R = 0 THEN GOTO 200
70 S.WriteLine "GET / HTTP/1.0"
80 S.WriteLine "Host: example.com"
90 S.WriteLine ""
100 FOR I = 1 TO 10
110   L$ = S.ReadLine()
120   IF L$ = "" THEN GOTO 150
130   PRINT L$
140 NEXT I
150 S.Close
160 GOTO 210
200 PRINT "CONNECT FAILED"
210 PRINT "DONE"
