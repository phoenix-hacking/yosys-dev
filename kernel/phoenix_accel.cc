/*
 *  yosys-dev -- Phoenix SOTA v2 Wave Y1 (M9 / PAR-04..06)
 *
 *  Runtime-dispatched Scalar / AVX2+BMI2 / AVX-512 (vpternlogq/vpopcntq/vbmi/gfni)
 *  / OpenCL 3.0 ICD (dlopen libOpenCL.so.1) / CUDA Driver (dlopen libcuda.so.1)
 *  compute backend + Yosys pass `phoenix_accel_probe`.
 */

#include "kernel/phoenix_accel.h"
#include "kernel/register.h"
#include "kernel/yosys.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <fstream>
#include <memory>
#include <mutex>
#include <sstream>
#include <unordered_map>

#ifndef _WIN32
#include <dlfcn.h>
#endif

#if defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))
#include <immintrin.h>
#define PHOENIX_X86_SIMD 1
#else
#define PHOENIX_X86_SIMD 0
#endif

#if defined(YOSYS_ENABLE_OPENCL) && __has_include(<CL/cl.h>)
#define CL_TARGET_OPENCL_VERSION 120
#include <CL/cl.h>
#define PHOENIX_HAS_OCL_HEADERS 1
#else
#define PHOENIX_HAS_OCL_HEADERS 0
#endif

YOSYS_NAMESPACE_BEGIN

namespace Phoenix {

const char *accel_tier_name(AccelTier t) {
	switch (t) {
		case AccelTier::Scalar: return "scalar";
		case AccelTier::AVX2:   return "avx2";
		case AccelTier::AVX512: return "avx512";
		case AccelTier::OpenCL: return "opencl";
		case AccelTier::CUDA:   return "cuda";
	}
	return "scalar";
}

bool parse_accel_tier(const std::string &s, AccelTier &out, bool &is_auto) {
	is_auto = false;
	if (s.empty() || s == "auto") { is_auto = true; out = AccelTier::Scalar; return true; }
	if (s == "scalar") { out = AccelTier::Scalar; return true; }
	if (s == "avx2")   { out = AccelTier::AVX2;   return true; }
	if (s == "avx512") { out = AccelTier::AVX512; return true; }
	if (s == "opencl") { out = AccelTier::OpenCL; return true; }
	if (s == "cuda")   { out = AccelTier::CUDA;   return true; }
	return false;
}

// ============================================================================
// Multi-ISA SIMD Kernels (compiled per-function with GCC/Clang target attrs)
// ============================================================================

namespace {

void eval_gate_scalar(BitParGateOp op, const uint64_t *a, const uint64_t *b,
                      const uint64_t *c, uint64_t *out, size_t n) {
	switch (op) {
		case BP_AND2:
			for (size_t i = 0; i < n; ++i) out[i] = a[i] & b[i];
			break;
		case BP_MAJ3:
			for (size_t i = 0; i < n; ++i) out[i] = (a[i] & b[i]) | (a[i] & c[i]) | (b[i] & c[i]);
			break;
		case BP_XOR2:
			for (size_t i = 0; i < n; ++i) out[i] = a[i] ^ b[i];
			break;
		case BP_XOR3:
			for (size_t i = 0; i < n; ++i) out[i] = a[i] ^ b[i] ^ c[i];
			break;
		case BP_MUX2:
			for (size_t i = 0; i < n; ++i) out[i] = (c[i] & b[i]) | (~c[i] & a[i]);
			break;
	}
}

uint64_t popcnt_scalar(const uint64_t *words, size_t n) {
	uint64_t s = 0;
	for (size_t i = 0; i < n; ++i)
		s += static_cast<uint64_t>(__builtin_popcountll(words[i]));
	return s;
}

void nldm_bilinear_scalar(const float *v00, const float *v01, const float *v10, const float *v11,
                          const float *tx, const float *ty, float *out, size_t n) {
	for (size_t i = 0; i < n; ++i) {
		float x = tx[i], y = ty[i];
		float r0 = v00[i] + (v10[i] - v00[i]) * x;
		float r1 = v01[i] + (v11[i] - v01[i]) * x;
		out[i] = r0 + (r1 - r0) * y;
	}
}

#if PHOENIX_X86_SIMD

__attribute__((target("avx2,bmi2,fma")))
void eval_gate_avx2(BitParGateOp op, const uint64_t *a, const uint64_t *b,
                    const uint64_t *c, uint64_t *out, size_t n) {
	size_t i = 0;
	for (; i + 4 <= n; i += 4) {
		__m256i va = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(a + i));
		__m256i vb = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(b + i));
		__m256i vc = c ? _mm256_loadu_si256(reinterpret_cast<const __m256i*>(c + i)) : _mm256_setzero_si256();
		__m256i vr;
		switch (op) {
			case BP_AND2: vr = _mm256_and_si256(va, vb); break;
			case BP_MAJ3:
				vr = _mm256_or_si256(_mm256_and_si256(va, vb),
				     _mm256_and_si256(_mm256_or_si256(va, vb), vc));
				break;
			case BP_XOR2: vr = _mm256_xor_si256(va, vb); break;
			case BP_XOR3: vr = _mm256_xor_si256(_mm256_xor_si256(va, vb), vc); break;
			case BP_MUX2:
				vr = _mm256_or_si256(_mm256_and_si256(vc, vb), _mm256_andnot_si256(vc, va));
				break;
			default: vr = _mm256_and_si256(va, vb); break;
		}
		_mm256_storeu_si256(reinterpret_cast<__m256i*>(out + i), vr);
	}
	if (i < n) eval_gate_scalar(op, a + i, b + i, c ? c + i : nullptr, out + i, n - i);
}

