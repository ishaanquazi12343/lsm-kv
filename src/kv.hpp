// LSM-KV: a small log-structured merge-tree key-value store.
//   put/get/del  -> in-memory sorted memtable + write-ahead log (WAL) for durability
//   memtable full -> flushed to an immutable sorted file (SSTable) with a Bloom filter and sparse index
//   get           -> memtable, then SSTables newest to oldest
//   compact()     -> merges all SSTables into one, dropping overwritten values and deleted keys
// Single-threaded; no checksums or fsync batching (see README limitations).
#pragma once
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace kv {

class BloomFilter {
 public:
  explicit BloomFilter(std::size_t bits = 0) : bits_(bits ? bits : 64, false) {}
  void add(const std::string& key);
  bool maybe_contains(const std::string& key) const;
  std::string serialize() const;
  static BloomFilter deserialize(const std::string& s);
 private:
  std::vector<bool> bits_;
  static std::uint64_t h(const std::string& k, std::uint64_t seed);
};

struct Options {
  std::size_t memtable_bytes = 1 << 20;  // flush threshold
  bool sync_wal = false;                 // true: flush the OS buffer on every write
};

class DB {
 public:
  DB(const std::string& dir, Options opt = {});
  ~DB();
  void put(const std::string& key, const std::string& value);
  void del(const std::string& key);
  std::optional<std::string> get(const std::string& key) const;
  void flush();    // force memtable -> SSTable
  void compact();  // merge all SSTables into one
  std::size_t sstable_count() const { return tables_.size(); }
  // Stats for tests/benchmarks
  mutable std::size_t bloom_skips = 0, table_reads = 0;

 private:
  struct Table;
  std::string dir_;
  Options opt_;
  std::map<std::string, std::optional<std::string>> mem_;  // nullopt = tombstone
  std::size_t mem_bytes_ = 0;
  std::vector<std::shared_ptr<Table>> tables_;  // oldest first
  std::uint64_t next_id_ = 0;
  std::FILE* wal_ = nullptr;
  void open_wal();
  void write_wal(char op, const std::string& k, const std::string& v);
  void replay_wal();
  void maybe_flush();
  std::shared_ptr<Table> write_table(const std::map<std::string, std::optional<std::string>>& data, std::uint64_t id);
};

}  // namespace kv
