import gc, machine as M
g_cnt = 100
buf = ""
def calc(x):
    return x + 100
for i in range(200):
    g_cnt = calc(g_cnt)
    if i % 10 == 0:
        buf = "P3_" * 128
    if i % 40 == 0:
        gc.collect()
    if i % 20 == 0:
        M.vsync(1)
with open("A:/p2test/b1_p3.out", "w") as f:
    f.write("P3=%d\n" % g_cnt)
print("[B1-P3] DONE", g_cnt)
