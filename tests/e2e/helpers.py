import socket
import struct
import sys
import threading
import hashlib


def dns_server(bind, answers):
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.bind((bind, 53))
    t = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    t.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    t.bind((bind, 53))
    t.listen(16)

    def answer(q):
        if len(q) < 12:
            return None
        qid, flags, qd = struct.unpack("!HHH", q[:6])
        i = 12
        labels = []
        while i < len(q) and q[i] != 0:
            n = q[i]
            labels.append(q[i + 1:i + 1 + n].decode(errors="replace"))
            i += 1 + n
        qname_end = i + 1
        qtype = struct.unpack("!H", q[qname_end:qname_end + 2])[0] if len(q) >= qname_end + 4 else 0
        question = q[12:qname_end + 4]
        name = ".".join(labels).lower()
        print(name, flush=True)
        ip = answers.get(name)
        if ip and qtype == 1:
            rr = b"\xc0\x0c" + struct.pack("!HHIH", 1, 1, 30, 4) + socket.inet_aton(ip)
            return struct.pack("!HHHHHH", qid, 0x8180, 1, 1, 0, 0) + question + rr
        rcode = 0 if ip else 3
        return struct.pack("!HHHHHH", qid, 0x8180 | rcode, 1, 0, 0, 0) + question

    def tcp_loop():
        while True:
            c, _ = t.accept()
            try:
                ln = struct.unpack("!H", c.recv(2))[0]
                q = b""
                while len(q) < ln:
                    q += c.recv(ln - len(q))
                a = answer(q)
                if a:
                    c.sendall(struct.pack("!H", len(a)) + a)
            finally:
                c.close()

    threading.Thread(target=tcp_loop, daemon=True).start()
    while True:
        q, addr = s.recvfrom(4096)
        a = answer(q)
        if a:
            s.sendto(a, addr)


def udp_echo(bind, port):
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.bind((bind, port))
    while True:
        d, addr = s.recvfrom(65535)
        s.sendto(d, addr)


def upload_sink(bind, port, out):
    t = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    t.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    t.bind((bind, port))
    t.listen(4)
    while True:
        c, _ = t.accept()
        h = hashlib.sha256()
        while True:
            d = c.recv(65536)
            if not d:
                break
            h.update(d)
        c.close()
        with open(out, "w") as f:
            f.write(h.hexdigest() + "\n")


def udp_probe(host, port, count, size):
    # In bursts: replies wait in this socket's buffer, which holds about 160 of 512 bytes. A longer
    # burst could overflow it before the first read, and look like loss in the tunnel.
    burst = 50
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.settimeout(2)
    got = set()
    for first in range(0, count, burst):
        end = min(first + burst, count)
        for i in range(first, end):
            s.sendto(struct.pack("!I", i) + b"x" * (size - 4), (host, port))
        missing = set(range(first, end)) - got
        try:
            while missing:
                d, _ = s.recvfrom(65535)
                if len(d) == size:
                    i = struct.unpack("!I", d[:4])[0]
                    got.add(i)
                    missing.discard(i)
        except socket.timeout:
            pass
    print(f"{len(got)}/{count}")
    return 0 if len(got) >= count * 0.98 else 1


def resolve(name, server=None):
    if server is None:
        with open("/etc/resolv.conf") as f:
            for line in f:
                parts = line.split()
                if len(parts) >= 2 and parts[0] == "nameserver":
                    server = parts[1]
                    break
    if server is None:
        return 1
    qid = 0x4242
    q = struct.pack("!HHHHHH", qid, 0x0100, 1, 0, 0, 0)
    for label in name.split("."):
        q += bytes([len(label)]) + label.encode()
    q += b"\x00" + struct.pack("!HH", 1, 1)
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.settimeout(3)
    s.sendto(q, (server, 53))
    r, _ = s.recvfrom(4096)
    rid, flags, qd, an = struct.unpack("!HHHH", r[:8])
    if rid != qid:
        return 1
    i = 12
    while r[i] != 0:
        i += 1 + r[i]
    i += 5
    ips = []
    for _ in range(an):
        if r[i] & 0xC0 == 0xC0:
            i += 2
        else:
            while r[i] != 0:
                i += 1 + r[i]
            i += 1
        rtype, _, _, rdlen = struct.unpack("!HHIH", r[i:i + 10])
        i += 10
        if rtype == 1 and rdlen == 4:
            ips.append(socket.inet_ntoa(r[i:i + 4]))
        i += rdlen
    if not ips:
        print(f"rcode={flags & 0xF}")
        return 1
    print(" ".join(ips))
    return 0


