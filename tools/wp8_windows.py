"""Run the RM820 on a locally built qemu-winrt with a QMP viewer."""
import argparse
import json
import io
import shutil
import socket
import struct
import os
from pathlib import Path
import subprocess
import tempfile
import time

from wp8_boot import arguments, events
from wp8_panel import panel


def launch(binary, image, ssdt, touch):
    args = arguments(ssdt, image, (768, 1280))
    args[0] = binary
    args += ['-icount', 'shift=0,sleep=off']
    args[args.index('-action') + 1] = 'reboot=reset,shutdown=pause'
    args += ['-global', 'qcom-mdp4-probe.boot-width=768',
             '-global', 'qcom-mdp4-probe.boot-height=1280',
             '-global', 'qcom-mdp4-probe.gpu-chip-id=0x02020005',
             '-global', 'qcom-mdp4-probe.software-binning=on',
             '-display', 'none', '-qmp', 'stdio']
    if touch:
        for device in ('usb-kbd,', 'usb-tablet,'):
            i = next(i for i, value in enumerate(args) if value.startswith(device))
            del args[i-1:i+1]
        args[args.index('-M')+1] += ',winrt-qcom-synaptics-touch=on'
        args += ['-global', 'qcom-msm8660-input.buttons=on',
                 '-global', 'qcom-msm8660-input.invert-y=off']
    return args


class Monitor:
    def __init__(self, process, frame):
        self.process = process
        self.frame = frame
        self.gpu = False
        self.retry = 0
        if 'QMP' not in json.loads(process.stdout.readline()):
            raise RuntimeError('No QMP greeting')
        self.call('qmp_capabilities')

    def call(self, name, **args):
        p = self.process
        p.stdin.write(json.dumps(dict(execute=name, arguments=args)) + '\n')
        p.stdin.flush()
        for line in p.stdout:
            response = json.loads(line)
            if response.get('event') == 'RESET':
                self.gpu = False
                print('Guest reset', flush=True)
            if response.get('event') == 'SHUTDOWN':
                raise RuntimeError(response['data']['reason'])
            if 'error' in response:
                raise RuntimeError(response['error']['desc'])
            if 'return' in response:
                return response['return']
        raise RuntimeError('QEMU stopped')

    def capture(self):
        if self.gpu or time.monotonic() > self.retry:
            try:
                self.call('screendump', device='qcdx', filename=str(self.frame))
                self.gpu = True
            except RuntimeError as err:
                if 'not bound' not in str(err):
                    raise
                self.retry = time.monotonic() + 1
        if not self.gpu:
            self.call('screendump', filename=str(self.frame))


