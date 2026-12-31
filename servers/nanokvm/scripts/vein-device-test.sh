#!/bin/bash
# Exercise the packaged server's website, pairing API, UDP listener, frame lifecycle
# and HID workers in an isolated container with synthetic HDMI and USB devices.
set -euo pipefail
cd "$(dirname "$0")/.."
out=$PWD/build/vein
qemu=$(command -v "${QEMU_RISCV64:-qemu-riscv64}")
builder=ghcr.io/sipeed/nanokvm-builder@sha256:62eaceeb289a33c1ee4a1e8c53984745fb93df7a94d9b0d6c91e08103d5ab81e
bundle=vein-nanokvm-2.5.4-riscv64.tar.gz
(cd "$out" && sha256sum -c "$bundle.sha256")
docker run --rm -i --network=none -u 0:0 --entrypoint /bin/bash \
    -v "$qemu:/qemu:ro" -v "$out/qemu:/sdk:ro" -v "$out/$bundle:/bundle.tar.gz:ro" \
    -v "$PWD/server/dl_lib:/stock:ro" -v "$PWD/server/include:/include:ro" \
    -v "$PWD/scripts/vein-fixture.c:/fixture.c:ro" \
    -v "$PWD/scripts/vein-encoder-test.cpp:/encoder-test.cpp:ro" \
    -v "$PWD/support/sg2002/additional/kvm_mmf:/mmf:ro" \
    -v "$out/vein-client:/client:ro" -v "$out/input.hevc:/input.hevc:ro" \
    "$builder" -seu <<'TEST'
mkdir -p /etc/kvm /tmp/server/dl_lib /kvmapp/kvm
cd /tmp/server
cp -a /stock/. dl_lib/
tar -xzf /bundle.tar.gz --strip-components=1
sha256sum -c SHA256SUMS
# Test the encoder manager separately at the lower SDK boundary.
sdk=/home/build/MaixCDK/components/3rd_party/sophgo-middleware/sophgo-middleware/v2
touch /dev/cvi_vc_enc{0,1}
riscv64-unknown-linux-musl-g++ -std=c++17 -O2 -static -march=rv64gc -mabi=lp64d \
    -DSENSOR_LONTIUM_LT6911 -DSENSOR2_TYPE=LONTIUM_LT6911_2M_60FPS_8BIT \
    -I/mmf/include -I"$sdk"/{sample/common,include,uapi,include/isp/cv181x,component/panel/cv181x,3rdparty/inih} \
    /encoder-test.cpp /mmf/src/kvm_mmf.cpp -Wl,--wrap=ioctl -latomic -o /encoder-test
timeout 10 /qemu -cpu thead-c906,zfa=false /encoder-test
touch /dev/hidg{0,1,2}
umask 077
cat > /etc/kvm/pwd <<'ACCOUNTS'
{"version":1,"users":[
 {"username":"owner","password":"$2b$04$wlCR9/WnMY/fy7D/XNrqRO7AoXvYG0y15gMGyb37eBA6ADZtXDyMC","role":"admin","enabled":true,"tokenVersion":1},
 {"username":"operator","password":"fixture","role":"user","enabled":true,"tokenVersion":2,"permissions":["console.control"]},
 {"username":"viewer","password":"fixture","role":"user","enabled":true,"tokenVersion":3,"permissions":["console.view"]}]}
ACCOUNTS

riscv64-unknown-linux-musl-gcc -march=rv64gc -mabi=lp64d -shared -fPIC -I/include \
    -O2 /fixture.c -o /fixture.so

timeout 45 python3 - <<'PY'
import json, re, secrets, subprocess, time, urllib.request, urllib.error
from pathlib import Path

stream = Path('/input.hevc').read_bytes()
aud = bytes.fromhex('0000014601')
assert stream.count(aud) == 2
split = stream.rindex(aud)
if stream[split - 1] == 0:
    split -= 1
Path('/idr').write_bytes(stream[:split])
Path('/predicted').write_bytes(stream[split:])
server = ['/qemu', '-L', '/sdk', '-cpu', 'thead-c906,zfa=false', '-E', 'GOMAXPROCS=2', './NanoKVM-Server']
pair = Path('/etc/kvm/vein.json')
devices = [Path('/dev/hidg' + str(i)) for i in range(3)]
keyboard = bytes.fromhex('0100000000000000 0100040000000000 0100000000000000 0000000000000000')
mouse = bytes.fromhex('00d204ff7f00 01d204ff7f00 01d204ff7fff 00d204ff7f00')
host = '192.168.1.50'
prefix = 'vein://' + host + ':4900?name=NanoKVM&invite='
# Legacy command still loads the shipped libraries without opening hardware.
invite = subprocess.check_output(server + ['vein-pair', 'viewer', host], text=True)
assert prefix + json.loads(pair.read_text())['devices'][0]['key'] in invite
pair.unlink()
invite = subprocess.check_output(server + ['vein-pair', 'operator', host, '--view-only'], text=True)
assert '&role=view' in invite and not json.loads(pair.read_text())['devices'][0]['control']
pair.unlink()
Path('/run/avahi-daemon').mkdir(exist_ok=True)
Path('/run/avahi-daemon/pid').touch()
announcement = Path('/etc/avahi/services/vein-remote.service')
origin = 'http://127.0.0.1'
browser = urllib.request.build_opener(urllib.request.HTTPCookieProcessor())
def api(method, data=None, path='/api/vein/pairing'):
    body = json.dumps(data).encode() if data is not None else None
    req = urllib.request.Request(origin + path, data=body, method=method,
                                 headers={'Origin': origin, 'Content-Type': 'application/json'})
    with browser.open(req, timeout=5) as response:
        if path.endswith('/pairing'):
            assert 'no-store' in response.headers['Cache-Control']
        result = json.load(response)
    assert result['code'] == 0, result.get('msg')
    return result.get('data')

