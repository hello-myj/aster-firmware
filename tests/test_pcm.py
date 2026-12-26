"""Live PCM ring, resampling and player lifecycle against a deterministic TX port."""
import pathlib
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]


class LivePcm(unittest.TestCase):
    def test_backend(self):
        with tempfile.TemporaryDirectory() as temp:
            exe = pathlib.Path(temp) / 'pcm'
            # Exercise the real cue admission and mixer, mocking only hardware
            # writes and scheduling calls at deterministic lock boundaries.
            audio = (ROOT / 'platform/esp32s3/audio.c').read_text()
            sections = [
                ('static int i2s_kick(', 'static int i2s_recover('),
                ('int aster_plat_audio_ui_play(', 'void aster_plat_audio_ui_stop('),
                ('int aster_plat_audio_effect_play_ex(', 'int aster_plat_audio_effect_unload('),
            ]
            (exe.parent / 'pcm_mixer.inc').write_text(''.join(
                audio[audio.index(start):audio.index(end)] for start, end in sections
            ))
            includes = ['common/audio', 'common/include', 'common/port',
                        'contract/include', 'platform/esp32s3']
            subprocess.run([
                'cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-g',
                '-fsanitize=address,undefined', '-fno-omit-frame-pointer', '-no-pie',
                '-I' + temp, *['-I' + str(ROOT / path) for path in includes],
                str(ROOT / 'tests/test_pcm_host.c'),
                str(ROOT / 'platform/esp32s3/audio_effect_engine.c'), '-o', str(exe),
            ], check=True)
            subprocess.run([exe], check=True, timeout=10)
