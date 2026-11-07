from pathlib import Path
import sys

report = Path("build/report.txt").read_text()

def check(condition, message):
    if not condition:
        print(f"FAIL: {message}")
        sys.exit(1)
    print(f"PASS: {message}")

check("'ep_worker'" in report, "Worker endpoint exists")

control = report.split("'cnode_control'", 1)[1].split("'cnode_infinos_monitor'", 1)[0]
check("'ep_worker'" in control, "Control owns Worker caller capability")

monitor = report.split("'cnode_infinos_monitor'", 1)[1].split("'cnode_monitor'", 1)[0]
check("'ep_worker'" not in monitor, "InfinOS monitor cannot call Worker")

worker = report.split("'cnode_worker'", 1)[1].split("'cnode_control_root'", 1)[0]
check("'ep_worker'" in worker, "Worker owns receiving capability")

print("PASS: capability isolation verified")
