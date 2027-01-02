/*
 *  yosys-dev -- Phoenix SOTA v2 Wave Y1 (M9 / PAR-04..06)
 *
 *  Unified Heterogeneous Compute Dispatch Layer (CUDA -> OpenCL GPU -> AVX-512 /
 *  OpenCL CPU -> AVX2+BMI2 -> Scalar C++20) with zero hard GPU/OpenCL link deps
 *  via runtime dlopen("libOpenCL.so.1") / dlopen("libcuda.so.1").
 */

#ifndef PHOENIX_ACCEL_H
#define PHOENIX_ACCEL_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace Yosys {
namespace Phoenix {

enum class AccelTier : uint8_t {
	Scalar = 0,
	AVX2   = 1,
	AVX512 = 2,
	OpenCL = 3,
	CUDA   = 4
};

const char *accel_tier_name(AccelTier t);
bool parse_accel_tier(const std::string &s, AccelTier &out, bool &is_auto);

struct CpuIsaCaps {
	bool avx2           = false;
	bool bmi2           = false;
	bool fma            = false;
	bool avx512f        = false;
	bool avx512dq       = false;
	bool avx512bw       = false;
	bool avx512vl       = false;
	bool avx512vbmi     = false;
	bool avx512vpopcntdq = false;
	bool gfni           = false;
	bool full_avx512() const {
		return avx512f && avx512dq && avx512bw && avx512vl;
	}
};

struct OpenClDeviceInfo {
	bool available = false;
	bool is_gpu    = false;
	std::string platform_name;
	std::string device_name;
	uint64_t global_mem_bytes = 0;
	uint64_t local_mem_bytes  = 0;
	uint32_t compute_units    = 0;
};

struct CudaDeviceInfo {
	bool available = false;
	std::string device_name;
	int device_count = 0;
	uint64_t global_mem_bytes = 0;
};

// Bit-parallel gate op codes shared between CPU SIMD and OpenCL kernels
enum BitParGateOp : uint32_t {
	BP_AND2  = 0, // a & b
	BP_MAJ3  = 1, // (a&b)|(a&c)|(b&c)
	BP_XOR2  = 2, // a ^ b
	BP_XOR3  = 3, // a ^ b ^ c
	BP_MUX2  = 4, // s ? b : a  (a=c0, b=c1, s=c2)
};

class AccelContext {
public:
	static AccelContext &instance();

	void ensure_probed();
	const CpuIsaCaps &cpu_caps() const { return cpu_; }
	const OpenClDeviceInfo &opencl_info() const { return ocl_info_; }
	const CudaDeviceInfo &cuda_info() const { return cuda_info_; }

	AccelTier select_tier(const std::string &requested = "auto") const;

	// Dispatched compute kernel 1: bit-parallel gate wave evaluation (n 64-bit words per operand)
	// Evaluates out[i] = op(a[i], b[i], c[i]) across Scalar / AVX2 / AVX-512 / OpenCL.
	void eval_gate_wave_bitpar(AccelTier tier, BitParGateOp op,
	                           const uint64_t *a, const uint64_t *b, const uint64_t *c,
	                           uint64_t *out, size_t n_words) const;

	// Dispatched compute kernel 2: parallel uint64 population count
	uint64_t popcnt_u64_vec(AccelTier tier, const uint64_t *words, size_t n_words) const;

	// Dispatched compute kernel 3: vectorized 2D bilinear NLDM delay interpolation batch
	// Evaluates n_arcs arcs: out_delay[k] = bilinear(lut[k*4..k*4+3], tx[k], ty[k])
	void eval_nldm_bilinear_batch(AccelTier tier,
	                              const float *v00, const float *v01,
	                              const float *v10, const float *v11,
	                              const float *tx,  const float *ty,
	                              float *out_delay, size_t n_arcs) const;

	// Dispatched OpenCL kernel runner for custom OpenCL 1.2 programs (Waves Y2, Y4, Y7)
	// Compiles & caches program by cache_key; executes arbitrary callback via opaque handles.
	bool run_opencl_source_u64_wave(const std::string &cache_key,
	                                const char *source,
	                                const char *kernel_name,
	                                const std::vector<const uint64_t*> &in_bufs,
	                                const std::vector<size_t> &in_counts,
	                                std::vector<uint64_t*> &out_bufs,
	                                const std::vector<size_t> &out_counts,
	                                const std::vector<uint32_t> &scalar_u32_args,
	                                size_t global_work_size,
	                                size_t local_work_size = 0,
	                                std::string *err_out = nullptr) const;

	// Execute a generic OpenCL program with mixed float/uint32 buffers
	bool run_opencl_raw_kernel(const std::string &cache_key,
	                           const char *source,
	                           const char *kernel_name,
	                           const std::vector<std::pair<const void*, size_t>> &in_bufs,
	                           const std::vector<std::pair<void*, size_t>> &out_bufs,
	                           const std::vector<uint32_t> &scalar_u32_args,
	                           size_t global_work_size,
	                           size_t local_work_size = 0,
	                           std::string *err_out = nullptr) const;

	// Runs bit-exact self-test comparing Scalar vs AVX2 vs AVX-512 vs OpenCL
	bool run_differential_selftest(std::string &summary_json, size_t n_words = 16384) const;

	~AccelContext();

private:
	AccelContext() = default;
	bool probed_ = false;
	CpuIsaCaps cpu_{};
	OpenClDeviceInfo ocl_info_{};
	CudaDeviceInfo cuda_info_{};

	struct OclImpl;
	OclImpl *ocl_ = nullptr;
	void *cuda_lib_ = nullptr;
};

} // namespace Phoenix
} // namespace Yosys

#endif // PHOENIX_ACCEL_H
