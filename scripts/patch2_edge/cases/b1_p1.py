import gc, machine as M
g_cnt = 1
buf = ""
def calc(x):
    return x + 1
for i in range(200):
    g_cnt = calc(g_cnt)
    if i % 10 == 0:
        buf = "P1_" * 128
    if i % 40 == 0:
        gc.collect()
    if i % 20 == 0:
        M.vsync(1)
with open("A:/p2test/b1_p1.out", "w") as f:
    f.write("P1=%d\n" % g_cnt)
print("[B1-P1] DONE", g_cnt)
