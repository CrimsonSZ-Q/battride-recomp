import os
import shutil
import subprocess
import time
import numpy as np
from PIL import Image

cwd = r'D:\Game\Emulator\PS3\KamenRiderBattrideWar\battride-recomp'
exe = os.path.join(cwd, 'build', 'krbw.exe')

# ---- TEST 1: Opening PAMF Video Playback + Frame Pacing ----
print("=== TEST 1: PAMF Video Playback & Frame Pacing ===")
cap_dir = os.path.join(cwd, 'cap_verify_video')
if os.path.exists(cap_dir):
    shutil.rmtree(cap_dir)
os.makedirs(cap_dir, exist_ok=True)

env1 = os.environ.copy()
env1['PERF'] = '1'
env1['PAD_SCRIPT'] = '10.0:0x0008,12.0:0x0008'
env1['RSX_CAP'] = '1050:4:30'
env1['RSX_CAP_DIR'] = cap_dir

log1 = os.path.join(cwd, 'verify_video.log')
with open(log1, 'w', encoding='utf-8') as out:
    p = subprocess.Popen([exe], cwd=cwd, env=env1, stdout=out, stderr=subprocess.STDOUT)
    time.sleep(24)
    p.terminate()
    try:
        p.wait(3)
    except subprocess.TimeoutExpired:
        p.kill()

with open(log1, 'r', encoding='utf-8', errors='ignore') as f:
    lines1 = f.readlines()

sail_lines = [l.strip() for l in lines1 if '[sail_video]' in l or '[cellSail]' in l]
perf_lines = [l.strip() for l in lines1 if '[PERF]' in l]
print("SAIL lines:", len(sail_lines))
for l in sail_lines[:15]:
    print(" ", l)
print("PERF lines (last 6):")
for l in perf_lines[-6:]:
    print(" ", l)

for root, dirs, files in os.walk(cap_dir):
    for f in sorted(files):
        if f == 'backbuffer.bmp':
            fp = os.path.join(root, f)
            img = Image.open(fp)
            arr = np.array(img)
            png = fp[:-4] + '.png'
            img.save(png)
            print(f"Captured {os.path.relpath(png, cwd)}: mean={arr.mean():.2f}, min={arr.min()}, max={arr.max()}")

# ---- TEST 2: Audio Output Verification (Title Screen) ----
print("\n=== TEST 2: MultiStream SPU Audio Verification ===")
wav_raw = os.path.join(cwd, 'verify_audio.raw')
if os.path.exists(wav_raw):
    os.remove(wav_raw)

env2 = os.environ.copy()
env2['KRBW_SKIP_MOVIE'] = '1'
env2['AUDIO_PEAK'] = '1'
env2['AUDIO_WAV'] = wav_raw
env2['PAD_SCRIPT'] = '10.0:0x0008,12.0:0x0008,16.0:0x2000,19.0:0x2000'

log2 = os.path.join(cwd, 'verify_audio.log')
with open(log2, 'w', encoding='utf-8') as out:
    p = subprocess.Popen([exe], cwd=cwd, env=env2, stdout=out, stderr=subprocess.STDOUT)
    time.sleep(24)
    p.terminate()
    try:
        p.wait(3)
    except subprocess.TimeoutExpired:
        p.kill()

if os.path.exists(wav_raw) and os.path.getsize(wav_raw) > 0:
    samples = np.fromfile(wav_raw, dtype=np.float32)
    peak = float(np.max(np.abs(samples)))
    rms = float(np.sqrt(np.mean(samples ** 2)))
    nz = int(np.count_nonzero(np.abs(samples) > 1e-4))
    dur = len(samples) / (48000.0 * 2.0)
    print(f"Audio RAW: {len(samples)} float samples ({dur:.2f}s stereo 48kHz)")
    print(f"  PEAK amplitude: {peak:.5f}")
    print(f"  RMS  amplitude: {rms:.5f}")
    print(f"  Audible samples (>1e-4): {nz} ({100.0*nz/len(samples):.2f}%)")
else:
    print("Audio RAW not found or empty!")
