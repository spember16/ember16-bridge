#!/usr/bin/env python3
# Packet timing capture for the SP-16's network audio: listens for VBAN (6980) or AES67 RTP (5004, joins the groups
# announced by SAP on 9875) for N seconds and prints per-stream packet counts, losses and the arrival jitter
# (deviation of each packet's arrival from where a steady clock would put it). Usage: net_capture.py vban|rtp [seconds]
# Windows: python net_capture.py vban 30   (allow Python through the firewall on Private networks when asked)
import socket, struct, sys, time, select, collections

mode = sys.argv[1] if len(sys.argv) > 1 else "vban"
secs = float(sys.argv[2]) if len(sys.argv) > 2 else 30.0
arr = collections.defaultdict(list)          # stream -> [(arrival s, sample position)]
info = {}

def bind(port):
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    try: s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEPORT, 1)
    except Exception: pass
    s.bind(("", port)); s.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 4 << 20)
    return s

def join(s, group):
    s.setsockopt(socket.IPPROTO_IP, socket.IP_ADD_MEMBERSHIP, struct.pack("4s4s", socket.inet_aton(group), socket.inet_aton("0.0.0.0")))

socks = []
if mode == "vban":
    socks.append(("vban", bind(6980)))
else:
    rtp = bind(5004); sap = bind(9875); join(sap, "239.255.255.255")
    socks += [("rtp", rtp), ("sap", sap)]
ssrcname, joined = {}, set()
end = time.perf_counter() + secs
while time.perf_counter() < end:
    r, _, _ = select.select([s for _, s in socks], [], [], 0.2)
    now = time.perf_counter()
    for kind, s in socks:
        if s not in r: continue
        d, (ip, _) = s.recvfrom(4096)
        if kind == "vban" and len(d) >= 28 and d[:4] == b"VBAN":
            nbs, nbc = d[5] + 1, d[6] + 1
            name = d[8:24].split(b"\0")[0].decode(errors="replace")
            frame = struct.unpack_from("<I", d, 24)[0]
            arr[name].append((now, frame * nbs)); info[name] = f"{ip} {nbc} ch, {nbs} samples/packet"
        elif kind == "sap":
            txt = d[8 + d[1] * 4:].decode(errors="replace")
            if txt.startswith("application/sdp"): txt = txt[16:]
            name = grp = ssrc = None
            for ln in txt.splitlines():
                if ln.startswith("s="): name = ln[2:]
                if ln.startswith("o="): ssrc = int(ln.split()[1])
                if ln.startswith("c=IN IP4 "): grp = ln[9:].split("/")[0]
            if name and ssrc is not None:
                ssrcname[ssrc] = name
                if grp and grp.split(".")[0].isdigit() and 224 <= int(grp.split(".")[0]) <= 239 and grp not in joined:
                    join(rtp, grp); joined.add(grp); print(f"SAP: {name} -> {grp}", flush=True)
        elif kind == "rtp" and len(d) >= 12 and d[0] >> 6 == 2:
            ts, ssrc = struct.unpack_from(">II", d, 4)
            name = ssrcname.get(ssrc, f"ssrc {ssrc:08x}")
            arr[name].append((now, ts)); info[name] = f"{ip} {(len(d) - 12)} payload bytes"

if not arr: print("nothing received"); sys.exit(1)
for name, v in sorted(arr.items()):
    if len(v) < 50: print(f"{name}: only {len(v)} packets"); continue
    t0, p0 = v[0]
    # steady clock fit: least squares of arrival vs sample position (absorbs the sender's rate)
    n = len(v); xs = [p - p0 for _, p in v]; ys = [t - t0 for t, _ in v]
    mx, my = sum(xs) / n, sum(ys) / n
    k = sum((x - mx) * (y - my) for x, y in zip(xs, ys)) / max(1e-12, sum((x - mx) ** 2 for x in xs))
    dev = sorted((y - (my + k * (x - mx))) * 1000 for x, y in zip(xs, ys))
    lost = sum(max(0, (xs[i] - xs[i - 1]) - (xs[1] - xs[0])) for i in range(1, n)) // max(1, xs[1] - xs[0])
    q = lambda f: dev[min(n - 1, int(f * n))]
    rate = 1 / k if k > 0 else 0
    print(f"{name} ({info[name]}): {n} packets in {ys[-1]:.1f} s, lost {lost}, rate {rate:.1f} Hz | "
          f"jitter ms: p1 {q(.01):+.2f} p50 {q(.5):+.2f} p99 {q(.99):+.2f} p99.9 {q(.999):+.2f} max {dev[-1]:+.2f} "
          f"(spread p1..p99.9 {q(.999) - q(.01):.2f} ms)")
    hist = collections.Counter(int((d - dev[0]) // 0.5) for d in dev)
    print("   " + " ".join(f"{b * 0.5:.1f}ms:{c}" for b, c in sorted(hist.items())[:16]))