def first_hello(pcap, port):
    """The whole first message of the newest connection to the port. It is put together by sequence
    number: it may span packets, and any later packet may happen to start with the same byte."""
    connections = {}
    for sport, dport, seq, payload in tcp_packets(pcap):
        if dport == port and payload:
            connections.setdefault(sport, []).append((seq, payload))
    last = None
    for packets in connections.values():
        base = packets[0][0]
        rel = sorted((((seq - base + 2**31) % 2**32) - 2**31, d) for seq, d in packets)
        start, stream = rel[0][0], b""
        for at, d in rel:
            have = start + len(stream)
            if at > have:
                break
            stream += d[have - at:]
        size = 5 + int.from_bytes(stream[3:5], "big")
        if stream[:1] == b"\x16" and len(stream) >= size:
            last = stream[:size]
    return last


def replay_hello(pcap, host, port):
    hello = first_hello(pcap, port)
    if hello is None:
        print("no hello")
        return 2
    s = socket.create_connection((host, port), timeout=5)
    s.sendall(hello)
    try:
        got = s.recv(5)
    except socket.timeout:
        got = b""
    s.close()
    print(got.hex())
    return 0 if got[:1] == b"\x16" else 1


def is_grease(x): return (x & 0x0f0f) == 0x0a0a and (x >> 8) == (x & 0xff)
def ja4(d):
    body = d[9:]
    i = 34; i += 1 + body[i]
    cl = struct.unpack("!H", body[i:i+2])[0]
    ciphers = [struct.unpack("!H", body[i+2+k:i+4+k])[0] for k in range(0, cl, 2)]; i += 2 + cl
    i += 1 + body[i]; el = struct.unpack("!H", body[i:i+2])[0]; i += 2; end = i + el
    exts = []; sni = False; alpn = "00"; sig = []; ver = "12"
    while i < end:
        t, l = struct.unpack("!HH", body[i:i+4]); v = body[i+4:i+4+l]; i += 4 + l
        if is_grease(t): continue
        exts.append(t)
        if t == 0: sni = True
        if t == 16: p = v[3:3+v[2]].decode(); alpn = p[0] + p[-1]
        if t == 13: sig = [x for x in (struct.unpack("!H", v[2+k:4+k])[0] for k in range(0, len(v)-2, 2)) if not is_grease(x)]
        if t == 43 and b"\x03\x04" in v: ver = "13"
    cs = [c for c in ciphers if not is_grease(c)]
    a = f"t{ver}{'d' if sni else 'i'}{len(cs):02d}{len(exts):02d}{alpn}"
    b = hashlib.sha256(",".join(f"{c:04x}" for c in sorted(cs)).encode()).hexdigest()[:12]
    e = sorted(x for x in exts if x not in (0, 16))
    c = hashlib.sha256((",".join(f"{x:04x}" for x in e) + "_" + ",".join(f"{x:04x}" for x in sig)).encode()).hexdigest()[:12]
    return f"{a}_{b}_{c}"


def same_ja4(pcap, port, reference):
    hello = first_hello(pcap, port)
    if hello is None:
        print("no hello")
        return 2
    a, b = ja4(hello), ja4(open(reference, "rb").read())
    print(a, b)
    return 0 if a == b else 1



