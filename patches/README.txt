ps3recomp-qfb.patch: the changes Quest for Booty needs in the ps3recomp runtime.
The submodule stays at upstream commit 480eb2ee. Apply it once after cloning:

    git submodule update --init
    git -C ps3recomp apply --ignore-whitespace ../patches/ps3recomp-qfb.patch