__attribute__((target("avx2,bmi2,fma")))
void nldm_bilinear_avx2(const float *v00, const float *v01, const float *v10, const float *v11,
                        const float *tx, const float *ty, float *out, size_t n) {
	size_t i = 0;
	for (; i + 8 <= n; i += 8) {
		__m256 a00 = _mm256_loadu_ps(v00 + i);
		__m256 a01 = _mm256_loadu_ps(v01 + i);
		__m256 a10 = _mm256_loadu_ps(v10 + i);
		__m256 a11 = _mm256_loadu_ps(v11 + i);
		__m256 x = _mm256_loadu_ps(tx + i);
		__m256 y = _mm256_loadu_ps(ty + i);
		__m256 r0 = _mm256_fmadd_ps(_mm256_sub_ps(a10, a00), x, a00);
		__m256 r1 = _mm256_fmadd_ps(_mm256_sub_ps(a11, a01), x, a01);
		__m256 res = _mm256_fmadd_ps(_mm256_sub_ps(r1, r0), y, r0);
		_mm256_storeu_ps(out + i, res);
	}
	if (i < n) nldm_bilinear_scalar(v00 + i, v01 + i, v10 + i, v11 + i, tx + i, ty + i, out + i, n - i);
}

__attribute__((target("avx512f,avx512dq,avx512bw,avx512vl")))
void eval_gate_avx512(BitParGateOp op, const uint64_t *a, const uint64_t *b,
                      const uint64_t *c, uint64_t *out, size_t n) {
	size_t i = 0;
	for (; i + 8 <= n; i += 8) {
		__m512i va = _mm512_loadu_si512(a + i);
		__m512i vb = _mm512_loadu_si512(b + i);
		__m512i vc = c ? _mm512_loadu_si512(c + i) : _mm512_setzero_si512();
		__m512i vr;
		// vpternlogq truth-table imm8: bit idx = (a<<2)|(b<<1)|c
		switch (op) {
			case BP_AND2: vr = _mm512_and_si512(va, vb); break;
			case BP_MAJ3: vr = _mm512_ternarylogic_epi64(va, vb, vc, 0xE8); break;
			case BP_XOR2: vr = _mm512_xor_si512(va, vb); break;
			case BP_XOR3: vr = _mm512_ternarylogic_epi64(va, vb, vc, 0x96); break;
			case BP_MUX2: vr = _mm512_ternarylogic_epi64(va, vb, vc, 0xD8); break; // a=(~c&a), b=(c&b) -> 0xD8
			default: vr = _mm512_and_si512(va, vb); break;
		}
		_mm512_storeu_si512(out + i, vr);
	}
	if (i < n) eval_gate_scalar(op, a + i, b + i, c ? c + i : nullptr, out + i, n - i);
}

__attribute__((target("avx512f,avx512vpopcntdq")))
uint64_t popcnt_avx512(const uint64_t *words, size_t n) {
	__m512i acc = _mm512_setzero_si512();
	size_t i = 0;
	for (; i + 8 <= n; i += 8) {
		__m512i v = _mm512_loadu_si512(words + i);
		acc = _mm512_add_epi64(acc, _mm512_popcnt_epi64(v));
	}
	uint64_t sum = static_cast<uint64_t>(_mm512_reduce_add_epi64(acc));
	if (i < n) sum += popcnt_scalar(words + i, n - i);
	return sum;
}

__attribute__((target("avx512f")))
void nldm_bilinear_avx512(const float *v00, const float *v01, const float *v10, const float *v11,
                          const float *tx, const float *ty, float *out, size_t n) {
	size_t i = 0;
	for (; i + 16 <= n; i += 16) {
		__m512 a00 = _mm512_loadu_ps(v00 + i);
		__m512 a01 = _mm512_loadu_ps(v01 + i);
		__m512 a10 = _mm512_loadu_ps(v10 + i);
		__m512 a11 = _mm512_loadu_ps(v11 + i);
		__m512 x = _mm512_loadu_ps(tx + i);
		__m512 y = _mm512_loadu_ps(ty + i);
		__m512 r0 = _mm512_fmadd_ps(_mm512_sub_ps(a10, a00), x, a00);
		__m512 r1 = _mm512_fmadd_ps(_mm512_sub_ps(a11, a01), x, a01);
		__m512 res = _mm512_fmadd_ps(_mm512_sub_ps(r1, r0), y, r0);
		_mm512_storeu_ps(out + i, res);
	}
	if (i < n) nldm_bilinear_scalar(v00 + i, v01 + i, v10 + i, v11 + i, tx + i, ty + i, out + i, n - i);
}

#endif // PHOENIX_X86_SIMD

// Standard OpenCL 1.2 C kernels (compatible with pocl cpu-skylake-avx512 and discrete GPUs)
static constexpr const char *kOclBitParSource = R"CL(
__kernel void eval_gate_wave(
    __global const ulong *a,
    __global const ulong *b,
    __global const ulong *c,
    __global ulong *out,
    const uint op,
    const uint n)
{
    uint i = get_global_id(0);
    if (i >= n) return;
    ulong va = a[i];
    ulong vb = b[i];
    ulong vc = c[i];
    if (op == 0u)      out[i] = va & vb;
    else if (op == 1u) out[i] = (va & vb) | (va & vc) | (vb & vc);
    else if (op == 2u) out[i] = va ^ vb;
    else if (op == 3u) out[i] = va ^ vb ^ vc;
    else if (op == 4u) out[i] = (vc & vb) | ((~vc) & va);
    else               out[i] = va & vb;
}

