#define NOMINMAX
#include "body_bounds.h"
#include <cuda.h>
#include <optix_function_table_definition.h>
#include <optix_stubs.h>
#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <vector>

#define CHECK(call, success) do { auto code = (call); if (code != (success)) \
    throw std::runtime_error(std::string(#call) + ": " + std::to_string(int(code))); } while (false)
#define CUDA(call) CHECK(call, CUDA_SUCCESS)
#define OPTIX(call) CHECK(call, OPTIX_SUCCESS)

namespace {
using Clock = std::chrono::steady_clock;

template<class T> std::vector<T> load(const std::filesystem::path &path) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    const auto bytes = input.tellg();
    if (bytes <= 0 || bytes % sizeof(T) != 0) throw std::runtime_error("invalid input size");
    std::vector<T> rows(size_t(bytes) / sizeof(T));
    input.seekg(0);
    if (!input.read(reinterpret_cast<char *>(rows.data()), bytes)) throw std::runtime_error("input read failed");
    return rows;
}

struct Memory {
    CUdeviceptr ptr{};
    explicit Memory(size_t bytes) { CUDA(cuMemAlloc(&ptr, bytes)); }
    ~Memory() { cuMemFree(ptr); }
    Memory(const Memory &) = delete;
    Memory &operator=(const Memory &) = delete;
};

struct alignas(OPTIX_SBT_RECORD_ALIGNMENT) Record {
    char header[OPTIX_SBT_RECORD_HEADER_SIZE];
};

double ms(Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

struct Event {
    CUevent handle{};
    Event() { CUDA(cuEventCreate(&handle, CU_EVENT_DEFAULT)); }
    ~Event() { cuEventDestroy(handle); }
};

std::string compare_batches(const std::filesystem::path &image_path, OptixPipeline pipeline,
                            const OptixShaderBindingTable &sbt, const BodyBoundsBatch &base,
                            unsigned shape_count, unsigned ray_count) {
    const auto image = load<char>(image_path);
    CUmodule module{};
    CUDA(cuModuleLoadData(&module, image.data()));
    CUfunction kernel{};
    CUDA(cuModuleGetFunction(&kernel, module, "resident_body_bounds"));
    Event start, finish;
    constexpr unsigned max_launches = 20;
    Memory parameters(max_launches * sizeof(BodyBoundsBatch));
    using Timing = std::array<double, 2>;
    constexpr size_t repetitions = 41;
    std::ostringstream json;
    json << "[";
    bool first = true;
    std::vector<unsigned> merged;
    const auto sample = [&](unsigned count, unsigned launches) {
        unsigned words = base.words_per_ray;
        const unsigned rays_per_launch = count / launches;
        unsigned slice_words = rays_per_launch * words;
        const unsigned total_words = count * words;
        std::array<BodyBoundsBatch, max_launches> configs;
        for (unsigned i = 0; i < launches; ++i) {
            configs[i] = base;
            configs[i].rays = reinterpret_cast<const BodyRay *>(
                reinterpret_cast<CUdeviceptr>(base.rays) + i * rays_per_launch * sizeof(BodyRay));
            configs[i].candidates = reinterpret_cast<unsigned *>(
                reinterpret_cast<CUdeviceptr>(base.candidates) + i * slice_words * sizeof(unsigned));
        }
        CUDA(cuMemcpyHtoD(parameters.ptr, configs.data(), sizeof(configs[0]) * launches));
        const auto dispatch = [&](bool rt) -> Timing {
            const auto time = Clock::now();
            CUDA(cuEventRecord(start.handle, nullptr));
            if (rt) {
                CUDA(cuMemsetD32Async(reinterpret_cast<CUdeviceptr>(base.candidates), 0, total_words, nullptr));
            }
            for (unsigned i = 0; i < launches; ++i) {
                if (rt) {
                    OPTIX(optixLaunch(pipeline, nullptr, parameters.ptr + i * sizeof(BodyBoundsBatch),
                                     sizeof(BodyBoundsBatch), &sbt, rays_per_launch, 1, 1));
                } else {
                    auto rays = reinterpret_cast<CUdeviceptr>(configs[i].rays);
                    auto bounds = reinterpret_cast<CUdeviceptr>(base.bounds);
                    auto output = reinterpret_cast<CUdeviceptr>(configs[i].candidates);
                    void *args[] = {&rays, &bounds, &output, &shape_count, &words, &slice_words};
                    constexpr unsigned block = 128;
                    CUDA(cuLaunchKernel(kernel, (slice_words + block - 1) / block, 1, 1, block, 1, 1, 0,
                                        nullptr, args, nullptr));
                }
            }
            CUDA(cuEventRecord(finish.handle, nullptr));
            CUDA(cuEventSynchronize(finish.handle));
            const double wall = ms(time);
            float gpu = 0.f;
            CUDA(cuEventElapsedTime(&gpu, start.handle, finish.handle));
            return {wall, gpu};
        };

        std::array<unsigned, 2> phases{0, 1};
        std::array<std::array<std::array<double, repetitions>, 2>, 2> readings{};
        for (unsigned warm = 0; warm < 6; ++warm) { dispatch(false); dispatch(true); }
        for (size_t sample_index = 0; sample_index < repetitions; ++sample_index) {
            for (unsigned engine : phases) {
                const auto t = dispatch(engine == 1);
                for (unsigned timer = 0; timer < t.size(); ++timer) readings[engine][timer][sample_index] = t[timer];
            }
            std::swap(phases[0], phases[1]);
        }
        std::vector<unsigned> expected(total_words), actual(total_words);
        dispatch(false);
        CUDA(cuMemcpyDtoH(expected.data(), reinterpret_cast<CUdeviceptr>(base.candidates), total_words * sizeof(unsigned)));
        dispatch(true);
        CUDA(cuMemcpyDtoH(actual.data(), reinterpret_cast<CUdeviceptr>(base.candidates), total_words * sizeof(unsigned)));
        if (expected != actual) throw std::runtime_error("CUDA and OptiX returned different candidates");
        if (count == 960) {
            if (launches == 1) merged = actual;
            else if (merged != actual) throw std::runtime_error("split and merged launches returned different candidates");
        }

        if (!first) json << ',';
        first = false;
        json << "{\"rays\":" << count << ",\"launches\":" << launches;
        for (unsigned engine = 0; engine < readings.size(); ++engine) {
            json << (engine == 0 ? ",\"cuda\":{" : ",\"optix\":{");
            for (unsigned timer = 0; timer < readings[engine].size(); ++timer) {
                auto &values = readings[engine][timer];
                std::sort(values.begin(), values.end());
                const auto label = timer == 0 ? "wall" : "gpu";
                if (timer != 0) json << ',';
                json << '"' << label << "_p50_ms\":" << values[20]
                     << ",\"" << label << "_p95_ms\":" << values[38];
            }
            json << '}';
        }
        json << '}';
    };
    constexpr unsigned sizes[] = {1, 16, 32, 64, 96, 128, 192, 256, 384, 480, 512, 768, 960,
                                  1024, 1536, 2048, 3072, 4096, 6144, 8192};
    for (unsigned count : sizes) {
        if (count < ray_count) sample(count, 1);
    }
    sample(ray_count, 1);
    if (ray_count >= 960) {
        for (unsigned launches : {2u, 3u, 4u, 5u, 8u, 10u, max_launches}) sample(960, launches);
    }
    json << ']';
    CUDA(cuModuleUnload(module));
    return json.str();
}

struct ContactResult {
    float fraction, clearance;
    unsigned primitive, unknown;
};
static_assert(sizeof(ContactResult) == 16);

void compare_contacts(const std::filesystem::path &directory, const std::filesystem::path &image_path,
                      const std::filesystem::path &receipt, OptixPipeline pipeline,
                      const OptixShaderBindingTable &sbt, const BodyBoundsBatch &base,
                      double build_ms, unsigned shape_count, unsigned ray_count, float horizon) {
    const auto image = load<char>(image_path);
    const auto sweeps = load<std::array<float, 7>>(directory / "sweeps.bin");
    const auto shapes = load<std::array<unsigned, 16>>(directory / "primitives.bin");
    const auto nodes = load<std::array<unsigned, 8>>(directory / "nodes.bin");
    if (sweeps.size() != ray_count || shapes.size() != shape_count || nodes.size() != 2 * shapes.size() - 1)
        throw std::runtime_error("body sweep input lengths disagree");
    const auto contact_file = directory / "contacts.bin";
    if (std::filesystem::exists(contact_file)) throw std::runtime_error("contact output must be new");
    CUmodule module{};
    CUDA(cuModuleLoadData(&module, image.data()));
    CUfunction dense{}, indexed{}, exact{};
    CUDA(cuModuleGetFunction(&dense, module, "resident_body_bounds"));
    CUDA(cuModuleGetFunction(&indexed, module, "resident_indexed_body_candidates"));
    CUDA(cuModuleGetFunction(&exact, module, "resident_sparse_body_contacts"));
    const auto words = base.words_per_ray;
    unsigned dense_len = words * ray_count;
    auto rays = reinterpret_cast<CUdeviceptr>(base.rays);
    auto bounds = reinterpret_cast<CUdeviceptr>(base.bounds);
    auto dense_output = reinterpret_cast<CUdeviceptr>(base.candidates);
    auto words_arg = words;
    const auto launch = [&](CUfunction function, unsigned elements, void **args) {
        constexpr unsigned block = 128;
        CUDA(cuLaunchKernel(function, (elements + block - 1) / block, 1, 1, block, 1, 1, 0,
                            nullptr, args, nullptr));
    };
    void *dense_args[] = {&rays, &bounds, &dense_output, &shape_count, &words_arg, &dense_len};
    launch(dense, dense_len, dense_args);
    std::vector<unsigned> reference(dense_len);
    CUDA(cuMemcpyDtoH(reference.data(), dense_output, reference.size() * sizeof(unsigned)));
    size_t pairs = 0;
    for (const auto bits : reference) pairs += std::popcount(bits);
    unsigned stride = 16, reallocations = 0;
    Memory device_sweeps(sweeps.size() * sizeof(sweeps[0])), device_shapes(shapes.size() * sizeof(shapes[0]));
    Memory device_index(nodes.size() * sizeof(nodes[0])), device_results(ray_count * sizeof(ContactResult));
    Memory counts(ray_count * sizeof(unsigned)), params_gpu(sizeof(BodyBoundsBatch));
    const auto uploading_index = Clock::now();
    CUDA(cuMemcpyHtoD(device_index.ptr, nodes.data(), nodes.size() * sizeof(nodes[0])));
    const double index_upload_ms = ms(uploading_index);
    CUDA(cuMemcpyHtoD(device_sweeps.ptr, sweeps.data(), sweeps.size() * sizeof(sweeps[0])));
    CUDA(cuMemcpyHtoD(device_shapes.ptr, shapes.data(), shapes.size() * sizeof(shapes[0])));
    Event start, finish;
    std::vector<ContactResult> rt_results(ray_count), index_results(ray_count);
    for (;;) {
        Memory sparse(size_t(ray_count) * stride * sizeof(unsigned));
        auto params = base;
        params.candidates = reinterpret_cast<unsigned *>(sparse.ptr);
        params.sparse_counts = reinterpret_cast<unsigned *>(counts.ptr);
        params.sparse_stride = stride;
        CUDA(cuMemcpyHtoD(params_gpu.ptr, &params, sizeof(params)));
        unsigned active = ray_count;
        void *index_args[] = {&rays, &device_index.ptr, &counts.ptr, &sparse.ptr, &stride, &active};
        void *exact_args[] = {&device_sweeps.ptr, &device_shapes.ptr, &sparse.ptr, &counts.ptr, &device_results.ptr,
                              &stride, &active, &horizon};
        const auto dispatch = [&](bool rt, ContactResult *results) {
            const auto time = Clock::now();
            CUDA(cuEventRecord(start.handle, nullptr));
            if (rt) {
                CUDA(cuMemsetD32Async(counts.ptr, 0, active, nullptr));
                OPTIX(optixLaunch(pipeline, nullptr, params_gpu.ptr, sizeof(params), &sbt, active, 1, 1));
            } else {
                launch(indexed, active, index_args);
            }
            launch(exact, active, exact_args);
            CUDA(cuEventRecord(finish.handle, nullptr));
            CUDA(cuEventSynchronize(finish.handle));
            CUDA(cuMemcpyDtoH(results, device_results.ptr, active * sizeof(ContactResult)));
            const auto elapsed = ms(time);
            float gpu = 0.f;
            CUDA(cuEventElapsedTime(&gpu, start.handle, finish.handle));
            return std::array<double, 2>{elapsed, gpu};
        };
        const auto validate_candidates = [&](bool rt, std::vector<ContactResult> &results) {
            dispatch(rt, results.data());
            std::vector<unsigned> rows(ray_count);
            CUDA(cuMemcpyDtoH(rows.data(), counts.ptr, rows.size() * sizeof(unsigned)));
            const auto peak = *std::max_element(rows.begin(), rows.end());
            if (peak > stride) return peak;
            std::vector<unsigned> ids(size_t(ray_count) * stride), bits(words);
            CUDA(cuMemcpyDtoH(ids.data(), sparse.ptr, ids.size() * sizeof(unsigned)));
            for (unsigned row = 0; row < ray_count; ++row) {
                std::fill(bits.begin(), bits.end(), 0);
                for (unsigned j = 0; j < rows[row]; ++j) {
                    const unsigned id = ids[size_t(row) * stride + j];
                    if (id >= shape_count) throw std::runtime_error("invalid sparse candidate ID");
                    bits[id / 32] |= 1u << (id % 32);
                }
                if (!std::equal(bits.begin(), bits.end(), reference.begin() + size_t(row) * words))
                    throw std::runtime_error(std::string(rt ? "OptiX" : "indexed CUDA")
                                             + " candidate list differs from full CUDA on sweep " + std::to_string(row));
            }
            return peak;
        };
        const auto rt_peak = validate_candidates(true, rt_results);
        const auto index_peak = validate_candidates(false, index_results);
        const auto needed = std::max(rt_peak, index_peak);
        if (needed > stride) {
            stride = std::bit_ceil(needed);
            ++reallocations;
            continue;
        }
        if (std::memcmp(rt_results.data(), index_results.data(), ray_count * sizeof(ContactResult)) != 0)
            throw std::runtime_error("exact contact results differ between broad phases");
        std::ofstream contacts(contact_file, std::ios::binary);
        contacts.write(reinterpret_cast<const char *>(rt_results.data()), ray_count * sizeof(ContactResult));
        if (!contacts) throw std::runtime_error("could not write exact contact results");
        std::ofstream out(receipt);
        out << "{\"sweeps\":" << ray_count << ",\"shapes\":" << shape_count << ",\"pairs\":" << pairs
            << ",\"sparse_stride\":" << stride << ",\"sparse_reallocations\":" << reallocations
            << ",\"optix_build_ms\":" << build_ms
            << ",\"cuda_index_upload_ms\":" << index_upload_ms << ",\"batches\":[";
        constexpr unsigned sizes[] = {22, 96, 192, 256, 512, 960, 2048, 4096};
        bool first = true;
        const auto benchmark = [&](unsigned count) {
            active = count;
            std::array<std::array<std::array<double, 101>, 2>, 2> times{};
            for (unsigned i = 0; i < 6; ++i) { dispatch(false, index_results.data()); dispatch(true, rt_results.data()); }
            for (unsigned i = 0; i < 101; ++i) {
                for (unsigned j = 0; j < 2; ++j) {
                    const unsigned rt = (i + j) % 2;
                    const auto timing = dispatch(rt != 0, rt ? rt_results.data() : index_results.data());
                    for (unsigned k = 0; k < timing.size(); ++k) times[rt][k][i] = timing[k];
                }
            }
            if (!first) out << ',';
            first = false;
            out << "{\"sweeps\":" << count;
            for (unsigned engine = 0; engine < 2; ++engine) {
                out << (engine == 0 ? ",\"indexed_cuda\":{" : ",\"optix_cuda\":{");
                for (unsigned k = 0; k < 2; ++k) {
                    auto &v = times[engine][k];
                    std::sort(v.begin(), v.end());
                    const auto prefix = k == 0 ? "wall" : "gpu";
                    if (k) out << ',';
                    out << '"' << prefix << "_p50_ms\":" << v[50] << ",\"" << prefix << "_p95_ms\":" << v[95]
                        << ",\"" << prefix << "_p99_ms\":" << v[99];
                }
                out << '}';
            }
            out << '}';
        };
        for (const auto count : sizes) if (count < ray_count) benchmark(count);
        benchmark(ray_count);
        out << "]}\n";
        if (!out) throw std::runtime_error("could not write body pipeline receipt");
        break;
    }
    CUDA(cuModuleUnload(module));
}

void run(wchar_t **argv, int argc) {
    const auto ptx = load<char>(argv[1]);
    const auto bounds = load<OptixAabb>(argv[2]);
    const auto rays = load<BodyRay>(argv[3]);
    if (bounds.size() > 1'000'000 || rays.size() > 1'000'000) throw std::runtime_error("benchmark batch is too large");
    const auto words = (bounds.size() + 31) / 32;
    const auto output_words = words * rays.size();
    if (output_words > 32'000'000) throw std::runtime_error("benchmark bitset is too large");
    const std::filesystem::path destination(argv[4]);
    if (std::filesystem::exists(destination)) throw std::runtime_error("output must be new");

    OptixDeviceContext context{};
    OptixDeviceContextOptions context_options{};
    OPTIX(optixDeviceContextCreate(nullptr, &context_options, &context));
    Memory geometry_input(bounds.size() * sizeof(OptixAabb));
    CUDA(cuMemcpyHtoD(geometry_input.ptr, bounds.data(), bounds.size() * sizeof(OptixAabb)));
    const unsigned flags = OPTIX_GEOMETRY_FLAG_DISABLE_ANYHIT;
    OptixBuildInput build{};
    build.type = OPTIX_BUILD_INPUT_TYPE_CUSTOM_PRIMITIVES;
    build.customPrimitiveArray.aabbBuffers = &geometry_input.ptr;
    build.customPrimitiveArray.numPrimitives = unsigned(bounds.size());
    build.customPrimitiveArray.flags = &flags;
    build.customPrimitiveArray.numSbtRecords = 1;
    OptixAccelBuildOptions build_options{};
    build_options.buildFlags = OPTIX_BUILD_FLAG_PREFER_FAST_TRACE;
    build_options.operation = OPTIX_BUILD_OPERATION_BUILD;
    OptixAccelBufferSizes space{};
    OPTIX(optixAccelComputeMemoryUsage(context, &build_options, &build, 1, &space));
    Memory temp(space.tempSizeInBytes), geometry(space.outputSizeInBytes);
    OptixTraversableHandle traversable{};
    const auto started = Clock::now();
    OPTIX(optixAccelBuild(context, nullptr, &build_options, &build, 1, temp.ptr, space.tempSizeInBytes,
        geometry.ptr, space.outputSizeInBytes, &traversable, nullptr, 0));
    CUDA(cuCtxSynchronize());
    const double build_ms = ms(started);

    OptixModuleCompileOptions module_options{};
    OptixPipelineCompileOptions options{};
    options.traversableGraphFlags = OPTIX_TRAVERSABLE_GRAPH_FLAG_ALLOW_SINGLE_GAS;
    options.pipelineLaunchParamsVariableName = "params";
    options.usesPrimitiveTypeFlags = OPTIX_PRIMITIVE_TYPE_FLAGS_CUSTOM;
    OptixModule module{};
    OPTIX(optixModuleCreate(context, &module_options, &options, ptx.data(), ptx.size(), nullptr, nullptr, &module));
    OptixProgramGroupDesc descriptions[3]{};
    descriptions[0].kind = OPTIX_PROGRAM_GROUP_KIND_RAYGEN;
    descriptions[0].raygen = {module, "__raygen__body_bounds"};
    descriptions[1].kind = OPTIX_PROGRAM_GROUP_KIND_MISS;
    descriptions[1].miss = {module, "__miss__body_bounds"};
    descriptions[2].kind = OPTIX_PROGRAM_GROUP_KIND_HITGROUP;
    descriptions[2].hitgroup.moduleIS = module;
    descriptions[2].hitgroup.entryFunctionNameIS = "__intersection__body_bounds";
    OptixProgramGroupOptions program_options{};
    OptixProgramGroup groups[3]{};
    for (unsigned i = 0; i < 3; ++i)
        OPTIX(optixProgramGroupCreate(context, descriptions + i, 1, &program_options, nullptr, nullptr, groups + i));
    OptixPipelineLinkOptions link{};
    link.maxTraceDepth = 1;
    OptixPipeline pipeline{};
    OPTIX(optixPipelineCreate(context, &options, &link, groups, 3, nullptr, nullptr, &pipeline));
    OPTIX(optixPipelineSetStackSize(pipeline, 0, 0, 2048, 1));
    Record host_records[3]{};
    for (unsigned i = 0; i < 3; ++i) OPTIX(optixSbtRecordPackHeader(groups[i], host_records + i));
    Memory records(sizeof(host_records));
    CUDA(cuMemcpyHtoD(records.ptr, host_records, sizeof(host_records)));
    OptixShaderBindingTable sbt{};
    sbt.raygenRecord = records.ptr;
    sbt.missRecordBase = records.ptr + sizeof(Record);
    sbt.missRecordStrideInBytes = sizeof(Record);
    sbt.missRecordCount = 1;
    sbt.hitgroupRecordBase = records.ptr + 2 * sizeof(Record);
    sbt.hitgroupRecordStrideInBytes = sizeof(Record);
    sbt.hitgroupRecordCount = 1;

    const auto ray_bytes = rays.size() * sizeof(BodyRay);
    const auto output_bytes = output_words * sizeof(unsigned);
    Memory inputs(ray_bytes), output(output_bytes), launch_data(sizeof(BodyBoundsBatch));
    const BodyBoundsBatch params{traversable, reinterpret_cast<BodyRay *>(inputs.ptr),
        reinterpret_cast<OptixAabb *>(geometry_input.ptr), reinterpret_cast<unsigned *>(output.ptr), unsigned(words), nullptr, 0};
    CUDA(cuMemcpyHtoD(launch_data.ptr, &params, sizeof(params)));
    CUDA(cuMemcpyHtoD(inputs.ptr, rays.data(), ray_bytes));
    if (argc == 8) {
        const auto horizon = std::stof(argv[7]);
        if (!std::isfinite(horizon) || horizon <= 0.f) throw std::runtime_error("invalid contact horizon");
        compare_contacts(argv[6], argv[5], destination, pipeline, sbt, params, build_ms,
                         unsigned(bounds.size()), unsigned(rays.size()), horizon);
    } else if (argc == 6) {
        const auto results = compare_batches(argv[5], pipeline, sbt, params, unsigned(bounds.size()), unsigned(rays.size()));
        std::ofstream out(destination);
        out << "{\"bounds\":" << bounds.size() << ",\"build_ms\":" << build_ms
            << ",\"batches\":" << results << "}\n";
        if (!out) throw std::runtime_error("could not write benchmark receipt");
    } else {
        const auto run_batch = [&] {
            CUDA(cuMemsetD32(output.ptr, 0, output_words));
            OPTIX(optixLaunch(pipeline, nullptr, launch_data.ptr, sizeof(params), &sbt, unsigned(rays.size()), 1, 1));
            CUDA(cuCtxSynchronize());
        };
        run_batch();
        std::array<double, 9> timings{};
        for (auto &time : timings) {
            const auto start = Clock::now();
            run_batch();
            time = ms(start);
        }
        std::sort(timings.begin(), timings.end());
        std::vector<unsigned> candidates(output_words);
        CUDA(cuMemcpyDtoH(candidates.data(), output.ptr, output_bytes));
        std::ofstream out(destination, std::ios::binary);
        out.write(reinterpret_cast<const char *>(candidates.data()), output_bytes);
        if (!out) throw std::runtime_error("could not write candidate bitsets");
        std::cout << "{\"queries\":" << rays.size() << ",\"bounds\":" << bounds.size()
                  << ",\"build_ms\":" << build_ms << ",\"resident_ms\":" << timings[timings.size() / 2] << "}\n";
    }
    OPTIX(optixPipelineDestroy(pipeline));
    for (auto group : groups) OPTIX(optixProgramGroupDestroy(group));
    OPTIX(optixModuleDestroy(module));
    OPTIX(optixDeviceContextDestroy(context));
}
}

int wmain(int argc, wchar_t **argv) {
    if (argc != 5 && argc != 6 && argc != 8) return 2;
    try {
        CUDA(cuInit(0));
        CUdevice device{};
        CUDA(cuDeviceGet(&device, 0));
        CUcontext context{};
        CUDA(cuDevicePrimaryCtxRetain(&context, device));
        CUDA(cuCtxSetCurrent(context));
        OPTIX(optixInit());
        run(argv, argc);
        CUDA(cuCtxSetCurrent(nullptr));
        CUDA(cuDevicePrimaryCtxRelease(device));
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