def viewer(vm):
    import tkinter as tk
    from PIL import Image, ImageTk
    root = tk.Tk()
    root.title('RM820 ÃƒÂ¢Ã¢â€šÂ¬Ã‚Â¢ Windows Phone 8')
    height = min(1280, int(root.winfo_screenheight() * 0.78))
    width = height * 3 // 5
    display = tk.Canvas(root, width=width, height=height, bg='black', highlightthickness=0)
    display.pack(fill='both', expand=True)
    item = display.create_image(0, 0, anchor='nw')
    box = [0, 0, width, height]
    active = False

    def update():
        try:
            vm.capture()
            root.title('RM820 ÃƒÂ¢Ã¢â€šÂ¬Ã‚Â¢ Windows Phone 8 ÃƒÂ¢Ã¢â€šÂ¬Ã‚Â¢ ' + ('QCDX' if vm.gpu else 'VGA'))
            with Image.open(vm.frame) as image:
                w, h = display.winfo_width(), display.winfo_height()
                scale = min(w / image.width, h / image.height)
                x, y = max(1, int(image.width * scale)), max(1, int(image.height * scale))
                box[:] = [(w-x)//2, (h-y)//2, x, y]
                display.frame = ImageTk.PhotoImage(image.resize((x, y)))
            display.coords(item, *box[:2])
            display.itemconfig(item, image=display.frame)
            root.after(50 if vm.gpu else 500, update)
        except (RuntimeError, OSError) as exc:
            root.title('RM820 ÃƒÂ¢Ã¢â€šÂ¬Ã‚Â¢ ' + str(exc))
            print(exc, flush=True)

    def pointer(event, down):
        nonlocal active
        x, y, w, h = box
        if down is True:
            active = x <= event.x < x+w and y <= event.y < y+h
        if not active:
            return
        batch = [dict(type='abs', data=dict(axis=axis, value=max(0, min(32767, offset * 32767 // length))))
                 for axis, offset, length in [('x', event.x-x, w), ('y', event.y-y, h)]]
        if down is not None:
            batch.append(dict(type='btn', data=dict(button='left', down=down)))
            active = down
        vm.call('input-send-event', events=batch)

    for event, down in [('ButtonPress-1', True), ('B1-Motion', None), ('ButtonRelease-1', False)]:
        display.bind('<'+event+'>', lambda e, d=down: pointer(e, d))
    nav = tk.Frame(root)
    nav.pack(fill='x')
    for title, key in [('Back', 'esc'), ('Start', 'f2'), ('Search', 'f3')]:
        button = tk.Button(nav, text=title)
        button.pack(side='left', expand=True, fill='x')
        for action, down in [('ButtonPress-1', True), ('ButtonRelease-1', False)]:
            button.bind('<'+action+'>', lambda e, k=key, d=down: vm.call(
                'input-send-event', events=[dict(type='key', data=dict(
                    key=dict(type='qcode', data=k), down=d))]))
    root.after(100, update)
    root.mainloop()


def use_state(args, state, source):
    """Use a separate disk and NVRAM. Never write to the imported image."""
    if not state.exists():
        with tempfile.TemporaryDirectory(dir=state.parent) as tmp:
            folder = Path(tmp)
            shutil.copyfile('firmware/nvram.fd', folder/'nvram.fd')
            subprocess.run(['qemu/qemu-img.exe', 'convert', '-f', 'raw', '-O',
                            'raw', str(source), str(folder/'phone.raw')], check=True)
            folder.rename(state)
    disk = state/'phone.raw'
    flash = state/'nvram.fd'
    if (not disk.is_file() or not flash.is_file() or disk.samefile(source)
            or flash.samefile('firmware/nvram.fd')
            or disk.stat().st_size != source.stat().st_size
            or flash.stat().st_size != Path('firmware/nvram.fd').stat().st_size):
        raise ValueError('Invalid state directory or original image selected')
    args.remove('-snapshot')
    for pos, opt in enumerate(args):
        if opt.startswith('if=sd,'):
            args[pos] = 'if=sd,format=raw,file=' + disk.as_posix().replace(',', ',,')
        if opt.startswith('if=pflash,'):
            args[pos] = 'if=pflash,unit=1,format=raw,file=' + flash.as_posix().replace(',', ',,')


def bridge(vm):
    from PIL import Image
    with socket.socket() as server:
        server.bind(('127.0.0.1', 19382))
        server.listen(1)
        print('Waiting for USB display on adb reverse tcp:19382 tcp:19382', flush=True)
        client, _ = server.accept()
        client.settimeout(30)
        with client, client.makefile('rb') as stream:
            while line := stream.readline(16384):
                for group in events(line):
                    vm.call('input-send-event', events=group)
                vm.capture()
                with Image.open(vm.frame) as frame, io.BytesIO() as output:
                    frame.save(output, format='PNG', compress_level=1)
                    data = output.getvalue()
                client.sendall(struct.pack('>I', len(data)) + data)


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument('bundle', type=Path)
    cli.add_argument('disk', type=Path)
    cli.add_argument('--binary', type=Path)
    cli.add_argument('--usb-tablet', action='store_true')
    cli.add_argument('--state', type=Path, help='Create or reuse a private writable disk and NVRAM directory')
    mode = cli.add_mutually_exclusive_group()
    mode.add_argument('--usb', action='store_true', help='Send the patched host display to Android via adb reverse')
    mode.add_argument('--log', type=Path, help='Headless diagnostics directory')
    opts = cli.parse_args()
    disk = opts.disk.resolve(strict=True)
    exe = (opts.binary or opts.bundle/'fork/win-build/qemu-system-arm.exe').resolve(strict=True)
    log = opts.log.resolve() if opts.log else None
    state = opts.state.resolve() if opts.state else None
    os.chdir(opts.bundle)
    with tempfile.TemporaryDirectory(dir='.') as tmp:
        env = dict(os.environ, TEMP=os.path.abspath(tmp), TMP=os.path.abspath(tmp))
        aml = Path(tmp)/'panel.aml'
        aml.write_bytes(panel(disk, touch=not opts.usb_tablet))
        args = launch(str(exe), disk.as_posix(), aml.as_posix(), not opts.usb_tablet)
        if state:
            use_state(args, state, disk)
        out = log or Path(tmp)
        if log:
            log.mkdir()
            for trace in ('ring_stall', 'draw', 'irq'):
                args += ['-trace', 'enable=qcom_mdp4_probe_' + trace]
        args += ['-serial', 'file:' + (out/'serial.log').as_posix()]
        with (out/'engine.log').open('w') as err, subprocess.Popen(
                args, env=env, stdin=-1, stdout=-1, stderr=err, text=True) as proc:
            try:
                vm = Monitor(proc, out/'screen.ppm')
                if opts.usb:
                    bridge(vm)
                elif log:
                    start = time.monotonic()
                    while not (log/'stop').exists():
                        vm.capture()
                        print(int(time.monotonic()-start), 'QCDX' if vm.gpu else 'VGA', flush=True)
                        time.sleep(5)
                else:
                    viewer(vm)
            finally:
                if proc.poll() is None:
                    try:
                        proc.stdin.write('{"execute":"quit"}\n')
                        proc.stdin.flush()
                        proc.wait(timeout=30)
                    except (OSError, subprocess.TimeoutExpired):
                        proc.terminate()


if __name__ == '__main__':
    main()


