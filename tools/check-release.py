"""Verify release metadata and safe boot defaults before building packages."""
import plistlib
import re
import sys
from pathlib import Path

root = Path(__file__).resolve().parents[1]
version = "0.0.2"
build = "2"


def require(condition, label):
    if not condition:
        raise SystemExit(f"release check failed: {label}")


for folder, project in (("driver/kext", "RDNA3Driver"),
                        ("runtime/metal_plugin", "runtime/metal_plugin/Navi3MetalPlugin")):
    info = plistlib.loads((root / folder / "Info.plist").read_bytes())
    if len(sys.argv) > 1:
        bundle = ("kext/RDNA3Driver.kext" if folder == "driver/kext"
                  else "metal-plugin/Navi3MetalPlugin.metalplugin")
        contents = Path(sys.argv[1]) / bundle / "Contents"
        product = plistlib.loads((contents / "Info.plist").read_bytes())
        for field in ("CFBundleVersion", "CFBundleShortVersionString"):
            require(product[field] == info[field], bundle + " " + field)
        require((contents / "MacOS" / product["CFBundleExecutable"]).stat().st_size > 0, bundle)
        if folder == "driver/kext":
            settings = product["IOKitPersonalities"]["RDNA3Driver"]
            original = info["IOKitPersonalities"]["RDNA3Driver"]
            for key, value in original.items():
                if key.startswith("RDNA3") or key == "IOPCIMatch":
                    require(settings.get(key) == value, bundle + " " + key)
    require(info["CFBundleShortVersionString"] == version, folder)
    require(info["CFBundleVersion"] == build, folder + " build")
    settings = (root / (project + ".xcodeproj/project.pbxproj")).read_text()
    keys = {"CURRENT_PROJECT_VERSION": build, "MARKETING_VERSION": version}
    if folder == "driver/kext":
        keys["MODULE_VERSION"] = version
        driver = info["IOKitPersonalities"]["RDNA3Driver"]
        require(driver.get("RDNA3SafeProbe") is True, "safe probe")
        for flag in ("Bringup", "PSPLoad", "PSPLoadAll", "DMUBLoad", "EnablePM",
                     "EnableBACO", "EnableVCN", "EnableRT", "EnableAzalia",
                     "EnableACP", "EnableAccelerator"):
            require(driver.get("RDNA3" + flag) is False, flag)
    for key, expected in keys.items():
        values = re.findall(r"\b" + key + r"\s*=\s*([^;]+);", settings)
        require(len(values) >= 2 and set(values) == {expected}, project + " " + key)

require(f'version = "{version}"' in (root / "runtime/Cargo.toml").read_text().splitlines(),
        "runtime")
require("$(or $(VERSION)," + version + ")" in (root / "Makefile").read_text(), "Makefile")
require("${VERSION:-" + version + "}" in (root / "tools/make-installer-pkg.sh").read_text(),
        "installer")
print("Release metadata and safe boot defaults OK", version)