# A single server process starts unpaired and handles both accounts.
proc = subprocess.Popen(server[:-1] + ['-E', 'LD_PRELOAD=/fixture.so', server[-1]],
                        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
try:
    deadline = time.monotonic() + 10
    while True:
        try:
            with browser.open(origin + '/', timeout=3) as response:
                assert response.headers['Cache-Control'] == 'no-cache'
                index = response.read().decode()
            break
        except urllib.error.URLError:
            if proc.poll() is not None or time.monotonic() > deadline:
                raise
            time.sleep(0.05)
    entry = re.search(r'src="(/assets/index-[^"]+\.js)"', index).group(1)
    with browser.open(origin + entry) as response:
        assert 'immutable' in response.headers['Cache-Control']
        desktop = re.search(rb'assets/desktop-[\w-]+\.js', response.read()).group().decode()
    ui = browser.open(origin + '/' + desktop).read()
    assert all(b'/api/vein/' + path in ui for path in (b'pairing', b'audio', b'discovery'))
    # Synthetic test-only-password encoded by the stock web login form.
    api('POST', {'username': 'owner', 'password':
        'U2FsdGVkX18i2qcZ1pb101EWc%2Feo0CzPwYrqq7bFEpmd36DHNiIOObNSriXVL53%2F'}, '/api/auth/login')
    settings = api('GET')
    assert settings['audio'] == dict(enabled=False, ready=False)
    state = settings['state']
    assert state['version'] == Path('VEIN_VERSION').read_text().strip()
    assert not state['saved']
    previous = None
    for user in ['operator', 'viewer']:
        for device in devices:
            device.write_bytes(b'')
        control = user == 'operator'
        result = api('POST', dict(revision=state['revision'], user=user, host=host, control=control))
        p = json.loads(pair.read_text())['devices'][-1]
        assert result['deviceId'] == p['id']
        assert p['control'] == control and pair.stat().st_mode & 0o777 == 0o600
        role = 'control' if control else 'view'
        assert result['invitation'] == prefix + p['key'] + '&role=' + role + '&video=hevc' and p['key'] != previous
        previous = p['key']
        status = api('GET')
        assert p['key'] not in json.dumps(status)
        state = status['state']
        assert state == result['state'] and state['active'] == dict(user=user, control=control)
        if control:
            assert state['discoveryAvailable'] and not state['discoverable']
            state = api('POST', dict(revision=state['revision'], enabled=True), '/api/vein/discovery')['state']
            assert state['discoverable']
            record = announcement.read_text()
            assert '_vein._udp' in record and 'version=' + state['version'] in record and p['key'] not in record
        permanent = secrets.token_bytes(32)
        Path('/key').write_bytes(permanent + bytes.fromhex(p['key']))
        subprocess.run(['/client', '4900', '/key', '/received.hevc', role], timeout=9, check=True)
        paired = json.loads(pair.read_text())['devices']
        assert paired[-1]['key'] == permanent.hex() and 'expires' not in paired[-1]
        assert len(paired) == (1 if control else 2)
        assert permanent.hex() not in json.dumps(api('GET'))
        assert Path('/received.hevc').read_bytes() == stream
        Path('/received.hevc').unlink()
        deadline = time.monotonic() + 5
        while not Path('/stopped').exists():
            assert time.monotonic() < deadline, 'capture still held'
            time.sleep(0.02)
        Path('/stopped').unlink()
        expected = [keyboard, b'', mouse] if user == 'operator' else [b''] * 3
        written = [d.read_bytes() for d in devices]
        assert written == expected, written
        print('C906 server: web pairing, video and HID passed for', user)
    state = api('DELETE', {'revision': state['revision'], 'id': paired[0]['id']})['state']
    assert len(state['devices']) == 1 and state['devices'][0]['user'] == 'viewer'
    assert not api('DELETE', {'revision': state['revision']})['state']['saved']
    assert not pair.exists() and not api('GET')['state']['saved'] and not announcement.exists()
    proc.terminate()
    logs, _ = proc.communicate(timeout=6)
    assert proc.returncode == 0 and previous not in logs, 'shutdown or log privacy failed'
    print('C906 server: embedded site, login, claims, individual revoke, unpair and shutdown passed')
finally:
    if proc.poll() is None:
        proc.kill()
        proc.wait()
PY
TEST
