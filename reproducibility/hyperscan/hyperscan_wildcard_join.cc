// Build: g++ -O3 -march=native -std=c++20 -Ireproducibility/third_party/csv-parser \
//          reproducibility/reproducibility/hyperscan/hyperscan_wildcard_join.cc \
//          -lhs -lpthread -o /tmp/hyperscan_wildcard_join

#include "csv.h"

#include <hs/hs.h>

#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <limits>
#include <memory>
#include <mutex>
#include <numeric>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace fs = std::filesystem;

namespace {

constexpr uint8_t kByNull    = 1 << 0;
constexpr uint8_t kTextNull  = 1 << 1;
constexpr uint8_t kTitleNull = 1 << 2;
constexpr uint8_t kUrlNull   = 1 << 3;

constexpr unsigned kPatternFlags =
    HS_FLAG_DOTALL | HS_FLAG_UTF8 | HS_FLAG_SINGLEMATCH;

FILE* g_sink = nullptr;

[[noreturn]] void Die(std::string_view msg) {
  std::fprintf(stderr, "!! %.*s\n", static_cast<int>(msg.size()), msg.data());
  std::exit(2);
}

double SecondsSince(std::chrono::steady_clock::time_point t0) {
  return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
}

class ThreadPool {
 public:
  explicit ThreadPool(unsigned threads) : n_(std::max(1u, threads)) {
    if (n_ > 1) {
      workers_.reserve(n_);
      for (unsigned i = 0; i < n_; i++) {
        workers_.emplace_back([this, i]() { WorkerLoop(i); });
      }
    }
  }

  ThreadPool(const ThreadPool&) = delete;
  ThreadPool& operator=(const ThreadPool&) = delete;

  ~ThreadPool() {
    if (n_ > 1) {
      {
        std::unique_lock<std::mutex> lk(mu_);
        stop_ = true;
        generation_++;
      }
      cv_start_.notify_all();
      for (auto& w : workers_) { w.join(); }
    }
  }

  unsigned threads() const { return n_; }

  template <typename Fn>
  void Run(size_t tasks, Fn&& fn) {
    if (tasks == 0) { return; }
    if (n_ == 1) {
      for (size_t t = 0; t < tasks; t++) { fn(0u, t); }
      return;
    }
    {
      std::unique_lock<std::mutex> lk(mu_);
      ctx_ = &fn;
      fn_ = [](void* p, unsigned wid, size_t task) {
        (*static_cast<std::remove_reference_t<Fn>*>(p))(wid, task);
      };
      task_count_ = tasks;
      next_task_.store(0, std::memory_order_relaxed);
      done_ = 0;
      generation_++;
    }
    cv_start_.notify_all();
    {
      std::unique_lock<std::mutex> lk(mu_);
      cv_done_.wait(lk, [&]() { return done_ == n_; });
      fn_ = nullptr;
      ctx_ = nullptr;
    }
  }

 private:
  void WorkerLoop(unsigned wid) {
    unsigned seen = 0;
    std::unique_lock<std::mutex> lk(mu_);
    while (true) {
      cv_start_.wait(lk, [&]() { return stop_ || generation_ != seen; });
      if (stop_) { return; }
      seen = generation_;
      auto* fn = fn_;
      void* ctx = ctx_;
      const size_t tasks = task_count_;
      lk.unlock();
      while (true) {
        const size_t t = next_task_.fetch_add(1, std::memory_order_relaxed);
        if (t >= tasks) { break; }
        fn(ctx, wid, t);
      }
      lk.lock();
      done_++;
      if (done_ == n_) { cv_done_.notify_one(); }
    }
  }

  unsigned n_;
  std::vector<std::thread> workers_;
  std::mutex mu_;
  std::condition_variable cv_start_;
  std::condition_variable cv_done_;
  bool stop_ = false;
  unsigned generation_ = 0;
  size_t task_count_ = 0;
  std::atomic<size_t> next_task_{0};
  void (*fn_)(void*, unsigned, size_t) = nullptr;
  void* ctx_ = nullptr;
  unsigned done_ = 0;
};

template <typename Fn>
void ParallelForMorsels(size_t rows, ThreadPool& pool, Fn&& fn) {
  if (rows == 0) { return; }
  const unsigned nt = pool.threads();
  const size_t per_thread = (rows + nt - 1) / nt;
  const size_t chunk = std::min<size_t>(1000, std::max<size_t>(1, per_thread));
  const size_t tasks = (rows + chunk - 1) / chunk;
  pool.Run(tasks, [&](unsigned wid, size_t task) {
    const size_t begin = task * chunk;
    const size_t end = std::min(rows, begin + chunk);
    fn(wid, begin, end);
  });
}

struct Topic {
  int32_t id = 0;
  std::string pattern;
  std::string regex;
};

struct Blocklist {
  int32_t id = 0;
  std::string host_pattern;
  std::string regex;
};

struct HnRow {
  int32_t id = 0;
  int32_t parent = 0;
  int32_t score = 0;
  int32_t descendants = 0;
  int16_t deleted = 0;
  int16_t type = 0;
  uint8_t nulls = 0;
  std::string by;
  std::string text;
  std::string title;
  std::string url;
};

struct Data {
  std::vector<Topic> topics;
  std::vector<Blocklist> blocklists;
  std::vector<HnRow> rows;
};

struct PatternTuple {
  int32_t id = 0;
  std::string_view pattern;
  std::string_view regex;
};

struct BuildState {
  std::vector<PatternTuple> tuples;
  hs_database_t* db = nullptr;

