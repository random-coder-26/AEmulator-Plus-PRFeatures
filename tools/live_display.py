"""View and control the MobileUI primary framebuffer during --boot-ui."""
import queue
import re
import struct
import subprocess
import sys
import threading
import tkinter as tk
from PIL import Image, ImageTk


def decode(data):
    if len(data) < 16:
        return
    magic, w, h, frame = struct.unpack_from("<4sIII", data)
    if magic != b"WPFB" or not frame or not (0 < w <= 4096 and 0 < h <= 4096):
        return
    if len(data) == 16 + 4*w*h:
        return frame, Image.frombytes("RGB", (w, h), data[16:], "raw", "BGRX")


def point(x, y, width, height, image_width, image_height, clamp=False):
    x -= (width - image_width) // 2
    y -= (height - image_height) // 2
    if not clamp and not (0 <= x < image_width and 0 <= y < image_height):
        return None
    return (min(767, max(0, x * 768 // image_width)),
            min(1279, max(0, y * 1280 // image_height)))


def record(phase, x, y):
    if phase not in ("D", "M", "U") or not (0 <= x < 768 and 0 <= y < 1280):
        raise ValueError("Invalid touch")
    return f"{phase}{x:04d}{y:04d}"


def send(remote, events):
    if not re.fullmatch(r"/data/local/tmp/wp8-test-[a-f0-9]{16}", remote):
        raise ValueError("Invalid session")
    lines = " ".join(record(*event) for event in events)
    subprocess.run(["adb", "shell", f"printf '%s\\n' {lines} >> {remote}/touch"],
                   check=True, timeout=5, creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))


def main(remote):
    if not re.fullmatch(r"/data/local/tmp/wp8-test-[a-f0-9]{16}", remote):
        raise ValueError("Expected an isolated headless_test directory")
    root = tk.Tk()
    root.title("RM820 • Waiting for the first guest frame")
    root.configure(background="black")
    root.geometry("384x640")
    panel = tk.Label(root, bg="black", borderwidth=0)
    panel.pack(fill="both", expand=True)
    inbox = queue.Queue(1)
    stop = threading.Event()

    primary_only = threading.Event()
    primary_only.set()

    touches = queue.Queue()
    held = None
    diagnostic = False

    def writer():
        while True:
            first = touches.get()
            if first is None:
                return
            batch = [first]
            while len(batch) < 32 and not touches.empty():
                item = touches.get()
                if item is None:
                    touches.put(None)
                    break
                if item[0] == batch[-1][0] == "M":
                    batch[-1] = item
                else:
                    batch.append(item)
            try:
                send(remote, batch)
            except (OSError, subprocess.SubprocessError) as error:
                print("Touch delivery failed", error, flush=True)

    def touch(event, phase):
        nonlocal held
        if not hasattr(panel, "photo") or (phase == "D" and (diagnostic or held)):
            return
        if phase != "D" and held is None:
            return
        pos = point(event.x, event.y, panel.winfo_width(), panel.winfo_height(),
                    panel.photo.width(), panel.photo.height(), phase != "D")
        if pos is not None:
            touches.put((phase, *pos))
            held = None if phase == "U" else pos

    def release(event=None):
        nonlocal held
        if held:
            touches.put(("U", *held))
            held = None

    panel.bind("<ButtonPress-1>", lambda e: touch(e, "D"))
    panel.bind("<B1-Motion>", lambda e: touch(e, "M"))
    panel.bind("<ButtonRelease-1>", lambda e: touch(e, "U"))
    root.bind("<FocusOut>", release)
    sender = threading.Thread(target=writer, daemon=True)
    sender.start()

    def toggle(event):
        release()
        if primary_only.is_set():
            primary_only.clear()
        else:
            primary_only.set()

    root.bind("<Tab>", toggle)

    def read_frames():
        def read(cmd):
            return subprocess.check_output(["adb", "exec-out", cmd], timeout=6,
                                           stderr=subprocess.DEVNULL,
                                           creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
        primary, client = remote + "/fb.raw", remote + "/client.raw"
        previous = None
        last_pixels = None
        while not stop.wait(0.15):
            try:
                path = primary
                if not primary_only.is_set() and read(f"if test -s {client}; then echo yes; fi").strip()==b"yes":
                    path = client
                header = read(f"head -c 16 {path} 2>/dev/null")
                if len(header) != 16 or (path,header) == previous or inbox.full():
                    continue
                # Check the sequence on Android, before the slower USB transfer.
                # A round trip per header can exceed an entire frame interval.
                snapshot = remote + "/snapshot.raw"
                packet = read(f"cp {path} {snapshot} && head -c 16 {path} && cat {snapshot}")
                data = packet[16:]
                result = decode(data)
                header = data[:16]
                stable = result and header == packet[:16]
                if result:
                    pixels = (path, data[16:])
                    stable = stable or last_pixels == pixels
                    last_pixels = pixels
                if stable:
                    inbox.put_nowait((path==client,*result))
                    previous = path,header
            except subprocess.SubprocessError:
                continue

    def refresh():
        nonlocal diagnostic
        try:
            is_client, frame, image = inbox.get_nowait()
            diagnostic = is_client
            panel.original = image
            resize()
            label = "OOBE client draw" if is_client else "MobileUI frame"
            root.title(f"RM820 • {image.width} × {image.height} • {label} {frame} - Tab to switch")
            print(f"Displayed {label} {frame}", flush=True)
        except queue.Empty:
            pass
        root.after(60, refresh)

    def resize(event=None):
        image = getattr(panel, "original", None)
        if image is None:
            return
        scaled = image.copy()
        scaled.thumbnail((max(1, panel.winfo_width()), max(1, panel.winfo_height())))
        panel.photo = ImageTk.PhotoImage(scaled)
        panel.configure(image=panel.photo)

    panel.bind("<Configure>", resize)
    threading.Thread(target=read_frames, daemon=True).start()
    refresh()
    root.mainloop()
    stop.set()
    release()
    touches.put(None)
    sender.join(1)
    close_session(remote)


def close_session(remote):
    if not re.fullmatch(r"/data/local/tmp/wp8-test-[a-f0-9]{16}", remote):
        raise ValueError("Invalid session")
    command = (f'cd {remote} || exit 1; '
               'for i in 1 2 3 4 5; do test -s runner.pid && break; sleep 1; done; '
               'read pid <runner.pid || exit 1; case "$pid" in ""|*[!0-9]*) exit 1;; esac; '
               f'test "$(readlink /proc/$pid/cwd)" = "{remote}" && '
               f'test "$(readlink /proc/$pid/exe)" = "{remote}/engine" && '
               'touch closed && kill -TERM "$pid"')
    subprocess.run(["adb", "shell", command], check=True, timeout=10)


if __name__ == "__main__":
    main(sys.argv[1])
