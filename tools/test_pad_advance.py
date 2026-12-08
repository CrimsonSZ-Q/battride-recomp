import os
import subprocess
import time

cwd = r'D:\Game\Emulator\PS3\KamenRiderBattrideWar\battride-recomp'
cap_dir = os.path.join(cwd, 'cap_advance')
if os.path.exists(cap_dir):
    import shutil
    shutil.rmtree(cap_dir)
os.makedirs(cap_dir, exist_ok=True)

env = os.environ.copy()
# CIRCLE is 0x2000 in PS3 pad bitmask: (CELL_PAD_CTRL_CIRCLE)
# Also CROSS is 0x4000, START is 0x0008
# Press Circle repeatedly: at 3.0s, 4.5s, 6.0s, 7.5s, 9.0s, 10.5s, 12.0s
env['PAD_SCRIPT'] = '3.0:0x2000,4.5:0x2000,6.0:0x2000,7.5:0x2000,9.0:0x2000,10.5:0x2000,12.0:0x2000'
env['AUDIO_PEAK'] = '1'
env['RSX_CAP'] = '200:10:60'  # capture 10 frames spaced every 60 frames (1 per sec) starting frame 200
env['RSX_CAP_DIR'] = cap_dir

print("Launching krbw with PAD_SCRIPT to advance dialog...")
log_path = os.path.join(cwd, 'cap_advance.log')
with open(log_path, 'w', encoding='utf-8') as out:
    proc = subprocess.Popen([os.path.join(cwd, 'build', 'krbw.exe')],
                            cwd=cwd, env=env, stdout=out, stderr=subprocess.STDOUT)
    time.sleep(15)
    proc.terminate()
    try:
        proc.wait(timeout=3)
    except subprocess.TimeoutExpired:
        proc.kill()

print("Finished run. Checking generated files:")
for f in sorted(os.listdir(cap_dir)):
    fp = os.path.join(cap_dir, f)
    print(f, os.path.getsize(fp))
