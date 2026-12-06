Sub Inc(ByRef x As Integer, ByVal n As Integer)
    x = x + n
End Sub

Function Fact(n As Integer) As Integer
    If n <= 1 Then Fact = 1: Exit Function
    Fact = n * Fact(n - 1)
End Function

Type Point
    X As Integer
    Y As Integer
    Label As String
End Type

Class Counter
    Public Value As Integer

    Private Sub Class_Initialize()
        Value = 10
    End Sub

    Public Sub Add(ByVal n As Integer)
        Value = Value + n
    End Sub

    Public Function Get() As Integer
        Get = Value
    End Function

    Function Twice() As Integer
        Twice = Me.Value * 2
        Return Me.Value * 2
    End Function
End Class

Dim A As Integer
A = 10
Inc A, 5
Inc(A, 2)
Call Inc(A, 1)
PRINT A; Fact(5)
Dim P As Point
P.X = 3
P.Y = 4
P.Label = "P"
PRINT P.Label; P.X; P.Y
Dim Q(10) As Point
Dim C As New Counter
C.Add 5
C.Add(5)
Call C.Add(5)
PRINT C.Get(); C.Value; C.Twice()
Set D = New Counter
Set D = Nothing
Dim E() As Integer
ReDim E(3)
E(1) = 7
ReDim Preserve E(5)
PRINT LBound(E); UBound(E); E(1); UBound(E, 1)
PRINT TypeName(C); VarType(C)
Inc P.X, 1
Inc E(1), 1
Dim S As String, V As Variant, I2 As Long, B As Boolean
DIM o AS OBJECT
x = NOTHING
END
