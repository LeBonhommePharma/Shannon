# Shannon v2 C++ API Reference

## Headers

| Header | Purpose |
|--------|---------|
| `shannon/types.hpp` | Core types: enums, structs, `Backend`, `HandrailAction`, `CollapseResult` |
| `shannon/config.hpp` | Build-time constants: version, thresholds, physical constants |
| `shannon/entropy.hpp` | Entropy kernel declarations (all `[[nodiscard]] noexcept`) |
| `shannon/entropy_algorithm.hpp` | ISA-traits log-sum-exp / H(p) / H(logp) |
| `shannon/simd_generic.hpp` | Horner exp / log2 on P1928 `std::simd::vec` or `experimental::native_simd` |
| `shannon/cxx26.hpp` | Dialect / library capability report + `SHANNON_ASSUME` / `SHANNON_CONTRACT_ASSERT` / `nth_type_t` |
| `shannon/enum_reflect.hpp` | P2996 hatch: enumerator names vs the `backend_name` table |
| `shannon/unified_dispatch.hpp` | `UnifiedDispatch` singleton: backend selection, hardware report |
| `shannon/hardware_detect.hpp` | `HardwareCapabilities` struct, `detect_hardware()` |
| `shannon/collapse_detector.hpp` | Product `CollapseDetector` (Welford n−1, UnifiedDispatch) |
| `shannon.hpp` | v1 kernels + `shannon::v1::CollapseDetector` (population variance) |
| `shannon/handrail.hpp` | `HandrailEngine`: escalation, cooldown, actions |
| `shannon/terminal_agent.hpp` | `TerminalAgent`: full pipeline with stream ingestion |
| `shannon/stream_ingest.hpp` | `StdinIngester`, `SocketIngester`, `ShmemIngester` |
| `shannon/turbo_quant.hpp` | `TurboQuant`: Lloyd-Max quantization |

---

## Namespace

All v2 types and functions are in `namespace shannon`. Entropy kernels are in
`namespace shannon::kernels`. Stream ingesters are in `namespace shannon::ingest`.
The legacy collapse-only detector is `shannon::v1::CollapseDetector`
(`src/shannon.hpp`); do not alias it to `shannon::CollapseDetector`.

---

## Core Types (`types.hpp`)

### `Backend`

```cpp
enum class Backend : uint8_t {
    SCALAR = 0, OPENMP = 1, SSE42 = 2, AVX2 = 3,
    AVX512 = 4, NEON = 5, STD_SIMD = 6, AUTO = 255
};
```

Integer values 0–5 and `AUTO=255` are frozen (pybind/telemetry). `STD_SIMD=6`
is additive: Horner `exp`/`log2` on P1928 `std::simd::vec<double>` when
`__cpp_lib_simd`, else `std::experimental::native_simd<double>`,
selected only via override — not `best_backend()`. GPU enumerants were removed.

### `HandrailAction`

```cpp
enum class HandrailAction {
    LOG_ONLY, ALERT, THROTTLE, KILL, COREDUMP, WEBHOOK, CALLBACK
};
```

| Action | Effect |
|--------|--------|
| `LOG_ONLY` | Write to log file / stderr. No cooldown. |
| `ALERT` | Send `SIGUSR1` to `monitored_pid`. |
| `THROTTLE` | Write `"THROTTLE\n"` to `shmem_path`. |
| `KILL` | Send `SIGTERM` to `monitored_pid`. |
| `COREDUMP` | Send `SIGABRT` to `monitored_pid`. |
| `WEBHOOK` | `fork()`+`execvp("curl",...)` POST to `webhook_url`. |
| `CALLBACK` | Reserved for user-defined callback (future). |

### `CollapseResult`

