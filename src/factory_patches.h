// MultiTap Delay - the 90 factory patches of the Yamaha UD-Stomp, as printed in Yamaha's patch list.
// The tables themselves are generated: firmware/tools/patch_list_to_cpp.py.
#pragma once

#include "ud_types.h"

namespace ud {

constexpr int kFactoryPatchCount = 90;

inline constexpr Patch kFactoryPatches[kFactoryPatchCount] = {
#include "factory_patches.inc"
};

inline constexpr PatchName kFactoryPatchNames[kFactoryPatchCount] = {
#include "factory_patch_names.inc"
};

/// Place of a patch in the tables by its number as displayed (912 is "9.1.2"), or -1.
constexpr int FactoryIndex(int number) {
    for (int index = 0; index < kFactoryPatchCount; ++index) {
        if (kFactoryPatchNames[index].number == number) {
            return index;
        }
    }
    return -1;
}

}  // namespace ud
