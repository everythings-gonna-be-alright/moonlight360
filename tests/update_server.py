#!/usr/bin/env python3
"""GitHub as the updater sees it, on this machine, for tests/test_update.c.

    python3 tests/update_server.py <folder>

Makes a certificate authority and a certificate for localhost signed by it, plus a second authority that signed
nothing the server shows, in <folder> (ca.pem, other_ca.pem). Serves HTTPS on a free port and writes it to
<folder>/port once listening. What it serves depends on the path's first part, the test's scenario:

  /<scenario>/release.json           the latest release, as GitHub's API gives it
  /<scenario>/download/v9.9.9/moonlight360.xex   redirects, as GitHub does, to
  /<scenario>/files/moonlight360.xex             the file: 1.5 MB, the same bytes every run

Scenarios: good, same_version, bad_sha, short (the file ends early), http_redirect (the redirect is to plain HTTP),
slow (the file trickles, for a cancel), foreign (the release links to another repository's file).
"""
import hashlib, http.server, json, os, socketserver, ssl, subprocess, sys, threading, time

folder = sys.argv[1]
os.makedirs(folder, exist_ok=True)
def run(*args):
    subprocess.run(args, check=True, cwd=folder, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
run("openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "2", "-subj", "/CN=Test CA",
    "-keyout", "ca.key", "-out", "ca.pem")
run("openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "2", "-subj", "/CN=Other CA",
    "-keyout", "other_ca.key", "-out", "other_ca.pem")
run("openssl", "req", "-newkey", "rsa:2048", "-nodes", "-subj", "/CN=localhost", "-keyout", "server.key",
    "-out", "server.csr")
with open(os.path.join(folder, "san.ext"), "w") as f:
    f.write("subjectAltName=DNS:localhost,IP:127.0.0.1\nbasicConstraints=CA:FALSE\n")
run("openssl", "x509", "-req", "-in", "server.csr", "-CA", "ca.pem", "-CAkey", "ca.key", "-CAcreateserial",
    "-days", "2", "-extfile", "san.ext", "-out", "server.pem")

FILE = bytes((i * 7919 + (i >> 8)) & 0xFF for i in range(1536 * 1024))
SHA = hashlib.sha256(FILE).hexdigest()
port = 0
SCENARIOS = {"good", "same_version", "bad_sha", "short", "http_redirect", "slow", "foreign"}

class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_GET(self):
        parts = self.path.strip("/").split("/")
        scenario, rest = parts[0], "/".join(parts[1:])
        base = f"https://localhost:{port}/{scenario}"
        if scenario not in SCENARIOS:
            self.reply(404, b"{\"message\":\"Not Found\"}", "application/json")
        elif rest == "release.json":
            prefix = base if scenario != "foreign" else f"https://localhost:{port}/someone-else"
            body = json.dumps({
                "tag_name": "v0.0.1" if scenario == "same_version" else "v9.9.9",
                "assets": [{
                    "name": "moonlight360.xex", "size": len(FILE),
                    "digest": "sha256:" + ("0" * 64 if scenario == "bad_sha" else SHA),
                    "browser_download_url": f"{prefix}/download/v9.9.9/moonlight360.xex",
                }],
            }).encode()
            self.reply(200, body, "application/json")
        elif rest == "download/v9.9.9/moonlight360.xex":
            target = f"{base}/files/moonlight360.xex"
            if scenario == "http_redirect":
                target = target.replace("https://", "http://")
            self.send_response(302)
            self.send_header("Location", target)
            self.send_header("Content-Length", "0")
            self.end_headers()
        elif rest == "files/moonlight360.xex":
            data = FILE[: len(FILE) // 2] if scenario == "short" else FILE
            self.send_response(200)
            self.send_header("Content-Type", "application/octet-stream")
            self.send_header("Content-Length", str(len(FILE)))
            self.end_headers()
            try:
                if scenario == "slow":
                    for i in range(0, len(data), 4096):
                        self.wfile.write(data[i:i + 4096])
                        time.sleep(0.05)
                else:
                    self.wfile.write(data)
            except (BrokenPipeError, ConnectionResetError):
                pass
            if scenario == "short":
                self.close_connection = True
        else:
            self.reply(404, b"{\"message\":\"Not Found\"}", "application/json")

    def reply(self, code, body, kind):
        self.send_response(code)
        self.send_header("Content-Type", kind)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

class Server(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True

server = Server(("127.0.0.1", 0), Handler)
port = server.server_address[1]
context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
context.load_cert_chain(os.path.join(folder, "server.pem"), os.path.join(folder, "server.key"))
server.socket = context.wrap_socket(server.socket, server_side=True)
with open(os.path.join(folder, "file.sha256"), "w") as f:
    f.write(SHA)
with open(os.path.join(folder, "port.tmp"), "w") as f:
    f.write(str(port))
os.replace(os.path.join(folder, "port.tmp"), os.path.join(folder, "port"))
server.serve_forever()
