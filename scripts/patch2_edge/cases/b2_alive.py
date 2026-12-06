import machine as M
with open("A:/p2test/b2_alive_py.out", "w") as f:
    for i in range(40):
        f.write("PYALIVE %d\n" % i)
        M.vsync(6)
print("[B2-ALIVE-PY] DONE")
