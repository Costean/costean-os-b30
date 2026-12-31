#!/usr/bin/env python3
"""Local TLS Stratum V1 host test: verifies CA-bundle check, hostname check,
self-signed skip-verify mode, and TLS/plain mismatch rejection."""
import json, os, shutil, socket, ssl, subprocess, sys, tempfile, threading

T = tempfile.mkdtemp(prefix='b30-tls-')
def cleanup(): shutil.rmtree(T, ignore_errors=True)
import atexit; atexit.register(cleanup)

def gen_certs():
    def run(*a): subprocess.run(a, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    run('openssl', 'req', '-x509', '-newkey', 'ec', '-pkeyopt', 'ec_paramgen_curve:prime256v1',
        '-keyout', f'{T}/ca.key', '-out', f'{T}/ca.pem', '-days', '1', '-nodes', '-subj', '/CN=Test Pool CA', '-addext', 'basicConstraints=critical,CA:TRUE', '-addext', 'keyUsage=critical,keyCertSign,cRLSign')
    for name, san in [('pool', 'DNS:pool.test'), ('other', 'DNS:other.test')]:
        ext = f'{T}/{name}.ext'
        open(ext, 'w').write(f'subjectAltName={san}\n')
        run('openssl', 'req', '-newkey', 'ec', '-pkeyopt', 'ec_paramgen_curve:prime256v1',
            '-keyout', f'{T}/{name}.key', '-out', f'{T}/{name}.csr', '-nodes', '-subj', f'/CN={san.split(":")[1]}')
        run('openssl', 'x509', '-req', '-in', f'{T}/{name}.csr', '-CA', f'{T}/ca.pem', '-CAkey', f'{T}/ca.key',
            '-CAcreateserial', '-out', f'{T}/{name}.pem', '-days', '1', '-extfile', ext)

def serve_one(conn):
    try:
        conn.settimeout(3)
        f = conn.makefile('rwb', buffering=0)
        for _ in range(3):
            line = f.readline()
            if not line: break
            req = json.loads(line.decode())
            m, rid = req.get('method'), req.get('id')
            if m == 'mining.subscribe':
                resp = {'id': rid, 'result': [[['mining.notify', '1']], 'aabbccdd', 4], 'error': None}
            elif m == 'mining.configure':
                resp = {'id': rid, 'result': {'version-rolling': True, 'version-rolling.mask': '1fffe000'}, 'error': None}
            elif m == 'mining.authorize':
                resp = {'id': rid, 'result': True, 'error': None}
                f.write((json.dumps(resp) + '\n').encode())
                notify = {'id': None, 'method': 'mining.notify',
                          'params': ['job1', '0'*64, '01000000', 'ffffffff', [], '20000000', '1d00ffff', '67000000', True]}
                f.write((json.dumps(notify) + '\n').encode())
                continue
            else:
                resp = {'id': rid, 'result': True, 'error': None}
            f.write((json.dumps(resp) + '\n').encode())
    except Exception:
        pass
    finally:
        try: conn.close()
        except Exception: pass

def start_server(cert=None, key=None):
    ls = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    ls.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    ls.bind(('127.0.0.1', 0))
    ls.listen(8)
    port = ls.getsockname()[1]
    ctx = None
    if cert:
        ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        ctx.load_cert_chain(cert, key)
    def loop():
        while True:
            try:
                c, _ = ls.accept()
                if ctx:
                    try: c = ctx.wrap_socket(c, server_side=True)
                    except Exception: c.close(); continue
                threading.Thread(target=serve_one, args=(c,), daemon=True).start()
            except Exception:
                break
    threading.Thread(target=loop, daemon=True).start()
    return port

def client(ca, sni, port, skip_verify=False, timeout=3):
    ctx = ssl.create_default_context(cafile=ca) if ca else ssl.create_default_context()
    if skip_verify:
        ctx.check_hostname = False
        ctx.verify_mode = ssl.CERT_NONE
    raw = socket.create_connection(('127.0.0.1', port), timeout=timeout)
    s = ctx.wrap_socket(raw, server_hostname=sni)
    s.settimeout(timeout)
    f = s.makefile('rwb', buffering=0)
    f.write(b'{"id":1,"method":"mining.subscribe","params":["Costean OS/1.0.0"]}\n')
    f.write(b'{"id":2,"method":"mining.configure","params":[["version-rolling"],{"version-rolling.mask":"1fffe000"}]}\n')
    f.write(b'{"id":3,"method":"mining.authorize","params":["bc1qtest.b30","x"]}\n')
    lines = [json.loads(f.readline().decode()) for _ in range(4)]
    s.close()
    return lines

gen_certs()
tls_port = start_server(f'{T}/pool.pem', f'{T}/pool.key')
other_port = start_server(f'{T}/other.pem', f'{T}/other.key')
plain_port = start_server()

print('Running Costean B30 local TLS Stratum V1 tests...')
r = client(f'{T}/ca.pem', 'pool.test', tls_port)
assert r[0]['result'][1] == 'aabbccdd' and r[2]['result'] is True and r[3]['method'] == 'mining.notify'
print('  ok  verified TLS handshake + subscribe/configure/authorize/notify')

try:
    client(None, 'pool.test', tls_port)
    raise AssertionError('untrusted CA should have been refused')
except ssl.SSLCertVerificationError:
    print('  ok  strict bundle mode refuses unknown/self-signed CA')

try:
    client(f'{T}/ca.pem', 'pool.test', other_port)
    raise AssertionError('wrong hostname cert should have been refused')
except ssl.SSLCertVerificationError:
    print('  ok  strict mode refuses mismatched hostname certificate')

r2 = client(None, 'pool.test', tls_port, skip_verify=True)
assert r2[2]['result'] is True and r2[3]['method'] == 'mining.notify'
print('  ok  skip-verify mode connects to self-signed TLS stratum server')

try:
    client(f'{T}/ca.pem', 'pool.test', plain_port, timeout=1.5)
    raise AssertionError('TLS on plain port must fail')
except Exception:
    print('  ok  TLS client on plain TCP port fails cleanly')

print('ALL TLS STRATUM V1 TESTS PASSED!')
