// Generic Hyperscan microbenchmark: count matches of a regex pattern table
// against a text table. The text CSV is the same file used by the SQL engines;
// the pattern CSV is the same pattern table with an added regex column.
//
// Build: g++ -O3 -march=native -std=c++20 \
//   -Ireproducibility/third_party/csv-parser hyperscan_microbench.cc \
//   -lhs -lpthread -o hyperscan_microbench

#include "csv.h"

#include <hs/hs.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <mutex>
#include <numeric>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

[[noreturn]] void Die(std::string_view msg) {
  std::fprintf(stderr, "!! %.*s\n", static_cast<int>(msg.size()), msg.data());
  std::exit(2);
}

double SecondsSince(std::chrono::steady_clock::time_point t0) {
  return std::chrono::duration<double>(
             std::chrono::steady_clock::now() - t0)
      .count();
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

std::vector<std::string> LoadTexts(const std::string& path) {
  std::vector<std::string> texts;
  csv::CSVReader reader(path);
  for (auto& row : reader) {
    texts.push_back(row["body"].get<std::string>());
  }
  return texts;
}

std::vector<std::string> LoadPatternRegexes(const std::string& path) {
  std::vector<std::string> regexes;
  csv::CSVReader reader(path);
  for (auto& row : reader) {
    regexes.push_back(row["regex"].get<std::string>());
  }
  return regexes;
}

struct CountCtx {
  uint64_t* count;
};

int OnMatchCount(unsigned, unsigned long long, unsigned long long, unsigned,
                 void* ctx) {
  static_cast<CountCtx*>(ctx)->count[0]++;
  return 0;
}

struct Scratch {
  hs_scratch_t* scratch = nullptr;
  explicit Scratch(hs_database_t* db) {
    if (hs_alloc_scratch(db, &scratch) != HS_SUCCESS) {
      Die("hs_alloc_scratch failed");
    }
  }
  Scratch(const Scratch&) = delete;
  Scratch& operator=(const Scratch&) = delete;
  ~Scratch() {
    if (scratch) { hs_free_scratch(scratch); }
  }
};

uint64_t Execute(const std::vector<std::string>& texts,
                 const std::vector<const char*>& exprs,
                 ThreadPool& pool) {
  const unsigned nt = pool.threads();
  std::vector<unsigned> flags(exprs.size(),
                              HS_FLAG_DOTALL | HS_FLAG_UTF8 |
                                  HS_FLAG_SINGLEMATCH);
  std::vector<unsigned> ids(exprs.size());
  std::iota(ids.begin(), ids.end(), 0u);
  hs_compile_error_t* err = nullptr;
  hs_database_t* db = nullptr;
  const hs_error_t rc =
      hs_compile_multi(exprs.data(), flags.data(), ids.data(),
                       static_cast<unsigned>(exprs.size()), HS_MODE_BLOCK,
                       nullptr, &db, &err);
  if (rc != HS_SUCCESS) {
    std::string msg = "Hyperscan compile failed";
    if (err) {
      msg += ": ";
      msg += err->message;
      hs_free_compile_error(err);
    }
    Die(msg);
  }

  std::vector<Scratch*> scratches(nt, nullptr);
  std::vector<uint64_t> counts(nt, 0);
  for (unsigned i = 0; i < nt; i++) { scratches[i] = new Scratch(db); }

  pool.Run(texts.size(), [&](unsigned wid, size_t task) {
    const auto& text = texts[task];
    CountCtx ctx{&counts[wid]};
    const hs_error_t scan_rc =
        hs_scan(db, text.data(), static_cast<unsigned>(text.size()), 0,
                scratches[wid]->scratch, OnMatchCount, &ctx);
    if (scan_rc != HS_SUCCESS && scan_rc != HS_SCAN_TERMINATED) {
      Die("hs_scan failed");
    }
  });

  uint64_t total = 0;
  for (auto c : counts) { total += c; }
  for (auto* s : scratches) { delete s; }
  hs_free_database(db);
  return total;
}

}  // namespace

int main(int argc, char** argv) {
  std::string texts_path;
  std::string patterns_path;
  unsigned threads = 1;
  int warmup = 0;
  int runs = 1;

  for (int i = 1; i < argc; i++) {
    std::string_view arg = argv[i];
    auto next = [&]() -> std::string {
      if (++i >= argc) { Die("missing argument value"); }
      return argv[i];
    };
    if (arg == "--texts") {
      texts_path = next();
    } else if (arg == "--patterns") {
      patterns_path = next();
    } else if (arg == "--threads") {
      threads = static_cast<unsigned>(std::stoul(next()));
    } else if (arg == "--warmup") {
      warmup = std::stoi(next());
    } else if (arg == "--runs") {
      runs = std::stoi(next());
    } else {
      Die("unknown argument: " + std::string(arg));
    }
  }
  if (texts_path.empty() || patterns_path.empty()) {
    Die("usage: hyperscan_microbench --texts FILE --patterns FILE [--threads N] [--warmup N] [--runs N]");
  }
  if (runs < 1) { Die("--runs must be >= 1"); }

  const auto load_t0 = std::chrono::steady_clock::now();
  auto texts = LoadTexts(texts_path);
  auto regexes = LoadPatternRegexes(patterns_path);
  std::fprintf(stderr, "loaded %zu texts, %zu patterns in %.3f s\n",
               texts.size(), regexes.size(), SecondsSince(load_t0));
  if (regexes.empty()) { Die("pattern table is empty"); }

  std::vector<const char*> exprs;
  exprs.reserve(regexes.size());
  for (const auto& r : regexes) { exprs.push_back(r.c_str()); }

  ThreadPool pool(threads);
  uint64_t matches = 0;
  for (int i = 0; i < warmup; i++) {
    matches = Execute(texts, exprs, pool);
  }
  std::vector<double> ms;
  ms.reserve(static_cast<size_t>(runs));
  for (int i = 0; i < runs; i++) {
    const auto t0 = std::chrono::steady_clock::now();
    matches = Execute(texts, exprs, pool);
    ms.push_back(
        std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - t0)
            .count());
  }

  auto sorted = ms;
  std::sort(sorted.begin(), sorted.end());
  const double median = sorted[sorted.size() / 2];
  std::fprintf(stderr, "microbench: rows=%llu median=%.3f ms",
               static_cast<unsigned long long>(matches), median);
  if (median > 0.0) {
    std::fprintf(stderr, " qps=%.2f", 1000.0 / median);
  }
  std::fprintf(stderr, " runs_ms=[");
  for (size_t i = 0; i < ms.size(); i++) {
    std::fprintf(stderr, "%s%.3f", i ? "," : "", ms[i]);
  }
  std::fprintf(stderr, "]\n");
  return 0;
}
