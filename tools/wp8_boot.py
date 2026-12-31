"""Boot a raw WP8 disk using an extracted RX100 Windows bundle."""
import argparse
import json
import os
from pathlib import Path
import socket
import struct
import subprocess
import tempfile
import time


def arguments(panel, disk, size):
    machine = ('virt,winrt=on,highmem=off,gic-version=2,spcr=off,winrt-sp804=off,'
               'winrt-qcom-timer=on,winrt-qfprom-probe=on,winrt-sdhci-dma=off,'
               'winrt-qcdx-probe=on,winrt-qcdx-ssdt=' + panel)
    return ['qemu/qemu-system-arm.exe', '-L', 'qemu/share/qemu', '-M', machine,
            '-cpu', 'cortex-a15', '-accel', 'tcg,thread=single', '-smp', '1', '-m', '1G',
            '-bios', 'firmware/QEMU_EFI-qcdx.fd',
            '-drive', 'if=pflash,unit=1,format=raw,file=firmware/nvram.fd',
            '-rtc', 'base=2012-11-01T12:00:00,clock=vm',
            '-drive', 'if=sd,format=raw,file=' + disk.replace(',', ',,'),
            '-device', 'VGA,xres=%d,yres=%d,width-mm=60,height-mm=100' % size,
            '-global', 'qcom-mdp4-probe.upload-endian-workaround=on',
            '-global', 'qcom-mdp4-probe.boot-lcdc=on',
            '-device', 'usb-kbd,id=kbd,port=1,msos-desc=off,windows-phone=on',
            '-device', 'usb-tablet,id=pointer,port=2,msos-desc=off',
            '-object', 'rng-builtin,id=host-rng', '-device', 'virtio-rng-device,rng=host-rng',
            '-nic', 'none', '-action', 'reboot=shutdown,shutdown=pause', '-snapshot']


def events(line):
    # No arbitrary QMP commands or device selection over the display socket.
    batch = json.loads(line)
    if type(batch) is not list or len(batch) > 32:
        raise ValueError('Bad batch')
    for group in batch:
        if type(group) is not list or not 1 <= len(group) <= 3:
            raise ValueError('Bad contact')
        for e in group:
            kind, data = e['type'], e['data']
            if kind == 'abs' and data['axis'] in ('x', 'y') and type(data['value']) is int and 0 <= data['value'] <= 32767:
                continue
            if type(data.get('down')) is bool:
                if kind == 'btn' and data['button'] == 'left':
                    continue
                if kind == 'key' and data['key']['type'] == 'qcode' and data['key']['data'] in ('esc', 'f2', 'f3'):
                    continue
            raise ValueError('Unexpected input')
        yield group


def serve(proc, client, frame):
    def command(name, **args):
        proc.stdin.write(json.dumps(dict(execute=name, arguments=args)) + '\n')
        proc.stdin.flush()
        for line in proc.stdout:
            response = json.loads(line)
            if 'event' not in response:
                return response
        raise RuntimeError('QEMU stopped')

    if 'QMP' not in json.loads(proc.stdout.readline()):
        raise RuntimeError('No QMP greeting')
    command('qmp_capabilities')
    gpu = False
    retry = 0
    client.settimeout(30)
    with client.makefile('rb') as stream:
        while line := stream.readline(16384):
            for group in events(line):
                reply = command('input-send-event', events=group)
                if 'error' in reply:
                    print(reply, flush=True)
            if gpu or time.monotonic() > retry:
                gpu = 'return' in command('screendump', filename=frame, format='png', device='qcdx')
                retry = time.monotonic() + 1
            if not gpu:
                reply = command('screendump', filename=frame, format='png')
                if 'error' in reply:
                    raise RuntimeError(reply)
            data = Path(frame).read_bytes()
            client.sendall(struct.pack('>I', len(data)) + data)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('bundle', type=Path)
    parser.add_argument('disk', type=Path)
    parser.add_argument('--panel', type=Path)
    parser.add_argument('--usb', action='store_true', help='Android display via adb reverse')
    parser.add_argument('--wvga', action='store_true', help='Use RX100 VGA dimensions')
    options = parser.parse_args()
    disk = options.disk.resolve(strict=True).as_posix()
    panel = options.panel.resolve(strict=True).as_posix() if options.panel else 'firmware/qcdx-native.aml'
    os.chdir(options.bundle)
    args = arguments(panel, disk, (480, 800) if options.wvga else (768, 1280))
    with tempfile.TemporaryDirectory(dir='.') as tmp:
        env = dict(os.environ, TEMP=os.path.abspath(tmp), TMP=os.path.abspath(tmp))
        args += ['-serial', 'file:' + tmp + '/serial.log']
        if not options.usb:
            env.update(GTK_EXE_PREFIX=os.path.abspath('qemu'), GTK_DATA_PREFIX=os.path.abspath('qemu'),
                       GSETTINGS_SCHEMA_DIR=os.path.abspath('qemu/share/glib-2.0/schemas'),
                       XDG_DATA_DIRS=os.path.abspath('qemu/share'))
            subprocess.run(args + ['-display', 'gtk,show-cursor=on'], env=env, check=True)
            return
        with socket.socket() as server:
            server.bind(('127.0.0.1', 19382))
            server.listen(1)
            print('Waiting for AEmulator Plus on adb reverse tcp:19382 tcp:19382', flush=True)
            client, _ = server.accept()
            with client, subprocess.Popen(args + ['-display', 'none', '-qmp', 'stdio'],
                                          stdin=-1, stdout=-1, text=True, env=env) as proc:
                try:
                    serve(proc, client, tmp + '/screen.png')
                finally:
                    proc.terminate()


if __name__ == '__main__':
    main()

