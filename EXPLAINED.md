# LSM-KV explained

## Why LSM trees?
Disks are fast at sequential writes and slow at random writes. An LSM tree turns all writes into sequential appends (the WAL) plus occasional big sequential writes (SSTable flushes). The cost is that reads may check several files, and old data must be cleaned up by compaction.

## Walk through a write
1. Append the operation to the WAL file (so it can be replayed after a crash).
2. Insert into the memtable (a sorted `std::map`).
3. If the memtable is big, write it out sorted as an SSTable, rename atomically, truncate the WAL.

## Walk through a read
Memtable first (newest data). Then SSTables newest to oldest; the first hit wins. A tombstone hit means "deleted", so we stop and return nothing.

## Bloom filters
A bit array with 3 hash functions. Adding a key sets 3 bits. If any of a key's 3 bits is 0, the key is definitely absent; if all are 1 it is only *maybe* present. No false negatives, some false positives. That is why a bug that changed the bit-array size on reload caused real missing keys, and why the randomized test matters.

## Compaction
Without it, old versions and tombstones pile up and reads touch more files. Merging keeps the newest version per key. Tombstones can only be dropped when merging *all* tables (otherwise an older table might still hold the key), which is why this version compacts everything.

## Questions to expect
- What happens if the process crashes mid-flush? (the `.tmp` file is ignored on open; the WAL still has the data because it is truncated only after the rename)
- Why can you drop tombstones in a full compaction? (no older data remains that they need to mask)
- What are the durability limits of this implementation? (no fsync, no checksums; be explicit)
- Read amplification vs write amplification trade-offs? (more compaction = fewer files to read, more rewriting)
- How would you add range scans? (iterators that merge the memtable and all SSTables by key)
- How would you make it concurrent? (immutable SSTables are easy to share; the memtable needs a lock or a skip list; versioned table list)
