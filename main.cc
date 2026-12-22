/*

This code is ugly as hell,
it's only meant to be a proof of concept,
sorry.

g++-16 -Wall -Wextra -Wshadow -Weffc++ -Wstrict-aliasing -pedantic -mtune=native -march=native -std=c++26
-O3 -DNDEBUG main.cc -isystem benchmark/include -Lbenchmark/build/src -lbenchmark -lpthread && time ./a.out --benchmark_repetitions=10 --benchmark_report_aggregates_only=true > rep_all
-O3 main.cc -isystem benchmark/include -Lbenchmark/build/src -lbenchmark -lpthread && ./a.out --benchmark_counters_tabular=true

 */

using namespace std;

// Prevent inlining when examining the generated assembly (debug mode)
// and enable behavioral counters (duplicates and control path taken)
#ifdef NDEBUG
# define OUTLINE  inline
# define DTRACE(t)
#else
# define OUTLINE  __attribute__ ((noinline))
# define DTRACE(t)  t
#endif

#include <benchmark/benchmark.h>

#include <algorithm>
#include <unordered_set>

#include <cassert>
#include <cstdint>
#include <cstring>

#include <immintrin.h>

/// Fibonacci hashing

namespace golden {

// Step size for generating the "input" value,
// to emulate random-ish input.
const uint32_t ratio32 = 2654435769UL;  // ~= (sqrt(5)-1)/2 << 32

// Convert sequence number to input value
inline uint32_t cursor2value(uint64_t cursor) {
  return uint32_t(cursor) * ratio32;
}

// Should compile into:  mov rax, rdi; mov ecx, esi; ror rax, cl
inline uint64_t unsafe_rotr(uint64_t v, unsigned sr)
{   assert(0 < sr && sr < 64);
    return (v>>sr) | (v<<(64-sr));
}
inline uint32_t unsafe_rotr(uint32_t v, unsigned sr)
{   assert(0 < sr && sr < 32);
    return (v>>sr) | (v<<(32-sr));
}

// If we use the identity function as our mixer (hash),
// both std::unordered_set and our filter will end up with
// a perfect hash (no collisions) because they just take
// the low bits and the input is generated using Fibonacci
// hash from the sequence 0,1,2,... so I just picked something
// off the top of my head.  My suspicion is that this results
// in too many collisions, but I'd rather err on that side
// (worse performance than with real inputs).
inline uint32_t xhs_mix(uint32_t value) {
  return value ^ unsafe_rotr(value, 8 + (value >> (32-4)));
}

} // namespace golden

/// History of recently seen unique values.

namespace ring_buffer {

const int min_seen_bits = 8;
const int max_seen_bits = 15;

// Input position (== last "input" value/golden::ratio32)
uint64_t cursor;

// "input" values: for i in [cursor-L::seen_max; cursor] seen[i&L::seen_mask] == golden(i)
// Overallocated for the guard variants
// (can read/write values after the end of the buffer).
alignas(64) uint32_t seen[(1ULL << max_seen_bits)+256];

// Start with (0 ... L::seen_max) * golden32
template <class L> static void init() {
  cursor = L::seen_max;

  for (size_t f = 0; f < L::seen_size; ++f) {
    auto const g = golden::cursor2value(f);
    seen[f] = g;
  }
}

// Returns the oldest entry (about to be overwritten).
// Hash-based algorithms need to know what was removed
// to keep the hash table up to date but we do not want
// to incorporate this into update() to avoid pessimizing
// variants that do not need the oldest value.
template <class L> static uint32_t oldest() {
  auto const rr = (cursor+1) & L::seen_mask;
  return seen[rr];
}

// Update the history, replacing the oldest entry.
template <class L> static void update(uint32_t value) {
  cursor += 1;
  assert(golden::cursor2value(cursor) == value);  // we know the next "input"
  auto const rr = cursor & L::seen_mask;
  assert(golden::cursor2value(cursor-L::seen_size) == seen[rr]);  // and the oldest "input"
  seen[rr] = value;
}

}  // namespace ring_buffer

