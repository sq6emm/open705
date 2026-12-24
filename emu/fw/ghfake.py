"""A simulated GitHub for the online update (rtcore/ota.c, docs/OTA.md): the three HTTPS hosts the radio talks to, as handlers
of emu/diag/models/cc3120_net (tcp_servers), with the TLS identity each one presents (the model checks the radio's CA file and
domain name against it) and the HTTP behaviour of the real ones as seen on 2026-12-24:

  api.github.com            GET /repos/sq6emm/open705/releases?per_page=N -> 200 JSON (chunked by default, as GitHub sends it),
                            X-RateLimit-*; chain ends at USERTrust RSA (the Sectigo R46 cross-sign)
  github.com                GET /sq6emm/open705/releases/download/<tag>/<asset> -> 302, Location: a signed
                            https://release-assets.githubusercontent.com/... URL (~1 kB, as the real one); chain USERTrust RSA
  release-assets.githubusercontent.com   GET <that path> -> 200 / 206 (Range) with Content-Length; chain ends at ISRG Root X1

The release list is built from dicts in GitHub's own JSON shape (author / uploader objects, a markdown body with escapes, every
asset field), so the radio's streaming parser sees what it would see. Faults on demand: rate limit (403 + X-RateLimit-Remaining 0),
a connection cut after N body bytes, a corrupted byte, a wrong size, a stall, a redirect to a host that is not GitHub's.

cmd_txt() = the \\OPEN705\\CMD.TXT the radio must write (test_fw_ota `install` then runs the real bootloader on that card)."""
import hashlib, json, os, random, struct

HERE = os.path.dirname(os.path.abspath(__file__)); ROOT = os.path.dirname(os.path.dirname(HERE))
CA_DIR = os.path.join(ROOT, "main", "firmware", "rtcore", "ca")
USERTRUST = open(os.path.join(CA_DIR, "usertrust_rsa.der"), "rb").read()
ISRG_X1 = open(os.path.join(CA_DIR, "isrg_root_x1.der"), "rb").read()
CA_FILES = {"/cert/open705/usertrust_rsa.der": USERTRUST, "/cert/open705/isrg_root_x1.der": ISRG_X1}

IPS = {"api.github.com": "140.82.121.6", "github.com": "140.82.121.4", "release-assets.githubusercontent.com": "185.199.108.133",
       "evil.example.net": "203.0.113.9"}
SUITES_GITHUB = (1 << 16) | (1 << 17) | (1 << 8) | (1 << 12) | (1 << 13) | (1 << 18) | (1 << 19) | (1 << 20) | (1 << 21)   # (no CBC-SHA1)
REPO = "sq6emm/open705"


def cmd_txt(nonce, tag, asset, fw):
    """\\OPEN705\\CMD.TXT exactly as rtcore/ota.c writes it (the bootloader runs it once: install \\recovery.dat, then start it)"""
    return ("# open705 online update: %s %s, written by fw %s\r\nnonce %s\r\nrecovery\r\nboot\r\n" % (tag, asset, fw, nonce)).encode()


def asset(rid, name, data, tag, label=""):
    aid = 900000000 + (hash(name) & 0xFFFFFF)
    return {"url": "https://api.github.com/repos/%s/releases/assets/%d" % (REPO, aid), "id": aid, "node_id": "RA_kwDOWW1pHM43RiEX",
            "name": name, "label": label,
            "uploader": {"login": "github-actions[bot]", "id": 41898282, "node_id": "MDM6Qm90NDE4OTgyODI=",
                         "avatar_url": "https://avatars.githubusercontent.com/in/15368?v=4", "gravatar_id": "", "type": "Bot", "site_admin": False,
                         "url": "https://api.github.com/users/github-actions%5Bbot%5D"},
            "content_type": "application/octet-stream", "state": "uploaded", "size": len(data),
            "digest": "sha256:" + hashlib.sha256(data).hexdigest(), "download_count": 3,
            "created_at": "2026-12-23T10:27:40Z", "updated_at": "2026-12-23T10:27:41Z",
            "browser_download_url": "https://github.com/%s/releases/download/%s/%s" % (REPO, tag, name)}


