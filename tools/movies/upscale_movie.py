"""Upscale one movie with a ComfyUI upscale model (spandrel, same loader ComfyUI uses).

usage: upscale_movie.py FFMPEG MODEL IN.PSS OUT.mkv [--frames N] [--batch B] [--passes P]
Frames are piped from ffmpeg (rgb24, display order, no drops) through the model on the GPU
(fp16; --passes 2 runs the 2x model twice for 4x) and into ffmpeg's NVENC HEVC encoder at near-lossless quality. Prints the frame count:
the runtime maps the game's decoded picture n to frame n of OUT.
"""
import subprocess, sys, time
import numpy as np
import torch
from spandrel import ModelLoader


def main():
    ffmpeg, model_path, src, dst = sys.argv[1:5]
    frames_limit = int(sys.argv[sys.argv.index("--frames") + 1]) if "--frames" in sys.argv else 0
    batch = int(sys.argv[sys.argv.index("--batch") + 1]) if "--batch" in sys.argv else 8
    passes = int(sys.argv[sys.argv.index("--passes") + 1]) if "--passes" in sys.argv else 1
    w, h = 640, 448
    model = ModelLoader().load_from_file(model_path).model.cuda().half().eval()
    scale = 2 ** passes
    dec_cmd = [ffmpeg, "-v", "error", "-i", src, "-map", "0:v:0", "-fps_mode", "passthrough"]
    if frames_limit:
        dec_cmd += ["-frames:v", str(frames_limit)]
    dec_cmd += ["-f", "rawvideo", "-pix_fmt", "rgb24", "-"]
    dec = subprocess.Popen(dec_cmd, stdout=subprocess.PIPE)
    enc = subprocess.Popen([ffmpeg, "-v", "error", "-y", "-f", "rawvideo", "-pix_fmt", "rgb24",
                            "-s", f"{w * scale}x{h * scale}", "-r", "30", "-i", "-",
                            "-c:v", "hevc_nvenc", "-preset", "p7", "-tune", "hq", "-rc", "constqp",
                            "-qp", "14", "-pix_fmt", "yuv444p", "-profile:v", "rext", dst],
                           stdin=subprocess.PIPE)
    frame_bytes = w * h * 3
    n = 0
    t0 = time.time()
    with torch.inference_mode():
        while True:
            chunk = []
            for _ in range(batch):
                buf = dec.stdout.read(frame_bytes)
                if len(buf) < frame_bytes:
                    break
                chunk.append(np.frombuffer(buf, np.uint8).reshape(h, w, 3))
            if not chunk:
                break
            x = torch.from_numpy(np.stack(chunk)).cuda().permute(0, 3, 1, 2).half().div_(255.0)
            outs = []
            for i in range(x.shape[0]):  # one frame at a time: a 1280x896 second pass is memory-heavy
                y = x[i:i + 1]
                for _ in range(passes):
                    y = model(y).clamp_(0.0, 1.0)
                outs.append(y)
            y = torch.cat(outs).mul_(255.0).round_().to(torch.uint8)
            enc.stdin.write(y.permute(0, 2, 3, 1).contiguous().cpu().numpy().tobytes())
            n += len(chunk)
            if n % 300 < len(chunk):
                print(f"{n} frames, {n / (time.time() - t0):.1f} fps", flush=True)
    enc.stdin.close()
    enc.wait()
    dec.wait()
    print(f"done: {n} frames in {time.time() - t0:.0f} s -> {dst}", flush=True)


if __name__ == "__main__":
    main()