/// Synthetizing input data for the microbenchmarks (a bit overengineered):
/// To emulate the randomness of the real input, in the synthetized tests
/// we do not want the ages or locations of detected duplicates or the bit
/// patterns of input values or duplicate values to follow any pattern,
/// otherwise the branch predictor, memory unit and the hash collisions will
/// not behave the same way in tests and real life.
/// On the other hand do not want to rely overmuch on PRNGs, instead prefer
/// deterministic computations to simplify the invariants (testing).
namespace input {

// "arithmetic if" sometimes gets compiled to cmov, sometimes verbatim
// to a bunch of move-s (can't figure out a way to reliably get cmov-s...)
// Can be useful w/ unpredictable branches (if computing both branches is
// cheap), or in places where we want to produce results at a steady rate
// (e.g. for buffering).  Note that if you are not specifically after a cmov,
// the same result can be achieved in many different ways and depending on what
// you have at hand may be more efficient.
// For example for uint32_t-s and x < y ? a : b   -->
//   M := signed(x-y) >> 31; ((a ^ b) & M) ^ b
//   or
//   M := signed(x-y) >> 31; ((a - b) & M) + b
//   or
//   uint32_t((b|(uint64_t(a)<<32)) >> (int(x<y)<<5))
template <typename T> T move_if(bool cond, T const& then, T const& otherwise) {
  T const choice[2] = {otherwise, then};
  return choice[cond];
}

// Crappy linear_congruential_engine, next()*100 fits into uint32_t
struct vblcg {
  static const uint32_t m = (1U<<24)-1;
  uint32_t state;
  void init() {
    state = 0;
  }
  uint32_t next() {
    state = (state * 1140671485U + 12820163U) & m;
    return state;
  }
};

// next() returns true approximately p% of the time
struct percent {
  uint32_t cutoff;
  vblcg gen;
  void init(int p) {
    gen.init();
    cutoff = (vblcg::m+1)*p/100;
  }
  bool next() {
    return gen.next() < cutoff;
  }
};

// For selecting when to produce an existing value or a new one
percent gen;

// Step size for selecting the value to find,
// to make the hit location less predictable (emulate random-ish lookups).
uint32_t gratio;  // ~= (sqrt(5)-1)/2 * L::seen_size
// Last duplicate location/gratio
uint32_t hit;

template <class L> static void init(int p) {
  gratio = ((L::seen_size * uint64_t(golden::ratio32)) >> 32) | 1;
  hit = 0;

  assert(0 <= p && p <= 100);
  gen.init(p);
}

// Produce a "randomly" placed value from seen[] with probability (1-p),
// or a new value with probability p.
// We _compute_ the value known to be at seen[hit*gratio] without doing a lookup
// to prevent prefetching/evicting cache lines and do it without branching to
// avoid interfering with the branch predictor for the benchmarks.
template <class L> static uint32_t next(uint64_t cursor) {
  bool is_new = gen.next();
  hit += !is_new;
  uint32_t const loc = (hit * gratio) & L::seen_mask;
  uint32_t const lo = cursor & L::seen_mask;
  uint32_t const hi = cursor & ~L::seen_mask;
  uint32_t const target =
    hi + loc - move_if<uint32_t>(lo < loc, L::seen_size, 0);
  assert(is_new || golden::cursor2value(target) == ring_buffer::seen[loc]);
  return golden::cursor2value(move_if(is_new, uint32_t(cursor+is_new), target));
}

} // namespace input

/// STL unordered_set

struct hasher {
  size_t operator()(uint32_t const& key) const {
    return golden::xhs_mix(key);
  }
};

static unordered_set<uint32_t, hasher> seenset;

// This is just a glorified namespace turned into a type
// to parametrize the microbenchmark.
struct stdhash {
  template <class L> static void init() {
    seenset.clear();
    seenset.insert(ring_buffer::seen, ring_buffer::seen+L::seen_size);
  }
  template <class L> static void update(uint32_t value) {
    auto const rem = ring_buffer::oldest<L>();
    seenset.erase(rem);
    seenset.insert(value);
  }
  // TODO maybe we should already use insert()/emplace() here,
  //      and only do erase() in update()?
  //      it may be more efficient, but breaks the contract
  //      (contains becomes a mutating op)
  template <class L> static bool OUTLINE contains(uint32_t value) {
    return seenset.contains(value);
  }
};

/// Standard linear search w/ find()
struct stdfind {
  template <class L> static void init() {
  }
  template <class L> static void update(uint32_t) {
  }
  template <class L> static bool OUTLINE contains(uint32_t value) {
    auto const begin = ring_buffer::seen;
    auto const end = begin + L::seen_size;
    return end != std::find(begin, end, value);
  }
};