```cpp
struct CollapseResult {
    double entropy;          // H in bits
    double window_mean;      // mean of the window BEFORE this token; excludes
                             // `entropy` itself, so delta is a true drop
    double window_std;       // SAMPLE (n-1) stddev over that same baseline.
                             // This line read "population stddev" and was
                             // wrong before the baseline changed too: the
                             // kernel has always divided by count-1, which
                             // CollapseDetector.VarianceMatchesReference pins.
                             // shannon::v1 is the one that uses population.
    double delta;            // H - window_mean
    std::optional<double> z_score;  // delta / window_std; ABSENT when the
                                    // baseline had no spread. Check
                                    // has_value() before dereferencing;
                                    // serialises as null in handrail JSON,
                                    // and the Python tier reports None.
    bool   malformed;        // the input was corrupt and the token was
                             // EXCLUDED: not written into the window, so mean
                             // and std are the unchanged baseline, delta is
                             // 0.0, `entropy` carries no reading and nothing
                             // fires. See "Malformed input" below.
    bool   collapsed;        // delta < threshold && window full
    std::size_t token_index; // 0-based token counter; an excluded token does
                             // not advance it
    Backend used_backend;    // backend that computed entropy
};
```

### Malformed input

Three readings are legitimate and are computed as what they are:

| input | `add_logits` | `add_probs` | `add_logprobs` |
|---|---|---|---|
| `-inf` | masked token: H over the live support | **excluded** (negative probability) | masked token |
| `+inf` | certain token: H = 0 bits, truly | **excluded** (probability above 1) | **excluded** (probability above 1) |
| `NaN` | **excluded** | **excluded** | **excluded** |
| empty | raises `ValueError` | raises `ValueError` | raises `ValueError` |

An excluded token leaves the detector's window untouched and increments
`CollapseDetector::malformed_count()` (`malformed_count` in Python). It is the
only record that the token arrived, which is the point: a NaN used to be
dropped lane-wise by the `p > kEpsilon` guard and read *exactly* as a properly
masked token, so a corrupt stream passed for a healthy one with no trace. A
positive logprob went the other way and read as 0 bits, i.e. as a total
collapse, which then depressed the window mean and raised the bar for the next
genuine drop.

Until this changed, the Python tier raised `ValueError` on every non-finite
element, including a `-inf` masked token, which the C++ tier has always handled.
So the two tiers disagreed on any masked vocabulary. They now agree exactly, on
all four rows; `tests/python/test_detector.py::TestInputPolicy` pins the table
above on both backends.

### `HandrailConfig`

```cpp
struct HandrailConfig {
    HandrailAction on_first_collapse    = HandrailAction::ALERT;
    HandrailAction on_sustained_collapse = HandrailAction::KILL;
    int sustained_threshold             = 3;
    double cooldown_seconds             = 5.0;
    std::string log_path                = "/dev/stderr";
    std::string shmem_path;             // for THROTTLE action
    std::string webhook_url;            // for WEBHOOK action
    std::optional<pid_t> monitored_pid; // for ALERT/KILL/COREDUMP
};
```

### `DispatchResult`

```cpp
struct DispatchResult {
    DispatchError error = DispatchError::OK;
    Backend used_backend = Backend::AUTO;
    double elapsed_ms = 0.0;
    std::string detail;
    [[nodiscard]] explicit operator bool() const;  // true iff error == OK
#if defined(__cpp_lib_expected)
    std::expected<double, DispatchError> as_expected(double entropy) const;
    static DispatchResult from_expected(const std::expected<double, DispatchError>&,
                                        Backend used = SCALAR, double elapsed_ms = 0,
                                        std::string detail = {});
#endif
};
```

On C++23, `UnifiedDispatch` also exposes `configurational_entropy` /
`entropy_from_probs` / `entropy_from_logprobs` returning
`shannon::EntropyExpected` (`std::expected<double, DispatchError>`). The
`compute_*` out-param API remains the pybind / `shannon-agent` façade.
C++20 (`SHANNON_CXX_STANDARD=20`) omits the expected overloads.

### `DispatchTelemetry`

```cpp
struct DispatchTelemetry {
    Backend backend         = Backend::SCALAR;
    double  wall_time_ms    = 0.0;
    int64_t elements        = 0;
    double  throughput_meps = 0.0;
    std::string summary() const;  // human-readable string
};
```

---

## Entropy Kernels (`entropy.hpp`)

All functions are `[[nodiscard]] noexcept`.