  BuildState() = default;
  BuildState(const BuildState&) = delete;
  BuildState& operator=(const BuildState&) = delete;
  BuildState(BuildState&& other) noexcept
      : tuples(std::move(other.tuples)), db(other.db) {
    other.db = nullptr;
  }
  BuildState& operator=(BuildState&& other) noexcept {
    if (this != &other) {
      if (db) { hs_free_database(db); }
      tuples = std::move(other.tuples);
      db = other.db;
      other.db = nullptr;
    }
    return *this;
  }
  ~BuildState() {
    if (db) { hs_free_database(db); }
  }
};

void CompileBuildState(BuildState& state) {
  if (state.tuples.empty()) { Die("cannot compile an empty pattern table"); }
  std::vector<const char*> exprs;
  exprs.reserve(state.tuples.size());
  for (const auto& t : state.tuples) { exprs.push_back(t.regex.data()); }
  std::vector<unsigned> flags(state.tuples.size(), kPatternFlags);
  std::vector<unsigned> ids(state.tuples.size());
  std::iota(ids.begin(), ids.end(), 0u);
  hs_compile_error_t* err = nullptr;
  const hs_error_t rc = hs_compile_multi(
      exprs.data(), flags.data(), ids.data(),
      static_cast<unsigned>(exprs.size()), HS_MODE_BLOCK, nullptr, &state.db, &err);
  if (rc != HS_SUCCESS) {
    std::string msg = "Hyperscan compile failed";
    if (err) {
      msg += ": ";
      msg += err->message;
      if (err->expression >= 0) {
        msg += " (pattern index " + std::to_string(err->expression) + ")";
      }
      hs_free_compile_error(err);
    }
    Die(msg);
  }
}

class Scratch {
 public:
  explicit Scratch(hs_database_t* db) {
    if (hs_alloc_scratch(db, &scratch_) != HS_SUCCESS) {
      Die("hs_alloc_scratch failed");
    }
  }
  Scratch(const Scratch&) = delete;
  Scratch& operator=(const Scratch&) = delete;
  ~Scratch() {
    if (scratch_) { hs_free_scratch(scratch_); }
  }
  hs_scratch_t* get() const { return scratch_; }