/// Manually vectorized (AVX2) linear search variants
// The generated code isn't perfect (addressing and loop counter
// handling becomes obfuscated and memory accesses randomized
// across cache-line boundaries).
// The automagical unrolling does everything to get in the way:
// long loops where it would make sense to unroll a bit get no love
// from the compiler, and short loops (maybe up to 256 iterations)
// get fully unrolled, regardless of what's in the loop core.
// The consequence is that if i unroll manually it tips over at some
// point and we get humongous amounts of repetitive code,
// hence the #pragma-s, sorry.
// Also, the 8x unroll is a bit of an overkill.

#define AS_M256I(p) (__m256i const *)(p)

struct avx2m8 {
  template <class L> static void init() {
  }
  template <class L> static void update(uint32_t) {
  }
  template <class L> static bool OUTLINE contains(uint32_t value) {
    assert(0 == (L::seen_size&63));
    __m256i const y0 = _mm256_set1_epi32(value);
    __m256i y1 = _mm256_setzero_si256();
    __m256i y2 = _mm256_setzero_si256();
    size_t i = 0;
#pragma GCC unroll 1
    do {
      __m256i y3 =
            _mm256_cmpeq_epi32(
              _mm256_load_si256(AS_M256I(ring_buffer::seen+i+0*256/32)),
              y0);
      __m256i y4 =
            _mm256_cmpeq_epi32(
              _mm256_load_si256(AS_M256I(ring_buffer::seen+i+1*256/32)),
              y0);
      __m256i y5 =
            _mm256_cmpeq_epi32(
              _mm256_load_si256(AS_M256I(ring_buffer::seen+i+2*256/32)),
              y0);
      __m256i y6 =
            _mm256_cmpeq_epi32(
              _mm256_load_si256(AS_M256I(ring_buffer::seen+i+3*256/32)),
              y0);
      y1 = _mm256_or_si256(y1, y3);
      y2 = _mm256_or_si256(y2, y4);
      y3 =
            _mm256_cmpeq_epi32(
              _mm256_load_si256(AS_M256I(ring_buffer::seen+i+4*256/32)),
              y0);
      y4 =
            _mm256_cmpeq_epi32(
              _mm256_load_si256(AS_M256I(ring_buffer::seen+i+5*256/32)),
              y0);
      y1 = _mm256_or_si256(y1, y5);
      y2 = _mm256_or_si256(y2, y6);
      y5 =
            _mm256_cmpeq_epi32(
              _mm256_load_si256(AS_M256I(ring_buffer::seen+i+6*256/32)),
              y0);
      y6 =
            _mm256_cmpeq_epi32(
              _mm256_load_si256(AS_M256I(ring_buffer::seen+i+7*256/32)),
              y0);
      y1 = _mm256_or_si256(y1, y3);
      y2 = _mm256_or_si256(y2, y4);
      y1 = _mm256_or_si256(y1, y5);
      y2 = _mm256_or_si256(y2, y6);
      i += 8*256/32;
    } while (i < L::seen_max);
    y1 = _mm256_or_si256(y1, y2);
    return !_mm256_testz_si256(y1, y1);
  }
};

/// Programming pearls bitmap variant:
// perfect hashing with no collisions, but taking up half a megabyte
static uint64_t bm[1<<(32-6)];

inline void bmset(uint32_t v) { bm[v/64] |= 1ULL << (v&63); }
inline void bmreset(uint32_t v) { bm[v/64] &= ~(1ULL << (v&63)); }
inline bool bmget(uint32_t v) { return bm[v/64] & (1ULL << (v&63)); }

struct perfect {
  template <class L> static void init() {
    memset(&bm, 0, sizeof(bm));
    for (size_t f = 0; f < L::seen_size; ++f) {
      auto const g = ring_buffer::seen[f];
      assert(g == golden::cursor2value(f));
      bmset(g);
    }
  }
  template <class L> static void update(uint32_t value) {
    auto const rem = ring_buffer::oldest<L>();
    bmreset(rem);
    bmset(value);
  }
  template <class L> static bool OUTLINE contains(uint32_t value) {
    return bmget(value);
  }
};

/// Filtering (hashing w/ fallback to linear search instead of collision resolution)

const int min_filter_bits = ring_buffer::min_seen_bits;
const int max_filter_bits = 18;