def tcp_packets(pcap):
    data = open(pcap, "rb").read()
    linktype = struct.unpack("<I", data[20:24])[0]
    off = 24
    while off + 16 <= len(data):
        incl = struct.unpack("<I", data[off + 8:off + 12])[0]
        if off + 16 + incl > len(data):
            break  # the capture is still running: the last record may be half-written
        pkt = data[off + 16:off + 16 + incl]
        off += 16 + incl
        ip = pkt[14:] if linktype == 1 else pkt[16:] if linktype == 113 else pkt
        if len(ip) < 20 or ip[0] >> 4 != 4 or ip[9] != 6:
            continue
        ihl = (ip[0] & 15) * 4
        tcp = ip[ihl:]
        if len(tcp) < 20:
            continue
        sport, dport = struct.unpack("!HH", tcp[:4])
        yield sport, dport, struct.unpack("!I", tcp[4:8])[0], tcp[(tcp[12] >> 4) * 4:]


def flight_sizes(pcap, port):
    streams = {}
    order = []
    for sport, dport, _, payload in tcp_packets(pcap):
        if not payload:
            continue
        client = dport if sport == port else sport
        st = streams.setdefault(client, {"client_msgs": 0, "flight": 0})
        if client not in order:
            order.append(client)
        if dport == port:
            st["client_msgs"] += 1
        elif st["client_msgs"] == 1:
            st["flight"] += len(payload)
    for c in order:
        print(c, streams[c]["flight"])


def tls_records(pcap, port):
    data = open(pcap, "rb").read()
    linktype = struct.unpack("<I", data[20:24])[0]
    off = 24
    streams = {}
    while off + 16 <= len(data):
        incl = struct.unpack("<I", data[off + 8:off + 12])[0]
        if off + 16 + incl > len(data):
            break  # the capture is still running: the last record may be half-written
        pkt = data[off + 16:off + 16 + incl]
        off += 16 + incl
        ip = pkt[14:] if linktype == 1 else pkt[16:] if linktype == 113 else pkt
        if len(ip) < 20 or ip[0] >> 4 != 4 or ip[9] != 6:
            continue
        ihl = (ip[0] & 15) * 4
        tcp = ip[ihl:]
        sport, dport, seq = struct.unpack("!HHI", tcp[:8])
        payload = tcp[(tcp[12] >> 4) * 4:]
        if not payload:
            continue
        key = "up" if dport == port else "down"
        st = streams.setdefault(key, {"next": None, "buf": bytearray()})
        if st["next"] is not None and ((seq - st["next"]) & 0xffffffff) >= 0x80000000:
            continue
        st["buf"] += payload
        st["next"] = (seq + len(payload)) & 0xffffffff
    out = {}
    for key, st in streams.items():
        buf = bytes(st["buf"])
        sizes = []
        for start in range(min(len(buf), 20000)):
            pos, found = start, []
            while pos + 5 <= len(buf) and buf[pos] == 0x17 and buf[pos + 1:pos + 3] == b"\x03\x03":
                n = struct.unpack("!H", buf[pos + 3:pos + 5])[0]
                if pos + 5 + n > len(buf):
                    break
                found.append(n)
                pos += 5 + n
            if len(found) >= 3:
                sizes = found
                break
        out[key] = sizes
    return out


def mid_records(pcap, port, lo, hi):
    recs = tls_records(pcap, port)
    total = 0
    for key in ("up", "down"):
        sizes = recs.get(key, [])
        mid = [s for s in sizes if lo <= s <= hi]
        print(key, len(sizes), "records,", len(mid), "in range", mid[:20])
        total += len(mid)
    return 0 if total == 0 and recs.get("up") and recs.get("down") else 1