```cpp
namespace shannon::kernels {

// Canonical ABI is std::span. Pointer+size wrappers never construct
// span{nullptr, n>0} (UB); kernels define that case as H = 0.
// UnifiedDispatch treats nullptr && n>0 as INVALID_ARGS (does not call the kernel).
double configurational_entropy_scalar(std::span<const double> w) noexcept;
double configurational_entropy_scalar(const double* w, std::size_t n) noexcept;

double entropy_from_probs_scalar(std::span<const double> p) noexcept;
double entropy_from_logprobs_scalar(std::span<const double> lp) noexcept;

// SIMD variants (conditionally compiled): omp / sse42 / avx2 / avx512 / neon
}
```

ISA-traits algorithm (`entropy_algorithm.hpp`): `configurational_entropy<Traits>`,
`entropy_from_probs<Traits>`, and `entropy_from_logprobs<Traits>` are instantiated
by the per-ISA TUs (scalar width=1, SSE4.2 configurational, AVX2, AVX-512, NEON).
OpenMP stays a reduction specialization. Kernel contract for logits: `-inf` / NaN
are masked (finite support); any `+inf` is a certain token and yields H=0.
JSONL ingest and the Python detector still reject non-finite values (fail-closed).

---

## UnifiedDispatch (`unified_dispatch.hpp`)

Thread-safe singleton. Auto-selects best backend based on runtime hardware
detection.

```cpp
namespace shannon::dispatch {

class UnifiedDispatch {
public:
    static UnifiedDispatch& instance();  // Meyers singleton

    void detect() const;                 // thread-safe via std::call_once
    const hw::HardwareCapabilities& capabilities() const;
    std::string hardware_report() const;

    // Backend selection
    void set_override(Backend b) noexcept;
    void clear_override() noexcept;
    Backend current_override() const noexcept;
    bool is_available(Backend b) const;
    std::vector<Backend> available_backends() const;
    static const char* backend_name(Backend b);

    // Compute functions
    DispatchResult compute_configurational_entropy(
        std::span<const double> logits, double& out_entropy);
    DispatchResult compute_entropy_from_probs(
        std::span<const double> probs, double& out_entropy);
    DispatchResult compute_entropy_from_logprobs(
        std::span<const double> logprobs, double& out_entropy);
#if defined(__cpp_lib_expected)
    EntropyExpected configurational_entropy(std::span<const double>, Backend = AUTO);
    EntropyExpected entropy_from_probs(std::span<const double>, Backend = AUTO);
    EntropyExpected entropy_from_logprobs(std::span<const double>, Backend = AUTO);
#endif
};

}
```

---

## CollapseDetector (`collapse_detector.hpp`)

Sliding-window entropy tracker. **Not thread-safe** — use from a single thread
or synchronize externally.

```cpp
class CollapseDetector {
public:
    CollapseDetector(std::size_t window_size = 8,
                     double threshold_bits = -3.2);

    // Feed entropy from logits/probs/logprobs
    CollapseResult add_logits(std::span<const double> logits);
    CollapseResult add_logits(const double* data, std::size_t n);
    CollapseResult add_probs(std::span<const double> probs);
    CollapseResult add_logprobs(std::span<const double> logprobs);

    // Feed raw entropy value directly
    CollapseResult push_entropy(double h);

    // Configuration
    void set_callback(CollapseCallback cb);
    void set_window_size(std::size_t size);
    void set_threshold(double threshold_bits);
    void set_max_trace_size(std::size_t max_size);  // 0 = unlimited

    void reset();

    // Accessors
    std::size_t token_count() const;
    const std::vector<double>& entropy_trace() const;
};
```

---

## HandrailEngine (`handrail.hpp`)

Escalation engine with cooldown. `evaluate()` can be called from multiple
threads — counters are `atomic<int>`, cooldown is mutex-protected.

```cpp
class HandrailEngine {
public:
    explicit HandrailEngine(HandrailConfig cfg);

    void evaluate(const CollapseResult& result);
    void reset();

    int total_collapses() const;     // atomic read
    int escalated_actions() const;   // atomic read
};
```