 private:
  hs_scratch_t* scratch_ = nullptr;
};

struct CollectCtx {
  std::vector<uint32_t>* out;
};

int OnMatchCollect(unsigned id, unsigned long long, unsigned long long, unsigned,
                   void* ctx) {
  static_cast<CollectCtx*>(ctx)->out->push_back(id);
  return 0;
}

struct StopCtx {
  bool matched = false;
};

int OnMatchStop(unsigned, unsigned long long, unsigned long long, unsigned, void* ctx) {
  static_cast<StopCtx*>(ctx)->matched = true;
  return 1;
}

void ScanAll(hs_database_t* db, hs_scratch_t* scratch, std::string_view text,
             std::vector<uint32_t>& out) {
  out.clear();
  CollectCtx ctx{&out};
  const hs_error_t rc = hs_scan(db, text.data(), static_cast<unsigned>(text.size()),
                                0, scratch, OnMatchCollect, &ctx);
  if (rc != HS_SUCCESS && rc != HS_SCAN_TERMINATED) {
    Die("hs_scan failed");
  }
}

bool ScanAny(hs_database_t* db, hs_scratch_t* scratch, std::string_view text) {
  StopCtx ctx;
  const hs_error_t rc = hs_scan(db, text.data(), static_cast<unsigned>(text.size()),
                                0, scratch, OnMatchStop, &ctx);
  if (rc != HS_SUCCESS && rc != HS_SCAN_TERMINATED) {
    Die("hs_scan failed");
  }
  return ctx.matched;
}

std::string ReadFieldString(csv::CSVField field, bool& is_null) {
  std::string value = field.get<std::string>();
  is_null = value.empty();
  return value;
}

std::vector<Topic> ReadTopics(const fs::path& path) {
  std::vector<Topic> out;
  csv::CSVReader reader(path.string());
  for (auto& row : reader) {
    Topic t;
    t.id = row["topic_id"].get<int32_t>();
    t.pattern = row["pattern"].get<std::string>();
    t.regex = row["regex"].get<std::string>();
    out.push_back(std::move(t));
  }
  return out;
}

std::vector<Blocklist> ReadBlocklists(const fs::path& path) {
  std::vector<Blocklist> out;
  csv::CSVReader reader(path.string());
  for (auto& row : reader) {
    Blocklist b;
    b.id = row["block_id"].get<int32_t>();
    b.host_pattern = row["host_pattern"].get<std::string>();
    b.regex = row["regex"].get<std::string>();
    out.push_back(std::move(b));
  }
  return out;
}

std::vector<HnRow> ReadHackernews(const fs::path& path) {
  std::vector<HnRow> rows;
  rows.reserve(3886492);
  csv::CSVReader reader(path.string());
  for (auto& row : reader) {
    HnRow r;
    r.id = row["id"].get<int32_t>();
    r.deleted = row["deleted"].get<int16_t>();
    r.type = row["type"].get<int16_t>();
    r.parent = row["parent"].get<int32_t>();
    r.score = row["score"].get<int32_t>();
    r.descendants = row["descendants"].get<int32_t>();

    bool is_null = false;
    r.by = ReadFieldString(row["by"], is_null);
    if (is_null) { r.nulls |= kByNull; }
    r.text = ReadFieldString(row["text"], is_null);
    if (is_null) { r.nulls |= kTextNull; }
    r.title = ReadFieldString(row["title"], is_null);
    if (is_null) { r.nulls |= kTitleNull; }
    r.url = ReadFieldString(row["url"], is_null);
    if (is_null) { r.nulls |= kUrlNull; }

    rows.push_back(std::move(r));
  }
  return rows;
}

Data LoadData(const fs::path& hackernews_path, const fs::path& topics_path,
              const fs::path& blocklists_path) {
  Data data;
  data.topics = ReadTopics(topics_path);
  data.blocklists = ReadBlocklists(blocklists_path);
  data.rows = ReadHackernews(hackernews_path);
  return data;
}

BuildState BuildTopics(const Data& data, ThreadPool& pool) {
  BuildState state;
  state.tuples.resize(data.topics.size());
  ParallelForMorsels(data.topics.size(), pool, [&](unsigned, size_t begin, size_t end) {
    for (size_t i = begin; i < end; i++) {
      const auto& src = data.topics[i];
      auto& dst = state.tuples[i];
      dst.id = src.id;
      dst.pattern = src.pattern;
      dst.regex = src.regex;
    }
  });
  CompileBuildState(state);
  return state;
}

struct BlockPattern {
  std::string_view pattern;
  std::string_view regex;
};

std::vector<BlockPattern> BlocklistGroupBy(const Data& data, ThreadPool& pool) {
  const unsigned nt = pool.threads();
  std::vector<std::unordered_map<std::string_view, std::string_view>> fragments(nt);
  ParallelForMorsels(data.blocklists.size(), pool, [&](unsigned wid, size_t begin, size_t end) {
    auto& local = fragments[wid];
    for (size_t i = begin; i < end; i++) {
      const auto& b = data.blocklists[i];
      if (local.find(b.host_pattern) == local.end()) {
        local.emplace(b.host_pattern, b.regex);
      }
    }
  });
  std::unordered_map<std::string_view, std::string_view> merged;
  merged.reserve(data.blocklists.size());
  for (const auto& frag : fragments) {
    for (const auto& kv : frag) { merged.emplace(kv.first, kv.second); }
  }
  std::vector<BlockPattern> out;
  out.reserve(merged.size());
  for (const auto& kv : merged) {
    out.push_back(BlockPattern{kv.first, kv.second});
  }
  return out;
}

BuildState BuildBlocklistPatterns(const std::vector<BlockPattern>& distinct,
                                  ThreadPool& pool) {
  BuildState state;
  state.tuples.resize(distinct.size());
  ParallelForMorsels(distinct.size(), pool, [&](unsigned, size_t begin, size_t end) {
    for (size_t i = begin; i < end; i++) {
      const auto& src = distinct[i];
      auto& dst = state.tuples[i];
      dst.id = 0;
      dst.pattern = src.pattern;
      dst.regex = src.regex;
    }
  });
  CompileBuildState(state);
  return state;
}

struct PatternKey {
  int32_t topic_id = 0;
  std::string_view pattern;
  bool operator==(const PatternKey& o) const noexcept {
    return topic_id == o.topic_id && pattern == o.pattern;
  }
};

struct PatternKeyHash {
  size_t operator()(const PatternKey& k) const noexcept {
    const size_t h1 = std::hash<int32_t>{}(k.topic_id);
    const size_t h2 = std::hash<std::string_view>{}(k.pattern);
    return h1 ^ (h2 + 0x9e3779b97f4a7c15ULL + (h1 << 6) + (h1 >> 2));
  }
};

struct Q1Agg {
  std::unordered_set<int32_t> distinct_having;
  std::unordered_set<int32_t> distinct_story;
  int64_t sum_score = 0;
  int64_t sum_comments = 0;
  int64_t avg_sum = 0;
  int64_t avg_count = 0;
};

struct Q1Group {
  int32_t topic_id = 0;
  std::string_view pattern;
  int64_t having_count = 0;
  int64_t story_count = 0;
  int64_t total_score = 0;
  int64_t total_comments = 0;
  int64_t avg_sum = 0;
  int64_t avg_count = 0;
};

struct Q1Out {
  int32_t topic_id = 0;
  std::string_view pattern;
  int64_t story_count = 0;
  int64_t total_score = 0;
  int64_t total_comments = 0;
  double avg_score = 0.0;
};

std::vector<Q1Group> ProbeGroupQ1(const Data& data, const BuildState& topics,
                                  ThreadPool& pool) {
  const unsigned nt = pool.threads();
  std::vector<std::unique_ptr<Scratch>> scratches;
  scratches.reserve(nt);
  for (unsigned i = 0; i < nt; i++) {
    scratches.emplace_back(std::make_unique<Scratch>(topics.db));
  }
  std::vector<std::vector<uint32_t>> match_buffers(nt);
  std::vector<std::unordered_map<PatternKey, Q1Agg, PatternKeyHash>> fragments(nt);

  ParallelForMorsels(data.rows.size(), pool, [&](unsigned wid, size_t begin, size_t end) {
    auto* scratch = scratches[wid]->get();
    auto& matches = match_buffers[wid];
    auto& local = fragments[wid];
    for (size_t i = begin; i < end; i++) {
      const auto& r = data.rows[i];
      if (!(r.deleted == 0 && (r.type == 1 || r.type == 5) && r.score > 20)) {
        continue;
      }
      if (r.nulls & kTitleNull) { continue; }
      ScanAll(topics.db, scratch, r.title, matches);
      for (uint32_t idx : matches) {
        const auto& pt = topics.tuples[idx];
        Q1Agg& agg = local[PatternKey{pt.id, pt.pattern}];
        agg.distinct_having.insert(r.id);
        agg.distinct_story.insert(r.id);
        agg.sum_score += r.score;
        agg.sum_comments += r.descendants;
        agg.avg_sum += r.score;
        agg.avg_count++;
      }
    }
  });

  std::unordered_map<PatternKey, uint32_t, PatternKeyHash> key_index;
  key_index.reserve(data.topics.size() * 2 + 1);
  std::vector<PatternKey> keys;
  keys.reserve(data.topics.size());
  for (const auto& frag : fragments) {
    for (const auto& kv : frag) {
      const auto [it, inserted] = key_index.emplace(kv.first, static_cast<uint32_t>(keys.size()));
      if (inserted) { keys.push_back(kv.first); }
    }
  }

  std::vector<Q1Group> groups(keys.size());
  ParallelForMorsels(keys.size(), pool, [&](unsigned, size_t begin, size_t end) {
    for (size_t gi = begin; gi < end; gi++) {
      const auto& key = keys[gi];
      std::unordered_set<int32_t> distinct_having;
      std::unordered_set<int32_t> distinct_story;
      int64_t sum_score = 0;
      int64_t sum_comments = 0;
      int64_t avg_sum = 0;
      int64_t avg_count = 0;
      for (const auto& frag : fragments) {
        const auto it = frag.find(key);
        if (it == frag.end()) { continue; }
        const auto& a = it->second;
        distinct_having.insert(a.distinct_having.begin(), a.distinct_having.end());
        distinct_story.insert(a.distinct_story.begin(), a.distinct_story.end());
        sum_score += a.sum_score;
        sum_comments += a.sum_comments;
        avg_sum += a.avg_sum;
        avg_count += a.avg_count;
      }
      Q1Group g;
      g.topic_id = key.topic_id;
      g.pattern = key.pattern;
      g.having_count = static_cast<int64_t>(distinct_having.size());
      g.story_count = static_cast<int64_t>(distinct_story.size());
      g.total_score = sum_score;
      g.total_comments = sum_comments;
      g.avg_sum = avg_sum;
      g.avg_count = avg_count;
      groups[gi] = g;
    }
  });
  return groups;
}

template <typename T, typename Cmp>
std::vector<T> ParallelSortMaterialize(std::vector<std::vector<T>>& fragments,
                                       Cmp cmp, ThreadPool& pool) {
  pool.Run(fragments.size(), [&](unsigned, size_t task) {
    auto& v = fragments[task];
    std::sort(v.begin(), v.end(), cmp);
  });
  std::vector<std::vector<T>> runs;
  runs.reserve(fragments.size());
  for (auto& f : fragments) {
    if (!f.empty()) { runs.push_back(f); }
  }
  while (runs.size() > 1) {
    const size_t pairs = (runs.size() + 1) / 2;
    std::vector<std::vector<T>> next(pairs);
    pool.Run(pairs, [&](unsigned, size_t task) {
      const size_t i = task * 2;
      if (i + 1 < runs.size()) {
        auto& a = runs[i];
        auto& b = runs[i + 1];
        auto& out = next[task];
        out.resize(a.size() + b.size());
        std::merge(a.begin(), a.end(), b.begin(), b.end(), out.begin(), cmp);
      } else {
        next[task] = runs[i];
      }
    });
    runs = next;
  }
  if (runs.empty()) { return {}; }
  return runs[0];
}

std::vector<Q1Out> SelectSortQ1(const std::vector<Q1Group>& groups,
                                ThreadPool& pool) {
  std::vector<std::vector<Q1Out>> fragments(pool.threads());
  ParallelForMorsels(groups.size(), pool, [&](unsigned wid, size_t begin, size_t end) {
    auto& out = fragments[wid];
    for (size_t i = begin; i < end; i++) {
      const auto& g = groups[i];
      if (g.having_count < 10) { continue; }
      Q1Out row;
      row.topic_id = g.topic_id;
      row.pattern = g.pattern;
      row.story_count = g.story_count;
      row.total_score = g.total_score;
      row.total_comments = g.total_comments;
      row.avg_score = g.avg_count
                          ? static_cast<double>(g.avg_sum) /
                                static_cast<double>(g.avg_count)
                          : std::numeric_limits<double>::quiet_NaN();
      out.push_back(row);
    }
  });
  return ParallelSortMaterialize(
      fragments,
      [](const Q1Out& a, const Q1Out& b) {
        if (a.total_score != b.total_score) { return a.total_score > b.total_score; }
        return a.total_comments > b.total_comments;
      },
      pool);
}

struct Q2Out {
  int32_t topic_id = 0;
  int32_t story_id = 0;
  int32_t score = 0;
  uint8_t nulls = 0;
  std::string_view author;
  std::string_view title;
  std::string_view url;
  std::string_view text;
};

std::vector<Q2Out> ProbeSortQ2(const Data& data, const BuildState& topics,
                               const BuildState& blocklists, ThreadPool& pool) {
  const unsigned nt = pool.threads();
  std::vector<std::unique_ptr<Scratch>> topic_scratch;
  std::vector<std::unique_ptr<Scratch>> block_scratch;
  topic_scratch.reserve(nt);
  block_scratch.reserve(nt);
  for (unsigned i = 0; i < nt; i++) {
    topic_scratch.emplace_back(std::make_unique<Scratch>(topics.db));
    block_scratch.emplace_back(std::make_unique<Scratch>(blocklists.db));
  }
  std::vector<std::vector<uint32_t>> match_buffers(nt);
  std::vector<std::vector<Q2Out>> fragments(nt);

  ParallelForMorsels(data.rows.size(), pool, [&](unsigned wid, size_t begin, size_t end) {
    auto* ts = topic_scratch[wid]->get();
    auto* bs = block_scratch[wid]->get();
    auto& matches = match_buffers[wid];
    auto& local = fragments[wid];
    for (size_t i = begin; i < end; i++) {
      const auto& r = data.rows[i];
      if (!(r.deleted == 0 && (r.type == 1 || r.type == 5))) { continue; }
      if (!(r.nulls & kTextNull)) {
        if (ScanAny(blocklists.db, bs, r.text)) { continue; }
      }
      if (r.nulls & kTitleNull) { continue; }
      ScanAll(topics.db, ts, r.title, matches);
      for (uint32_t idx : matches) {
        Q2Out out;
        out.topic_id = topics.tuples[idx].id;
        out.story_id = r.id;
        out.score = r.score;
        out.nulls = r.nulls & (kByNull | kUrlNull | kTextNull);
        out.author = r.by;
        out.title = r.title;
        out.url = r.url;
        out.text = r.text;
        local.push_back(out);
      }
    }
  });

  return ParallelSortMaterialize(
      fragments,
      [](const Q2Out& a, const Q2Out& b) {
        if (a.score != b.score) { return a.score > b.score; }
        if (a.story_id != b.story_id) { return a.story_id < b.story_id; }
        return a.topic_id < b.topic_id;
      },
      pool);
}

struct StoryBuildTuple {
  int32_t id = 0;
  bool title_null = false;
  std::string_view title;
};

struct StoryHashTable {
  static constexpr size_t kPartitions = 64;

