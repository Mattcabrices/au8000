#!/usr/bin/env python3
"""Build the exact GUI SDK example and exercise it with the shared fake compositor."""
import json, os, shutil, subprocess, sys, time
from pathlib import Path
ROOT=Path(__file__).resolve().parents[2]
if os.name=="nt":
    raise SystemExit(subprocess.call(["wsl","-d","archlinux","--exec","python3",
        "/mnt/c/AU8000/tools/gui-app-sdk/test-sdk.py"]))
sys.path.insert(0,str(ROOT/"tools/tests/wayland"))
import importlib.util
spec=importlib.util.spec_from_file_location("wltests",ROOT/"tools/tests/wayland/run-wayland-tests.py")
wl=importlib.util.module_from_spec(spec);spec.loader.exec_module(wl)
Case=wl.Case
stamp=time.strftime("%Y%m%dT%H%M%SZ",time.gmtime())
out=ROOT/"local/gui-sdk-tests"/stamp;out.mkdir(parents=True)
zig=ROOT/"local/toolchains/zig-0.17.1/zig"
sources=["tools/gui-app-sdk/auwl.c","tools/gui-app-sdk/examples/textview-model.c",
         "tools/gui-app-sdk/examples/textview.c"]
bins={}
for target,name in [("x86_64-linux-musl","host"),("arm-linux-musleabihf","arm")]:
    binary=out/("textview-"+name)
    cmd=[str(zig),"cc","-target",target,"-static","-O1","-Wall","-Werror",
         "-I",str(ROOT/"tools"),"-I",str(ROOT/"tools/gui-app-sdk"),
         *[str(ROOT/s) for s in sources],"-o",str(binary)]
    subprocess.run(cmd,check=True,timeout=180)
    bins[name]=str(binary)
selftests={}
qemu=shutil.which("qemu-arm") or shutil.which("qemu-arm-static")
for name,prefix in [("host",[]),("arm",[qemu] if qemu else None)]:
    if prefix is None:
        selftests[name]="not run: qemu-arm/qemu-arm-static unavailable";continue
    p=subprocess.run([*prefix,bins[name],"--selftest"],capture_output=True,text=True,timeout=30)
    (out/("selftest-"+name+".log")).write_text(p.stdout+p.stderr)
    assert p.returncode==0,(name,p.stdout,p.stderr)
    selftests[name]=p.stdout.strip()
fixture=out/"long.txt"
fixture.write_text("".join(f"Row {i:04d}: "+("read-only viewer text "*12)+"\n" for i in range(200)))
results=[]
for name in ["xdg","legacy","windowed","missing-shm","disconnect","backpressure"]:
    c=Case(name,bins["host"],str(out/name))
    try:
        globals=[wl.COMP,wl.SEAT,wl.SHELL if name=="legacy" else wl.XDG]
        if name!="missing-shm":globals.append(wl.SHM)
        srv=c.server(globals,release="withhold" if name=="backpressure" else "auto")
        c.expect(c.start("--windowed",str(fixture)) if name=="windowed" else c.start(str(fixture)),
                 "connected")
        if name=="missing-shm":
            c.expect(c.wait_exit(4)==4,"missing shm returns status 4")
        else:
            c.expect(c.wait_frames(1),"first frame")
            if name=="disconnect":
                srv.close()
                c.expect(c.wait_exit(3)==8,"EOF returns compositor-closed status")
            elif name=="backpressure":
                srv.key(108);c.expect(c.wait_frames(2),"second buffer")
                srv.key(108)
                until=time.monotonic()+.6
                while time.monotonic()<until:srv.pump(.03);srv.check_held_unchanged()
                c.expect(len(srv.frames)==2,"no frame while both buffers held")
                srv.release(srv.frames[0]["buffer"])
                c.expect(c.wait_frames(3),"release resumes rendering")
                c.expect(c.quit_with_esc()==0,"Back exits cleanly")
            else:
                first=srv.frames[0]["sha"]
                srv.key(28)
                c.expect(c.wait_frames(2),"wrap toggle redraws")
                c.expect(len(srv.frames)>1 and srv.frames[-1]["sha"]!=first,"wrap changes pixels")
                srv.key(108);c.expect(c.wait_frames(3),"remote scrolling redraws")
                c.expect(c.quit_with_esc()==0,"Back exits cleanly")
                if name=="windowed":
                    c.expect(not wl.requests(c,"set_fullscreen"),"windowed skips fullscreen")
            c.expect(not srv.violations,"protocol and held-buffer rules satisfied")
    except Exception as e:
        c.expect(False,repr(e))
    finally:
        killed=c.finish()
        result={"case":name,"checks":c.checks,"exit":c.exit,"killed":killed}
        (out/name/"wire.json").write_text(json.dumps(c.log,indent=2))
        result["pass"]=all(ok for ok,_ in c.checks) and not killed
        results.append(result)
        print(("PASS" if result["pass"] else "FAIL"),name,flush=True)
summary={"selftests":selftests,"cases":results,"out":str(out)}
(out/"summary.json").write_text(json.dumps(summary,indent=2))
print(json.dumps(summary,indent=2))
raise SystemExit(0 if all(r["pass"] for r in results) else 1)

