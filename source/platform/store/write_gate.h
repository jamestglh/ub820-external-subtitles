/* The store's two gates on the player, compiled allowlists keyed on the storage set. Each list names
 * storage sets (storage_sets.h; the number
 * struct ub_store_cfg.firmware carries, found at engage start by storage_set.c from the files' SHA-256
 * and the kernel's build id, never from a version string) where a test on the player proved the
 * step, one entry per line:
 *
 *   X(storage set, "the passing test on the player and what it proved")
 *
 * One run on any firmware of a set opens the whole set: firmware whose storage components are identical
 * (the storage-set tool proves it offline from the firmware extracts) needs no run
 * of its own. An entry is added only with its run's evidence; nothing else turns a gate on (no caller
 * flag, no config file). Set 0 (no known set) is never listed: raw reads and writes stay off there.
 *
 * The lists as struct ub_store_cfg takes them (the trailing 0 keeps an empty list a valid array):
 *   static const uint32_t raw[] = { UB_STORE_RAW_SETS(UB_STORE_GATE_ID) 0 };
 *   cfg.raw_firmwares = raw; cfg.raw_firmware_count = UB_STORE_RAW_SET_COUNT;
 * Checked by tests/contracts/store/store_abi_check.c (job store_headers): sets unique and known in
 * storage_sets.h, set 0 never listed, every entry's run named, every write entry also a raw entry. */
#ifndef UB_STORE_WRITE_GATE_H
#define UB_STORE_WRITE_GATE_H
#include <stdint.h>

/* Raw /dev/sdX reads (O_DIRECT, read-only): raw reads proved harmless on a firmware of the set. Without
 * an entry: no probe, mode-r reads only, no write.
 * Set 1 = firmware 1.82 and 1.85 (storage_sets.h). Tests on 1.82 with Helper passed raw reads under
 * the vendor's own I/O, also while the stock player reads the stick, the store's checks of the stick, and a
 * swap of sticks through the store. */
#define UB_STORE_RAW_SETS(X) \
 X(1, "fw 1.82 with Helper: raw reads under vendor I/O and during stock reads, stick checks, stick swap: PASS")

/* Writes: every writer is a store domain or a composed job, and a write goes only to an owned
 * destination (ufs_abi.h, ub_ufs_owned). Write implies raw: an entry here without its raw entry
 * is ignored by the store and logged once.
 * Set 1: the raw runs above, and real writes on firmware 1.82 with Helper through the store,
 * with the values read back after a restart of the player. As for raw reads, the run on one
 * firmware of the set opens every firmware of it (storage_sets.h: 1.82 and 1.85 share set 1).
 * Without an entry the store keeps every change in RAM only and answers a COMMIT APPLIED_ONLY
 * or NOT_SAVED (store_wire.h). */
#define UB_STORE_WRITE_SETS(X) \
 X(1, "fw 1.82 with Helper: the raw runs, real writes and their values after a restart: PASS")

#define UB_STORE_GATE_ID(set, run) (uint32_t)(set),
#define UB_STORE_GATE_ONE(set, run) + 1u
#define UB_STORE_RAW_SET_COUNT   (0u UB_STORE_RAW_SETS(UB_STORE_GATE_ONE))
#define UB_STORE_WRITE_SET_COUNT (0u UB_STORE_WRITE_SETS(UB_STORE_GATE_ONE))
#endif