const uint32_t prime_offsets[] = {
  /*0..7*/    0, 0, 0, 0, 0, 0, 0, 0,
  /*8..15*/   5, 3, 3, 9, 3, 1, 3, 19,
  /*16..23*/  15, 1, 5, 1, 3, 9, 3, 15,
  /*24..31*/  3, 39, 5, 39, 57, 3, 35, 1
};

// Projection after mixing ("hash")
template <class L> inline uint32_t index_lo(uint32_t hash) {
  return hash & L::filter_mask;
}
template <class L> inline uint32_t filter_hash(uint32_t value) {
  return index_lo<L>(golden::xhs_mix(value));
}

static union {
uint64_t last64[1ULL << max_filter_bits];
uint64_t last32[1ULL << max_filter_bits];
uint16_t last16[1ULL << max_filter_bits];
};

template <class L> inline void set_last64(uint32_t value, uint64_t age) {
  last64[filter_hash<L>(value)] = age;
}
template <class L> inline uint64_t get_last64(uint32_t value) {
  return last64[filter_hash<L>(value)];
}
// We have recently seen _something_ with the same filter_hash() iff
//  age <= cursor <= age+seen_size-1
// Of course it wasn't necessarily our value, can be a false positive
// (due to hash collision).
template <class L> inline bool recent64(uint64_t age, uint64_t cursor) {
  assert(age <= cursor);
  return cursor < age + L::seen_size;
}

template <class L> inline void set_last16(uint32_t value, uint64_t pos) {
  last16[filter_hash<L>(value)] = uint16_t(pos);
}
template <class L> inline uint32_t get_last16(uint32_t value) {
  return last16[filter_hash<L>(value)];
}
// We have seen (hopefully recently) _something_ with the same filter_hash() iff
//  age <= cursor <= age+seen_size-1 (mod W = mod 1<<16)
// This check should come up fairly frequently when dealing with ring buffers,
// but I was not able to find an efficient implementation anywhere (not even
// Hacker's Delight) and had to derive my own.  The reasoning below feels kinda
// obscure, if you know a source with a better (easier to grok) explanation,
// let me know.
// Now we can have a false positive for two reasons: one is hash collision
// like above, the other is due to the wrap-around in our age tracking.
// So, expanding the condition above the value could have occurred recently iff:
//   age <= cursor%W <= age+seen_size-1
//   or
//   cursor%W <= age+seen_size-1 <= age
//   or
//   age+seen_size-1 <= age <= cursor%W
// We do not want to introduce a bunch of unpredictable branches for this
// condition, so we do a bit of bit-hacking:
// ! lo <= cursor%W === cursor%W - lo < 0 === cursor%W - lo has the MSB set
// ! cursor%W <= hi === hi - cursor%W < 0 === hi - cursor%W has the MSB set
// ! lo <= hi === hi - lo < 0 === hi - lo has the MSB set
// (note also that unless seen_size == 1 lo and hi has different parity,
// and they can't be equal).
// Finally, observe that one of the three original conditions hold exactly
// when the three MSBs have odd parity, so we can XOR them together to get
// the result we are looking for.
template <class L> inline uint16_t not_recent16(uint16_t age, uint64_t cursor) {
  uint16_t const lo = age;
  uint16_t const hi = age + L::seen_max;
  uint16_t const not_l_le_c = uint16_t(cursor - lo);
  uint16_t const not_c_le_h = uint16_t(hi - cursor);
  uint16_t const not_l_le_h = hi - lo;
  // 0 iff age can be recent
  // IOW age recent --> 0
  // IOW 1 --> age !recent
  uint16_t const r = (not_l_le_c ^ not_c_le_h ^ not_l_le_h) >> 15;
  return r;
}

// Counter for filter hits (skipped linear search)
DTRACE(size_t filter_hits = 0);
// Counter for filter collisions (overwriting a recent entry)
DTRACE(size_t filter_rc = 0);

// Position hint variant:
// hash table of value -> last seen position of the value.
// Good w/ lots of duplicates, bad w/ few duplicates.
// We do no collision detection, so if there was a more recent value
// with the same hash, we end up with a false negative: the value
// in the ring buffer at the position will be a mismatch, although
// the value we are looking for can still be present at an earlier position.
// If the cached position doesn't match we have to fall back to linear search
// (can't tell if the value hasn't occurred yet, or the position
// was overwritten due to hash collision).
struct pos {
  template <class L> static void init() {
    avx2m8::template init<L>();
    memset(&last16, 0, sizeof(last16));
    for (size_t f = 0; f < L::seen_size; ++f) {
      auto const g = ring_buffer::seen[f];
      assert(g == golden::cursor2value(f));
      set_last16<L>(g, f);
    }
  }