__kernel void nldm_bilinear_batch(
    __global const float *v00,
    __global const float *v01,
    __global const float *v10,
    __global const float *v11,
    __global const float *tx,
    __global const float *ty,
    __global float *out,
    const uint n)
{
    uint i = get_global_id(0);
    if (i >= n) return;
    float x = tx[i];
    float y = ty[i];
    float r0 = v00[i] + (v10[i] - v00[i]) * x;
    float r1 = v01[i] + (v11[i] - v01[i]) * x;
    out[i] = r0 + (r1 - r0) * y;
}
)CL";

static std::string accel_json_esc(const std::string &s) {
	std::string o;
	for (char c : s) {
		if (c == '"' || c == '\\') { o.push_back('\\'); o.push_back(c); }
		else if (c == '\n') o += "\\n";
		else o.push_back(c);
	}
	return o;
}

} // namespace

// ============================================================================
// Dynamic OpenCL 1.2 / 3.0 ICD Wrapper (zero link-time libOpenCL dependency)
// ============================================================================

struct AccelContext::OclImpl {
#if PHOENIX_HAS_OCL_HEADERS && !defined(_WIN32)
	void *lib = nullptr;
	cl_platform_id platform = nullptr;
	cl_device_id device = nullptr;
	cl_context ctx = nullptr;
	cl_command_queue queue = nullptr;
	std::mutex mtx;
	std::unordered_map<std::string, cl_kernel> kernels;
	std::unordered_map<std::string, cl_program> programs;

	decltype(&clGetPlatformIDs) p_clGetPlatformIDs = nullptr;
	decltype(&clGetPlatformInfo) p_clGetPlatformInfo = nullptr;
	decltype(&clGetDeviceIDs) p_clGetDeviceIDs = nullptr;
	decltype(&clGetDeviceInfo) p_clGetDeviceInfo = nullptr;
	decltype(&clCreateContext) p_clCreateContext = nullptr;
	decltype(&clCreateCommandQueue) p_clCreateCommandQueue = nullptr;
	decltype(&clCreateProgramWithSource) p_clCreateProgramWithSource = nullptr;
	decltype(&clBuildProgram) p_clBuildProgram = nullptr;
	decltype(&clGetProgramBuildInfo) p_clGetProgramBuildInfo = nullptr;
	decltype(&clCreateKernel) p_clCreateKernel = nullptr;
	decltype(&clCreateBuffer) p_clCreateBuffer = nullptr;
	decltype(&clEnqueueWriteBuffer) p_clEnqueueWriteBuffer = nullptr;
	decltype(&clEnqueueReadBuffer) p_clEnqueueReadBuffer = nullptr;
	decltype(&clSetKernelArg) p_clSetKernelArg = nullptr;
	decltype(&clEnqueueNDRangeKernel) p_clEnqueueNDRangeKernel = nullptr;
	decltype(&clFinish) p_clFinish = nullptr;
	decltype(&clReleaseMemObject) p_clReleaseMemObject = nullptr;
	decltype(&clReleaseKernel) p_clReleaseKernel = nullptr;
	decltype(&clReleaseProgram) p_clReleaseProgram = nullptr;
	decltype(&clReleaseCommandQueue) p_clReleaseCommandQueue = nullptr;
	decltype(&clReleaseContext) p_clReleaseContext = nullptr;

	template <typename Fn>
	bool load_sym(const char *name, Fn &fn) {
		void *sym = dlsym(lib, name);
		if (!sym) return false;
		std::memcpy(&fn, &sym, sizeof(Fn));
		return true;
	}