---

## TerminalAgent (`terminal_agent.hpp`)

Full pipeline: ingestion + detection + handrails.

```cpp
struct AgentConfig {
    std::size_t window_size    = 8;
    double threshold_bits      = -3.2;
    StreamMode stream_mode     = StreamMode::STDIN_PIPE;
    InputFormat input_format   = InputFormat::LOGITS;
    std::string jsonl_field    = "logits";
    std::string socket_path;
    std::string shmem_name;
    HandrailConfig handrail;
    bool verbose = true;
    bool quiet   = false;
    std::string log_path = "/dev/stderr";
};

class TerminalAgent {
public:
    explicit TerminalAgent(AgentConfig config);
    int run();  // blocks until stream ends, returns 0=safe, 1=collapse, 2=error

    CollapseResult process_logits(const double* logits, std::size_t n);
    CollapseResult process_logits(std::span<const double> logits);

    void reset();
    void stop();  // safe to call from any thread

    const CollapseDetector& detector() const noexcept;
    const HandrailEngine& handrail() const noexcept;
    std::size_t tokens_processed() const noexcept;
};
```

---

## HardwareCapabilities (`hardware_detect.hpp`)

```cpp
namespace shannon::hw {

struct HardwareCapabilities {
    bool has_sse42 = false, has_avx2 = false, has_avx512 = false;
    bool has_avx512f = false, has_avx512dq = false, has_avx512bw = false;
    bool has_avx512vnni = false, has_fma = false;
    bool has_neon = false;
    bool has_cuda = false, has_rocm = false, has_metal = false;
    bool has_openmp = false, has_eigen = false;

    int cuda_device_count = 0, rocm_device_count = 0;
    int cuda_sm_major = 0, cuda_sm_minor = 0;
    int openmp_max_threads = 1;
    std::size_t cuda_global_mem = 0, rocm_global_mem = 0;
    std::string cuda_device_name, rocm_device_name;
    std::string cuda_arch, rocm_arch;
    std::string metal_gpu_name;

    std::string summary() const;
};

const HardwareCapabilities& detect_hardware();  // cached singleton

}
```

---

## Stream Ingestion (`stream_ingest.hpp`)

```cpp
namespace shannon::ingest {

struct TokenData {
    std::size_t token_index = 0;
    std::vector<double> logits;
    std::vector<double> probs;
    std::vector<double> logprobs;
    InputFormat format = InputFormat::LOGITS;
};

using TokenCallback = std::function<void(const TokenData&)>;

class StdinIngester {
public:
    explicit StdinIngester(std::string field = "logits",
                           InputFormat format = InputFormat::LOGITS);
    bool read_one(TokenCallback cb);
    void read_all(TokenCallback cb);
    bool parse_jsonl_line(std::string_view line, TokenData& out);
};

class SocketIngester {
public:
    explicit SocketIngester(std::filesystem::path socket_path);
    void listen(TokenCallback cb);
    bool read_one(TokenCallback cb, int timeout_ms = 0);
    void stop();
    void close();
};

class ShmemIngester {
public:
    explicit ShmemIngester(std::string name, std::size_t max_tokens = 128000);
    bool open();
    std::span<const double> read_current();
    void poll(TokenCallback cb, int poll_interval_us = 100);
    void stop();
    void close();
};

}
```

---

## TurboQuant (`turbo_quant.hpp`)

```cpp
namespace shannon::quant {

struct Codebook {
    int bits = 4;
    int levels = 16;
    std::vector<double> centroids;
};

struct QuantizedDistribution {
    std::vector<uint8_t> indices;
    const Codebook* codebook = nullptr;
    std::size_t n = 0;
};

Codebook build_codebook(const double* values, std::size_t n, int bits = 4);
QuantizedDistribution quantize(const double* values, std::size_t n,
                                const Codebook& cb);
std::vector<double> dequantize(const QuantizedDistribution& qd);
double quantized_entropy(const double* values, std::size_t n, int bits = 4);

}
```

Bits clamped to `[1, 8]`. NaN/Inf values skipped during codebook construction.
