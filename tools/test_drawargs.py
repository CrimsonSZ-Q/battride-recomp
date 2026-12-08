import os
import subprocess
import time

cwd = r'D:\Game\Emulator\PS3\KamenRiderBattrideWar\battride-recomp'
env = os.environ.copy()
env['DRAWARGS'] = '50'
env['VP_SUBMIT'] = '10'

log_path = os.path.join(cwd, 'drawargs.log')
with open(log_path, 'w', encoding='utf-8') as out:
    p = subprocess.Popen([os.path.join(cwd, 'build', 'krbw.exe')],
                         cwd=cwd, env=env, stdout=out, stderr=subprocess.STDOUT)
    time.sleep(5)
    p.terminate()
    try:
        p.wait(2)
    except:
        p.kill()

with open(log_path, 'r', encoding='utf-8', errors='ignore') as f:
    lines = [l.strip() for l in f if '[DRAWARGS]' in l or '[PRESENTGATE]' in l]

print(f"Found {len(lines)} lines:")
for l in lines[:30]:
    print(l)
