"""Make drive.csv: a 120 s loop at 10 Hz with all four faults.

Columns: t,load,t0,t1,t2,t3,fuel,speed,lat,lon,fix
Timeline (s): overload 10-18, blowout 25-45 (tire 2), fuel theft 55-58
(truck stopped 50-65), GPS lost 75-110.
"""
HZ = 10
LOOP_S = 120


def row(i):
    t = i / HZ
    load = 12400 + 150 * ((i % 7) - 3) / 3
    if 10 <= t < 18:
        load = 19500
    tire = [8.4, 8.5, 8.5, 8.5]
    if 25 <= t < 45:
        k = min(1.0, (t - 25) / 1.0)  # drops over 1 s
        tire[2] = 8.5 - 5.5 * k
    fuel = 78 - 0.02 * t
    if t >= 55:
        fuel -= 8 * min(1.0, (t - 55) / 3.0)
    speed = 0.0 if 50 <= t < 65 else 60.0
    lat = 45.40 + 0.00004 * i
    lon = -75.70 + 0.00006 * i
    fix = 0 if 75 <= t < 110 else 1
    return [f"{t:.1f}", f"{load:.0f}"] + [f"{x:.2f}" for x in tire] + [
        f"{fuel:.2f}", f"{speed:.0f}", f"{lat:.5f}", f"{lon:.5f}", str(fix)]


with open("drive.csv", "w") as f:
    f.write("t,load,t0,t1,t2,t3,fuel,speed,lat,lon,fix\n")
    for i in range(LOOP_S * HZ):
        f.write(",".join(row(i)) + "\n")
