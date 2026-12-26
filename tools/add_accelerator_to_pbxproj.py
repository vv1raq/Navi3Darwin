#!/usr/bin/env python3
# Adds RDNA3Accelerator.h/.cpp to RDNA3Driver.xcodeproj/project.pbxproj.
# Makes a .bak backup. Review result with `git diff` and `xcodebuild -list`.

import pathlib
import sys

pbx = pathlib.Path("RDNA3Driver.xcodeproj/project.pbxproj")
text = pbx.read_text()
bak = pbx.with_suffix(".pbxproj.bak")
bak.write_text(text)

FILE_REF_CPP = "A1C0E11EA000000000000001"
FILE_REF_H   = "A1C0E11EA000000000000002"
BUILD_FILE   = "B1C0E11EA000000000000001"

if "RDNA3Accelerator.cpp" in text:
    print("already present")
    sys.exit(0)

# PBXBuildFile
build_file = (
    f"\t\t{BUILD_FILE} /* driver/kext/RDNA3Accelerator.cpp in Sources */ = "
    f"{{isa = PBXBuildFile; fileRef = {FILE_REF_CPP} /* driver/kext/RDNA3Accelerator.cpp */; }};\n"
)
text = text.replace("/* Begin PBXBuildFile section */\n",
                    "/* Begin PBXBuildFile section */\n" + build_file, 1)

# PBXFileReference
file_refs = (
    f"\t\t{FILE_REF_CPP} /* driver/kext/RDNA3Accelerator.cpp */ = {{isa = PBXFileReference; lastKnownFileType = sourcecode.cpp.cpp; path = \"driver/kext/RDNA3Accelerator.cpp\"; sourceTree = \"<group>\"; }};\n"
    f"\t\t{FILE_REF_H} /* driver/kext/RDNA3Accelerator.h */ = {{isa = PBXFileReference; lastKnownFileType = sourcecode.c.h; path = \"driver/kext/RDNA3Accelerator.h\"; sourceTree = \"<group>\"; }};\n"
)
text = text.replace("/* Begin PBXFileReference section */\n",
                    "/* Begin PBXFileReference section */\n" + file_refs, 1)

# Group children (insert near existing RDNA3Driver.cpp entry)
marker = "\t\t\t\tA100000000295B38CEA0702AEF40 /* driver/kext/RDNA3Driver.cpp */,"
if marker not in text:
    print("marker not found; add files via Xcode instead", file=sys.stderr)
    sys.exit(2)
text = text.replace(marker, marker + "\n\t\t\t\t" + FILE_REF_CPP + " /* driver/kext/RDNA3Accelerator.cpp */," +
                    "\n\t\t\t\t" + FILE_REF_H + " /* driver/kext/RDNA3Accelerator.h */,", 1)

# PBXSourcesBuildPhase
src_marker = "\t\t\t\tB100000000295B38CEA0702AEF40 /* driver/kext/RDNA3Driver.cpp in Sources */,"
if src_marker not in text:
    print("sources marker not found; add files via Xcode instead", file=sys.stderr)
    sys.exit(2)
text = text.replace(src_marker, src_marker + "\n\t\t\t\t" + BUILD_FILE + " /* driver/kext/RDNA3Accelerator.cpp in Sources */,", 1)

pbx.write_text(text)
print("updated", pbx)
print("backup", bak)
