# LSM-KV

A small log-structured merge-tree (LSM) key-value store in C++17, the same family of design used by LevelDB and RocksDB. Built to learn and demonstrate storage-engine fundamentals, not to replace a real database.

## How it works

- **Write path:** every `put`/`del` is appended to a write-ahead log (WAL), then applied to an in-memory sorted map (the memtable). Deletes write a *tombstone*.
- **Flush:** when the memtable passes a size limit it is written as an immutable sorted file (an SSTable) with a Bloom filter and a sparse index (every 16th key), published with an atomic rename. The WAL is then truncated.
- **Read path:** check the memtable, then SSTables from newest to oldest. A Bloom filter lets most lookups for absent keys skip a file entirely, and the sparse index limits how much of a file is scanned.
- **Compaction:** `compact()` merges all SSTables into one, keeping only the newest value per key and dropping tombstones.
- **Recovery:** on open, SSTables are loaded and the WAL is replayed. A partial (torn) record at the end of the WAL is detected and ignored. Leftover `.tmp` files from an interrupted flush are discarded.

## Tests (`make test`)

- Basic put/get/overwrite/delete.
- Tiny memtable forcing many SSTables, deletions across tables, and compaction down to one table.
- Reopen after close: data in SSTables and in the WAL both survive.
- A WAL with a deliberately truncated final record.
- **Randomized test:** 20,000 random puts/deletes/gets compared against `std::map`, with compactions along the way, then close and reopen and compare again. This test found a real bug during development (the Bloom filter lost its exact size when saved to disk, causing false negatives after reopening); it is fixed.
- Bloom filter: most lookups of absent keys never read a file.

## Benchmark (`make bench`)

200,000 writes of 100-byte values, then 20,000 random hits and 20,000 misses. One run on a 4-core Linux ARM virtual machine, temp directory, `-O2`:

| Operation | Throughput |
|---|---|
| Writes | ~2.2M ops/s |
| Reads of existing keys (25 SSTables) | ~210K ops/s |
| Reads of absent keys | ~2.3M ops/s (Bloom filter skipped 737,081 table checks; 33,076 table reads) |

Treat the write number with caution: the WAL is buffered by the C library and **not fsynced**, so this measures the data structure, not durable disk throughput. Reads of existing keys reopen the file each time and are slow compared with a production engine.

## Build

```bash
make test
make bench
```

## Limitations (deliberate scope)

- Single-threaded; no concurrent readers or writers.
- WAL is flushed to the OS only when `sync_wal` is set and is never `fsync`ed, so a power loss or machine crash can lose recent writes. Reopen-and-replay and a torn WAL tail are tested; real crash or power-loss injection testing was not done.
- No checksums on WAL records or SSTables, so corruption (as opposed to truncation) is not detected.
- Compaction is "merge everything" held in memory, not leveled or size-tiered, and it blocks.
- No range scans or iterators yet; keys and values are strings.
- SSTable lookups reopen the file per read.

See `EXPLAINED.md` for the walkthrough.