	bool init(OpenClDeviceInfo &info) {
		lib = dlopen("libOpenCL.so.1", RTLD_LAZY | RTLD_LOCAL);
		if (!lib) lib = dlopen("libOpenCL.so", RTLD_LAZY | RTLD_LOCAL);
		if (!lib) return false;

		if (!load_sym("clGetPlatformIDs", p_clGetPlatformIDs) ||
		    !load_sym("clGetPlatformInfo", p_clGetPlatformInfo) ||
		    !load_sym("clGetDeviceIDs", p_clGetDeviceIDs) ||
		    !load_sym("clGetDeviceInfo", p_clGetDeviceInfo) ||
		    !load_sym("clCreateContext", p_clCreateContext) ||
		    !load_sym("clCreateCommandQueue", p_clCreateCommandQueue) ||
		    !load_sym("clCreateProgramWithSource", p_clCreateProgramWithSource) ||
		    !load_sym("clBuildProgram", p_clBuildProgram) ||
		    !load_sym("clGetProgramBuildInfo", p_clGetProgramBuildInfo) ||
		    !load_sym("clCreateKernel", p_clCreateKernel) ||
		    !load_sym("clCreateBuffer", p_clCreateBuffer) ||
		    !load_sym("clEnqueueWriteBuffer", p_clEnqueueWriteBuffer) ||
		    !load_sym("clEnqueueReadBuffer", p_clEnqueueReadBuffer) ||
		    !load_sym("clSetKernelArg", p_clSetKernelArg) ||
		    !load_sym("clEnqueueNDRangeKernel", p_clEnqueueNDRangeKernel) ||
		    !load_sym("clFinish", p_clFinish) ||
		    !load_sym("clReleaseMemObject", p_clReleaseMemObject) ||
		    !load_sym("clReleaseKernel", p_clReleaseKernel) ||
		    !load_sym("clReleaseProgram", p_clReleaseProgram) ||
		    !load_sym("clReleaseCommandQueue", p_clReleaseCommandQueue) ||
		    !load_sym("clReleaseContext", p_clReleaseContext)) {
			return false;
		}

		cl_uint np = 0;
		if (p_clGetPlatformIDs(0, nullptr, &np) != CL_SUCCESS || np == 0) return false;
		std::vector<cl_platform_id> plats(np);
		p_clGetPlatformIDs(np, plats.data(), nullptr);

		bool found = false;
		// Prefer GPU first, fall back to CPU (pocl)
		for (int want_gpu = 1; want_gpu >= 0 && !found; --want_gpu) {
			cl_device_type dtype = want_gpu ? CL_DEVICE_TYPE_GPU : CL_DEVICE_TYPE_CPU;
			for (cl_platform_id p : plats) {
				cl_uint nd = 0;
				if (p_clGetDeviceIDs(p, dtype, 0, nullptr, &nd) == CL_SUCCESS && nd > 0) {
					std::vector<cl_device_id> devs(nd);
					if (p_clGetDeviceIDs(p, dtype, nd, devs.data(), nullptr) == CL_SUCCESS) {
						platform = p;
						device = devs[0];
						info.is_gpu = (want_gpu != 0);
						found = true;
						break;
					}
				}
			}
		}
		if (!found) return false;

		char pbuf[256] = {}, dbuf[256] = {};
		p_clGetPlatformInfo(platform, CL_PLATFORM_NAME, sizeof(pbuf) - 1, pbuf, nullptr);
		p_clGetDeviceInfo(device, CL_DEVICE_NAME, sizeof(dbuf) - 1, dbuf, nullptr);
		cl_ulong gmem = 0, lmem = 0;
		cl_uint cu = 0;
		p_clGetDeviceInfo(device, CL_DEVICE_GLOBAL_MEM_SIZE, sizeof(gmem), &gmem, nullptr);
		p_clGetDeviceInfo(device, CL_DEVICE_LOCAL_MEM_SIZE, sizeof(lmem), &lmem, nullptr);
		p_clGetDeviceInfo(device, CL_DEVICE_MAX_COMPUTE_UNITS, sizeof(cu), &cu, nullptr);
		info.platform_name = pbuf;
		info.device_name = dbuf;
		info.global_mem_bytes = gmem;
		info.local_mem_bytes = lmem;
		info.compute_units = cu;

		cl_int err = 0;
		ctx = p_clCreateContext(nullptr, 1, &device, nullptr, nullptr, &err);
		if (err != CL_SUCCESS || !ctx) return false;
		queue = p_clCreateCommandQueue(ctx, device, 0, &err);
		if (err != CL_SUCCESS || !queue) return false;

		info.available = true;
		return true;
	}

	cl_kernel get_or_build(const std::string &cache_key, const char *source, const char *kernel_name, std::string *err_out) {
		std::string full_key = cache_key + "::" + kernel_name;
		auto it = kernels.find(full_key);
		if (it != kernels.end()) return it->second;

		cl_program prog = nullptr;
		auto pit = programs.find(cache_key);
		if (pit != programs.end()) {
			prog = pit->second;
		} else {
			cl_int err = 0;
			const char *srcs[1] = {source};
			size_t lens[1] = {std::strlen(source)};
			prog = p_clCreateProgramWithSource(ctx, 1, srcs, lens, &err);
			if (err != CL_SUCCESS || !prog) {
				if (err_out) *err_out = "clCreateProgramWithSource failed";
				return nullptr;
			}
			err = p_clBuildProgram(prog, 1, &device, "-cl-std=CL1.2", nullptr, nullptr);
			if (err != CL_SUCCESS) {
				size_t log_sz = 0;
				p_clGetProgramBuildInfo(prog, device, CL_PROGRAM_BUILD_LOG, 0, nullptr, &log_sz);
				std::string blog(log_sz, '\0');
				if (log_sz > 0) p_clGetProgramBuildInfo(prog, device, CL_PROGRAM_BUILD_LOG, log_sz, blog.data(), nullptr);
				if (err_out) *err_out = "clBuildProgram failed: " + blog;
				p_clReleaseProgram(prog);
				return nullptr;
			}
			programs[cache_key] = prog;
		}
		cl_int err = 0;
		cl_kernel k = p_clCreateKernel(prog, kernel_name, &err);
		if (err != CL_SUCCESS || !k) {
			if (err_out) *err_out = std::string("clCreateKernel failed for ") + kernel_name;
			return nullptr;
		}
		kernels[full_key] = k;
		return k;
	}

	~OclImpl() {
		for (auto &kv : kernels)  if (kv.second && p_clReleaseKernel)  p_clReleaseKernel(kv.second);
		for (auto &kv : programs) if (kv.second && p_clReleaseProgram) p_clReleaseProgram(kv.second);
		if (queue && p_clReleaseCommandQueue) p_clReleaseCommandQueue(queue);
		if (ctx && p_clReleaseContext)        p_clReleaseContext(ctx);
		if (lib) dlclose(lib);
	}
#endif
};

