"""Run with python tools/wp8_rm820_test.py path/to/rm820.raw."""
from pathlib import Path
import struct
import sys
import unittest

from wp8_panel import panel
from wp8_windows import launch, use_state
import tempfile
from unittest.mock import patch


class RM820(unittest.TestCase):
    def test_ssdt(self):
        for native in (False, True):
            with self.subTest(native=native):
                aml = panel(disk, touch=native)
                self.assertEqual(aml[:4], b'SSDT')
                self.assertEqual(struct.unpack_from('<I', aml, 4)[0], len(aml))
                self.assertEqual(sum(aml) % 256, 0)
                self.assertEqual(b'NOKIA_TOUCH' in aml, native)
                self.assertNotIn(b'PM01', aml)
                self.assertNotIn(b'DSI_PANEL_RESET', aml)
                self.assertEqual(aml.count(b'RESOURCE\0'), 14)
                self.assertIn(b'QCOM2002\0', aml)
                self.assertIn(struct.pack('<II', 0x40300000, 0x400000), aml)
                self.assertNotIn(struct.pack('<II', 0x80400000, 0x400000), aml)

    def test_graphics_power(self):
        aml = panel(disk)
        graphics = aml[aml.index(b'GRAPHICS_F_STATES'):aml.index(b'MDPBLT_F_STATES')]
        self.assertIn(b'GRAPHICS\0\n\x01\0', graphics)
        self.assertIn(b'\x02\rFSTATE_SET\0', graphics)
        self.assertEqual(graphics.count(b'\rFSTATE\0'), 1)
        self.assertIn(b'ALL_ON\0', graphics)
        self.assertNotIn(b'PWR_OFF\0', graphics)
        self.assertNotIn(b'CLK_OFF\0', graphics)
        self.assertIn(b'PWR_OFF\0', aml[aml.index(b'MDPBLT_F_STATES'):])

    def test_android_graphics_options(self):
        source = Path(__file__).resolve().parents[1] / 'app/src/main/java/app/aemu/wp8/Wp8Machine.kt'
        if not source.exists():
            self.skipTest('Android source not in the Windows tools archive')
        kotlin = source.read_text(encoding='utf-8')
        for option in launch('qemu', 'phone.raw', 'panel.aml', True):
            if option.startswith(('qcom-mdp4-probe.', 'qcom-msm8660-input.')) or option in ('shift=0,sleep=off', 'reboot=reset,shutdown=pause'):
                self.assertIn('"' + option + '"', kotlin)

    def test_private_state(self):
        from contextlib import chdir
        with tempfile.TemporaryDirectory() as tmp, chdir(tmp):
            Path('firmware').mkdir()
            Path('firmware/nvram.fd').write_bytes(b'flash')
            src = Path('import.raw')
            src.write_bytes(b'guest')
            state = Path('state')
            def convert(cmd, check):
                self.assertTrue(check)
                Path(cmd[-1]).write_bytes(src.read_bytes())
            with patch('wp8_windows.subprocess.run', side_effect=convert) as run:
                for i in range(2):
                    args = launch('qemu', 'import.raw', 'panel.aml', True)
                    use_state(args, state, src)
                    self.assertNotIn('-snapshot', args)
                    self.assertIn('if=sd,format=raw,file=state/phone.raw', args)
                    self.assertIn('if=pflash,unit=1,format=raw,file=state/nvram.fd', args)
                    if i == 0:
                        (state/'phone.raw').write_bytes(b'saved')
                self.assertEqual(run.call_count, 1)
                self.assertEqual(src.read_bytes(), b'guest')
                self.assertEqual((state/'phone.raw').read_bytes(), b'saved')
                with self.assertRaises(ValueError):
                    use_state(args, state, state/'phone.raw')

    def test_qemu_options(self):
        for native in (False, True):
            with self.subTest(native=native):
                cmd = launch('qemu', disk.as_posix(), 'test.aml', native)
                self.assertEqual('qcom-msm8660-input.invert-y=off' in cmd, native)
                self.assertEqual('qcom-msm8660-input.buttons=on' in cmd, native)
                self.assertIn('-snapshot', cmd)
                self.assertIn('reboot=reset,shutdown=pause', cmd)
                self.assertEqual(cmd[cmd.index('-icount') + 1], 'shift=0,sleep=off')
                self.assertIn('tcg,thread=single', cmd)
                self.assertIn('qcom-mdp4-probe.boot-width=768', cmd)
                self.assertIn('qcom-mdp4-probe.boot-height=1280', cmd)
                self.assertEqual('winrt-qcom-synaptics-touch=on' in cmd[cmd.index('-M')+1], native)
                self.assertEqual(any(x.startswith('usb-tablet,') for x in cmd), not native)


if __name__ == '__main__':
    disk = Path(sys.argv.pop(1))
    unittest.main()
