"""Match support queries, declarations and successful Direct submissions."""
import os
import subprocess
import sys


def require(ok, message):
    if not ok:
        raise ValueError(message)


def fields(line):
    return dict(word.split("=", 1) for word in line.split() if "=" in word)


def run(exe):
    child = subprocess.run([exe], env=dict(os.environ, STUDIO_SUBMISSION_TRACE="1"),
                           stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
                           errors="replace", timeout=120)
    # Loader diagnostics can interrupt a long stdout row when both pipes share one handle.
    print(child.stderr, file=sys.stderr)
    print(child.stdout)
    require(child.returncode == 0 and "PASS native device declarations" in child.stdout,
            "Capability executable failed")
    count = 0
    for section in child.stdout.split("capability_case ")[1:]:
        lines = section.splitlines()
        case = fields(lines[0])
        request = int(case["requested"])
        solver, = [fields(line) for line in lines if line.startswith("capability_solver ")]
        require(int(solver["required"]) == int(case["peer"]), "Wrong cross-queue requirement")
        require(int(solver["supported"]) & 3 == int(case["available"]), "Host and SDK support disagree")
        require(int(solver["declared"]) == request == int(solver["enabled"]), "Enabled undeclared feature")
        require(request & ~int(solver["supported"]) == 0, "Enabled unsupported feature")
        pose, = [fields(line) for line in lines if line.startswith("capability_pose ")]
        require(0 < int(pose["bytes"]) <= int(pose["storage_limit"]), "Storage exceeds hardware limit")
        writes = [fields(line) for line in lines if line.startswith("capability_submit ")]
        require(any(row["route"] == "publication" for row in writes), "No real publication submission")
        for row in writes:
            timeline, sync = int(row["timeline"]), int(row["sync2"])
            require(bool(int(row["point"])) == bool(timeline), "Timeline declaration and value differ")
            if row["route"] == "publication":
                require((timeline | sync << 1) == request, "Slot copy did not use the negotiated path")
            else:
                require(row["route"] == "scene" and sync == 0 and timeline == int(case["peer"]),
                        "Unexpected scene submission")
        if case["name"] in ("engine", "callback"):
            device, = [fields(line) for line in lines if line.startswith("capability_device ")]
            require(device["supported"] == device["enabled"] == "1,1,1,1" and
                    int(device["multiview_limit"]) >= 2 and
                    device["creator"] == ("engine" if case["name"] == "engine" else "host"),
                    "Renderer core feature mismatch")
            require(any("gpu_submit " in line and "source=capability" in line and "result=0" in line
                        for line in lines), "No successful renderer timeline submission")
        count += 1
    require(count == 7 and child.stdout.count("capability_rejected ") >= 5, "Missing device probes")
    print("PASS support, declaration, activation and actual use on seven devices")


if __name__ == "__main__":
    run(sys.argv[1])
