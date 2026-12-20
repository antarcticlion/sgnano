"""乱数で C プログラムを作る（2026-12-18、sgcc の最適化の段の突き合わせ用）。

未定義の動作を避ける（シフトの数は幅の中・除数は 0 でない・添字は範囲内・符号つきの
計算は符号なしで行ってから戻す）。int の幅に依る値はターゲットごとに変わるので、同じ
ターゲットの -O0 と比べる。出力は変数のチェックサムの列。"""
import random

TY = ["signed char", "unsigned char", "short", "unsigned short", "int",
      "unsigned int", "long", "unsigned long"]


class Gen:
    def __init__(self, seed, ll=False):
        self.r = random.Random(seed)
        self.ll = ll
        self.ty = TY + (["long long", "unsigned long long"] if ll else [])
        self.out = []
        self.loc = []
        self.depth = 0
        self.nl = 0
        self.funcs = []

    def const(self):
        r = self.r
        v = r.choice([0, 1, 2, 3, 4, 5, 7, 8, 10, 15, 16, 31, 63, 100, 127, 128,
                      129, 200, 255, 256, 257, 1000, 4095, 4096, 32767,
                      r.randrange(32768)])
        s = r.choice(["", "", "", "u", "L", "UL"])
        if r.random() < .25:
            return "(-%d%s)" % (v, s)
        if s in ("L", "UL") and r.random() < .5:
            v = r.choice([65535, 65536, 0x12345678, 0x7fffffff, r.randrange(1 << 31)])
        return "%d%s" % (v, s)

    def lv(self):
        r = self.r
        k = r.random()
        if self.loc and k < .5:
            return r.choice(self.loc)
        if k < .65:
            return "g%d" % r.randrange(len(self.ty))
        if k < .8:
            return "ga%d[%s & 7]" % (r.randrange(3), self.ex(3))
        if k < .85:
            return "ga%d[%d]" % (r.randrange(3), r.randrange(8))
        if k < .93:
            return "%s.%s" % (r.choice(["gs", "ps->in", "gsa[%d]" % r.randrange(3)]),
                              r.choice(["a", "b", "c", "d"]))
        return r.choice(["ps->x", "ps->bf", "ps->bs", "(*pi)", "(*(pc + 3))"])

    def rv(self):
        return self.lv() if self.r.random() < .65 else self.const()

    def ex(self, d=0):
        r = self.r
        if d >= 4 or r.random() < .2 + d * .1:
            return self.rv()
        k = r.randrange(22)
        a, b = self.ex(d + 1), self.ex(d + 1)
        ut = r.choice(["unsigned int", "unsigned long"])
        if k < 6:
            op = r.choice("+-*&|^")
            return "((%s)(%s) %s (%s)(%s))" % (ut, a, op, ut, b)
        if k < 8:
            return "((%s) %s (%s))" % (a, r.choice("&|^"), b)
        if k < 10:
            return "((%s)(%s) %s (int)(%s & %d))" % (ut, a, r.choice(["<<", ">>"]), b,
                                                    r.choice([7, 15]))
        if k == 10:
            return "((%s)(%s) %s %d)" % (ut, a, r.choice(["<<", ">>", "*", "/", "%"]),
                                         r.choice([1, 2, 3, 4, 7, 8, 10]))
        if k < 12:
            return "((%s)(%s) %s ((%s)(%s) | 1u))" % (ut, a, r.choice("/%"), ut, b)
        if k < 13:
            return "((long)(short)(%s) %s %s)" % (a, r.choice("/%"),
                                                  r.choice(["3L", "-5L", "16L", "100L", "8L"]))
        if k < 15:
            return "(%s %s %s)" % (a, r.choice(["<", ">", "<=", ">=", "==", "!="]), b)
        if k < 16:
            return "(%s %s %s)" % (a, r.choice(["&&", "||"]), b)
        if k < 17:
            return "(%s ? %s : %s)" % (a, b, self.ex(d + 1))
        if k < 18:
            return "(%s(%s))" % (r.choice(["~", "!", "!!", "-(unsigned)"]), a)
        if k < 20:
            return "((%s)(%s))" % (r.choice(self.ty), a)
        # 式の中では代入も呼び出しもしない（評価の順が決まっておらず、正しい処理系どうし
        # でも結果が変わる。はじめは入れていて M33 の誤りに見えた）
        return "(%s, %s)" % (a, b)

    def w(self, s):
        self.out.append("  " * (self.depth + 1) + s)

    def stmt(self):
        r = self.r
        if self.depth > 3:
            return self.assign()
        k = r.randrange(16)
        if k < 7:
            self.assign()
        elif k < 10:
            self.w("if (%s) {" % self.ex())
            self.block(2)
            if r.random() < .5:
                self.w("} else {")
                self.block(2)
            self.w("}")
        elif k < 12 and self.depth < 2:
            v = "i%d" % self.nl
            self.nl += 1
            form = r.randrange(3)
            n = r.randrange(1, 7)
            if form == 0:
                self.w("{ int %s; for (%s = 0; %s < %d; %s++) {" % (v, v, v, n, v))
            elif form == 1:
                self.w("{ unsigned %s = %du; while (%s--) {" % (v, n, v))
            else:
                self.w("{ signed char %s = %d; do {" % (v, n))
            self.w("ck(%s);" % v)  # 数える変数は self.loc に入れない（書き換えない）
            self.block(2)
            if r.random() < .3:
                self.w("if (%s) %s;" % (self.ex(2), r.choice(["break", "continue"])))
            self.w("} while (--%s > 0); }" % v if form == 2 else "} }")
        elif k == 12:
            self.w("switch ((int)(%s) & 7) {" % self.ex(1))
            for c in r.sample(range(8), r.randrange(1, 6)):
                self.w("case %d:" % c)
                self.block(1)
                if r.random() < .7:
                    self.w("break;")
            if r.random() < .6:
                self.w("default:")
                self.block(1)
            self.w("}")
        elif k == 13:
            self.w("ck((long)(%s));" % self.ex())
        elif k == 14:
            self.w("gsa[%d] = gsa[%s & 1]; ps->in = gs;" % (r.randrange(3), self.ex(3)))
        else:
            self.w("%s%s;" % (self.lv(), r.choice(["++", "--"])))

    def assign(self):
        r = self.r
        op = r.choice(["=", "=", "=", "+=", "-=", "^=", "|=", "&="])
        if self.funcs and self.loc and r.random() < .12:
            f, n = r.choice(self.funcs)
            self.w("%s = %s(%s);" % (r.choice(self.loc), f,
                                     ", ".join(self.ex(2) for _ in range(n))))
            return
        if op in ("+=", "-="):
            self.w("%s %s (unsigned char)(%s);" % (self.lv(), op, self.ex(1)))
        elif self.loc and r.random() < .2:
            # 左辺は読まれない変数、右辺の ++ はその変数でも添字でもないもの
            x = r.choice(["g%d" % r.randrange(len(self.ty)), "gsa[1].b", "ps->x",
                          "ps->bf", "(*pi)"])
            y = r.choice(self.loc)
            self.w("%s = %s;" % (y, r.choice(["%s++", "%s--", "++%s", "--%s"]) % x))
        else:
            self.w("%s %s %s;" % (self.lv(), op, self.ex()))

    def block(self, n):
        self.depth += 1
        for _ in range(self.r.randrange(1, n + 1)):
            self.stmt()
        self.depth -= 1

    def func(self, name, np):
        r = self.r
        ps = [(r.choice(self.ty), "p%d" % i) for i in range(np)]
        rt = r.choice(self.ty)
        self.out.append("static %s %s(%s) {" % (rt, name, ", ".join("%s %s" % x for x in ps)))
        self.loc = [p for _, p in ps]
        for i in range(r.randrange(1, 5)):
            t = r.choice(self.ty)
            self.w("%s v%d = (%s)%s;" % (t, i, t, self.rv()))
            self.loc.append("v%d" % i)
        for _ in range(r.randrange(3, 7)):
            self.stmt()
        self.w("return (%s)(%s);" % (rt, self.ex()))
        self.out.append("}")
        self.loc = []
        self.funcs.append((name, np))

    def program(self):
        r = self.r
        o = self.out
        o.append("extern int putchar(int);")
        o.append("typedef struct { signed char a; unsigned short b; long c; "
                 "unsigned char d; } S;")
        o.append("typedef struct { int x; S in; unsigned bf : 5; int bs : 6; } T;")
        for i, t in enumerate(self.ty):
            o.append("%s g%d = (%s)%s;" % (t, i, t, self.const()))
        for i in range(3):
            o.append("%s ga%d[8] = {%s};" % (r.choice(self.ty), i, ", ".join(
                str(r.randrange(100)) for _ in range(8))))
        o.append("S gs, gsa[3]; T gt; T *ps = &gt; int gi; int *pi = &gi; "
                 "signed char gc[8]; signed char *pc = gc;")
        o.append("static unsigned long h = 5381UL; static int nck;")
        o.append("static void ph(unsigned long v);")
        o.append("static void ck(long v) { h = ((h << 5) + h) ^ (unsigned long)v; nck++;")
        o.append("#ifdef TRACE\n  ph((unsigned long)v);\n#endif\n}")
        o.append("static void ph(unsigned long v) { int i; for (i = 28; i >= 0; i -= 4) "
                 "putchar(\"0123456789abcdef\"[(int)((v >> i) & 15)]); putchar('\\n'); }")
        for i in range(r.randrange(2, 5)):
            self.func("f%d" % i, r.randrange(0, 7))
        o.append("int main(void) {")
        o.append("  int n;")
        for f, n in self.funcs:
            o.append("  for (n = 0; n < 3; n++) { ck((long)%s(%s)); ph(h); }" % (
                f, ", ".join(r.choice(["n", "n * 77", "-n", self.const()]) for _ in range(n))))
        for i in range(len(self.ty)):
            o.append("  ck((long)g%d);" % i)
        o.append("  for (n = 0; n < 8; n++) { ck((long)ga0[n]); ck((long)ga1[n]); "
                 "ck((long)ga2[n]); ck(gc[n]); }")
        o.append("  for (n = 0; n < 3; n++) { ck(gsa[n].a); ck(gsa[n].b); ck(gsa[n].c); "
                 "ck(gsa[n].d); }")
        o.append("  ck(gs.a); ck(gs.c); ck(gt.x); ck(gt.bf); ck(gt.bs); ck(gt.in.c); ck(gi);")
        o.append("  ph(h); ph((unsigned long)nck); return 0;\n}")
        return "\n".join(o) + "\n"


def make(seed, ll=False):
    return Gen(seed, ll).program()


if __name__ == "__main__":
    import sys
    print(make(int(sys.argv[1]), len(sys.argv) > 2), end="")