def h3_get(host, port, path, timeout):
    """One HTTP/3 GET (aioquic, CUBIC). Prints bytes, seconds, bytes/s and the body's SHA-256."""
    import asyncio, ssl, time
    from aioquic.asyncio import connect
    from aioquic.asyncio.protocol import QuicConnectionProtocol
    from aioquic.h3.connection import H3_ALPN, H3Connection
    from aioquic.h3.events import DataReceived, HeadersReceived
    from aioquic.quic.configuration import QuicConfiguration

    class Client(QuicConnectionProtocol):
        def __init__(self, *a, **kw):
            super().__init__(*a, **kw)
            self.h3 = H3Connection(self._quic)
            self.done = asyncio.get_event_loop().create_future()
            self.sha = hashlib.sha256()
            self.n = 0
            self.status = None

        def quic_event_received(self, event):
            for e in self.h3.handle_event(event):
                if isinstance(e, HeadersReceived):
                    self.status = dict(e.headers).get(b":status")
                elif isinstance(e, DataReceived):
                    self.sha.update(e.data)
                    self.n += len(e.data)
                if getattr(e, "stream_ended", False) and not self.done.done():
                    self.done.set_result(None)

    async def run():
        cfg = QuicConfiguration(is_client=True, alpn_protocols=H3_ALPN, verify_mode=ssl.CERT_NONE,
                                congestion_control_algorithm="cubic", max_data=64 << 20,
                                max_stream_data=32 << 20)
        async with connect(host, port, configuration=cfg, create_protocol=Client) as c:
            sid = c._quic.get_next_available_stream_id()
            c.h3.send_headers(sid, [(b":method", b"GET"), (b":scheme", b"https"),
                                    (b":authority", host.encode()), (b":path", path.encode())], end_stream=True)
            c.transmit()
            t = time.monotonic()
            await asyncio.wait_for(c.done, timeout)
            dt = time.monotonic() - t
            return c.status, c.n, dt, c.sha.hexdigest()

    status, n, dt, digest = asyncio.run(run())
    print(f"status={status.decode() if status else '-'} bytes={n} seconds={dt:.2f} bytes_per_s={n / dt:.0f} sha256={digest}")
    return 0 if status == b"200" else 1


def https_files(bind, port, root, cert, key):
    import functools, http.server, ssl
    handler = functools.partial(http.server.SimpleHTTPRequestHandler, directory=root)
    httpd = http.server.ThreadingHTTPServer((bind, port), handler)
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.load_cert_chain(cert, key)
    httpd.socket = ctx.wrap_socket(httpd.socket, server_side=True)
    httpd.serve_forever()


if __name__ == "__main__":
    cmd = sys.argv[1]
    if cmd == "dns":
        answers = dict(a.split("=") for a in sys.argv[3:])
        dns_server(sys.argv[2], answers)
    elif cmd == "udp-echo":
        udp_echo(sys.argv[2], int(sys.argv[3]))
    elif cmd == "upload-sink":
        upload_sink(sys.argv[2], int(sys.argv[3]), sys.argv[4])
    elif cmd == "udp-probe":
        sys.exit(udp_probe(sys.argv[2], int(sys.argv[3]), int(sys.argv[4]), int(sys.argv[5])))
    elif cmd == "flight-sizes":
        flight_sizes(sys.argv[2], int(sys.argv[3]))
    elif cmd == "mid-records":
        sys.exit(mid_records(sys.argv[2], int(sys.argv[3]), int(sys.argv[4]), int(sys.argv[5])))
    elif cmd == "same-ja4":
        sys.exit(same_ja4(sys.argv[2], int(sys.argv[3]), sys.argv[4]))
    elif cmd == "replay-hello":
        sys.exit(replay_hello(sys.argv[2], sys.argv[3], int(sys.argv[4])))
    elif cmd == "h3-get":
        sys.exit(h3_get(sys.argv[2], int(sys.argv[3]), sys.argv[4], float(sys.argv[5])))
    elif cmd == "https-files":
        https_files(sys.argv[2], int(sys.argv[3]), sys.argv[4], sys.argv[5], sys.argv[6])
    elif cmd == "resolve":
        sys.exit(resolve(sys.argv[2], sys.argv[3] if len(sys.argv) > 3 else None))
