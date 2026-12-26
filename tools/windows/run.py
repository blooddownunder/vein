# win.py 'powershell script' : runs it in the development VM through the guest agent, as SYSTEM
import subprocess,json,base64,sys,time
def ga(d):
    r=subprocess.run(['sudo','-n','virsh','qemu-agent-command','vein-win-dev',json.dumps(d),'--timeout','20'],capture_output=True,text=True)
    if r.returncode: raise SystemExit(r.stderr.strip())
    return json.loads(r.stdout)['return']
s=sys.argv[1] if len(sys.argv)>1 else sys.stdin.read()
s="$ProgressPreference='SilentlyContinue';[Console]::OutputEncoding=[Text.Encoding]::UTF8;"+s
pid=ga({'execute':'guest-exec','arguments':{'path':'powershell.exe','arg':['-NoProfile','-ExecutionPolicy','Bypass','-EncodedCommand',base64.b64encode(s.encode('utf-16le')).decode()],'capture-output':True}})['pid']
while True:
    r=ga({'execute':'guest-exec-status','arguments':{'pid':pid}})
    if r['exited']: break
    time.sleep(.5)
for k in ('out-data','err-data'):
    if k in r: sys.stdout.write(base64.b64decode(r[k]).decode('utf8','replace'))
sys.exit(r.get('exitcode',0))
