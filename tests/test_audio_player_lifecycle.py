"""Exercise the player exit/reopen paths with the real IDF nonblocking join."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
COMPONENTS = ROOT / "systems/espidf/components"


def section(source, start, end):
    pos = source.index(start)
    return source[pos:source.index(end, pos)]


class AudioPlayerLifecycle(unittest.TestCase):
    def test_idle_hook_only_when_audio_is_linked(self):
        apps = (COMPONENTS / "aster_apps/apps.c").read_text(encoding="utf-8")
        header = section(apps, "#if CONFIG_ASTER_AUDIO", '#include "aster_app_mgr.h"')
        idle = section(apps, "aster_power_poll();", "if (xQueueReceive(")
        source = header + """
static unsigned calls;
static void aster_power_poll(void) {}
int main(void) {
""" + idle + """
    return calls != EXPECT;
}
#if EXPECT
void aster_idf_audio_reap(void) { ++calls; }
#endif
"""
        with tempfile.TemporaryDirectory() as directory:
            exe = Path(directory) / "idle"
            for flags, expected in (([], 0), (["-DCONFIG_ASTER_AUDIO=0"], 0),
                                    (["-DCONFIG_ASTER_AUDIO=1", "-DASTER_IDF_HOST_TEST"], 0),
                                    (["-DCONFIG_ASTER_AUDIO=1"], 1)):
                with self.subTest(flags=flags):
                    subprocess.run([
                        "cc", "-std=c11", "-Wall", "-Wextra", "-Werror", *flags,
                        f"-DEXPECT={expected}", "-I", COMPONENTS / "aster_audio",
                        "-x", "c", "-", "-o", exe,
                    ], input=source, text=True, check=True)
                    subprocess.run([exe], check=True, timeout=5)

    def test_worker_lifetime(self):
        audio = (ROOT / "platform/esp32s3/audio.c").read_text(encoding="utf-8")
        kernel = (COMPONENTS / "aster_render/compat/zephyr/kernel.h").read_text(encoding="utf-8")
        with tempfile.TemporaryDirectory() as directory:
            out = Path(directory)
            (out / "state.inc").write_text(
                section(audio, "#define AUDIO_STACK ", "\n") + "\n" +
                section(audio, "static struct k_thread play_thread;", "static struct fs_file_t sess_file;")
            )
            (out / "join.inc").write_text(
                section(kernel, "static inline int k_thread_join(", "struct k_mem_slab {")
            )
            # The real loop arbitrates an exit against a newly posted token.
            # One fake work item replaces the I2S and decoder body only.
            (out / "lifecycle.inc").write_text(
                section(audio, "static void player_loop(", "k_mutex_lock(&sess_mu, K_FOREVER)") +
                "++work;\n    }\n}\n" +
                section(audio, "static int reap_player_locked(", '#ifdef CONFIG_ASTER_BOARD_OSPTEK_P4')
            )
            for port in ("idf", "zephyr"):
                with self.subTest(port=port):
                    exe = out / port
                    flags = ["-DASTER_SYSTEM_ESP_IDF=1"] if port == "idf" else []
                    subprocess.run([
                        "cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-pthread",
                        "-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-no-pie",
                        "-I", out, "-I", COMPONENTS / "aster_audio", *flags,
                        ROOT / "tests/audio_player_lifecycle_host.c", "-o", exe,
                    ], check=True)
                    subprocess.run([exe], check=True, timeout=10)


if __name__ == "__main__":
    unittest.main()
