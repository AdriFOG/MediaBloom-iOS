#!/usr/bin/env python3
"""Verify the exact original and LC clone UUID policy used by Inspector 2.1."""
from pathlib import Path
import re, subprocess, tempfile
src=(Path(__file__).resolve().parents[1]/"audio/MediaBloomInspector2.inc").read_text()
match=re.search(r"static BOOL MBI2AllowedUUID\(const uint8_t \*actual\) \{.*?\n\}",src,re.S)
assert match
c = '#include <stdint.h>\n#include <string.h>\n#include <assert.h>\ntypedef int BOOL;\n#define NO 0\n' + match.group() + r'''
int main(void) {
    uint8_t u[16]={0xe6,0xa0,0x2a,0xc3,0x68,0x48,0x37,0x98,0x93,0x54,0x25,0x9c,0xb0,0xf3,0x81,0xe9};
    assert(MBI2AllowedUUID(u));
    u[0]++; assert(MBI2AllowedUUID(u));
    u[0]++; assert(!MBI2AllowedUUID(u));
    u[0]--; u[15]^=1; assert(!MBI2AllowedUUID(u));
    assert(!MBI2AllowedUUID(0));
}
'''
with tempfile.TemporaryDirectory() as temp:
    f=Path(temp)/"test.c"; f.write_text(c)
    exe=Path(temp)/"test"
    subprocess.run(["cc","-Wall","-Werror",str(f),"-o",str(exe)],check=True)
    subprocess.run([str(exe)],check=True)
assert 'pathMatches && [version isEqualToString:@"920602785"] && MBI2AllowedUUID(uuid)' in src
assert 'playerAdvancing' in src and 'isPlaying' in src
print("PASS: original and exact LC clone UUID, unknown UUID rejected; diagnostics only")