  std::vector<StoryBuildTuple> tuples;
  std::vector<std::unordered_map<int32_t, uint32_t>> partitions;
};

inline uint32_t Mix32(uint32_t x) {
  x ^= x >> 16;
  x *= 0x7feb352dU;
  x ^= x >> 15;
  x *= 0x846ca68bU;
  x ^= x >> 16;
  return x;
}

inline size_t StoryPartition(int32_t key) {
  return static_cast<size_t>(Mix32(static_cast<uint32_t>(key))) &
         (StoryHashTable::kPartitions - 1);
}

const StoryBuildTuple* FindStory(const StoryHashTable& table, int32_t key) {
  const auto& part = table.partitions[StoryPartition(key)];
  const auto it = part.find(key);
  if (it == part.end()) { return nullptr; }
  return &table.tuples[it->second];
}

StoryHashTable BuildStoryHashTable(const Data& data, ThreadPool& pool) {
  const unsigned nt = pool.threads();
  std::vector<std::vector<StoryBuildTuple>> fragments(nt);
  ParallelForMorsels(data.rows.size(), pool, [&](unsigned wid, size_t begin, size_t end) {
    auto& local = fragments[wid];
    for (size_t i = begin; i < end; i++) {
      const auto& r = data.rows[i];
      if (!(r.deleted == 0 && (r.type == 1 || r.type == 5))) { continue; }
      StoryBuildTuple t;
      t.id = r.id;
      t.title_null = (r.nulls & kTitleNull) != 0;
      if (!t.title_null) { t.title = r.title; }
      local.push_back(t);
    }
  });

  size_t total = 0;
  for (const auto& f : fragments) { total += f.size(); }
  StoryHashTable table;
  table.tuples.reserve(total);
  for (auto& f : fragments) {
    for (const auto& t : f) { table.tuples.push_back(t); }
  }
  fragments.clear();
  fragments.shrink_to_fit();

  std::vector<std::vector<uint32_t>> part_indices(StoryHashTable::kPartitions);
  for (size_t i = 0; i < table.tuples.size(); i++) {
    const size_t p = StoryPartition(table.tuples[i].id);
    part_indices[p].push_back(static_cast<uint32_t>(i));
  }
  table.partitions.resize(StoryHashTable::kPartitions);
  pool.Run(StoryHashTable::kPartitions, [&](unsigned, size_t task) {
    auto& indices = part_indices[task];
    auto& map = table.partitions[task];
    map.reserve(indices.size() * 2 + 1);
    for (uint32_t idx : indices) {
      map.emplace(table.tuples[idx].id, idx);
    }
  });
  return table;
}

struct Q3Agg {
  std::unordered_set<int32_t> distinct_having_id;
  std::unordered_set<int32_t> distinct_story_parent;
  std::unordered_set<int32_t> distinct_comment_id;
  std::unordered_set<std::string> distinct_commenter;
};

struct Q3Group {
  int32_t topic_id = 0;
  std::string_view pattern;
  int64_t having_count = 0;
  int64_t stories_count = 0;
  int64_t comments_count = 0;
  int64_t commenters_count = 0;
};

struct Q3Out {
  int32_t topic_id = 0;
  std::string_view pattern;
  int64_t stories_mentioning_topic = 0;
  int64_t on_topic_comments = 0;
  int64_t unique_commenters = 0;
};

std::vector<Q3Group> ProbeGroupQ3(const Data& data, const BuildState& topics,
                                  const StoryHashTable& stories, ThreadPool& pool) {
  const unsigned nt = pool.threads();
  std::vector<std::unique_ptr<Scratch>> scratches;
  scratches.reserve(nt);
  for (unsigned i = 0; i < nt; i++) {
    scratches.emplace_back(std::make_unique<Scratch>(topics.db));
  }
  std::vector<std::vector<uint32_t>> title_matches(nt);
  std::vector<std::vector<uint32_t>> text_matches(nt);
  std::vector<std::unordered_map<PatternKey, Q3Agg, PatternKeyHash>> fragments(nt);

  ParallelForMorsels(data.rows.size(), pool, [&](unsigned wid, size_t begin, size_t end) {
    auto* scratch = scratches[wid]->get();
    auto& tm = title_matches[wid];
    auto& cm = text_matches[wid];
    auto& local = fragments[wid];
    for (size_t i = begin; i < end; i++) {
      const auto& r = data.rows[i];
      if (!(r.deleted == 0 && r.type == 2)) { continue; }
      const StoryBuildTuple* story = FindStory(stories, r.parent);
      if (!story) { continue; }
      if (story->title_null || (r.nulls & kTextNull)) { continue; }
      ScanAll(topics.db, scratch, story->title, tm);
      if (tm.empty()) { continue; }
      ScanAll(topics.db, scratch, r.text, cm);
      if (cm.empty()) { continue; }
      std::sort(tm.begin(), tm.end());
      tm.erase(std::unique(tm.begin(), tm.end()), tm.end());
      std::sort(cm.begin(), cm.end());
      cm.erase(std::unique(cm.begin(), cm.end()), cm.end());
      size_t a = 0;
      size_t b = 0;
      while (a < tm.size() && b < cm.size()) {
        if (tm[a] < cm[b]) {
          a++;
        } else if (cm[b] < tm[a]) {
          b++;
        } else {
          const auto& pt = topics.tuples[tm[a]];
          Q3Agg& agg = local[PatternKey{pt.id, pt.pattern}];
          agg.distinct_having_id.insert(r.id);
          agg.distinct_story_parent.insert(r.parent);
          agg.distinct_comment_id.insert(r.id);
          if (!(r.nulls & kByNull)) { agg.distinct_commenter.insert(r.by); }
          a++;
          b++;
        }
      }
    }
  });

  std::unordered_map<PatternKey, uint32_t, PatternKeyHash> key_index;
  key_index.reserve(data.topics.size() * 2 + 1);
  std::vector<PatternKey> keys;
  keys.reserve(data.topics.size());
  for (const auto& frag : fragments) {
    for (const auto& kv : frag) {
      const auto [it, inserted] = key_index.emplace(kv.first, static_cast<uint32_t>(keys.size()));
      if (inserted) { keys.push_back(kv.first); }
    }
  }

  std::vector<Q3Group> groups(keys.size());
  ParallelForMorsels(keys.size(), pool, [&](unsigned, size_t begin, size_t end) {
    for (size_t gi = begin; gi < end; gi++) {
      const auto& key = keys[gi];
      std::unordered_set<int32_t> having_id;
      std::unordered_set<int32_t> story_parent;
      std::unordered_set<int32_t> comment_id;
      std::unordered_set<std::string> commenter;
      for (const auto& frag : fragments) {
        const auto it = frag.find(key);
        if (it == frag.end()) { continue; }
        const auto& a = it->second;
        having_id.insert(a.distinct_having_id.begin(), a.distinct_having_id.end());
        story_parent.insert(a.distinct_story_parent.begin(), a.distinct_story_parent.end());
        comment_id.insert(a.distinct_comment_id.begin(), a.distinct_comment_id.end());
        commenter.insert(a.distinct_commenter.begin(), a.distinct_commenter.end());
      }
      Q3Group g;
      g.topic_id = key.topic_id;
      g.pattern = key.pattern;
      g.having_count = static_cast<int64_t>(having_id.size());
      g.stories_count = static_cast<int64_t>(story_parent.size());
      g.comments_count = static_cast<int64_t>(comment_id.size());
      g.commenters_count = static_cast<int64_t>(commenter.size());
      groups[gi] = g;
    }
  });
  return groups;
}

std::vector<Q3Out> SelectSortQ3(const std::vector<Q3Group>& groups,
                                ThreadPool& pool) {
  std::vector<std::vector<Q3Out>> fragments(pool.threads());
  ParallelForMorsels(groups.size(), pool, [&](unsigned wid, size_t begin, size_t end) {
    auto& out = fragments[wid];
    for (size_t i = begin; i < end; i++) {
      const auto& g = groups[i];
      if (g.having_count < 5) { continue; }
      Q3Out row;
      row.topic_id = g.topic_id;
      row.pattern = g.pattern;
      row.stories_mentioning_topic = g.stories_count;
      row.on_topic_comments = g.comments_count;
      row.unique_commenters = g.commenters_count;
      out.push_back(row);
    }
  });
  return ParallelSortMaterialize(
      fragments,
      [](const Q3Out& a, const Q3Out& b) {
        return a.on_topic_comments > b.on_topic_comments;
      },
      pool);
}

void AppendInt(std::string& out, int64_t v) {
  char buf[32];
  const auto res = std::to_chars(buf, buf + sizeof(buf), v);
  out.append(buf, res.ptr);
}

void AppendDouble(std::string& out, double v) {
  char buf[64];
  const auto res = std::to_chars(buf, buf + sizeof(buf), v);
  const std::string_view s(buf, res.ptr);
  out.append(s);
  if (s.find_first_of(".eE") == std::string_view::npos) { out.append(".0"); }
}

void AppendField(std::string& out, std::string_view value, bool is_null) {
  if (is_null) {
    out.append("NULL");
    return;
  }
  bool quote = value.empty();
  for (char c : value) {
    if (c == ',' || c == '"' || c == '\n' || c == '\r') {
      quote = true;
      break;
    }
  }
  if (!quote) {
    out.append(value.data(), value.size());
    return;
  }
  out.push_back('"');
  for (char c : value) {
    if (c == '"') { out.push_back('"'); }
    out.push_back(c);
  }
  out.push_back('"');
}

void AppendQ1Row(std::string& out, const Q1Out& r) {
  AppendInt(out, r.topic_id);
  out.push_back(',');
  AppendField(out, r.pattern, false);
  out.push_back(',');
  AppendInt(out, r.story_count);
  out.push_back(',');
  AppendInt(out, r.total_score);
  out.push_back(',');
  AppendInt(out, r.total_comments);
  out.push_back(',');
  AppendDouble(out, r.avg_score);
  out.push_back('\n');
}

void AppendQ2Row(std::string& out, const Q2Out& r) {
  AppendInt(out, r.topic_id);
  out.push_back(',');
  AppendInt(out, r.story_id);
  out.push_back(',');
  AppendField(out, r.author, (r.nulls & kByNull) != 0);
  out.push_back(',');
  AppendField(out, r.title, false);
  out.push_back(',');
  AppendField(out, r.url, (r.nulls & kUrlNull) != 0);
  out.push_back(',');
  AppendField(out, r.text, (r.nulls & kTextNull) != 0);
  out.push_back(',');
  AppendInt(out, r.score);
  out.push_back('\n');
}

void AppendQ3Row(std::string& out, const Q3Out& r) {
  AppendInt(out, r.topic_id);
  out.push_back(',');
  AppendField(out, r.pattern, false);
  out.push_back(',');
  AppendInt(out, r.stories_mentioning_topic);
  out.push_back(',');
  AppendInt(out, r.on_topic_comments);
  out.push_back(',');
  AppendInt(out, r.unique_commenters);
  out.push_back('\n');
}

constexpr std::string_view kHeaderQ1 =
    "topic_id,pattern,story_count,total_score,total_comments,avg_score\n";
constexpr std::string_view kHeaderQ2 =
    "topic_id,story_id,author,title,url,text,score\n";
constexpr std::string_view kHeaderQ3 =
    "topic_id,pattern,stories_mentioning_topic,on_topic_comments,unique_commenters\n";

template <typename Row, typename AppendFn>
void OutputPipeline(const std::vector<Row>& rows, ThreadPool& pool,
                    std::string_view header, AppendFn&& append) {
  std::fwrite(header.data(), 1, header.size(), g_sink);
  ParallelForMorsels(rows.size(), pool, [&](unsigned, size_t begin, size_t end) {
    std::string buffer;
    buffer.reserve(1024);
    for (size_t i = begin; i < end; i++) { append(buffer, rows[i]); }
    if (!buffer.empty()) {
      std::fwrite(buffer.data(), 1, buffer.size(), g_sink);
    }
  });
  std::fflush(g_sink);
}

template <typename Row, typename AppendFn>
void EmitFile(const fs::path& path, const std::vector<Row>& rows,
              std::string_view header, AppendFn&& append) {
  std::ofstream out(path, std::ios::binary);
  if (!out) { Die("cannot open output file: " + path.string()); }
  out.write(header.data(), static_cast<std::streamsize>(header.size()));
  std::string buffer;
  buffer.reserve(1 << 20);
  for (const auto& row : rows) {
    append(buffer, row);
    if (buffer.size() >= (1u << 20)) {
      out.write(buffer.data(), static_cast<std::streamsize>(buffer.size()));
      buffer.clear();
    }
  }
  if (!buffer.empty()) {
    out.write(buffer.data(), static_cast<std::streamsize>(buffer.size()));
  }
}

size_t ExecuteQuery1(const Data& data, ThreadPool& pool,
                     std::vector<Q1Out>* keep) {
  BuildState topics = BuildTopics(data, pool);
  std::vector<Q1Group> groups = ProbeGroupQ1(data, topics, pool);
  std::vector<Q1Out> sorted = SelectSortQ1(groups, pool);
  OutputPipeline(sorted, pool, kHeaderQ1, AppendQ1Row);
  const size_t rows = sorted.size();
  if (keep) { *keep = std::move(sorted); }
  return rows;
}

size_t ExecuteQuery2(const Data& data, ThreadPool& pool,
                     std::vector<Q2Out>* keep) {
  BuildState topics = BuildTopics(data, pool);
  std::vector<BlockPattern> distinct = BlocklistGroupBy(data, pool);
  BuildState blocklists = BuildBlocklistPatterns(distinct, pool);
  std::vector<Q2Out> sorted = ProbeSortQ2(data, topics, blocklists, pool);
  OutputPipeline(sorted, pool, kHeaderQ2, AppendQ2Row);
  const size_t rows = sorted.size();
  if (keep) { *keep = std::move(sorted); }
  return rows;
}

size_t ExecuteQuery3(const Data& data, ThreadPool& pool,
                     std::vector<Q3Out>* keep) {
  BuildState topics = BuildTopics(data, pool);
  StoryHashTable stories = BuildStoryHashTable(data, pool);
  std::vector<Q3Group> groups = ProbeGroupQ3(data, topics, stories, pool);
  std::vector<Q3Out> sorted = SelectSortQ3(groups, pool);
  OutputPipeline(sorted, pool, kHeaderQ3, AppendQ3Row);
  const size_t rows = sorted.size();
  if (keep) { *keep = std::move(sorted); }
  return rows;
}

long long RowCountOf(size_t v) { return static_cast<long long>(v); }

void PrintSummary(const char* name, long long rows, std::vector<double> runs_ms) {
  std::vector<double> sorted = runs_ms;
  std::sort(sorted.begin(), sorted.end());
  const double median = sorted[sorted.size() / 2];
  std::fprintf(stderr, "%s: rows=%lld median=%.3f ms", name, rows, median);
  if (median > 0.0) { std::fprintf(stderr, " qps=%.2f", 1000.0 / median); }
  std::fprintf(stderr, " runs_ms=[");
  for (size_t i = 0; i < runs_ms.size(); i++) {
    std::fprintf(stderr, "%s%.3f", i ? "," : "", runs_ms[i]);
  }
  std::fprintf(stderr, "]\n");
}

struct Options {
  fs::path hackernews =
      "reproducibility/reproducibility/dataset/hackernews.csv";
  fs::path topics =
      "reproducibility/reproducibility/hyperscan/topics_hyperscan.csv";
  fs::path blocklists =
      "reproducibility/reproducibility/hyperscan/blocklists_hyperscan.csv";
  unsigned threads = std::thread::hardware_concurrency();
  int warmup = 2;
  int runs = 5;
  std::string query = "all";
  fs::path emit_dir;
};

void PrintUsage() {
  std::fprintf(
      stderr,
      "usage: hyperscan_wildcard_join [options]\n"
      "  --data FILE        hackernews.csv path\n"
      "  --topics FILE      topics_hyperscan.csv path\n"
      "  --blocklists FILE  blocklists_hyperscan.csv path\n"
      "  --threads N        worker threads (default: hardware concurrency)\n"
      "  --warmup N         untimed warmup runs per query (default: 2)\n"
      "  --runs N           timed runs per query (default: 5)\n"
      "  --query NAME       all, 1, 2 or 3 (default: all)\n"
      "  --emit DIR         write result CSVs into DIR after timing\n"
      "  -h, --help         this\n");
}

int ParseNonNegativeInt(const char* s, const char* flag) {
  char* end = nullptr;
  const long v = std::strtol(s, &end, 10);
  if (end == s || *end != '\0' || v < 0 || v > 100000) {
    Die(std::string(flag) + " wants a non-negative integer");
  }
  return static_cast<int>(v);
}

int ParsePositiveInt(const char* s, const char* flag) {
  const int v = ParseNonNegativeInt(s, flag);
  if (v == 0) { Die(std::string(flag) + " wants a positive integer"); }
  return v;
}

Options ParseArgs(int argc, char** argv) {
  Options o;
  for (int i = 1; i < argc; i++) {
    const std::string arg = argv[i];
    auto next = [&]() -> const char* {
      if (i + 1 >= argc) { Die(arg + " wants a value"); }
      return argv[++i];
    };
    if (arg == "-h" || arg == "--help") {
      PrintUsage();
      std::exit(0);
    } else if (arg == "--data") {
      o.hackernews = next();
    } else if (arg == "--topics") {
      o.topics = next();
    } else if (arg == "--blocklists") {
      o.blocklists = next();
    } else if (arg == "--threads") {
      o.threads = static_cast<unsigned>(ParsePositiveInt(next(), "--threads"));
    } else if (arg == "--warmup") {
      o.warmup = ParseNonNegativeInt(next(), "--warmup");
    } else if (arg == "--runs") {
      o.runs = ParsePositiveInt(next(), "--runs");
    } else if (arg == "--query") {
      o.query = next();
    } else if (arg == "--emit") {
      o.emit_dir = next();
    } else {
      Die("unknown argument: " + arg);
    }
  }
  if (o.query != "all" && o.query != "1" && o.query != "2" && o.query != "3") {
    Die("--query must be all, 1, 2 or 3");
  }
  if (o.threads == 0) { o.threads = 1; }
  return o;
}

bool WantQuery(const Options& o, int n) {
  return o.query == "all" || o.query == std::to_string(n);
}

}  // namespace

