#include <cassert>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <random>
#include <string>

#include "../src/kv.hpp"

namespace fs = std::filesystem;
static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

static std::string fresh(const char* name) { std::string d = (fs::temp_directory_path() / (std::string("lsmkv_test_") + name)).string(); fs::remove_all(d); return d; }

static void basic() {
  kv::DB db(fresh("basic"));
  db.put("a", "1"); db.put("b", "2");
  CHECK(db.get("a") == "1"); CHECK(!db.get("zzz")); 
  db.put("a", "3"); CHECK(db.get("a") == "3");
  db.del("b"); CHECK(!db.get("b"));
}

static void flush_and_tombstones() {
  kv::DB db(fresh("flush"), {64, false});  // tiny memtable: many SSTables
  for (int i = 0; i < 200; ++i) db.put("k" + std::to_string(i), "v" + std::to_string(i));
  CHECK(db.sstable_count() > 3);
  for (int i = 0; i < 200; i += 2) db.del("k" + std::to_string(i));
  for (int i = 0; i < 200; ++i) {
    auto v = db.get("k" + std::to_string(i));
    if (i % 2) CHECK(v == "v" + std::to_string(i)); else CHECK(!v);
  }
  db.compact();
  CHECK(db.sstable_count() == 1);
  for (int i = 0; i < 200; ++i) CHECK(bool(db.get("k" + std::to_string(i))) == (i % 2 == 1));
}

static void persistence_and_wal_recovery() {
  std::string d = fresh("persist");
  { kv::DB db(d); db.put("x", "1"); db.flush(); db.put("y", "2"); db.del("x"); }  // y,del x only in WAL
  { kv::DB db(d); CHECK(!db.get("x")); CHECK(db.get("y") == "2"); }
}

static void torn_wal_tail_is_ignored() {
  std::string d = fresh("torn");
  { kv::DB db(d); db.put("good", "1"); db.put("alsogood", "2"); }
  { std::ofstream w(d + "/current.wal", std::ios::binary | std::ios::app); w.write("P\x05\x00\x00\x00\x09\x00\x00\x00ab", 12); }  // incomplete record
  kv::DB db(d);
  CHECK(db.get("good") == "1"); CHECK(db.get("alsogood") == "2"); CHECK(!db.get("ab"));
}

static void randomized_against_std_map() {
  std::map<std::string, std::string> ref;
  {
  kv::DB db(fresh("rand"), {2048, false});
  std::mt19937 rng(42);
  for (int step = 0; step < 20000; ++step) {
    std::string k = "key" + std::to_string(rng() % 500);
    int op = rng() % 10;
    if (op < 6) { std::string v = "val" + std::to_string(rng()); db.put(k, v); ref[k] = v; }
    else if (op < 8) { db.del(k); ref.erase(k); }
    else { auto got = db.get(k); auto it = ref.find(k); CHECK(bool(got) == (it != ref.end())); if (got && it != ref.end()) CHECK(*got == it->second); }
    if (step % 5000 == 4999) db.compact();
  }
  for (int i = 0; i < 500; ++i) {
    std::string k = "key" + std::to_string(i); auto got = db.get(k); auto it = ref.find(k);
    CHECK(bool(got) == (it != ref.end()));
  }
  }  // db closed here, then reopened below
  // reopen and compare again
  std::string d = (fs::temp_directory_path() / "lsmkv_test_rand").string();
  kv::DB db2(d, {2048, false});
  for (int i = 0; i < 500; ++i) { std::string k = "key" + std::to_string(i); auto it = ref.find(k); CHECK(bool(db2.get(k)) == (it != ref.end())); }
}

static void bloom_filter_skips_tables() {
  kv::DB db(fresh("bloom"), {256, false});
  for (int i = 0; i < 500; ++i) db.put("present" + std::to_string(i), "x");
  db.flush();
  for (int i = 0; i < 500; ++i) CHECK(!db.get("absent" + std::to_string(i)));
  CHECK(db.bloom_skips > db.table_reads * 5);  // most negative lookups never touch a file
}

int main() {
  basic(); flush_and_tombstones(); persistence_and_wal_recovery(); torn_wal_tail_is_ignored();
  randomized_against_std_map(); bloom_filter_skips_tables();
  std::printf(failures ? "%d FAILURES\n" : "All KV tests passed\n", failures);
  return failures ? 1 : 0;
}
