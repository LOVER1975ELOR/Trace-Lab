#!/usr/bin/env python3
"""Record the AF_XDP tutorial on a dedicated veth. Run as the normal user."""
import argparse
import datetime
import os
from pathlib import Path
import shlex
import shutil
import subprocess as sp
import tempfile
import time

LAB = Path(__file__).resolve().parent
REPO = LAB.parents[1] / "tools-codes-docs/xdp-tutorial"
T = str(REPO / "testenv/testenv.sh")
LOADER = str(REPO / "packet03-redirecting/xdp-loader")
SUDO = ["sudo", "-n"]
args = argparse.ArgumentParser()
args.add_argument("--prepare", action="store_true")
args.add_argument("--resume", type=Path)
args.add_argument("--recover-link", action="store_true", help="Resume the partially created veth recorded by this run")
opt = args.parse_args()
out = opt.resume.resolve() if opt.resume else Path(tempfile.mkdtemp(prefix=datetime.datetime.now().strftime("run-%Y%m%d-%H%M%S-"), dir=LAB/"results"))
scratch = LAB / (".build-" + out.name)
lesson = scratch / "advanced03-AF_XDP"
cwd = REPO / "advanced03-AF_XDP"
log = out / "01-environment.log"
def stamp():
    return datetime.datetime.now().astimezone().isoformat(timespec="seconds")
def note(msg):
    with log.open("a") as f: print(msg, file=f)
def cmd(*argv, ok=(0,)):
    argv = list(map(str, argv))
    note(f"\n[{stamp()}] {cwd} $ {shlex.join(argv)}")
    p = sp.run(argv, cwd=cwd, stdout=sp.PIPE, stderr=sp.STDOUT, text=True, errors="replace")
    note(p.stdout.rstrip()+"\n[exit %d]" % p.returncode)
    if p.returncode not in ok: raise RuntimeError(f"{argv[0]} exited {p.returncode}; see {log}")
    return p.stdout
def setup_build():
    global cwd, log
    for a in [["pwd"],["uname","-r"],["ls","-lh"],["git","status","--short"],["git","rev-parse","--short","HEAD"],["git","diff","--","af_xdp_user.c"],["pkg-config","--modversion","libbpf","libxdp"],["bash","-c","command -v clang make ip tcpdump bpftool"],[T,"alias"]]:cmd(*a)
    log=out/"02-build.log"
    cmd("git","clone","--quiet","--shared","--no-checkout",REPO,scratch)
    cwd=scratch
    cmd("git","checkout","--quiet","--detach","4e2bf56")
    cmd("cp",REPO/"config.mk",scratch/"config.mk")
    cwd=lesson
    cmd("ls","-lh")
    for mode in ("false","true"):
        if mode=="true": cmd("sed","-i","s/if (false) {/if (true) {/","af_xdp_user.c")
        cmd("grep","-n",f"if ({mode})","af_xdp_user.c")
        cmd("git","diff","--","af_xdp_user.c")
        cmd("make","af_xdp_user","af_xdp_kern.o")
        cmd("cp","af_xdp_user",f"af_xdp_user.{mode}")
    cmd("sed","-n","279,343p","af_xdp_user.c")
    cmd("ls","-lh","af_xdp_kern.o","af_xdp_user.false","af_xdp_user.true")
    cmd("sha256sum","af_xdp_kern.o","af_xdp_user.false","af_xdp_user.true")
