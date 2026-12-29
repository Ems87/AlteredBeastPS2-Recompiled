import os
import glob
import subprocess
from concurrent.futures import ThreadPoolExecutor, as_completed

SRC_DIR = r"f:\AlteredBeast-PC-Port\extracted_videos"
DST_DIR = r"f:\AlteredBeast-PC-Port\extracted_videos_mp4"

def convert_one(sfd_path: str) -> tuple[str, bool, str]:
    name = os.path.splitext(os.path.basename(sfd_path))[0]
    out_path = os.path.join(DST_DIR, name + ".mp4")
    if os.path.exists(out_path) and os.path.getsize(out_path) > 0:
        return (name, True, "skipped")

    cmd = [
        "ffmpeg", "-y", "-hide_banner", "-loglevel", "error",
        "-i", sfd_path,
        "-map", "0:v:0",
        "-map", "0:a:0?",
        "-vf", "scale=640:448:flags=lanczos,setsar=1",
        "-c:v", "libx264", "-crf", "18", "-preset", "veryfast", "-pix_fmt", "yuv420p",
        "-c:a", "aac", "-b:a", "192k", "-ar", "48000",
        "-movflags", "+faststart",
        out_path,
    ]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode == 0:
        return (name, True, "ok")
    return (name, False, res.stderr.strip()[:200])

def main():
    os.makedirs(DST_DIR, exist_ok=True)
    files = sorted(glob.glob(os.path.join(SRC_DIR, "*.sfd")))
    total = len(files)
    ok_count = 0
    fail_list = []

    with ThreadPoolExecutor(max_workers=6) as ex:
        futs = [ex.submit(convert_one, p) for p in files]
        for idx, fut in enumerate(as_completed(futs), 1):
            name, ok, msg = fut.result()
            if ok:
                ok_count += 1
            else:
                fail_list.append((name, msg))
            if idx % 40 == 0 or idx == total:
                print(f"[{idx}/{total}] ok={ok_count} fail={len(fail_list)}", flush=True)

    print(f"DONE: {ok_count}/{total} converted -> {DST_DIR}")
    for name, msg in fail_list[:10]:
        print(f"  FAIL {name}: {msg}")

if __name__ == "__main__":
    main()