class Release:
    """one release: tag, firmware version, the region packages (bytes), prerelease; .assets() = the API objects"""
    def __init__(self, tag, fw, upd=None, upd_bl=None, upd_ja=None, upd_bl_ja=None, pre=False, date="2026-12-23T10:31:07Z", bl="0.7",
                 blid="cacc77cd0dfa", sha_file=True, sha_override=None, digest=True, name=None, extra=()):
        self.tag, self.fw, self.pre, self.date, self.bl, self.blid, self.name = tag, fw, pre, date, bl, blid, name or "open705 %s (firmware %s)" % (tag, fw)
        self.files = {}
        blx = bl.replace(".", "")
        if upd is not None: self.files["OPEN705_%s_UPD.dat" % fw] = upd
        if upd_bl is not None: self.files["OPEN705_%s_UPD_WITH_BL%s.dat" % (fw, blx)] = upd_bl
        if upd_ja is not None: self.files["OPEN705_%s_JA_UPD.dat" % fw] = upd_ja
        if upd_bl_ja is not None: self.files["OPEN705_%s_JA_UPD_WITH_BL%s.dat" % (fw, blx)] = upd_bl_ja
        self.files["OPEN705_%s_EU.dat" % fw] = b"A" * 3000            # package A (from stock ICOM): never offered by the radio
        self.files["OPEN705_%s_JA.dat" % fw] = b"J" * 3000
        if upd_bl is not None: self.files["OPEN705_BOOTLOADER_%s_%s.bin" % (bl, blid)] = b"\xff" * 4096
        if upd_bl_ja is not None: self.files["OPEN705_BOOTLOADER_%s_%s_JA.bin" % (bl, blid)] = b"\xfe" * 4096
        for n, d in extra: self.files[n] = d
        self.sha_name = "open705_%s_%s.sha256" % (tag, fw)
        if sha_file:
            lines = []
            for n, d in sorted(self.files.items()):
                h = (sha_override or {}).get(n) or hashlib.sha256(d).hexdigest()
                lines.append("%s  open705_%s_%s/%s\n" % (h, tag, fw, n))
            self.files[self.sha_name] = "".join(lines).encode()
        self.digest = digest

    def api(self, rid):
        a = []
        for n in sorted(self.files):
            x = asset(rid, n, self.files[n], self.tag)
            if not self.digest: x["digest"] = None
            a.append(x)
        return {"url": "https://api.github.com/repos/%s/releases/%d" % (REPO, rid), "assets_url": "https://api.github.com/repos/%s/releases/%d/assets" % (REPO, rid),
                "upload_url": "https://uploads.github.com/repos/%s/releases/%d/assets{?name,label}" % (REPO, rid),
                "html_url": "https://github.com/%s/releases/tag/%s" % (REPO, self.tag), "id": rid,
                "author": {"login": "github-actions[bot]", "id": 41898282, "node_id": "MDM6Qm90NDE4OTgyODI=", "type": "Bot", "site_admin": False,
                           "url": "https://api.github.com/users/github-actions%5Bbot%5D", "followers_url": "https://api.github.com/users/x/followers"},
                "node_id": "RE_kwDOWW1pHM4dd_h-", "tag_name": self.tag, "target_commitish": "main", "name": self.name, "draft": False,
                "immutable": False, "prerelease": self.pre, "created_at": self.date, "updated_at": self.date, "published_at": self.date,
                "assets": a, "tarball_url": "https://api.github.com/repos/%s/tarball/%s" % (REPO, self.tag),
                "zipball_url": "https://api.github.com/repos/%s/zipball/%s" % (REPO, self.tag),
                "body": "## open705 %s\r\n\r\nFirmware `%s`. Install: copy \"OPEN705_..._UPD.dat\" as \\\\recovery.dat {\"not\": [\"json\"]} é中\r\n| a | b |\r\n" % (self.tag, self.fw),
                "mentions_count": 0}


