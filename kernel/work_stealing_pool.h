/*
 *  yosys-dev -- Phoenix SOTA v2 Wave Y1 (M9 / PAR-01, PAR-03)
 *
 *  Lock-free Chase-Lev circular atomic work-stealing deque, deterministic
 *  parallel_for / parallel_reduce WorkStealingPool (-j 1..128), and
 *  64-shard cache-line-padded ShardedIdInterner with deterministic barrier IDs.
 */

#ifndef PHOENIX_WORK_STEALING_POOL_H
#define PHOENIX_WORK_STEALING_POOL_H

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace Yosys {
namespace Phoenix {

// Lock-free Chase-Lev dynamic circular work-stealing deque (owner: push/pop, thieves: steal)
template <typename T>
class ChaseLevDeque {
public:
	explicit ChaseLevDeque(size_t initial_pow2 = 1024) {
		size_t cap = 16;
		while (cap < initial_pow2) cap <<= 1;
		buf_ = std::make_unique<Ring>(cap);
		active_.store(buf_.get(), std::memory_order_relaxed);
	}

	~ChaseLevDeque() = default;

	ChaseLevDeque(const ChaseLevDeque &) = delete;
	ChaseLevDeque &operator=(const ChaseLevDeque &) = delete;

	void push(T item) {
		int64_t b = bottom_.load(std::memory_order_relaxed);
		int64_t t = top_.load(std::memory_order_acquire);
		Ring *r = active_.load(std::memory_order_relaxed);
		if (b - t > static_cast<int64_t>(r->cap) - 1) {
			r = grow(r, b, t);
		}
		r->data[static_cast<size_t>(b) & r->mask].store(item, std::memory_order_relaxed);
		std::atomic_thread_fence(std::memory_order_release);
		bottom_.store(b + 1, std::memory_order_relaxed);
	}

	bool pop(T &out) {
		int64_t b = bottom_.load(std::memory_order_relaxed) - 1;
		Ring *r = active_.load(std::memory_order_relaxed);
		bottom_.store(b, std::memory_order_relaxed);
		std::atomic_thread_fence(std::memory_order_seq_cst);
		int64_t t = top_.load(std::memory_order_relaxed);
		if (t <= b) {
			out = r->data[static_cast<size_t>(b) & r->mask].load(std::memory_order_relaxed);
			if (t == b) {
				if (!top_.compare_exchange_strong(t, t + 1, std::memory_order_seq_cst, std::memory_order_relaxed)) {
					bottom_.store(b + 1, std::memory_order_relaxed);
					return false;
				}
				bottom_.store(b + 1, std::memory_order_relaxed);
			}
			return true;
		} else {
			bottom_.store(b + 1, std::memory_order_relaxed);
			return false;
		}
	}

	bool steal(T &out) {
		int64_t t = top_.load(std::memory_order_acquire);
		std::atomic_thread_fence(std::memory_order_seq_cst);
		int64_t b = bottom_.load(std::memory_order_acquire);
		if (t < b) {
			Ring *r = active_.load(std::memory_order_consume);
			out = r->data[static_cast<size_t>(t) & r->mask].load(std::memory_order_relaxed);
			if (!top_.compare_exchange_strong(t, t + 1, std::memory_order_seq_cst, std::memory_order_relaxed))
				return false;
			return true;
		}
		return false;
	}

private:
	struct Ring {
		size_t cap;
		size_t mask;
		std::vector<std::atomic<T>> data;
		explicit Ring(size_t c) : cap(c), mask(c - 1), data(c) {}
	};

	Ring *grow(Ring *old_r, int64_t b, int64_t t) {
		auto next = std::make_unique<Ring>(old_r->cap * 2);
		for (int64_t i = t; i < b; ++i) {
			next->data[static_cast<size_t>(i) & next->mask].store(
				old_r->data[static_cast<size_t>(i) & old_r->mask].load(std::memory_order_relaxed),
				std::memory_order_relaxed);
		}
		Ring *ptr = next.get();
		retired_.push_back(std::move(buf_));
		buf_ = std::move(next);
		active_.store(ptr, std::memory_order_release);
		return ptr;
	}

	alignas(64) std::atomic<int64_t> top_{0};
	alignas(64) std::atomic<int64_t> bottom_{0};
	alignas(64) std::atomic<Ring*> active_{nullptr};
	std::unique_ptr<Ring> buf_;
	std::vector<std::unique_ptr<Ring>> retired_;
};

// Deterministic work-stealing execution pool supporting arbitrary logical worker counts (1..128)
class WorkStealingPool {
public:
	explicit WorkStealingPool(int num_threads = 0) {
		int hw = static_cast<int>(std::thread::hardware_concurrency());
		if (hw <= 0) hw = 1;
		num_threads_ = (num_threads <= 0) ? hw : std::clamp(num_threads, 1, 128);
	}

	int num_threads() const { return num_threads_; }

	// Executes fn(chunk_idx, begin, end) over [0, n) using per-worker Chase-Lev deques.
	// Note: For reproducible oversubscribed determinism tests (-j 1, 4, 16, 32), callers
	// use deterministic chunking keyed solely on n & grain (never thread schedule).
	template <typename Fn>
	void parallel_for(size_t n, size_t grain, Fn &&fn) const {
		if (n == 0) return;
		if (grain == 0) grain = std::max<size_t>(1, n / static_cast<size_t>(num_threads_ * 4));
		size_t num_chunks = (n + grain - 1) / grain;
		if (num_threads_ == 1 || num_chunks <= 1) {
			for (size_t c = 0; c < num_chunks; ++c) {
				size_t lo = c * grain;
				size_t hi = std::min(n, lo + grain);
				fn(c, lo, hi);
			}
			return;
		}
		int active_workers = std::min(num_threads_, static_cast<int>(std::min<size_t>(num_chunks, 64)));
		std::vector<std::unique_ptr<ChaseLevDeque<size_t>>> deques;
		deques.reserve(static_cast<size_t>(active_workers));
		for (int w = 0; w < active_workers; ++w)
			deques.push_back(std::make_unique<ChaseLevDeque<size_t>>(std::max<size_t>(16, (num_chunks / active_workers) + 8)));

		for (size_t c = 0; c < num_chunks; ++c) {
			deques[c % static_cast<size_t>(active_workers)]->push(c);
		}

		std::atomic<size_t> done_chunks{0};
		std::vector<std::thread> threads;
		threads.reserve(static_cast<size_t>(active_workers - 1));

		auto worker_loop = [&](int wid) {
			size_t cid = 0;
			size_t aw = static_cast<size_t>(active_workers);
			while (done_chunks.load(std::memory_order_acquire) < num_chunks) {
				bool got = deques[static_cast<size_t>(wid)]->pop(cid);
				if (!got) {
					for (size_t off = 1; off < aw; ++off) {
						size_t victim = (static_cast<size_t>(wid) + off) % aw;
						if (deques[victim]->steal(cid)) {
							got = true;
							break;
						}
					}
				}
				if (got) {
					size_t lo = cid * grain;
					size_t hi = std::min(n, lo + grain);
					fn(cid, lo, hi);
					done_chunks.fetch_add(1, std::memory_order_release);
				} else {
					std::this_thread::yield();
				}
			}
		};

		for (int w = 1; w < active_workers; ++w)
			threads.emplace_back(worker_loop, w);
		worker_loop(0);
		for (auto &th : threads) th.join();
	}

	// Deterministic tree-reduction: every item index gets its own slot in chunk-order,
	// guaranteeing bit-identical results across -j 1, 4, 16, 32.
	template <typename T, typename MapFn, typename CombineFn>
	T parallel_reduce_deterministic(size_t n, size_t grain, T identity, MapFn &&map_fn, CombineFn &&combine_fn) const {
		if (n == 0) return identity;
		if (grain == 0) grain = std::max<size_t>(1, n / 64);
		size_t num_chunks = (n + grain - 1) / grain;
		std::vector<T> partials(num_chunks, identity);
		parallel_for(n, grain, [&](size_t cid, size_t lo, size_t hi) {
			partials[cid] = map_fn(lo, hi);
		});
		// Fixed balanced binary tree reduction independent of num_threads_
		size_t stride = 1;
		while (stride < num_chunks) {
			for (size_t i = 0; i + stride < num_chunks; i += stride * 2) {
				partials[i] = combine_fn(partials[i], partials[i + stride]);
			}
			stride <<= 1;
		}
		return partials[0];
	}

private:
	int num_threads_ = 1;
};

// 64-shard cache-line-padded concurrent string interner with deterministic global ID assignment at barrier
class ShardedIdInterner {
public:
	static constexpr size_t NUM_SHARDS = 64;

	ShardedIdInterner() = default;

	// Thread-safe insert returning a local opaque handle (pair<shard, slot>)
	uint64_t intern_local(std::string_view sv) {
		uint64_t h = fnv1a(sv);
		size_t s = static_cast<size_t>(h & (NUM_SHARDS - 1));
		Shard &sh = shards_[s];
		{
			std::shared_lock<std::shared_mutex> rlock(sh.mtx);
			auto it = sh.lookup.find(std::string(sv));
			if (it != sh.lookup.end())
				return (static_cast<uint64_t>(s) << 32) | it->second;
		}
		std::unique_lock<std::shared_mutex> wlock(sh.mtx);
		std::string key(sv);
		auto it = sh.lookup.find(key);
		if (it != sh.lookup.end())
			return (static_cast<uint64_t>(s) << 32) | it->second;
		uint32_t slot = static_cast<uint32_t>(sh.strings.size());
		sh.strings.push_back(key);
		sh.lookup.emplace(std::move(key), slot);
		return (static_cast<uint64_t>(s) << 32) | slot;
	}

	// Barrier commit: assigns deterministic lexicographically sorted global IDs [0..N-1]
	// completely independent of thread insertion order.
	void finalize_deterministic_ids(std::vector<std::string> &sorted_vocab,
	                                std::unordered_map<uint64_t, uint32_t> *handle_to_global = nullptr) {
		struct Entry { std::string str; uint64_t handle; };
		std::vector<Entry> all;
		for (size_t s = 0; s < NUM_SHARDS; ++s) {
			std::shared_lock<std::shared_mutex> rlock(shards_[s].mtx);
			for (uint32_t i = 0; i < static_cast<uint32_t>(shards_[s].strings.size()); ++i) {
				all.push_back({shards_[s].strings[i], (static_cast<uint64_t>(s) << 32) | i});
			}
		}
		std::sort(all.begin(), all.end(), [](const Entry &a, const Entry &b) {
			return a.str < b.str;
		});
		sorted_vocab.clear();
		sorted_vocab.reserve(all.size());
		if (handle_to_global) {
			handle_to_global->clear();
			handle_to_global->reserve(all.size());
		}
		for (uint32_t gid = 0; gid < static_cast<uint32_t>(all.size()); ++gid) {
			sorted_vocab.push_back(all[gid].str);
			if (handle_to_global)
				(*handle_to_global)[all[gid].handle] = gid;
		}
	}

	size_t total_unique() const {
		size_t tot = 0;
		for (size_t s = 0; s < NUM_SHARDS; ++s) {
			std::shared_lock<std::shared_mutex> rlock(shards_[s].mtx);
			tot += shards_[s].strings.size();
		}
		return tot;
	}

private:
	static uint64_t fnv1a(std::string_view sv) {
		uint64_t h = 14695981039346656037ULL;
		for (unsigned char c : sv) {
			h ^= c;
			h *= 1099511628211ULL;
		}
		return h;
	}

	struct alignas(64) Shard {
		mutable std::shared_mutex mtx;
		std::unordered_map<std::string, uint32_t> lookup;
		std::vector<std::string> strings;
	};

	std::array<Shard, NUM_SHARDS> shards_;
};

} // namespace Phoenix
} // namespace Yosys

#endif // PHOENIX_WORK_STEALING_POOL_H
