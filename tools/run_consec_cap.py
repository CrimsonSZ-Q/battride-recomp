import os
import subprocess
import time

cwd = r'D:\Game\Emulator\PS3\KamenRiderBattrideWar\battride-recomp'
cap_dir = os.path.join(cwd, 'cap_steady')
if os.path.exists(cap_dir):
    import shutil
    shutil.rmtree(cap_dir)
os.makedirs(cap_dir, exist_ok=True)

env = os.environ.copy()
env['RSX_CAP'] = '180:5:1'  # capture 5 frames starting at frame 180
env['RSX_CAP_DIR'] = cap_dir
env['AUDIO_PEAK'] = '1'

print(f'Starting krbw with RSX_CAP_DIR={cap_dir}')
log_path = os.path.join(cwd, 'cap_steady.log')
with open(log_path, 'w', encoding='utf-8') as out:
    proc = subprocess.Popen([os.path.join(cwd, 'build', 'krbw.exe')],
                            cwd=cwd, env=env, stdout=out, stderr=subprocess.STDOUT)
    time.sleep(8)
    proc.terminate()
    try:
        proc.wait(timeout=3)
    except subprocess.TimeoutExpired:
        proc.kill()

print('Done test run. Checking output files:')
for root, dirs, files in os.walk(cap_dir):
    for f in files:
        fp = os.path.join(root, f)
        print(os.path.relpath(fp, cwd), os.path.getsize(fp))
