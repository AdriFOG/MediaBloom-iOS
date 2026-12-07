#!/usr/bin/env python3
"""Install opt-in Spotify diagnostic after universal overlay, MediaBloom only."""
from pathlib import Path
RUNTIME = Path("TweakLoader/TweakLoader.m")
HOST = Path("LiveContainerSwiftUI/Views/BloomBox/BloomBoxLauncherRoot.swift")
ROOT = Path("../media-tools")

def one(s, a, b):
    if s.count(a) != 1:
        raise RuntimeError("Inspector anchor missing or duplicated: " + a[:100])
    return s.replace(a,b,1)

runtime = RUNTIME.read_text()
host = HOST.read_text()
native = (ROOT/"audio/MediaBloomInspector2.inc").read_text()
view = (ROOT/"ui/MediaBloomInspector2.swift").read_text()
runtime = one(runtime, " __attribute__((constructor))\nstatic void TweakLoaderConstructor()",
              native + "\n __attribute__((constructor))\nstatic void TweakLoaderConstructor()")
runtime = one(runtime, "        MBInstallGuestEdge();\n    }",
              "        MBInstallGuestEdge();\n        MBInstallInspector2();\n    }")
host = one(host, "                audioSection\n                edgeSection",
           """                audioSection
                Section(header: Text(t("Experimentos", "Experiments"))) {
                    NavigationLink(destination: MBInspector2View(english: english)) {
                        Label("BloomAudio Inspector 2.0", systemImage: "waveform.path.ecg")
                    }
                }
                edgeSection""")
host += "\n" + view
assert "MBInstallInspector2();" in runtime
assert "MBUniversalGuestSafe(NSUserDefaults.lcGuestAppId)" in native
assert "kAudioUnitProperty_SetRenderCallback" in native
assert "gMBI2Set(unit, property, scope, element, data, size)" in native
assert "if (!header)" in native and "if (!rebind)" in native
assert "AudioUnitRender(" not in native and "AudioQueueSetParameter(" not in native
assert 'private var enabled = false' in view and 'private var trace = false' in view
RUNTIME.write_text(runtime)
HOST.write_text(host)
print("PASS: opt-in inspector, exact guest UUID, unchanged audio calls, no sample capture")
