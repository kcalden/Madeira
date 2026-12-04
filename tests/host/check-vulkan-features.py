#!/usr/bin/env python3
"""vkCreateDevice without unsupported core features (build/win32u-unix/vulkan_features_ios.c).

Part A reads vulkan_ios.c and checks the wiring: the driver's vkGetInstanceProcAddr goes through
madeira_vk_wrap_symbol on both library paths, the filter file is included after Wine's vulkan.c, and
env.MADEIRA_VK_FEATURE_FILTER = 0 turns it off. It also checks the feature-name table against
VkPhysicalDeviceFeatures in wine/include/wine/vulkan.h, member by member.

Part B compiles the production filter against Wine's Vulkan header and checks it: an unsupported
feature is cleared in pEnabledFeatures and in a VkPhysicalDeviceFeatures2 in the pNext chain, a
supported one is kept, and the caller's values come back afterwards. No Man's Sky asks for wideLines
(the 16th member), which KosmicKrisp and MoltenVK do not report.
"""
from pathlib import Path
import re, subprocess, tempfile

root = Path(__file__).resolve().parents[2]
ios = (root / "build/win32u-unix/vulkan_ios.c").read_text().replace("\r\n", "\n")
filt_path = root / "build/win32u-unix/vulkan_features_ios.c"
filt = filt_path.read_text().replace("\r\n", "\n")
header = (root / "wine/include/wine/vulkan.h").read_text().replace("\r\n", "\n")

# ---- Part A: wiring and the name table
# Wine's vulkan.c loads vkGetInstanceProcAddr with dlsym(); the macro wraps both library paths
# (dlopen'd driver and static MoltenVK) and leaves ios_vulkan_sym itself as check-app-link-inputs
# compiles it.
wrap = "#define dlsym( handle, name ) madeira_vk_wrap_symbol( name, ios_vulkan_sym( handle, name ) )"
assert wrap in ios
assert "static void *madeira_vk_wrap_symbol( const char *name, void *real );" in ios[:ios.index(wrap)]
assert ios.index(wrap) < ios.index('#include "../../wine/dlls/win32u/vulkan.c"') < ios.index("#undef dlsym")
sym = ios[ios.index("static void *ios_vulkan_sym(void *handle, const char *name)"):]
sym = sym[:sym.index("\n}\n")]
assert "madeira_vk_wrap_symbol" not in sym, "ios_vulkan_sym stays self-contained (check-app-link-inputs compiles it alone)"
vk = (root / "wine/dlls/win32u/vulkan.c").read_text()
assert re.findall(r"\bdlsym\b(?!\s*\()", vk) == [], "every dlsym in vulkan.c is a call the macro can take"
assert ios.index('#include "../../wine/dlls/win32u/vulkan.c"') < ios.index('#include "vulkan_features_ios.c"')
assert ios.index("#undef dlsym") < ios.index('#include "vulkan_features_ios.c"'), "the filter uses no macro'd dlsym"
assert 'getenv( "MADEIRA_VK_FEATURE_FILTER" )' in filt and 'strcmp( v, "0" )' in filt
assert 'if (!strcmp( name, "vkGetInstanceProcAddr" )) return (PFN_vkVoidFunction)madeira_vk_get_instance_proc_addr;' in filt
assert 'if (strcmp( name, "vkCreateDevice" ) || !instance) return real;' in filt

struct = re.search(r"typedef struct VkPhysicalDeviceFeatures\n\{\n(.*?)\n\} VkPhysicalDeviceFeatures;", header, re.S)
members = re.findall(r"VkBool32 (\w+);", struct[1])
table = filt[filt.index("madeira_vk_feature_names[] =") : filt.index("};", filt.index("madeira_vk_feature_names[] ="))]
names = re.findall(r'"(\w+)"', table)
assert names == members, [(i, a, b) for i, (a, b) in enumerate(zip(names, members)) if a != b] or (len(names), len(members))
assert members.index("wideLines") == 15, "MoltenVK names wideLines the 16th flag"
print(f"PASS: wiring through ios_vulkan_sym; {len(names)} feature names match VkPhysicalDeviceFeatures")

# ---- Part B: the production filter
code = r"""
#define WINE_UNIX_LIB
#define MADEIRA_VK_FEATURES_TEST
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <assert.h>
#include <stddef.h>
#include "windef.h"
#include "winbase.h"
#include "wine/vulkan.h"
#include "FILTER"

int main(void)
{
    VkPhysicalDeviceFeatures sup = {0}, req = {0}, all;
    VkPhysicalDeviceFeatures2 f2 = {0};
    VkPhysicalDeviceVulkan12Features v12 = {0};
    VkDeviceCreateInfo info = {0};
    struct madeira_vk_feature_undo undo = {0};

    sup.geometryShader = sup.samplerAnisotropy = VK_TRUE;
    req.wideLines = req.geometryShader = req.samplerAnisotropy = VK_TRUE;
    info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    info.pEnabledFeatures = &req;
    assert(madeira_vk_filter_create_info(&info, &sup, &undo, 0) == 1);
    assert(!req.wideLines && req.geometryShader && req.samplerAnisotropy);
    madeira_vk_restore_features(&undo);
    assert(req.wideLines && req.geometryShader && req.samplerAnisotropy && undo.count == 0);

    /* Features2 behind another struct in the chain; extension structs are left alone */
    memset(&info, 0, sizeof(info));
    v12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    v12.timelineSemaphore = VK_TRUE;
    v12.pNext = &f2;
    f2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    f2.features.wideLines = f2.features.largePoints = f2.features.geometryShader = VK_TRUE;
    info.pNext = &v12;
    assert(madeira_vk_filter_create_info(&info, &sup, &undo, 1) == 2);
    assert(!f2.features.wideLines && !f2.features.largePoints && f2.features.geometryShader);
    assert(v12.timelineSemaphore == VK_TRUE);
    madeira_vk_restore_features(&undo);
    assert(f2.features.wideLines && f2.features.largePoints && f2.features.geometryShader);

    /* a driver with every feature: nothing changes */
    memset(&all, 0x01, sizeof(all));
    for (size_t i = 0; i < MADEIRA_VK_FEATURE_COUNT; i++) ((VkBool32 *)&all)[i] = VK_TRUE;
    memset(&info, 0, sizeof(info));
    info.pEnabledFeatures = &req;
    assert(madeira_vk_filter_create_info(&info, &all, &undo, 0) == 0);
    madeira_vk_restore_features(&undo);
    assert(offsetof(VkPhysicalDeviceFeatures, wideLines) / sizeof(VkBool32) == 15);
    puts("filter ok");
    return 0;
}
"""
with tempfile.TemporaryDirectory() as tmp:
    t = Path(tmp)
    c = t / "check.c"; exe = t / "check"
    c.write_text(code.replace("FILTER", str(filt_path)))
    subprocess.run(["cc", "-std=gnu11", "-O1", "-g", "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
                    "-Werror=implicit-function-declaration", "-I", str(root / "wine/include"),
                    str(c), "-o", str(exe)], check=True)
    out = subprocess.run([str(exe)], check=True, capture_output=True, text=True)
    assert "filter ok" in out.stdout, out.stdout + out.stderr
    assert "[vk-features] vkCreateDevice: wideLines requested but not supported" in out.stderr, out.stderr
print("PASS: unsupported features cleared in pEnabledFeatures and Features2, supported ones kept, caller's values restored")