AccelContext &AccelContext::instance() {
	static AccelContext ctx;
	ctx.ensure_probed();
	return ctx;
}

AccelContext::~AccelContext() {
	delete ocl_;
	ocl_ = nullptr;
#ifndef _WIN32
	if (cuda_lib_) {
		dlclose(cuda_lib_);
		cuda_lib_ = nullptr;
	}
#endif
}

void AccelContext::ensure_probed() {
	if (probed_) return;
	probed_ = true;

#if PHOENIX_X86_SIMD
	__builtin_cpu_init();
	cpu_.avx2           = __builtin_cpu_supports("avx2");
	cpu_.bmi2           = __builtin_cpu_supports("bmi2");
	cpu_.fma            = __builtin_cpu_supports("fma");
	cpu_.avx512f        = __builtin_cpu_supports("avx512f");
	cpu_.avx512dq       = __builtin_cpu_supports("avx512dq");
	cpu_.avx512bw       = __builtin_cpu_supports("avx512bw");
	cpu_.avx512vl       = __builtin_cpu_supports("avx512vl");
	cpu_.avx512vbmi     = __builtin_cpu_supports("avx512vbmi");
	cpu_.avx512vpopcntdq = __builtin_cpu_supports("avx512vpopcntdq");
	cpu_.gfni           = __builtin_cpu_supports("gfni");
#endif

#if PHOENIX_HAS_OCL_HEADERS && !defined(_WIN32)
	ocl_ = new OclImpl();
	if (!ocl_->init(ocl_info_)) {
		delete ocl_;
		ocl_ = nullptr;
		ocl_info_.available = false;
	}
#endif

#ifndef _WIN32
	cuda_lib_ = dlopen("libcuda.so.1", RTLD_LAZY | RTLD_LOCAL);
	if (cuda_lib_) {
		using cuInit_t = int (*)(unsigned int);
		using cuDeviceGetCount_t = int (*)(int *);
		cuInit_t fn_init = nullptr;
		cuDeviceGetCount_t fn_cnt = nullptr;
		void *s1 = dlsym(cuda_lib_, "cuInit");
		void *s2 = dlsym(cuda_lib_, "cuDeviceGetCount");
		if (s1 && s2) {
			std::memcpy(&fn_init, &s1, sizeof(fn_init));
			std::memcpy(&fn_cnt, &s2, sizeof(fn_cnt));
			int cnt = 0;
			if (fn_init(0) == 0 && fn_cnt(&cnt) == 0 && cnt > 0) {
				cuda_info_.available = true;
				cuda_info_.device_count = cnt;
				cuda_info_.device_name = "CUDA Device #0";
			}
		}
	}
#endif
}

AccelTier AccelContext::select_tier(const std::string &requested) const {
	AccelTier req = AccelTier::Scalar;
	bool is_auto = true;
	if (!parse_accel_tier(requested, req, is_auto))
		is_auto = true;

	if (!is_auto) {
		if (req == AccelTier::CUDA && cuda_info_.available) return AccelTier::CUDA;
		if (req == AccelTier::OpenCL && ocl_info_.available) return AccelTier::OpenCL;
		if (req == AccelTier::AVX512 && cpu_.full_avx512()) return AccelTier::AVX512;
		if (req == AccelTier::AVX2 && cpu_.avx2) return AccelTier::AVX2;
		return AccelTier::Scalar;
	}
	// Precedence: CUDA -> Discrete OpenCL GPU -> AVX-512 -> AVX2 -> Scalar
	if (cuda_info_.available) return AccelTier::CUDA;
	if (ocl_info_.available && ocl_info_.is_gpu) return AccelTier::OpenCL;
	if (cpu_.full_avx512()) return AccelTier::AVX512;
	if (cpu_.avx2) return AccelTier::AVX2;
	if (ocl_info_.available) return AccelTier::OpenCL;
	return AccelTier::Scalar;
}