  template <class L> static void update(uint32_t value) {
    DTRACE(filter_rc += !not_recent16<L>(get_last16<L>(value), ring_buffer::cursor+1));
    avx2m8::template update<L>(value);
    set_last16<L>(value, ring_buffer::cursor+1);
  }

  template <class L> static bool OUTLINE contains(uint32_t value) {
    auto const hint = get_last16<L>(value) & L::seen_mask;
    DTRACE(filter_hits += value == ring_buffer::seen[hint]);
    return value == ring_buffer::seen[hint] || avx2m8::template contains<L>(value);
  }
};

// Age hint variant:
// hash table of value -> last seen "timestamp".
// Good w/ few duplicates, bad w/ lots of duplicates.
// Again, no collision detection, but this time we can get false positives:
// the hash entry tells us the value was seen recently but it was in fact
// another value with the same hash.
// If the cached age is recent we fall back to linear search
// (can't tell if the value did occur, or the age was overwritten due to
// hash collision).
struct age64 {
  template <class L> static void init() {
    avx2m8::template init<L>();
    memset(&last64, 0, sizeof(last64));
    for (size_t f = 0; f < L::seen_size; ++f) {
      auto const g = ring_buffer::seen[f];
      assert(g == golden::cursor2value(f));
      set_last64<L>(g, f);
    }
  }

  template <class L> static void update(uint32_t value) {
    DTRACE(filter_rc += recent64<L>(get_last64<L>(value), ring_buffer::cursor+1));
    avx2m8::template update<L>(value);
    set_last64<L>(value, ring_buffer::cursor+1);
  }

  template <class L> static bool contains(uint32_t value) {
    auto const age = get_last64<L>(value);
    bool const recent = recent64<L>(age, ring_buffer::cursor);
    DTRACE(filter_hits += !recent);
    return recent && avx2m8::template contains<L>(value);
  }
};

// Combined low-res age + position hint variant:
struct agepos16 {
  template <class L> static void init() {
    avx2m8::template init<L>();
    memset(&last16, 0, sizeof(last16));
    for (size_t f = 0; f < L::seen_size; ++f) {
      auto const g = ring_buffer::seen[f];
      assert(g == golden::cursor2value(f));
      set_last16<L>(g, f);
    }
  }

  template <class L> static void update(uint32_t value) {
    DTRACE(filter_rc += !not_recent16<L>(get_last16<L>(value), ring_buffer::cursor+1));
    avx2m8::template update<L>(value);
    set_last16<L>(value, ring_buffer::cursor+1);
  }

  template <class L> static bool contains(uint32_t value) {
    auto const age = get_last16<L>(value);
    auto const hint = age & L::seen_mask;
    bool const not_recent = not_recent16<L>(age, ring_buffer::cursor);
    DTRACE(filter_hits += value == ring_buffer::seen[hint] || not_recent);
    //return !not_recent && (value == ring_buffer::seen[hint] || avx2m8::template contains<L>(value));
    return value == ring_buffer::seen[hint] || (!not_recent && avx2m8::template contains<L>(value));
  }
};

/// Baseline

// Guaranteed O(1) baseline
struct oracle {
  template <class L> static void init() {
  }
  template <class L> static bool contains(uint32_t value) {
    // We either look for the next new value (cursor+1),
    // or something that's known to be present.
    return value != golden::cursor2value(ring_buffer::cursor+1);
  }
  template <class L> static void update(uint32_t) {
  }
};

/// Benchmarking

// In the real-world setup some benchmark parameters (history size etc) are
// compile-time literals, and passing them in as runtime args disables some
// optimizations (e.g. changes loop unrolling), so we hack it here.
// There must be a better way to templatize benchmarks with constants...
#define FILTERBITS(SB) ((SB)+3 < max_filter_bits ? ((SB)+3 < min_filter_bits ? min_filter_bits : (SB)+3) : max_filter_bits)
template<
  int SB,
  int FB = FILTERBITS(SB)
