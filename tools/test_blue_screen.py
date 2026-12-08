import os
import subprocess
import time

cwd = r'D:\Game\Emulator\PS3\KamenRiderBattrideWar\battride-recomp'
cap_dir = os.path.join(cwd, 'cap_blue')
if os.path.exists(cap_dir):
    import shutil
    shutil.rmtree(cap_dir)
os.makedirs(cap_dir, exist_ok=True)

env = os.environ.copy()
env['AUDIO_PEAK'] = '1'
# Capture 5 frames around frame 1200 (20s)
env['RSX_CAP'] = '1200:5:30'
env['RSX_CAP_DIR'] = cap_dir

print("Launching krbw for 25 seconds to reach dialog/save check...")
log_path = os.path.join(cwd, 'cap_blue.log')
with open(log_path, 'w', encoding='utf-8') as out:
    proc = subprocess.Popen([os.path.join(cwd, 'build', 'krbw.exe')],
                            cwd=cwd, env=env, stdout=out, stderr=subprocess.STDOUT)
    time.sleep(25)
    proc.terminate()
    try:
        proc.wait(timeout=3)
    except subprocess.TimeoutExpired:
        proc.kill()

print("Finished run. Checking generated files:")
for root, dirs, files in os.walk(cap_dir):
    for f in files:
        if f.endswith('.bmp') or f.endswith('.txt'):
            fp = os.path.join(root, f)
            print(os.path.relpath(fp, cwd), os.path.getsize(fp))
