"""Compile the portable package decoder without either OS's include paths."""
import json
from pathlib import Path
import struct
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class CommonPackage(unittest.TestCase):
    def test_device_policy_and_allocation_failure(self):
        with tempfile.TemporaryDirectory() as directory:
            base = Path(directory)
            for target in ("xtensa", "riscv"):
                manifest = json.dumps({"product": "aster", "target_id": target,
                    "id": "test.shared", "name": "Shared", "version": "1.0.0",
                    "abi": {"min": "5.0", "target": "5.0.0"}, "requires": ["display"], "supported_boards": ["test.one", "test.two"],
                    "permissions": ["fs", "sd", "ipc", "ime"], "file_types": ["nes", "264"],
                    "input_method": True,
                    "orientation": "landscape"}).encode()
                wasm = (64 + len(manifest) + 3) & ~3
                image = bytearray(wasm + 8)
                image[:4] = b"ASTP"
                struct.pack_into("<HH", image, 4, 1, 64)
                struct.pack_into("<4I", image, 12, 64, len(manifest), wasm, 8)
                image[64:64+len(manifest)] = manifest
                image[wasm:] = b"\0asm\1\0\0\0"
                (base / (target + ".ast")).write_bytes(image)
            source = base / "test.c"
            source.write_text(r'''
#include "aster_pkg_format.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static int live,oom;static bool supported=true;
static void *allocate(size_t n){if(oom)return NULL;void *p=malloc(n);if(p)live++;return p;}
static void release(void *p){if(p)live--;free(p);}
static bool feature(uint32_t bit){assert(bit == 0);return supported;}
int main(int argc,char **argv){
 assert(argc==3);
 assert(aster_pkg_abi_allowed(0x050000,"5.0","5.0.0"));
 assert(aster_pkg_abi_allowed(0x050001,"5.0.1","5.1"));
 assert(!aster_pkg_abi_allowed(0x050000,"4.7","5.0"));
 assert(!aster_pkg_abi_allowed(0x050000,"5.0","4.7.0"));
 assert(!aster_pkg_abi_allowed(0x050000,"5.0.1","5.1"));
 assert(!aster_pkg_abi_allowed(0x050000,"5.0",""));
 assert(!aster_pkg_abi_allowed(0x050000,"5.0.0x","5.0"));
 assert(!aster_pkg_abi_allowed(0x050000,"5.0","5.256"));
 assert(!aster_pkg_abi_allowed(0x050200,"5.2","5.1"));
 char perms[ASTER_MAX_PERMISSIONS][24];
 assert(aster_pkg_read_permissions("{\"permissions\":[\"fs\",\"sd\",\"kv\",\"appmgr\",\"wifi\",\"net\",\"cli\",\"pcm\",\"mic\",\"camera\"]}",perms)==10);
 assert(!strcmp(perms[9],"camera"));
 assert(aster_pkg_read_permissions("{\"permissions\":[\"fs\",\"sd\",\"kv\",\"appmgr\",\"wifi\",\"net\",\"cli\",\"pcm\",\"mic\",\"camera\",\"ipc\",\"ime\"]}",perms)==12);
 assert(aster_pkg_read_permissions("{\"permissions\":[\"ipc\",\"ipc\"]}",perms)<0);
 assert(aster_pkg_read_permissions("{\"permissions\":[\"ipc\"],\"permissions\":[]}",perms)<0);
 assert(aster_pkg_read_permissions("{\"meta\":{\"permissions\":[\"ime\"]},\"permissions\":[\"ipc\"]}",perms)==1);
 assert(!strcmp(perms[0],"ipc"));
 assert(aster_pkg_read_permissions("{\"nested\":[{\"permissions\":[\"fs\"]}]}",perms)==0);
 aster_pkg_handlers_t handlers;
 assert(!aster_pkg_read_handlers("{\"file_types\":[\"h264\",\"264\"]}",9,&handlers));
 assert(handlers.count==2 && !handlers.input_method && !strcmp(handlers.file_types[1],"264"));
 assert(aster_pkg_read_handlers("{\"file_types\":[\"a\"]}",8,&handlers)<0);
 assert(aster_pkg_read_handlers("{\"file_types\":[\"a\",\"a\"]}",9,&handlers)<0);
 assert(aster_pkg_read_handlers("{\"file_types\":[\".nes\"]}",9,&handlers)<0);
 assert(aster_pkg_read_handlers("{\"file_types\":[\"NES\"]}",9,&handlers)<0);
 assert(aster_pkg_read_handlers("{\"file_types\":[\"abcdefghijklm\"]}",9,&handlers)<0);
 assert(aster_pkg_read_handlers("{\"input_method\":true}",0,&handlers)<0);
 assert(aster_pkg_read_handlers("{\"input_method\":1}",0x800,&handlers)<0);
 assert(!aster_pkg_read_handlers("{\"input_method\":true}",0x800,&handlers) && handlers.input_method);
 assert(!aster_pkg_id_valid("bad..id") && !aster_pkg_id_valid("-bad") && !aster_pkg_id_valid("foo/bar"));
 assert(aster_pkg_id_valid("a.good-1_id"));
 char identity[64];
 assert(aster_pkg_read_id("{\"id\": \"test.App\" }",identity) && !strcmp(identity,"test.App"));
 assert(!aster_pkg_read_id("{\"id\": \"test.App.\"}",identity));
 assert(!aster_pkg_read_id("{\"id\": \"test.\\u0041pp\"}",identity));
 assert(!aster_pkg_read_id("{\"id\": \"test.App\"0}",identity));
 assert(!aster_pkg_read_id("{\"id\":\"a\",\"id\":\"b\"}",identity));
 assert(!aster_pkg_read_id("{\"id\":\"1234567890123456789012345678901234567890123456789012345678901234\"}",identity));
 assert(aster_pkg_read_permissions("{\"permissions\":[\"a\",\"b\",\"c\",\"d\",\"e\",\"f\",\"g\",\"h\",\"i\",\"j\",\"k\"]}",perms)<0);
 assert(aster_pkg_read_permissions("{\"permissions\":1,\"optional\":[\"net\"]}",perms)<0);
 const char *targets[]={"xtensa","riscv"};
 for(int i=0;i<2;i++){
  FILE *f=fopen(argv[i+1],"rb");assert(f);uint8_t image[2048];size_t n=fread(image,1,sizeof(image),f);fclose(f);
  aster_pkg_policy_t p={.target_id=targets[i],.abi_version=0x050000,.alloc=allocate,.release=release};
  aster_manifest_t m;const uint8_t *wasm=NULL;size_t length=0;
  assert(!aster_pkg_decode(&p,image,n,&m,&wasm,&length,NULL,NULL,NULL));
  assert(!strcmp(m.id,"test.shared") && m.orientation==ASTER_ORIENT_LANDSCAPE);
  assert(m.handlers.count==2 && m.handlers.input_method && !strcmp(m.handlers.file_types[0],"nes"));
  assert(m.supported_boards_n==2);
  assert(aster_pkg_board_allowed(m.supported_boards,2,"test.two"));
  assert(!aster_pkg_board_allowed(m.supported_boards,2,"test"));
  assert(aster_pkg_board_allowed(m.supported_boards,0,"unregistered-board"));
  assert(aster_pkg_read_boards("{\"supported_boards\":42}",m.supported_boards)<0);
  assert(!aster_pkg_board_allowed(m.supported_boards,-1,"test.two"));
  assert(length==8 && !memcmp(wasm,"\0asm",4) && live==0);
  p.target_id=targets[1-i];assert(aster_pkg_decode(&p,image,n,&m,0,0,0,0,0)==ASTER_EABI);assert(!live);
  p.target_id=targets[i];p.abi_version=0x040200;assert(aster_pkg_decode(&p,image,n,&m,0,0,0,0,0)==ASTER_EABI);
  p.abi_version=0x050000;supported=false;
  assert(!aster_pkg_decode(&p,image,n,&m,0,0,0,0,0) && !live);
  uint64_t required=aster_pkg_required_mask(m.requires,m.requires_n);
  assert(!strcmp(aster_pkg_missing_requirement(required,feature),"display"));
  supported=true;assert(!aster_pkg_missing_requirement(required,feature));
  assert(!aster_pkg_missing_requirement(0,feature));
  char names[8][24]={"future-cap"};
  assert(aster_pkg_missing_requirement(aster_pkg_required_mask(names,1),feature));
  assert(aster_pkg_read_requires("{\"requires\":[\"a\",\"b\",\"c\",\"d\",\"e\",\"f\",\"g\",\"h\",\"i\"]}",names)<0);
  supported=true;oom=1;assert(aster_pkg_decode(&p,image,n,&m,0,0,0,0,0)==ASTER_ENOMEM);assert(!live);oom=0;
  assert(aster_pkg_decode(&p,image,63,&m,0,0,0,0,0)==ASTER_ECORRUPT);
  assert(aster_pkg_decode(NULL,image,n,&m,0,0,0,0,0)==ASTER_EINVAL);
 }
 assert(!aster_pkg_in_bounds(UINT32_MAX,32,4096,64));
 assert(!aster_pkg_in_bounds(64,SIZE_MAX,4096,64));
 assert(aster_pkg_in_bounds(64,32,96,64));
 return 0;
}
''', encoding="utf-8")
            binary = base / "test"
            subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                "-fsanitize=address,undefined", "-g",
                "-I"+str(ROOT/"common/include"), "-I"+str(ROOT/"common/package"),
                "-I"+str(ROOT/"contract/include"), str(source),
                str(ROOT/"common/package/aster_pkg_decode.c"), "-o", str(binary)],
                check=True, capture_output=True, text=True)
            subprocess.run([str(binary), str(base/"xtensa.ast"), str(base/"riscv.ast")],
                           check=True, capture_output=True, text=True, timeout=10)

    def test_common_has_no_backend_dependencies(self):
        for file in (ROOT/"common").rglob("*"):
            if file.suffix not in (".c", ".h"):
                continue
            source = file.read_text()
            for forbidden in ("<zephyr/", '"zephyr/', "<freertos/", "<esp_", "systems/", "CONFIG_"):
                self.assertNotIn(forbidden, source, str(file))
