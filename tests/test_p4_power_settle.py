"""Exercise the P4C5 bootloader CMake overlay without an SDK or a device."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

BOARD = Path(__file__).resolve().parents[1] / "boards/osptek_p4/idf"
COMPONENT = Path("bootloader_components/aster_power_settle/CMakeLists.txt")
FEEDBACK = "CLEAR_PERI_REG_MASK(PMU_DCM_CTRL_REG, PMU_DCDC_FB_RES_FORCE_PD);"
SOURCE = """void rtc_clk_init(void) {
    esp_rom_delay_us(1000);
#if CONFIG_ESP32P4_REV_MIN_FULL >= 300
    if (ESP_CHIP_REV_ABOVE(chip_version, 301)) {
        REG_SET_FIELD(LP_SYSTEM_REG_SYS_CTRL_REG, LP_SYSTEM_REG_LP_FIB_SEL, 0xEF);// hardware mux
        CLEAR_PERI_REG_MASK(PMU_DCM_CTRL_REG, PMU_DCDC_FB_RES_FORCE_PD);
        esp_rom_delay_us(10);
    }
#endif
    pmu_ll_hp_set_regulator_xpd(&PMU, PMU_MODE_HP_ACTIVE, false);
}
"""

# Like IDF 6.0, enumerate the board's bootloader components at configure time
# without CONFIGURE_DEPENDS. An existing child must be told to configure again.
CHILD = r'''
cmake_minimum_required(VERSION 3.20)
project(bootloader NONE)
set(init "${CMAKE_CURRENT_SOURCE_DIR}/port/esp32p4/rtc_clk_init.c")
add_custom_target(hw SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/before.c" "${init}"
                             "${CMAKE_CURRENT_SOURCE_DIR}/after.c")
function(idf_component_register)
endfunction()
function(idf_component_get_property out component key)
    if(NOT component STREQUAL "esp_hw_support")
        message(FATAL_ERROR "unexpected component")
    endif()
    if(key STREQUAL "COMPONENT_LIB")
        set(${out} hw PARENT_SCOPE)
    elseif(key STREQUAL "COMPONENT_DIR")
        set(${out} "${CMAKE_CURRENT_FUNCTION_LIST_DIR}" PARENT_SCOPE)
    else()
        message(FATAL_ERROR "unexpected property")
    endif()
endfunction()
file(GLOB components "${board}/bootloader_components/*")
foreach(dir IN LISTS components)
    if(IS_DIRECTORY "${dir}")
        add_subdirectory("${dir}" component)
    endif()
endforeach()
get_target_property(sources hw SOURCES)
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/sources.txt" "${sources}")
'''

# The real board file passes its IDF properties before project(). The fixture
# only needs the bootloader ExternalProject and stops before application setup.
PARENT = r'''
function(idf_build_set_property property value)
    if(property STREQUAL "BOOTLOADER_EXTRA_COMPONENT_DIRS" AND ARGV2 STREQUAL "APPEND")
        set_property(GLOBAL APPEND PROPERTY bootloader_dirs "${value}")
    endif()
endfunction()
macro(project name)
    _project(${name} NONE)
    include(ExternalProject)
    get_property(dirs GLOBAL PROPERTY bootloader_dirs)
    list(APPEND dirs "${CMAKE_SOURCE_DIR}/../child")
    string(REPLACE ";" "|" dirs "${dirs}")
    ExternalProject_Add(bootloader
        SOURCE_DIR "${CMAKE_SOURCE_DIR}/../child" BINARY_DIR "${CMAKE_BINARY_DIR}/bootloader"
        LIST_SEPARATOR |
        CMAKE_ARGS -Dboard=${CMAKE_SOURCE_DIR} -DEXTRA_COMPONENT_DIRS=${dirs}
                   -DBOOTLOADER_BUILD=1 -DCONFIG_IDF_TARGET_ESP32P4=1
                   -DCONFIG_ESP32P4_REV_MIN_FULL=300
        INSTALL_COMMAND "" BUILD_ALWAYS 1)
    return()
endmacro()
'''


@unittest.skipUnless(shutil.which("cmake"), "CMake required")
class PowerSettle(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.board = self.root / "board"
        self.child = self.root / "child"
        self.out = self.root / "out"
        self.source = self.child / "port/esp32p4/rtc_clk_init.c"
        self.source.parent.mkdir(parents=True)
        self.source.write_text(SOURCE)
        (self.child / "before.c").touch()
        (self.child / "after.c").touch()
        (self.child / "CMakeLists.txt").write_text(CHILD)
        (self.board / COMPONENT).parent.mkdir(parents=True)
        shutil.copyfile(BOARD / COMPONENT, self.board / COMPONENT)

    def cmake(self, *args, success=True):
        proc = subprocess.run(["cmake", *map(str, args)], cwd=self.root, text=True,
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                              env=dict(os.environ, IDF_PATH=str(self.root)))
        self.assertEqual(proc.returncode == 0, success, proc.stdout)
        return proc.stdout

    def configure(self, *options, success=True):
        return self.cmake("-S", self.child, "-B", self.out, "-Dboard=" + self.board.as_posix(),
                          "-DBOOTLOADER_BUILD=1", "-DCONFIG_IDF_TARGET_ESP32P4=1",
                          "-DCONFIG_ESP32P4_REV_MIN_FULL=300", *options, success=success)

    def selected(self, build):
        first, selected, last = map(Path, (build / "sources.txt").read_text().split(";"))
        self.assertEqual(first, self.child / "before.c")
        self.assertEqual(last, self.child / "after.c")
        return selected

    def test_changes_only_the_one_delay_and_preserves_source_order(self):
        original = SOURCE + "void other(void) { esp_rom_delay_us(10); }\n"
        self.source.write_text(original)
        self.configure()
        selected = self.selected(self.out)
        self.assertEqual(selected, self.out / "component/rtc_clk_init.c")
        self.assertEqual(selected.read_text(), original.replace("delay_us(10)", "delay_us(30)", 1))
        self.assertEqual(self.source.read_text(), original)

    def test_untouched_for_application_other_targets_and_older_silicon(self):
        self.source.write_text("/* deliberately unrelated source */\n")
        for option in ("-DBOOTLOADER_BUILD=0", "-DCONFIG_IDF_TARGET_ESP32P4=0",
                       "-DCONFIG_ESP32P4_REV_MIN_FULL=100", "-DCONFIG_ESP32P4_SELECTS_REV_LESS_V3=1"):
            with self.subTest(option=option):
                self.configure(option)
                self.assertEqual(self.selected(self.out), self.source)

    def test_upstream_fix_uses_original(self):
        for delay in (30, 100):
            with self.subTest(delay=delay):
                self.source.write_text(SOURCE.replace("delay_us(10)", f"delay_us({delay})"))
                self.configure()
                self.assertEqual(self.selected(self.out), self.source)

    def test_rejects_a_changed_build_source_list(self):
        manifest = self.child / "CMakeLists.txt"
        manifest.write_text(CHILD.replace(' "${init}"', ""))
        self.assertIn("no longer builds", self.configure(success=False))

    def test_rejects_unreviewed_sequences(self):
        for old, new in ((FEEDBACK, ""), (FEEDBACK, FEEDBACK + FEEDBACK),
                         ("chip_version, 301", "chip_version, 302"),
                         ("delay_us(10)", "delay_us(20)"), ("delay_us(10)", "delay_us(010)"),
                         ("delay_us(10)", "delay_us(other)"), ("0xEF);", "0xEF); extra();"),
                         ("HP_ACTIVE, false", "HP_ACTIVE, true")):
            with self.subTest(change=new):
                self.source.write_text(SOURCE.replace(old, new))
                log = self.configure(success=False)
                self.assertNotIn("file failed to open", log)
                self.assertIn("P4C5:", log)

    @unittest.skipUnless(shutil.which("ninja"), "Ninja required for incremental test")
    def test_same_build_directory_across_board_revisions(self):
        fake = self.root / "tools/cmake/project.cmake"
        fake.parent.mkdir(parents=True)
        fake.write_text(PARENT)
        current = (BOARD / "CMakeLists.txt").read_text()
        old = ("cmake_minimum_required(VERSION 3.20)\n"
               "include($ENV{IDF_PATH}/tools/cmake/project.cmake)\n"
               "project(aster_osptek_p4_bringup)\n")
        target = self.board / "CMakeLists.txt"
        component = (self.board / COMPONENT).parent
        parked = self.root / "parked"
        for active in (False, True, False, True):
            with self.subTest(active=active):
                if active:
                    parked.rename(component)
                else:
                    component.rename(parked)
                target.write_text(current if active else old)
                if not self.out.exists():
                    self.cmake("-S", self.board, "-B", self.out, "-G", "Ninja")
                self.cmake("--build", self.out, "--target", "bootloader")
                chosen = self.selected(self.out / "bootloader")
                self.assertEqual(chosen == self.source, not active)
                self.assertEqual(chosen.read_text(), SOURCE.replace("delay_us(10)", "delay_us(30)")
                                 if active else SOURCE)
        self.source.write_text(SOURCE.replace("delay_us(10)", "delay_us(50)"))
        self.cmake("--build", self.out, "--target", "bootloader")
        self.assertEqual(self.selected(self.out / "bootloader"), self.source)


if __name__ == "__main__":
    unittest.main()
