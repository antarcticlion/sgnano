import gc, machine as M
g_cnt = 10
buf = ""
def calc(x):
    return x + 10
for i in range(200):
    g_cnt = calc(g_cnt)
    if i % 10 == 0:
        buf = "P2_" * 128
    if i % 40 == 0:
        gc.collect()
    if i % 20 == 0:
        M.vsync(1)
with open("A:/p2test/b1_p2.out", "w") as f:
    f.write("P2=%d\n" % g_cnt)
print("[B1-P2] DONE", g_cnt)
