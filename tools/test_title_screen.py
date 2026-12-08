import os
import subprocess
import time
from PIL import Image
import numpy as np

cwd = r'D:\Game\Emulator\PS3\KamenRiderBattrideWar\battride-recomp'
cap_dir = os.path.join(cwd, 'cap_title')
if os.path.exists(cap_dir):
    import shutil; shutil.rmtree(cap_dir)
os.makedirs(cap_dir, exist_ok=True)

env = os.environ.copy()
# Capture 10 frames spaced every 60 frames (1 per sec) starting frame 1600 (26.6s to 36.6s)
env['RSX_CAP'] = '1600:10:60'
env['RSX_CAP_DIR'] = cap_dir
env['AUDIO_PEAK'] = '1'

log_path = os.path.join(cwd, 'cap_title.log')
print("Launching krbw for 38 seconds to capture title screen sequence...")
with open(log_path, 'w', encoding='utf-8') as out:
    p = subprocess.Popen([os.path.join(cwd, 'build', 'krbw.exe')],
                         cwd=cwd, env=env, stdout=out, stderr=subprocess.STDOUT)
    time.sleep(38)
    p.terminate()
    try: p.wait(2)
    except: p.kill()

print("Run complete. Checking backbuffers:")
for root, dirs, files in os.walk(cap_dir):
    for f in sorted(files):
        if f.endswith('backbuffer.bmp'):
            fp = os.path.join(root, f)
            img = Image.open(fp)
            arr = np.array(img)
            png = fp[:-4] + '.png'
            img.save(png)
            print(f'{os.path.relpath(png, cwd)}: mean={arr.mean():.2f}, min={arr.min()}, max={arr.max()}')
