"""The game's time step arithmetic (eboot 0x65ccc0) and SOTC_STEP_TOLERANCE (sotc_modes.py)."""
from pathlib import Path
from paths import ROOT
import contextlib
import io
import os
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(ROOT / 'scripts'))
import sotc_modes  # noqa: E402

CVAR = 'gameDeltaTimeCorrectionTolorance'
TARGET_30, TARGET_60 = 1 / 29.97, 1 / 59.94


def steps(target, tolerance, fps, frames=6000):
    """The steps the game takes at a steady frame rate, as 0x65ccc0 computes them."""
    grain, rest, out = target * tolerance, 0.0, []
    for _ in range(frames):
        rest += 1 / fps - target
        step = target
        while rest >= grain:
            rest -= grain
            step += grain
        while rest <= -grain:
            rest += grain
            step -= grain
        out.append(step)
    return out


def zeros(*args):
    out = steps(*args)
    return sum(s < 1e-6 for s in out) / len(out)


class TimeStep(unittest.TestCase):
    def test_the_games_grain_gives_steps_of_zero(self):
        self.assertAlmostEqual(zeros(TARGET_30, 0.5, 69.2), 0.134, delta=0.005)  # as measured
        self.assertEqual(zeros(TARGET_60, 0.5, 69.2), 0)  # fps60game
        self.assertGreater(zeros(TARGET_60, 0.5, 144), 0.1)

    def test_a_quarter_has_none(self):
        for target, rates in ((TARGET_30, (30, 60, 69.2, 90, 110)), (TARGET_60, (30, 60, 69.2, 120, 144, 200))):
            for fps in rates:
                self.assertEqual(zeros(target, 0.25, fps), 0, (target, fps))

    def test_the_speed_is_the_real_times(self):
        for tolerance in (0.5, 0.25):
            for fps in (30, 60, 69.2, 100):
                self.assertAlmostEqual(sum(steps(TARGET_30, tolerance, fps)) / (6000 / fps), 1, delta=0.001)

    def test_switch(self):
        self.assertEqual(sotc_modes.step_cvar(''), CVAR + '=0.25')
        self.assertEqual(sotc_modes.step_cvar('0.1'), CVAR + '=0.1')
        self.assertIsNone(sotc_modes.step_cvar('0.5'))
        for bad in ('0', '-1', '1', 'nan', 'x'):
            with self.assertRaises(SystemExit):
                sotc_modes.step_cvar(bad)


class CommandLine(unittest.TestCase):
    """What sotc_modes.py writes for the game; sotc.py runs it at every start, on Windows and Linux."""

    def files(self, cvars='', modes='af16', env=None, supported=True, render=''):
        clean = {k: v for k, v in os.environ.items() if not k.startswith('SOTC_')}
        with tempfile.TemporaryDirectory() as tmp:
            (Path(tmp) / 'eboot.bin').write_bytes(b'')
            argv = ['sotc_modes.py', tmp, '--out', tmp, '--modes', modes, '--cvars', cvars, '--render', render]
            with patch.object(sotc_modes, 'parse_self', lambda data: (None, None, None, None, None)), \
                    patch.object(sotc_modes, 'is_supported', lambda elf, ph: supported), \
                    patch.object(sotc_modes, 'image_bytes', lambda *a: sotc_modes.POOL_FIX[1]), \
                    patch.object(sotc_modes, 'render_table', lambda *a: b''), \
                    patch.object(sys, 'argv', argv), patch.dict(os.environ, {**clean, **(env or {})}, clear=True), \
                    contextlib.redirect_stdout(io.StringIO()):
                sotc_modes.main()
            return [(Path(tmp) / name).read_bytes()[16:].decode() if (Path(tmp) / name).is_file() else None
                    for name in ('cmdline.bin', 'cmdline-large.bin')]

    def test_on_by_default(self):
        for modes in ('', 'af16', 'af16,fps60game,grassbuf'):
            self.assertIn(f'+{CVAR}=0.25', self.files(modes=modes)[0].split(), modes)

    def test_large_window(self):
        for text in self.files(render='window'):
            self.assertIn(f'+{CVAR}=0.25', text.split())

    def test_old_behaviour(self):
        self.assertNotIn(CVAR, self.files(env={'SOTC_STEP_TOLERANCE': '0.5'})[0])

    def test_the_players_cvar_wins(self):
        for item in (CVAR + '=0.4', f'+{CVAR}=0.4', CVAR.lower() + '=0.4', CVAR + '(0.4)'):
            text = self.files(cvars='skipSplash=1 ' + item, env={'SOTC_STEP_TOLERANCE': '0.1'})[0]
            self.assertEqual(text.lower().count(CVAR.lower()), 1, text)
            self.assertIn('+' + item.lstrip('+'), text.split())

    def test_other_dumps_untouched(self):
        self.assertEqual(self.files(supported=False, cvars='skipSplash=1'), [None, None])


if __name__ == '__main__':
    unittest.main()
