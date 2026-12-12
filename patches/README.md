# patches

`ps3recomp-racit-us.patch`: the RACiT changes to the `ps3recomp` runtime this build uses (the
submodule stays at upstream commit 480eb2ee). Apply it once after cloning:

    git submodule update --init
    git -C ps3recomp apply ../patches/ps3recomp-racit-us.patch

It covers the US disc (BCUS98127) retarget, the RACiT launcher hooks, DualSense Plus (haptics and
the controller speaker), photo mode's render pass, the logo grab's frame read-back and the pacing
and SPU fixes listed in the commit history of this branch.
