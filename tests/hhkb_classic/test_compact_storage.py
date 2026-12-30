"""Execute production compact storage against byte-addressed EEPROM and power cuts."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]

class CompactStorageTest(unittest.TestCase):
    def test_ansi_transactions(self):
        with tempfile.TemporaryDirectory() as temp:
            exe = str(Path(temp) / 'storage')
            command = ['clang', '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror',
                       '-Wno-unused-function', '-Wno-unused-variable',
                       '-fsanitize=address,undefined', '-fno-omit-frame-pointer']
            for include in ['tests/hhkb_classic/mocks', 'keyboards/hhkb_pro',
                            'keyboards/hhkb_pro/modules/stm32', 'keyboards/hhkb_pro/modules/ec',
                            'keyboards/hhkb_pro/modules/via_settings', 'modules/analog/rapid_trigger', 'modules/analog/calibration',
                            'modules/analog/deep_repeat', 'modules/common/socd', 'modules/common/key_overrides', 'dmk_core/features', 'dmk_core/include']:
                command += ['-I', str(ROOT / include)]
            for mask, overrides in ((0, 0), (1, 0), (0, 1), (1, 1)):
                subprocess.run(command + [f'-DHHKB_RT_KEYMASK={mask}', f'-DHHKB_KEY_OVERRIDES={overrides}', str(ROOT/'tests/hhkb_classic/test_compact_storage.c'), '-o', exe], check=True)
                subprocess.run([exe], check=True)
            # Private same-board backup stays outside Git; validate it locally
            # when available without making CI depend on proprietary data.
            backup = ROOT / 'keyboards/hhkb_pro/binaries/backups/hhkb-eeprom.bin'
            if backup.exists():
                subprocess.run([exe, str(backup)], check=True)
