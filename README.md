
I recently ran into
[Revisiting Knuth’s “Premature Optimization” Paper](https://probablydance.com/2025/06/19/revisiting-knuths-premature-optimization-paper/).
To paraphrase the conclusions there:

1. Knuth is right about premature optimization
2. the folks on the internet are wrong, Knuth didn't say what they think he said
3. one can't significantly beat the standard implementations, in this case `std::find`
4. associative data structures are nowadays always better than linear search

I have no beef with the first two points,
obviously Knuth always knows better and he is even nice about it,
and the internet is usually wrong in one way or another;
but a few (5-10?) years back I had to optimize some code that solved almost exactly the same problem that Knuth was using as his example.
It turned out that contrary to to the last two conclusions
linear search is surprisingly efficient,
and a few-liner bespoke implementation can beat hands down anything out of the box,
including any stock associative container.

What makes this interesting is that it showcases some things about the current state of optimization,
and that ties back to the first two points, demonstrating something more general.

Let's specify the task, implement some solutions, and then I'll do a brain dump of my own views regarding optimization.


## The problem

We have an incoming stream of 32 bit values.
When we see a new unique value, we add it to the output,
and do whatever updates are needed for our internal data structure.
When we see a duplicate of a recent value, we ignore it and do nothing.
We need to keep track of roughly the last 1000 unique values,
and filter out the duplicates, either 0% or 33%, we don't know which.

This is not precisely Knuths problem
but it is pretty close.

> The exact details of the real-world problem aren't that relevant. In case you are curious:
> We were creating a tool for monitoring/diagnosing some specialized networks.
> Due to the hardware setup (where the optical splitters can be placed? I am clueless regarding network hardware)
> either each packet was seen exactly once by the tool,
> or half of the packets were seen exactly twice,
> the rest once.
> It was possible to have setups with more duplication
> but in practice we have only seen the above two variants.

> The packets included a checksum, and the tool had to de-duplicate
> the traffic based on the checksums,
> then collect some stats like packet type frequency counts.
> It turned out that keeping track of about the last thousand checksums works just fine:
> there are false positives when two packets have the same checksum,
> and there are false negatives when more than a thousand packets happen to come between a packet and its duplicate,
> but both of these were negligible and could be ignored for our purposes.

> I have no access to that code anymore
> but I'm sure we can easily cobble something together as a proof of concept.
> More importantly, I have no access to the real data,
> so we will have to make do with synthetized input,
> which is always risky and very suspicious.

I am using g++ 16.0.1 and I have two laptops,
one is an old-ish AMD Ryzen 7 PRO 5850U,
the other is an really old Intel i7-8750H.
We will see that by accident the 1K history size
is the point where lots of things change on these machines.
Some other platform may produce different points where the implementations
overtake each other but I don't think it would significantly change the end result.


## Associative container (`std::unordered_set`)

The initial implementation was a ring buffer used as a sliding window to keep track of the unique values history,
and a hash table to efficiently detect the duplicates.
Incoming values were checked against the hash table.
If found, then silently dropped on the floor,
otherwise the oldest element from the ring buffer was removed from the set,
got overwritten in the ring buffer with the new value,
and finally the new value was also inserted into the set.

The above solution is O(1):
modifying the ring buffer is O(1)
and the hash table lookup + update is expected O(1).
Because the keys are checksums, it is highly unlikely that we run into problematic hashing behaviour.
The ring buffer consumes 4K
and the rest of the L1 cache is more or less available for the internal data, in this case the hash set.
This leaves roughly 28 bytes/tracked value on my machines,
so I think it's hit-or-miss whether the hash table fits into L1,
and there can be significant speed differences due to hash table implementation details.


## Auto-vectorized linear search (`std::find`)

An alternative would be to forgo the hash table and use linear search,
with no additional data (just the history ring buffer).

First of all, hats off to GCC.
As I remember when I did this the last time I could not get GCC to (reliably) vectorize anything.
Now (since GCC 15?) it seems capable of vectorizing even code that is not tailored for vectorization,
and it also nicely makes use of the known alignment and size of the data in our benchmark.
This is a big deal, `std::find` is about 4x faster on both platforms with vectorization!

> If you want to play around
> take care to have `-ftree-vecorize` turned on,
> and set `-march` and `-mtune` to something with AVX 256 support
> to enable vectorization.
> (I have not tried AVX 512, no idea how that would perform.)

The auto-vectorization isn't perfect, the biggest problem is that the generated code is very volatile,
so we cannot know how to write C++ that compiles into efficient machine code.
Random, supposedly neutral changes to the source (like swapping two lines or twiddling the address computation)
result in significantly different assembly, sometimes with unexplainable pessimizations,
or funny generated code.
The compiler can also be a bit too greedy, for up to 256 elements it completely unrolls the loop,
which I think is also a pessimization;
even my old CPUs should be able to perfectly predict loops shorter than about 30 iterations.
On the other hand, if it doesn't completely unroll the loop, GCC doesn't do any unrolling at all.
I can understand that decision (most of the time the compiler has no way to tell whether unrolling would be beneficial or detrimental),
but it doesn't seem to care what the loop core contains, and only looks at the number of iterations
and somehow that feels wrong.


<div align="center">
Execution times by new value % for 1K history size:
</div>

| Intel | AMD |
|:---:|:-------:|
| ![](./png/std.intel.png) | ![](./png/std.amd.png) |


For the two cases we are interested in (rightmost, 100% new, and next-next-to-last, 67% new values)
vectorized linear search happens to beat hashing!
The numbers aren't that different though, so on another machine
or with another hash table implementation the outcome could be the opposite.

> Both the `std::find` and the `std::unordered_set` based implementations
> seem to be linear wrt the percentage of new elements.
> The (almost) all new case on the right is the slowest:
> "stdhash" needs to mutate the hash table for each value,
> and "stdfind" needs to search up to the end of the buffer.
> The all duplicates case on the left is the fastest:
> it requires zero bookkeeping from the hashing variant,
> and `find()` has to search only half the buffer on average.
> The first and last cases produce a perfectly predictable branch
> on the found/not found outcome,
> and the 50% case a completely unpredictable one.
> Finally, for the 100% new elements case the number of loop iterations
> for `std::find` is also perfectly predictable (there is no matching location),
> and the AMD machine seems to be able to take advantage of that.

How can we reconcile this with the results in the premature optimization post?

First, the data there is for a different use-case:
the percentage of new values was 33%
(close to the left end of our graphs)
where "stdhash" is faster than "stdfind" for us as well,
and instead of a set of 1024 elements
it was measuring processing times with set sizes from 4 to 609.
(I would guess below about 64 where case separation for unrolling/vectorization can dominate the search time
and above 4K elements where the ring buffer itself doesn't fit into L1 different approaches work well than in between.)
At 33% new values the takeover point for "stdhash" vs "stdfind" is somewhere between set size 256 and 512 in my measurements,
it seems to happen at 128 in their graphs:
the difference can be due to passing in the size at runtime instead of compile time,
lack of alignment (potentially requiring more time in setting up the search),
64 bit integers instead of 32,
lack of vectorization,
the differences in the host machine architecture,
possibly more, we do not have enough information:
the source code, compiler settings etc wasn't published.


## Manually vectorized linear search

`std::ranges::contains`,
which would be the correct pick for us according to the spec,
but which is actually slower than `std::find`,
naive hand-rolled linear search looping forward or backward,
and the traditional guard-based variant used by Knuth
are all roughly the same speed as `std::find`,
so let's try manual vectorization.

The naive linear search loop has two exit conditions:
we either found what we were looking for,
or we reached the end of the data and there's nothing left to check.
The classic guard-based linear search eliminates the second exit condition.
We start by appending the value we are looking for to the end of the data,
ensuring that it is _always_ found,
and only check whether we ran out of data once,
at the end, when the loop has already terminated.
The SIMD-friendly linear search instead eliminates the first exit condition.
We always compare against all the data,
and until we reach the end
we just aggregate the comparison results,
then, after the loop has terminated
we check the aggregated result once
(did we find the value we were looking for at _any_ point?).

"avx2m8" is such a single-exit condition, manually 8x unrolled linear search implemented with AVX2 intrinsics.


<div align="center">
Execution times by new value % for 1K history size:
</div>

| Intel | AMD |
|:---:|:-------:|
| ![](./png/avx.intel.png) | ![](./png/avx.amd.png) |


Apart from the 0% new (all duplicates) case the manually vectorized linear search is the best;
for our use-cases let's say twice as fast as `std::find` or `std::unordered_set`.

> The behavior differs from the previous two cases:
> now the found/not found branch mispredict is visible in both graphs,
> the 50% duplicates case is the slowest,
> and the two extreme cases are the same speed.

Time to dig a bit deeper --
we will soon see that with a few more lines of code we can significantly improve on this,
and afterwards I'll try to explain why I think this is often doable.


## Perfect hashing

The problem can be `std::unordered_set`, and some other,
better hash table could win big time.
We can start looking around and trying out other stock implementations,
but there is another way:
let's try to write a more efficient one ourselves.
This may sound daunting, but turns out not to be, and hopefully we'll learn more this way.

Our data is very special,
32 bit integers
with a uniform distribution (because they are checksums).
As our first attempt, we can create a bitmap (collisionless hash table),
using the identity function as the hash function.
We need 1 bit/value to indicate input value presence/absence;
the code is really simple, we are just flipping bits using the input value as the address.
The memory required is 2<sup>32</sup>/8 = 512MB
which is a bit excessive, but what the heck, let's give it a whirl:


<div align="center">
Execution times by new value % for 1K history size:
</div>

| Intel | AMD |
|:---:|:-------:|
| ![](./png/hash.intel.png) | ![](./png/hash.amd.png) |


This is roughly as good for our use-case as "avx2m8", in other words we didn't achieve anything.

> The performance curve is again a bit different.
> We do almost zero work.
> We have cache misses going up as the percentage of new elements grows:
> the duplicates should always be in L2, but practically each new value generates a RAM access missing even L3,
> and we have the bell-shape thingy on top of that due to the branch mispredicts.


## Filtering with false negatives

How about the opposite of the above --
a (non-perfect) hash table without collision resolution?
Of course that means that we can't trust the results,
but we have a fairly efficient fallback,
the vectorized linear search,
to handle those cases.

Instead of a single bit indicator
we store for each value the position in the ring buffer where we expect that data to be found,
requiring log(history size) bits/entry
(in practice we use 16 bits instead of 10, to simplify the implementation).

Instead of a perfect hash table with 2<sup>32</sup> entries
we will use a small, fixed size array to store the positions,
which will act as a cache addressed by the hash of the value we are looking for.
If we are lucky, the array slot will hold the correct position in the ring buffer.
It is also possible that the position is for an outdated state of the ring buffer
and the value was present there once, but it is now long gone,
or the position is for another input value with the same hash,
and the value we are looking for is still present, just not at the indicated location.

When we see an input value, we compute an index (hash) from it,
and fetch the position hint from the filter array (cache) at that index.
If the ring buffer holds a matching value at that position, we return true,
otherwise fall back to linear search to handle our "cache miss".
If the linear search finds a match, we return true,
otherwise do the bookkeeping:
update the ring buffer as usual,
and also the filter array by overwriting the entry
for the value with the current ring buffer position.

For the results check the "pos" bars in the chart below:


<div align="center">
Execution times by new value % for 1K history size:
</div>

| Intel | AMD |
|:---:|:-------:|
| ![](./png/filter.intel.png) | ![](./png/filter.amd.png) |


> With 100% new elements this is just linear search with a bit of additional overhead,
> and although as we get more duplicates we have a higher chance of skipping
> the search, our use-case is sadly the few duplicates end of the graph on the right.


## Filtering with false positives

Let see what happens when we have false positives instead of false negatives:
if we store in the cache the sequence number of the value we saw (the number of inputs before the current one, a kind of "timestamp"),
then we can early abort with false when the sequence number in the filter is too old
-- more than history size before the current input,
meaning that even if the value was present in the ring buffer at some point,
it has been removed since --,
otherwise we again fall back to linear search to check whether we have the value present in the history.

The result is the "age64" bars in the above graph.

> With the first filter the worst case was the all new values case,
> and having more duplicates resulted in improving performance,
> here we have the opposite: all new is the best,
> and duplicates cause deterioration.


## Combined filtering

The logical next step is to combine these two (see the "agepos16" bars above).

Our sequence number is the number of non-duplicate inputs seen so far,
which is the same as the number of updates done to the ring buffer,
which in turn means that the expected position is the sequence number modulo the history size
(round-robin position in the ring buffer).
In other words, the two tables contain the same information, the only difference is the precision:
for the positions we only need 10 bits (sequence number modulo history size),
for tracking the age we need log(max input size) bits to avoid wrap-around;
in practice we used 64 bits.

A little head-scratching reveals that we can get away with a less precise sequence number as well.
It just increases the number of false positives:
sometimes we will mistakenly
treat old values as new, and trigger a search.
This is a problem that I expect to come up relatively frequently when dealing with ring buffers,
despite of that I didn't find anything on the internet or in sources like Hacker's Delight,
so it may worth a little detour:

> Let's say events are timestamped by a wall clock
> and we can safely ignore events before 1PM or after 5PM.
> If the timestamp says "7" we know we can ignore the event
> (it was either 7AM or 7PM, and we can ignore both of those).
> On the other hand if the timestamp says "3", we need to deal with it:
> the event was either at 3PM or at 3AM, and only the latter can be safely ignored.
> If we are interested in events between 10PM and 2AM the logic becomes a bit more complex,
> we can ignore ones with timestamp "9" or "3",
> but we have to process ones with timestamp "11" or "1".

> The naive condition involves a lot of comparisons and hard to predict branches:
> the value with timestamp `t` can be a duplicate if

> ```
>   lo <= t <= hi or t <= hi <= lo or hi <= lo <= t
> ```

> If we write write down the truth table for the above condition,
> and the sign bits of `t - lo`, `hi - t` and `hi - lo`,
> we will see that that the condition holds if and only if the
> exclusive or of the sign bits of those differences is zero.
> The value can only be a duplicate if the most significant bit (sign bit) of

> ```
>   (t - lo) ^ (hi - t) ^ (hi - lo)
> ```

> is zero.
> (If you know some less empirical derivation, I'd be happy to hear about it.)

For the "agepos16" plot I used 8K 16 bit sequence numbers:
with the 1K history this produces about 10% false positives,
due to the lack of collision handling and the reduced sequence number precision.
We now have some arithmetic and a single branch.
The total memory requirement is 4KB for the history ring buffer + 16KB for the filter.


## There's more

Putting together everything on one graph below we can see that the combined filter + manually vectorized linear search
implementation is five to ten times faster than the initial ("stdhash") attempt
for our use-case.
This is clearly the best so far, but how good is it actually?
Is there still a chance that something superb out there would perform much better?

There is one more variant we can quickly measure.
Because we are using synthetized input in the benchmarks
we know upfront which inputs are new and which ones are duplicates.
The "oracle" variant only does the conditional history bookkeeping (ring buffer updates) without any kind of lookup or search,
so it gives us a lower limit that cannot be beaten.


<div align="center">
Execution times by new value % for 1K history size:
</div>

| Intel | AMD |
|:---:|:-------:|
| ![](./png/summary.intel.png) | ![](./png/summary.amd.png) |


Looks like we are already pretty close to what can be achieved (at least in speed, maybe not so much in memory usage),
so I think I'll stop here.
If your manager is on an extended vacation, and you can't resist scratching the itch,
there are many other things left to try, we will mention them later.

# Optimization overview


| The algorithm I would like to see<br>Is of Polynomial Degree |
|-:|
| [Daniel J. Barrett](https://www.youtube.com/watch?v=a3ww0gwEszo) |

Optimization is by definition something unique
tailored to the use-case at hand,
so advice tends to be either
too specific
or
too generic.

With that out of the way, let's turn to how to do optimization.


## Input-driven optimization

This is not what usually first comes into mind when talking about optimization,
but I think this is the current sweet spot,
where the most can be achieved with the least investment.

People are still coming up with new twists even for the most fundamental algorithms,
like string search, or sorting, or Euclid's algorithm.
If we look at the abstract problem we have solved, it was implementing a set --
sadly it isn't going to be us discovering a better way to do that.
What we have done instead was looking hard at the properties of our input data,
and thinking about how to make use of those.
We got lucky here, and the specification was narrow enough to allow us to find an algorithm that fits pretty well.

> In our example if we had real data,
> maybe we could have used plain `std::find()` with a starting point
> heuristic, and no additional coding would have been needed:
> The distance between a packet and its duplicate likely correlates with the load of the network.
> Under low traffic they are close (there isn't much to come in between),
> under high traffic they are far away, so we can go back to the naive (two exit condition) search,
> and use some heuristic for the starting point of the linear search.
> When the traffic is low, we don't care how fast we are, as there is ample time to process packets.
> If we start the search at the region where we expect to find the duplicate under high traffic
> we will find the duplicates faster when it matters.
> On top of that our ring buffer is 4KB, so we can mmap it right after itself,
> and can use a combination of naive and vectorized search, checking for a match once in
> every unrolled vectorized search iteration
> -- wherever we start we still have the same 4K buffer to search without having to handle addressing wraparound.

> Searching for local minima to decide what to sell or buy
> can be speeded up by taking into account the shape of the set of functions we are dealing with.

> Matching FixMessage fields against a bunch of run-time specified regular expressions
> can be speeded up by special-casing the most common patterns like "prefix.\*", "[abc]", ".\*suffix",
> and dynamically reordering the comparisons by re-use frequency, evaluation cost and predictability.

For this approach we need a representative sample of the data we are processing:
if all we have is working hours data from the U.S. because that is the easiest to get our hands on,
our code will not be efficient when facing off-hours data from Asia.
It is also important to first have a theory about how the data should behave,
and only use the input to refute or back up that theory.
Just finding a pattern without having a plausible explanation can easily be misleading.
Humans are very efficient at pattern recognition,
and often find patterns in places where they don't exist.
Talking to users can be a great help, they do not have to be software engineers:
people who have spent years dealing with that particular type of data often have great insights,
without knowing how it can be used to make processing more efficient.

Which properties should be used for optimization is a judgement call.
We have to consider if they are expected to be permanent, holding up for long-term
-- again, users can often tell us how the data has changed in the past,
and what trends do they foresee for the future.

In my experience there is always something useable,
but I mostly do backends and servers, not user-facing applications,
so your mileage may vary.

> To turn it around, let's say you have to sort trade volumes -- how would you do it?

> My guess would be that typical volumes fall into a relatively small interval,
> and can be represented using fixed precision.
> After checking that assumption, we can sort most of the data using a linear counting sort,
> then sort the rest (outliers) with whatever stock sort we have at hand,
> resulting in something close to linear time complexity, and potentially sub-linear memory complexity.


## Algorithmic optimization

The advice for algorithmic optimization is "choose the right algorithm",
and it is correct but useless.
If you don't already know how to do that, it doesn't help.

When choosing, one deciding factor
is the importance of the operations on the data:
it is often possible to make a frequently used, critical operation fast,
at the cost of making other, rarely used operations slower.

> I had to implement a NxN incidence matrix for a directed graph,
> and it needed to support insertion, lookup,
> and iterating through rows and coloumns,
> extracting all parents or descendants for a given node.
> The first data structures that come to mind is an `unordered_set` of (i,j) pairs,
> or an NxN bitmap.
>
> Insertion and lookup are O(1), and iteration is O(N) with both solutions.
> The memory used by the `unordered_set` is proportional to the number of edges
> (the constant is quite big, so should be a few MBs),
> but iterating (trying every (\*,j) or (i,\*) pair) is costly,
> thousands of random lookups just to find the few existing edges.
> Iterating in the bitmap may be more efficient
> (predictable memory access pattern),
> but it eats way more memory (tens of MBs) and that can offset the gain.
>
> The matrix was a sparse dependence matrix for less than ten thousand variables,
> and a few dozen edges for each, built once, off the critical path,
> and membership checks were only used for verifying invariants in tests and debug builds.
> The frequently used, critical operation was the iteration.
>
> The final choice was a bastard child of a quadtree (log(N) levels)
> and Google's sparse hash map (1 level),
> duplicated for rows and coloumns.
> Each row/coloumn can be represented by a bitvector.
> We can compress the bitvector into a "lower resolution" one;
> for each 64 bit block we store a bit set to 1 if it is non-empty, and 0 if it contains no edges,
> then drop the empty 64 bit blocks from the original "high-resolution" bitvector.
> We repeated the same process once more as
> edges tended to be between nodes close to each other,
> making the "low resolution" bitvector also sparse.
> The three resulting bitvectors were stored consecutively in a single array,
> making building the set expensive,
> and also making lookups expensive
> (can no longer check in O(1) whether an edge exists).
> During iteration and lookup we can use `__builtin_popcount` to efficiently skip the empty regions,
> making the iteration cost roughly proportional to the number of edges (~1% of the number of nodes),
> while also keeping the memory footprint down.

Another aspect to consider
is the amount of the data:
we need something completely different
when we are dealing with kilobytes of data
and when dealing with petabytes in some distributed system.
The rule of thumb is that a difference of about two orders of magnitude in size
calls for a different approach.

> When building some throw-away tool from a few source files, I just say `g++ main.cc ....`;
> when it is at most a few hundred files for a smaller project, I use `make`,
> up to ending up using `bazel`.

> For our 1K history size the SIMD-friendly variant of linear search
> was the best pick, but for a few tens elements, or tens of thousands
> of elements something else would have worked better.

We have an abundance of new types of algorithms:
probabilistic algorithms, self-organizing data structures, lock-free algorithms, succinct data structures, cache-oblivous algorithms
and so on.
Most engineers will never implement a Count-min Sketch,
but we can still use these as a source of ideas.

> Indeed our filter above is almost a probabilistic algorithm.

Arrays, hashing and less frequently trees are still the fundamental choices,
but they need to be spiced up and molded to fit architectural constraints.

> The size of the filter was a compromise between fitting into the L1 cache,
> and reducing the number of filter "misses"; with a larger history window
> that already overflows the L1, some other choice would have been better.

> We unrolled the search a bit too much to cover other history sizes for the benchmarking,
> but we were aiming for minimizing the use the code cache,
> while making the number of loop iterations low enough to be predictable by the CPU.

> Textbook binary search isn't a good choice anymore,
> it interferes badly with caching and TLB,
> but adding some perturbation,
> or using hierarchical ordering instead of lexicographical sort order
> gets it back into the game.

Just to be contrary in everything and stress the importance once more,
algorithmic optimization is a kind of misnomer,
it should be called data structure (layout, footprint, access pattern) optimization,
algorithms are more of a consequence than the starting point.


## Parallel processing

Back in the dark ages the only parallelism we had was in distributed systems,
the most prominent example being mapreduce.
There was concurrency: pre-emptive multitasking and event-driven architectures,
with the usage dictated by business logic, but these did not help with performance,
often quite the opposite.

That has changed, we now have multiple levels of additional parallelism
(execution ports, SIMD, hardware threads),
so always be on the look out for opportunities.

> In our example enabling vectorization gave a 4x speedup
> and using a SIMD-friendly algorithm added a factor of two on top of that.

There are few embarrassingly parallel problems,
so there is a price (mostly communication overhead),
and Amdahl's law puts a limit on the achievable speedup,
but doing multiple things at the same time can be a big win.


## Code micro-optimization

Sadly I think this is the one that's no longer as useful as it once was.
Last time I did inline assembly for something real-world was years ago,
and although I make an effort to keep up with the intricacies of micro-optimization,
you may be better off not listening me here.

How to optimize has changed a lot since I started "programming".
Forty-something years ago it meant counting CPU cycles and bytes,
and pulling things out from a bag of tricks:
self-modifying code,
precomputing things trading memory for speed,
jumping inside instructions,
abusing CISC instructions for things they were never intended for,
and so on.
Some of the tricks were generic, some CPU specific, and some were only applicable on a specific machine.

Today we still have the bag, but the content has gradually and more or less completely changed
with the changing architectures:
CPU and memory speed diverged leading to complex memory subsystems,
we got all kinds of parallelism, pipelining, speculative execution,
and more,
until we reached a state where there are huge gaps between the code we write,
the assembly our compiler generates,
and what is executed.

The gap is the widest when we do something in a high level language.
Not only because even languages like C are no longer abstractions over the hardware ("high level assembly")
but because the compilers got much smarter and they now have almost the same bag of tricks that we do.
Sadly they have no idea what we are trying to achieve
and they apply the transformations without having the proper context,
using heuristics in uncontrollable ways,
adding another layer of non-determinism on top of the hardware one.
This makes most of the code faster,
but gets in the way of guiding the optimization for the critical parts where it matters the most.

Since the Pentium era I often heard that compilers are better than humans at optimization.
I disagree, but not completely:
compilers got better, and humans got worse at it,
especially where grunt work is involved.
It is also true that nowadays investing much in code micro optimization
rarely pays off.
Our executable can be running on multiple architectures,
likely in the cloud on God knows what.
Architectural differences can have a big impact on any code,
and code micro-optimizations are especially unreliable in the face of those differences.

It is not by accident that in our example
I did not try to tweak code
(to be honest I did look at the generated assembly
when the SIMD friendly C++ code didn't work out as intended,
and ended up using intrinsics),
have only taken into account the most common denominator
(32K L1 cache, have some kind of branch prediction),
and that I have made up all the performance curve the explanations
(I'm sure I have got it embarrassingly wrong multiple times)
without ever using perf counters, guessing based only on the benchmark output.

I think most of the time instead of micro-optimizing
we should pay attention at a higher level to cache lines, working set, access patterns,
and branches --
which we shouldn't, but compilers are still bad at it, and frustratingly don't let us help out.


## Prospecting

For a long-long time the Holy Grail of software development was code reuse.
In the past every single project had to start with re-implementing everything from linked lists to texture mapping.
Even in big software shops the only alternative was to use some third-party library
often called "high performance _something_".
In the long term this always ended up in failure.
The library was no longer "high performance" and after a while wasn't actively maintained
but the licensing costs remained high,
taking over the development incurred even higher costs, including buying the rights to do so,
and it caused vendor lock-in --
over time implementation details inevitably leaked,
causing back-and-forth conversions at the interfaces,
and especially for pervasive fundamental building blocks replacing it with something else had more and more prohibitive costs.

With the proliferation of open source software the landscape and software engineering practices changed.
Nowadays we can find almost anything, in multiple variations and often in good quality, for free,
and once a library/framework/... starts to spread and was around for a while,
maintainers keep volunteering.

The cheapest form of optimizing
can be collecting a bunch of open source solutions
and benchmarking them for our use-case.

The downside is that we don't know why one solution is better than the other,
and we have no control over changes.
As for the input driven optimization case,
don't forget that the environment, our use-case, and now in addition the solution itself can be changing,
so keep those benchmarks, you are going to need them again when the performance drops after an upgrade.

Also remember that you need the best solution for your environment, not some kind of absolute best:
when you mix and match different libraries and frameworks
bridging the interfaces can become expensive
-- converting data back and forth between different formats can infest the whole codebase and eat up any savings.
Try to settle for one format for one kind of data, even if it prevents some optimizations.

Every piece of code you implement incurs a maintenance cost,
every piece of software you re-use makes future changes harder.


## Specification optimization

If you are facing a hard problem, peruse your specification and try to find points you may be allowed to change.

> We have a chance to reduce the memory usage of our filer solution in various ways.
> If we can get a hard number on what is the "negligible" amount of mistakes allowed,
> and it is possible to get the false rate significantly down with larger filters
> then we can drop the linear search because the results are good enough without using a fallback.
>
> One way to go is to further reduce the filter precision by providing only an approximate timestamp:
> we can check a match using a single SIMD comparison even if we only know the position aligned to 8,
> so we can store `timestamp/8` and use fewer bits per entry;
> the downside is a more expensive comparison,
> and a tiny bit more chance for false positives when we use the filter as a timestamp.
> We can go even furher, using multiple SIMD comparisons, and storing only 8 bits/filter entry.
> Taking that to the extreme using only 1 bit/entry would only tell us in which half of the ring buffer to _start_ the search in.
> Finding the sweet spot would require some experimenting.
> Another way would be to get more out of the same filter by using multiple hash functions akin to Bloom Filters or Cuckoo Hashing.

> Depending on how flexible the specification is,
> we can increase the history size by 33% and do the updates regardless of the duplicate status.
> Instead of
> 
> ```
>   if (!duplicate) {
>     update();
>     packet_type_counter[...] += 1;
>     ...
>   }
> ```
> 
> we can do something like
> 
> ```
>   update();
>   packet_type_counter[...] += !duplicate;
>   ...
> ```
> 
> eliminating a branch, and still detecting more or less the same duplicates.

> If we want to strictly only handle the 0% and 33% duplicates case, we can have a two-stage implementation:
> we have a bootup where we detect which case we are faced with,
> and then go into a state which handles that and only that case efficiently.

> If computing A is expensive, it often turns out that an approximate value,
> a reduced precision value, or computing it for a subsample is acceptable.

> If we have to compute A and B, and they seem to be interchangeable, ask around;
> the reason can be that one team is using A, another is using B,
> and they don't talk to each other, or do not want to rewrite all their scripts,
> or simply worried about having to explain to their users why numbers have changed.
> A compromise can be reachable,
> or rewriting their scripts for them can be easier than speeding up the computation.

If some computation is slow,
the best optimization is not to do it,
the next best option is to do less of it,
or do something cheaper instead.

We are engineers and we see technical problems even where there really is a human problem.
Sometimes a non-technical solution is the best option,
although it may require a different skillset than what we possess.


# Controversial optimization rant

| I was taught assembler in my second year of school.<br>It's kinda like construction work with a toothpick for a tool. |
|-:|
| [Julia Ecklar](https://www.youtube.com/watch?v=5-OjTPj7K54) |

`<flame on>`

The prevalent advice regarding optimization
(don't do it prematurely, measure before you optimize, your intuition is wrong, most programs are I/O bound)
tends to be about how _not_ to do it (yet),
and not entirely, or even overwhelmingly for technical reasons.

Software engineering is 80% menial work,
and optimization falls in the remaining 20%,
so not surprisingly developers tend to overdo it.
Also, optimization slowly became less and less cost-effective during the last few decades.
Computing was (to a lesser extent is, in strange and beautiful ways) becoming cheaper,
memory was getting cheaper (not any more, and it definitely isn't getting faster).
At the same time optimization is getting more expensive in engineering effort
-- more complex, requiring more knowledge and experience.
Code micro-optimization became a mess,
and instead of the old array - binary tree - hash table triumvirate
we have an abundance of data structures and ideas to use.
The tooling we have ostensibly to help us out is to an extent got stuck in a world decades gone.

Regarding the root of all evil adage, sure, don't prematurely optimize,
but also don't prematurely pessimize -- performance often can't be retrofitted.
Once we have chosen to work with an array of structs instead of a struct of arrays,
or picked an ordered map over an unordered hash table, the decision will leak into our interfaces,
and dealing with changes later incurs serious runtime and engineering costs --
assembling structs on the fly, sorting on demand, or refactoring all clients.

I would suggest investing more into planning and documenting data (data structures)
than code (algorithms) -- the latter is often simply a consequence of the former.
If I understand the data,
the code is usually easy to grok,
and definitely easier to change than the underlying data representation.
It may be obvious, but still can't stress it enough:
with rare exceptions the code should be first of all readable,
then correct,
and only then efficient.

It is also best to think about optimization like security:
it can't be retrofitted and it is not a state but a process.
If our application is a long-lived one, then
inputs change over time, requirements change, architectures change, the competition gets better,
and we will have to adjust to keep up with the changing environment,
so prepare for that in advance.

The compiler, memory subsystem and CPU rewriting our code is a serious obstacle in itself,
but on top of that the rest our toolkit (languages, profilers, benchmarking) haven't kept up with the changes,
in fact, they often just get in the way,
providing additional hurdles to jump.

I wouldn't say that the prevalent advice is plain wrong,
but I do think it is unhelpful and misleading.
Of course one can't optimize without measuring,
but measuring isn't all it is cracked up to be:


## Benchmarks

A classic that often comes up in the context of benchmarking
is micro-op caching:
code alignment changes can cause misterious performace changes
-- modifying the completely unrelated `baz()`, or changing the order of `foo()` and `baz()`
can make `foo()` faster or slower.
These are usually 5-10% differences, but that's more than enough to derail optimization efforts.

The benchmarking harness itself
interferes by changing the environment in all kinds of subtle ways.
It competes for resources with the code being measured,
almost unavoidably it prefetches data and
eats into the branch predictor resources,
even with perfectly predictable branches.

As a special case, the old trick of trading memory for computation often backfires in the real world:
our benchmark where A runs in isolation becomes blazing fast,
but when running the whole application both step A and step B gets much slower
because they now evict each other or play cache ping-pong with the shared data.

Microbenchmarks also tend to use synthetized data, which is a big red flag:
it is surprisingly hard to make it representative,
and it is a minefield
-- see the explanations for the mixer and the input value generator in the source code for our case study.

It may be obvious, but there is no such thing as "speed".
If you ask me a lot of questions,
and I can produce six answers per hour, then my inverse throughput is 60/6 = 10 minutes,
but if at the same time every particular question is getting only answered within half an hour,
then my latency is 30 mins.
Mostly the difference doesn't matter, and usually it's what we are after anyway,
but don't forget that benchmarks measure inverse throughput, not latency (execution time).
Google microbenchmark only says "Time" to mislead naive users.

> It also helpfully tells me that "CPU scaling is enabled" and my measurements will be noisy.
> What it doesn't tell me is that I should be using a variety of dedicated perflab machines
> not running anything else besides the benchmarks.
> It also doesn't tell me that every piece of noise I remove makes
> my measurements less and less realistic,
> and I am more and more precisely measuring the wrong thing.
> In real life I won't have the L3 cache all to myself,
> there'll be another NUMA node or hyperthreading interfering and so on.


## Profiler

If the profiler says that step A dominates,
it does not mean that we have to invest into making that faster.
It is possible that we have to change something three levels up,
so that A simply gets executed much less frequently, and suddenly its speed becomes irrelevant.
It is possible that A is hard to optimize,
but step B offers a low-hanging fruit, and making that 50% faster results in a 10% improvement that's already good enough.

With our complicated architectures, where parts of the code compete for shared resources (execution ports, cache, branch predictor)
making A faster may even result in an overall slowdown, especially where parallelism is involved,
e.g. because now we are taking a lock more frequently, holding up other computations.

Measuring the speed can't tell you what will effect your bottom line (revenue, user retention, whatever you are after).
To go out on a limb I can imagine that in user-facing applications
it is more important to optimize cheap operations where users are expecting a quick response from a click,
than expensive long-running operations where they go away for a coffee anyways.

Of course benchmarking and profiling does work most of the time,
but it pays to always regard the results with a dose of healthy skepticism.
To sum it up, your intuition may be wrong, but your profiler and benchmarks can sometimes be even wronger,
and at the end of the day it is still _you_ that have to make decisions.


## Compilers and languages

We have some overengineered stuff, JIT compilation and profiler driven optimization,
while on the other hand we don't have even the basics.

`__builtin_expect()` is completely useless, either the branch is on the hot path,
and regardless of what code GCC generated the branch predictor will take over,
or it is on the cold path, and it doesn't matter a whit if it is fast or not.

On the other hand it would be great if I can say
"this branch is X%, or better than 50-50 predictable" and "that branch is completely random",
so the compiler can replace the latter with computation hacks or a cmov,
but only touch the first if there are too many branches around already.
Note that I may not know in which direction the branch goes:
when processing the night time portion of the input stream, `x` will almost always be less than `y`,
and when it is day-time measurements it is the opposite way,
the branch is predictable, but only dynamically.

> This is just a pet peeve of mine,
> but I always get upset when looking at generated assembly using booleans.
> CPU flags get converted into data, then converted to a (zero) flag all over the place.
> It would be nice to have a `conditional<T>` type, similar to `optional<T>`,
> that can only be used as a return value (cannot be stored),
> then the compiler can mark functions with the flag they are using as the return condition,
> and get rid of most of the back-and-forth conversions.

We have `inline` that's now only a glorified comment,
and not by accident.
I do not want `foo()` to be inlined,
I want _this_ particular loop core calling among other things `foo()` to be optimized the hell out of,
and everything else, including other calls to `foo()`, to be optimized for size instead.
I know we have `#pragma GCC optimize` but it doesn't completely work (e.g. doesn't trigger inlining).

Doing anything in parallel at any level is still painfully cumbersome and error-prone.


## Most programs are memory-bound

I'm nor sure where "most programs are I/O bound" comes from,
in my experience they are not, and when they are (e.g. relational database manipulation),
it doesn't mean that there's nothing to optimize, quite the contrary.
On the other hand nowadays a lot of critical code is memory-bound,
CPUs spend a lot of time idling waiting for data.

I would love to annotate data with "expect this array to be in the cache"
and "expect the fields of those records all coming straight from RAM",
so that the compiler has some inkling what to do.

I would love to see allocator interfaces change.
When I ask for 3000 bytes with alignment 64,
please let me know how much memory was really returned.
Often I can use the rest,
and sometimes I would like to use not the first 3000 bytes,
but something with a randomized offset
to potentially reduce cache conflicts.

Even though in many ways data is more important than code,
the languages (and compilers and machines) I know are restricted to optimizing code,
and have very limited capability to change data (other than rearranging locals/renaming registers).

> To give an example:
> Compilers regularly replace invariant division by multiplication.
> Instead of dividing by 10 they multiply by 2<sup>N</sup>/10 because that's much faster.
> If we have a hash table that uses `hash % prime` to compute the hash table index from our mixer function
> it would be similarly beneficial to replace that remainder with two multiplications (first by `1/prime` and then by `prime`),
> but that requires _storing_ `1/prime` along with `prime`
> and the compiler isn't allowed to extend our hash table object with an additional field.

I'm not saying I have any idea how to automagically optimize data structures.
In fact even something as simple as
Rust's ability to rearrange fields in objects
(e.g. according to alignment to reduce footprint)
can backfire:
fields frequently used together in some critical part of the code
may get moved off to different cache lines causing measurable slowdown.

For a while I tried to find languages with better support for optimization,
and there are some interesting things out there
(e.g. Chapel and its locality feature),
but sadly never seen any of it make it into mainstream languages...

If we dream big:
It would be nice to optimize for any resource,
especially power consumption.
All I ever seen is
"optimizing for power == optimizing for speed, because then CPUs can idle more",
which sounds doubtful,
and the suggestion to use `_mm_pause` in spinlocks to give a hint to the CPU,
which is way too specific to be useful.

