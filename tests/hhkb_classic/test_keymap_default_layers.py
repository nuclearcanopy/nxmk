"""Derived default layers must reproduce the stored pair exactly.

keyboards/hhkb_pro/config.h stores layers 0 and 1 and derives the defaults for
layers 2 and 3 in keymap_default_key(): same keys, with the Fn key
retargeted from MO(HHKB) to MO(HHKB_2) so the second pair is
self-contained. This compiles the real config.h and checks every key of
every layer against that contract, including that the retarget actually
fires and touches nothing else.
"""
from pathlib import Path
import subprocess
import tempfile
import unittest
from .hhkb_helpers import ROOT


PROBE = r'''
#include <assert.h>
#include <stdio.h>

int main(void) {
    /* Four logical layers stay advertised to the Vial client. */
    assert(keymap_layers == 4);

    unsigned retargeted = 0, checked = 0;
    for (size_t l = 0; l < 4; ++l) {
        for (size_t k = 0; k < NUM_KEYS; ++k) {
            uint32_t stored = keymap[l & 1][k];
            uint32_t want = stored;
            if (l >= 2 && stored == MO(HHKB)) {
                want = MO(HHKB_2);
                ++retargeted;
            }
            uint32_t got = keymap_default_key(l, k);
            if (got != want) {
                printf("layer %zu key %zu: got 0x%08lx want 0x%08lx\n",
                       l, k, (unsigned long)got, (unsigned long)want);
                return 1;
            }
            /* Layers 0 and 1 must be byte-identical to what is stored. */
            if (l < 2) assert(got == keymap[l][k]);
            ++checked;
        }
    }

    /* The retarget has to be exercised, otherwise layers 2 and 3 would be
     * plain copies and MO(HHKB) would send the user back to the first pair. */
    assert(retargeted > 0);

    /* Nothing outside the Fn positions may differ between the pairs. */
    unsigned diffs = 0;
    for (size_t k = 0; k < NUM_KEYS; ++k) {
        if (keymap_default_key(2, k) != keymap_default_key(0, k)) ++diffs;
        if (keymap_default_key(3, k) != keymap_default_key(1, k)) ++diffs;
    }
    assert(diffs == retargeted);

    printf("%u default keys matched, %u Fn keys retargeted\n", checked, retargeted);
    return 0;
}
'''

UNIT = ('#include <stddef.h>\n#include <stdint.h>\n'
        '#define DEFINE_KEYMAP 1\n#include "config.h"\n')


class KeymapDefaultLayersTest(unittest.TestCase):
    def test_ansi_defaults(self):
        with tempfile.TemporaryDirectory() as tmp:
            tmp = Path(tmp)
            # One translation unit: config.h brings keys.h, the layer enum,
            # the stored keymap and keymap_default_key into scope.
            (tmp / 'probe.c').write_text(UNIT + PROBE + '\n')
            flags = ['clang', '-std=c11', '-Wall', '-Wextra', '-Werror',
                     '-Wno-unused-function', '-fsanitize=address,undefined',
                     '-DNUM_KEYS=60', '-DDEFINE_KEYMAP=1',
                     '-I', str(ROOT / 'keyboards/hhkb_pro'),
                     '-I', str(ROOT / 'keyboards/hhkb_pro/modules/stm32'),
                     '-I', str(ROOT / 'dmk_core/include'),
                     '-I', str(ROOT / 'tests/mocks'),
                     '-I', str(ROOT / 'dmk_core/config')]
            exe = tmp / 'probe'
            subprocess.run(flags + [str(tmp / 'probe.c'), '-o', str(exe)],
                           check=True)
            out = subprocess.run([str(exe)], check=True, capture_output=True, text=True)
            self.assertIn('default keys matched', out.stdout)
            self.assertIn('Fn keys retargeted', out.stdout)


if __name__ == '__main__':
    unittest.main()