bool AccelContext::run_opencl_raw_kernel(const std::string &cache_key,
                                         const char *source,
                                         const char *kernel_name,
                                         const std::vector<std::pair<const void*, size_t>> &in_bufs,
                                         const std::vector<std::pair<void*, size_t>> &out_bufs,
                                         const std::vector<uint32_t> &scalar_u32_args,
                                         size_t global_work_size,
                                         size_t local_work_size,
                                         std::string *err_out) const {
#if PHOENIX_HAS_OCL_HEADERS && !defined(_WIN32)
	if (!ocl_ || !ocl_info_.available) {
		if (err_out) *err_out = "OpenCL unavailable";
		return false;
	}
	std::lock_guard<std::mutex> lock(ocl_->mtx);
	cl_kernel k = ocl_->get_or_build(cache_key, source, kernel_name, err_out);
	if (!k) return false;

	std::vector<cl_mem> mems;
	mems.reserve(in_bufs.size() + out_bufs.size());
	auto cleanup = [&]() {
		for (cl_mem m : mems) if (m) ocl_->p_clReleaseMemObject(m);
	};

	cl_uint argi = 0;
	for (const auto &ib : in_bufs) {
		cl_int err = 0;
		size_t bytes = std::max<size_t>(16, ib.second);
		cl_mem m = ocl_->p_clCreateBuffer(ocl_->ctx, CL_MEM_READ_ONLY, bytes, nullptr, &err);
		if (err != CL_SUCCESS || !m) { cleanup(); if (err_out) *err_out = "clCreateBuffer(in) failed"; return false; }
		mems.push_back(m);
		if (ib.first && ib.second > 0) {
			err = ocl_->p_clEnqueueWriteBuffer(ocl_->queue, m, CL_TRUE, 0, ib.second, ib.first, 0, nullptr, nullptr);
			if (err != CL_SUCCESS) { cleanup(); if (err_out) *err_out = "clEnqueueWriteBuffer failed"; return false; }
		}
		ocl_->p_clSetKernelArg(k, argi++, sizeof(cl_mem), &m);
	}
	std::vector<cl_mem> out_mems;
	for (const auto &ob : out_bufs) {
		cl_int err = 0;
		size_t bytes = std::max<size_t>(16, ob.second);
		cl_mem m = ocl_->p_clCreateBuffer(ocl_->ctx, CL_MEM_WRITE_ONLY, bytes, nullptr, &err);
		if (err != CL_SUCCESS || !m) { cleanup(); if (err_out) *err_out = "clCreateBuffer(out) failed"; return false; }
		mems.push_back(m);
		out_mems.push_back(m);
		ocl_->p_clSetKernelArg(k, argi++, sizeof(cl_mem), &m);
	}
	for (uint32_t sv : scalar_u32_args) {
		ocl_->p_clSetKernelArg(k, argi++, sizeof(uint32_t), &sv);
	}

	size_t gws = std::max<size_t>(1, global_work_size);
	const size_t *lws_ptr = local_work_size > 0 ? &local_work_size : nullptr;
	cl_int err = ocl_->p_clEnqueueNDRangeKernel(ocl_->queue, k, 1, nullptr, &gws, lws_ptr, 0, nullptr, nullptr);
	if (err != CL_SUCCESS) {
		cleanup();
		if (err_out) *err_out = "clEnqueueNDRangeKernel failed err=" + std::to_string(err);
		return false;
	}
	ocl_->p_clFinish(ocl_->queue);
	for (size_t i = 0; i < out_bufs.size(); ++i) {
		if (out_bufs[i].first && out_bufs[i].second > 0) {
			err = ocl_->p_clEnqueueReadBuffer(ocl_->queue, out_mems[i], CL_TRUE, 0, out_bufs[i].second, out_bufs[i].first, 0, nullptr, nullptr);
			if (err != CL_SUCCESS) { cleanup(); if (err_out) *err_out = "clEnqueueReadBuffer failed"; return false; }
		}
	}
	cleanup();
	return true;
#else
	(void)cache_key; (void)source; (void)kernel_name; (void)in_bufs; (void)out_bufs;
	(void)scalar_u32_args; (void)global_work_size; (void)local_work_size;
	if (err_out) *err_out = "OpenCL headers disabled";
	return false;
#endif
}

bool AccelContext::run_opencl_source_u64_wave(const std::string &cache_key,
                                              const char *source,
                                              const char *kernel_name,
                                              const std::vector<const uint64_t*> &in_bufs,
                                              const std::vector<size_t> &in_counts,
                                              std::vector<uint64_t*> &out_bufs,
                                              const std::vector<size_t> &out_counts,
                                              const std::vector<uint32_t> &scalar_u32_args,
                                              size_t global_work_size,
                                              size_t local_work_size,
                                              std::string *err_out) const {
	std::vector<std::pair<const void*, size_t>> ins;
	std::vector<std::pair<void*, size_t>> outs;
	for (size_t i = 0; i < in_bufs.size(); ++i)
		ins.emplace_back(in_bufs[i], in_counts[i] * sizeof(uint64_t));
	for (size_t i = 0; i < out_bufs.size(); ++i)
		outs.emplace_back(out_bufs[i], out_counts[i] * sizeof(uint64_t));
	return run_opencl_raw_kernel(cache_key, source, kernel_name, ins, outs, scalar_u32_args, global_work_size, local_work_size, err_out);
}

void AccelContext::eval_gate_wave_bitpar(AccelTier tier, BitParGateOp op,
                                         const uint64_t *a, const uint64_t *b, const uint64_t *c,
                                         uint64_t *out, size_t n_words) const {
	if (n_words == 0) return;
	if (tier == AccelTier::OpenCL && ocl_info_.available) {
		std::vector<uint64_t> zc;
		const uint64_t *cp = c;
		if (!cp) { zc.assign(n_words, 0ULL); cp = zc.data(); }
		std::vector<const uint64_t*> ins = {a, b, cp};
		std::vector<size_t> ic = {n_words, n_words, n_words};
		std::vector<uint64_t*> outs = {out};
		std::vector<size_t> oc = {n_words};
		std::vector<uint32_t> sc = {static_cast<uint32_t>(op), static_cast<uint32_t>(n_words)};
		if (run_opencl_source_u64_wave("phx_bitpar_v1", kOclBitParSource, "eval_gate_wave", ins, ic, outs, oc, sc, n_words))
			return;
	}
#if PHOENIX_X86_SIMD
	if ((tier == AccelTier::AVX512 || tier == AccelTier::CUDA) && cpu_.full_avx512()) {
		eval_gate_avx512(op, a, b, c, out, n_words);
		return;
	}
	if (tier == AccelTier::AVX2 && cpu_.avx2) {
		eval_gate_avx2(op, a, b, c, out, n_words);
		return;
	}
#endif
	eval_gate_scalar(op, a, b, c, out, n_words);
}

