#include "kv.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <stdexcept>

namespace fs = std::filesystem;

namespace kv {

// ---------------------------------------------------------------- Bloom filter
std::uint64_t BloomFilter::h(const std::string& k, std::uint64_t seed) {
  std::uint64_t x = 1469598103934665603ULL ^ seed;  // FNV-1a with a seed
  for (unsigned char c : k) { x ^= c; x *= 1099511628211ULL; }
  x ^= x >> 33; x *= 0xff51afd7ed558ccdULL; x ^= x >> 33;
  return x;
}
void BloomFilter::add(const std::string& key) {
  for (std::uint64_t s = 0; s < 3; ++s) bits_[h(key, s) % bits_.size()] = true;
}
bool BloomFilter::maybe_contains(const std::string& key) const {
  for (std::uint64_t s = 0; s < 3; ++s)
    if (!bits_[h(key, s) % bits_.size()]) return false;
  return true;
}
std::string BloomFilter::serialize() const {
  // 8-byte bit count first, so deserialize restores the exact modulus used by add().
  std::string out(8 + bits_.size() / 8 + 1, '\0');
  std::uint64_t n = bits_.size();
  std::memcpy(&out[0], &n, 8);
  for (std::size_t i = 0; i < bits_.size(); ++i) if (bits_[i]) out[8 + i / 8] |= char(1 << (i % 8));
  return out;
}
BloomFilter BloomFilter::deserialize(const std::string& s) {
  std::uint64_t n = 0;
  std::memcpy(&n, s.data(), 8);
  BloomFilter b(n);
  for (std::size_t i = 0; i < n; ++i) b.bits_[i] = (s[8 + i / 8] >> (i % 8)) & 1;
  return b;
}

// ------------------------------------------------------------- binary helpers
static void put_u32(std::string& s, std::uint32_t v) { s.append(reinterpret_cast<char*>(&v), 4); }
static std::uint32_t get_u32(std::istream& in) { std::uint32_t v = 0; in.read(reinterpret_cast<char*>(&v), 4); return v; }

// SSTable file layout:
//   records: [u32 klen][u32 vlen or 0xFFFFFFFF for tombstone][key][value] ... sorted by key
//   footer : bloom bytes, [u32 bloom_len], [u64 records_end], [u32 magic]
// The whole sparse index (every 16th key -> file offset) is rebuilt by scanning once at open.
struct DB::Table {
  std::string path;
  BloomFilter bloom;
  std::vector<std::pair<std::string, std::uint64_t>> sparse;  // every 16th key and its offset
  std::uint64_t records_end = 0;
  std::string min_key, max_key;