int main(int argc, char** argv) {
  const Options opt = ParseArgs(argc, argv);
  for (const auto* p : {&opt.hackernews, &opt.topics, &opt.blocklists}) {
    if (!fs::exists(*p)) { Die("file not found: " + p->string()); }
  }

  g_sink = std::fopen("/dev/null", "wb");
  if (!g_sink) { Die("could not open /dev/null"); }
  std::setvbuf(g_sink, nullptr, _IOFBF, 1 << 16);

  const auto load_t0 = std::chrono::steady_clock::now();
  Data data = LoadData(opt.hackernews, opt.topics, opt.blocklists);
  std::fprintf(stderr, "loaded %zu hackernews rows in %.3f s\n", data.rows.size(),
               SecondsSince(load_t0));

  ThreadPool pool(opt.threads);
  std::fprintf(stderr, "threads=%u warmup=%d runs=%d\n", opt.threads,
               opt.warmup, opt.runs);

  if (!opt.emit_dir.empty()) { fs::create_directories(opt.emit_dir); }

  if (WantQuery(opt, 1)) {
    long long rows = 0;
    std::vector<double> ms;
    for (int i = 0; i < opt.warmup; i++) { ExecuteQuery1(data, pool, nullptr); }
    ms.reserve(static_cast<size_t>(opt.runs));
    for (int i = 0; i < opt.runs; i++) {
      const auto t0 = std::chrono::steady_clock::now();
      const size_t n = ExecuteQuery1(data, pool, nullptr);
      ms.push_back(std::chrono::duration<double, std::milli>(
                       std::chrono::steady_clock::now() - t0)
                       .count());
      rows = RowCountOf(n);
    }
    PrintSummary("query1", rows, ms);
    if (!opt.emit_dir.empty()) {
      std::vector<Q1Out> result;
      ExecuteQuery1(data, pool, &result);
      EmitFile(opt.emit_dir / "hyperscan_join1.csv", result, kHeaderQ1, AppendQ1Row);
    }
  }

  if (WantQuery(opt, 2)) {
    long long rows = 0;
    std::vector<double> ms;
    for (int i = 0; i < opt.warmup; i++) { ExecuteQuery2(data, pool, nullptr); }
    ms.reserve(static_cast<size_t>(opt.runs));
    for (int i = 0; i < opt.runs; i++) {
      const auto t0 = std::chrono::steady_clock::now();
      const size_t n = ExecuteQuery2(data, pool, nullptr);
      ms.push_back(std::chrono::duration<double, std::milli>(
                       std::chrono::steady_clock::now() - t0)
                       .count());
      rows = RowCountOf(n);
    }
    PrintSummary("query2", rows, ms);
    if (!opt.emit_dir.empty()) {
      std::vector<Q2Out> result;
      ExecuteQuery2(data, pool, &result);
      EmitFile(opt.emit_dir / "hyperscan_join2.csv", result, kHeaderQ2, AppendQ2Row);
    }
  }

  if (WantQuery(opt, 3)) {
    long long rows = 0;
    std::vector<double> ms;
    for (int i = 0; i < opt.warmup; i++) { ExecuteQuery3(data, pool, nullptr); }
    ms.reserve(static_cast<size_t>(opt.runs));
    for (int i = 0; i < opt.runs; i++) {
      const auto t0 = std::chrono::steady_clock::now();
      const size_t n = ExecuteQuery3(data, pool, nullptr);
      ms.push_back(std::chrono::duration<double, std::milli>(
                       std::chrono::steady_clock::now() - t0)
                       .count());
      rows = RowCountOf(n);
    }
    PrintSummary("query3", rows, ms);
    if (!opt.emit_dir.empty()) {
      std::vector<Q3Out> result;
      ExecuteQuery3(data, pool, &result);
      EmitFile(opt.emit_dir / "hyperscan_join3.csv", result, kHeaderQ3, AppendQ3Row);
    }
  }

  std::fclose(g_sink);
  return 0;
}