> struct CAT {
  static_assert(ring_buffer::min_seen_bits <= SB && SB <= ring_buffer::max_seen_bits);
  static const int seen_bits = SB;
  static const uint32_t seen_size = 1U << seen_bits;
  static const uint32_t seen_max = seen_size - 1;
  static const uint32_t seen_mask = seen_size - 1;

  static_assert(min_filter_bits <= FB && FB <= max_filter_bits);
  static int const filter_bits = FB;
  static uint32_t const filter_size = 1U << filter_bits;
  static uint32_t const filter_max = filter_size - 1;
  static uint32_t const filter_mask = filter_size - 1;
};

template <class FINDER, class L> static void BM_FINDER(benchmark::State& state) {
  DTRACE(size_t ninputs = 0);
  DTRACE(size_t ndups = 0);
  DTRACE(filter_hits = 0);
  DTRACE(filter_rc = 0);
  int p = state.range(0);
  ring_buffer::template init<L>();
  input::template init<L>(p);
  FINDER::template init<L>();
  for (auto _ : state) {
    auto const value = input::next<L>(ring_buffer::cursor);
    auto /*const*/ dup = FINDER::template contains<L>(value);
    benchmark::DoNotOptimize(dup);
    assert(dup == oracle::contains<L>(value));
    DTRACE(ninputs += 1);
    DTRACE(ndups += dup);
    if (!dup) {
      FINDER::template update<L>(value);
      ring_buffer::update<L>(value);
    }
    benchmark::ClobberMemory();
  }
  DTRACE(state.counters["dup%"] = ndups*100/ninputs);
  DTRACE(state.counters["hit%"] = filter_hits*100/ninputs);
  DTRACE(state.counters["rc%"] = filter_rc*100/(ninputs-ndups+1));
}

// Original spec: no duplicates or half the input seen twice
#define BASE_PROBS Arg(100)->Arg(67)
// Edge cases for correctness testing
#define TEST_PROBS Arg(100)->Arg(50)->Arg(0)
// A bit more exhaustive to examine/tabulate/plot behavior
#define MORE_PROBS Arg(100)->Arg(83)->Arg(67)->Arg(50)->Arg(33)->Arg(17)->Arg(0)

// For quick test runs
#define QUICK_SIZES(bm, probs) \
  BENCHMARK(BM_FINDER<bm, CAT<10>>)->probs

// For small sizes where linear search is best
#define SMALL_SIZES(bm, probs); \
  BENCHMARK(BM_FINDER<bm, CAT<8>>)->probs
// For quick runs probing the point where hash takes over linear search
// (coinciding w/ our target size)
#define INTERESTING_SIZES(bm, probs); \
  BENCHMARK(BM_FINDER<bm, CAT<9>>)->probs; \
  BENCHMARK(BM_FINDER<bm, CAT<10>>)->probs; \
  BENCHMARK(BM_FINDER<bm, CAT<11>>)->probs
// For larger sizes where linear search underperforms
// and we can also exhaust L1 cache
#define LARGE_SIZES(bm, probs); \
  BENCHMARK(BM_FINDER<bm, CAT<12>>)->probs; \
  BENCHMARK(BM_FINDER<bm, CAT<13>>)->probs; \
  BENCHMARK(BM_FINDER<bm, CAT<14>>)->probs; \
  BENCHMARK(BM_FINDER<bm, CAT<15>>)->probs

#define BENCHMARK_ALL(bm, probs) \
  SMALL_SIZES(bm, probs); \
  INTERESTING_SIZES(bm, probs); \
  LARGE_SIZES(bm, probs)

//#define BENCHMARK_SELECTED(bm) QUICK_SIZES(bm, TEST_PROBS)
//#define BENCHMARK_SELECTED(bm) QUICK_SIZES(bm, BASE_PROBS)
//#define BENCHMARK_SELECTED(bm) INTERESTING_SIZES(bm, BASE_PROBS)
//#define BENCHMARK_SELECTED(bm) BENCHMARK_ALL(bm, BASE_PROBS)
#define BENCHMARK_SELECTED(bm) BENCHMARK_ALL(bm, MORE_PROBS)

BENCHMARK_SELECTED(stdhash);
BENCHMARK_SELECTED(stdfind);
BENCHMARK_SELECTED(avx2m8);
BENCHMARK_SELECTED(perfect);
BENCHMARK_SELECTED(pos);
BENCHMARK_SELECTED(age64);
BENCHMARK_SELECTED(agepos16);
BENCHMARK_SELECTED(oracle);

//BENCHMARK_MAIN();
int main(int argc, char** argv)
{
   ::benchmark::Initialize(&argc, argv);
   ::benchmark::RunSpecifiedBenchmarks();
}