  // Looks up key. Returns true if the key is present in the table (value nullopt = tombstone).
  bool find(const std::string& key, std::optional<std::string>* out) const {
    if (key < min_key || key > max_key) return false;
    auto it = std::upper_bound(sparse.begin(), sparse.end(), key,
                               [](const std::string& k, const auto& p) { return k < p.first; });
    std::uint64_t off = (it == sparse.begin()) ? 0 : std::prev(it)->second;
    std::ifstream in(path, std::ios::binary);
    in.seekg(static_cast<std::streamoff>(off));
    while (static_cast<std::uint64_t>(in.tellg()) < records_end) {
      std::uint32_t kl = get_u32(in), vl = get_u32(in);
      std::string k(kl, '\0');
      in.read(&k[0], kl);
      std::string v;
      if (vl != 0xFFFFFFFFu) { v.assign(vl, '\0'); in.read(&v[0], vl); }
      if (k == key) { *out = (vl == 0xFFFFFFFFu) ? std::nullopt : std::optional<std::string>(v); return true; }
      if (k > key) return false;
    }
    return false;
  }
  void scan(std::map<std::string, std::optional<std::string>>* into) const {  // oldest-first callers overwrite
    std::ifstream in(path, std::ios::binary);
    while (static_cast<std::uint64_t>(in.tellg()) < records_end) {
      std::uint32_t kl = get_u32(in), vl = get_u32(in);
      std::string k(kl, '\0'); in.read(&k[0], kl);
      if (vl == 0xFFFFFFFFu) { (*into)[k] = std::nullopt; continue; }
      std::string v(vl, '\0'); in.read(&v[0], vl);
      (*into)[k] = v;
    }
  }
};

static const std::uint32_t MAGIC = 0x4C534D31;  // "LSM1"

std::shared_ptr<DB::Table> DB::write_table(const std::map<std::string, std::optional<std::string>>& data, std::uint64_t id) {
  auto t = std::make_shared<Table>();
  char name[32]; std::snprintf(name, sizeof name, "/%06llu.sst", static_cast<unsigned long long>(id));
  t->path = dir_ + name;
  std::string tmp = t->path + ".tmp";
  std::string body; BloomFilter bloom(std::max<std::size_t>(64, data.size() * 10));
  std::size_t i = 0;
  for (const auto& [k, v] : data) {
    if (i++ % 16 == 0) t->sparse.emplace_back(k, body.size());
    put_u32(body, static_cast<std::uint32_t>(k.size()));
    put_u32(body, v ? static_cast<std::uint32_t>(v->size()) : 0xFFFFFFFFu);
    body += k; if (v) body += *v;
    bloom.add(k);
  }
  std::string bl = bloom.serialize(), footer = bl;
  put_u32(footer, static_cast<std::uint32_t>(bl.size()));
  std::uint64_t end = body.size();
  footer.append(reinterpret_cast<char*>(&end), 8);
  put_u32(footer, MAGIC);
  { std::ofstream out(tmp, std::ios::binary); out << body << footer; out.flush(); if (!out) throw std::runtime_error("write failed"); }
  fs::rename(tmp, t->path);  // atomic publish
  t->bloom = bloom; t->records_end = end;
  t->min_key = data.begin()->first; t->max_key = data.rbegin()->first;
  return t;
}


// ------------------------------------------------------------------------- DB
DB::DB(const std::string& dir, Options opt) : dir_(dir), opt_(opt) {
  fs::create_directories(dir_);
  std::vector<fs::path> files;
  for (auto& e : fs::directory_iterator(dir_)) {
    if (e.path().extension() == ".tmp") { fs::remove(e.path()); continue; }  // incomplete flush; WAL still has the data
    if (e.path().extension() == ".sst") files.push_back(e.path());
  }
  std::sort(files.begin(), files.end());
  for (auto& f : files) {
    auto t = std::make_shared<Table>();
    t->path = f.string();
    std::ifstream in(t->path, std::ios::binary);
    in.seekg(-16, std::ios::end);
    std::uint32_t bl = get_u32(in); std::uint64_t end = 0; in.read(reinterpret_cast<char*>(&end), 8);
    if (get_u32(in) != MAGIC) throw std::runtime_error("bad sstable: " + t->path);
    in.seekg(static_cast<std::streamoff>(end)); std::string b(bl, '\0'); in.read(&b[0], bl);
    t->bloom = BloomFilter::deserialize(b); t->records_end = end;
    in.seekg(0); std::size_t i = 0;
    while (static_cast<std::uint64_t>(in.tellg()) < end) {
      std::uint64_t off = in.tellg();
      std::uint32_t kl = get_u32(in), vl = get_u32(in);
      std::string k(kl, '\0'); in.read(&k[0], kl);
      if (vl != 0xFFFFFFFFu) in.seekg(vl, std::ios::cur);
      if (i++ % 16 == 0) t->sparse.emplace_back(k, off);
      if (t->min_key.empty() || k < t->min_key) t->min_key = k;
      if (k > t->max_key) t->max_key = k;
    }
    tables_.push_back(t);
    next_id_ = std::max<std::uint64_t>(next_id_, std::stoull(f.stem().string()) + 1);
  }
  replay_wal();
  open_wal();
}

DB::~DB() { if (wal_) std::fclose(wal_); }

void DB::open_wal() { wal_ = std::fopen((dir_ + "/current.wal").c_str(), "ab"); if (!wal_) throw std::runtime_error("cannot open WAL"); }

void DB::write_wal(char op, const std::string& k, const std::string& v) {
  std::string rec; rec.push_back(op);
  put_u32(rec, static_cast<std::uint32_t>(k.size())); put_u32(rec, static_cast<std::uint32_t>(v.size()));
  rec += k; rec += v;
  if (std::fwrite(rec.data(), 1, rec.size(), wal_) != rec.size()) throw std::runtime_error("WAL write failed");
  if (opt_.sync_wal) std::fflush(wal_);
}

void DB::replay_wal() {
  std::ifstream in(dir_ + "/current.wal", std::ios::binary);
  if (!in) return;
  while (true) {
    char op; if (!in.get(op)) break;
    std::uint32_t kl = get_u32(in), vl = get_u32(in);
    if (!in) break;                                   // torn record at the tail: ignore it
    std::string k(kl, '\0'), v(vl, '\0');
    in.read(&k[0], kl); in.read(&v[0], vl);
    if (!in) break;                                   // torn record at the tail: ignore it
    if (op == 'P') { mem_[k] = v; } else { mem_[k] = std::nullopt; }
    mem_bytes_ += k.size() + v.size() + 16;
  }
}

void DB::put(const std::string& key, const std::string& value) {
  write_wal('P', key, value);
  mem_[key] = value; mem_bytes_ += key.size() + value.size() + 16;
  maybe_flush();
}
void DB::del(const std::string& key) {
  write_wal('D', key, "");
  mem_[key] = std::nullopt; mem_bytes_ += key.size() + 16;
  maybe_flush();
}
void DB::maybe_flush() { if (mem_bytes_ >= opt_.memtable_bytes) flush(); }

void DB::flush() {
  if (mem_.empty()) return;
  tables_.push_back(write_table(mem_, next_id_++));
  mem_.clear(); mem_bytes_ = 0;
  std::fclose(wal_); wal_ = std::fopen((dir_ + "/current.wal").c_str(), "wb");  // truncate: data is now in the SSTable
  if (!wal_) throw std::runtime_error("cannot reset WAL");
}

std::optional<std::string> DB::get(const std::string& key) const {
  auto m = mem_.find(key);
  if (m != mem_.end()) return m->second;
  for (auto it = tables_.rbegin(); it != tables_.rend(); ++it) {
    if (!(*it)->bloom.maybe_contains(key)) { ++bloom_skips; continue; }
    ++table_reads;
    std::optional<std::string> v;
    if ((*it)->find(key, &v)) return v;
  }
  return std::nullopt;
}

void DB::compact() {
  flush();
  if (tables_.size() <= 1) return;
  std::map<std::string, std::optional<std::string>> merged;
  for (auto& t : tables_) t->scan(&merged);  // oldest first, so newer values overwrite
  for (auto it = merged.begin(); it != merged.end();) it = it->second ? std::next(it) : merged.erase(it);  // drop tombstones
  std::vector<std::shared_ptr<Table>> old = tables_;
  tables_.clear();
  if (!merged.empty()) tables_.push_back(write_table(merged, next_id_++));
  for (auto& t : old) fs::remove(t->path);
}

}  // namespace kv