def live():
    global cwd,log
    cwd=lesson
    log=out/"03-access.log"
    print("Lab 9 is ready. Authenticate with Ubuntu sudo to record the live packet tests.",flush=True)
    note(f"[{stamp()}] $ sudo -v (authentication in the local terminal)")
    auth=sp.run(["sudo","-v"])
    note(f"[exit {auth.returncode}]")
    auth.check_returncode()
    cmd(*SUDO,"true")
    log=out/"04-network-baseline.log"
    ns="veth-adv03"
    namespaces=cmd(*SUDO,"ip","netns","list")
    recover=opt.recover_link and (out/"04-network-baseline.log").exists() and "Setup environment 'veth-adv03' with peer ip" in (out/"04-network-baseline.log").read_text() and ns in namespaces.split()
    if not recover and (Path("/sys/class/net",ns).exists() or ns in namespaces.split()):
        ns="l9-"+os.urandom(4).hex()
    prior=cmd(*SUDO,"cat","/tmp/xdp-tutorial-testlab/current",ok=(0,1)).strip()
    outer=None
    host=SUDO.copy()
    t=[*SUDO,T,"-n",ns,"--"]
    def ping(count,ok=(0,)):cmd(*t,"ping","-c",count,"-W","2",ok=ok)
    def status():return cmd(*host,LOADER,"status",ns)
    cmd(*SUDO,T,"status")
    if not recover:cmd(*SUDO,T,"setup","-n",ns,ok=(0,1))
    else: note("Resuming the test interface created by this run after the setup ping failed.")
    try:
        cmd(*t,"status")
        cmd("ip","-br","addr","show","dev",ns)
        cmd(*SUDO,"ip","-n",ns,"-br","addr")
        cmd("ip","-o","link","show","dev",ns)
        cmd(*SUDO,"ip","-n",ns,"-o","link","show","dev","veth0")
        baseline=cmd(*t,"ping","-c","3","-W","2",ok=(0,1))
        if " 0% packet loss" not in baseline:
            outer="l9srv-"+os.urandom(3).hex()
            cmd(*SUDO,"ip","netns","add",outer)
            cmd(*SUDO,"ip","link","set",ns,"netns",outer)
            host=[*SUDO,"ip","netns","exec",outer]
            cmd(*host,"ip","link","set","lo","up")
            cmd(*host,"ip","link","set",ns,"up")
            # Moving a link can clear its IPv6 addresses and neighbour entries.
            peer=cmd(*SUDO,"ip","-n",ns,"-o","-6","addr","show","dev","veth0","scope","global").split(" inet6 ")[1].split()[0]
            from ipaddress import IPv6Interface
            addr=IPv6Interface(peer); gateway=str(addr.network.network_address+1)
            mac=cmd(*SUDO,"ip","-n",ns,"-o","link","show","veth0").split("link/ether ")[1].split()[0]
            cmd(*host,"ip","-6","addr","replace",gateway+"/"+str(addr.network.prefixlen),"dev",ns,"nodad")
            cmd(*host,"ip","-6","neigh","replace",str(addr.ip),"lladdr",mac,"dev",ns,"nud","permanent")
            cmd(*host,"ip","-br","addr","show",ns)
            if " 0% packet loss" not in cmd(*t,"ping","-c","3","-W","2"):raise RuntimeError("Dedicated-server baseline failed")
        cmd(*SUDO,"ip","-n",ns,"-6","route")
        cmd(*SUDO,"ip","-n",ns,"-6","neigh","show")
        cmd(*host,"ip","-6","route","show","dev",ns)
        for stage,count in enumerate((6,8,6),1):
            log=out/f"{2*stage+3:02}-assignment-{stage}-app.log"
            app_log=log
            binary="./af_xdp_user."+("true" if stage==3 else "false")
            argv=host+["timeout","-s","INT","-k","4","22","stdbuf","-oL","-eL",binary,"-d",ns]
            if stage==2:argv+=["--filename","af_xdp_kern.o"]
            note(f"[{stamp()}] {cwd} $ {shlex.join(argv)}")
            with log.open("a") as f:
                app=sp.Popen(argv,cwd=cwd,stdout=f,stderr=sp.STDOUT)
            cap=None
            try:
                log=out/f"{2*stage+4:02}-assignment-{stage}-network.log"
                expected="xdp_sock_prog" if stage==2 else "xsk_def_prog"
                for attempt in range(24):
                    if expected in status():break
                    if app.poll() is not None:raise RuntimeError("AF_XDP exited before attachment")
                    time.sleep(.25)
                else:raise RuntimeError("Expected XDP attachment did not appear")
                cmd(*host,"ip","-d","link","show","dev",ns)
                if stage==3:
                    caplog=out/"11-assignment-3-tcpdump.log"
                    capture=SUDO+["timeout","-s","INT","20","ip","netns","exec",ns,"tcpdump","-l","-ni","veth0","-e","-vv","-c","12","icmp6"]
                    with caplog.open("a") as f:
                        print(f"[{stamp()}] $ {shlex.join(capture)}",file=f,flush=True)
                        cap=sp.Popen(capture,stdout=f,stderr=sp.STDOUT)
                    for attempt in range(30):
                        if "listening on" in caplog.read_text():break
                        time.sleep(.1)
                    else:raise RuntimeError("tcpdump did not become ready")
                ping(count,ok=(0,1))
            finally:
                if cap is not None:
                    with caplog.open("a") as f:print(f"[exit {cap.wait()}]",file=f)
                rc=app.wait()
                with app_log.open("a") as f:print(f"[{stamp()}] [exit {rc}; timeout sends SIGINT at 22 seconds]",file=f)
            if rc!=124:raise RuntimeError(f"AF_XDP exited unexpectedly ({rc})")
            if expected in status():
                cmd(*host,LOADER,"unload",ns,"--all")
                status()
            ping(3)
    finally:
        log=out/"12-cleanup.log"
        if outer:cmd(*SUDO,"ip","-n",outer,"link","set",ns,"netns","1")
        cmd(*SUDO,T,"-n",ns,"--","teardown")
        if outer:cmd(*SUDO,"ip","netns","del",outer)
        if prior and "/" not in prior and prior!=ns and all(c.isalnum() or c in '-_' for c in prior):
            cmd(*SUDO,T,"-n",prior,"--","status",ok=(0,1))
        cmd(*SUDO,"ip","netns","list")
        cmd("git","-C",REPO,"status","--short")
print(out,flush=True)
if not opt.resume:setup_build()
if not opt.prepare:live()
