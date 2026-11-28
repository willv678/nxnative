// A host built for another chain's shader libraries: `make -C dm/host GAME=<id> CHAIN_PIN=<version>[:<blend round bits>] dmhost` (dm/host/Makefile) defines DM_CHAIN_PIN, and
// this file, included after dmsh_chain.h and dmsh_abi.h, puts it in place of the source tree's own DMSH_CHAIN. For running a checkout against an installed app whose
// libraries were built by an older chain, without rebuilding them: the host then loads b-<version>/ and reads its stamps as its own. It is the caller's claim that those
// libraries fit this host's ABI. The one layout that has changed, the bits per colour output of the rounding word (2 before PR #3348, 3 since, for DMSH_ROUND_F16), is the
// optional second field: a class that does not fit it is never sent (nvn_mtl.m rop_class). Not set: nothing here, the tree's own chain. Not part of the chain.
#ifdef DM_CHAIN_PIN
#undef DMSH_CHAIN
#define DMSH_CHAIN DM_CHAIN_PIN
#ifdef DM_CHAIN_PIN_ROUND_BITS
#undef DMSH_BLEND_ROUND_BITS
#define DMSH_BLEND_ROUND_BITS DM_CHAIN_PIN_ROUND_BITS
#endif
#endif
