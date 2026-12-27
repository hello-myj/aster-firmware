import json, sys, tempfile, unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
from check_target import check


class TargetIdentity(unittest.TestCase):
    def test_release_version_is_explicit_and_cleared_on_the_next_build(self):
        from unittest.mock import patch
        import firmware

        with tempfile.TemporaryDirectory() as directory:
            args = ["firmware.py", "build", "--config", str(ROOT / "config/default.conf"),
                    "--build-dir", directory]
            with patch.object(firmware, "load_kconfig"), patch("check_target.check"), \
                    patch.object(firmware.subprocess, "call", return_value=0) as build:
                for version, extra in [("5.0.0", ["--release-version", "5.0.0"]), ("", [])]:
                    with patch.object(sys, "argv", args + extra):
                        self.assertEqual(firmware.main(), 0)
                    self.assertIn("-DASTER_RELEASE_VERSION=" + version, build.call_args.args[0])
                with patch.object(sys, "argv", args + ["--release-version", "5.0.0-dev"]), \
                        patch("sys.stderr"), self.assertRaises(SystemExit):
                    firmware.main()
                self.assertEqual(build.call_count, 2)

    def test_idf_same_cpu_distinct_boards_and_configuration(self):
        with tempfile.TemporaryDirectory() as directory:
            build = Path(directory)
            (build / "config").mkdir()
            settings = build / "config/sdkconfig.json"
            flags = ["cc", '-DCONFIG_ASTER_TARGET_ID="riscv"', "-DASTER_REQUIRE_AOT=1",
                     "-DCONFIG_ASTER_AOT_TARGET_ID=2", "-DCONFIG_ASTER_HTTP=1"]
            commands = build / "compile_commands.json"
            def compile_flags(args):
                commands.write_text(json.dumps([{"file": "src/aster_runtime/runtime.c",
                                                 "arguments": args}]))
            compile_flags(flags)
            for name in ("osptek-p4", "fakepod-s31"):
                target = json.loads((ROOT / "hardware" / (name + ".json")).read_bytes())["public"]
                config = dict(ASTER_BOARD_ID=target["board_id"], IDF_TARGET=target["soc"],
                              IDF_TARGET_ARCH="riscv", WAMR_ENABLE_AOT=True,
                              ASTER_DISPLAY_WIDTH=target["display"]["width"],
                              ASTER_DISPLAY_HEIGHT=target["display"]["height"])
                settings.write_text(json.dumps(config))
                check(name, build)
                self.assertFalse(target["display"]["runtime_switch"])
                for key, value in (("ASTER_BOARD_ID", "other"), ("IDF_TARGET", "other"),
                                   ("ASTER_DISPLAY_WIDTH", 1), ("ASTER_DISPLAY_HEIGHT", 0),
                                   ("IDF_TARGET_ARCH", "xtensa"), ("WAMR_ENABLE_AOT", False)):
                    settings.write_text(json.dumps({**config, key: value}))
                    with self.subTest(name=name, field=key), self.assertRaises(ValueError):
                        check(name, build)
                settings.write_text(json.dumps(config))
                compile_flags(flags[:2])
                with self.assertRaisesRegex(ValueError, "AOT"):
                    check(name, build)
                compile_flags(flags)

    def test_same_cpu_wrong_hardware_choice_is_rejected(self):
        with tempfile.TemporaryDirectory() as d:
            root = Path(d)
            (root / 'zephyr').mkdir()
            p = root / 'zephyr/.config'
            common = 'CONFIG_ASTER_TARGET_ID="xtensa"\nCONFIG_ASTER_CPU_ARCH_XTENSA=y\nCONFIG_ASTER_AOT_TARGET_ID=1\n'
            p.write_text(common + 'CONFIG_ASTER_HW_WAVESHARE_35B=y\n')
            with self.assertRaisesRegex(ValueError, 'hardware identity drift'):
                check('lckfb-s3', root)
            p.write_text(common + 'CONFIG_ASTER_HW_LCKFB_S3=y\n')
            check('lckfb-s3', root)
            with self.assertRaisesRegex(ValueError, 'hardware identity drift'):
                check('waveshare-35b', root)

    def test_build_root_cannot_silently_override_selected_profile(self):
        from firmware import check_build_fragments

        with tempfile.TemporaryDirectory() as d:
            build = Path(d)
            selected = build / 'explicit.conf'
            selected.write_text('CONFIG_ASTER_HW_LCKFB_S3=y\n')
            (build / 'aster-services.conf').write_text('')
            check_build_fragments(build, selected)
            (build / 'leftover-waveshare.conf').write_text('CONFIG_ASTER_HW_WAVESHARE_35B=y\n')
            with self.assertRaisesRegex(ValueError, 'auto-merges'):
                check_build_fragments(build, selected)