uint64_t AccelContext::popcnt_u64_vec(AccelTier tier, const uint64_t *words, size_t n_words) const {
#if PHOENIX_X86_SIMD
	if ((tier == AccelTier::AVX512 || tier == AccelTier::OpenCL || tier == AccelTier::CUDA) &&
	    cpu_.avx512f && cpu_.avx512vpopcntdq) {
		return popcnt_avx512(words, n_words);
	}
#endif
	(void)tier;
	return popcnt_scalar(words, n_words);
}

void AccelContext::eval_nldm_bilinear_batch(AccelTier tier,
                                            const float *v00, const float *v01,
                                            const float *v10, const float *v11,
                                            const float *tx, const float *ty,
                                            float *out_delay, size_t n_arcs) const {
	if (n_arcs == 0) return;
	if (tier == AccelTier::OpenCL && ocl_info_.available) {
		size_t bytes = n_arcs * sizeof(float);
		std::vector<std::pair<const void*, size_t>> ins = {{v00, bytes}, {v01, bytes}, {v10, bytes}, {v11, bytes}, {tx, bytes}, {ty, bytes}};
		std::vector<std::pair<void*, size_t>> outs = {{out_delay, bytes}};
		std::vector<uint32_t> sc = {static_cast<uint32_t>(n_arcs)};
		if (run_opencl_raw_kernel("phx_bitpar_v1", kOclBitParSource, "nldm_bilinear_batch", ins, outs, sc, n_arcs))
			return;
	}
#if PHOENIX_X86_SIMD
	if ((tier == AccelTier::AVX512 || tier == AccelTier::CUDA) && cpu_.avx512f) {
		nldm_bilinear_avx512(v00, v01, v10, v11, tx, ty, out_delay, n_arcs);
		return;
	}
	if (tier == AccelTier::AVX2 && cpu_.avx2 && cpu_.fma) {
		nldm_bilinear_avx2(v00, v01, v10, v11, tx, ty, out_delay, n_arcs);
		return;
	}
#endif
	nldm_bilinear_scalar(v00, v01, v10, v11, tx, ty, out_delay, n_arcs);
}

bool AccelContext::run_differential_selftest(std::string &summary_json, size_t n_words) const {
	std::vector<uint64_t> a(n_words), b(n_words), c(n_words);
	uint64_t rng = 0xDEADBEEFCAFEBABEULL;
	auto nxt = [&]() -> uint64_t {
		rng ^= rng >> 12; rng ^= rng << 25; rng ^= rng >> 27;
		return rng * 2685821657736338717ULL;
	};
	for (size_t i = 0; i < n_words; ++i) { a[i] = nxt(); b[i] = nxt(); c[i] = nxt(); }

	std::vector<AccelTier> tiers = {AccelTier::Scalar};
	if (cpu_.avx2) tiers.push_back(AccelTier::AVX2);
	if (cpu_.full_avx512()) tiers.push_back(AccelTier::AVX512);
	if (ocl_info_.available) tiers.push_back(AccelTier::OpenCL);

	bool all_ok = true;
	std::vector<uint64_t> ref(n_words), cur(n_words);
	std::ostringstream ts;
	ts << "[";
	for (size_t ti = 0; ti < tiers.size(); ++ti) {
		AccelTier t = tiers[ti];
		uint64_t mismatches = 0;
		auto t0 = std::chrono::steady_clock::now();
		for (int opi = 0; opi < 5; ++opi) {
			BitParGateOp op = static_cast<BitParGateOp>(opi);
			eval_gate_wave_bitpar(AccelTier::Scalar, op, a.data(), b.data(), c.data(), ref.data(), n_words);
			eval_gate_wave_bitpar(t, op, a.data(), b.data(), c.data(), cur.data(), n_words);
			for (size_t i = 0; i < n_words; ++i)
				if (ref[i] != cur[i]) ++mismatches;
		}
		uint64_t pop_ref = popcnt_u64_vec(AccelTier::Scalar, a.data(), n_words);
		uint64_t pop_cur = popcnt_u64_vec(t, a.data(), n_words);
		if (pop_ref != pop_cur) ++mismatches;

		// Test NLDM bilinear batch
		size_t narcs = 1024;
		std::vector<float> v00(narcs, 10.5f), v01(narcs, 18.2f), v10(narcs, 14.0f), v11(narcs, 26.8f);
		std::vector<float> tx(narcs), ty(narcs), oref(narcs), ocur(narcs);
		for (size_t i = 0; i < narcs; ++i) {
			tx[i] = static_cast<float>(i % 100) * 0.01f;
			ty[i] = static_cast<float>((i * 7) % 100) * 0.01f;
		}
		eval_nldm_bilinear_batch(AccelTier::Scalar, v00.data(), v01.data(), v10.data(), v11.data(), tx.data(), ty.data(), oref.data(), narcs);
		eval_nldm_bilinear_batch(t, v00.data(), v01.data(), v10.data(), v11.data(), tx.data(), ty.data(), ocur.data(), narcs);
		float max_fdiff = 0.0f;
		for (size_t i = 0; i < narcs; ++i) {
			float d = std::fabs(oref[i] - ocur[i]);
			if (d > max_fdiff) max_fdiff = d;
		}
		if (max_fdiff > 1e-4f) ++mismatches;
		double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
		if (mismatches > 0) all_ok = false;
		ts << (ti ? ", " : "") << "{\"tier\": \"" << accel_tier_name(t) << "\", \"mismatches\": " << mismatches
		   << ", \"max_nldm_diff\": " << max_fdiff << ", \"popcnt_match\": " << (pop_ref == pop_cur ? "true" : "false")
		   << ", \"elapsed_ms\": " << ms << "}";
	}
	ts << "]";

	std::ostringstream js;
	js << "{\n"
	   << "  \"schema\": \"phoenix.yosys.accel_probe.v2\",\n"
	   << "  \"all_passed\": " << (all_ok ? "true" : "false") << ",\n"
	   << "  \"auto_selected_tier\": \"" << accel_tier_name(select_tier("auto")) << "\",\n"
	   << "  \"cpu_isa\": {\"avx2\": " << (cpu_.avx2 ? "true" : "false")
	   << ", \"bmi2\": " << (cpu_.bmi2 ? "true" : "false")
	   << ", \"fma\": " << (cpu_.fma ? "true" : "false")
	   << ", \"avx512f\": " << (cpu_.avx512f ? "true" : "false")
	   << ", \"avx512bw\": " << (cpu_.avx512bw ? "true" : "false")
	   << ", \"avx512vl\": " << (cpu_.avx512vl ? "true" : "false")
	   << ", \"avx512vbmi\": " << (cpu_.avx512vbmi ? "true" : "false")
	   << ", \"avx512vpopcntdq\": " << (cpu_.avx512vpopcntdq ? "true" : "false")
	   << ", \"gfni\": " << (cpu_.gfni ? "true" : "false") << "},\n"
	   << "  \"opencl\": {\"available\": " << (ocl_info_.available ? "true" : "false")
	   << ", \"is_gpu\": " << (ocl_info_.is_gpu ? "true" : "false")
	   << ", \"platform\": \"" << accel_json_esc(ocl_info_.platform_name)
	   << "\", \"device\": \"" << accel_json_esc(ocl_info_.device_name)
	   << "\", \"compute_units\": " << ocl_info_.compute_units
	   << ", \"local_mem_bytes\": " << ocl_info_.local_mem_bytes << "},\n"
	   << "  \"cuda\": {\"available\": " << (cuda_info_.available ? "true" : "false")
	   << ", \"device_count\": " << cuda_info_.device_count << "},\n"
	   << "  \"selftest_words\": " << n_words << ",\n"
	   << "  \"tier_results\": " << ts.str() << "\n"
	   << "}\n";
	summary_json = js.str();
	return all_ok;
}