class Http:
    """one HTTPS host of the simulation (a cc3120_net TCP server handler): parses each request on a connection, answers by route()"""
    def __init__(self, gh, host, roots, names):
        self.gh, self.host = gh, host
        self.tls = dict(roots=roots, names=names, suites=SUITES_GITHUB, min_method=3, years=(2025, 2027))
        self.reqs = []

    def __call__(self, c, data):
        c.rq = getattr(c, "rq", b"") + data
        while b"\r\n\r\n" in c.rq:
            head, c.rq = c.rq.split(b"\r\n\r\n", 1)
            lines = head.decode("latin1").split("\r\n")
            meth, path, ver = (lines[0].split(" ") + ["", "", ""])[:3]
            hd = {l.split(":", 1)[0].strip().lower(): l.split(":", 1)[1].strip() for l in lines[1:] if ":" in l}
            r = dict(host=self.host, method=meth, path=path, ver=ver, headers=hd, t=self.gh.clock())
            self.reqs.append(r); self.gh.log.append(r)
            self.gh.route(self, c, r)


class FakeGitHub:
    def __init__(self, releases, clock=lambda: 0.0):
        self.releases, self.clock, self.log = releases, clock, []
        self.api = Http(self, "api.github.com", [USERTRUST], ["*.github.com", "github.com"])
        self.web = Http(self, "github.com", [USERTRUST], ["github.com", "*.github.com"])
        self.cdn = Http(self, "release-assets.githubusercontent.com", [ISRG_X1], ["*.github.com", "*.github.io", "*.githubusercontent.com", "github.com"])
        self.evil = Http(self, "evil.example.net", [ISRG_X1], ["evil.example.net"])
        # faults
        self.rate_limited = False; self.reset_at = 1798074120
        self.chunked = True; self.chunk_sizes = (1, 7, 300, 4000, 1)
        self.cut_after = None        # (asset name, bytes): the connection closes after that many body bytes, once
        self.stall_after = None      # (asset name, bytes): the body stops (connection stays open), once
        self.corrupt = None          # asset name: one byte flipped in what is served
        self.short = None            # asset name: 100 bytes fewer served, Content-Length says so
        self.redirect_to = None      # a host name: github.com redirects there instead of release-assets
        self.no_range = False        # the CDN ignores Range (answers 200 from byte 0)
        self.list_status = 200
        self.cut_done = self.stall_done = False
        self.served = {}             # asset name -> body bytes sent

    def attach(self, w):
        """put the hosts into the module model: DNS names, TCP servers on 443"""
        for h, ip in IPS.items(): w.hosts[h] = ip
        for srv in (self.api, self.web, self.cdn, self.evil): w.tcp_servers[(IPS[srv.host], 443)] = srv
        return self

    def find(self, tag, name):
        for r in self.releases:
            if r.tag == tag and name in r.files: return r.files[name]
        return None

    def list_json(self, n):
        return json.dumps([r.api(494401662 - i) for i, r in enumerate(self.releases[:n])], indent=None, ensure_ascii=False).encode("utf-8")

    def send(self, c, status, reason, headers, body, chunked=False):
        h = ["HTTP/1.1 %d %s" % (status, reason), "Date: Thu, 24 Dec 2026 00:07:46 GMT", "Server: github.com"]
        h += ["%s: %s" % kv for kv in headers]
        if chunked:
            h.append("Transfer-Encoding: chunked")
            out, i, k = [], 0, 0
            while i < len(body):
                n = min(self.chunk_sizes[k % len(self.chunk_sizes)], len(body) - i); k += 1
                out.append(b"%x\r\n" % n + body[i:i + n] + b"\r\n"); i += n
            out.append(b"0\r\n\r\n")
            data = b"".join(out)
        else:
            h.append("Content-Length: %d" % len(body)); data = body
        c.send(("\r\n".join(h) + "\r\n\r\n").encode("latin1") + data)

    def route(self, srv, c, r):
        p = r["path"]
        if srv is self.api:
            if self.rate_limited:
                self.send(c, 403, "rate limit exceeded", [("X-RateLimit-Limit", "60"), ("X-RateLimit-Remaining", "0"), ("X-RateLimit-Reset", str(self.reset_at)),
                                                          ("Content-Type", "application/json; charset=utf-8")],
                          b'{"message":"API rate limit exceeded for 192.0.2.1.","documentation_url":"https://docs.github.com/rest/overview/rate-limits-for-the-rest-api"}')
                c.close(); return
            pre = "/repos/%s/releases?per_page=" % REPO
            if not p.startswith(pre):
                self.send(c, 404, "Not Found", [], b'{"message":"Not Found"}'); c.close(); return
            body = self.list_json(int(p[len(pre):] or "30"))
            self.send(c, self.list_status, "OK", [("Content-Type", "application/json; charset=utf-8"), ("Cache-Control", "public, max-age=60, s-maxage=60"),
                                                  ("X-RateLimit-Limit", "60"), ("X-RateLimit-Remaining", "57"), ("X-RateLimit-Reset", str(self.reset_at))],
                      body, chunked=self.chunked)
            c.close(); return
        if srv is self.web:
            pre = "/%s/releases/download/" % REPO
            tag, _, name = p[len(pre):].partition("/") if p.startswith(pre) else ("", "", "")
            if self.find(tag, name) is None:
                self.send(c, 404, "Not Found", [], b"Not Found"); c.close(); return
            host = self.redirect_to or "release-assets.githubusercontent.com"
            sig = "".join(random.Random(name).choice("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789") for _ in range(700))
            loc = ("https://%s/github-production-release-asset/1500342556/c8be1940-%04x?sp=r&sv=2018-11-09&sr=b&spr=https&se=2026-12-24T00%%3A59%%3A45Z"
                   "&rscd=attachment%%3B+filename%%3D%s&rsct=application%%2Foctet-stream&jwt=%s&t=%s/%s") % (host, len(name), name, sig, tag, name)
            self.send(c, 302, "Found", [("Location", loc), ("Content-Type", "text/html; charset=utf-8")], b"")
            c.close(); return
        # the CDN (or the wrong host)
        q = p.split("&t=", 1)
        if len(q) != 2:
            self.send(c, 403, "Forbidden", [], b"AuthenticationFailed"); c.close(); return
        tag, _, name = q[1].partition("/")
        data = self.find(tag, name)
        if data is None:
            self.send(c, 404, "Not Found", [], b"BlobNotFound"); c.close(); return
        if self.corrupt == name: data = data[:len(data) // 2] + bytes([data[len(data) // 2] ^ 0x40]) + data[len(data) // 2 + 1:]
        if self.short == name: data = data[:-100]
        start, status, hd = 0, 200, [("Content-Type", "application/octet-stream"), ("Accept-Ranges", "bytes"), ("ETag", '"0x8DE41E3A"')]
        rg = r["headers"].get("range", "")
        if rg.startswith("bytes=") and rg.endswith("-") and not self.no_range:
            start = int(rg[6:-1]); status = 206
            hd.append(("Content-Range", "bytes %d-%d/%d" % (start, len(data) - 1, len(data))))
        body = data[start:]
        if self.cut_after and self.cut_after[0] == name and not self.cut_done and len(body) > self.cut_after[1]:
            self.cut_done = True
            self.send_head_only(c, status, hd, len(body))
            c.send(body[:self.cut_after[1]]); self.served[name] = self.served.get(name, 0) + self.cut_after[1]
            c.close(); return
        if self.stall_after and self.stall_after[0] == name and not self.stall_done and len(body) > self.stall_after[1]:
            self.stall_done = True
            self.send_head_only(c, status, hd, len(body))
            c.send(body[:self.stall_after[1]]); self.served[name] = self.served.get(name, 0) + self.stall_after[1]
            return                      # (nothing more, the connection stays open)
        self.send(c, status, "Partial Content" if status == 206 else "OK", hd, body)
        self.served[name] = self.served.get(name, 0) + len(body)
        c.close()

    def send_head_only(self, c, status, hd, n):
        h = ["HTTP/1.1 %d %s" % (status, "Partial Content" if status == 206 else "OK")] + ["%s: %s" % kv for kv in hd] + ["Content-Length: %d" % n]
        c.send(("\r\n".join(h) + "\r\n\r\n").encode("latin1"))
