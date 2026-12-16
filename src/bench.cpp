#include <chrono>
#include <cstdio>
#include <filesystem>
#include <random>
#include "kv.hpp"
int main() {
  const std::string dir = (std::filesystem::temp_directory_path() / "lsmkv_bench").string();
  std::filesystem::remove_all(dir);
  const int N = 200000;
  kv::DB db(dir, {1 << 20, false});
  std::mt19937 rng(1);
  auto t0 = std::chrono::steady_clock::now();
  for (int i = 0; i < N; ++i) db.put("user:" + std::to_string(i), std::string(100, 'x'));
  db.flush();
  auto t1 = std::chrono::steady_clock::now();
  int found = 0;
  for (int i = 0; i < 20000; ++i) found += db.get("user:" + std::to_string(rng() % N)).has_value();
  auto t2 = std::chrono::steady_clock::now();
  int miss = 0;
  for (int i = 0; i < 20000; ++i) miss += !db.get("nope:" + std::to_string(i)).has_value();
  auto t3 = std::chrono::steady_clock::now();
  auto s = [](auto a, auto b) { return std::chrono::duration<double>(b - a).count(); };
  std::printf("sstables=%zu\nwrites: %d in %.2fs = %.0f ops/s\nhit reads: 20000 in %.2fs = %.0f ops/s (found %d)\nmiss reads: 20000 in %.2fs = %.0f ops/s (missing %d, bloom_skips=%zu table_reads=%zu)\n",
              db.sstable_count(), N, s(t0, t1), N / s(t0, t1), s(t1, t2), 20000 / s(t1, t2), found, s(t2, t3), 20000 / s(t2, t3), miss, db.bloom_skips, db.table_reads);
}