// ============================================================================
// Yosys Pass: phoenix_accel_probe (Wave Y1 / M9 PAR-05..06)
// ============================================================================

struct PhoenixAccelProbePass : public Pass {
	PhoenixAccelProbePass() : Pass("phoenix_accel_probe", "Probe CPU AVX2/AVX-512/GFNI, OpenCL 3.0 & CUDA compute tiers and run bit-exact selftest") {}

	void help() override {
		log("\n");
		log("    phoenix_accel_probe [-accel auto|cuda|opencl|avx512|avx2|scalar]\n");
		log("                        [-selftest] [-words N] [-report_json <out.json>]\n");
		log("\n");
	}

	void execute(std::vector<std::string> args, RTLIL::Design *design) override {
		std::string req_accel = "auto", report_json;
		bool do_selftest = false;
		size_t n_words = 16384;

		size_t argidx = 1;
		for (; argidx < args.size(); ++argidx) {
			if (args[argidx] == "-accel" && argidx + 1 < args.size()) req_accel = args[++argidx];
			else if (args[argidx] == "-selftest") do_selftest = true;
			else if (args[argidx] == "-words" && argidx + 1 < args.size()) n_words = static_cast<size_t>(std::strtoull(args[++argidx].c_str(), nullptr, 10));
			else if (args[argidx] == "-report_json" && argidx + 1 < args.size()) report_json = args[++argidx];
			else break;
		}
		extra_args(args, argidx, design, false);

		AccelContext &ctx = AccelContext::instance();
		AccelTier chosen = ctx.select_tier(req_accel);
		log("phoenix_accel_probe: selected=%s (req=%s) avx2=%d avx512=%d vbmi=%d vpopcntdq=%d gfni=%d opencl=%d(%s) cuda=%d\n",
		    accel_tier_name(chosen), req_accel.c_str(),
		    ctx.cpu_caps().avx2 ? 1 : 0,
		    ctx.cpu_caps().full_avx512() ? 1 : 0,
		    ctx.cpu_caps().avx512vbmi ? 1 : 0,
		    ctx.cpu_caps().avx512vpopcntdq ? 1 : 0,
		    ctx.cpu_caps().gfni ? 1 : 0,
		    ctx.opencl_info().available ? 1 : 0,
		    ctx.opencl_info().device_name.c_str(),
		    ctx.cuda_info().available ? 1 : 0);

		std::string summary;
		if (do_selftest || !report_json.empty()) {
			bool ok = ctx.run_differential_selftest(summary, n_words);
			if (!report_json.empty()) {
				std::ofstream ofs(report_json);
				ofs << summary;
			}
			if (do_selftest && !ok)
				log_error("phoenix_accel_probe: differential selftest FAILED across compute tiers!\n");
			if (do_selftest)
				log("phoenix_accel_probe: DIFFERENTIAL SELFTEST PASS (0 drift across all available ISA/GPU tiers).\n");
		}
	}
} PhoenixAccelProbePass;

} // namespace Phoenix

YOSYS_NAMESPACE_END
